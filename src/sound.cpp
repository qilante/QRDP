#ifdef QILANTE_SOUND_TEST
#define SOUND_SOURCE "audiotestsrc is-live=true "
#else
#define SOUND_SOURCE "pulsesrc name=monitor device=@DEFAULT_MONITOR@ latency-time=10000 buffer-time=40000 "
#endif

#include "sound.h"
#include <cstring>
#include <algorithm>
#include <string>
#include <winpr/sysinfo.h>
#include <freerdp/channels/wtsvc.h>

namespace qilantep
{

// WAVEFORMATEX, including the 32-byte Microsoft ADPCM coefficient table.
static const BYTE AAC_BYTES[]  = { 0x06,0xa1,0x02,0x00,0x44,0xac,0x00,0x00,0xe0,0x2e,0x00,0x00,0x04,0x00,0x10,0x00,0x00,0x00 };
static const BYTE ADPCM_BYTES[] = { 0x02,0x00,0x02,0x00,0x44,0xac,0x00,0x00,0x4e,0xae,0x00,0x00,0x00,0x04,0x04,0x00,0x20,0x00,0xf4,0x03,0x07,0x00,0x00,0x01,0x00,0x00,0x00,0x02,0x00,0xff,0x00,0x00,0x00,0x00,0xc0,0x00,0x40,0x00,0xf0,0x00,0x00,0x00,0xcc,0x01,0x30,0xff,0x88,0x01,0x18,0xff };
static const BYTE PCM_BYTES[]  = { 0x01,0x00,0x02,0x00,0x80,0xbb,0x00,0x00,0x00,0xee,0x02,0x00,0x04,0x00,0x10,0x00,0x00,0x00 };

struct FormatEntry {
    Codec codec;
    const BYTE *bytes;
    size_t len;
    const char *encoder;
};

static const FormatEntry entries[] = {
    {Codec::Aac, AAC_BYTES, sizeof(AAC_BYTES), "avenc_aac"},
    {Codec::Adpcm, ADPCM_BYTES, sizeof(ADPCM_BYTES), "avenc_adpcm_ms"},
    {Codec::Pcm, PCM_BYTES, sizeof(PCM_BYTES), nullptr},
};

static UINT16 le16(const BYTE *p)
{
    return static_cast<UINT16>(p[0]) | (static_cast<UINT16>(p[1]) << 8);
}

static GstPadProbeReturn suppressSilence(GstPad *, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ))
        return GST_PAD_PROBE_OK;

    bool silent = std::all_of(map.data, map.data + map.size,
                              [](BYTE b) { return b == 0; });

    const guint frames = map.size / 4;
    gst_buffer_unmap(buf, &map);
    // Keep a short tail so the encoder can flush the end of a sound.
    guint &tail = *static_cast<guint *>(user);
    if (!silent)
        tail = 14400;
    else if (!tail)
        return GST_PAD_PROBE_DROP;
    else
        tail -= std::min(frames, tail);
    return GST_PAD_PROBE_OK;
}

std::vector<BYTE> Sound::makeOffer()
{
    std::vector<BYTE> msg(24, 0);
    msg[0] = 7;
    msg[21] = 8;

    for (const auto& e : entries) {
        if (e.encoder) {
            auto* factory = gst_element_factory_find(e.encoder);
            if (!factory) continue;
            gst_object_unref(factory);
        }
        offered_.push_back(&e);
        msg.insert(msg.end(), e.bytes, e.bytes + e.len);
    }

    msg[18] = static_cast<BYTE>(offered_.size());
    msg[2] = static_cast<BYTE>(msg.size() - 4);

    return msg;
}

