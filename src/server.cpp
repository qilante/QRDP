#include "diagnostics.h"
#include "server.h"

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/handle.h>
#include <winpr/stream.h>
#include <winpr/ssl.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/winpr.h>
#include <winpr/wlog.h>
#include <winpr/winsock.h>

#include <freerdp/constants.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/nsc.h>
#include <freerdp/crypto/certificate.h>
#include <freerdp/crypto/privatekey.h>
#include <freerdp/freerdp.h>
#include <freerdp/listener.h>
#include <freerdp/peer.h>
#include <freerdp/settings.h>
#include <freerdp/update.h>

#include "auth.h"
#ifdef QILANTE_PAM
#include "session.h"
#include "loginprompt.h"
#include "plasma.h"
#endif
#include "capture.h"
#include "video.h"
#include <gst/video/video-scaler.h>
#include "virtualinput.h"
#include "clipboard.h"
#include "sound.h"
#include <algorithm>
#include <chrono>
#include "testpattern.h"

#define QL_LOG_TAG "qilanterdp.server"

namespace qilantep
{

/**
 * Shared server state.
 *
 * This deliberately lives outside the anonymous namespace so the per-peer
 * callbacks below can reach it through \c freerdp_peer::ContextExtra.
 */
struct ServerRuntime
{
	Config config;
#ifdef QILANTE_PAM
	LoginSession session;
	bool desktopStarted = false;
	bool displayControl = false;
	std::mutex loginLock;
	std::atomic<unsigned> viewers{0};

	bool resizeDesktop(unsigned width, unsigned height, unsigned activeViewers = 0)
	{
		const auto* helper = g_getenv("QILANTE_RESIZE_HELPER");
		if (!helper || viewers.load() != activeViewers || (width == nativeWidth && height == nativeHeight)) return false;
		const auto w = std::to_string(width), h = std::to_string(height);
		GError* error = nullptr;
		auto* child = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, "/usr/bin/python3",
		                               "-I", helper, w.c_str(), h.c_str(), nullptr);
		const bool ok = child && g_subprocess_wait_check(child, nullptr, &error);
		if (child) g_object_unref(child);
		if (error)
		{
			WLog_WARN(QL_LOG_TAG, "Plasma resize failed: %s", error->message);
			g_error_free(error);
		}
		if (!ok) return false;
		capture.reset();
		nativeWidth = width;
		nativeHeight = height;
		return true;
	}
#endif
	std::unique_ptr<Capture> capture;
	unsigned nativeWidth{}, nativeHeight{};

	bool startCapture(std::string& error)
	{
		try
		{
			auto source = std::make_unique<Capture>();
			source->start(nativeWidth, nativeHeight, config);
			for (int retry = 0; retry < 100; ++retry)
			{
				if (source->latest())
				{
					capture = std::move(source);
					return true;
				}
				Sleep(50);
			}
			error = "no frame received from capture source";
		}
		catch (const std::exception& e)
		{
			error = e.what();
		}
		return false;
	}

	Authenticator authenticator;
	std::shared_ptr<const Frame> pattern;
	freerdp_listener* listener = nullptr;
	bool socketsStarted = false;
	std::atomic<bool> running{ false };
};

class RdpServer::Impl : public ServerRuntime
{
public:
	/*
	 * ServerRuntime holds a std::atomic, so it is neither copyable nor
	 * movable: the base must be default-constructed and the members
	 * assigned here rather than initialized from a temporary.
	 */
	explicit Impl(const Config& cfg)
	{
		config = cfg;
		nativeWidth = cfg.width;
		nativeHeight = cfg.height;
		authenticator = Authenticator(cfg.username, cfg.password);
	}
};

namespace
{

// FreeRDP creates the SSL context internally. Attach diagnostics only on
// our peer worker threads and leave OpenSSL's error queue intact for FreeRDP.
thread_local bool tracePeerTls = false;

void tlsInfo(const SSL* ssl, int where, int result)
{
	if (!SSL_is_server(ssl)) return;
	if (where & SSL_CB_ALERT)
	{
		WLog_INFO(QL_LOG_TAG, "TLS alert %s: %s (%s)",
		          (where & SSL_CB_READ) ? "received from client" : "sent by server",
		          SSL_alert_desc_string_long(result), SSL_state_string_long(ssl));
	}
	else if (where & SSL_CB_HANDSHAKE_DONE)
	{
		WLog_INFO(QL_LOG_TAG, "TLS established: %s %s", SSL_get_version(ssl), SSL_get_cipher_name(ssl));
	}
	else if ((where & SSL_CB_EXIT) && result <= 0)
	{
		const auto error = ERR_peek_last_error();
		if (error || result == 0)
		{
			const char* reason = ERR_reason_error_string(error);
			WLog_INFO(QL_LOG_TAG, "TLS stopped at %s: %s", SSL_state_string_long(ssl),
			          reason ? reason : "connection closed");
		}
	}
	else if (where & SSL_CB_LOOP)
	{
		WLog_INFO(QL_LOG_TAG, "TLS state: %s", SSL_state_string_long(ssl));
	}
}

int traceHello(SSL* ssl, int*, void*)
{
	const unsigned version = SSL_client_hello_get0_legacy_version(ssl);
	const unsigned char* versions = nullptr;
	size_t length = 0;
	if (SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_supported_versions, &versions, &length)
	    && length >= 3 && versions[0] == length - 1)
	{
		for (size_t i = 1; i + 1 < length; i += 2)
			WLog_INFO(QL_LOG_TAG, "Client offered TLS version 0x%02x%02x",
			          versions[i], versions[i + 1]);
	}
	else if (version >= TLS1_VERSION && version <= TLS1_2_VERSION)
		WLog_INFO(QL_LOG_TAG, "Client maximum TLS version: 1.%u", version - TLS1_VERSION);
	return SSL_CLIENT_HELLO_SUCCESS;
}

void traceContext(void* parent, void*, CRYPTO_EX_DATA*, int, long, void*)
{
	auto* ctx = static_cast<SSL_CTX*>(parent);
	if (tracePeerTls && !SSL_CTX_get_info_callback(ctx))
	{
		SSL_CTX_set_info_callback(ctx, tlsInfo);
		SSL_CTX_set_client_hello_cb(ctx, traceHello, nullptr);
	}
}

struct PointerCache
{
	struct Entry
	{
		std::shared_ptr<const CursorImage> image;
		std::uint64_t lru = 0;
	};

	std::vector<Entry> slots;
	std::uint64_t lastSerial = 0;
	std::uint64_t tick = 0;
	bool synced = false;

	void reset()
	{
		slots.clear();
		lastSerial = 0;
		tick = 0;
		synced = false;
	}
};

/**
 * Per-peer context. \c base must stay the first member so the rdpContext
 * pointer returned by FreeRDP can be safely reinterpreted.
 */
struct PeerContext
{
	rdpContext base;
	Video* video;
	PointerCache* pointer;
	NSC_CONTEXT* nsc;
	wStream* stream;
	bool refresh;
	bool paused;
	bool verified;
	UINT32 signInFrameId;
	bool signInAcknowledged;
#ifdef QILANTE_PAM
	LoginPrompt* prompt;
	static constexpr unsigned loginWidth = 1280, loginHeight = 720;
	static constexpr unsigned promptLeft = (loginWidth - 460) / 2, promptTop = (loginHeight - 180) / 2;
	unsigned desktopWidth, desktopHeight;
	bool monitorLayout;
#endif
	VirtualInput* device;
	Clipboard* clipboard;
	unsigned width, height, nativeWidth, nativeHeight;
	unsigned viewWidth, viewHeight;
	static UINT16 mapAxis(unsigned p, unsigned full, unsigned view, unsigned native)
	{
		const unsigned start = (full - view) / 2;
		return (std::clamp(p, start, start + view - 1) - start) * (native - 1) / (view - 1);
	}
	GstVideoScaler *horizontal, *vertical;

	UINT16 mapX(UINT16 x) const { return mapAxis(x, width, viewWidth, nativeWidth); }
	UINT16 mapY(UINT16 y) const { return mapAxis(y, height, viewHeight, nativeHeight); }
};

