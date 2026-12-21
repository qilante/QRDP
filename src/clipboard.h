#pragma once

#include <string>
#include <vector>
#include <chrono>

#include <freerdp/peer.h>

namespace qilantep
{

class Clipboard
{
public:
	explicit Clipboard(freerdp_peer* peer);
	~Clipboard();

	bool attach();
	void poll();
	void detach();

private:
	freerdp_peer* peer_;
	decltype(freerdp_peer::ReceiveChannelData) previous_ = nullptr;
	UINT16 channelId_;
	bool attached_;
	bool capsSent_;
	bool pending_;  /* true while we have an outstanding format-data request */
	bool failed_;   /* set on first attach failure; no retries */

	/* Fragment reassembly (bounded). */
	std::vector<BYTE> fragBuf_;
	size_t fragTotal_;
	size_t fragRecv_;

	/* Local-clipboard change detection (polled with throttle). */
	std::string lastLocal_;
	using Clock = std::chrono::steady_clock;
	Clock::time_point lastCheck_;

	static BOOL onChannelData(freerdp_peer* peer, UINT16 channelId, const BYTE* data,
	                          size_t size, UINT32 flags, size_t totalSize);

	void handleBytes(const BYTE* data, size_t size);
	void handleMonitorReady();
	void handleCaps(const BYTE* data, size_t size);
	void handleFormatList(const BYTE* data, size_t size);
	void handleFormatDataRequest(const BYTE* data, size_t size);
	void handleFormatDataResponse(const BYTE* data, size_t len);

	bool sendPdu(wStream* s);
	bool sendCaps();
	bool sendFormatList();
	bool sendFormatListResponse(bool ok);
	bool sendFormatDataRequest(UINT32 formatId);
	bool sendFormatDataResponse(const BYTE* data, size_t size);

	static bool readLocal(std::string& out);
	static bool writeLocal(const std::string& text);
};

} // namespace qilantep
