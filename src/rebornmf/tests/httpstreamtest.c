/*
 * Tests httpstream.c: the on-demand HTTP Range streaming rebornmf.dll's http: handler
 * tries before asking the helper (rebornmf.c's op_thread).
 *
 *   x86_64-w64-mingw32-gcc -O2 -I.. -o httpstreamtest.exe httpstreamtest.c ../httpstream.c \
 *       -lwinhttp -lws2_32 -lole32 -lmfuuid -luuid
 *   head -c 3000000 /dev/urandom > DIR/m3dr-test.mp4     (any binary file works; the
 *   test asks the servers for the file's own name, so any name works)
 *   python3 rangeserver.py DIR/m3dr-test.mp4 --port 8765 &                        (206 + Range)
 *   python3 rangeserver.py DIR/m3dr-test.mp4 --port 8766 --content-type text/plain &
 *   python3 rangeserver.py DIR/m3dr-test.mp4 --port 8768 \
 *       --content-type application/vnd.apple.mpegURL &   (mixed-case playlist MIME)
 *   python3 -m http.server 8767 --bind 127.0.0.1 &        (run it in DIR: no Range)
 *   HTTPSTREAM_TEST_FILE=DIR/m3dr-test.mp4 HTTPSTREAM_TEST_RANGE_PORT=8765 \
 *   HTTPSTREAM_TEST_PLAYLIST_PORT=8766 HTTPSTREAM_TEST_NORANGE_PORT=8767 \
 *   HTTPSTREAM_TEST_MIXEDMIME_PORT=8768 wine httpstreamtest.exe
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "rebornmf.h"

static int failed;

void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }

static void expect(const char *what, BOOL ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok) failed++;
}

static int env_port(const char *name)
{
    const char *v = getenv(name);
    int p = v ? atoi(v) : 0;
    if (p <= 0 || p >= 65536) return 0;
    return p;
}

static BYTE *read_file(const char *path, ULONG *size)
{
    FILE *f = fopen(path, "rb");
    BYTE *data;
    long n;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    data = malloc((size_t)n + 1);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return NULL; }
    fclose(f);
    *size = (ULONG)n;
    return data;
}

/* Reads len bytes from bs in chunks; returns how many, or (ULONG)-1 on error. */
static ULONG read_all(IMFByteStream *bs, BYTE *buf, ULONG len)
{
    ULONG total = 0;

    while (total < len)
    {
        ULONG n = 0;
        if (FAILED(IMFByteStream_Read(bs, buf + total, len - total, &n))) return (ULONG)-1;
        if (!n) break;
        total += n;
    }
    return total;
}