BOOL peerContextNew(freerdp_peer* peer, rdpContext* context)
{
	WINPR_ASSERT(peer);
	WINPR_ASSERT(context);
	WINPR_ASSERT(context->settings);

	/* The peer back-pointer is not needed here; the context carries everything. */
	WINPR_UNUSED(peer);

	auto* ctx = reinterpret_cast<PeerContext*>(context);
	ctx->video = nullptr;
	ctx->pointer = new PointerCache();
	ctx->nsc = nullptr;
	ctx->stream = nullptr;
	ctx->verified = false;
	ctx->signInFrameId = 0;
	ctx->signInAcknowledged = false;
	ctx->width = ctx->height = 0;
#ifdef QILANTE_PAM
	ctx->prompt = nullptr;
#endif
	ctx->device = nullptr;
	ctx->clipboard = new Clipboard(peer);

	ctx->nsc = nsc_context_new();
	if (!ctx->nsc)
	{
		WLog_ERR(QL_LOG_TAG, "failed to create NSC context");
		return FALSE;
	}

	// Retain per-pixel chroma for text, thin lines and colored desktop icons.
	if (!nsc_context_set_parameters(ctx->nsc, NSC_COLOR_FORMAT, PIXEL_FORMAT_BGRX32) ||
	    !nsc_context_set_parameters(ctx->nsc, NSC_COLOR_LOSS_LEVEL, 1) ||
	    !nsc_context_set_parameters(ctx->nsc, NSC_ALLOW_SUBSAMPLING, 0))
	{
		nsc_context_free(ctx->nsc);
		ctx->nsc = nullptr;
		return FALSE;
	}

	ctx->stream = Stream_New(nullptr, 65536);
	if (!ctx->stream)
	{
		WLog_ERR(QL_LOG_TAG, "failed to create surface stream");
		nsc_context_free(ctx->nsc);
		ctx->nsc = nullptr;
		return FALSE;
	}

	return TRUE;
}

void peerContextFree(freerdp_peer* peer, rdpContext* context)
{
	WINPR_UNUSED(peer);
	WINPR_ASSERT(context);

	auto* ctx = reinterpret_cast<PeerContext*>(context);

	delete ctx->video;
	delete ctx->pointer;
	ctx->pointer = nullptr;
	delete ctx->clipboard;
	ctx->clipboard = nullptr;
	closeVirtualInput(ctx->device);
#ifdef QILANTE_PAM
	delete ctx->prompt;
	auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
	if (ctx->verified && server->config.pam)
	{
		std::lock_guard lock(server->loginLock);
		if (--server->viewers == 0 && server->config.currentDesktop)
			server->capture.reset();
	}
#endif
	if (ctx->horizontal) gst_video_scaler_free(ctx->horizontal);
	if (ctx->vertical) gst_video_scaler_free(ctx->vertical);
	if (ctx->stream)
	{
		Stream_Free(ctx->stream, TRUE);
		ctx->stream = nullptr;
	}

	if (ctx->nsc)
	{
		nsc_context_free(ctx->nsc);
		ctx->nsc = nullptr;
	}
}

BOOL peerInit(freerdp_peer* peer)
{
	WINPR_ASSERT(peer);

	peer->ContextSize = sizeof(PeerContext);
	peer->ContextNew = peerContextNew;
	peer->ContextFree = peerContextFree;

	return freerdp_peer_context_new(peer);
}

/**
 * Releases a peer whose context has already been created.
 *
 * Mirrors the upstream sample server, which always pairs
 * freerdp_peer_context_free() with freerdp_peer_free() on every failure path
 * after the context exists.
 */
void failPeer(freerdp_peer* peer)
{
	WINPR_ASSERT(peer);

	freerdp_peer_context_free(peer);
	freerdp_peer_free(peer);
}

// Classic RDP bitmaps use bottom-up rows and inclusive destination bounds.
BOOL sendBitmap(PeerContext* ctx, const BYTE* rgb, unsigned stride, unsigned x,
                unsigned y, unsigned w, unsigned h, std::uint64_t& bytes)
{
	BITMAP_DATA rect{};
	rect.destLeft = x;
	rect.destTop = y;
	rect.destRight = x + w - 1;
	rect.destBottom = y + h - 1;
	rect.width = (w + 3u) & ~3u;
	rect.height = h;
	rect.bitsPerPixel = freerdp_settings_get_uint32(ctx->base.settings, FreeRDP_ColorDepth);
	const unsigned pitch = rect.width * (rect.bitsPerPixel / 8);
	rect.bitmapLength = pitch * h;
	Stream_ResetPosition(ctx->stream);
	if (!Stream_EnsureRemainingCapacity(ctx->stream, rect.bitmapLength)) return FALSE;
	rect.bitmapDataStream = Stream_Buffer(ctx->stream);
	if (rect.width != w)
		std::memset(rect.bitmapDataStream, 0, rect.bitmapLength);
	const auto format = rect.bitsPerPixel == 16 ? PIXEL_FORMAT_RGB16 : PIXEL_FORMAT_BGR24;
	if (!freerdp_image_copy(rect.bitmapDataStream, format, pitch, 0, 0, w, h,
	                        rgb, PIXEL_FORMAT_BGRX32, stride, 0, 0, nullptr, FREERDP_FLIP_VERTICAL))
		return FALSE;
	BITMAP_UPDATE update{1, &rect, TRUE};
	bytes += rect.bitmapLength;
	return ctx->base.update->BitmapUpdate(&ctx->base, &update);
}

