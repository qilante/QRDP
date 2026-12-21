#include <freerdp/freerdp.h>
#include <freerdp/event.h>
#include <freerdp/update.h>
#include <freerdp/input.h>
#include <freerdp/codec/nsc.h>
#include <freerdp/codec/color.h>
#include <openssl/ssl.h>
#include "testpattern.h"
#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <string_view>
#include <cstdio>

static const BYTE* reference;
static int maxError;
static unsigned expectBitmap;
static int tiles;
static bool virtualTest;
static unsigned terminalPixels;
static bool failed;
static unsigned pixels, promptText;
static bool checkingPrompt;
static bool expectMarkers, frameOpen;
static UINT32 lastFrameId;
static unsigned frameStart, fullFrames, partialFrames;
static bool pointerHidden;
static unsigned pointerUpdates, pointerCachedCount, pointerWidth, pointerHeight, pointerOpaquePixels;
static unsigned cursorPixels;
static constexpr unsigned loginWidth = 1280, loginHeight = 720;
static NSC_CONTEXT* decoder;
static BYTE buffer[128 * 128 * 4];
static BOOL checkTile(unsigned left, unsigned top, unsigned width, unsigned height)
{
	// The X11 fixture positions the pointer on an empty black part of the root.
	if (std::getenv("QILANTE_CHECK_CURSOR") && left <= 1024 && left + width > 976 &&
	    top <= 524 && top + height > 476)
	{
		for (unsigned y = 0; y < height; ++y)
			for (unsigned x = 0; x < width; ++x)
				if (std::abs(int(left+x)-1000) <= 24 && std::abs(int(top+y)-500) <= 24 &&
				    buffer[(y*128+x)*4] > 120) ++cursorPixels;
	}
	if (checkingPrompt)
		for (unsigned y = 0; y < height; ++y)
			for (unsigned x = 0; x < width; ++x)
			{
				auto* p = buffer + (y * 128 + x) * 4;
				if (p[0] > 180 && p[1] > 180 && p[2] > 180)
				{
					++promptText;
					if (std::abs(int(left + x) - int(loginWidth / 2)) > 230 ||
					    std::abs(int(top + y) - int(loginHeight / 2)) > 90) failed = true;
				}
			}
	if (virtualTest)
	{
		// The launcher starts xterm with a dark blue (#102238) background.
		for (unsigned y = 0; y < height; ++y)
			for (unsigned x = 0; x < width; ++x)
			{
				auto* p = buffer + (y * 128 + x) * 4;
				if (std::abs(p[0] - 56) <= 4 && std::abs(p[1] - 34) <= 4 &&
				    std::abs(p[2] - 16) <= 4)
					++terminalPixels;
			}
	}
	if (reference)
	{
		if (left + width > 1280 || top + height > 720)
		{
			failed = true;
			return FALSE;
		}
		for (unsigned y = 0; y < height; ++y)
			for (unsigned x = 0; x < width; ++x)
			{
				auto* rgb = reference + ((top + y) * 1280 + left + x) * 3;
				auto* bgr = buffer + (y * 128 + x) * 4;
				for (int c = 0; c < 3; ++c)
					maxError = std::max(maxError, std::abs(rgb[c] - bgr[2 - c]));
			}
	}
	pixels += width * height;
	++tiles;
	return TRUE;
}

static BOOL frameMarker(rdpContext* ctx, const SURFACE_FRAME_MARKER* marker)
{
	if (!expectMarkers) return FALSE;
	if (marker->frameAction == SURFACECMD_FRAMEACTION_BEGIN)
	{
		if (frameOpen || marker->frameId != lastFrameId + 1) return FALSE;
		frameOpen = true;
		lastFrameId = marker->frameId;
		frameStart = pixels;
		return TRUE;
	}
	if (marker->frameAction != SURFACECMD_FRAMEACTION_END || !frameOpen ||
	    marker->frameId != lastFrameId || pixels == frameStart) return FALSE;
	frameOpen = false;
	const auto area = freerdp_settings_get_uint32(ctx->settings, FreeRDP_DesktopWidth) *
	                  freerdp_settings_get_uint32(ctx->settings, FreeRDP_DesktopHeight);
	if (pixels - frameStart == area) ++fullFrames;
	else if (pixels - frameStart < area) ++partialFrames;
	else return FALSE;
	return !freerdp_settings_get_uint32(ctx->settings, FreeRDP_FrameAcknowledge) ||
	       ctx->update->SurfaceFrameAcknowledge(ctx, lastFrameId);
}

