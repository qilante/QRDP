#include "video.h"
#ifdef QILANTE_RDPGFX
#include <freerdp/channels/channels.h>
#include <freerdp/channels/drdynvc.h>
#include <freerdp/channels/wtsvc.h>
#include <freerdp/server/rdpgfx.h>
#ifdef QILANTE_DISP
#include <freerdp/server/disp.h>
#include <atomic>
#include "diagnostics.h"
#endif
#include <freerdp/codec/color.h>
#include <freerdp/settings.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video-event.h>
#include <gst/video/gstvideometa.h>
#include <algorithm>
#include <chrono>
#include <cstring>

namespace qilantep
{
namespace
{
using Clock = std::chrono::steady_clock;
struct EncoderPipeline
{
	struct Branch
	{
		GstElement* input{};
		GstElement* output{};
		unsigned x{}, width{}, height{};
	};

	GstElement* pipeline{};
	Branch branches[2]{};
	unsigned count{};
	uint64_t index{};
	Clock::time_point epoch{};
	uint64_t lastPts{};

	~EncoderPipeline() { stop(); }

	void stop()
	{
		if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
		for (auto& b : branches)
		{
			g_clear_object(&b.input);
			g_clear_object(&b.output);
			b = {};
		}
		g_clear_object(&pipeline);
		count = 0;
		index = 0;
		lastPts = 0;
	}

	bool start(unsigned num, unsigned totalWidth, unsigned h, unsigned totalRate)
	{
		stop();
		count = num;
		std::string desc;
		unsigned x = 0;
		const unsigned branchRate = totalRate / count;
		for (unsigned i = 0; i < count; ++i)
		{
			const auto w = i + 1 == count ? totalWidth - x :
			    (totalWidth >= 320 ? ((totalWidth / 2) & ~15u) : ((totalWidth / 2) & ~1u));
			branches[i].x = x;
			branches[i].width = w;
			branches[i].height = h;
			x += w;
			if (i) desc += ' ';
			// Feed native BGRx directly to cudaupload + nvh264enc so both branches
			// share one CUDA context in a single pipeline without cudaconvert copies.
			desc += "appsrc name=in" + std::to_string(i) +
			    " is-live=true format=time caps=video/x-raw,format=BGRx,width=" +
			    std::to_string(w) + ",height=" + std::to_string(h) + ",framerate=60/1 "
			    "! cudaupload ! video/x-raw(memory:CUDAMemory),format=BGRx "
			    "! nvh264enc preset=p2 tune=ultra-low-latency zerolatency=true bframes=0 "
			    "rc-mode=vbr gop-size=120 repeat-sequence-header=true bitrate=" +
			    std::to_string(branchRate) + " max-bitrate=" + std::to_string(branchRate * 2) +
			    " ! video/x-h264,stream-format=byte-stream,alignment=au "
			    "! appsink name=out" + std::to_string(i) +
			    " sync=false async=false enable-last-sample=false";
		}
		g_autoptr(GError) error = nullptr;
		pipeline = gst_parse_launch(desc.c_str(), &error);
		if (error || !pipeline)
		{
			g_warning("NVENC unavailable: %s", error ? error->message : "pipeline creation failed");
			stop();
			return false;
		}
		for (unsigned i = 0; i < count; ++i)
		{
			branches[i].input = gst_bin_get_by_name(GST_BIN(pipeline), ("in" + std::to_string(i)).c_str());
			branches[i].output = gst_bin_get_by_name(GST_BIN(pipeline), ("out" + std::to_string(i)).c_str());
			if (!branches[i].input || !branches[i].output)
			{
				stop();
				return false;
			}
		}
		if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
		{
			stop();
			return false;
		}
		epoch = Clock::now();
		return true;
	}

	bool pushAll(const std::shared_ptr<const Frame>& frame, bool refresh)
	{
		// Use monotonic wall-clock timestamps so NVENC VBR tracks actual frame cadence.
		uint64_t pts = 0;
		if (index > 0)
		{
			const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - epoch).count();
			pts = elapsed > static_cast<int64_t>(lastPts) ? static_cast<uint64_t>(elapsed) : lastPts + 1000000ull;
		}
		const uint64_t duration = index > 0 ? std::min<uint64_t>(pts - lastPts, GST_SECOND / 15) : GST_SECOND / 60;
		lastPts = pts;
		const bool forceKey = refresh && index > 0;
		++index;

