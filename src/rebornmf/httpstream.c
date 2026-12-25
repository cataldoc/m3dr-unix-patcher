/* httpstream.c — On-demand HTTP Range streaming IStream -> IMFByteStream for rebornmf.dll.
 *
 * Streams seekable HTTP media (e.g. multi-GB MP4 movies in cinemas) with ZERO disk cache:
 *   - Probes with GET + "Range: bytes=0-0" (~20 ms).
 *   - Exposes an IStream wrapped in MFCreateMFByteStreamOnStream() backed by a 32 MB in-RAM
 *     LRU block cache (128 x 256 KB).
 *   - A background prefetch thread maintains a single open-ended HTTP Range stream
 *     ("Range: bytes=<off>-") staying 6 MB (~20 s) ahead of the read cursor, so normal playback
 *     never blocks on per-chunk HTTP round-trips and never causes Unity sync-seek stutters.
 *   - Random seeks (e.g. moov atom at EOF or room-time seek) are served immediately.
 *   - If the URL is HLS (.m3u8) or doesn't return 206 + Content-Range, returns S_FALSE to
 *     fall back to reborn_tv_helper.py.
 *
 * Connections go through Wine's winhttp.dll. In the game process the runtime filters
 * connect() to non-loopback hosts; winhttp.c's ConnectEx bypass (installed there too) covers
 * those, and the launcher's own links are loopback, which the filter allows. */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <wctype.h>
#include "rebornmf.h"

#define BLOCK_SIZE      (256 * 1024)
#define CACHE_SLOTS     128
#define PREFETCH_AHEAD  24
#define HTTP_TIMEOUT    15000
#define READ_CHUNK      (32 * 1024)  /* WinHttpReadData per call: the prefetch thread checks
                                        closing and the prefetch window between chunks */
#define PROBE_TIMEOUT   5000         /* the probe must not erode the TV's open budget: Wine
                                        limits the wait for the reply's headers to 21 s on
                                        its own (see rebornmf.c), so set it explicitly */

enum slot_state
{
    SLOT_EMPTY = 0,
    SLOT_LOADING,
    SLOT_READY
};

struct cache_slot
{
    enum slot_state state;
    ULONGLONG block_idx;
    DWORD valid_len;
    ULONGLONG last_used;
    BYTE *data;
};

struct http_stream
{
    IStream IStream_iface;
    LONG ref;
    LONG users;               /* the COM side and the prefetch thread: the last one frees */
    CRITICAL_SECTION cs;
    CRITICAL_SECTION sync_cs; /* serializes the sync fetches' use of sync_conn */
    CONDITION_VARIABLE cv;

    HINTERNET session;
    HINTERNET sync_conn;
    /* bg_conn/bg_req/bg_stream_* belong to the prefetch thread alone: nobody else
       closes them, so an in-flight WinHttp call always sees a live handle. */
    HINTERNET bg_conn;
    HINTERNET bg_req;
    ULONGLONG bg_stream_pos;
    BOOL bg_stream_open;

    volatile LONG closing;
    ULONGLONG prefetch_base;  /* hs_Read stores it with __atomic_store_n; the prefetch
                                 thread loads it between chunks with __atomic_load_n */
    BOOL prefetch_active;

    WCHAR *host;
    WCHAR *path;
    INTERNET_PORT port;
    BOOL is_https;
    ULONGLONG total_size;
    ULONGLONG total_blocks;
    ULONGLONG pos;
    ULONGLONG use_tick;
    struct cache_slot slots[CACHE_SLOTS];
    WCHAR content_type[128];
};

static struct http_stream *impl_hs(IStream *iface)
{
    return CONTAINING_RECORD(iface, struct http_stream, IStream_iface);
}

/* Drops one owner (the COM side or the prefetch thread); the last one frees everything.
   The thread closes its own WinHTTP handles before calling this, so by the time users
   reaches 0 nothing is in flight any more. */