static BOOL surface(rdpContext*, const SURFACE_BITS_COMMAND* cmd)
{
	if (checkingPrompt && expectMarkers && !frameOpen) failed = true;
	const auto& b = cmd->bmp;
	// The two bytes following the four NSCodec plane lengths encode
	// ColorLossLevel and ChromaSubsamplingLevel respectively.
	if (expectBitmap || b.bitmapDataLength < 20 || b.bitmapData[16] != 1 || b.bitmapData[17] != 0 ||
	    !b.codecID || b.width > 128 || b.height > 128 ||
	    !nsc_process_message(decoder, b.bpp, b.width, b.height, b.bitmapData, b.bitmapDataLength,
	                         buffer, PIXEL_FORMAT_BGRX32, 128 * 4, 0, 0, 128, 128, FREERDP_FLIP_VERTICAL))
	{
		failed = true;
		return FALSE;
	}
	return checkTile(cmd->destLeft, cmd->destTop, b.width, b.height);
}

static BOOL bitmap(rdpContext* ctx, const BITMAP_UPDATE* update)
{
	for (unsigned i = 0; i < update->number; ++i)
	{
		const auto& b = update->rectangles[i];
		const unsigned w = b.destRight - b.destLeft + 1;
		if (!expectBitmap || b.compressed || b.bitsPerPixel != expectBitmap ||
		    b.bitsPerPixel != freerdp_settings_get_uint32(ctx->settings, FreeRDP_ColorDepth) || w > b.width ||
		    b.width > 64 || b.height > 64 || b.bitmapLength != b.width * b.height * (expectBitmap / 8) ||
		    b.destBottom + 1 != b.destTop + b.height ||
		    !freerdp_image_copy(buffer, PIXEL_FORMAT_BGRX32, 128 * 4, 0, 0, w, b.height,
		                        b.bitmapDataStream, expectBitmap == 16 ? PIXEL_FORMAT_RGB16 : PIXEL_FORMAT_BGR24,
		                        b.width * (expectBitmap / 8), 0, 0,
		                        nullptr, FREERDP_FLIP_VERTICAL))
		{
			failed = true;
			return FALSE;
		}
		if (!checkTile(b.destLeft, b.destTop, w, b.height)) return FALSE;
	}
	return TRUE;
}