BOOL sendFrame(freerdp_peer* peer, std::shared_ptr<const Frame>& previous,
               std::shared_ptr<const Frame>& lastSource,
               std::shared_ptr<Frame>& scaled, std::shared_ptr<Frame>& scaledSpare,
               std::vector<std::uint8_t>& tile, std::uint64_t& bytes)
{
	auto* ctx = reinterpret_cast<PeerContext*>(peer->context);
	auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
	auto* settings = ctx->base.settings;
	auto* update = ctx->base.update;
	const auto width = ctx->width;
	const auto height = ctx->height;
	const auto codec = freerdp_settings_get_uint32(settings, FreeRDP_NSCodecId);
	const bool bitmap = server->config.bitmapDepth;
	const bool accelerated = ctx->video && ctx->video->active();
	const bool raw = !bitmap && !accelerated && (!codec || !freerdp_settings_get_bool(settings, FreeRDP_NSCodec));
	if (raw && (!ctx->video || !freerdp_settings_get_bool(settings, FreeRDP_SurfaceCommandsEnabled)))
		return FALSE;

	// Before PAM succeeds, allocate only the sign-in panel and a single tile.
	const auto panelWidth = std::min(width, 460u), panelHeight = std::min(height, 180u);
	unsigned left = 0, top = 0;
	std::shared_ptr<const Frame> current;
	if (!ctx->verified)
	{
#ifdef QILANTE_PAM
		if (!ctx->prompt) return FALSE;
		left = ctx->promptLeft;
		top = ctx->promptTop;
		// Retry the full surface after activation, then keep a periodic full
		// deadline as a safety net in case the client lost its surface.
		// Incremental panel-only updates stay untouched in between.
		const auto now = std::chrono::steady_clock::now();
		if (ctx->prompt->repaint == std::chrono::steady_clock::time_point::max())
			ctx->prompt->repaint = now + LoginPrompt::retry;
		if (now >= ctx->prompt->repaint)
		{
			ctx->refresh = true;
			ctx->prompt->repaint = now + LoginPrompt::repaintInterval;
		}
		if (!ctx->refresh && !ctx->prompt->dirty && now < ctx->prompt->redraw) return TRUE;
		if (now >= ctx->prompt->redraw) ctx->prompt->cursor = !ctx->prompt->cursor;
		if (ctx->prompt->dirty) ctx->prompt->cursor = true;
		ctx->prompt->redraw = now + LoginPrompt::retry;
		current = ctx->prompt->draw(panelWidth, panelHeight);
		if (!current) return FALSE;
#else
		return FALSE;
#endif
	}
	else if (!server->pattern)
	{
		current = server->capture->latest();
		if (!current) return FALSE;
		if (!ctx->refresh && current == lastSource) return TRUE;
		lastSource = current;
		if (ctx->viewWidth != width || ctx->viewHeight != height || ctx->horizontal || ctx->vertical)
		{
			if (!scaled || scaled.use_count() > 1) scaled.swap(scaledSpare);
			if (!scaled || scaled.use_count() > 1 ||
			    scaled->width != width || scaled->height != height)
				scaled = std::make_shared<Frame>(width, height);
			const auto dstStride = scaled->stride;
			auto* dst = scaled->mutableData() + (height - ctx->viewHeight) / 2 * dstStride +
			            (width - ctx->viewWidth) / 2 * 4;
			if (ctx->horizontal || ctx->vertical)
				gst_video_scaler_2d(ctx->horizontal, ctx->vertical, GST_VIDEO_FORMAT_BGRx,
				                    const_cast<BYTE*>(current->data()), current->stride,
				                    dst, dstStride, 0, 0, ctx->viewWidth, ctx->viewHeight);
			else
				for (unsigned row = 0; row < ctx->viewHeight; ++row)
					std::memcpy(dst + static_cast<std::size_t>(row) * dstStride,
					            current->data() + static_cast<std::size_t>(row) * current->stride,
					            static_cast<std::size_t>(ctx->nativeWidth) * 4);
			current = scaled;
		}
	}
	else
	{
		if (!ctx->refresh) return TRUE;
		current = server->pattern;
	}
	const auto* pixels = current->data();
	const auto stride = current->stride;

	if (accelerated)
	{
		const bool damageDriven = server->capture && server->capture->damageDriven();
		if (!ctx->refresh && !damageDriven && previous && framesEqual(*previous, *current)) return TRUE;
		if (!ctx->video->send(current, ctx->refresh, bytes)) return FALSE;
		if (damageDriven)
			previous.reset();
		else
			previous = std::move(current);
	}
	else
	{
		// Keep each NSCodec command small even for noisy, poorly compressed content.
		const auto limit = freerdp_settings_get_uint32(settings, FreeRDP_MultifragMaxRequestSize);
		const unsigned maximum = !raw && limit >= 66000 ? 128 : 64;
		// Spread the remainder across tiles to avoid single-pixel strips at the edges.
		const auto tileSize = [maximum](unsigned size) {
			const auto count = (size + maximum - 1) / maximum;
			return (size + count - 1) / count;
		};
		const auto tileWidth = bitmap ? 64u : tileSize(width);
		const auto tileHeight = bitmap ? 64u : tileSize(height);
		const auto prevStride = previous ? previous->stride : 0u;
			// A full repaint and a panel-only repaint each form one surface frame.
			// Bitmap updates and the authenticated desktop have separate paths.
			const bool markFrame = !ctx->verified && !bitmap &&
			    freerdp_settings_get_bool(settings, FreeRDP_SurfaceFrameMarkerEnabled);
			SURFACE_FRAME_MARKER marker{};
			if (markFrame)
			{
				marker.frameAction = SURFACECMD_FRAMEACTION_BEGIN;
				marker.frameId = ++ctx->signInFrameId;
				if (!update->SurfaceFrameMarker(update->context, &marker)) return FALSE;
			}
		for (unsigned y = 0; y < height; y += tileHeight)
		{
			for (unsigned x = 0; x < width; x += tileWidth)
			{
				const auto w = std::min(tileWidth, width - x);
				const auto h = std::min(tileHeight, height - y);
				const BYTE* source = nullptr;
				unsigned pitch = stride;
				if (!ctx->verified)
				{
					const auto x0 = std::max(x, left), x1 = std::min(x + w, left + panelWidth);
					const auto y0 = std::max(y, top), y1 = std::min(y + h, top + panelHeight);
					if (!ctx->refresh && (x0 >= x1 || y0 >= y1)) continue;
					pitch = w * 4;
					tile.assign(static_cast<std::size_t>(pitch) * h, 12);
					if (x0 < x1)
						for (auto row = y0; row < y1; ++row)
							std::memcpy(tile.data() + static_cast<std::size_t>(row - y) * pitch + (x0 - x) * 4,
							            pixels + static_cast<std::size_t>(row - top) * stride + (x0 - left) * 4,
							            (x1 - x0) * 4);
					source = tile.data();
				}
				else source = pixels + static_cast<std::size_t>(y) * stride + x * 4;
				if (ctx->verified && !ctx->refresh && previous)
				{
					unsigned row = 0;
					for (; row < h; ++row)
					{
						if (std::memcmp(pixels + static_cast<std::size_t>(y + row) * stride + x * 4,
						                previous->data() + static_cast<std::size_t>(y + row) * prevStride + x * 4,
						                w * 4))
							break;
					}
					if (row == h) continue;
				}
				if (bitmap)
				{
					if (!sendBitmap(ctx, source, pitch, x, y, w, h, bytes)) return FALSE;
					continue;
				}
				Stream_ResetPosition(ctx->stream);
				if (raw)
				{
					// AVC-only peers still need a PAM screen before GPU allocation.
					const auto size = w * h * 4;
					if (!Stream_EnsureRemainingCapacity(ctx->stream, size) ||
					    !freerdp_image_copy(Stream_Buffer(ctx->stream), PIXEL_FORMAT_BGRX32, w * 4,
					                        0, 0, w, h, source, PIXEL_FORMAT_BGRX32, pitch, 0, 0,
					                        nullptr, FREERDP_FLIP_VERTICAL)) return FALSE;
					Stream_SetPosition(ctx->stream, size);
				}
				else if (!nsc_compose_message(ctx->nsc, ctx->stream, source, w, h, pitch))
					return FALSE;
				SURFACE_BITS_COMMAND cmd = {};
				cmd.cmdType = CMDTYPE_SET_SURFACE_BITS;
				cmd.destLeft = x;
				cmd.destTop = y;
				cmd.destRight = x + w;
				cmd.destBottom = y + h;
				cmd.bmp.bpp = 32;
				cmd.bmp.width = w;
				cmd.bmp.height = h;
				cmd.bmp.codecID = raw ? 0 : codec;
				cmd.bmp.bitmapDataLength = Stream_GetPosition(ctx->stream);
				cmd.bmp.bitmapData = Stream_Buffer(ctx->stream);
				bytes += cmd.bmp.bitmapDataLength;
				if (!update->SurfaceBits(update->context, &cmd)) return FALSE;
			}
		}
			if (markFrame)
			{
				marker.frameAction = SURFACECMD_FRAMEACTION_END;
				if (!update->SurfaceFrameMarker(update->context, &marker)) return FALSE;
			}
		previous = std::move(current);
	}
	if (!ctx->verified && ctx->refresh)
	{
		diag::log("full sign-in frame bytes: %llu, mode=%s, prior ack seen=%d",
		          (unsigned long long)bytes, bitmap ? "bitmap" : raw ? "raw" : "NSCodec",
		          ctx->signInAcknowledged);
		WLog_INFO(QL_LOG_TAG, "Sign-in screen sent (%llu bytes)", static_cast<unsigned long long>(bytes));
		std::fflush(stdout);
	}
#ifdef QILANTE_PAM
	if (ctx->prompt && !ctx->refresh && bytes)
		ctx->prompt->noteOnce(ctx->prompt->gotPartial, "partial panel update sent");
#endif
	ctx->refresh = false;
	return TRUE;
}