static void put_user(struct http_stream *s)
{
    if (InterlockedDecrement(&s->users)) return;
    for (int i = 0; i < CACHE_SLOTS; i++) free(s->slots[i].data);
    if (s->sync_conn) WinHttpCloseHandle(s->sync_conn);
    if (s->session) WinHttpCloseHandle(s->session);
    DeleteCriticalSection(&s->sync_cs);
    DeleteCriticalSection(&s->cs);
    free(s->host);
    free(s->path);
    free(s);
}

/* HLS never comes through here: the launcher's local proxy hands playlists as
   .../root.m3u8 (plain videos come as .../root.mp4), and the probe's content-type
   check catches playlists a server labels differently — the helper knows what to
   do with those, streaming them as video would not work. */
static BOOL looks_like_hls_url(const WCHAR *url)
{
    if (!url) return FALSE;
    size_t len = wcscspn(url, L"?#");
    if (len >= 5 && _wcsnicmp(url + len - 5, L".m3u8", 5) == 0) return TRUE;
    return FALSE;
}

static BOOL parse_content_range(const WCHAR *hdr, ULONGLONG *total_out)
{
    if (_wcsnicmp(hdr, L"bytes ", 6) != 0) return FALSE;
    const WCHAR *slash = wcschr(hdr, L'/');
    if (!slash || !slash[1] || slash[1] == L'*' || !iswdigit(slash[1])) return FALSE;
    ULONGLONG total = _wcstoui64(slash + 1, NULL, 10);
    if (!total || total > (1ULL << 44)) return FALSE;  /* sanity cap: no overflow below */
    *total_out = total;
    return TRUE;
}

static BOOL is_playlist_mime(const WCHAR *ct)
{
    if (!ct) return FALSE;
    while (*ct == L' ' || *ct == L'\t') ct++;
    if (!*ct) return FALSE;
    /* Case-insensitive substring: servers write mpegurl/mpegURL/MPEGURL as they like. */
    for (const WCHAR *p = ct; *p; p++)
    {
        if (_wcsnicmp(p, L"mpegurl", 7) == 0) return TRUE;
    }
    if (_wcsnicmp(ct, L"text/", 5) == 0) return TRUE;
    return FALSE;
}

/* Prefetch-thread only: bg_req/bg_conn belong to that thread alone, so a plain
   close can never race with another thread's use. */
static void bg_close_stream(struct http_stream *s)
{
    if (s->bg_req) { WinHttpCloseHandle(s->bg_req); s->bg_req = NULL; }
    s->bg_stream_open = FALSE;
}

static BOOL bg_open_stream(struct http_stream *s, ULONGLONG offset)
{
    DWORD flags = s->is_https ? WINHTTP_FLAG_SECURE : 0;
    WCHAR range_hdr[96];

    bg_close_stream(s);
    if (!s->bg_conn)
    {
        s->bg_conn = WinHttpConnect(s->session, s->host, s->port, 0);
        if (!s->bg_conn) return FALSE;
    }

    swprintf(range_hdr, ARRAYSIZE(range_hdr), L"Range: bytes=%I64u-\r\n", offset);
    HINTERNET req = WinHttpOpenRequest(s->bg_conn, L"GET", s->path, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req)
    {
        WinHttpCloseHandle(s->bg_conn);
        s->bg_conn = WinHttpConnect(s->session, s->host, s->port, 0);
        if (!s->bg_conn) return FALSE;
        req = WinHttpOpenRequest(s->bg_conn, L"GET", s->path, NULL, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!req) return FALSE;
    }

    WinHttpSetTimeouts(req, HTTP_TIMEOUT, HTTP_TIMEOUT, HTTP_TIMEOUT, HTTP_TIMEOUT);
    DWORD wait_ms = HTTP_TIMEOUT;  /* Wine's own 21 s default is not covered by SetTimeouts */
    WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &wait_ms, sizeof(wait_ms));
    if (!WinHttpAddRequestHeaders(req, range_hdr, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) ||
        !WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, NULL))
    {
        WinHttpCloseHandle(req);
        return FALSE;
    }
    if (s->closing) { WinHttpCloseHandle(req); return FALSE; }  /* released while connecting */

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 206 && !(status == 200 && offset == 0))
    {
        WinHttpCloseHandle(req);
        return FALSE;
    }

    s->bg_req = req;
    s->bg_stream_pos = offset;
    s->bg_stream_open = TRUE;
    return TRUE;
}

