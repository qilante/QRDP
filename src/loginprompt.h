#pragma once
#include "capture.h"
#include "diagnostics.h"
#include <cairo.h>
#include <xkbcommon/xkbcommon.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

namespace qilantep
{
// Private to one unauthenticated peer. Never send these keys to the compositor.
class LoginPrompt
{
	xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	xkb_keymap* map = nullptr;
	xkb_state* state = nullptr;
	const char* layout;
	size_t used = 0;
	bool editingName = true;
	bool replaceName = false;

public:
	std::string username;
	char password[513]{};
	// Record only the first occurrence of each event, never key data or coordinates.
	bool gotMouse = false;
	bool gotKey = false;
	bool gotUnicode = false;
	bool gotSync = false;
	bool gotPartial = false;

	void noteOnce(bool& flag, const char* kind)
	{
		if (flag) return;
		flag = true;
		diag::log("sign-in: first %s", kind);
	}

	bool submitted = false;
	bool cancelled = false;
	bool dirty = true;
	bool cursor = true;
	std::chrono::steady_clock::time_point redraw = std::chrono::steady_clock::time_point::max();
	// Independent full-panel deadline, armed by sendFrame while unverified and
	// never reset by typing, so a client that lost its surface recovers.
	std::chrono::steady_clock::time_point repaint = std::chrono::steady_clock::time_point::max();
	static constexpr auto retry = std::chrono::milliseconds(750);
	static constexpr auto repaintInterval = std::chrono::seconds(3);
	static constexpr auto lifetime = std::chrono::seconds(90);
	const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + lifetime;

	LoginPrompt(unsigned id, const char* user)
	{
		if (user && std::strlen(user) <= 256 && g_utf8_validate(user, -1, nullptr))
			username = user;
		editingName = username.empty();
		switch (id)
		{
			case 0x0809: layout = "gb"; break;
			case 0x080a: layout = "latam"; break;
			case 0x040a: case 0x0c0a: layout = "es"; break;
			case 0x0407: layout = "de"; break;
			case 0x040c: layout = "fr"; break;
			case 0x0410: layout = "it"; break;
			default: layout = "us";
		}
		xkb_rule_names names{};
		names.layout = layout;
		if (context) map = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (map) state = xkb_state_new(map);
	}

	~LoginPrompt()
	{
		explicit_bzero(password, sizeof(password));
		xkb_state_unref(state);
		xkb_keymap_unref(map);
		xkb_context_unref(context);
	}

	void sync(bool caps, bool num)
	{
		if (state) xkb_state_update_mask(state, 0, 0, (caps ? (1u << 1) : 0) |
		                                (num ? (1u << 4) : 0), 0, 0, 0);
	}

	void focus(bool name)
	{
		if (submitted || cancelled || name == editingName) return;
		editingName = name;
		replaceName = name && !username.empty();
		if (name)
		{
			explicit_bzero(password, sizeof(password));
			used = 0;
		}
		dirty = true;
	}

	void character(uint32_t ch)
	{
		if (submitted || cancelled) return;
		if (ch == 27) cancelled = true;
		else if (ch == 9) focus(!editingName);
		else if (ch == 13)
		{
			if (username.empty()) focus(true);
			else if (editingName) focus(false);
			else submitted = used > 0;
		}
		else if (editingName)
		{
			if (ch == 8)
			{
				if (replaceName) username.clear();
				else if (!username.empty())
					username.resize(g_utf8_prev_char(username.data() + username.size()) - username.data());
			}
			else if (g_unichar_validate(ch) && g_unichar_isprint(ch))
			{
				if (replaceName) username.clear();
				char encoded[6];
				const auto length = g_unichar_to_utf8(ch, encoded);
				if (username.size() + length <= 256) username.append(encoded, length);
			}
			else return;
			replaceName = false;
			dirty = true;
		}
		else if (ch == 8 && used)
		{
			do { --used; } while (used && (password[used] & 0xc0) == 0x80);
			password[used] = 0;
			dirty = true;
		}
		else if (ch >= 32 && ch != 127 && g_unichar_validate(ch))
		{
			const auto length = g_unichar_to_utf8(ch, nullptr);
			if (used + length >= sizeof(password)) { cancelled = true; return; }
			used += g_unichar_to_utf8(ch, password + used);
			password[used] = 0;
			dirty = true;
		}
	}