BOOL sendPointer(PeerContext* ctx, Capture* capture, bool force)
{
	if (!ctx->verified || !ctx->device || !ctx->pointer || !capture) return TRUE;
	std::uint64_t serial = 0;
	auto cur = capture->latestCursor(serial);
	if (!force && ctx->pointer->synced && serial == ctx->pointer->lastSerial) return TRUE;
	ctx->pointer->synced = true;
	ctx->pointer->lastSerial = serial;

	auto* pointer = ctx->base.update->pointer;
	if (!cur)
	{
		const POINTER_SYSTEM_UPDATE def{SYSPTR_DEFAULT};
		return pointer->PointerSystem(&ctx->base, &def);
	}
	if (!cur->visible)
	{
		const POINTER_SYSTEM_UPDATE hidden{SYSPTR_NULL};
		return pointer->PointerSystem(&ctx->base, &hidden);
	}

	const auto* settings = ctx->base.settings;
	const unsigned newCache = freerdp_settings_get_uint32(settings, FreeRDP_PointerCacheSize);
	const unsigned colorCache = freerdp_settings_get_uint32(settings, FreeRDP_ColorPointerCacheSize);
	const unsigned largeFlags = freerdp_settings_get_uint32(settings, FreeRDP_LargePointerFlag);
	const bool useNew = newCache > 0;
	const unsigned cacheLimit = std::min(useNew ? newCache : colorCache, 32u);
	if (cacheLimit == 0)
	{
		const POINTER_SYSTEM_UPDATE def{SYSPTR_DEFAULT};
		return pointer->PointerSystem(&ctx->base, &def);
	}

	auto& slots = ctx->pointer->slots;
	for (std::size_t i = 0; i < slots.size(); ++i)
	{
		if (slots[i].image && slots[i].image->equals(*cur))
		{
			slots[i].lru = ++ctx->pointer->tick;
			const POINTER_CACHED_UPDATE cached{static_cast<UINT32>(i)};
			return pointer->PointerCached(&ctx->base, &cached);
		}
	}

	std::size_t slot = 0;
	if (slots.size() < cacheLimit)
	{
		slot = slots.size();
		slots.push_back({cur, ++ctx->pointer->tick});
	}
	else
	{
		for (std::size_t i = 1; i < slots.size(); ++i)
			if (slots[i].lru < slots[slot].lru) slot = i;
		slots[slot] = {cur, ++ctx->pointer->tick};
	}

	unsigned maxDim = 32u;
	if (useNew && (largeFlags & LARGE_POINTER_FLAG_384x384))
		maxDim = 384u;
	else if (useNew && (largeFlags & LARGE_POINTER_FLAG_96x96))
		maxDim = 96u;

	unsigned w = cur->width, h = cur->height, hotX = cur->hotX, hotY = cur->hotY;
	const std::uint8_t* src = cur->pixels.data();
	std::vector<std::uint8_t> scaledPixels;
	if (w > maxDim || h > maxDim)
	{
		const unsigned longest = std::max(w, h);
		const unsigned nw = std::max(1u, w * maxDim / longest);
		const unsigned nh = std::max(1u, h * maxDim / longest);
		scaledPixels.resize(static_cast<std::size_t>(nw) * nh * 4);
		for (unsigned y = 0; y < nh; ++y)
		{
			const unsigned sy = y * h / nh;
			for (unsigned x = 0; x < nw; ++x)
			{
				const unsigned sx = x * w / nw;
				std::memcpy(scaledPixels.data() + (static_cast<std::size_t>(y) * nw + x) * 4,
				            src + (static_cast<std::size_t>(sy) * w + sx) * 4, 4);
			}
		}
		hotX = std::min(nw - 1, hotX * nw / w);
		hotY = std::min(nh - 1, hotY * nh / h);
		w = nw;
		h = nh;
		src = scaledPixels.data();
	}
	hotX = std::min(hotX, w - 1);
	hotY = std::min(hotY, h - 1);

	const unsigned andStep = (((w + 7u) / 8u) + 1u) & ~1u;
	std::vector<BYTE> andMask(static_cast<std::size_t>(andStep) * h, 0);
	std::vector<BYTE> xorMask;
	if (useNew)
	{
		const unsigned xorStep = w * 4u;
		xorMask.resize(static_cast<std::size_t>(xorStep) * h, 0);
		for (unsigned y = 0; y < h; ++y)
		{
			const unsigned dstY = h - 1 - y;
			auto* dstRow = xorMask.data() + static_cast<std::size_t>(dstY) * xorStep;
			auto* andRow = andMask.data() + static_cast<std::size_t>(dstY) * andStep;
			const auto* srcRow = src + static_cast<std::size_t>(y) * w * 4;
			for (unsigned x = 0; x < w; ++x)
			{
				const auto* px = srcRow + x * 4;
				if (px[3] == 0)
				{
					andRow[x >> 3] |= static_cast<BYTE>(0x80u >> (x & 7u));
				}
				else
				{
					dstRow[x * 4 + 0] = px[0];
					dstRow[x * 4 + 1] = px[1];
					dstRow[x * 4 + 2] = px[2];
					dstRow[x * 4 + 3] = px[3];
				}
			}
		}
		if (w > 96u || h > 96u || xorMask.size() > 65535u || andMask.size() > 65535u)
		{
			POINTER_LARGE_UPDATE large{};
			large.xorBpp = 32;
			large.cacheIndex = static_cast<UINT16>(slot);
			large.hotSpotX = static_cast<UINT16>(hotX);
			large.hotSpotY = static_cast<UINT16>(hotY);
			large.width = static_cast<UINT16>(w);
			large.height = static_cast<UINT16>(h);
			large.lengthAndMask = static_cast<UINT32>(andMask.size());
			large.lengthXorMask = static_cast<UINT32>(xorMask.size());
			large.xorMaskData = xorMask.data();
			large.andMaskData = andMask.data();
			if (!pointer->PointerLarge(&ctx->base, &large)) return FALSE;
		}
		else
		{
			POINTER_NEW_UPDATE pnew{};
			pnew.xorBpp = 32;
			pnew.colorPtrAttr.cacheIndex = static_cast<UINT16>(slot);
			pnew.colorPtrAttr.hotSpotX = static_cast<UINT16>(hotX);
			pnew.colorPtrAttr.hotSpotY = static_cast<UINT16>(hotY);
			pnew.colorPtrAttr.width = static_cast<UINT16>(w);
			pnew.colorPtrAttr.height = static_cast<UINT16>(h);
			pnew.colorPtrAttr.lengthAndMask = static_cast<UINT16>(andMask.size());
			pnew.colorPtrAttr.lengthXorMask = static_cast<UINT16>(xorMask.size());
			pnew.colorPtrAttr.xorMaskData = xorMask.data();
			pnew.colorPtrAttr.andMaskData = andMask.data();
			if (!pointer->PointerNew(&ctx->base, &pnew)) return FALSE;
		}
	}
	else
	{
		const unsigned xorStep = ((w * 3u) + 1u) & ~1u;
		xorMask.assign(static_cast<std::size_t>(xorStep) * h, 0);
		for (unsigned y = 0; y < h; ++y)
		{
			const unsigned dstY = h - 1 - y;
			auto* dstRow = xorMask.data() + static_cast<std::size_t>(dstY) * xorStep;
			auto* andRow = andMask.data() + static_cast<std::size_t>(dstY) * andStep;
			const auto* srcRow = src + static_cast<std::size_t>(y) * w * 4;
			for (unsigned x = 0; x < w; ++x)
			{
				const auto* px = srcRow + x * 4;
				if (px[3] < 128)
				{
					andRow[x >> 3] |= static_cast<BYTE>(0x80u >> (x & 7u));
				}
				else
				{
					dstRow[x * 3 + 0] = px[0];
					dstRow[x * 3 + 1] = px[1];
					dstRow[x * 3 + 2] = px[2];
				}
			}
		}
		POINTER_COLOR_UPDATE color{};
		color.cacheIndex = static_cast<UINT16>(slot);
		color.hotSpotX = static_cast<UINT16>(hotX);
		color.hotSpotY = static_cast<UINT16>(hotY);
		color.width = static_cast<UINT16>(w);
		color.height = static_cast<UINT16>(h);
		color.lengthAndMask = static_cast<UINT16>(andMask.size());
		color.lengthXorMask = static_cast<UINT16>(xorMask.size());
		color.xorMaskData = xorMask.data();
		color.andMaskData = andMask.data();
		if (!pointer->PointerColor(&ctx->base, &color)) return FALSE;
	}

	const POINTER_CACHED_UPDATE cached{static_cast<UINT32>(slot)};
	return pointer->PointerCached(&ctx->base, &cached);
}

#ifdef QILANTE_PAM
bool configureView(PeerContext* ctx)
{
	if (ctx->horizontal) gst_video_scaler_free(ctx->horizontal);
	if (ctx->vertical) gst_video_scaler_free(ctx->vertical);
	ctx->horizontal = ctx->vertical = nullptr;
	auto scaler = [](unsigned from, unsigned to) {
		return gst_video_scaler_new(GST_VIDEO_RESAMPLER_METHOD_LINEAR,
		                            GST_VIDEO_SCALER_FLAG_NONE, 2, from, to, nullptr);
	};
	// A second viewer must not resize another active client's desktop.
	ctx->viewWidth = std::max(2u, std::min(ctx->width, ctx->height * ctx->nativeWidth / ctx->nativeHeight));
	ctx->viewHeight = std::max(2u, std::min(ctx->height, ctx->width * ctx->nativeHeight / ctx->nativeWidth));
	if (ctx->viewWidth != ctx->nativeWidth && !(ctx->horizontal = scaler(ctx->nativeWidth, ctx->viewWidth)))
		return FALSE;
	if (ctx->viewHeight != ctx->nativeHeight && !(ctx->vertical = scaler(ctx->nativeHeight, ctx->viewHeight)))
		return FALSE;
	return true;
}

#ifdef QILANTE_DISP
bool resizePeer(freerdp_peer* peer, unsigned w, unsigned h, HANDLE& frameEvent)
{
	auto* ctx = reinterpret_cast<PeerContext*>(peer->context);
	auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
	auto* settings = ctx->base.settings;
	const bool gfx = ctx->video->active();
	diag::log("display resize: %ux%u -> %ux%u (%s)", ctx->width, ctx->height, w, h,
	          gfx ? "RDPGFX" : "classic");
	ctx->refresh = true;
	if (gfx)
	{
		const auto result = ctx->video->resize(w, h, server->config.bitrate);
		if (result != Video::ResizeResult::Applied)
			return result == Video::ResizeResult::Unchanged;
	}
	ctx->width = w;
	ctx->height = h;
	{
		std::lock_guard lock(server->loginLock);
		if (!server->config.currentDesktop && server->viewers.load() == 1)
		{
			// Retire the subscription before replacing the shared capture.
			server->capture->unsubscribe(frameEvent);
			frameEvent = nullptr;
			if (server->resizeDesktop(w, h, 1))
			{
				std::string error;
				if (!server->startCapture(error))
				{
					diag::log("display resize: capture restart failed");
					return false;
				}
			}
		}
		ctx->nativeWidth = server->nativeWidth;
		ctx->nativeHeight = server->nativeHeight;
		if (!configureView(ctx)) return false;
	}
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, w) ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, h)) return false;
	ctx->pointer->reset();
	return gfx || ctx->base.update->DesktopResize(&ctx->base);
}
#endif