/* One attempt per call: the prefetch loop recomputes the target (and backs off on
   errors), so a retry here could only re-download a block a seek just made stale.
   Reads go in READ_CHUNK pieces, checking closing and the prefetch window between
   them, so a released or re-seeking stream is noticed without another thread ever
   touching this thread's handles. BG_STALE (the window moved on) is not an error:
   the loop restarts on the new window without backing off. */
enum bg_result { BG_OK = 1, BG_STALE, BG_ERR };

static int bg_read_block(struct http_stream *s, ULONGLONG block_idx, BYTE *buf, DWORD *got_out)
{
    ULONGLONG start = block_idx * BLOCK_SIZE;
    if (start >= s->total_size) return BG_ERR;
    ULONGLONG remain = s->total_size - start;
    DWORD expect = (remain > BLOCK_SIZE) ? BLOCK_SIZE : (DWORD)remain;

    if (s->closing) return BG_ERR;
    if (!s->bg_stream_open || s->bg_stream_pos != start)
    {
        if (!bg_open_stream(s, start)) return BG_ERR;
    }
    DWORD total = 0, chunk = 0;
    while (total < expect)
    {
        if (s->closing) { bg_close_stream(s); return BG_ERR; }
        /* The window starts at base-1: hs_Read sets prefetch_base to blk+1 before it
           may wait on the block blk the prefetcher is downloading. */
        ULONGLONG base = __atomic_load_n(&s->prefetch_base, __ATOMIC_RELAXED);
        if (block_idx + 1 < base || block_idx >= base + PREFETCH_AHEAD)
        {
            bg_close_stream(s);  /* the reader moved on: drop the block, the loop picks the new window */
            return BG_STALE;
        }
        DWORD want = expect - total;
        if (want > READ_CHUNK) want = READ_CHUNK;
        if (!WinHttpReadData(s->bg_req, buf + total, want, &chunk) || chunk == 0)
        {
            bg_close_stream(s);  /* error or premature EOF: never hand back a short block */
            return BG_ERR;
        }
        total += chunk;
    }
    s->bg_stream_pos += total;
    *got_out = total;
    return BG_OK;
}

/* Caller must hold sync_cs: sync_conn is shared by every concurrent reader. */
static BOOL sync_fetch_block(struct http_stream *s, ULONGLONG block_idx, BYTE *buf, DWORD *got_out)
{
    ULONGLONG start = block_idx * BLOCK_SIZE;
    if (start >= s->total_size) return FALSE;
    ULONGLONG end = start + BLOCK_SIZE - 1;
    if (end >= s->total_size) end = s->total_size - 1;
    DWORD expect = (DWORD)(end - start + 1);
    DWORD flags = s->is_https ? WINHTTP_FLAG_SECURE : 0;
    WCHAR range_hdr[96];
    swprintf(range_hdr, ARRAYSIZE(range_hdr), L"Range: bytes=%I64u-%I64u\r\n", start, end);

    for (int attempt = 0; attempt < 2; attempt++)
    {
        if (s->closing) return FALSE;
        if (!s->sync_conn)
        {
            s->sync_conn = WinHttpConnect(s->session, s->host, s->port, 0);
            if (!s->sync_conn) return FALSE;
        }
        HINTERNET req = WinHttpOpenRequest(s->sync_conn, L"GET", s->path, NULL, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!req)
        {
            WinHttpCloseHandle(s->sync_conn);
            s->sync_conn = NULL;
            continue;
        }
        WinHttpSetTimeouts(req, HTTP_TIMEOUT, HTTP_TIMEOUT, HTTP_TIMEOUT, HTTP_TIMEOUT);
        DWORD wait_ms = HTTP_TIMEOUT;  /* Wine's own 21 s default is not covered by SetTimeouts */
        WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &wait_ms, sizeof(wait_ms));
        if (!WinHttpAddRequestHeaders(req, range_hdr, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) ||
            !WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(req, NULL))
        {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(s->sync_conn);
            s->sync_conn = NULL;
            continue;
        }
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status != 206 && !(status == 200 && start == 0))
        {
            WinHttpCloseHandle(req);
            return FALSE;
        }
        DWORD total = 0, chunk = 0;
        BOOL ok = TRUE;
        while (total < expect)
        {
            if (s->closing) { WinHttpCloseHandle(req); return FALSE; }
            if (!WinHttpReadData(req, buf + total, expect - total, &chunk))
            {
                ok = FALSE;
                break;
            }
            if (chunk == 0) break;
            total += chunk;
        }
        WinHttpCloseHandle(req);
        if (ok && total == expect)  /* a short block would poison the cache slot */
        {
            *got_out = total;
            return TRUE;
        }
        WinHttpCloseHandle(s->sync_conn);
        s->sync_conn = NULL;
    }
    return FALSE;
}

