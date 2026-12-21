#include "clipboard.h"
#include <winpr/stream.h>
#include <winpr/wtsapi.h>
#include <freerdp/channels/cliprdr.h>
#include <freerdp/channels/wtsvc.h>
#include <cstring>
#include <cstdlib>
#include <cassert>
#include <cstdio>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>

using namespace qilantep;

#ifndef CB_FRAGMENT_FIRST
#define CB_FRAGMENT_FIRST 0x0001u
#define CB_FRAGMENT_LAST  0x0002u
#endif
#define CLIP_SHORT_ENTRY 36

static wStream* g_lastPdu = nullptr;
static UINT16   g_lastChId = 0;

extern "C" {
UINT16 WTSChannelGetId(freerdp_peer* p, LPCSTR name) {
    (void)p;
    return std::strcmp(name, CLIPRDR_CHANNEL_NAME) == 0 ? (UINT16)0x434C : 0;
}
}

static BOOL captureSend(freerdp_peer* p, UINT16 id, const BYTE* data, size_t len) {
    (void)p;
    if (g_lastPdu) { Stream_Free(g_lastPdu, TRUE); g_lastPdu = nullptr; }
    g_lastPdu = Stream_New(nullptr, len);
    if (g_lastPdu) Stream_Write(g_lastPdu, data, len);
    g_lastChId = id;
    return TRUE;
}

static bool inject(freerdp_peer* peer, const BYTE* buf, size_t len,
                   UINT32 flags = CB_FRAGMENT_FIRST | CB_FRAGMENT_LAST) {
    return peer->ReceiveChannelData(peer, (UINT16)0x434C, buf, len, flags, len);
}

static wStream* takePdu() {
    wStream* s = g_lastPdu;
    g_lastPdu = nullptr;
    return s;
}