#endif

BOOL peerCapabilities(freerdp_peer* peer)
{
	WINPR_ASSERT(peer);
	WINPR_ASSERT(peer->context);

	rdpSettings* settings = peer->context->settings;
	WINPR_ASSERT(settings);

	const auto* user = freerdp_settings_get_string(settings, FreeRDP_Username);
	const auto* password = freerdp_settings_get_string(settings, FreeRDP_Password);
	auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
	if (server->config.verbose)
		WLog_INFO(QL_LOG_TAG, "Client Info: username %s, password %s",
		          user && *user ? "present" : "absent", password && *password ? "present" : "absent");
	auto* ctx = reinterpret_cast<PeerContext*>(peer->context);
	// Client Core Data can lower ColorDepth after peer initialization.
	// Advertise the actual NSCodec surface depth in Demand Active, including
	// when activation starts at the PAM prompt instead of the desktop.
	if (!server->config.bitmapDepth && !ctx->verified && !ctx->width)
	{
		const auto requested = freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth);
		if (!freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth, 32)) return FALSE;
		if (server->config.verbose)
			WLog_INFO(QL_LOG_TAG, "Client requested %u bpp, advertising 32 bpp for NSCodec", requested);
	}
#ifdef QILANTE_PAM
	if (ctx->prompt && !ctx->prompt->submitted)
		return freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, ctx->width) &&
		       freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, ctx->height);
#endif
	if (!ctx->verified)
	{
		if (!ctx->width)
		{
			ctx->width = ctx->nativeWidth = server->config.width;
			ctx->height = ctx->nativeHeight = server->config.height;
		}
#ifdef QILANTE_PAM
		if (server->config.pam)
		{
			const auto w = ctx->prompt ? ctx->desktopWidth : freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
			const auto h = ctx->prompt ? ctx->desktopHeight : freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
			if (!ctx->prompt && w >= 64 && w <= 8192 && h >= 64 && h <= 8192)
			{
				ctx->width = w;
				ctx->height = h;
			}
			if (ctx->prompt)
			{
				user = ctx->prompt->username.c_str();
				password = ctx->prompt->password;
			}
			if (!user || !*user || !password || !*password)
			{
				if (!ctx->prompt)
				{
					freerdp_settings_set_string(settings, FreeRDP_Password, nullptr);
					ctx->prompt = new LoginPrompt(freerdp_settings_get_uint32(settings, FreeRDP_KeyboardLayout), user);
					// Keep the real monitor array intact, but do not advertise its
					// geometry alongside the temporary single-screen login surface.
					ctx->desktopWidth = ctx->width;
					ctx->desktopHeight = ctx->height;
					ctx->monitorLayout = freerdp_settings_get_bool(settings, FreeRDP_SupportMonitorLayoutPdu);
					if (!freerdp_settings_set_bool(settings, FreeRDP_SupportMonitorLayoutPdu, FALSE)) return FALSE;
					ctx->width = PeerContext::loginWidth;
					ctx->height = PeerContext::loginHeight;
					diag::log("sign-in prompt created for client %ux%u at %u,%u", w, h,
					          ctx->promptLeft, ctx->promptTop);
					WLog_INFO(QL_LOG_TAG, "Client %ux%u, monitors %u, sign-in at %u,%u", w, h,
					          freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount),
					          ctx->promptLeft, ctx->promptTop);
				}
				return freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, ctx->width) &&
				       freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, ctx->height);
			}
			if (ctx->prompt)
			{
				ctx->width = ctx->desktopWidth;
				ctx->height = ctx->desktopHeight;
				if (!freerdp_settings_set_bool(settings, FreeRDP_SupportMonitorLayoutPdu, ctx->monitorLayout))
					return FALSE;
			}
			std::unique_lock lock(server->loginLock, std::try_to_lock);
			if (!lock.owns_lock())
			{
				diag::log("sign-in: login lock busy");
				return FALSE;
			}
			diag::log("PAM authentication started");
			const int pid = server->session.authenticate(user, password, peer->hostname, ctx->width, ctx->height);
			delete ctx->prompt;
			ctx->prompt = nullptr;
			freerdp_settings_set_string(settings, FreeRDP_Password, nullptr);
			if (pid <= 0)
			{
				diag::log("PAM login denied");
				WLog_WARN(QL_LOG_TAG, "PAM login denied or session unavailable");
				return FALSE;
			}
			diag::log("PAM authentication succeeded");
			if (!server->config.currentDesktop && server->desktopStarted)
				server->resizeDesktop(ctx->width, ctx->height);
			if (!server->capture)
			{
				if (server->config.currentDesktop)
				{
					if (!server->config.currentWayland && !currentDisplaySize(server->nativeWidth, server->nativeHeight))
					{
						WLog_ERR(QL_LOG_TAG, "Cannot open the current local X11 display");
						return FALSE;
					}
				}
				else if (!server->desktopStarted)
				{
					server->nativeWidth = ctx->width;
					server->nativeHeight = ctx->height;
					server->desktopStarted = true;
				}
				if (!server->config.currentDesktop) setSessionCompositor(pid);
				std::string error;
				if (!server->startCapture(error))
				{
					WLog_ERR(QL_LOG_TAG, "PAM desktop startup failed: %s", error.c_str());
					return FALSE;
				}
			}
			ctx->nativeWidth = server->nativeWidth;
			ctx->nativeHeight = server->nativeHeight;
			WLog_INFO(QL_LOG_TAG, "Client requested %ux%u, source %ux%u, RDP %ux%u",
			          w, h, ctx->nativeWidth, ctx->nativeHeight, ctx->width, ctx->height);
			if (!configureView(ctx)) return FALSE;
			++server->viewers;
		}
		else
#endif
		if (!user || !password || !server->authenticator.verify(user, password))
		{
			diag::log("credentials rejected");
			WLog_WARN(QL_LOG_TAG, "missing or incorrect credentials");
			return FALSE;
		}
		if (!server->config.pam)
		{
			ctx->viewWidth = ctx->width;
			ctx->viewHeight = ctx->height;
		}
		diag::log("peer verified at %ux%u", ctx->width, ctx->height);
		ctx->verified = true;
	}
	return freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, ctx->width) &&
	       freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, ctx->height);
}

