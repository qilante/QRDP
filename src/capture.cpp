#include "plasma.h"
#include "capture.h"
#include "config.h"
#include <gio/gio.h>
#include <gst/video/video.h>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#include <winpr/synch.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <unistd.h>

namespace qilantep
{
namespace
{
constexpr auto service = "org.freedesktop.portal.Desktop";
constexpr auto path = "/org/freedesktop/portal/desktop";
constexpr auto iface = "org.freedesktop.portal.ScreenCast";

constexpr auto remote = "org.freedesktop.portal.RemoteDesktop";

std::uint64_t hashCursor(const CursorImage& c)
{
	std::uint64_t h = 14695981039346656037ull;
	auto mix = [&h](std::uint64_t v) {
		h ^= v;
		h *= 1099511628211ull;
	};
	mix(c.visible ? 1u : 0u);
	mix(c.width);
	mix(c.height);
	mix(c.hotX);
	mix(c.hotY);
	for (std::uint8_t byte : c.pixels)
		mix(byte);
	return h;
}

void finalizeCursor(CursorImage& c, bool assumePremultiplied)
{
	const std::size_t count = static_cast<std::size_t>(c.width) * c.height;
	if (!c.visible || !c.width || !c.height || c.pixels.size() < count * 4)
	{
		c.visible = false;
		c.width = c.height = c.hotX = c.hotY = 0;
		c.pixels.clear();
		c.hash = hashCursor(c);
		return;
	}
	bool hasOpaque = false;
	bool premultiplied = assumePremultiplied;
	for (std::size_t i = 0; i < count; ++i)
	{
		const auto* p = c.pixels.data() + i * 4;
		if (p[3] > 0) hasOpaque = true;
		if (premultiplied && (p[0] > p[3] || p[1] > p[3] || p[2] > p[3]))
			premultiplied = false;
	}
	if (!hasOpaque)
	{
		c.visible = false;
		c.width = c.height = c.hotX = c.hotY = 0;
		c.pixels.clear();
		c.hash = hashCursor(c);
		return;
	}
	if (premultiplied)
	{
		for (std::size_t i = 0; i < count; ++i)
		{
			auto* p = c.pixels.data() + i * 4;
			const unsigned a = p[3];
			if (a == 0)
			{
				p[0] = p[1] = p[2] = 0;
			}
			else if (a < 255)
			{
				p[0] = static_cast<std::uint8_t>(std::min(255u, (unsigned(p[0]) * 255u + a / 2u) / a));
				p[1] = static_cast<std::uint8_t>(std::min(255u, (unsigned(p[1]) * 255u + a / 2u) / a));
				p[2] = static_cast<std::uint8_t>(std::min(255u, (unsigned(p[2]) * 255u + a / 2u) / a));
			}
		}
	}
	else
	{
		for (std::size_t i = 0; i < count; ++i)
		{
			auto* p = c.pixels.data() + i * 4;
			if (p[3] == 0) p[0] = p[1] = p[2] = 0;
		}
	}
	c.hotX = std::min(c.hotX, c.width - 1);
	c.hotY = std::min(c.hotY, c.height - 1);
	c.hash = hashCursor(c);
}

bool convertRowToBgrx(std::uint8_t* dst, const std::uint8_t* src, unsigned width, uint32_t fmt)
{
	switch (fmt)
	{
	case SPA_VIDEO_FORMAT_BGRx:
	case SPA_VIDEO_FORMAT_BGRA:
		std::memcpy(dst, src, static_cast<std::size_t>(width) * 4);
		return true;
	case SPA_VIDEO_FORMAT_RGBx:
	case SPA_VIDEO_FORMAT_RGBA:
		for (unsigned x = 0; x < width; ++x)
		{
			dst[x * 4 + 0] = src[x * 4 + 2];
			dst[x * 4 + 1] = src[x * 4 + 1];
			dst[x * 4 + 2] = src[x * 4 + 0];
			dst[x * 4 + 3] = 0xff;
		}
		return true;
	case SPA_VIDEO_FORMAT_RGB:
		for (unsigned x = 0; x < width; ++x)
		{
			dst[x * 4 + 0] = src[x * 3 + 2];
			dst[x * 4 + 1] = src[x * 3 + 1];
			dst[x * 4 + 2] = src[x * 3 + 0];
			dst[x * 4 + 3] = 0xff;
		}
		return true;
	case SPA_VIDEO_FORMAT_BGR:
		for (unsigned x = 0; x < width; ++x)
		{
			dst[x * 4 + 0] = src[x * 3 + 0];
			dst[x * 4 + 1] = src[x * 3 + 1];
			dst[x * 4 + 2] = src[x * 3 + 2];
			dst[x * 4 + 3] = 0xff;
		}
		return true;
	default:
		return false;
	}
}

unsigned bytesPerPixel(uint32_t fmt)
{
	switch (fmt)
	{
	case SPA_VIDEO_FORMAT_BGRx:
	case SPA_VIDEO_FORMAT_BGRA:
	case SPA_VIDEO_FORMAT_RGBx:
	case SPA_VIDEO_FORMAT_RGBA:
		return 4;
	case SPA_VIDEO_FORMAT_RGB:
	case SPA_VIDEO_FORMAT_BGR:
		return 3;
	default:
		return 0;
	}
}

bool convertCursorBitmap(CursorImage& out, const spa_meta_bitmap* bm, const std::uint8_t* pixels)
{
	const unsigned w = bm->size.width;
	const unsigned h = bm->size.height;
	out.pixels.resize(static_cast<std::size_t>(w) * h * 4);
	for (unsigned y = 0; y < h; ++y)
	{
		const auto* src = pixels + static_cast<std::size_t>(y) * bm->stride;
		auto* dst = out.pixels.data() + static_cast<std::size_t>(y) * w * 4;
		switch (bm->format)
		{
		case SPA_VIDEO_FORMAT_BGRA:
			std::memcpy(dst, src, static_cast<std::size_t>(w) * 4);
			break;
		case SPA_VIDEO_FORMAT_BGRx:
			for (unsigned x = 0; x < w; ++x)
			{
				dst[x * 4 + 0] = src[x * 4 + 0];
				dst[x * 4 + 1] = src[x * 4 + 1];
				dst[x * 4 + 2] = src[x * 4 + 2];
				dst[x * 4 + 3] = 0xff;
			}
			break;
		case SPA_VIDEO_FORMAT_RGBA:
			for (unsigned x = 0; x < w; ++x)
			{
				dst[x * 4 + 0] = src[x * 4 + 2];
				dst[x * 4 + 1] = src[x * 4 + 1];
				dst[x * 4 + 2] = src[x * 4 + 0];
				dst[x * 4 + 3] = src[x * 4 + 3];
			}
			break;
		case SPA_VIDEO_FORMAT_RGBx:
			for (unsigned x = 0; x < w; ++x)
			{
				dst[x * 4 + 0] = src[x * 4 + 2];
				dst[x * 4 + 1] = src[x * 4 + 1];
				dst[x * 4 + 2] = src[x * 4 + 0];
				dst[x * 4 + 3] = 0xff;
			}
			break;
		case SPA_VIDEO_FORMAT_ARGB:
			for (unsigned x = 0; x < w; ++x)
			{
				dst[x * 4 + 0] = src[x * 4 + 3];
				dst[x * 4 + 1] = src[x * 4 + 2];
				dst[x * 4 + 2] = src[x * 4 + 1];
				dst[x * 4 + 3] = src[x * 4 + 0];
			}
			break;
		case SPA_VIDEO_FORMAT_ABGR:
			for (unsigned x = 0; x < w; ++x)
			{
				dst[x * 4 + 0] = src[x * 4 + 1];
				dst[x * 4 + 1] = src[x * 4 + 2];
				dst[x * 4 + 2] = src[x * 4 + 3];
				dst[x * 4 + 3] = src[x * 4 + 0];
			}
			break;
		default:
			return false;
		}
	}
	return true;
}

struct Response
{
	GMainLoop* loop;
	GVariant* result = nullptr;
};

GVariant* request(GDBusConnection* bus, const char* method, GVariant* args, const char* interface = iface)
{
	// Subscribe before calling so even an immediate portal response is received.
	std::string sender = g_dbus_connection_get_unique_name(bus) + 1;
	for (char& ch : sender)
		if (ch == '.') ch = '_';
	const auto object = std::string(path) + "/request/" + sender + "/" + method;
	Response response{g_main_loop_new(nullptr, FALSE)};
	auto id = g_dbus_connection_signal_subscribe(bus, service, "org.freedesktop.portal.Request",
	    "Response", object.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
	    [](GDBusConnection*, const char*, const char*, const char*, const char*, GVariant* data, gpointer user) {
		    auto& r = *static_cast<Response*>(user);
		    guint code;
		    g_variant_get_child(data, 0, "u", &code);
		    if (!code) r.result = g_variant_get_child_value(data, 1);
		    g_main_loop_quit(r.loop);
	    }, &response, nullptr);

	g_autoptr(GError) error = nullptr;
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus, service, path, interface,
	    method, args, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &error);
	if (reply)
	{
		auto timer = g_timeout_source_new_seconds(120);
		g_source_set_callback(timer, [](gpointer loop) -> gboolean {
			g_main_loop_quit(static_cast<GMainLoop*>(loop));
			return G_SOURCE_REMOVE;
		}, response.loop, nullptr);
		g_source_attach(timer, nullptr);
		g_main_loop_run(response.loop);
		g_source_destroy(timer);
		g_source_unref(timer);
	}
	g_dbus_connection_signal_unsubscribe(bus, id);
	g_main_loop_unref(response.loop);
	if (!response.result)
		throw std::runtime_error(error ? error->message : "Screen sharing declined or timed out");
	return response.result;
}

unsigned openMonitor(int& fd, GDBusConnection*& bus, std::string& sessionPath,
                     bool remember, bool control, bool current, unsigned& width, unsigned& height, bool prepare = false)
{
	g_autoptr(GError) error = nullptr;
	// Each cast owns its bus connection. Closing it releases every portal grant,
	// including requests cancelled partway through setup.
	g_autofree char* address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &error);
	if (!address) throw std::runtime_error(error->message);
	bus = g_dbus_connection_new_for_address_sync(address, static_cast<GDBusConnectionFlags>(
	    G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
	    nullptr, nullptr, &error);
	if (!bus) throw std::runtime_error(error->message);
	const auto* interface = control ? remote : iface;
	g_autoptr(GVariant) session = request(bus, "CreateSession",
	    g_variant_new_parsed("({'handle_token': <'CreateSession'>, 'session_handle_token': <'qilante'>},)"), interface);
	const char* handle = nullptr;
	if (!g_variant_lookup(session, "session_handle", "&s", &handle) || !g_variant_is_object_path(handle))
		throw std::runtime_error("Missing portal session");
	sessionPath = handle;
	g_autofree char* directory = g_build_filename(g_get_user_config_dir(), "qilanterdp", nullptr);
	g_autofree char* tokenPath = g_build_filename(directory,
	    control ? "remote-desktop.token" : "screencast.token", nullptr);
	auto persistence = [&](GVariantBuilder& options) {
		if (!remember) return;
		g_variant_builder_add(&options, "{sv}", "persist_mode", g_variant_new_uint32(2));
		g_autofree char* token = nullptr;
		if (g_file_get_contents(tokenPath, &token, nullptr, nullptr) && *token &&
		    g_utf8_validate(token, -1, nullptr))
		{
			g_variant_builder_add(&options, "{sv}", "restore_token", g_variant_new_string(token));
			g_message("Requesting restoration of the previous portal grant");
		}
	};
	if (control)
	{
		GVariantBuilder devices;
		g_variant_builder_init(&devices, G_VARIANT_TYPE_VARDICT);
		g_variant_builder_add(&devices, "{sv}", "handle_token", g_variant_new_string("SelectDevices"));
		g_variant_builder_add(&devices, "{sv}", "types", g_variant_new_uint32(3));
		persistence(devices);
		g_autoptr(GVariant) granted = request(bus, "SelectDevices",
		    g_variant_new("(oa{sv})", handle, &devices), remote);
	}
	GVariantBuilder options;
	g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string("SelectSources"));
	g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(1));
	// Request cursor metadata in interactive mode so the RDP client renders the
	// cursor natively; keep the cursor embedded for view-only spectators.
	g_variant_builder_add(&options, "{sv}", "cursor_mode", g_variant_new_uint32(control ? 4u : 2u));
	if (!control) persistence(options);
	g_autoptr(GVariant) selected = request(bus, "SelectSources",
	    g_variant_new("(oa{sv})", handle, &options));
	g_autoptr(GVariant) started = request(bus, "Start",
	    g_variant_new_parsed("(%o, '', {'handle_token': <'Start'>})", handle), interface);
	if (control)
	{
		guint granted = 0;
		if (!g_variant_lookup(started, "devices", "u", &granted) || (granted & 3) != 3)
			throw std::runtime_error("The desktop portal did not grant both keyboard and pointer access");
	}
	if (remember)
	{
		// Restore tokens are single-use. Save the replacement before opening PipeWire.
		const char* replacement = nullptr;
		g_autoptr(GError) saveError = nullptr;
		if (!g_variant_lookup(started, "restore_token", "&s", &replacement) || !*replacement)
		{
			unlink(tokenPath);
			if (prepare) throw std::runtime_error("Portal did not grant persistent access");
			g_warning("Portal did not grant persistent sharing. Expect a prompt next start.");
		}
		else if (g_mkdir_with_parents(directory, 0700) != 0 ||
		         !g_file_set_contents_full(tokenPath, replacement, -1,
		                                   G_FILE_SET_CONTENTS_CONSISTENT, 0600, &saveError))
		{
			if (prepare) throw std::runtime_error(saveError ? saveError->message : "Cannot create grant directory");
			g_warning("Cannot save screen sharing approval: %s",
			          saveError ? saveError->message : "cannot create configuration directory");
		}
		else
			g_message("Saved screen sharing approval for the next --remember-share start");
	}
	g_autoptr(GVariant) streams = g_variant_lookup_value(started, "streams", G_VARIANT_TYPE("a(ua{sv})"));
	if (!streams || !g_variant_n_children(streams))
		throw std::runtime_error("No monitor selected");
	g_autoptr(GVariant) stream = g_variant_get_child_value(streams, 0);
	guint node;
	g_variant_get_child(stream, 0, "u", &node);
	if (current)
	{
		g_autoptr(GVariant) props = g_variant_get_child_value(stream, 1);
		gint w = 0, h = 0;
		if ((!g_variant_lookup(props, "logical_size", "(ii)", &w, &h) &&
		     !g_variant_lookup(props, "size", "(ii)", &w, &h)) ||
		    w < 64 || h < 64 || w > 8192 || h > 8192)
			throw std::runtime_error("Missing or unsupported Wayland monitor dimensions");
		width = w;
		height = h;
	}
	if (prepare) return node; // Consent only. Do not open the PipeWire stream.
	g_autoptr(GUnixFDList) list = nullptr;
	g_autoptr(GVariant) reply = g_dbus_connection_call_with_unix_fd_list_sync(bus, service,
	    path, iface, "OpenPipeWireRemote", g_variant_new("(oa{sv})", handle, nullptr),
	    G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &list, nullptr, &error);
	if (!reply) throw std::runtime_error(error->message);
	int index;
	g_variant_get(reply, "(h)", &index);
	fd = g_unix_fd_list_get(list, index, &error);
	if (fd < 0) throw std::runtime_error(error->message);
	return node;
}
}