int main(int argc, char** argv) {
    /* Fake-clipboard mode: wl-paste emits known UTF-8 text. */
    if (argc >= 2 && std::strstr(argv[1], "wl-paste")) {
        fwrite("Hi", 1, 2, stdout);
        return 0;
    }
    /* Fake-clipboard mode: wl-copy consumes and discards input. */
    if (argc >= 2 && std::strstr(argv[1], "wl-copy")) {
        char buf[4096];
        while (fread(buf, 1, sizeof(buf), stdin) > 0) {}
        return 0;
    }

    /* ---- normal test mode ---- */

    /* 1. Create temp dir with fake wl-paste / wl-copy scripts. */
    char dirTemplate[] = "/tmp/clip_test_XXXXXX";
    char* dir = mkdtemp(dirTemplate);
    assert(dir);

    char script[512];
    snprintf(script, sizeof(script), "%s/wl-paste", dir);
    FILE* f = fopen(script, "w");
    assert(f); fputs("#!/bin/sh\nprintf 'Hi\\nX\\r\\n'\n", f); fclose(f);
    chmod(script, 0755);

    char wlCopyPath[512];
    snprintf(wlCopyPath, sizeof(wlCopyPath), "%s/wl-copy", dir);
    char clipFile[512];
    snprintf(clipFile, sizeof(clipFile), "%s/clip_received", dir);
    char wlCopyScript[512];
    snprintf(wlCopyScript, sizeof(wlCopyScript), "#!/bin/sh\nif [ \"$1\" != \"--type\" ] || [ \"$2\" != \"text/plain;charset=utf-8\" ]; then exit 1; fi\ncat > %s\n", clipFile);
    f = fopen(wlCopyPath, "w");
    assert(f); fputs(wlCopyScript, f); fclose(f);
    chmod(wlCopyPath, 0755);

    const char* orig = getenv("PATH");
    char combined[2048];
    snprintf(combined, sizeof(combined), "%s:%s", dir, orig ? orig : "");
    setenv("PATH", combined, 1);

    /* 2. Build mock peer with SendChannelData capture. */
    freerdp_peer peer{};
    peer.SendChannelData = captureSend;
    const auto original = +[](freerdp_peer*, UINT16 id, const BYTE* data, size_t n,
                              UINT32 flags, size_t total) -> BOOL {
        assert(id == 1007 && n == 1 && data[0] == 42 && flags == 1 && total == 4);
        return FALSE;
    };
    peer.ReceiveChannelData = original;

    /* 3. Attach — should succeed with mocked WTSChannelGetId. */
    Clipboard clip(&peer);
    assert(clip.attach());
    assert(g_lastChId == 0x434C);
    const BYTE fragment = 42;
    assert(!peer.ReceiveChannelData(&peer, 1007, &fragment, 1, 1, 4));

    /* Drain PDUs sent during attach (caps + monitorReady). */
    wStream* tmp = takePdu();
    if (tmp) Stream_Free(tmp, TRUE);

    /* 4. Inject CB_FORMAT_LIST with CF_UNICODETEXT (v2, 36-byte entry). */
    {
        char pkt[sizeof(CLIPRDR_HEADER) + CLIP_SHORT_ENTRY] = {};
        CLIPRDR_HEADER hdr{};
        hdr.msgType = CB_FORMAT_LIST;
        hdr.msgFlags = 0;
        hdr.dataLen  = CLIP_SHORT_ENTRY;
        std::memcpy(pkt, &hdr, sizeof(hdr));
        UINT32 fmtId = CF_UNICODETEXT;
        std::memcpy(pkt + sizeof(hdr), &fmtId, 4);
        assert(inject(&peer, reinterpret_cast<BYTE*>(pkt), sizeof(pkt)));
    }

    /* 5. Capture and verify the response. */
    {
        wStream* resp = takePdu();
        assert(resp);
        assert(Stream_GetPosition(resp) >= sizeof(CLIPRDR_HEADER));
        /* Read header. */
        CLIPRDR_HEADER rhdr{};
        std::memcpy(&rhdr, Stream_Buffer(resp), sizeof(rhdr));
        assert(rhdr.msgType == CB_FORMAT_DATA_REQUEST);
        assert(rhdr.msgFlags == 0);
        assert(rhdr.dataLen == 4);
        Stream_Free(resp, TRUE);
    }

    usleep(550000);
    clip.poll();
    assert(!takePdu());

    /* 6. Inbound write: inject CB_FORMAT_DATA_RESPONSE with UTF-16LE text.
           pending_ was set true by handleFormatList in step 4.
           Server calls writeLocal -> fake wl-copy writes to clipFile. */
    {
        /* UTF-16LE for U+4F60 U+597D + CRLF + X + NUL terminator */
        const BYTE wire[] = { 0x60, 0x4F, 0x7D, 0x59, 0x0D, 0x00, 0x0A, 0x00, 0x58, 0x00, 0x00, 0x00 };
        char pkt[sizeof(CLIPRDR_HEADER) + sizeof(wire)] = {};
        CLIPRDR_HEADER hdr{};
        hdr.msgType = CB_FORMAT_DATA_RESPONSE;
        hdr.msgFlags = CB_RESPONSE_OK;
        hdr.dataLen = sizeof(wire);
        std::memcpy(pkt, &hdr, sizeof(hdr));
        std::memcpy(pkt + sizeof(hdr), wire, sizeof(wire));
        assert(inject(&peer, reinterpret_cast<BYTE*>(pkt), sizeof(pkt)));

        /* Verify fake wl-copy received exact UTF-8 for U+4F60 U+597D. */
        struct stat st;
        assert(stat(clipFile, &st) == 0);
        /* UTF-8 for 你好 + LF + X = E4 BD A0 E5 A5 BD 0A 58 = 8 bytes */
        assert(st.st_size == 8);
        f = fopen(clipFile, "rb");
        assert(f);
        unsigned char got[8] = {};
        size_t n = fread(got, 1, sizeof(got), f);
        fclose(f);
        assert(n == 8);
        assert(got[0] == 0xE4 && got[1] == 0xBD && got[2] == 0xA0);
        assert(got[3] == 0xE5 && got[4] == 0xA5 && got[5] == 0xBD);
        assert(got[6] == 0x0A);
        assert(got[7] == 0x58);
    }

    {
        // 1. Verify CLIPRDR_FORMAT_LIST PDU content
        usleep(550000);
        clip.poll();
        wStream* pdu = takePdu();
        assert(pdu != nullptr);
        assert(Stream_GetPosition(pdu) == sizeof(CLIPRDR_HEADER) + 36);
        CLIPRDR_HEADER hdr{};
        std::memcpy(&hdr, Stream_Buffer(pdu), sizeof(hdr));
        assert(hdr.msgType == CB_FORMAT_LIST && hdr.dataLen == 36);
        const BYTE* payload = Stream_Buffer(pdu) + sizeof(hdr);
        const BYTE expected[36] = { CF_UNICODETEXT };
        assert(memcmp(payload, expected, 36) == 0);
        Stream_Free(pdu, TRUE);
    }

    /* 7. Inject CB_FORMAT_DATA_REQUEST for CF_UNICODETEXT → server reads local clipboard. */
    {
        char pkt[sizeof(CLIPRDR_HEADER) + 4] = {};
        CLIPRDR_HEADER hdr{};
        hdr.msgType = CB_FORMAT_DATA_REQUEST;
        hdr.msgFlags = 0;
        hdr.dataLen = 4;
        std::memcpy(pkt, &hdr, sizeof(hdr));
        UINT32 fmtId = CF_UNICODETEXT;
        std::memcpy(pkt + sizeof(hdr), &fmtId, 4);
        assert(inject(&peer, reinterpret_cast<BYTE*>(pkt), sizeof(pkt)));
    }

    /* 8. Verify server responded with FORMAT_DATA_RESPONSE (OK, multiline UTF-16LE). */
    {
        wStream* resp = takePdu();
        assert(resp);
        size_t pos = Stream_GetPosition(resp);
        assert(pos >= sizeof(CLIPRDR_HEADER) + 4);
        CLIPRDR_HEADER rhdr{};
        std::memcpy(&rhdr, Stream_Buffer(resp), sizeof(rhdr));
        assert(rhdr.msgType == CB_FORMAT_DATA_RESPONSE);
        assert(rhdr.msgFlags == CB_RESPONSE_OK);
        const BYTE expected[] = { 72, 0, 105, 0, 13, 0, 10, 0, 88, 0, 13, 0, 10, 0, 0, 0 };
        assert(rhdr.dataLen == sizeof(expected));
        assert(pos == sizeof(rhdr) + sizeof(expected));
        assert(std::memcmp(Stream_Buffer(resp) + sizeof(rhdr), expected, sizeof(expected)) == 0);
        Stream_Free(resp, TRUE);
    }

    clip.detach();
    assert(peer.ReceiveChannelData == original);

    /* Cleanup: remove temp dir and scripts. */
    {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        int rc = system(cmd);
        (void)rc;
    }

    printf("clipboard_test: all assertions passed\n");
    return 0;
}