BOOL peerActivate(freerdp_peer* peer)
{
	auto* ctx = reinterpret_cast<PeerContext*>(peer->context);
	const auto& config = static_cast<ServerRuntime*>(peer->ContextExtra)->config;
#ifdef QILANTE_PAM
	if (ctx->prompt)
	{
		auto* input = ctx->base.input;
		input->MouseEvent = [](rdpInput* in, UINT16 flags, UINT16 x, UINT16 y) -> BOOL {
			auto* view = reinterpret_cast<PeerContext*>(in->context);
			if (view->prompt && (flags & PTR_FLAGS_BUTTON1) && (flags & PTR_FLAGS_DOWN))
				view->prompt->noteOnce(view->prompt->gotMouse, "click");
			if (view->prompt && (flags & PTR_FLAGS_BUTTON1) && (flags & PTR_FLAGS_DOWN) &&
			    x >= view->promptLeft && y >= view->promptTop)
			{
				const auto px = (x - view->promptLeft) * 460 / std::min(view->width, 460u);
				const auto py = (y - view->promptTop) * 180 / std::min(view->height, 180u);
				if (px < 460 && py >= 43 && py <= 125) view->prompt->focus(py < 84);
			}
			return TRUE;
		};
		input->KeyboardEvent = [](rdpInput* in, UINT16 flags, UINT8 code) -> BOOL {
			auto* prompt = reinterpret_cast<PeerContext*>(in->context)->prompt;
			if (prompt) prompt->noteOnce(prompt->gotKey, "keyboard input");
			if (prompt) prompt->key(code, flags & KBD_FLAGS_EXTENDED, flags & KBD_FLAGS_RELEASE);
			return TRUE;
		};
		input->UnicodeKeyboardEvent = [](rdpInput* in, UINT16 flags, UINT16 code) -> BOOL {
			auto* prompt = reinterpret_cast<PeerContext*>(in->context)->prompt;
			if (prompt) prompt->noteOnce(prompt->gotUnicode, "Unicode input");
			if (prompt && !(flags & KBD_FLAGS_RELEASE)) prompt->character(code);
			return TRUE;
		};
		input->SynchronizeEvent = [](rdpInput* in, UINT32 flags) -> BOOL {
			auto* prompt = reinterpret_cast<PeerContext*>(in->context)->prompt;
			if (prompt) prompt->noteOnce(prompt->gotSync, "keyboard sync");
			if (prompt) prompt->sync(flags & KBD_SYNC_CAPS_LOCK, flags & KBD_SYNC_NUM_LOCK);
			return TRUE;
		};
		diag::log("activation: sign-in panel %ux%u at %u,%u",
			  ctx->width, ctx->height, ctx->promptLeft, ctx->promptTop);
		diag::log("sign-in: frame markers=%d ack window=%u",
		          !config.bitmapDepth && freerdp_settings_get_bool(ctx->base.settings, FreeRDP_SurfaceFrameMarkerEnabled),
		          freerdp_settings_get_uint32(ctx->base.settings, FreeRDP_FrameAcknowledge));
		ctx->refresh = true;
		ctx->paused = false;
		return TRUE;
	}
#endif
	if (!ctx->verified) return FALSE;
	if (ctx->device) resetInput(ctx->device);
	if (config.control && !ctx->device)
	{
		auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
		ctx->device = openVirtualInput(config.currentDesktop, config.currentWayland ? server->capture.get() : nullptr);
		if (!ctx->device) return FALSE;
		ctx->base.input->MouseEvent = [](rdpInput* in, UINT16 flags, UINT16 x, UINT16 y) {
			auto* view = reinterpret_cast<PeerContext*>(in->context);
			return pointerEvent(view->device, flags, view->mapX(x), view->mapY(y));
		};
		ctx->base.input->ExtendedMouseEvent = [](rdpInput* in, UINT16 flags, UINT16 x, UINT16 y) {
			auto* view = reinterpret_cast<PeerContext*>(in->context);
			return extendedPointerEvent(view->device, flags, view->mapX(x), view->mapY(y));
		};
		ctx->base.input->UnicodeKeyboardEvent = [](rdpInput* in, UINT16 flags, UINT16 code) {
			return unicodeEvent(reinterpret_cast<PeerContext*>(in->context)->device, flags, code);
		};
		ctx->base.input->SynchronizeEvent = [](rdpInput* in, UINT32) -> BOOL {
			resetInput(reinterpret_cast<PeerContext*>(in->context)->device);
			return TRUE;
		};
		WLog_INFO(QL_LOG_TAG, "Desktop keyboard and pointer enabled");
		ctx->base.input->KeyboardEvent = [](rdpInput* in, UINT16 flags, UINT8 code) {
			return keyEvent(reinterpret_cast<PeerContext*>(in->context)->device, flags, code);
		};
	}
	diag::log("activation: desktop %ux%u, view %ux%u, native %ux%u",
	          ctx->width, ctx->height, ctx->viewWidth, ctx->viewHeight,
	          ctx->nativeWidth, ctx->nativeHeight);
	if (ctx->pointer) ctx->pointer->reset();
	ctx->refresh = true;
	ctx->paused = false;
	return TRUE;
}

BOOL refreshRect(rdpContext* context, BYTE, const RECTANGLE_16*)
{
	diag::log("refresh requested");
	reinterpret_cast<PeerContext*>(context)->refresh = true;
	return TRUE;
}

BOOL suppressOutput(rdpContext* context, BYTE allow, const RECTANGLE_16*)
{
	auto* ctx = reinterpret_cast<PeerContext*>(context);
	if (!allow) resetInput(ctx->device);
	diag::log("output suppress: %s", allow ? "allow" : "suppress");
	ctx->paused = !allow;
	ctx->refresh = true;
	return TRUE;
}

/**
 * Per-peer worker thread.
 *
 * WINAPI is intentionally omitted: it expands to nothing outside Windows, so
 * the signature still matches LPTHREAD_START_ROUTINE on every supported
 * platform without depending on WinPR's macro being visible here.
 */
DWORD peerThreadMain(LPVOID arg)
{
	freerdp_peer* peer = static_cast<freerdp_peer*>(arg);
	if (!peer)
		return 0;

	diag::log("peer start");
	auto* server = static_cast<ServerRuntime*>(peer->ContextExtra);
	if (!server)
	{
		freerdp_peer_free(peer);
		return 0;
	}

	tracePeerTls = server->config.verbose;
	if (!peerInit(peer))
	{
		diag::log("peer initialization failed");
		WLog_ERR(QL_LOG_TAG, "peer context initialization failed");
		freerdp_peer_free(peer);
		return 0;
	}

	WINPR_ASSERT(peer->context);
	rdpSettings* settings = peer->context->settings;
	WINPR_ASSERT(settings);

	/* --- TLS material --------------------------------------------------- */
	{
		rdpCertificate* cert = freerdp_certificate_new_from_file(server->config.certificateFile.c_str());
		if (!cert)
		{
			WLog_ERR(QL_LOG_TAG, "failed to load certificate '%s'",
			         server->config.certificateFile.c_str());
			failPeer(peer);
			return 0;
		}

		rdpPrivateKey* key = freerdp_key_new_from_file_enc(server->config.privateKeyFile.c_str(),
		                                                   nullptr);
		if (!key)
		{
			WLog_ERR(QL_LOG_TAG, "failed to load private key '%s'",
			         server->config.privateKeyFile.c_str());
			freerdp_certificate_free(cert);
			failPeer(peer);
			return 0;
		}

		if (!freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1) ||
		    !freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1))
		{
			WLog_ERR(QL_LOG_TAG, "failed to attach certificate/key to settings");
			freerdp_key_free(key);
			failPeer(peer);
			return 0;
		}
	}

	/* --- Security ------------------------------------------------------- */
	// OpenSSL 3 requires level zero for pre-1.2 handshake signatures.
	// Restrict the compatibility profile to authenticated AES cipher suites.
	if (server->config.legacyTls &&
	    (!freerdp_settings_set_uint16(settings, FreeRDP_TLSMinVersion, TLS1_VERSION) ||
	     !freerdp_settings_set_uint32(settings, FreeRDP_TlsSecLevel, FREERDP_TLS_SECLEVEL_0) ||
	     !freerdp_settings_set_string(settings, FreeRDP_AllowedTlsCiphers,
	         "ECDHE-RSA-AES128-GCM-SHA256:ECDHE-RSA-AES256-GCM-SHA384:"
	         "ECDHE-RSA-AES128-SHA:ECDHE-RSA-AES256-SHA:AES128-SHA:AES256-SHA")))
	{
		WLog_ERR(QL_LOG_TAG, "failed to configure legacy TLS");
		failPeer(peer);
		return 0;
	}

	if ((server->config.pam && !freerdp_settings_set_uint16(settings, FreeRDP_TLSMinVersion, TLS1_2_VERSION)) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE))
	{
		WLog_ERR(QL_LOG_TAG, "failed to configure security settings");
		failPeer(peer);
		return 0;
	}

	if (!freerdp_settings_set_uint32(settings, FreeRDP_EncryptionLevel,
	                                 ENCRYPTION_LEVEL_CLIENT_COMPATIBLE))
	{
		WLog_ERR(QL_LOG_TAG, "failed to configure encryption level");
		failPeer(peer);
		return 0;
	}

	const bool control = server->config.control;
	const bool unicode = control && (server->config.currentWayland ||
	    (!server->config.currentDesktop && (server->config.pam ||
	        (server->capture && server->capture->supportsUnicode()))));
	if (!freerdp_settings_set_bool(settings, FreeRDP_UnicodeInput, unicode) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_HasHorizontalWheel, control) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_HasExtendedMouseEvent, control))
	{
		failPeer(peer);
		return 0;
	}

	bool needChannels = server->config.nvenc;
#if defined(QILANTE_DISP) && defined(QILANTE_PAM)
	needChannels = needChannels || server->displayControl;
