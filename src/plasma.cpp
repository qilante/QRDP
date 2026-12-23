#include "plasma.h"
#include "fake-input.h"
#include "zkde-screencast-unstable-v1.h"
#ifdef QILANTE_XDG_OUTPUT
#include "xdg-output-unstable-v1.h"
#endif
#include <wayland-client.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include <algorithm>
#include <atomic>

namespace qilantep
{
static std::atomic<int> sessionCompositor{0};

void setSessionCompositor(int pid)
{
	sessionCompositor.store(pid);
}

struct Plasma
{
	wl_display *display{};
	wl_output *output{};
	zkde_screencast_unstable_v1 *cast{};
	zkde_screencast_stream_unstable_v1 *stream{};
	org_kde_kwin_fake_input *input{};
#ifdef QILANTE_XDG_OUTPUT
	zxdg_output_manager_v1 *xdgOutputManager{};
	zxdg_output_v1 *xdgOutput{};
#endif
	int32_t physicalWidth{};
	int32_t physicalHeight{};
	int32_t integerScale{1};
	int32_t logicalX{};
	int32_t logicalY{};
	int32_t logicalWidth{};
	int32_t logicalHeight{};
	bool control{};
	bool unicode{};
	uint32_t node{};
	bool failed{};
	bool baselineValid{};
	wl_fixed_t baselineX{};
	wl_fixed_t baselineY{};

	~Plasma()
	{
		if (stream)
			zkde_screencast_stream_unstable_v1_close(stream);
		if (cast)
			zkde_screencast_unstable_v1_destroy(cast);
		if (input)
			org_kde_kwin_fake_input_destroy(input);
#ifdef QILANTE_XDG_OUTPUT
		if (xdgOutput)
			zxdg_output_v1_destroy(xdgOutput);
		if (xdgOutputManager)
			zxdg_output_manager_v1_destroy(xdgOutputManager);
#endif
		if (output)
			wl_output_destroy(output);
		if (display)
		{
			wl_display_flush(display);
			wl_display_disconnect(display);
		}
	}
};

static void outputGeometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t,
                           int32_t, const char *, const char *, int32_t) {}

static void outputMode(void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t)
{
	if (flags & WL_OUTPUT_MODE_CURRENT)
	{
		auto &p = *static_cast<Plasma *>(data);
		p.baselineValid = false;
		p.physicalWidth = width;
		p.physicalHeight = height;
	}
}

static void outputDone(void *, wl_output *) {}

static void outputScale(void *data, wl_output *, int32_t factor)
{
	if (factor > 0)
	{
		auto &p = *static_cast<Plasma *>(data);
		p.integerScale = factor;
		p.baselineValid = false;
	}
}

#ifdef QILANTE_XDG_OUTPUT
static void xdgOutputLogicalPosition(void *data, zxdg_output_v1 *, int32_t x, int32_t y)
{
	auto &p = *static_cast<Plasma *>(data);
	if (p.logicalX != x || p.logicalY != y)
		p.baselineValid = false;
	p.logicalX = x;
	p.logicalY = y;
}

static void xdgOutputLogicalSize(void *data, zxdg_output_v1 *, int32_t width, int32_t height)
{
	auto &p = *static_cast<Plasma *>(data);
	if (p.logicalWidth != width || p.logicalHeight != height)
		p.baselineValid = false;
	p.logicalWidth = width;
	p.logicalHeight = height;
}

static void xdgOutputDone(void *, zxdg_output_v1 *) {}
static void xdgOutputName(void *, zxdg_output_v1 *, const char *) {}
static void xdgOutputDescription(void *, zxdg_output_v1 *, const char *) {}
#endif

static void global(void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t version)
{
	auto &p = *static_cast<Plasma *>(data);
	if (!p.output && !strcmp(type, "wl_output"))
	{
		p.output = static_cast<wl_output *>(
			wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 2u)));
		if (p.control && p.output)
		{
			static const wl_output_listener outputListener = [] {
				wl_output_listener l{};
				l.geometry = outputGeometry;
				l.mode = outputMode;
				l.done = outputDone;
				l.scale = outputScale;
				return l;
			}();
			wl_output_add_listener(p.output, &outputListener, &p);
		}
	}
#ifdef QILANTE_XDG_OUTPUT
	if (p.control && !p.xdgOutputManager && !strcmp(type, "zxdg_output_manager_v1"))
		p.xdgOutputManager = static_cast<zxdg_output_manager_v1 *>(
			wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, std::min(version, 3u)));
