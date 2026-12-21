#include "sound.h"

#include <freerdp/channels/wtsvc.h>
#include <gst/gst.h>

#include <cassert>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

using qilantep::Sound;

/* ---- stubs & globals ---- */

extern "C" UINT16 WTSChannelGetId(freerdp_peer *, const char *)
{
    return 101;
}

static std::vector<std::pair<UINT16, std::vector<BYTE>>> g_sent;

static BOOL capture_send(freerdp_peer *, UINT16 ch, const BYTE *d, size_t n)
{
    g_sent.emplace_back(ch, std::vector<BYTE>(d, d + n));
    return TRUE;
}

static void testAudioWindow() {
    qilantep::AudioWindow aw;

    aw.sent(255, 480, 0);
    aw.sent(0, 5760, 1);

    assert(aw.canSend(480, 2));

    aw.confirm(255, 2);
    assert(!aw.canSend(1, 2));

    aw.confirm(99, 3);
    assert(!aw.canSend(1, 3));

    aw.confirm(0, 3);
    assert(aw.canSend(5292, 3, 44100));
    aw.sent(2, 480, 3);
    assert(!aw.canSend(4813, 4, 44100));
    aw.confirm(2, 4);
    assert(aw.canSend(5760, 3));

    aw.sent(1, 5760, 100);
    assert(!aw.canSend(1, 1099));
    assert(aw.canSend(1, 1100));
}

static size_t testCodec(size_t index) {
    g_sent.clear();
    freerdp_peer p{};
    p.SendChannelData = capture_send;

    Sound s(&p);
    s.attach();

    auto offer = g_sent.at(0).second;
    assert(offer.size() >= 42 && offer[0] == 7 && offer[2] == offer.size() - 4);
    assert(offer[offer.size() - 18] == 1);

    size_t offset = 24;
    for (size_t i = 0; i < index; i++) {
        assert(offset + 16 < offer.size());
        offset += 18 + offer.at(offset + 16);
    }

    assert(offset + 18 <= offer.size());
    size_t len = 18 + offer.at(offset + 16);
    uint16_t tag = static_cast<uint16_t>(offer[offset])
                 | (static_cast<uint16_t>(offer[offset + 1]) << 8);

    std::vector<BYTE> reply(offer.begin(), offer.begin() + 24);
    reply.insert(reply.end(), offer.end() - 18, offer.end());

    if (tag != 1) {
        reply.insert(reply.end(), offer.begin() + offset, offer.begin() + offset + len);
    }

    reply[18] = (tag == 1) ? 1 : 2;
    reply[2]  = static_cast<BYTE>(reply.size() - 4);
    reply[3]  = static_cast<BYTE>((reply.size() - 4) >> 8);

    auto bad = reply;
    assert(bad.size() > 40);
    bad[40] = 255;

    s.receive(bad.data(), bad.size());

    BYTE q[] = { 12, 0, 4, 0, 0, 0, 0, 0 };
    s.receive(q, 8);

    assert(!s.active());

    s.receive(reply.data(), reply.size());

    BYTE q2[] = { 12, 0, 4, 0, 0, 0, 0, 0 };
    s.receive(q2, 8);

    assert(s.active());

    p.IsWriteBlocked = +[](freerdp_peer *) -> BOOL { return TRUE; };
    for (int i = 0; i < 30; i++) {
        s.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(g_sent.size() == 1);
    p.IsWriteBlocked = nullptr;

    for (int i = 0; i < 300; i++) {
        s.pump();
        if (g_sent.size() >= 5) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    assert(g_sent.size() >= 5);

    for (size_t i = 1; i < g_sent.size(); i++) {
        const auto& d = g_sent[i].second;

        assert(d.size() > 16);
        assert(d[0] == 13);
        assert(d[6] == (tag == 1 ? 0 : 1));
        assert(static_cast<size_t>(d[2]) + 256 * d[3] == d.size() - 4);

        if (tag == 2) {
            assert(d.size() == 1040);
        } else if (tag == 0xa106) {
            assert(d.size() < 1040);
        }
    }
    return offer[18];
}

int main()
{
    testAudioWindow();
    const auto count = testCodec(0);
    for (size_t i = 1; i < count; ++i)
        testCodec(i);
}
