#include "plasma.h"
#include "capture.h"
#include <linux/input-event-codes.h>
#ifdef QILANTE_PLASMA
#include <xkbcommon/xkbcommon.h>
#endif
#include "virtualinput.h"
#include <winpr/input.h>
#include <X11/extensions/XTest.h>
#include <cstdlib>
#include <cstring>

namespace qilantep
{
struct VirtualInput
{
	Display *display{};
	Plasma *plasma{};
	Capture *portal{};
	bool keys[256]{};
	bool buttons[6]{};
	int wheel[2]{};
	UINT16 highSurrogate{};
};

bool currentDisplaySize(unsigned& width, unsigned& height)
{
	const auto* name = std::getenv("DISPLAY");
	if (!name || name[0] != ':' || !name[1] || std::strspn(name + 1, "0123456789.") != std::strlen(name + 1))
		return false;
	auto* display = XOpenDisplay(name);
	if (!display) return false;
	width = DisplayWidth(display, DefaultScreen(display));
	height = DisplayHeight(display, DefaultScreen(display));
	XCloseDisplay(display);
	return width >= 64 && height >= 64 && width <= 8192 && height <= 8192;
}

VirtualInput *openVirtualInput(bool current, Capture* portal)
{
	if (portal) return new VirtualInput{nullptr, nullptr, portal};
#ifdef QILANTE_PLASMA
	if (!current && (std::getenv("QILANTE_KWIN_PID") || std::getenv("QILANTE_PAM_SESSION")))
	{
		auto *p = connectPlasma(true);
		return p ? new VirtualInput{nullptr, p} : nullptr;
	}
#endif
	const char *name = std::getenv(current ? "DISPLAY" : "QILANTE_XVFB_DISPLAY");
	if (!name || !*name)
		return nullptr;
	auto *display = XOpenDisplay(name);
	if (!display)
		return nullptr;
	int event, error, major, minor;
	if (!XTestQueryExtension(display, &event, &error, &major, &minor))
	{
		XCloseDisplay(display);
		return nullptr;
	}
	return new VirtualInput{display};
}

static void setButton(VirtualInput *device, unsigned button, bool down)
{
	if (device->buttons[button] == down)
		return;
	device->buttons[button] = down;
	if (device->portal)
	{
		const int codes[] = {0, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT, BTN_SIDE, BTN_EXTRA};
		return device->portal->portalInput("NotifyPointerButton", codes[button], down);
	}
#ifdef QILANTE_PLASMA
	if (device->plasma)
		return plasmaButton(device->plasma, button, down);
#endif
	// X11 reserves buttons 4 through 7 for wheel events.
	XTestFakeButtonEvent(device->display, button > 3 ? button + 4 : button, down, CurrentTime);
	XFlush(device->display);
}

static void setKey(VirtualInput *device, unsigned key, bool down)
{
	if (key < 8 || key >= 256)
		return;
	if (!down && !device->keys[key])
		return;
	device->keys[key] = down;
	if (device->portal)
		return device->portal->portalInput("NotifyKeyboardKeycode", key - 8, down);
#ifdef QILANTE_PLASMA
	if (device->plasma)
		return plasmaKey(device->plasma, key, down);
#endif
	XTestFakeKeyEvent(device->display, key, down, CurrentTime);
	XFlush(device->display);
}

void resetInput(VirtualInput *device)
{
	if (!device)
		return;
	for (unsigned i = 1; i < 6; ++i)
		setButton(device, i, false);
	for (unsigned i = 8; i < 256; ++i)
		setKey(device, i, false);
	device->wheel[0] = device->wheel[1] = 0;
	device->highSurrogate = 0;
}

void closeVirtualInput(VirtualInput *device)
{
	if (!device)
		return;
	resetInput(device);
#ifdef QILANTE_PLASMA
	disconnectPlasma(device->plasma);
#endif
	if (device->display)
		XCloseDisplay(device->display);
	delete device;
}

static void move(VirtualInput *device, UINT16 x, UINT16 y, [[maybe_unused]] bool motion)
{
	if (device->portal) return device->portal->portalMotion(x, y);
#ifdef QILANTE_PLASMA
	if (device->plasma)
		return plasmaMove(device->plasma, x, y, motion);
#endif
	XTestFakeMotionEvent(device->display, 0, x, y, CurrentTime);
	XFlush(device->display);
}

static void scroll(VirtualInput *device, UINT16 flags)
{
	const bool horizontal = flags & PTR_FLAGS_HWHEEL;
	// Wheel rotation is a signed nine-bit quantity, 120 units per detent.
	int delta = flags & WheelRotationMask;
	if (flags & PTR_FLAGS_WHEEL_NEGATIVE)
		delta -= 512;
#ifdef QILANTE_PLASMA
	if (device->plasma)
		return plasmaScroll(device->plasma, horizontal, delta);
#endif
	if (device->portal)
		return device->portal->portalScroll(horizontal, delta);
	auto &remainder = device->wheel[horizontal];
	remainder += delta;
	while (std::abs(remainder) >= 120)
	{
		const unsigned button = horizontal ? (remainder > 0 ? 7 : 6) : (remainder > 0 ? 4 : 5);
		XTestFakeButtonEvent(device->display, button, True, CurrentTime);
		XTestFakeButtonEvent(device->display, button, False, CurrentTime);
		remainder += remainder > 0 ? -120 : 120;
	}
	XFlush(device->display);
}

BOOL pointerEvent(VirtualInput *device, UINT16 flags, UINT16 x, UINT16 y)
{
	if (!device)
		return TRUE;
	if (flags & (PTR_FLAGS_WHEEL | PTR_FLAGS_HWHEEL))
		scroll(device, flags);
	else
	{
		move(device, x, y, (flags & PTR_FLAGS_MOVE) != 0);
		const unsigned masks[] = {0, PTR_FLAGS_BUTTON1, PTR_FLAGS_BUTTON3, PTR_FLAGS_BUTTON2};
		for (unsigned i = 1; i < 4; ++i)
			if (flags & masks[i])
				setButton(device, i, flags & PTR_FLAGS_DOWN);
	}
	return TRUE;
}

BOOL extendedPointerEvent(VirtualInput *device, UINT16 flags, UINT16 x, UINT16 y)
{
	if (!device)
		return TRUE;
	move(device, x, y, false);
	if (flags & PTR_XFLAGS_BUTTON1)
		setButton(device, 4, flags & PTR_XFLAGS_DOWN);
	if (flags & PTR_XFLAGS_BUTTON2)
		setButton(device, 5, flags & PTR_XFLAGS_DOWN);
	return TRUE;
}

BOOL keyEvent(VirtualInput *device, UINT16 flags, UINT8 code)
{
	if (!device)
		return TRUE;
	// Set 1 and Linux evdev agree on the main keyboard. Keep physical positions
	// for punctuation, left/right modifiers and keypad keys across layouts.
	const DWORD ext = (flags & KBD_FLAGS_EXTENDED) ? KBDEXT : 0;
	const auto vk = GetVirtualKeyCodeFromVirtualScanCode(code | ext, WINPR_KBD_TYPE_IBM_ENHANCED);
	const auto key = !ext && code && code <= 0x53
						 ? code + 8u
						 : GetKeycodeFromVirtualKeyCode(vk | ext, WINPR_KEYCODE_TYPE_XKB);
	setKey(device, key, !(flags & KBD_FLAGS_RELEASE));
	return TRUE;
}

BOOL unicodeEvent(VirtualInput *device, UINT16 flags, UINT16 code)
{
	// A mobile keyboard may send only the press half of a UTF-16 character.
	if (!device || (flags & KBD_FLAGS_RELEASE))
		return TRUE;
	const auto high = device->highSurrogate;
	device->highSurrogate = 0;
	if (code >= 0xd800 && code <= 0xdbff)
	{
		device->highSurrogate = code;
		return TRUE;
	}
	uint32_t character = code;
	if (code >= 0xdc00 && code <= 0xdfff)
	{
		if (!high)
			return TRUE;
		character = 0x10000 + (high - 0xd800) * 1024 + code - 0xdc00;
	}
#ifdef QILANTE_PLASMA
	if (device->portal)
	{
		auto sym = character == '\n' ? XKB_KEY_Return : xkb_utf32_to_keysym(character);
		if (sym != XKB_KEY_NoSymbol)
		{
			device->portal->portalInput("NotifyKeyboardKeysym", sym, 1);
			device->portal->portalInput("NotifyKeyboardKeysym", sym, 0);
		}
	}
	else if (device->plasma)
		plasmaCharacter(device->plasma, character);
#else
	(void)character;
#endif
	return TRUE;
}
} // namespace qilantep