#endif
	if (!p.control && !strcmp(type, "zkde_screencast_unstable_v1"))
		p.cast = static_cast<zkde_screencast_unstable_v1 *>(
			wl_registry_bind(registry, name, &zkde_screencast_unstable_v1_interface, 1));
#ifdef ORG_KDE_KWIN_FAKE_INPUT_KEYBOARD_KEYSYM_SINCE_VERSION
	if (version >= 6 && !strcmp(type, "org_kde_kwin_fake_input"))
		p.unicode = true;
#endif
	if (p.control && version >= 5 && !strcmp(type, "org_kde_kwin_fake_input"))
		p.input = static_cast<org_kde_kwin_fake_input *>(wl_registry_bind(
			registry, name, &org_kde_kwin_fake_input_interface,
			std::min(version, static_cast<uint32_t>(org_kde_kwin_fake_input_interface.version))));
}

Plasma *connectPlasma(bool control)
{
	// Never fall back to the user's normal Wayland socket.
	const auto sessionPid = sessionCompositor.load();
	const auto expected = std::to_string(sessionPid);
	const char *pid = sessionPid ? expected.c_str() : std::getenv("QILANTE_KWIN_PID");
	if (!pid || std::getenv("WAYLAND_SOCKET"))
		return nullptr;
	auto p = std::make_unique<Plasma>();
	p->control = control;
	p->display = wl_display_connect("wayland-qilante");
	if (!p->display)
		return nullptr;
	ucred peer{};
	socklen_t len = sizeof(peer);
	if (getsockopt(wl_display_get_fd(p->display), SOL_SOCKET, SO_PEERCRED, &peer, &len) ||
		peer.uid != getuid() || std::to_string(peer.pid) != pid)
		return nullptr;
	static const wl_registry_listener listener{global, [](void *, wl_registry *, uint32_t) {}};
	auto *registry = wl_display_get_registry(p->display);
	wl_registry_add_listener(registry, &listener, p.get());
	int rc = wl_display_roundtrip(p->display);
	wl_registry_destroy(registry);
	if (rc < 0 || (control ? !p->input : (!p->cast || !p->output)))
		return nullptr;
	if (control)
	{
#ifdef QILANTE_XDG_OUTPUT
		if (p->output && p->xdgOutputManager)
		{
			p->xdgOutput = zxdg_output_manager_v1_get_xdg_output(p->xdgOutputManager, p->output);
			if (p->xdgOutput)
			{
				static const zxdg_output_v1_listener xdgListener{
					xdgOutputLogicalPosition, xdgOutputLogicalSize,
					xdgOutputDone, xdgOutputName, xdgOutputDescription};
				zxdg_output_v1_add_listener(p->xdgOutput, &xdgListener, p.get());
			}
		}
#endif
		if (p->output && wl_display_roundtrip(p->display) < 0)
			return nullptr;
		org_kde_kwin_fake_input_authenticate(p->input, "QilanteRDP", "Private virtual desktop");
	}
	return p.release();
}

uint32_t plasmaStreamNode(Plasma *p, bool cursorMetadata)
{
	if (!p)
		throw std::runtime_error("Private KWin display or screencast protocol unavailable");
	static const zkde_screencast_stream_unstable_v1_listener listener{
		[](void *data, auto *) { static_cast<Plasma *>(data)->failed = true; },
		[](void *data, auto *, uint32_t node) { static_cast<Plasma *>(data)->node = node; },
		[](void *data, auto *, const char *error) {
			fprintf(stderr, "KWin capture: %s\n", error);
			static_cast<Plasma *>(data)->failed = true;
		},
		nullptr};
	for (int attempt = 0; attempt < 3; ++attempt)
	{
		p->failed = false;
		p->node = 0;

		p->stream = zkde_screencast_unstable_v1_stream_output(p->cast, p->output,
		    cursorMetadata ? ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_METADATA
		                   : ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_EMBEDDED);
		if (!p->stream)
			throw std::runtime_error("Failed to create KWin PipeWire screencast stream");
		zkde_screencast_stream_unstable_v1_add_listener(p->stream, &listener, p);

		pollfd fd{wl_display_get_fd(p->display), POLLIN, 0};
		for (int i = 0; i < 100 && !p->failed && !p->node; ++i)
		{
			wl_display_flush(p->display);
			if (poll(&fd, 1, 100) > 0 && wl_display_dispatch(p->display) < 0)
				throw std::runtime_error("Wayland dispatch error during PipeWire stream negotiation");
		}

		if (p->node && !p->failed)
			return p->node;
		if (!p->failed || attempt == 2)
			break;

		zkde_screencast_stream_unstable_v1_close(p->stream);
		p->stream = nullptr;
		wl_display_flush(p->display);
		fprintf(stderr, "KWin PipeWire screencast attempt %d failed, retrying in %d ms\n", attempt + 1, 250 * (attempt + 1));
		usleep(250000 * (attempt + 1));
	}

	throw std::runtime_error("KWin did not provide a PipeWire stream; check PipeWire with wpctl status");
}

