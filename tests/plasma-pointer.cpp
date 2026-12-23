#include "plasma.h"
#include "capture.h"
#include "config.h"
#include <SDL2/SDL.h>
#include <cassert>
#include <cstdlib>

using namespace qilantep;

static void pump()
{
	for (int i = 0; i < 30; ++i)
	{
		SDL_PumpEvents();
		SDL_Delay(10);
	}
}

int main(int argc, char * argv[])
{
	(void)argc;
	(void)argv;

	setenv("SDL_VIDEODRIVER", "wayland", 1);
	assert(SDL_Init(SDL_INIT_VIDEO) == 0);

	SDL_Window * window = SDL_CreateWindow(
		"Plasma Pointer Integration Test", 0, 0, 800, 600,
		SDL_WINDOW_FULLSCREEN_DESKTOP);
	assert(window != nullptr);

	SDL_Renderer * renderer = SDL_CreateRenderer(window, -1, 0);
	assert(renderer != nullptr);

	SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
	SDL_RenderClear(renderer);
	SDL_RenderPresent(renderer);

	pump();

	Config config;
	config.control = true;
	config.virtualDesktop = true;
	unsigned capW = 800, capH = 600;
	Capture cap;
	cap.start(capW, capH, config);
	auto assertCursor = [&](bool visible)
	{
		std::uint64_t serial = 0;
		const auto cursor = cap.latestCursor(serial);
		assert(cursor && cursor->visible == visible);
	};

	Plasma * plasma = connectPlasma(true);
	assert(plasma != nullptr);

	plasmaMove(plasma, 400, 300, false);

	pump();

	int mx = 0, my = 0;
	SDL_GetMouseState(&mx, &my);
	assert(mx == 400 && my == 300);
	assertCursor(true);

	assert(SDL_SetRelativeMouseMode(SDL_TRUE) == 0);
	SDL_RenderClear(renderer);
	SDL_RenderPresent(renderer);

	pump();
	assertCursor(false);

	int rx = 0, ry = 0;
	SDL_GetRelativeMouseState(&rx, &ry);

	plasmaMove(plasma, 420, 290, true);
	plasmaMove(plasma, 420, 290, true);
	plasmaMove(plasma, 410, 280, true);

	pump();

	rx = 0;
	ry = 0;
	SDL_GetRelativeMouseState(&rx, &ry);
	assert(rx == 10);
	assert(ry == -20);
	assertCursor(false);

	SDL_HideWindow(window);
	pump();
	assert(SDL_GetKeyboardFocus() != window);
	assertCursor(true);

	assert(SDL_SetRelativeMouseMode(SDL_FALSE) == 0);
	SDL_ShowWindow(window);
	SDL_RenderPresent(renderer);
	pump();

	plasmaMove(plasma, 320, 210, true);

	pump();

	mx = 0;
	my = 0;
	SDL_GetMouseState(&mx, &my);
	assert(mx == 320 && my == 210);
	assertCursor(true);

	disconnectPlasma(plasma);
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();
	return 0;
}