		using Ref = std::shared_ptr<const Frame>;
		for (unsigned i = 0; i < count; ++i)
		{
			auto& b = branches[i];
			auto* buf = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY,
			    const_cast<BYTE*>(frame->data()), frame->size(), 0, frame->size(),
			    new Ref(frame), [](void* p) { delete static_cast<Ref*>(p); });
			if (!buf) return false;
			gsize offsets[GST_VIDEO_MAX_PLANES]{static_cast<gsize>(b.x) * 4u};
			gint strides[GST_VIDEO_MAX_PLANES]{static_cast<gint>(frame->stride)};
			if (!gst_buffer_add_video_meta_full(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_BGRx,
			                                    b.width, b.height, 1, offsets, strides))
			{
				gst_buffer_unref(buf);
				return false;
			}
			if (forceKey)
			{
				g_autoptr(GstPad) pad = gst_element_get_static_pad(b.input, "src");
				gst_pad_push_event(pad, gst_video_event_new_downstream_force_key_unit(
				    GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE, TRUE, 0));
			}
			GST_BUFFER_PTS(buf) = pts;
			GST_BUFFER_DURATION(buf) = duration;
			if (gst_app_src_push_buffer(GST_APP_SRC(b.input), buf) != GST_FLOW_OK)
				return false;
		}
		return true;
	}

	GstSample* pull(unsigned i)
	{
		auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(branches[i].output),
		    index <= 1 ? 2 * GST_SECOND : GST_SECOND / 2);
		if (!sample)
		{
			g_autoptr(GstBus) bus = gst_element_get_bus(pipeline);
			g_autoptr(GstMessage) msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
			g_autoptr(GError) error = nullptr;
			if (msg) gst_message_parse_error(msg, &error, nullptr);
			g_warning("NVENC: %s", error ? error->message : "encoder timeout");
		}
		return sample;
	}
};
}

struct Video::State
{
	rdpContext* context;
	HANDLE vcm{};
	RdpgfxServerContext* gfx{};
	EncoderPipeline encoder;
	unsigned width{}, height{}, count{}, rate{}, sent{}, acknowledged{};
	bool opened{}, ready{}, disabled{}, suspend{};
	Clock::time_point deadline{}, lastAck{};
	UINT32 version{};
#ifdef QILANTE_DISP
	DispServerContext* display{};
	UINT32 displayId{};
	bool displayTried{};
	// The DISP worker only publishes a size. All RDP and capture work stays
	// on the peer thread, which coalesces requests during a window drag.
	std::atomic<UINT32> layout{};
	UINT32 target{};
	Clock::time_point resizeAfter{};
#endif
	State(rdpContext* ctx, bool graphics) : context(ctx), disabled(!graphics)
	{
		vcm = WTSOpenServerA(reinterpret_cast<LPSTR>(ctx));
		if (!vcm || vcm == INVALID_HANDLE_VALUE)
		{
			vcm = nullptr;
			disabled = true;
		}
	}
	~State()
	{
		encoder.stop();
#ifdef QILANTE_DISP
		if (display)
		{
			WTSVirtualChannelManagerSetDVCCreationCallback(vcm, nullptr, nullptr);
			disp_server_context_free(display);
		}
#endif
		if (gfx) rdpgfx_server_context_free(gfx);
		if (vcm) WTSCloseServer(vcm);
	}