int main(void)
{
    const char *file = getenv("HTTPSTREAM_TEST_FILE");
    int range_port = env_port("HTTPSTREAM_TEST_RANGE_PORT");
    int playlist_port = env_port("HTTPSTREAM_TEST_PLAYLIST_PORT");
    int norange_port = env_port("HTTPSTREAM_TEST_NORANGE_PORT");
    int mixedmime_port = env_port("HTTPSTREAM_TEST_MIXEDMIME_PORT");
    WCHAR url[600], name[300];
    ULONG size = 0;
    BYTE *data;
    const char *slash, *base;
    IMFByteStream *bs;
    WCHAR ct[128];
    ULONGLONG len, pos;
    HRESULT hr;
    size_t i;

    if (!file || !range_port || !playlist_port || !norange_port || !mixedmime_port)
    {
        printf("usage: HTTPSTREAM_TEST_FILE=FILE HTTPSTREAM_TEST_RANGE_PORT=P "
               "HTTPSTREAM_TEST_PLAYLIST_PORT=P HTTPSTREAM_TEST_NORANGE_PORT=P "
               "HTTPSTREAM_TEST_MIXEDMIME_PORT=P httpstreamtest.exe\n"
               "(see the servers to start at the top of this file)\n");
        return 1;
    }
    data = read_file(file, &size);
    if (!data || size < 163840)
    {
        printf("HTTPSTREAM_TEST_FILE must name a readable file of at least 160 KB\n");
        return 1;
    }
    slash = NULL;
    for (const char *p = file; *p; p++) if (*p == '/' || *p == '\\') slash = p;
    base = slash ? slash + 1 : file;
    for (i = 0; base[i] && i < ARRAYSIZE(name) - 1; i++) name[i] = (WCHAR)(unsigned char)base[i];
    name[i] = 0;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    /* 1. A server that answers Range requests: the probe succeeds and the video streams. */
    swprintf(url, ARRAYSIZE(url), L"http://127.0.0.1:%d/%ls", range_port, name);
    bs = NULL;
    ct[0] = 0;
    hr = RebornTryOpenHttpRangeStream(url, &bs, ct, ARRAYSIZE(ct));
    expect("a Range server probes OK", hr == S_OK && bs);
    expect("the content type is video/mp4", !wcscmp(ct, L"video/mp4"));
    if (bs)
    {
        BYTE *buf = malloc(size + 65536);
        ULONGLONG at = (ULONGLONG)size * 3 / 5, newpos;

        expect("the length is the file's", SUCCEEDED(IMFByteStream_GetLength(bs, &len)) && len == size);
        expect("every byte streams in order", read_all(bs, buf, size) == size && !memcmp(buf, data, size));
        /* Wine's mfplat writes the seek's out parameter without a NULL check, so pass one. */
        expect("a seek lands", SUCCEEDED(IMFByteStream_Seek(bs, msoBegin, at, 0, &newpos)) &&
               newpos == at && SUCCEEDED(IMFByteStream_GetCurrentPosition(bs, &pos)) && pos == at);
        expect("a seeked read matches the file",
               read_all(bs, buf, 65536) == 65536 && !memcmp(buf, data + at, 65536));
        expect("a seek back lands and re-reads the start",
               SUCCEEDED(IMFByteStream_Seek(bs, msoBegin, 0, 0, &newpos)) && newpos == 0 &&
               read_all(bs, buf, 65536) == 65536 && !memcmp(buf, data, 65536));
        expect("a read past the end is short, not an error",
               SUCCEEDED(IMFByteStream_Seek(bs, msoBegin, (ULONGLONG)size - 4, 0, &newpos)) &&
               read_all(bs, buf, 64) == 4);
        free(buf);
        IMFByteStream_Release(bs);

        /* Closing while the prefetcher is active must be safe: the thread owns its
           WinHTTP handles and exits on its own; the COM side never waits for it. */
        bs = NULL;
        BOOL close_ok = SUCCEEDED(RebornTryOpenHttpRangeStream(url, &bs, NULL, 0)) && bs;
        if (close_ok)
        {
            BYTE *head = malloc(4096);
            ULONG got = 0;
            ULONGLONG close_pos = 0;
            close_ok = SUCCEEDED(IMFByteStream_Read(bs, head, 4096, &got)) && got == 4096 &&
                       SUCCEEDED(IMFByteStream_Seek(bs, msoBegin, size - 1, 0, &close_pos)) &&
                       close_pos == size - 1;
            free(head);
            IMFByteStream_Release(bs);  /* releases while the prefetcher is active */
        }
        expect("closing during prefetch survives", close_ok);
    }
    else
    {
        expect("the stream opens after a successful probe", FALSE);
    }

    /* 2. A playlist content type, a server without Range support, and the URL shape the
          helper must keep: all fall back (S_FALSE, nothing opened), without breaking. */
    swprintf(url, ARRAYSIZE(url), L"http://127.0.0.1:%d/%ls", playlist_port, name);
    bs = NULL;
    expect("a playlist content type falls back", RebornTryOpenHttpRangeStream(url, &bs, NULL, 0) == S_FALSE && !bs);

    swprintf(url, ARRAYSIZE(url), L"http://127.0.0.1:%d/%ls", norange_port, name);
    bs = NULL;
    expect("a server without Range support falls back", RebornTryOpenHttpRangeStream(url, &bs, NULL, 0) == S_FALSE && !bs);

    bs = NULL;
    expect("an .m3u8 URL falls back without a request",
           RebornTryOpenHttpRangeStream(L"http://127.0.0.1:1/media/1/root.m3u8", &bs, NULL, 0) == S_FALSE && !bs);
    swprintf(url, ARRAYSIZE(url), L"http://127.0.0.1:%d/%ls", mixedmime_port, name);
    bs = NULL;
    expect("a mixed-case playlist MIME falls back",
           RebornTryOpenHttpRangeStream(url, &bs, NULL, 0) == S_FALSE && !bs);
    expect("a non-http scheme falls back",
           RebornTryOpenHttpRangeStream(L"ftp://127.0.0.1:1/x.mp4", &bs, NULL, 0) == S_FALSE && !bs);

    swprintf(url, ARRAYSIZE(url), L"http://127.0.0.1:%d/nothere.mp4", range_port);
    bs = NULL;
    expect("a missing file falls back", RebornTryOpenHttpRangeStream(url, &bs, NULL, 0) == S_FALSE && !bs);

    free(data);
    CoUninitialize();
    printf("%s\n", failed ? "FAILED" : "ALL PASSED");
    return failed != 0;
}