void Sound::selectFormat(const BYTE* data, size_t n)
{
    negotiated_ = false;
    if (n < 24 || le16(data + 21) < 8) return;

    size_t best = offered_.size();
    size_t offset = 24;
    UINT16 count = le16(data + 18);

    for (UINT16 i = 0; i < count; i++) {
        size_t remaining = n - offset;
        if (remaining < 18) return;

        size_t len = 18 + le16(data + offset + 16);
        if (remaining < len) return;

        for (size_t j = 0; j < best; j++) {
            if (offered_[j]->len == len &&
                memcmp(data + offset, offered_[j]->bytes, len) == 0) {
                best = j;
                format_ = i;
                codec_ = offered_[j]->codec;
                break;
            }
        }

        offset += len;
    }

    negotiated_ = (offset == n && best < offered_.size());
}

Sound::Sound(freerdp_peer *peer) : peer_(peer)
{
}

Sound::~Sound()
{
    stop();
    if (current_ == this)
    {
        peer_->ReceiveChannelData = previous_;
        current_ = nullptr;
    }
}

void Sound::attach()
{
    if (attempted_)
        return;
    attempted_ = true;

    channel_ = WTSChannelGetId(peer_, "rdpsnd");
    if (channel_ == 0 || channel_ == 65535)
        return;

    current_ = this;

    previous_ = peer_->ReceiveChannelData;
    peer_->ReceiveChannelData = [](freerdp_peer *p, UINT16 id, const BYTE *d, size_t n, UINT32 flags,
                                   size_t total) -> BOOL {
        if (current_ && id == current_->channel_ && (flags & 3) == 3)
        {
            current_->receive(d, n);
            return TRUE;
        }
        if (current_ && current_->previous_)
            return current_->previous_(p, id, d, n, flags, total);
        return TRUE;
    };

    if (!gst_init_check(nullptr, nullptr, nullptr))
        return;
    auto offer = makeOffer();
    peer_->SendChannelData(peer_, channel_, offer.data(), offer.size());
}

} // namespace qilantep

void qilantep::Sound::receive(const BYTE *data, size_t n)
{
    if (!data || n < 4)
        return;
    if (le16(data + 2) != n - 4)
        return;
    if (data[0] == 5 && n == 8) // SNDC_WAVECONFIRM
    {
        window_.confirm(data[6], GetTickCount64());
        return;
    }
    if (data[0] == 12 && n == 8 && negotiated_ && !active())
    {
        negotiated_ = false;
        start();
    }
    if (data[0] == 7 && !active())
        selectFormat(data, n);
}

bool qilantep::Sound::start()
{
    std::string desc = SOUND_SOURCE;
    desc += " ! audio/x-raw,format=S16LE,channels=2,rate=" +
            std::to_string(codec_ == Codec::Pcm ? 48000 : 44100);
    desc += " ! identity name=gate";

    if (codec_ == Codec::Aac) {
        desc += " ! audioconvert ! avenc_aac bitrate=96000"
                " ! audio/mpeg,mpegversion=4,stream-format=raw,profile=lc";
    } else if (codec_ == Codec::Adpcm) {
        desc += " ! avenc_adpcm_ms";
    }

    desc += " ! appsink name=pcm sync=false max-buffers=2 drop=true";

    GError *err = nullptr;
    pipeline_ = gst_parse_launch(desc.c_str(), &err);

    if (!pipeline_ || err)
    {
        g_warning("Pipeline creation failed: %s", err ? err->message : "null pipeline");
        if (err)
            g_error_free(err);
        stop();
        return false;
    }

    GstElement *gate = gst_bin_get_by_name(GST_BIN(pipeline_), "gate");
    GstPad *gateSrcPad = gst_element_get_static_pad(gate, "src");

    gst_pad_add_probe(gateSrcPad, GST_PAD_PROBE_TYPE_BUFFER,
                      suppressSilence, &tail_, nullptr);

    g_message("Sound: selected codec %s, format %u",
              codec_ == Codec::Aac ? "aac" :
              codec_ == Codec::Adpcm ? "adpcm" : "pcm",
              unsigned(format_));

    gst_object_unref(gate);
    gst_object_unref(gateSrcPad);

#ifndef QILANTE_SOUND_TEST
    if (const char *device = g_getenv("QILANTE_AUDIO_SOURCE")) {
        GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline_), "monitor");
        g_object_set(source, "device", device, nullptr);
        gst_object_unref(source);
    }