	void key(unsigned scan, bool extended, bool up)
	{
		if (!state) { cancelled = true; return; }
		if (extended)
		{
			if (scan == 0x38) scan = 100; // Right Alt
			else if (scan != 0x1c) return;
		}
		xkb_state_update_key(state, scan + 8, up ? XKB_KEY_UP : XKB_KEY_DOWN);
		if (!up) character(scan == 0x0f ? 9 : xkb_state_key_get_utf32(state, scan + 8));
	}

	std::shared_ptr<Frame> draw(int w, int h)
	{
		auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
		auto* cr = cairo_create(surface);
		cairo_set_source_rgb(cr, .09, .14, .21);
		cairo_paint(cr);
		cairo_scale(cr, w / 460., h / 180.);
		cairo_set_source_rgb(cr, .94, .97, 1);
		auto line = [&](int y, int size, const char* text) {
			cairo_move_to(cr, 26, y);
			cairo_set_font_size(cr, size);
			cairo_show_text(cr, text);
		};
		line(32, 21, "QilanteRDP   /   Sign in");
		auto field = [&](int y, const char* label, std::string value, bool active) {
			cairo_set_source_rgb(cr, .86, .91, .98);
			line(y, 15, label);
			cairo_save(cr);
			cairo_rectangle(cr, 125, y - 23, 308, 32);
			cairo_set_source_rgb(cr, .04, .08, .14);
			cairo_fill_preserve(cr);
			if (active) cairo_set_source_rgb(cr, .35, .85, .95);
			else cairo_set_source_rgb(cr, .25, .32, .42);
			cairo_set_line_width(cr, 1.5);
			cairo_stroke_preserve(cr);
			cairo_clip(cr);
			if (active && replaceName)
			{
				cairo_set_source_rgb(cr, .12, .36, .55);
				cairo_paint(cr);
			}
			if (active && cursor) value += "|";
			cairo_set_font_size(cr, 17);
			cairo_text_extents_t extents{};
			cairo_text_extents(cr, value.c_str(), &extents);
			cairo_move_to(cr, std::min(134., 424. - extents.x_advance), y);
			cairo_set_source_rgb(cr, .96, .98, 1);
			cairo_show_text(cr, value.c_str());
			cairo_restore(cr);
		};
		field(70, "Username", username, editingName);
		field(112, "Password", std::string(std::min<long>(30, g_utf8_strlen(password, -1)), '*'), !editingName);
		cairo_set_source_rgb(cr, .6, .82, .94);
		line(155, 13, (std::string("Tab to switch     Enter to continue     Esc to cancel     ") + layout).c_str());
		cairo_surface_flush(surface);
		const auto* data = cairo_image_surface_get_data(surface);
		const int srcStride = cairo_image_surface_get_stride(surface);
		std::shared_ptr<Frame> frame;
		if (data && cairo_status(cr) == CAIRO_STATUS_SUCCESS)
		{
			// CAIRO_FORMAT_RGB24 stores little-endian 0x00RRGGBB, matching BGRx directly.
			frame = std::make_shared<Frame>(static_cast<unsigned>(w), static_cast<unsigned>(h));
			const std::size_t rowBytes = static_cast<std::size_t>(w) * 4;
			for (int y = 0; y < h; ++y)
				std::memcpy(frame->mutableData() + static_cast<std::size_t>(y) * rowBytes,
				            data + static_cast<std::size_t>(y) * srcStride, rowBytes);
		}
		cairo_destroy(cr);
		cairo_surface_destroy(surface);
		dirty = false;
		return frame;
	}
};
}
