#pragma once
#include <freerdp/input.h>

namespace qilantep
{
struct VirtualInput;
bool currentDisplaySize(unsigned& width, unsigned& height);
VirtualInput *openVirtualInput(bool current, struct Capture* portal);
void closeVirtualInput(VirtualInput *device);
BOOL pointerEvent(VirtualInput *device, UINT16 flags, UINT16 x, UINT16 y);
BOOL extendedPointerEvent(VirtualInput *, UINT16 flags, UINT16 x, UINT16 y);
BOOL unicodeEvent(VirtualInput *, UINT16 flags, UINT16 code);
void resetInput(VirtualInput *);
BOOL keyEvent(VirtualInput *device, UINT16 flags, UINT8 code);
} // namespace qilantep