#endif
	if (needChannels && !server->pattern)
		reinterpret_cast<PeerContext*>(peer->context)->video = new Video(peer->context, server->config.nvenc);
	if (server->config.nvenc && !server->pattern)
	{
		if (!freerdp_settings_set_bool(settings, FreeRDP_SupportGraphicsPipeline, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxH264, TRUE))
		{
			failPeer(peer);
			return 0;
		}
	}

	/* --- Desktop geometry / codecs -------------------------------------- */
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, server->config.width) ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, server->config.height) ||
	    !freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth,
	                                 server->config.bitmapDepth ? server->config.bitmapDepth : 32) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_NSCodec, !server->config.bitmapDepth) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, FALSE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_SuppressOutput, TRUE) ||
	    !freerdp_settings_set_bool(settings, FreeRDP_RefreshRect, TRUE))
	{
		WLog_ERR(QL_LOG_TAG, "failed to configure desktop settings");
		failPeer(peer);
		return 0;
	}

	peer->Capabilities = peerCapabilities;
	peer->PostConnect = [](freerdp_peer* p) -> BOOL {
		const auto bitmap = static_cast<ServerRuntime*>(p->ContextExtra)->config.bitmapDepth;
		const auto depth = freerdp_settings_get_uint32(p->context->settings, FreeRDP_ColorDepth);
		if (bitmap && ((depth != 16 && depth != 24) || depth > bitmap))
		{
			WLog_ERR(QL_LOG_TAG, "Incompatible bitmap depth: %u", depth);
			return FALSE;
		}
		auto* view = reinterpret_cast<PeerContext*>(p->context);
		WLog_INFO(QL_LOG_TAG, "Display mode: %s, %u bpp, %ux%u",
		          bitmap ? "bitmap" : view->video && view->video->pending() ? "negotiating RDPGFX" : "NSCodec", depth, view->width, view->height);
		return bitmap || freerdp_settings_get_bool(p->context->settings, FreeRDP_NSCodec) ||
		       (view->video && view->video->pending() && freerdp_settings_get_bool(p->context->settings, FreeRDP_SupportGraphicsPipeline));
	};
	peer->Activate = peerActivate;
	peer->context->update->RefreshRect = refreshRect;
	peer->context->update->SuppressOutput = suppressOutput;
	peer->context->update->SurfaceFrameAcknowledge = [](rdpContext* context, UINT32 id) -> BOOL {
		auto* view = reinterpret_cast<PeerContext*>(context);
		// Acknowledgements are optional. Never delay sign-in waiting for one.
		if (!view->signInAcknowledged && id && id <= view->signInFrameId)
		{
			view->signInAcknowledged = true;
			diag::log("sign-in: first surface frame acknowledged");
		}
		return TRUE;
	};

	if (!peer->Initialize(peer))
	{
		diag::log("peer initialization failed");
		WLog_ERR(QL_LOG_TAG, "peer initialize failed");
		failPeer(peer);
		return 0;
	}

	auto* ctx = reinterpret_cast<PeerContext*>(peer->context);
	WINPR_ASSERT(ctx);

	bool firstVerifiedFrame = false;
	std::unique_ptr<Sound> sound;
	std::shared_ptr<const Frame> previous;
	std::shared_ptr<const Frame> lastSource;
	std::shared_ptr<Frame> scaled, scaledSpare;
	std::vector<std::uint8_t> tile;
	HANDLE frameEvent = nullptr;
	using Clock = std::chrono::steady_clock;
	auto next = Clock::now();
	auto report = next;
	uint64_t totalBytes = 0, frames = 0, workUs = 0;
	while (server->running.load(std::memory_order_acquire))
	{
		HANDLE handles[32] = {};
		DWORD count = 0;

		const DWORD got = peer->GetEventHandles(peer, handles, 28);
		if (got == 0)
		{
			WLog_ERR(QL_LOG_TAG, "failed to obtain peer event handles");
			break;
		}
		count += got;

#ifdef QILANTE_PAM
		if (ctx->prompt)
		{
			if (ctx->prompt->cancelled || Clock::now() >= ctx->prompt->deadline)
			{
				diag::log("sign-in: %s", ctx->prompt->cancelled ? "cancelled" : "deadline exceeded");
				break;
			}
			if (ctx->prompt->submitted)
			{
				diag::log("sign-in: submitted");
				const bool resize = ctx->width != ctx->desktopWidth || ctx->height != ctx->desktopHeight;
				// DesktopResize re-enters peerCapabilities and then peerActivate.
				// Do not send desktop pixels until the client confirms the new size.
				if (!peerCapabilities(peer) || !ctx->verified ||
				    !(resize ? ctx->base.update->DesktopResize(&ctx->base) : peerActivate(peer)))
				{
					diag::log("sign-in: desktop transition failed");
					break;
				}
				previous.reset();
				if (resize) continue;
			}
		}
#endif
		if (ctx->verified && ctx->clipboard) ctx->clipboard->attach();
		if (ctx->clipboard) ctx->clipboard->poll();
		if (ctx->verified && server->config.audio && peer->activated) {
			if (!sound) sound = std::make_unique<Sound>(peer);
			sound->attach();
			sound->pump();
		}
		if (ctx->verified && server->capture && !frameEvent)
			frameEvent = server->capture->subscribe();
		if (ctx->video && peer->activated && peer->connected)
		{
#if defined(QILANTE_DISP) && defined(QILANTE_PAM)
			if (server->displayControl && freerdp_settings_get_uint32(ctx->base.settings, FreeRDP_MonitorCount) <= 1)
			{
				if (!ctx->video->pollDisplay()) break;
				unsigned w, h;
				if (ctx->prompt)
				{
					if (ctx->video->takeLayout(w, h))
					{
						ctx->desktopWidth = w;
						ctx->desktopHeight = h;
						diag::log("sign-in: queued desktop size %ux%u", w, h);
					}
				}
				else if (!ctx->video->pending() && ctx->video->takeLayout(w, h) &&
				         (ctx->width != w || ctx->height != h))
				{
					previous.reset();
					lastSource.reset();
					scaled.reset();
					scaledSpare.reset();
					if (!resizePeer(peer, w, h, frameEvent)) break;
					continue;
				}
			}
#endif
			if (ctx->verified && !ctx->video->poll(ctx->width, ctx->height, server->config.bitrate, ctx->refresh)) break;
			count += ctx->video->eventHandles(handles + count, 31 - count);
		}
		DWORD timeout = 1000;
		if (peer->activated && peer->connected && !ctx->paused && (ctx->refresh || !server->pattern))
		{
			const bool negotiating = ctx->video && ctx->verified && ctx->video->pending();
			const bool gpu = ctx->video && ctx->video->active();
			const bool throttled = gpu && ctx->video->congested();
			const bool promptDirty =
#ifdef QILANTE_PAM
			    !ctx->verified && ctx->prompt && ctx->prompt->dirty;
#else
			    false;
#endif
			const auto now = Clock::now();
			const bool wantFrame = !negotiating && !throttled && (now >= next || ctx->refresh || promptDirty);
			if (wantFrame && frameEvent) ResetEvent(frameEvent);
			if (!sendPointer(ctx, ctx->verified ? server->capture.get() : nullptr, wantFrame && ctx->refresh))
			{
				WLog_WARN(QL_LOG_TAG, "Pointer update failed");
				break;
			}
			if (wantFrame)
			{
				const auto start = now;
				std::uint64_t bytes = 0;
				if (!sendFrame(peer, previous, lastSource, scaled, scaledSpare, tile, bytes))
				{
					diag::log("display update failed (%s)", gpu ? "NVENC" : "CPU");
					WLog_WARN(QL_LOG_TAG, "Display update failed (%s)", gpu ? "NVENC" : "CPU");
					break;
				}
				if (ctx->verified && bytes && !firstVerifiedFrame)
				{
					firstVerifiedFrame = true;
					diag::log("first verified frame: %llu bytes, %ux%u",
					          (unsigned long long)bytes, ctx->width, ctx->height);
				}
				if (bytes)
				{
					if (server->config.verbose)
					{
						++frames;
						totalBytes += bytes;
						workUs += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
						const double seconds = std::chrono::duration<double>(start - report).count();
						if (seconds >= 3)
						{
								diag::log("stream %s: %.1f fps, %.2f Mbps payload, %.2f ms/frame",
								          gpu ? "NVENC" : "CPU", frames / seconds,
								          totalBytes * 8e-6 / seconds, workUs * .001 / frames);
							g_message("Stream %s: %.1f fps, %.2f Mbps payload, %.2f ms/frame",
							          gpu ? "NVENC" : "CPU", frames / seconds, totalBytes * 8e-6 / seconds, workUs * .001 / frames);
							frames = totalBytes = workUs = 0;
							report = start;
						}
					}
					if (gpu)
						// Slightly under 16.67 ms so a 60 Hz capture source is never
						// delayed by WaitForMultipleObjects 1 ms timer quantization.
						next = start + std::chrono::microseconds(15000);
					else
						next = start + std::chrono::microseconds(std::max<std::uint64_t>(34000, bytes / 20));
				}
				else if (!ctx->verified)
				{
					next = start + std::chrono::milliseconds(50);
				}
			}
			const bool stillNegotiating = ctx->video && ctx->verified && ctx->video->pending();
			const bool stillThrottled = ctx->video && ctx->video->active() && ctx->video->congested();
			if (stillNegotiating)
				timeout = 50;
			else if (stillThrottled)
				timeout = 50;
			else if (ctx->verified && !server->pattern)
			{
				const auto after = Clock::now();
				if (after >= next)
				{
					if (frameEvent && count < 32) handles[count++] = frameEvent;
					timeout = 1000;
				}
				else
				{
					auto remaining = std::chrono::ceil<std::chrono::milliseconds>(next - after);
					timeout = std::clamp<long long>(remaining.count(), 1, 1000);
				}
			}
			else
			{
				auto remaining = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now());
				timeout = std::clamp<long long>(remaining.count(), 1, 1000);
			}
		}
		if (sound && sound->active() && timeout > 10) timeout = 10;
		const DWORD status = WaitForMultipleObjects(count, handles, FALSE, timeout);
		if (status == WAIT_FAILED)
		{
			WLog_ERR(QL_LOG_TAG, "WaitForMultipleObjects failed");
			break;
		}

		if (status == WAIT_TIMEOUT)
			continue;

		if (status < WAIT_OBJECT_0 + got)
		{
			WINPR_ASSERT(peer->CheckFileDescriptor);
			if (!peer->CheckFileDescriptor(peer))
			{
				diag::log("peer I/O ended: active=%d verified=%d FreeRDP=0x%08x",
				          !!peer->activated, ctx->verified, (unsigned)freerdp_get_last_error(peer->context));
				break;
			}
		}
	}

	if (frameEvent)
	{
		if (server->capture) server->capture->unsubscribe(frameEvent);
		else CloseHandle(frameEvent);
	}

	sound.reset();
	diag::log("peer disconnected");
	WLog_INFO(QL_LOG_TAG, "peer disconnected");

	WINPR_ASSERT(peer->Disconnect);
	peer->Disconnect(peer);


	freerdp_peer_context_free(peer);
	freerdp_peer_free(peer);
	return 0;
}

