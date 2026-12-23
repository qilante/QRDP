#pragma once
#include <string>
#include <cstdint>

namespace qilantep
{
struct Plasma;
void setSessionCompositor(int pid);
Plasma *connectPlasma(bool control);
uint32_t plasmaStreamNode(Plasma *, bool cursorMetadata);
void disconnectPlasma(Plasma *);
void plasmaKey(Plasma *, unsigned key, bool pressed);
bool plasmaSupportsUnicode(const Plasma *);
void plasmaCharacter(Plasma *, uint32_t character);
void plasmaButton(Plasma *, unsigned button, bool pressed);
void plasmaMove(Plasma *, unsigned x, unsigned y, bool motion);
void plasmaScroll(Plasma *, bool horizontal, int delta);
} // namespace qilantep