#endif
    sink_ = gst_bin_get_by_name(GST_BIN(pipeline_), "pcm");
    if (!sink_)
    {
        g_warning("Failed to get appsink 'pcm'");
        stop();
        return false;
    }

    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    {
        g_warning("Failed to set pipeline to PLAYING");
        stop();
        return false;
    }

    return true;
}

void qilantep::Sound::stop()
{
    if (pipeline_)
    {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
        pipeline_ = nullptr;
    }
    if (sink_)
    {
        gst_object_unref(sink_);
        sink_ = nullptr;
    }
}

#include <gst/app/gstappsink.h>

void qilantep::Sound::pump()
{
    if (!active())
        return;

    for (int i = 0; i < 5; ++i)
    {
        GstBus *bus = gst_element_get_bus(pipeline_);
        GstMessage *msg = gst_bus_pop_filtered(bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg)
        {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR)
            {
                GError *err = nullptr;
                gst_message_parse_error(msg, &err, nullptr);
                GST_WARNING_OBJECT(pipeline_, "Sound error: %s", err ? err->message : "unknown");
                if (err)
                    g_error_free(err);
                gst_message_unref(msg);
                gst_object_unref(bus);
                stop();
                return;
            }
            gst_message_unref(msg);
        }
        gst_object_unref(bus);

        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink_), 0);
        if (!sample)
            break;

        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (!gst_buffer_map(buf, &map, GST_MAP_READ))
        {
            gst_sample_unref(sample);
            continue;
        }

        const auto size = map.size;
        const guint64 ts = GetTickCount64();

        const guint frames =
            codec_ == Codec::Aac    ? 1024  :
            codec_ == Codec::Adpcm  ? 1012  :
                                      (guint)(size / 4);

        bool valid = (size >= 1 && size <= 64000)
                     && (codec_ == Codec::Pcm
                         ? (size % 4 == 0)
                         : (codec_ == Codec::Adpcm ? (size == 1024) : true));

        if (!valid || (peer_->IsWriteBlocked && peer_->IsWriteBlocked(peer_)) || !window_.canSend(frames, ts, codec_ == Codec::Pcm ? 48000 : 44100))
        {
            gst_buffer_unmap(buf, &map);
            gst_sample_unref(sample);
            continue;
        }

        std::vector<BYTE> p(16 + size, 0);
        p[0] = 13;
        guint16 wave = static_cast<guint16>(size + 12);
        p[2] = static_cast<BYTE>(wave & 0xFF);
        p[3] = static_cast<BYTE>((wave >> 8) & 0xFF);
        p[4] = static_cast<BYTE>(ts & 0xFF);
        p[5] = static_cast<BYTE>((ts >> 8) & 0xFF);
        p[6] = static_cast<BYTE>(format_ & 0xFF);
        p[7] = static_cast<BYTE>((format_ >> 8) & 0xFF);
        p[8] = static_cast<BYTE>(block_++ & 0xFF);
        p[12] = static_cast<BYTE>(ts & 0xFF);
        p[13] = static_cast<BYTE>((ts >> 8) & 0xFF);
        p[14] = static_cast<BYTE>((ts >> 16) & 0xFF);
        p[15] = static_cast<BYTE>((ts >> 24) & 0xFF);
        std::memcpy(p.data() + 16, map.data, size);

        gst_buffer_unmap(buf, &map);
        gst_sample_unref(sample);

        if (!peer_->SendChannelData(peer_, channel_, p.data(), static_cast<unsigned int>(p.size())))
        {
            stop();
            return;
        }
        window_.sent(p[8], frames, ts);
    }
}