void Capture::prepareShare(bool control)
{
	unsigned width = 0, height = 0;
	openMonitor(fd, bus, session, true, control, true, width, height, true);
}

void Capture::portalScroll(bool horizontal, int delta)
{
	g_dbus_connection_call(bus, service, path, remote, "NotifyPointerAxis",
	    g_variant_new("(oa{sv}dd)", session.c_str(), nullptr, horizontal ? delta / 8.0 : 0.0,
	                  horizontal ? 0.0 : -delta / 8.0),
	    nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

void Capture::portalMotion(unsigned x, unsigned y)
{
	g_dbus_connection_call(bus, service, path, remote, "NotifyPointerMotionAbsolute",
	    g_variant_new("(oa{sv}udd)", session.c_str(), nullptr, node, double(x), double(y)),
	    nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

void Capture::portalInput(const char* method, int code, unsigned state)
{
	g_dbus_connection_call(bus, service, path, remote, method,
	    g_variant_new("(oa{sv}iu)", session.c_str(), nullptr, code, state),
	    nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

bool Capture::supportsUnicode() const
{
#ifdef QILANTE_PLASMA
	return plasmaSupportsUnicode(plasma);
#else
	return false;
#endif
}

struct Capture::X11Cursor
{
	Display* display = nullptr;
	unsigned long lastSerial = 0;
	bool initialized = false;

	explicit X11Cursor(const char* name)
	{
		display = XOpenDisplay(name);
		if (!display) return;
		int eventBase = 0, errorBase = 0;
		if (!XFixesQueryExtension(display, &eventBase, &errorBase))
		{
			XCloseDisplay(display);
			display = nullptr;
		}
	}

	~X11Cursor()
	{
		if (display) XCloseDisplay(display);
	}

	void poll(Capture& owner)
	{
		if (!display) return;
		XFixesCursorImage* img = XFixesGetCursorImage(display);
		if (!img) return;
		if (initialized && img->cursor_serial == lastSerial)
		{
			XFree(img);
			return;
		}
		initialized = true;
		lastSerial = img->cursor_serial;
		auto next = std::make_shared<CursorImage>();
		if (img->width > 0 && img->height > 0 && img->width <= 512 && img->height <= 512 && img->pixels)
		{
			next->visible = true;
			next->width = img->width;
			next->height = img->height;
			next->hotX = img->xhot;
			next->hotY = img->yhot;
			const std::size_t count = static_cast<std::size_t>(img->width) * img->height;
			next->pixels.resize(count * 4);
			for (std::size_t i = 0; i < count; ++i)
			{
				const std::uint32_t px = static_cast<std::uint32_t>(img->pixels[i]);
				next->pixels[i * 4 + 0] = static_cast<std::uint8_t>(px & 0xffu);
				next->pixels[i * 4 + 1] = static_cast<std::uint8_t>((px >> 8) & 0xffu);
				next->pixels[i * 4 + 2] = static_cast<std::uint8_t>((px >> 16) & 0xffu);
				next->pixels[i * 4 + 3] = static_cast<std::uint8_t>((px >> 24) & 0xffu);
			}
		}
		XFree(img);
		finalizeCursor(*next, true);
		owner.updateCursor(std::move(next));
	}
};

struct Capture::PipeWireStream
{
	Capture* owner = nullptr;
	pw_thread_loop* loop = nullptr;
	pw_context* context = nullptr;
	pw_core* core = nullptr;
	pw_stream* stream = nullptr;
	spa_hook coreListener{};
	spa_hook streamListener{};
	spa_video_info_raw format{};
	bool hasFormat = false;
	bool wantCursorMeta = false;
	bool cursorHiddenByKWin = false;
	std::shared_ptr<const CursorImage> savedCursor;
	bool logged = false;
	bool wasStreaming = false;
	unsigned targetWidth = 0;
	unsigned targetHeight = 0;
	unsigned targetFps = 30;
	unsigned scalerSrcW = 0;
	unsigned scalerSrcH = 0;
	GstVideoScaler* hScaler = nullptr;
	GstVideoScaler* vScaler = nullptr;
	std::vector<std::uint8_t> scratch;

	~PipeWireStream()
	{
		if (loop)
		{
			pw_thread_loop_lock(loop);
			if (stream)
			{
				spa_hook_remove(&streamListener);
				pw_stream_destroy(stream);
				stream = nullptr;
			}
			if (core)
			{
				spa_hook_remove(&coreListener);
				pw_core_disconnect(core);
				core = nullptr;
			}
			if (context)
			{
				pw_context_destroy(context);
				context = nullptr;
			}
			pw_thread_loop_unlock(loop);
			pw_thread_loop_stop(loop);
			pw_thread_loop_destroy(loop);
			loop = nullptr;
		}
		if (hScaler) gst_video_scaler_free(hScaler);
		if (vScaler) gst_video_scaler_free(vScaler);
	}

	void ensureScalers(unsigned srcW, unsigned srcH)
	{
		if (scalerSrcW == srcW && scalerSrcH == srcH) return;
		if (hScaler) gst_video_scaler_free(hScaler);
		if (vScaler) gst_video_scaler_free(vScaler);
		hScaler = vScaler = nullptr;
		scalerSrcW = srcW;
		scalerSrcH = srcH;
		if (srcW != targetWidth)
			hScaler = gst_video_scaler_new(GST_VIDEO_RESAMPLER_METHOD_LINEAR,
			                               GST_VIDEO_SCALER_FLAG_NONE, 2, srcW, targetWidth, nullptr);
		if (srcH != targetHeight)
			vScaler = gst_video_scaler_new(GST_VIDEO_RESAMPLER_METHOD_LINEAR,
			                               GST_VIDEO_SCALER_FLAG_NONE, 2, srcH, targetHeight, nullptr);
	}

	void extractCursor(const spa_buffer* buf)
	{
		if (!wantCursorMeta || !buf) return;
		const spa_meta* meta = spa_buffer_find_meta(buf, SPA_META_Cursor);
		if (!meta || !meta->data || meta->size < sizeof(spa_meta_cursor)) return;
		const auto* mc = static_cast<const spa_meta_cursor*>(meta->data);
		if (!spa_meta_cursor_is_valid(mc))
		{
#ifdef QILANTE_PLASMA
			if (owner->plasma && !cursorHiddenByKWin)
			{
				cursorHiddenByKWin = true;
				std::uint64_t serial = 0;
				savedCursor = owner->latestCursor(serial);
				// KWin uses ID zero when the cursor leaves the stream. Portals may simply have no update.
				owner->updateCursor(std::make_shared<CursorImage>());
			}
#endif
			return;
		}

		if (cursorHiddenByKWin)
		{
			cursorHiddenByKWin = false;
			if (mc->bitmap_offset == 0)
			{
				owner->updateCursor(std::move(savedCursor));
			}
			else
			{
				savedCursor.reset();
			}
		}

		if (mc->bitmap_offset == 0)
			return;
		if (mc->bitmap_offset < sizeof(spa_meta_cursor) ||
		    mc->bitmap_offset + sizeof(spa_meta_bitmap) > meta->size)
			return;
		const auto* bm = SPA_PTROFF(mc, mc->bitmap_offset, const spa_meta_bitmap);
		if (!spa_meta_bitmap_is_valid(bm)) return;

		auto next = std::make_shared<CursorImage>();
		if (bm->offset == 0 || bm->size.width == 0 || bm->size.height == 0)
		{
			finalizeCursor(*next, true);
			owner->updateCursor(std::move(next));
			return;
		}
		if (bm->size.width > 512 || bm->size.height > 512 ||
		    bm->offset < sizeof(spa_meta_bitmap) || bm->stride < static_cast<std::int32_t>(bm->size.width * 4))
			return;
		const std::size_t bytesNeeded =
		    static_cast<std::size_t>(bm->stride) * (bm->size.height - 1) + static_cast<std::size_t>(bm->size.width) * 4;
		if (static_cast<std::size_t>(mc->bitmap_offset) + bm->offset + bytesNeeded > meta->size)
			return;

		const auto* pixels = SPA_PTROFF(bm, bm->offset, const std::uint8_t);
		next->visible = true;
		next->width = bm->size.width;
		next->height = bm->size.height;
		next->hotX = mc->hotspot.x > 0 ? static_cast<unsigned>(mc->hotspot.x) : 0u;
		next->hotY = mc->hotspot.y > 0 ? static_cast<unsigned>(mc->hotspot.y) : 0u;
		if (!convertCursorBitmap(*next, bm, pixels)) return;
		finalizeCursor(*next, true);
		owner->updateCursor(std::move(next));
	}

	void extractVideo(const spa_buffer* buf)
	{
		if (!hasFormat || !buf || buf->n_datas == 0) return;
		const spa_data& d = buf->datas[0];
		if (!d.data || !d.chunk || d.chunk->size == 0 || (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) return;
		const unsigned bpp = bytesPerPixel(format.format);
		if (!bpp) return;

		unsigned srcX = 0, srcY = 0;
		unsigned srcW = format.size.width;
		unsigned srcH = format.size.height;
		if (const auto* crop = static_cast<const spa_meta_region*>(
		        spa_buffer_find_meta_data(buf, SPA_META_VideoCrop, sizeof(spa_meta_region))))
		{
			if (spa_meta_region_is_valid(crop) &&
			    crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
			    static_cast<unsigned>(crop->region.position.x) + crop->region.size.width <= srcW &&
			    static_cast<unsigned>(crop->region.position.y) + crop->region.size.height <= srcH)
			{
				srcX = static_cast<unsigned>(crop->region.position.x);
				srcY = static_cast<unsigned>(crop->region.position.y);
				srcW = crop->region.size.width;
				srcH = crop->region.size.height;
			}
		}
		if (!srcW || !srcH) return;

		const unsigned stride = d.chunk->stride > 0 ? static_cast<unsigned>(d.chunk->stride) : format.size.width * bpp;
		const std::size_t startOffset = static_cast<std::size_t>(d.chunk->offset) +
		                                static_cast<std::size_t>(srcY) * stride +
		                                static_cast<std::size_t>(srcX) * bpp;
		const std::size_t needed = static_cast<std::size_t>(srcH - 1) * stride + static_cast<std::size_t>(srcW) * bpp;
		if (startOffset + needed > d.maxsize) return;

		const auto* srcBase = static_cast<const std::uint8_t*>(d.data) + startOffset;
		auto out = std::make_shared<Frame>(targetWidth, targetHeight);
		if (srcW == targetWidth && srcH == targetHeight)
		{
			for (unsigned y = 0; y < srcH; ++y)
			{
				if (!convertRowToBgrx(out->mutableData() + static_cast<std::size_t>(y) * out->stride,
				                      srcBase + static_cast<std::size_t>(y) * stride, srcW, format.format))
					return;
			}
		}
		else
		{
			ensureScalers(srcW, srcH);
			const std::uint8_t* scaleSrc = srcBase;
			unsigned scaleStride = stride;
			if (format.format != SPA_VIDEO_FORMAT_BGRx && format.format != SPA_VIDEO_FORMAT_BGRA)
			{
				scaleStride = srcW * 4;
				scratch.resize(static_cast<std::size_t>(scaleStride) * srcH);
				for (unsigned y = 0; y < srcH; ++y)
					if (!convertRowToBgrx(scratch.data() + static_cast<std::size_t>(y) * scaleStride,
					                      srcBase + static_cast<std::size_t>(y) * stride, srcW, format.format))
						return;
				scaleSrc = scratch.data();
			}
			gst_video_scaler_2d(hScaler, vScaler, GST_VIDEO_FORMAT_BGRx,
			                    const_cast<std::uint8_t*>(scaleSrc), scaleStride,
			                    out->mutableData(), out->stride, 0, 0, targetWidth, targetHeight);
		}
		if (!logged)
		{
			logged = true;
			g_message("Capture %ux%u -> RDP %ux%u", srcW, srcH, targetWidth, targetHeight);
		}
		owner->pushFrame(std::move(out));
	}

	static void onCoreError(void* data, uint32_t id, int seq, int res, const char* message)
	{
		(void)seq;
		auto* self = static_cast<PipeWireStream*>(data);
		g_warning("PipeWire core error (id=%u, res=%d): %s", id, res, message ? message : "unknown");
		if (id == PW_ID_CORE) self->owner->markFailed();
	}

	static void onStateChanged(void* data, pw_stream_state oldState, pw_stream_state state, const char* error)
	{
		(void)oldState;
		auto* self = static_cast<PipeWireStream*>(data);
		if (state == PW_STREAM_STATE_STREAMING)
			self->wasStreaming = true;
		else if (state == PW_STREAM_STATE_ERROR)
		{
			g_warning("PipeWire stream error: %s", error ? error : "unknown");
			self->owner->markFailed();
		}
		else if (state == PW_STREAM_STATE_UNCONNECTED && self->wasStreaming)
		{
			self->owner->markFailed();
		}
	}

	static void onParamChanged(void* data, uint32_t id, const spa_pod* param)
	{
		auto* self = static_cast<PipeWireStream*>(data);
		if (id != SPA_PARAM_Format || !param) return;
		spa_video_info_raw parsed{};
		if (spa_format_video_raw_parse(param, &parsed) < 0 ||
		    parsed.size.width == 0 || parsed.size.height == 0 || !bytesPerPixel(parsed.format))
			return;
		self->format = parsed;
		self->hasFormat = true;

		std::uint8_t buf[1024];
		spa_pod_builder b{};
		spa_pod_builder_init(&b, buf, sizeof(buf));
		const spa_pod* params[4]{};
		uint32_t nParams = 0;

		{
			spa_pod_frame obj{};
			spa_pod_builder_push_object(&b, &obj, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
			spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_buffers, 0);
			{
				spa_pod_frame cf{};
				spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Range, 0);
				spa_pod_builder_int(&b, 4);
				spa_pod_builder_int(&b, 2);
				spa_pod_builder_int(&b, 16);
				spa_pod_builder_pop(&b, &cf);
			}
			spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_dataType, 0);
			{
				spa_pod_frame cf{};
				spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Flags, 0);
				spa_pod_builder_int(&b, (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr));
				spa_pod_builder_pop(&b, &cf);
			}
			params[nParams++] = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &obj));
		}
		{
			spa_pod_frame obj{};
			spa_pod_builder_push_object(&b, &obj, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
			spa_pod_builder_prop(&b, SPA_PARAM_META_type, 0);
			spa_pod_builder_id(&b, SPA_META_Header);
			spa_pod_builder_prop(&b, SPA_PARAM_META_size, 0);
			spa_pod_builder_int(&b, static_cast<int32_t>(sizeof(spa_meta_header)));
			params[nParams++] = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &obj));
		}
		{
			spa_pod_frame obj{};
			spa_pod_builder_push_object(&b, &obj, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
			spa_pod_builder_prop(&b, SPA_PARAM_META_type, 0);
			spa_pod_builder_id(&b, SPA_META_VideoCrop);
			spa_pod_builder_prop(&b, SPA_PARAM_META_size, 0);
			spa_pod_builder_int(&b, static_cast<int32_t>(sizeof(spa_meta_region)));
			params[nParams++] = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &obj));
		}
		if (self->wantCursorMeta)
		{
			spa_pod_frame obj{};
			spa_pod_builder_push_object(&b, &obj, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
			spa_pod_builder_prop(&b, SPA_PARAM_META_type, 0);
			spa_pod_builder_id(&b, SPA_META_Cursor);
			spa_pod_builder_prop(&b, SPA_PARAM_META_size, 0);
			{
				const auto minSz = static_cast<int32_t>(sizeof(spa_meta_cursor));
				const auto defSz = static_cast<int32_t>(sizeof(spa_meta_cursor) + sizeof(spa_meta_bitmap) + 256u * 256u * 4u);
				const auto maxSz = static_cast<int32_t>(sizeof(spa_meta_cursor) + sizeof(spa_meta_bitmap) + 384u * 384u * 4u);
				spa_pod_frame cf{};
				spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Range, 0);
				spa_pod_builder_int(&b, defSz);
				spa_pod_builder_int(&b, minSz);
				spa_pod_builder_int(&b, maxSz);
				spa_pod_builder_pop(&b, &cf);
			}
			params[nParams++] = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &obj));
		}
		pw_stream_update_params(self->stream, params, nParams);
	}

	static void onProcess(void* data)
	{
		auto* self = static_cast<PipeWireStream*>(data);
		pw_buffer* latestVideo = nullptr;
		while (pw_buffer* b = pw_stream_dequeue_buffer(self->stream))
		{
			self->extractCursor(b->buffer);
			const bool hasVideo = b->buffer && b->buffer->n_datas > 0 && b->buffer->datas[0].data &&
			                      b->buffer->datas[0].chunk && b->buffer->datas[0].chunk->size > 0 &&
			                      !(b->buffer->datas[0].chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);
			if (hasVideo)
			{
				if (latestVideo) pw_stream_queue_buffer(self->stream, latestVideo);
				latestVideo = b;
			}
			else
			{
				pw_stream_queue_buffer(self->stream, b);
			}
		}
		if (latestVideo)
		{
			self->extractVideo(latestVideo->buffer);
			pw_stream_queue_buffer(self->stream, latestVideo);
		}
	}

	void start(Capture& cap, int remoteFd, uint32_t targetNode, unsigned width, unsigned height, unsigned fps, bool cursorMeta)
	{
		static std::once_flag pwOnce;
		std::call_once(pwOnce, [] { pw_init(nullptr, nullptr); });

		owner = &cap;
		targetWidth = width;
		targetHeight = height;
		targetFps = fps;
		wantCursorMeta = cursorMeta;

		loop = pw_thread_loop_new("qilante-pw", nullptr);
		if (!loop) throw std::runtime_error("Cannot create PipeWire thread loop");
		if (pw_thread_loop_start(loop) < 0) throw std::runtime_error("Cannot start PipeWire thread loop");

		pw_thread_loop_lock(loop);
		context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
		if (!context)
		{
			pw_thread_loop_unlock(loop);
			throw std::runtime_error("Cannot create PipeWire context");
		}
		if (remoteFd >= 0)
		{
			const int dupFd = dup(remoteFd);
			if (dupFd < 0)
			{
				pw_thread_loop_unlock(loop);
				throw std::runtime_error("Cannot duplicate PipeWire remote fd");
			}
			core = pw_context_connect_fd(context, dupFd, nullptr, 0);
			if (!core) close(dupFd);
		}
		else
		{
			core = pw_context_connect(context, nullptr, 0);
		}
		if (!core)
		{
			pw_thread_loop_unlock(loop);
			throw std::runtime_error("Cannot connect to PipeWire daemon");
		}
		static const pw_core_events coreEvents = [] {
			pw_core_events e{};
			e.version = PW_VERSION_CORE_EVENTS;
			e.error = onCoreError;
			return e;
		}();
		pw_core_add_listener(core, &coreListener, &coreEvents, this);

		auto* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
		                                PW_KEY_MEDIA_CATEGORY, "Capture",
		                                PW_KEY_MEDIA_ROLE, "Screen",
		                                nullptr);
		stream = pw_stream_new(core, "qilanterdp", props);
		if (!stream)
		{
			pw_thread_loop_unlock(loop);
			throw std::runtime_error("Cannot create PipeWire video stream");
		}
		static const pw_stream_events streamEvents = [] {
			pw_stream_events e{};
			e.version = PW_VERSION_STREAM_EVENTS;
			e.state_changed = onStateChanged;
			e.param_changed = onParamChanged;
			e.process = onProcess;
			return e;
		}();
		pw_stream_add_listener(stream, &streamListener, &streamEvents, this);

		std::uint8_t podBuf[1024];
		spa_pod_builder b{};
		spa_pod_builder_init(&b, podBuf, sizeof(podBuf));
		spa_pod_frame obj{};
		spa_pod_builder_push_object(&b, &obj, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
		spa_pod_builder_prop(&b, SPA_FORMAT_mediaType, 0);
		spa_pod_builder_id(&b, SPA_MEDIA_TYPE_video);
		spa_pod_builder_prop(&b, SPA_FORMAT_mediaSubtype, 0);
		spa_pod_builder_id(&b, SPA_MEDIA_SUBTYPE_raw);
		spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_format, 0);
		{
			spa_pod_frame cf{};
			spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Enum, 0);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_BGRx);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_BGRx);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_BGRA);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_RGBx);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_RGBA);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_RGB);
			spa_pod_builder_id(&b, SPA_VIDEO_FORMAT_BGR);
			spa_pod_builder_pop(&b, &cf);
		}
		spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_size, 0);
		{
			spa_pod_frame cf{};
			spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Range, 0);
			spa_pod_builder_rectangle(&b, width, height);
			spa_pod_builder_rectangle(&b, 1, 1);
			spa_pod_builder_rectangle(&b, 8192, 8192);
			spa_pod_builder_pop(&b, &cf);
		}
		spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_framerate, 0);
		{
			spa_pod_frame cf{};
			spa_pod_builder_push_choice(&b, &cf, SPA_CHOICE_Range, 0);
			spa_pod_builder_fraction(&b, fps, 1);
			spa_pod_builder_fraction(&b, 0, 1);
			spa_pod_builder_fraction(&b, 60, 1);
			spa_pod_builder_pop(&b, &cf);
		}
		const spa_pod* params[1] = {static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &obj))};

		const int rc = pw_stream_connect(stream, PW_DIRECTION_INPUT, targetNode,
		    static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
		    params, 1);
		pw_thread_loop_unlock(loop);
		if (rc < 0) throw std::runtime_error("Cannot connect PipeWire video stream");
	}
};