static bool exerciseInput(rdpInput* input)
{
	auto mouse = [input](UINT16 flags, UINT16 x = 450) {
		return freerdp_input_send_mouse_event(input, flags, x, 350);
	};
	auto key = [input](UINT8 code, UINT16 flags = 0) {
		return freerdp_input_send_keyboard_event(input, flags, code);
	};
	if (!mouse(PTR_FLAGS_MOVE)) return false;
	Sleep(150);
	if (!mouse(PTR_FLAGS_BUTTON1 | PTR_FLAGS_DOWN) || !mouse(PTR_FLAGS_MOVE, 750))
		return false;
	Sleep(100);
	if (!mouse(PTR_FLAGS_BUTTON1, 750) ||
	    !mouse(PTR_FLAGS_BUTTON2 | PTR_FLAGS_DOWN) || !mouse(PTR_FLAGS_BUTTON2) ||
	    !mouse(PTR_FLAGS_BUTTON3 | PTR_FLAGS_DOWN) || !mouse(PTR_FLAGS_BUTTON3) ||
	    !mouse(PTR_FLAGS_WHEEL | 120)) return false;
	Sleep(100);
	if (!mouse(PTR_FLAGS_HWHEEL | 120)) return false;
	for (UINT16 button : {PTR_XFLAGS_BUTTON1, PTR_XFLAGS_BUTTON2})
	{
		if (!freerdp_input_send_extended_mouse_event(input, PTR_XFLAGS_DOWN | button, 450, 350) ||
		    !freerdp_input_send_extended_mouse_event(input, button, 450, 350)) return false;
	}
	Sleep(100);
	return key(0x1e) && key(0x1e, KBD_FLAGS_RELEASE) &&
	       key(0x2a) && key(0x1e) && key(0x1e, KBD_FLAGS_RELEASE) && key(0x2a, KBD_FLAGS_RELEASE) &&
	       key(0x1d) && key(0x2e) && key(0x2e, KBD_FLAGS_RELEASE) && key(0x1d, KBD_FLAGS_RELEASE) &&
	       key(0x4b, KBD_FLAGS_EXTENDED) && key(0x4b, KBD_FLAGS_EXTENDED | KBD_FLAGS_RELEASE) &&
	       freerdp_input_send_unicode_keyboard_event(input, 0, 'z') &&
	       freerdp_input_send_unicode_keyboard_event(input, KBD_FLAGS_RELEASE, 'z') &&
	       freerdp_input_send_unicode_keyboard_event(input, 0, 0x00e9) &&
	       freerdp_input_send_unicode_keyboard_event(input, KBD_FLAGS_RELEASE, 0x00e9) &&
	       key(0x2a) && freerdp_input_send_synchronize_event(input, 0) &&
	       key(0x30) && key(0x30, KBD_FLAGS_RELEASE);
}

