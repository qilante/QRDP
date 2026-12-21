#pragma once
#include "capture.h"
#include <freerdp/freerdp.h>

namespace qilantep
{
// One graphics channel per peer. All callbacks run on the peer's event loop.
class Video
{
	struct State;
	std::unique_ptr<State> state;
public:
	static bool initialize();
	explicit Video(rdpContext* context);
	~Video();
	bool poll(unsigned width, unsigned height, unsigned bitrate, bool& refresh);
	DWORD eventHandles(HANDLE* out, DWORD max) const;
	bool active() const;
	bool pending() const;
	bool congested() const;
	bool send(const std::shared_ptr<const Frame>& frame, bool refresh, uint64_t& bytes);
};
}
