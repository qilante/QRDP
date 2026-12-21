#ifndef QILANTERDP_SOUND_H
#define QILANTERDP_SOUND_H

#include <freerdp/peer.h>
#include <gst/gst.h>
#include <deque>
#include <vector>

namespace qilantep
{
// Only enforce the window while the client returns wave confirmations.
class AudioWindow {
public:
    struct Entry {
        BYTE id;
        guint frames;
    };

    // Count decoded frames to keep the 120 ms limit independent of compression.

    bool canSend(guint frames, UINT64 now, guint rate = 48000) {
        handleTimeout(now);
        if (!enabled_ || entries_.empty())
        {
            return true;
        }
        guint total = 0;
        for (auto& e : entries_)
        {
            total += e.frames;
        }
        return total + frames <= rate * 120 / 1000 && entries_.size() < 128;
    }

    void sent(BYTE id, guint frames, UINT64 now) {
        if (entries_.size() >= 128)
        {
            entries_.pop_front();
        }
        entries_.push_back({id, frames});
        if (entries_.size() == 1)
        {
            timer_ = now;
        }
    }

    void confirm(BYTE id, UINT64 now) {
        for (size_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].id == id) {
                entries_.erase(entries_.begin(), entries_.begin() + i + 1);
                enabled_ = true;
                timer_ = now;
                return;
            }
        }
    }

private:
    void handleTimeout(UINT64 now) {
        if (enabled_ && !entries_.empty() && (now - timer_) >= 1000) {
            entries_.clear();
            enabled_ = false;
            timer_ = now;
        }
    }

    std::deque<Entry> entries_;
    UINT64 timer_ = 0;
    bool enabled_ = false;
};

enum class Codec { Aac, Adpcm, Pcm };
struct FormatEntry;

class Sound
{
  public:
    explicit Sound(freerdp_peer *peer);
    ~Sound();

    void attach();
    void pump();
    void receive(const BYTE *data, size_t length);

    inline bool active() const
    {
        return pipeline_ != nullptr;
    }

  private:
    freerdp_peer *peer_;
    UINT16 channel_ = 0;
    bool attempted_ = false;
    AudioWindow window_;
    BYTE block_ = 0;
    GstElement *pipeline_ = nullptr;
    GstElement *sink_ = nullptr;
    decltype(freerdp_peer::ReceiveChannelData) previous_ = nullptr;
    std::vector<const FormatEntry *> offered_;
    Codec codec_ = Codec::Pcm;
    guint tail_ = 0;
    std::vector<BYTE> makeOffer();
    void selectFormat(const BYTE *data, size_t n);
    UINT16 format_ = 0;
    bool negotiated_ = false;
    inline static thread_local Sound *current_ = nullptr;

    bool start();
    void stop();
};
} // namespace qilantep

#endif