Capture::Capture() = default;

Capture::~Capture()
{
	pw.reset();
	if (pipeline)
	{
		g_autoptr(GstBus) events = gst_element_get_bus(pipeline);
		if (events) gst_bus_set_sync_handler(events, nullptr, nullptr, nullptr);
	}
	if (sink)
	{
		GstAppSinkCallbacks empty{};
		gst_app_sink_set_callbacks(sink, &empty, nullptr, nullptr);
	}
	{
		std::lock_guard lock(mutex);
		frame.reset();
		cursor.reset();
	}
	if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
	if (sink) gst_object_unref(sink);
	if (pipeline) gst_object_unref(pipeline);
	x11Cursor.reset();
	{
		std::lock_guard lock(mutex);
		for (HANDLE ev : listeners) CloseHandle(ev);
		listeners.clear();
	}
	if (fd >= 0) close(fd);
	if (bus)
	{
		if (!session.empty())
			g_dbus_connection_call(bus, service, session.c_str(), "org.freedesktop.portal.Session",
			    "Close", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
		g_dbus_connection_flush_sync(bus, nullptr, nullptr);
		g_dbus_connection_close_sync(bus, nullptr, nullptr);
		g_clear_object(&bus);
	}
#ifdef QILANTE_PLASMA
	disconnectPlasma(plasma);
#endif
}

void Capture::wakeListenersLocked()
{
	for (HANDLE ev : listeners) SetEvent(ev);
}

void Capture::pushFrame(std::shared_ptr<Frame> next)
{
	std::lock_guard lock(mutex);
	frame = std::move(next);
	wakeListenersLocked();
}

void Capture::updateCursor(std::shared_ptr<const CursorImage> next)
{
	std::lock_guard lock(mutex);
	if (cursor && next && cursor->equals(*next)) return;
	cursor = std::move(next);
	++cursorSerial;
	wakeListenersLocked();
}

void Capture::markFailed()
{
	failed.store(true, std::memory_order_release);
	std::lock_guard lock(mutex);
	frame.reset();
	wakeListenersLocked();
}

GstFlowReturn Capture::onNewSample(GstAppSink* appsink, gpointer user)
{
	auto* self = static_cast<Capture*>(user);
	if (self->x11Cursor) self->x11Cursor->poll(*self);
	GstSample* sample = gst_app_sink_pull_sample(appsink);
	if (!sample) return GST_FLOW_OK;
	auto next = Frame::fromSample(sample);
	if (!next) return GST_FLOW_OK;
	std::lock_guard lock(self->mutex);
	if (!self->loggedCaps)
	{
		self->loggedCaps = true;
		g_autoptr(GstElement) scale = gst_bin_get_by_name(GST_BIN(self->pipeline), "resize");
		g_autoptr(GstPad) pad = scale ? gst_element_get_static_pad(scale, "sink") : nullptr;
		g_autoptr(GstCaps) caps = pad ? gst_pad_get_current_caps(pad) : nullptr;
		GstVideoInfo input;
		if (caps && gst_video_info_from_caps(&input, caps))
			g_message("Capture %dx%d -> RDP %ux%u", input.width, input.height, next->width, next->height);
	}
	self->frame = std::move(next);
	self->wakeListenersLocked();
	return GST_FLOW_OK;
}

GstBusSyncReply Capture::onBusMessage(GstBus*, GstMessage* msg, gpointer user)
{
	auto* self = static_cast<Capture*>(user);
	const auto type = GST_MESSAGE_TYPE(msg);
	if (type == GST_MESSAGE_ERROR || type == GST_MESSAGE_EOS)
	{
		if (type == GST_MESSAGE_ERROR)
		{
			g_autoptr(GError) reason = nullptr;
			gst_message_parse_error(msg, &reason, nullptr);
			g_warning("Capture failed: %s", reason ? reason->message : "unknown error");
		}
		self->markFailed();
	}
	return GST_BUS_PASS;
}

void Capture::start(unsigned& width, unsigned& height, const Config& config)
{
	const bool virtualDesktop = config.virtualDesktop, control = config.control;
	gst_init(nullptr, nullptr);
	const unsigned fpsNum = config.nvenc ? 60u : 30u;
	const std::string fps = config.nvenc ? "60/1" : "30/1";
	const char* showPtr = control ? "false" : "true";
	isDamageDriven = false;
	std::string source = "videotestsrc is-live=true pattern=ball ! video/x-raw,format=BGRx,framerate=" + fps;
	if (config.currentDesktop && !config.currentWayland)
	{
		source = std::string("ximagesrc use-damage=false show-pointer=") + showPtr + " ! video/x-raw,framerate=" + fps;
		if (control) x11Cursor = std::make_unique<X11Cursor>(g_getenv("DISPLAY"));
	}
	else if (virtualDesktop && (g_getenv("QILANTE_KWIN_PID") || g_getenv("QILANTE_PAM_SESSION")))
	{
#ifdef QILANTE_PLASMA
		plasma = connectPlasma(false);
		node = plasmaStreamNode(plasma, control);
		isDamageDriven = true;
		pw = std::make_unique<PipeWireStream>();
		pw->start(*this, -1, node, width, height, fpsNum, control);
		return;
#else
		throw std::runtime_error("Rebuild on the host with plasma-wayland-protocols installed");
#endif
	}
	else if (virtualDesktop)
	{
		const char* display = g_getenv("QILANTE_XVFB_DISPLAY");
		if (!display || display[0] != ':' || !display[1] ||
		    std::strspn(display + 1, "0123456789") != std::strlen(display + 1) ||
		    g_strcmp0(display, g_getenv("DISPLAY")) != 0 || !g_getenv("XAUTHORITY"))
			throw std::runtime_error("Run scripts/virtual-desktop.sh to start a private display");
		source = std::string("ximagesrc display-name=") + display +
		         " use-damage=false show-pointer=" + showPtr + " ! video/x-raw,framerate=" + fps;
		if (control) x11Cursor = std::make_unique<X11Cursor>(display);
	}
	else if (!config.demo)
	{
		if (config.currentWayland) g_message("Requesting Wayland sharing. Approve locally if prompted.");
		node = openMonitor(fd, bus, session, config.rememberShare, control, config.currentWayland, width, height);
		isDamageDriven = true;
		pw = std::make_unique<PipeWireStream>();
		pw->start(*this, fd, node, width, height, fpsNum, control);
		return;
	}
	auto description = source +
	    " ! videoconvertscale name=resize method=lanczos n-threads=0"
	    " ! video/x-raw,format={BGRx,BGRA},pixel-aspect-ratio=1/1,width=" +
	    std::to_string(width) + ",height=" + std::to_string(height) +
	    " ! appsink name=frames max-buffers=1 drop=true sync=false enable-last-sample=false";
	g_autoptr(GError) error = nullptr;
	pipeline = gst_parse_launch(description.c_str(), &error);
	if (error) throw std::runtime_error(error->message);
	sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "frames"));
	g_autoptr(GstBus) events = gst_element_get_bus(pipeline);
	gst_bus_set_sync_handler(events, onBusMessage, this, nullptr);
	GstAppSinkCallbacks cbs{};
	cbs.new_sample = onNewSample;
	gst_app_sink_set_callbacks(sink, &cbs, this, nullptr);
	if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
		throw std::runtime_error("Cannot start capture");
}

HANDLE Capture::subscribe()
{
	HANDLE ev = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!ev) return nullptr;
	std::lock_guard lock(mutex);
	listeners.push_back(ev);
	if (frame || cursor || failed.load(std::memory_order_acquire)) SetEvent(ev);
	return ev;
}

void Capture::unsubscribe(HANDLE event)
{
	if (!event) return;
	{
		std::lock_guard lock(mutex);
		auto it = std::find(listeners.begin(), listeners.end(), event);
		if (it != listeners.end()) listeners.erase(it);
	}
	CloseHandle(event);
}

std::shared_ptr<const Frame> Capture::latest()
{
	if (failed.load(std::memory_order_acquire)) return {};
	std::lock_guard lock(mutex);
	return frame;
}

std::shared_ptr<const CursorImage> Capture::latestCursor(std::uint64_t& serial)
{
	std::lock_guard lock(mutex);
	serial = cursorSerial;
	return cursor;
}
}