int main(int argc, char** argv)
{
	if (argc != 3 && argc != 4) return 2;
	qilantep::graphics::TestPattern pattern(1280, 720);
	if (argv[2][0] == '1') reference = pattern.data();
	const bool plasma = argv[2][0] == '5';
	const bool launchTerminal = argv[2][0] == '4';
	virtualTest = argv[2][0] == '3' || launchTerminal;
	auto* client = freerdp_new();
	if (!client || !freerdp_context_new(client)) return 2;
	auto* ctx = client->context;
	auto* settings = ctx->settings;
	unsigned requestedWidth = 0, requestedHeight = 0;
	if (const auto* size = std::getenv("QILANTE_TEST_SIZE"))
	{
		if (std::sscanf(size, "%ux%u", &requestedWidth, &requestedHeight) != 2) return 2;
		freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, requestedWidth);
		freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, requestedHeight);
	}
	freerdp_settings_set_string(settings, FreeRDP_ServerHostname, "127.0.0.1");
	freerdp_settings_set_uint32(settings, FreeRDP_ServerPort, 43389);
	const char* testUser = std::getenv("QILANTE_TEST_USER");
	freerdp_settings_set_string(settings, FreeRDP_Username, testUser ? testUser : "test");
	freerdp_settings_set_string(settings, FreeRDP_Password, argv[1]);
	freerdp_settings_set_bool(settings, FreeRDP_IgnoreCertificate, TRUE);
	freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE);
	freerdp_settings_set_bool(settings, FreeRDP_AutoLogonEnabled, TRUE);
	freerdp_settings_set_bool(settings, FreeRDP_NSCodec, TRUE);
	freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, FALSE);
	freerdp_settings_set_bool(settings, FreeRDP_SupportGraphicsPipeline, FALSE);
	freerdp_settings_set_bool(settings, FreeRDP_UnicodeInput, TRUE);
	freerdp_settings_set_bool(settings, FreeRDP_HasHorizontalWheel, TRUE);
	freerdp_settings_set_bool(settings, FreeRDP_HasExtendedMouseEvent, TRUE);
	decoder = nsc_context_new();
	if (!decoder) return 2;
	if (argc == 4 && argv[3][0] == 'b')
	{
		expectBitmap = std::string_view(argv[3]) == "bitmap" ? 24 : 16;
		if (std::string_view(argv[3]) == "bitmap-client16")
			freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth, 16);
	}
	if (argc == 4 && std::string_view(argv[3]) == "nsc-client16")
		freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth, 16);
	else if (argc == 4 && !expectBitmap)
	{
		if (!freerdp_settings_set_uint16(settings, FreeRDP_TLSMinVersion, TLS1_VERSION) ||
		    !freerdp_settings_set_uint16(settings, FreeRDP_TLSMaxVersion, TLS1_VERSION) ||
		    !freerdp_settings_set_uint32(settings, FreeRDP_TlsSecLevel, FREERDP_TLS_SECLEVEL_0))
			return 2;
	}
	auto onPointer = [](rdpContext*, const POINTER_SYSTEM_UPDATE* p) -> BOOL {
		pointerHidden = p->type == SYSPTR_NULL;
		if (pointerHidden && checkingPrompt) failed = true;
		return TRUE;
	};
	auto onPointerNew = [](rdpContext*, const POINTER_NEW_UPDATE* p) -> BOOL {
		if (!p) return FALSE;
		const auto& c = p->colorPtrAttr;
		++pointerUpdates;
		pointerWidth = c.width;
		pointerHeight = c.height;
		if (p->xorBpp == 32 && c.xorMaskData && c.lengthXorMask >= static_cast<UINT32>(c.width) * c.height * 4u)
		{
			for (UINT32 i = 0; i < static_cast<UINT32>(c.width) * c.height; ++i)
				if (c.xorMaskData[i * 4 + 3] > 0) ++pointerOpaquePixels;
		}
		else if (c.xorMaskData && c.lengthXorMask > 0)
			pointerOpaquePixels += c.width * c.height;
		pointerHidden = false;
		return TRUE;
	};
	auto onPointerLarge = [](rdpContext*, const POINTER_LARGE_UPDATE* p) -> BOOL {
		if (!p) return FALSE;
		++pointerUpdates;
		pointerWidth = p->width;
		pointerHeight = p->height;
		if (p->xorBpp == 32 && p->xorMaskData && p->lengthXorMask >= static_cast<UINT32>(p->width) * p->height * 4u)
		{
			for (UINT32 i = 0; i < static_cast<UINT32>(p->width) * p->height; ++i)
				if (p->xorMaskData[i * 4 + 3] > 0) ++pointerOpaquePixels;
		}
		else if (p->xorMaskData && p->lengthXorMask > 0)
			pointerOpaquePixels += p->width * p->height;
		pointerHidden = false;
		return TRUE;
	};
	auto onPointerColor = [](rdpContext*, const POINTER_COLOR_UPDATE* p) -> BOOL {
		if (!p) return FALSE;
		++pointerUpdates;
		pointerWidth = p->width;
		pointerHeight = p->height;
		if (p->xorMaskData && p->lengthXorMask > 0) pointerOpaquePixels += p->width * p->height;
		pointerHidden = false;
		return TRUE;
	};
	auto onPointerCached = [](rdpContext*, const POINTER_CACHED_UPDATE*) -> BOOL {
		++pointerCachedCount;
		pointerHidden = false;
		return TRUE;
	};
	ctx->update->SurfaceBits = surface;
	ctx->update->SurfaceFrameMarker = frameMarker;
	ctx->update->BitmapUpdate = bitmap;
	if (std::getenv("QILANTE_TEST_DUAL"))
	{
		rdpMonitor monitors[2]{};
		for (auto& monitor : monitors)
		{
			monitor.width = requestedWidth / 2;
			monitor.height = requestedHeight;
			monitor.attributes.desktopScaleFactor = monitor.attributes.deviceScaleFactor = 100;
		}
		monitors[0].is_primary = TRUE;
		monitors[1].x = -monitors[1].width;
		if (!freerdp_settings_set_monitor_def_array_sorted(settings, monitors, 2) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_UseMultimon, TRUE)) return 2;
	}
	checkingPrompt = argv[2][0] == 'P' || argv[2][0] == '9';
	const bool disableMarkers = std::getenv("QILANTE_TEST_NO_MARKERS") != nullptr;
	if (disableMarkers)
	{
		// FreeRDP copies the server's marker flag during Demand Active. Clear both
		// representations before Confirm Active to emulate a marker-less client.
		auto disable = [](void* context, const ActivatedEventArgs*) {
			auto* s = static_cast<rdpContext*>(context)->settings;
			const auto flags = freerdp_settings_get_uint32(s, FreeRDP_SurfaceCommandsSupported);
			if (!freerdp_settings_set_uint32(s, FreeRDP_SurfaceCommandsSupported, flags & ~SURFCMDS_FRAME_MARKER) ||
			    !freerdp_settings_set_bool(s, FreeRDP_SurfaceFrameMarkerEnabled, FALSE))
				failed = true;
		};
		if (PubSub_SubscribeActivated(ctx->pubSub, disable) < 0) return 2;
	}
	expectMarkers = checkingPrompt && !expectBitmap && !disableMarkers;
	const bool connected = freerdp_connect(client);
	ctx->update->pointer->PointerSystem = onPointer;
	ctx->update->pointer->PointerNew = onPointerNew;
	ctx->update->pointer->PointerLarge = onPointerLarge;
	ctx->update->pointer->PointerColor = onPointerColor;
	ctx->update->pointer->PointerCached = onPointerCached;
	const auto sizeIs = [&](unsigned width, unsigned height) {
		return freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth) == width &&
		       freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight) == height;
	};
	if (connected && (checkingPrompt ? !sizeIs(loginWidth, loginHeight)
	                                 : requestedWidth && !sizeIs(requestedWidth, requestedHeight)))
		failed = true;
	if (connected && argv[2][0] == '7')
	{
		Sleep(300);
		if (!exerciseInput(ctx->input)) failed = true;
	}
	if (connected && argv[2][0] == '8')
	{
		Sleep(300);
		// Deliberately leave Shift and the left button held when disconnecting.
		if (!freerdp_input_send_keyboard_event(ctx->input, 0, 0x2a) ||
		    !freerdp_input_send_mouse_event(ctx->input, PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1, 450, 350))
			failed = true;
	}
	if (connected && launchTerminal)
	{
		auto* input = ctx->input;
		if (!freerdp_input_send_mouse_event(input, PTR_FLAGS_MOVE, 340, 22) ||
		    !freerdp_input_send_mouse_event(input, PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1, 340, 22) ||
		    !freerdp_input_send_mouse_event(input, PTR_FLAGS_BUTTON1, 340, 22))
			failed = true;
	}
	const bool prompt = argv[2][0] == '9' || argv[2][0] == 'P';
	const bool waitForRedraw = argc == 4 && std::string_view(argv[3]) == "nsc-client16";
	if (connected && waitForRedraw && freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth) != 32)
		failed = true;
	const unsigned screen = requestedWidth ? requestedWidth * requestedHeight : 1280 * 720;
	unsigned beforeSubmit = 0;
	bool clicked = false;
	const auto start = std::chrono::steady_clock::now();
	auto end = start + std::chrono::seconds(prompt ? 4 : plasma ? 3 : launchTerminal ? 2 : 1);
	// A cold Plasma launch can outlast the initial sign-in redraws.
	if (prompt && waitForRedraw) end += std::chrono::seconds(6);
	while (connected && std::chrono::steady_clock::now() < end)
	{
		if (prompt && waitForRedraw && clicked && pixels - beforeSubmit >= screen &&
		    sizeIs(requestedWidth, requestedHeight)) break;
		const bool ready = expectMarkers ? fullFrames >= (waitForRedraw ? 2u : 1u) &&
		                                   (!waitForRedraw || partialFrames > 0) && !frameOpen
		                                 : pixels >= (waitForRedraw ? 2 : 1) * loginWidth * loginHeight;
		if (prompt && !clicked && ready)
		{
			beforeSubmit = pixels;
			checkingPrompt = false;
			fprintf(stderr, "Sign-in text pixels: %u\n", promptText);
			if (promptText < 200) failed = true;
			// Start with a scan code, then exercise Unicode and Enter.
			auto key = [&](UINT8 scan) {
				return freerdp_input_send_keyboard_event(ctx->input, 0, scan) &&
				       freerdp_input_send_keyboard_event(ctx->input, KBD_FLAGS_RELEASE, scan);
			};
			if (const auto* name = std::getenv("QILANTE_TYPE_USER"))
			{
				if (testUser && *testUser && !key(0x0f)) failed = true;
				for (const char* c = name; *c; ++c)
					if (!freerdp_input_send_unicode_keyboard_event(ctx->input, 0, *c) ||
					    !freerdp_input_send_unicode_keyboard_event(ctx->input, KBD_FLAGS_RELEASE, *c)) failed = true;
				if (!key(0x1c)) failed = true;
			}
			if (!key(0x21)) failed = true; // f
			for (const char* c = argv[2][0] == '9' ? "ixture" : "ail"; *c; ++c)
				if (!freerdp_input_send_unicode_keyboard_event(ctx->input, 0, *c) ||
				    !freerdp_input_send_unicode_keyboard_event(ctx->input, KBD_FLAGS_RELEASE, *c)) failed = true;
			if (!key(0x1c)) failed = true;
			clicked = true;
		}
		if (plasma && !clicked && std::chrono::steady_clock::now() - start > std::chrono::seconds(1))
		{
			auto* input = ctx->input;
			if (!freerdp_input_send_mouse_event(input, PTR_FLAGS_MOVE, 30, 690))
				failed = true;
			// Give the panel a frame to receive pointer focus before the click.
			Sleep(300);
			if (!freerdp_input_send_mouse_event(input, PTR_FLAGS_DOWN | PTR_FLAGS_BUTTON1, 30, 690) ||
			    !freerdp_input_send_mouse_event(input, PTR_FLAGS_BUTTON1, 30, 690))
				failed = true;
			clicked = true;
		}
		HANDLE handles[64];
		auto count = freerdp_get_event_handles(ctx, handles, 64);
		if (!count || WaitForMultipleObjects(count, handles, FALSE, 100) == WAIT_FAILED ||
		    !freerdp_check_event_handles(ctx)) break;
	}
	fprintf(stderr, "connected=%d tiles=%d\n", connected, tiles);
	if (prompt)
	{
		fprintf(stderr, "Sign-in frames: full=%u partial=%u\n", fullFrames, partialFrames);
		if (frameOpen) failed = true;
		if (argv[2][0] == '9' && requestedWidth && !sizeIs(requestedWidth, requestedHeight)) failed = true;
	}
	freerdp_disconnect(client);
	freerdp_context_free(client);
	freerdp_free(client);
	nsc_context_free(decoder);
	if (reference) fprintf(stderr, "Maximum channel error: %d/255\n", maxError);
	if (std::getenv("QILANTE_CHECK_CURSOR"))
	{
		fprintf(stderr, "RDP cursor updates=%u cached=%u size=%ux%u opaque=%u embedded=%u hidden=%d\n",
		        pointerUpdates, pointerCachedCount, pointerWidth, pointerHeight, pointerOpaquePixels,
		        cursorPixels, pointerHidden);
		if (!pointerUpdates || !pointerCachedCount || !pointerWidth || !pointerHeight ||
		    !pointerOpaquePixels || pointerHidden)
			return 1;
		if (std::getenv("QILANTE_CHECK_NO_EMBEDDED_CURSOR") && cursorPixels != 0)
			return 1;
	}
	if (const auto* expected = std::getenv("QILANTE_HIDE_POINTER"))
		if (pointerHidden != (*expected == '1')) return 1;
	if (failed || maxError > (expectBitmap == 16 ? 7 : expectBitmap ? 0 : 4)) return 1;
	if (argv[2][0] == '0') return connected || tiles;
	if (!connected) return 1;
	if (prompt) return !clicked || (argv[2][0] == '9' ? pixels - beforeSubmit < screen : pixels - beforeSubmit >= loginWidth * loginHeight);
	if (virtualTest)
	{
		fprintf(stderr, "Terminal pixels: %u\n", terminalPixels);
		return pixels < screen || terminalPixels < 10000;
	}
	if (plasma) return !clicked || pixels < screen + screen / 3;
	if (argv[2][0] == '6' || argv[2][0] == '7' || argv[2][0] == '8') return pixels < screen;
	if (argv[2][0] == '1') return pixels != screen;
	return pixels <= screen || pixels >= 10 * screen;
}