void disconnectPlasma(Plasma *p)
{
	delete p;
}
void plasmaKey(Plasma *p, unsigned key, bool pressed)
{
	org_kde_kwin_fake_input_keyboard_key(p->input, key - 8, pressed);
	wl_display_flush(p->display);
}
bool plasmaSupportsUnicode(const Plasma *p)
{
	return p && p->unicode;
}

void plasmaCharacter(Plasma *p, uint32_t character)
{
#ifdef ORG_KDE_KWIN_FAKE_INPUT_KEYBOARD_KEYSYM_SINCE_VERSION
	if (org_kde_kwin_fake_input_get_version(p->input) < 6)
		return;
	auto sym = xkb_utf32_to_keysym(character);
	if (character == '\n')
		sym = XKB_KEY_Return;
	if (sym == XKB_KEY_NoSymbol)
		return;
	org_kde_kwin_fake_input_keyboard_keysym(p->input, sym, 1);
	org_kde_kwin_fake_input_keyboard_keysym(p->input, sym, 0);
	wl_display_flush(p->display);
#endif
}
void plasmaButton(Plasma *p, unsigned button, bool pressed)
{
	const unsigned buttons[] = {0, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT, BTN_SIDE, BTN_EXTRA};
	org_kde_kwin_fake_input_button(p->input, buttons[button], pressed);
	wl_display_flush(p->display);
}
static void dispatchPending(Plasma *p)
{
	while (wl_display_prepare_read(p->display) != 0)
		if (wl_display_dispatch_pending(p->display) < 0)
			return;
	wl_display_flush(p->display);
	pollfd fd{wl_display_get_fd(p->display), POLLIN, 0};
	if (poll(&fd, 1, 0) > 0)
		wl_display_read_events(p->display);
	else
		wl_display_cancel_read(p->display);
	wl_display_dispatch_pending(p->display);
}

void plasmaMove(Plasma *p, unsigned x, unsigned y, bool motion)
{
	dispatchPending(p);
	double lx = static_cast<double>(x);
	double ly = static_cast<double>(y);
	if (p->logicalWidth > 0 && p->logicalHeight > 0 &&
	    p->physicalWidth > 0 && p->physicalHeight > 0)
	{
		lx = p->logicalX + (lx * p->logicalWidth) / p->physicalWidth;
		ly = p->logicalY + (ly * p->logicalHeight) / p->physicalHeight;
	}
	else if (p->integerScale > 1)
	{
		lx /= p->integerScale;
		ly /= p->integerScale;
	}
	const auto cx = wl_fixed_from_double(lx), cy = wl_fixed_from_double(ly);
	// KWin forwards deltas to locked surfaces and ignores absolute motion there.
	// Keep the absolute update to resync the desktop when the lock ends.
	if (motion && p->baselineValid)
	{
		const auto dx = cx - p->baselineX;
		const auto dy = cy - p->baselineY;
		if (dx != 0 || dy != 0)
		{
			org_kde_kwin_fake_input_pointer_motion(p->input, dx, dy);
		}
	}
	p->baselineX = cx;
	p->baselineY = cy;
	p->baselineValid = true;
	org_kde_kwin_fake_input_pointer_motion_absolute(p->input, cx, cy);
	wl_display_flush(p->display);
}
void plasmaScroll(Plasma *p, bool horizontal, int delta)
{
	org_kde_kwin_fake_input_axis(p->input, horizontal,
								 wl_fixed_from_double((horizontal ? delta : -delta) / 8.0));
	wl_display_flush(p->display);
}
} // namespace qilantep