	UINT advertise(const RDPGFX_CAPS_ADVERTISE_PDU* caps)
	{
		RDPGFX_CAPSET* best = nullptr;
		for (unsigned i = 0; i < caps->capsSetCount; ++i)
		{
			auto& c = caps->capsSets[i];
			const bool supported =
			    c.version == RDPGFX_CAPVERSION_81 ||
			    c.version == RDPGFX_CAPVERSION_10 ||
			    c.version == RDPGFX_CAPVERSION_102 ||
			    c.version == RDPGFX_CAPVERSION_103 ||
			    c.version == RDPGFX_CAPVERSION_104 ||
			    c.version == RDPGFX_CAPVERSION_105 ||
			    c.version == RDPGFX_CAPVERSION_106 ||
			    c.version == RDPGFX_CAPVERSION_107;
			const bool avc = supported && (c.version == RDPGFX_CAPVERSION_81 ?
			    (c.flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0 :
			    !(c.flags & RDPGFX_CAPS_FLAG_AVC_DISABLED));
			// Prefer the newest supported AVC420 capset (RDP 10+ supports
			// independent per-surface H.264 decoders on Windows mstsc).
			if (avc && (!best || c.version > best->version)) best = &c;
		}
		if (!best)
		{
			disabled = true;
			g_message("Client did not offer AVC420, retaining NSCodec");
			return 0;
		}
		// Check the actual hardware session before confirming RDPGFX. A
		// present plugin alone does not guarantee a free NVENC session.
		if (!prepare())
		{
			encoder.stop();
			disabled = true;
			g_warning("NVENC initialization failed, using the CPU display path");
			return 0;
		}
		RDPGFX_CAPS_CONFIRM_PDU confirm{best};
		if (gfx->CapsConfirm(gfx, &confirm)) return ERROR_INTERNAL_ERROR;
		version = best->version;
		return resetGraphics();
	}

	UINT resetGraphics()
	{
		MONITOR_DEF monitors[16]{};
		UINT32 monitorCount = 0;
		const auto clientMonitors = freerdp_settings_get_uint32(context->settings, FreeRDP_MonitorCount);
		if (clientMonitors >= 1 && clientMonitors < 16)
		{
			int64_t minX = INT64_MAX, minY = INT64_MAX, maxX = INT64_MIN, maxY = INT64_MIN;
			bool valid = true, hasPrimary = false;
			for (unsigned i = 0; i < clientMonitors; ++i)
			{
				auto* m = static_cast<const rdpMonitor*>(
				    freerdp_settings_get_pointer_array(context->settings, FreeRDP_MonitorDefArray, i));
				if (!m || m->width <= 0 || m->height <= 0)
				{
					valid = false;
					break;
				}
				monitors[i].left = m->x;
				monitors[i].top = m->y;
				monitors[i].right = m->x + m->width - 1;
				monitors[i].bottom = m->y + m->height - 1;
				monitors[i].flags = m->is_primary ? MONITOR_PRIMARY : 0;
				hasPrimary = hasPrimary || m->is_primary;
				minX = std::min<int64_t>(minX, monitors[i].left);
				minY = std::min<int64_t>(minY, monitors[i].top);
				maxX = std::max<int64_t>(maxX, monitors[i].right);
				maxY = std::max<int64_t>(maxY, monitors[i].bottom);
			}
			if (valid && hasPrimary &&
			    maxX - minX + 1 == static_cast<int64_t>(width) &&
			    maxY - minY + 1 == static_cast<int64_t>(height))
				monitorCount = clientMonitors;
		}
		if (!monitorCount)
		{
			monitors[0] = MONITOR_DEF{0, 0, INT32(width - 1), INT32(height - 1), MONITOR_PRIMARY};
			monitorCount = 1;
		}
		RDPGFX_RESET_GRAPHICS_PDU reset{width, height, monitorCount, monitors};
		if (gfx->ResetGraphics(gfx, &reset)) return ERROR_INTERNAL_ERROR;
		if (count == 1)
		{
			RDPGFX_CREATE_SURFACE_PDU surface{0, UINT16(width), UINT16(height), GFX_PIXEL_FORMAT_XRGB_8888};
			RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU map{0, 0, 0, 0};
			if (gfx->CreateSurface(gfx, &surface) || gfx->MapSurfaceToOutput(gfx, &map))
				return ERROR_INTERNAL_ERROR;
		}
		else
		{
			// Windows mstsc expects one mapped output surface per monitor.
			// Decode each H.264 half onto its own offscreen surface (1, 2)
			// and compose onto the single full-width output surface (0).
			RDPGFX_CREATE_SURFACE_PDU output{0, UINT16(width), UINT16(height), GFX_PIXEL_FORMAT_XRGB_8888};
			RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU map{0, 0, 0, 0};
			if (gfx->CreateSurface(gfx, &output) || gfx->MapSurfaceToOutput(gfx, &map))
				return ERROR_INTERNAL_ERROR;
			for (unsigned i = 0; i < count; ++i)
			{
				const auto& b = encoder.branches[i];
				RDPGFX_CREATE_SURFACE_PDU tile{UINT16(i + 1), UINT16(b.width), UINT16(height), GFX_PIXEL_FORMAT_XRGB_8888};
				if (gfx->CreateSurface(gfx, &tile))
					return ERROR_INTERNAL_ERROR;
			}
		}
		ready = true;
		lastAck = Clock::now();
		g_message("RDPGFX AVC420 NVENC active: %ux%u, %u surface(s), %u monitor(s), cap 0x%x, %u kbit/s",
		          width, height, count, monitorCount, version, rate);
		return 0;
	}

	bool prepare()
	{
		if (!encoder.start(count, width, height, rate)) return false;
		auto black = std::make_shared<Frame>(width, height);
		if (!encoder.pushAll(black, false)) return false;
		for (unsigned i = 0; i < count; ++i)
		{
			g_autoptr(GstSample) probe = encoder.pull(i);
			if (!probe) return false;
		}
		return true;
	}

	bool open()
	{
		// NVENC H.264 is limited to 4096 pixels per axis. Each surface owns
		// independent reference frames so wide desktops can use two streams.
		if (width < 160 || height < 64 || width > 8192 || height > 4096 || ((width | height) & 1))
			return false;
		count = width > 4096 ? 2 : 1;
		gfx = rdpgfx_server_context_new(vcm);
		if (!gfx || !gfx->Initialize(gfx, TRUE)) return false;
		gfx->custom = this;
		gfx->rdpcontext = context;
		gfx->CapsAdvertise = [](RdpgfxServerContext* g, const RDPGFX_CAPS_ADVERTISE_PDU* p) -> UINT {
			return static_cast<State*>(g->custom)->advertise(p);
		};
		gfx->FrameAcknowledge = [](RdpgfxServerContext* g, const RDPGFX_FRAME_ACKNOWLEDGE_PDU* p) -> UINT {
			auto& st = *static_cast<State*>(g->custom);
			st.suspend = p->queueDepth == SUSPEND_FRAME_ACKNOWLEDGEMENT;
			if (p->frameId <= st.sent && p->frameId > st.acknowledged)
			{
				st.acknowledged = p->frameId;
				st.lastAck = Clock::now();
			}
			return 0;
		};
		return gfx->Open(gfx);
	}
};

bool Video::initialize() { return WTSRegisterWtsApiFunctionTable(FreeRDP_InitWtsApi()); }
Video::Video(rdpContext* c, bool graphics) : state(std::make_unique<State>(c, graphics)) {}
Video::~Video() = default;
bool Video::active() const { return state->ready; }
bool Video::pending() const { return !state->disabled && !state->ready; }

DWORD Video::eventHandles(HANDLE* out, DWORD max) const
{
	const auto& s = *state;
	if (!out || max == 0) return 0;
	DWORD n = 0;
	if (s.vcm && n < max)
	{
		if (HANDLE h = WTSVirtualChannelManagerGetEventHandle(s.vcm))
			out[n++] = h;
	}
	if (!s.disabled && s.opened && s.gfx && n < max)
	{
		if (HANDLE h = rdpgfx_server_get_event_handle(s.gfx))
		{
			if (n == 0 || out[0] != h) out[n++] = h;
		}
	}
	return n;
}

#ifdef QILANTE_DISP
bool Video::pollDisplay()
{
	auto& s = *state;
	if (!s.vcm || !WTSVirtualChannelManagerIsChannelJoined(s.vcm, DRDYNVC_SVC_CHANNEL_NAME))
		return true;
	if (!WTSVirtualChannelManagerCheckFileDescriptor(s.vcm)) return false;
	if (s.displayTried || WTSVirtualChannelManagerGetDrdynvcState(s.vcm) != DRDYNVC_STATE_READY)
		return true;
	s.displayTried = true;
	auto* d = s.display = disp_server_context_new(s.vcm);
	if (!d) return true;
	d->custom = &s;
	d->rdpcontext = s.context;
	d->MaxNumMonitors = 1;
	d->MaxMonitorAreaFactorA = 8192;
	d->MaxMonitorAreaFactorB = 4096;
	d->ChannelIdAssigned = [](DispServerContext* channel, UINT32 id) -> BOOL {
		static_cast<State*>(channel->custom)->displayId = id;
		return TRUE;
	};
	d->DispMonitorLayout = [](DispServerContext* channel, const DISPLAY_CONTROL_MONITOR_LAYOUT_PDU* p) -> UINT {
		if (p->NumMonitors != 1) return 0;
		const auto& m = p->Monitors[0];
		if (m.Left || m.Top || m.Width < 200 || m.Height < 200 || m.Width > 8192 || m.Height > 4096)
			return 0;
		// AVC420 requires even dimensions.
		static_cast<State*>(channel->custom)->layout.store(((m.Width & ~1u) << 16) | (m.Height & ~1u));
		return 0;
	};
	WTSVirtualChannelManagerSetDVCCreationCallback(s.vcm, [](void* data, UINT32 id, INT32 status) -> BOOL {
		auto& st = *static_cast<State*>(data);
		if (id == st.displayId && status >= 0)
		{
			const auto rc = st.display->DisplayControlCaps(st.display);
			diag::log("display control: capabilities status=%u", rc);
		}
		return TRUE;
	}, &s);
	if (d->Open(d)) diag::log("display control unavailable");
	return true;
}

bool Video::takeLayout(unsigned& w, unsigned& h)
{
	auto& s = *state;
	const auto now = Clock::now();
	if (auto size = s.layout.exchange(0); size && size != s.target)
	{
		s.target = size;
		s.resizeAfter = now + std::chrono::milliseconds(200);
	}
	if (!s.target || now < s.resizeAfter) return false;
	w = s.target >> 16;
	h = s.target & 0xffff;
	s.target = 0;
	return true;
}

Video::ResizeResult Video::resize(unsigned w, unsigned h, unsigned bitrate)
{
	auto& s = *state;
	if (!s.ready) return ResizeResult::Failed;
	const auto oldWidth = s.width, oldHeight = s.height, oldCount = s.count, oldRate = s.rate;
	s.width = w;
	s.height = h;
	s.count = w > 4096 ? 2 : 1;
	s.rate = bitrate ? bitrate : std::clamp(w * h / 130u, 6000u, 80000u);
	// Starting the encoder releases the previous NVENC sessions. Probe the new
	// size before touching either the client's surfaces or the shared output.
	if (!s.prepare())
	{
		s.width = oldWidth;
		s.height = oldHeight;
		s.count = oldCount;
		s.rate = oldRate;
		diag::log("display resize: encoder rejected %ux%u, restoring %ux%u", w, h, oldWidth, oldHeight);
		return s.prepare() ? ResizeResult::Unchanged : ResizeResult::Failed;
	}
	// A wide output has two additional offscreen decode surfaces.
	for (unsigned i = oldCount == 2 ? 3 : 1; i > 0; --i)
	{
		RDPGFX_DELETE_SURFACE_PDU del{UINT16(i - 1)};
		if (s.gfx->DeleteSurface(s.gfx, &del)) return ResizeResult::Failed;
	}
	s.acknowledged = s.sent;
	return s.resetGraphics() ? ResizeResult::Failed : ResizeResult::Applied;
}
#endif

bool Video::congested() const
{
	const auto& s = *state;
	// Drop capture opportunities, never encoded reference frames. Some
	// clients suspend acknowledgments, or batch them for longer intervals.
	return s.ready && !s.suspend && s.sent - s.acknowledged >= 4 &&
	       Clock::now() - s.lastAck < std::chrono::milliseconds(250);
}

bool Video::poll(unsigned w, unsigned h, unsigned bitrate, bool& refresh)
{
	auto& s = *state;
	if (s.disabled) return true;
	if (!s.width)
	{
		s.width = w;
		s.height = h;
		s.rate = bitrate ? bitrate : std::clamp(w * h / 130u, 6000u, 80000u);
		s.deadline = Clock::now() + std::chrono::seconds(4);
		if (!freerdp_settings_get_bool(s.context->settings, FreeRDP_SupportGraphicsPipeline) ||
		    !WTSVirtualChannelManagerIsChannelJoined(s.vcm, DRDYNVC_SVC_CHANNEL_NAME))
		{
			s.disabled = true;
			g_message("RDPGFX unavailable, retaining NSCodec");
			return true;
		}
	}
	if (!WTSVirtualChannelManagerCheckFileDescriptor(s.vcm)) return false;
	if (!s.opened && WTSVirtualChannelManagerGetDrdynvcState(s.vcm) == DRDYNVC_STATE_READY)
	{
		if (!s.open())
		{
			s.disabled = true;
			g_warning("NVENC startup unavailable, retaining NSCodec");
			return true;
		}
		s.opened = true;
	}
	if (s.opened)
	{
		const bool wasReady = s.ready;
		HANDLE event = rdpgfx_server_get_event_handle(s.gfx);
		for (unsigned n = 0; n < 64 && event && WaitForSingleObject(event, 0) == WAIT_OBJECT_0; ++n)
		{
			const UINT rc = rdpgfx_server_handle_messages(s.gfx);
			if (rc == ERROR_NO_DATA) break;
			if (rc) return false;
		}
		if (!wasReady && s.ready) refresh = true;
	}
	if (!s.ready && Clock::now() >= s.deadline)
	{
		s.disabled = true;
		g_warning("RDPGFX timeout, retaining NSCodec");
	}
	return true;
}

bool Video::send(const std::shared_ptr<const Frame>& frame, bool refresh, uint64_t& bytes)
{
	auto& s = *state;
	if (!frame || frame->width != s.width || frame->height != s.height || !frame->data()) return false;
	if (!s.encoder.pushAll(frame, refresh)) return false;
	SYSTEMTIME t{};
	GetSystemTime(&t);
	RDPGFX_START_FRAME_PDU start{UINT32(t.wHour << 22 | t.wMinute << 16 | t.wSecond << 10 | t.wMilliseconds), ++s.sent};
	RDPGFX_END_FRAME_PDU end{s.sent};
	if (s.gfx->StartFrame(s.gfx, &start)) return false;
	for (unsigned i = 0; i < s.count; ++i)
	{
		const auto& b = s.encoder.branches[i];
		g_autoptr(GstSample) sample = s.encoder.pull(i);
		if (!sample) return false;
		auto* buf = gst_sample_get_buffer(sample);
		GstMapInfo map{};
		if (!gst_buffer_map(buf, &map, GST_MAP_READ)) return false;
		RECTANGLE_16 rect{0, 0, UINT16(b.width), UINT16(b.height)};
		RDPGFX_H264_QUANT_QUALITY quality{};
		quality.qp = 22;
		quality.qualityVal = 85;
		RDPGFX_AVC420_BITMAP_STREAM stream{{1, &rect, &quality}, UINT32(map.size), map.data};
		const UINT16 decodeSurface = s.count == 1 ? 0 : UINT16(i + 1);
		RDPGFX_SURFACE_COMMAND cmd{};
		cmd.surfaceId = decodeSurface;
		cmd.codecId = RDPGFX_CODECID_AVC420;
		cmd.format = PIXEL_FORMAT_BGRX32;
		cmd.right = cmd.width = b.width;
		cmd.bottom = cmd.height = b.height;
		cmd.extra = &stream;
		auto rc = s.gfx->SurfaceCommand(s.gfx, &cmd);
		bytes += map.size;
		gst_buffer_unmap(buf, &map);
		if (rc) return false;
		if (s.count > 1)
		{
			RDPGFX_POINT16 dst{UINT16(b.x), 0};
			RDPGFX_SURFACE_TO_SURFACE_PDU copy{decodeSurface, 0, rect, 1, &dst};
			if (s.gfx->SurfaceToSurface(s.gfx, &copy)) return false;
		}
	}
	return !s.gfx->EndFrame(s.gfx, &end) && WTSVirtualChannelManagerCheckFileDescriptor(s.vcm);
}
}
#else
namespace qilantep
{
struct Video::State {};
Video::Video(rdpContext*, bool) {}
Video::~Video() = default;
bool Video::initialize() { return false; }
DWORD Video::eventHandles(HANDLE*, DWORD) const { return 0; }
bool Video::active() const { return false; }
bool Video::pending() const { return false; }
bool Video::congested() const { return false; }
bool Video::poll(unsigned, unsigned, unsigned, bool&) { return true; }
bool Video::send(const std::shared_ptr<const Frame>&, bool, uint64_t&) { return false; }
}
#endif
