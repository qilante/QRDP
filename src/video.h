#pragma once
#include "capture.h"
#include <freerdp/freerdp.h>

namespace qilantep
{
// One virtual channel manager per peer. Layout changes are applied on the peer thread.
class Video
{
	struct State;
	std::unique_ptr<State> state;
public:
	static bool initialize();
	Video(rdpContext* context, bool graphics);
#ifdef QILANTE_DISP
	bool pollDisplay();
	bool takeLayout(unsigned& width, unsigned& height);
	enum class ResizeResult { Applied, Unchanged, Failed };
	ResizeResult resize(unsigned width, unsigned height, unsigned bitrate);
#endif
	~Video();
	bool poll(unsigned width, unsigned height, unsigned bitrate, bool& refresh);
	DWORD eventHandles(HANDLE* out, DWORD max) const;
	bool active() const;
	bool pending() const;
	bool congested() const;
	bool send(const std::shared_ptr<const Frame>& frame, bool refresh, uint64_t& bytes);
};
}
