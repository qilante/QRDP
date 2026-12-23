#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <gio/gio.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <winpr/wtypes.h>

namespace qilantep
{
// Native 32-bit BGRx/BGRA frame. Either owns a contiguous host buffer or holds
// a read-mapped GstSample zero-copy until the last consumer releases it.
struct Frame
{
	std::vector<std::uint8_t> storage;
	GstSample* sample = nullptr;
	GstVideoFrame mapped{};
	bool isMapped = false;
	const std::uint8_t* ptr = nullptr;
	std::size_t bytes = 0;
	unsigned width = 0;
	unsigned height = 0;
	unsigned stride = 0;

	Frame() = default;
	Frame(unsigned w, unsigned h, std::uint8_t fill = 0)
	    : storage(static_cast<std::size_t>(w) * h * 4, fill),
	      ptr(storage.data()), bytes(storage.size()), width(w), height(h), stride(w * 4) {}

	~Frame()
	{
		if (isMapped) gst_video_frame_unmap(&mapped);
		if (sample) gst_sample_unref(sample);
	}

	Frame(const Frame&) = delete;
	Frame& operator=(const Frame&) = delete;

	static std::shared_ptr<Frame> fromSample(GstSample* s)
	{
		if (!s) return {};
		GstVideoInfo info;
		if (!gst_video_info_from_caps(&info, gst_sample_get_caps(s)))
		{
			gst_sample_unref(s);
			return {};
		}
		auto f = std::make_shared<Frame>();
		f->sample = s;
		if (!gst_video_frame_map(&f->mapped, &info, gst_sample_get_buffer(s), GST_MAP_READ))
			return {};
		f->isMapped = true;
		f->width = static_cast<unsigned>(info.width);
		f->height = static_cast<unsigned>(info.height);
		f->stride = static_cast<unsigned>(GST_VIDEO_FRAME_PLANE_STRIDE(&f->mapped, 0));
		const std::size_t planeOffset = GST_VIDEO_FRAME_PLANE_OFFSET(&f->mapped, 0);
		const std::size_t avail = f->mapped.map[0].size > planeOffset ? f->mapped.map[0].size - planeOffset : 0;
		const std::size_t needed = f->height
		    ? static_cast<std::size_t>(f->stride) * (f->height - 1) + static_cast<std::size_t>(f->width) * 4
		    : 0;
		if (avail < needed) return {};
		f->ptr = static_cast<const std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&f->mapped, 0));
		f->bytes = avail;
		return f;
	}

	const std::uint8_t* data() const { return ptr; }
	std::uint8_t* mutableData() { return storage.data(); }
	std::size_t size() const { return bytes; }
};

inline bool framesEqual(const Frame& a, const Frame& b)
{
	if (a.width != b.width || a.height != b.height) return false;
	const std::size_t rowBytes = static_cast<std::size_t>(a.width) * 4;
	if (a.stride == rowBytes && b.stride == rowBytes)
		return std::memcmp(a.data(), b.data(), rowBytes * a.height) == 0;
	for (unsigned y = 0; y < a.height; ++y)
		if (std::memcmp(a.data() + static_cast<std::size_t>(y) * a.stride,
		                b.data() + static_cast<std::size_t>(y) * b.stride, rowBytes) != 0)
			return false;
	return true;
}

struct CursorImage
{
	bool visible = false;
	unsigned width = 0;
	unsigned height = 0;
	unsigned hotX = 0;
	unsigned hotY = 0;
	std::uint64_t hash = 0;
	// Straight-alpha top-down BGRA32 pixels (width * height * 4 bytes) when visible.
	std::vector<std::uint8_t> pixels;

	bool equals(const CursorImage& other) const
	{
		if (visible != other.visible) return false;
		if (!visible) return true;
		return hash == other.hash && width == other.width && height == other.height &&
		       hotX == other.hotX && hotY == other.hotY && pixels == other.pixels;
	}
};

class Capture
{
public:
	Capture();
	~Capture();
	void prepareShare(bool control);
	void start(unsigned& width, unsigned& height, const struct Config& config);
	void portalScroll(bool horizontal, int delta);
	void portalMotion(unsigned x, unsigned y);
	void portalInput(const char* method, int code, unsigned state);
	std::shared_ptr<const Frame> latest();
	std::shared_ptr<const CursorImage> latestCursor(std::uint64_t& serial);
	HANDLE subscribe();
	void unsubscribe(HANDLE event);
	bool supportsUnicode() const;
	bool damageDriven() const { return isDamageDriven; }

private:
	struct PipeWireStream;
	struct X11Cursor;
	static GstFlowReturn onNewSample(GstAppSink* appsink, gpointer user);
	static GstBusSyncReply onBusMessage(GstBus* bus, GstMessage* msg, gpointer user);
	void pushFrame(std::shared_ptr<Frame> next);
	void updateCursor(std::shared_ptr<const CursorImage> next);
	void markFailed();
	void wakeListenersLocked();

	std::mutex mutex;
	GstElement* pipeline = nullptr;
	GstAppSink* sink = nullptr;
	std::shared_ptr<Frame> frame;
	std::shared_ptr<const CursorImage> cursor;
	std::uint64_t cursorSerial = 0;
	std::vector<HANDLE> listeners;
	bool loggedCaps = false;
	bool isDamageDriven = false;
	std::atomic<bool> failed{false};
	std::string session;
	unsigned node = 0;
	GDBusConnection* bus = nullptr;
	struct Plasma* plasma = nullptr;
	std::unique_ptr<PipeWireStream> pw;
	std::unique_ptr<X11Cursor> x11Cursor;
	int fd = -1;
};
}
