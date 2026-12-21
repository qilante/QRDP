#include "clipboard.h"

#include <winpr/crt.h>
#include <winpr/stream.h>
#include <winpr/wtsapi.h>

#include <freerdp/channels/cliprdr.h>
#include <freerdp/channels/wtsvc.h>

#include <cstring>
#include <cstdio>
#include <iconv.h>
#include <csignal>

#define CL_LOG_TAG "qilanterdp.clip"

/* Bound for reassembled fragments; cliprdr text payloads are small. */
#define CLIP_MAX_FRAG (4u * 1024u * 1024u)
/* Bound for local clipboard reads via popen. */
#define CLIP_LOCAL_MAX (1u * 1024u * 1024u)
/* Poll the local clipboard at most this often. */
#define CLIP_POLL_MS 500
/* Short-format-name entry: formatId (4) + name padded to 32. */
#define CLIP_SHORT_ENTRY 36
/* cliprdr fragment flags. */
#define CB_FRAGMENT_FIRST 0x0001u
#define CB_FRAGMENT_LAST  0x0002u

namespace qilantep
{

static thread_local Clipboard* tlsSelf = nullptr;

/* ---- UTF conversion ---- */

static std::string utf16leToUtf8(const BYTE* src, size_t byteLen)
{
	if (byteLen < 2) return {};
	/* Trim trailing UTF-16 terminator. */
	if (byteLen >= 2 && src[byteLen - 2] == 0 && src[byteLen - 1] == 0) byteLen -= 2;
	if (byteLen < 2) return {};
	iconv_t cd = iconv_open("UTF-8", "UTF-16LE");
	if (cd == (iconv_t)-1) return {};
	std::string out(byteLen * 4 + 4, '\0');
	auto* in = const_cast<char*>(reinterpret_cast<const char*>(src));
	size_t inL = byteLen, outL = out.size();
	auto* o = &out[0];
	iconv(cd, &in, &inL, &o, &outL);
	iconv_close(cd);
	out.resize(out.size() - outL);
	while (!out.empty() && out.back() == '\0') out.pop_back();
	size_t n = 0;
	for (size_t i = 0; i < out.size(); ++i) {
		if (out[i] == '\r' && i + 1 < out.size() && out[i + 1] == '\n')
			continue;
		out[n++] = out[i];
	}
	out.resize(n);
	return out;
}

static std::string utf8ToUtf16le(const std::string& s)
{
	if (s.empty()) return {};
	iconv_t cd = iconv_open("UTF-16LE", "UTF-8");
	if (cd == (iconv_t)-1) return {};
	std::string out(s.size() * 2 + 4, '\0');
	auto* in = const_cast<char*>(s.data());
	size_t inL = s.size(), outL = out.size();
	auto* o = &out[0];
	iconv(cd, &in, &inL, &o, &outL);
	iconv_close(cd);
	out.resize(out.size() - outL);
	return out;
}

/* ---- local clipboard (Wayland only) ---- */

static bool runCapture(const char* cmd, std::string& out)
{
	FILE* p = popen(cmd, "r");
	if (!p) return false;
	out.clear();
	char buf[8192];
	size_t n;
	size_t total = 0;
	while ((n = fread(buf, 1, sizeof(buf), p)) > 0) {
		out.append(buf, n);
		total += n;
		if (total > CLIP_LOCAL_MAX) break;
	}
	if (total > CLIP_LOCAL_MAX) out.resize(CLIP_LOCAL_MAX);
	return pclose(p) == 0;
}

bool Clipboard::readLocal(std::string& out)
{
	return runCapture("timeout 1 wl-paste -n --type text 2>/dev/null", out);
}

bool Clipboard::writeLocal(const std::string& text)
{
	if (text.empty()) return false;
	FILE* p = popen("timeout 1 wl-copy --type 'text/plain;charset=utf-8' 2>/dev/null", "w");
	if (!p) return false;
	size_t w = fwrite(text.data(), 1, text.size(), p);
	int flushResult = (fflush(p) == 0) ? 0 : -1;
	int rc = pclose(p);
	return w == text.size() && rc == 0 && flushResult == 0;
}

/* ---- PDU helpers ---- */

static wStream* makePdu(UINT16 msgType, UINT16 flags, UINT32 dataLen)
{
	wStream* s = Stream_New(nullptr, sizeof(CLIPRDR_HEADER) + dataLen);
	if (!s) return nullptr;
	CLIPRDR_HEADER h{};
	h.msgType = msgType;
	h.msgFlags = flags;
	h.dataLen = dataLen;
	Stream_Write(s, &h, sizeof(h));
	return s;
}

bool Clipboard::sendPdu(wStream* s)
{
	if (!s || !channelId_ || !peer_) { Stream_Free(s, TRUE); return false; }
	const size_t len = Stream_GetPosition(s);
	Stream_Rewind(s, 0);
	const BOOL ok = peer_->SendChannelData(peer_, channelId_, Stream_Buffer(s), len);
	Stream_Free(s, TRUE);
	return ok;
}

bool Clipboard::sendCaps()
{
	/* cCapabilitiesSets(4) + general set: type(2) len(2) version(4) flags(4) */
	wStream* s = makePdu(CB_CLIP_CAPS, 0, 4 + CB_CAPSTYPE_GENERAL_LEN);
	if (!s) return false;
	Stream_Write_UINT32(s, 1);                                            /* cCapabilitiesSets */
	Stream_Write_UINT16(s, CB_CAPSTYPE_GENERAL);                          /* capabilitySetType */
	Stream_Write_UINT16(s, CB_CAPSTYPE_GENERAL_LEN);                      /* capabilitySetLength */
	Stream_Write_UINT32(s, CB_CAPS_VERSION_2);                             /* version: v2 only */
	Stream_Write_UINT32(s, 0);                                            /* generalFlags: short names */
	return sendPdu(s);
}

bool Clipboard::sendFormatList()
{
	/* Version 2: no numFormats field; payload is exactly 36 bytes per entry (CF_UNICODETEXT only). */
	wStream* s = makePdu(CB_FORMAT_LIST, 0, CLIP_SHORT_ENTRY);
	if (!s) return false;
	Stream_Write_UINT32(s, CF_UNICODETEXT);
	/* Entry is unnamed: CF_UNICODETEXT followed by 32 zero bytes. */
	Stream_Zero(s, 32);
	return sendPdu(s);
}

bool Clipboard::sendFormatListResponse(bool ok)
{
	wStream* s = makePdu(CB_FORMAT_LIST_RESPONSE, ok ? CB_RESPONSE_OK : CB_RESPONSE_FAIL, 0);
	return s && sendPdu(s);
}

bool Clipboard::sendFormatDataRequest(UINT32 formatId)
{
	wStream* s = makePdu(CB_FORMAT_DATA_REQUEST, 0, 4);
	if (!s) return false;
	Stream_Write_UINT32(s, formatId);
	return sendPdu(s);
}

bool Clipboard::sendFormatDataResponse(const BYTE* data, size_t size)
{
	if (size > 0xFFFFFF) return false;
	/* Unsupported / empty data: respond FAIL with zero payload. */
	if (!data || size == 0)
		return sendPdu(makePdu(CB_FORMAT_DATA_RESPONSE, CB_RESPONSE_FAIL, 0));
	wStream* s = makePdu(CB_FORMAT_DATA_RESPONSE, CB_RESPONSE_OK, static_cast<UINT32>(size));
	if (!s) return false;
	Stream_Write(s, data, size);
	return sendPdu(s);
}

/* ---- receive trampoline (uses FIRST/LAST fragment flags) ---- */

BOOL Clipboard::onChannelData(freerdp_peer* peer, UINT16 channelId, const BYTE* data,
                              size_t size, UINT32 flags, size_t totalSize)
{
	auto* self = tlsSelf;
	if (!self || self->peer_ != peer) return FALSE;
	// FreeRDP needs drdynvc traffic to negotiate RDPGFX.
	if (channelId != self->channelId_)
		return self->previous_ ? self->previous_(peer, channelId, data, size, flags, totalSize) : TRUE;
	if (!data || size == 0) return TRUE;

	const bool isFirst = (flags & CB_FRAGMENT_FIRST) != 0;
	const bool isLast  = (flags & CB_FRAGMENT_LAST) != 0;

	if (isFirst)
	{
		/* New fragment group starts. */
		self->fragBuf_.clear();
		self->fragTotal_ = 0;
		self->fragRecv_ = 0;
	}

	if (!isFirst && self->fragBuf_.empty())
	{
		/* Continuation without a preceding FIRST; treat as standalone. */
	}

	/* Bound check. */
	if (self->fragRecv_ + size > CLIP_MAX_FRAG)
	{
		WLog_WARN(CL_LOG_TAG, "fragment overflow, dropping group");
		self->fragBuf_.clear();
		self->fragTotal_ = self->fragRecv_ = 0;
		return TRUE;
	}

	self->fragBuf_.insert(self->fragBuf_.end(), data, data + size);
	self->fragRecv_ += size;

	if (!isLast)
		return TRUE; /* wait for more fragments */

	/* Reassembly complete — swap fragBuf_ into local before using it. */
	std::vector<BYTE> buf;
	buf.swap(self->fragBuf_);
	const size_t bufLen = buf.size();

	self->fragTotal_ = self->fragRecv_ = 0;

	if (bufLen < sizeof(CLIPRDR_HEADER))
		return TRUE;

	/* Verify declared dataLen matches actual payload. */
	CLIPRDR_HEADER hdr;
	std::memcpy(&hdr, buf.data(), sizeof(hdr));
	const size_t actualPayload = bufLen - sizeof(CLIPRDR_HEADER);
	if (hdr.dataLen != actualPayload)
	{
		WLog_WARN(CL_LOG_TAG, "hdr.dataLen=%u mismatch actual=%zu, dropping",
		          hdr.dataLen, actualPayload);
		return TRUE;
	}

	self->handleBytes(buf.data(), bufLen);
	return TRUE;
}

/* ---- PDU dispatch ---- */

void Clipboard::handleBytes(const BYTE* data, size_t size)
{
	if (size < sizeof(CLIPRDR_HEADER)) return;
	CLIPRDR_HEADER hdr;
	std::memcpy(&hdr, data, sizeof(hdr));

	/* Verify declared dataLen matches actual payload. */
	const size_t actualPayload = size - sizeof(CLIPRDR_HEADER);
	if (hdr.dataLen != actualPayload)
	{
		WLog_WARN(CL_LOG_TAG, "handleBytes dataLen=%u actual=%zu mismatch, drop",
		          hdr.dataLen, actualPayload);
		return;
	}

	const BYTE* payload = data + sizeof(hdr);
	const UINT32 payloadLen = static_cast<UINT32>(actualPayload);

	switch (hdr.msgType)
	{
		case CB_MONITOR_READY:
			handleMonitorReady();
			break;
		case CB_CLIP_CAPS:
			handleCaps(payload, payloadLen);
			break;
		case CB_FORMAT_LIST:
			handleFormatList(payload, payloadLen);
			break;
		case CB_FORMAT_LIST_RESPONSE:
			break;
		case CB_FORMAT_DATA_REQUEST:
			handleFormatDataRequest(payload, payloadLen);
			break;
		case CB_FORMAT_DATA_RESPONSE:
			if (hdr.msgFlags & CB_RESPONSE_FAIL)
			{
				pending_ = false;
				WLog_INFO(CL_LOG_TAG, "format data response: FAIL");
			}
			else
				handleFormatDataResponse(payload, payloadLen);
			break;
		default:
			break;
	}
}

void Clipboard::handleMonitorReady()
{
	/* Server receives MONITOR_READY after caps exchange is complete.
	   Send format list to initiate clipboard sync. */
	if (sendFormatList())
	{
		capsSent_ = true;
		WLog_INFO(CL_LOG_TAG, "monitor ready received, format list sent");
	}
}

void Clipboard::handleCaps(const BYTE* data, size_t len)
{
	WINPR_UNUSED(data);
	WINPR_UNUSED(len);
	/* Client caps noted; short format names apply (generalFlags 0). */
}

void Clipboard::handleFormatList(const BYTE* data, size_t len)
{
	/* Version 2: no numFormats field; payload is N * 36 bytes. */
	if (len == 0)
	{
		/* Empty format list from client — ACK with fail. */
		sendFormatListResponse(false);
		return;
	}
	if (len % CLIP_SHORT_ENTRY != 0) return;
	const size_t numFormats = len / CLIP_SHORT_ENTRY;
	if (numFormats == 0 || numFormats > 128) return;

	const BYTE* p = data;
	bool hasUnicode = false;
	for (size_t i = 0; i < numFormats; ++i, p += CLIP_SHORT_ENTRY)
	{
		UINT32 fmtId = 0;
		std::memcpy(&fmtId, p, 4);
		if (fmtId == CF_UNICODETEXT) { hasUnicode = true; break; }
	}
	if (hasUnicode)
	{
		sendFormatListResponse(true);
		pending_ = sendFormatDataRequest(CF_UNICODETEXT);
		lastCheck_ = Clock::now();
	}
	else sendFormatListResponse(false);
	WLog_INFO(CL_LOG_TAG, "client format list (v2): %zu formats unicode=%d",
	          numFormats, hasUnicode);
}

void Clipboard::handleFormatDataRequest(const BYTE* data, size_t len)
{
	if (len < 4) return;
	UINT32 formatId = 0;
	std::memcpy(&formatId, data, 4);

	if (formatId != CF_UNICODETEXT)
	{
		WLog_WARN(CL_LOG_TAG, "requested format %u not supported (only CF_UNICODETEXT)", formatId);
		sendFormatDataResponse(nullptr, 0);
		return;
	}

	std::string local;
	if (!readLocal(local) || local.empty())
	{
		sendFormatDataResponse(nullptr, 0);
		return;
	}
	std::string crlf;
	crlf.reserve(local.size() + local.size() / 2 + 2);
	for (size_t i = 0; i < local.size(); ++i) {
		if (local[i] == '\n' && (i == 0 || local[i - 1] != '\r'))
			crlf.push_back('\r');
		crlf.push_back(local[i]);
	}

	const std::string u16 = utf8ToUtf16le(crlf);
	std::string wire = u16;
	wire.push_back('\0');
	wire.push_back('\0');

	if (!sendFormatDataResponse(reinterpret_cast<const BYTE*>(wire.data()), wire.size()))
		return;

	lastLocal_ = local;
	WLog_INFO(CL_LOG_TAG, "served CF_UNICODETEXT (%zu bytes wire)", wire.size());
}

void Clipboard::handleFormatDataResponse(const BYTE* data, size_t len)
{
	/* Only accept if we have a pending data request. */
	if (!pending_)
	{
		WLog_WARN(CL_LOG_TAG, "format data response received but no pending request, dropping");
		return;
	}
	pending_ = false;
	if (len < 2) return;
	/* Payload is raw UTF-16LE text (no formatId prefix on the wire). */
	const std::string utf8 = utf16leToUtf8(data, len);
	if (utf8.empty()) return;
	if (writeLocal(utf8))
	{
		lastLocal_ = utf8;
		WLog_INFO(CL_LOG_TAG, "clipboard updated from client (%zu chars)", utf8.size());
	}
	else WLog_WARN(CL_LOG_TAG, "writeLocal failed");
}

/* ---- lifecycle ---- */

Clipboard::Clipboard(freerdp_peer* peer)
	: peer_(peer), channelId_(0), attached_(false), capsSent_(false), pending_(false),
	  failed_(false), fragTotal_(0), fragRecv_(0)
{
	lastCheck_ = Clock::now();
}

Clipboard::~Clipboard() { detach(); }

bool Clipboard::attach()
{
	if (attached_ || failed_) return false;
	WINPR_ASSERT(peer_);
	tlsSelf = this;
	channelId_ = WTSChannelGetId(peer_, CLIPRDR_CHANNEL_NAME);
	/* Guard against absent or sentinel channel ID. */
	if (channelId_ == 0 || channelId_ == UINT16_MAX)
	{
		WLog_WARN(CL_LOG_TAG, "cliprdr channel not joined (id=%u)", channelId_);
		tlsSelf = nullptr;
		failed_ = true;
		return false;
	}
	previous_ = peer_->ReceiveChannelData;
	peer_->ReceiveChannelData = onChannelData;
	attached_ = true;
	/* Send capabilities, then MONITOR_READY to initiate clipboard sync. No retry. */
	sendCaps();
	sendPdu(makePdu(CB_MONITOR_READY, 0, 0));
	WLog_INFO(CL_LOG_TAG, "attached, channelId=%u, caps+monitorReady sent", channelId_);
	return true;
}

void Clipboard::poll()
{
	if (!attached_) return;
	const auto now = Clock::now();
	const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastCheck_).count();
	if (since < CLIP_POLL_MS) return;
	if (pending_ && since < 2000) return;
	pending_ = false;
	lastCheck_ = now;
	std::string local;
	if (!readLocal(local) || local == lastLocal_)
		return;

	if (!sendFormatList())
	{
		WLog_WARN(CL_LOG_TAG, "failed to push format list to channel");
		return;
	}

	lastLocal_ = local;
	WLog_INFO(CL_LOG_TAG, "local clipboard changed, format list pushed");
}

void Clipboard::detach()
{
	if (!attached_) return;
	attached_ = false;
	capsSent_ = false;
	if (peer_) peer_->ReceiveChannelData = previous_;
	channelId_ = 0;
	fragBuf_.clear();
	fragTotal_ = fragRecv_ = 0;
	tlsSelf = nullptr;
}

} // namespace qilantep