/* Must be called with s->cs held. */
static int find_slot_locked(struct http_stream *s, ULONGLONG block_idx)
{
    for (int i = 0; i < CACHE_SLOTS; i++)
    {
        if (s->slots[i].state != SLOT_EMPTY && s->slots[i].block_idx == block_idx)
            return i;
    }
    return -1;
}

/* Must be called with s->cs held. Picks an empty or oldest READY slot (never evicts LOADING). */
static int alloc_slot_locked(struct http_stream *s)
{
    int lru = -1;
    ULONGLONG oldest = (ULONGLONG)-1;
    for (int i = 0; i < CACHE_SLOTS; i++)
    {
        if (s->slots[i].state == SLOT_EMPTY) return i;
        if (s->slots[i].state == SLOT_READY && s->slots[i].last_used < oldest)
        {
            oldest = s->slots[i].last_used;
            lru = i;
        }
    }
    return lru;
}

static DWORD WINAPI prefetch_thread_fn(void *arg)
{
    struct http_stream *s = (struct http_stream *)arg;
    BYTE *tmp = malloc(BLOCK_SIZE);
    if (!tmp) { put_user(s); return 0; }
    int errs = 0;

    EnterCriticalSection(&s->cs);
    while (!s->closing)
    {
        ULONGLONG target = (ULONGLONG)-1;
        if (s->prefetch_active)
        {
            for (ULONGLONG d = 0; d < PREFETCH_AHEAD; d++)
            {
                ULONGLONG b = s->prefetch_base + d;
                if (b >= s->total_blocks) break;
                if (find_slot_locked(s, b) < 0)
                {
                    target = b;
                    break;
                }
            }
        }
        if (target == (ULONGLONG)-1)
        {
            SleepConditionVariableCS(&s->cv, &s->cs, 2000);
            continue;
        }

        int idx = alloc_slot_locked(s);
        if (idx < 0)
        {
            SleepConditionVariableCS(&s->cv, &s->cs, 50);
            continue;
        }
        if (!s->slots[idx].data)
        {
            s->slots[idx].data = malloc(BLOCK_SIZE);
            if (!s->slots[idx].data)
            {
                SleepConditionVariableCS(&s->cv, &s->cs, 200);
                continue;
            }
        }
        s->slots[idx].state = SLOT_LOADING;
        s->slots[idx].block_idx = target;
        s->slots[idx].valid_len = 0;
        LeaveCriticalSection(&s->cs);

        DWORD got = 0;
        int r = bg_read_block(s, target, tmp, &got);

        EnterCriticalSection(&s->cs);
        if (r == BG_OK && !s->closing)
        {
            memcpy(s->slots[idx].data, tmp, got);
            s->slots[idx].valid_len = got;
            s->slots[idx].last_used = ++s->use_tick;
            s->slots[idx].state = SLOT_READY;
            errs = 0;
        }
        else
        {
            s->slots[idx].state = SLOT_EMPTY;
            s->slots[idx].valid_len = 0;
            /* A stale block (the reader moved on) is not an error: restart on the
               new window at once. Only real fetch errors back off. */
            if (!s->closing && r == BG_ERR && errs < 8) errs++;
        }
        WakeAllConditionVariable(&s->cv);
        if (!s->closing && r == BG_ERR && errs)
        {
            DWORD ms = (DWORD)errs * 125;
            LeaveCriticalSection(&s->cs);
            Sleep(ms);
            EnterCriticalSection(&s->cs);
        }
    }
    LeaveCriticalSection(&s->cs);

    bg_close_stream(s);
    if (s->bg_conn) { WinHttpCloseHandle(s->bg_conn); s->bg_conn = NULL; }
    free(tmp);
    put_user(s);  /* the last owner frees; the COM side may long be gone */
    return 0;
}