BOOL peerAccepted(freerdp_listener* listener, freerdp_peer* peer)
{
	WINPR_ASSERT(listener);
	WINPR_ASSERT(peer);

	auto* server = static_cast<ServerRuntime*>(listener->info);
	WINPR_ASSERT(server);

	peer->ContextExtra = server;

	HANDLE thread = CreateThread(nullptr, 0, peerThreadMain, peer, 0, nullptr);
	if (!thread)
	{
		WLog_ERR(QL_LOG_TAG, "failed to create peer thread");
		return FALSE;
	}

	CloseHandle(thread);
	return TRUE;
}

} // namespace

RdpServer::RdpServer(const Config& config) : impl_(std::make_unique<Impl>(config))
{
}

RdpServer::~RdpServer()
{
	stop();

	if (impl_->listener)
	{
		if (impl_->listener->Close)
			impl_->listener->Close(impl_->listener);

		freerdp_listener_free(impl_->listener);
		impl_->listener = nullptr;
	}

	if (impl_->socketsStarted)
	{
		WSACleanup();
		impl_->socketsStarted = false;
	}
}

bool RdpServer::start(std::string& error)
{
	Impl* impl = impl_.get();

	if (!impl->config.pam && !impl->authenticator.hasCredentials())
	{
		error = "no credentials configured";
		return false;
	}

#ifdef QILANTE_PAM
	if (impl->config.pam && !impl->session.start(impl->config, error)) return false;
#endif

	bool channels = impl->config.nvenc;
#if defined(QILANTE_DISP) && defined(QILANTE_PAM)
	channels = channels || impl->config.pam;
#endif
	const bool channelsReady = channels && Video::initialize();
#if defined(QILANTE_DISP) && defined(QILANTE_PAM)
	impl->displayControl = impl->config.pam && channelsReady;
#endif
	if (impl->config.nvenc && !channelsReady)
	{
		error = "NVENC requires FreeRDP with RDPGFX server support. Use the host build or omit --nvenc";
		return false;
	}
	if (!winpr_InitializeSSL(WINPR_SSL_INIT_DEFAULT))
	{
		error = "winpr_InitializeSSL failed";
		return false;
	}

	if (impl->config.legacyTls)
		WLog_WARN(QL_LOG_TAG, "Legacy TLS enabled: deprecated protocols and reduced security for all clients");
	if (impl->config.verbose)
	{
		static const int index = SSL_CTX_get_ex_new_index(0, nullptr, traceContext, nullptr, nullptr);
		if (index < 0)
			WLog_WARN(QL_LOG_TAG, "Could not enable TLS tracing");
	}

	// Defer all graphics allocation in PAM mode until the first successful login.
	if (!impl->config.pam)
	{
		if (impl->config.share || impl->config.demo || impl->config.virtualDesktop)
		{
			if (!impl->startCapture(error)) return false;
		}
		else
		{
			graphics::TestPattern rgb(impl->config.width, impl->config.height);
			auto frame = std::make_shared<Frame>(rgb.width(), rgb.height());
			const auto* src = rgb.data();
			auto* dst = frame->mutableData();
			const std::size_t pixels = static_cast<std::size_t>(rgb.width()) * rgb.height();
			for (std::size_t i = 0; i < pixels; ++i)
			{
				dst[i * 4 + 0] = src[i * 3 + 2];
				dst[i * 4 + 1] = src[i * 3 + 1];
				dst[i * 4 + 2] = src[i * 3 + 0];
				dst[i * 4 + 3] = 0xff;
			}
			impl->pattern = std::move(frame);
		}
	}

	impl->listener = freerdp_listener_new();
	if (!impl->listener)
	{
		error = "freerdp_listener_new failed";
		return false;
	}

	impl->listener->info = impl;
	impl->listener->PeerAccepted = peerAccepted;

	WSADATA wsaData = {};
	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
	{
		freerdp_listener_free(impl->listener);
		impl->listener = nullptr;
		error = "WSAStartup failed";
		return false;
	}

	impl->socketsStarted = true;

	if (!impl->listener->Open)
	{
		freerdp_listener_free(impl->listener);
		impl->listener = nullptr;
		error = "listener does not provide an Open() implementation";
		return false;
	}

	if (!impl->listener->Open(impl->listener, impl->config.address.c_str(), impl->config.port))
	{
		const int savedErrno = errno;

		freerdp_listener_free(impl->listener);
		impl->listener = nullptr;

		error = "failed to bind " + impl->config.address + ":" + std::to_string(impl->config.port);

		if (savedErrno == EACCES || savedErrno == EPERM)
			error += " (permission denied, try a different port)";
		else if (savedErrno == EADDRINUSE)
			error += " (address already in use: pick another port with --port)";
		else
			error += " (" + std::string(strerror(savedErrno)) + ")";

		return false;
	}

	impl->running.store(true, std::memory_order_release);

	diag::log("listening on port %u", static_cast<unsigned>(impl->config.port));
	WLog_INFO(QL_LOG_TAG, "listening on %s:%u", impl->config.address.c_str(),
	          static_cast<unsigned>(impl->config.port));

	return true;
}

int RdpServer::run()
{
	Impl* impl = impl_.get();
	WINPR_ASSERT(impl->listener);

	WLog_INFO(QL_LOG_TAG, "entering listener loop");

	int result = 0;

	while (impl->running.load(std::memory_order_acquire))
	{
		HANDLE handles[32] = {};
		DWORD count = 0;

		WINPR_ASSERT(impl->listener->GetEventHandles);
		const DWORD got = impl->listener->GetEventHandles(impl->listener, handles, 32);
		if (got == 0)
		{
			WLog_ERR(QL_LOG_TAG, "listener returned no event handles");
			result = 1;
			break;
		}
		count += got;

		const DWORD status = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
		if (status == WAIT_FAILED)
		{
			WLog_ERR(QL_LOG_TAG, "listener wait failed");
			break;
		}

		WINPR_ASSERT(impl->listener->CheckFileDescriptor);
		if (!impl->listener->CheckFileDescriptor(impl->listener))
		{
			WLog_ERR(QL_LOG_TAG, "listener check failed");
			result = 1;
			break;
		}
	}

	return result;
}

void RdpServer::stop()
{
	Impl* impl = impl_.get();
	impl->running.store(false, std::memory_order_release);
}

} // namespace qilantep