/* ---------- IStream methods ---------- */

static HRESULT WINAPI hs_QueryInterface(IStream *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_ISequentialStream) ||
        IsEqualIID(riid, &IID_IStream))
    {
        *out = iface;
        IStream_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI hs_AddRef(IStream *iface)
{
    return InterlockedIncrement(&impl_hs(iface)->ref);
}

static ULONG WINAPI hs_Release(IStream *iface)
{
    struct http_stream *s = impl_hs(iface);
    ULONG ref = InterlockedDecrement(&s->ref);
    if (!ref)
    {
        /* Signal the prefetch thread and drop the COM owner's reference. The thread
           owns its WinHTTP handles and exits on its own (the last put_user frees
           everything), so nothing here can race with an in-flight request — and
           this never blocks on the thread. closing is set under cs so a thread
           already past its while-check cannot miss the wake and sleep out its
           2 s timeout first. */
        EnterCriticalSection(&s->cs);
        InterlockedExchange(&s->closing, 1);
        WakeAllConditionVariable(&s->cv);
        LeaveCriticalSection(&s->cs);
        put_user(s);
    }
    return ref;
}

static HRESULT WINAPI hs_Read(IStream *iface, void *pv, ULONG cb, ULONG *pcbRead)
{
    struct http_stream *s = impl_hs(iface);
    BYTE *dst = (BYTE *)pv;
    ULONG done = 0;

    if (pcbRead) *pcbRead = 0;
    if (!pv) return STG_E_INVALIDPOINTER;
    if (!cb) return S_OK;

    EnterCriticalSection(&s->cs);
    while (done < cb && s->pos < s->total_size && !s->closing)
    {
        ULONGLONG blk = s->pos / BLOCK_SIZE;
        DWORD off = (DWORD)(s->pos % BLOCK_SIZE);

        /* Keep the prefetch cursor anchored at blk+1 so the bg stream stays ahead.
         * When the reader jumps far away (e.g. room-time seek right after reading the
         * MP4 header), the prefetch thread notices the new window between its read
         * chunks and drops the obsolete block itself: no handle of its is touched here. */
        __atomic_store_n(&s->prefetch_base, blk + 1, __ATOMIC_RELAXED);
        s->prefetch_active = TRUE;

        int idx = find_slot_locked(s, blk);
        if (idx >= 0 && s->slots[idx].state == SLOT_LOADING)
        {
            /* Background prefetcher is already downloading this exact block: wait for it. */
            SleepConditionVariableCS(&s->cv, &s->cs, 5000);
            continue;
        }
        if (idx < 0)
        {
            /* Cold cache miss (initial open or seek): fetch directly on sync_conn. */
            idx = alloc_slot_locked(s);
            if (idx < 0)
            {
                SleepConditionVariableCS(&s->cv, &s->cs, 50);
                continue;
            }
            if (!s->slots[idx].data)
            {
                s->slots[idx].data = malloc(BLOCK_SIZE);
                if (!s->slots[idx].data)
                {
                    LeaveCriticalSection(&s->cs);
                    if (pcbRead) *pcbRead = done;
                    return done ? S_OK : E_OUTOFMEMORY;
                }
            }
            s->slots[idx].state = SLOT_LOADING;
            s->slots[idx].block_idx = blk;
            s->slots[idx].valid_len = 0;
            BYTE *slot_buf = s->slots[idx].data;
            WakeAllConditionVariable(&s->cv);  /* kick prefetcher for blk+1 immediately! */
            LeaveCriticalSection(&s->cs);

            /* sync_conn is shared: serialize the fetches of concurrent readers. */
            EnterCriticalSection(&s->sync_cs);
            DWORD got = 0;
            BOOL ok = sync_fetch_block(s, blk, slot_buf, &got);
            LeaveCriticalSection(&s->sync_cs);

            EnterCriticalSection(&s->cs);
            if (!ok || s->closing)
            {
                s->slots[idx].state = SLOT_EMPTY;
                s->slots[idx].valid_len = 0;
                WakeAllConditionVariable(&s->cv);
                LeaveCriticalSection(&s->cs);
                if (pcbRead) *pcbRead = done;
                return done ? S_OK : E_FAIL;
            }
            s->slots[idx].valid_len = got;
            s->slots[idx].last_used = ++s->use_tick;
            s->slots[idx].state = SLOT_READY;
            WakeAllConditionVariable(&s->cv);
        }
        else
        {
            /* Cache hit! Wake prefetcher so it tops up ahead of us. */
            s->slots[idx].last_used = ++s->use_tick;
            WakeAllConditionVariable(&s->cv);
        }

        if (off >= s->slots[idx].valid_len)
        {
            LeaveCriticalSection(&s->cs);
            if (pcbRead) *pcbRead = done;
            return done ? S_OK : E_FAIL;
        }

        DWORD avail = s->slots[idx].valid_len - off;
        ULONG want = cb - done;
        DWORD take = avail < want ? avail : (DWORD)want;
        memcpy(dst + done, s->slots[idx].data + off, take);
        done += take;
        s->pos += take;
    }
    LeaveCriticalSection(&s->cs);

    if (pcbRead) *pcbRead = done;
    return (done < cb) ? S_FALSE : S_OK;
}

static HRESULT WINAPI hs_Write(IStream *iface, const void *pv, ULONG cb, ULONG *pcbWritten)
{
    return STG_E_ACCESSDENIED;
}

static HRESULT WINAPI hs_Seek(IStream *iface, LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER *plibNewPosition)
{
    struct http_stream *s = impl_hs(iface);
    LONGLONG base = 0, target;

    EnterCriticalSection(&s->cs);
    switch (dwOrigin)
    {
    case STREAM_SEEK_SET: base = 0; break;
    case STREAM_SEEK_CUR: base = (LONGLONG)s->pos; break;
    case STREAM_SEEK_END: base = (LONGLONG)s->total_size; break;
    default:
        LeaveCriticalSection(&s->cs);
        return STG_E_INVALIDFUNCTION;
    }
    target = base + dlibMove.QuadPart;
    if (target < 0)
    {
        LeaveCriticalSection(&s->cs);
        return STG_E_INVALIDFUNCTION;
    }
    s->pos = (ULONGLONG)target;
    if (plibNewPosition) plibNewPosition->QuadPart = s->pos;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT WINAPI hs_SetSize(IStream *iface, ULARGE_INTEGER libNewSize) { return STG_E_ACCESSDENIED; }
static HRESULT WINAPI hs_CopyTo(IStream *iface, IStream *pstm, ULARGE_INTEGER cb, ULARGE_INTEGER *pcbRead, ULARGE_INTEGER *pcbWritten) { return E_NOTIMPL; }
static HRESULT WINAPI hs_Commit(IStream *iface, DWORD grfCommitFlags) { return S_OK; }
static HRESULT WINAPI hs_Revert(IStream *iface) { return E_NOTIMPL; }
static HRESULT WINAPI hs_LockRegion(IStream *iface, ULARGE_INTEGER libOffset, ULARGE_INTEGER cb, DWORD dwLockType) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI hs_UnlockRegion(IStream *iface, ULARGE_INTEGER libOffset, ULARGE_INTEGER cb, DWORD dwLockType) { return STG_E_INVALIDFUNCTION; }

static HRESULT WINAPI hs_Stat(IStream *iface, STATSTG *pstatstg, DWORD grfStatFlag)
{
    struct http_stream *s = impl_hs(iface);
    if (!pstatstg) return STG_E_INVALIDPOINTER;
    ZeroMemory(pstatstg, sizeof(*pstatstg));
    pstatstg->type = STGTY_STREAM;
    pstatstg->cbSize.QuadPart = s->total_size;
    pstatstg->grfMode = STGM_READ;
    if (!(grfStatFlag & STATFLAG_NONAME))
    {
        const WCHAR *name = L"stream.mp4";
        size_t bytes = (wcslen(name) + 1) * sizeof(WCHAR);
        pstatstg->pwcsName = CoTaskMemAlloc(bytes);
        if (pstatstg->pwcsName) memcpy(pstatstg->pwcsName, name, bytes);
    }
    return S_OK;
}

static HRESULT WINAPI hs_Clone(IStream *iface, IStream **ppstm) { return E_NOTIMPL; }

static const IStreamVtbl hs_vtbl =
{
    hs_QueryInterface, hs_AddRef, hs_Release,
    hs_Read, hs_Write, hs_Seek, hs_SetSize, hs_CopyTo,
    hs_Commit, hs_Revert, hs_LockRegion, hs_UnlockRegion,
    hs_Stat, hs_Clone
};

/* Probes `url` for HTTP 206 Range support.
 * Returns S_OK with *out_stream populated on success, or S_FALSE to fall back to the helper. */
HRESULT RebornTryOpenHttpRangeStream(const WCHAR *url, IMFByteStream **out_stream, WCHAR *content_type_out, DWORD ct_len)
{
    URL_COMPONENTS uc;
    WCHAR host[256], path[2048], extra[1024];
    HINTERNET session = NULL, conn = NULL, req = NULL;
    DWORD status = 0, sz;
    WCHAR cr_hdr[128] = {0}, ct_hdr[128] = {0};
    ULONGLONG total = 0;

    if (out_stream) *out_stream = NULL;
    if (!url || !out_stream) return S_FALSE;
    if (looks_like_hls_url(url)) return S_FALSE;

    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = ARRAYSIZE(extra);
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) return S_FALSE;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return S_FALSE;
    if (uc.dwExtraInfoLength > 0)
    {
        /* A query string (signed URLs carry one) must survive whole: if it does not
           fit, fall through rather than probe a different URL than the game asked for. */
        if (wcslen(path) + uc.dwExtraInfoLength + 1 >= ARRAYSIZE(path)) return S_FALSE;
        wcscat(path, extra);
    }

    session = WinHttpOpen(L"rebornmf-stream", WINHTTP_ACCESS_TYPE_NO_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return S_FALSE;
    conn = WinHttpConnect(session, host, uc.nPort, 0);
    if (!conn) { WinHttpCloseHandle(session); return S_FALSE; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    req = WinHttpOpenRequest(conn, L"GET", path, NULL, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return S_FALSE; }

    WinHttpSetTimeouts(req, PROBE_TIMEOUT, PROBE_TIMEOUT, PROBE_TIMEOUT, PROBE_TIMEOUT);
    /* Wine limits the wait for the reply's headers to 21 s on its own and
       WinHttpSetTimeouts does not cover it (see rebornmf.c): set it explicitly so a
       stalled server cannot erode the TV's open budget before the helper fallback. */
    DWORD probe_wait = PROBE_TIMEOUT;
    WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &probe_wait, sizeof(probe_wait));
    if (!WinHttpAddRequestHeaders(req, L"Range: bytes=0-0\r\n", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD) ||
        !WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, NULL))
    {
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return S_FALSE;
    }

    sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    sz = sizeof(cr_hdr);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                        cr_hdr, &sz, WINHTTP_NO_HEADER_INDEX);
    sz = sizeof(ct_hdr);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                        ct_hdr, &sz, WINHTTP_NO_HEADER_INDEX);
    WinHttpCloseHandle(req);

    if (status != 206 || !parse_content_range(cr_hdr, &total) || is_playlist_mime(ct_hdr))
    {
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return S_FALSE;
    }

    struct http_stream *s = calloc(1, sizeof(*s));
    if (!s) { WinHttpCloseHandle(conn); WinHttpCloseHandle(session); return E_OUTOFMEMORY; }
    s->IStream_iface.lpVtbl = (IStreamVtbl *)&hs_vtbl;
    s->ref = 1;
    s->users = 1;  /* the COM side; the prefetch thread adds its share when it starts */
    InitializeCriticalSection(&s->cs);
    InitializeCriticalSection(&s->sync_cs);
    InitializeConditionVariable(&s->cv);
    s->session = session;
    s->sync_conn = conn;
    s->host = _wcsdup(host);
    s->path = _wcsdup(path);
    if (!s->host || !s->path) { put_user(s); return E_OUTOFMEMORY; }
    s->port = uc.nPort;
    s->is_https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    s->total_size = total;
    s->total_blocks = (total + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (ct_hdr[0] && _wcsnicmp(ct_hdr, L"application/octet-stream", 24) != 0)
    {
        WCHAR *semi = wcschr(ct_hdr, L';');
        if (semi) *semi = 0;
        wcsncpy(s->content_type, ct_hdr, ARRAYSIZE(s->content_type) - 1);
    }
    else
    {
        wcscpy(s->content_type, L"video/mp4");
    }

    typedef HRESULT (WINAPI *MFCreateMFByteStreamOnStream_fn)(IStream *, IMFByteStream **);
    HMODULE mfplat = GetModuleHandleW(L"mfplat.dll");
    if (!mfplat) mfplat = LoadLibraryW(L"mfplat.dll");
    MFCreateMFByteStreamOnStream_fn create_bs = mfplat
        ? (MFCreateMFByteStreamOnStream_fn)GetProcAddress(mfplat, "MFCreateMFByteStreamOnStream")
        : NULL;
    if (!create_bs)
    {
        put_user(s);  /* no thread yet: dropping the COM owner frees everything */
        return S_FALSE;
    }

    HRESULT hr = create_bs(&s->IStream_iface, out_stream);
    if (FAILED(hr))
    {
        put_user(s);  /* no thread yet */
        return S_FALSE;
    }

    /* The prefetch thread starts only once the stream exists: it is the second owner.
       Its share is added before CreateThread, so a Release racing the start cannot
       free the stream out from under the new thread. The handle is closed right away:
       nothing waits on the thread any more. */
    InterlockedIncrement(&s->users);
    HANDLE th = CreateThread(NULL, 0, prefetch_thread_fn, s, 0, NULL);
    if (th) CloseHandle(th);
    else InterlockedDecrement(&s->users);

    IMFAttributes *attrs = NULL;
    if (SUCCEEDED(IMFByteStream_QueryInterface(*out_stream, &IID_IMFAttributes, (void **)&attrs)))
    {
        IMFAttributes_SetString(attrs, &MF_BYTESTREAM_CONTENT_TYPE, s->content_type);
        IMFAttributes_Release(attrs);
    }
    if (content_type_out && ct_len)
    {
        wcsncpy(content_type_out, s->content_type, ct_len - 1);
        content_type_out[ct_len - 1] = 0;
    }

    log_msg("httpstream: direct HTTP Range stream + prefetch (%.1f MB, %ls, 0 B on disk)",
            (double)total / (1024.0 * 1024.0), s->content_type);
    IStream_Release(&s->IStream_iface);  /* MFCreateMFByteStreamOnStream holds a ref */
    return S_OK;
}
