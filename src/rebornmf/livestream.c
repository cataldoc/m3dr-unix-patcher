/*
 * livestream.c - plays a live stream (Twitch, YouTube live) while the TV
 * helper records it, or a long video while the helper downloads it.
 *
 * The helper records a live HLS stream into a growing fragmented MP4 file
 * (ffmpeg, no re-encoding) and answers "LIVE <id> <path>". A video that isn't
 * live it downloads the same way from the start, as fast as it can, and
 * answers "GROW <id> <seconds> <path>": the game gives up on a TV after 45
 * seconds, and a long video takes longer than that to download whole. This
 * byte stream lets Wine's media source read that file while it grows:
 *
 * - Wine's media source wants a seekable stream whose length is known when it
 *   opens, so the stream claims 1 TB. A read beyond what's recorded waits
 *   for the recording to catch up. Reads in the last GB (demuxers looking
 *   for an index at the end of a file) find nothing.
 * - The helper keeps recording while a "hold" connection is open
 *   (GET /hold?id=...). Closing the stream closes the connection, and the
 *   helper then stops ffmpeg and deletes the file. The helper sends "end"
 *   when the stream itself ended; the reads then stop at the recording's end.
 *   During a Twitch ad break (the helper leaves the ads out) nothing new is
 *   recorded, and the helper sends "wait" every few seconds instead, so the
 *   reads keep waiting rather than taking the pause for the stream's end.
 *   A TV started during a Twitch ad records the ad as it is (it has its own
 *   picture size, and Wine's player stops where the size changes); once the
 *   stream is on, the helper sends "restart", and the TV's player opens the
 *   link again (RebornLiveRestartWanted, from d3dbridge.c's frame hook).
 *   Closing doesn't wait for the helper: the hold thread ends on its own
 *   once the helper has stopped and closes the connection.
 *
 * A live stream's media source is marked live (RebornLiveSourceMark), so the
 * media engine sees a stream without a known duration. A video's file says how
 * long the video is (the helper writes that into its header), so it seeks like
 * any video; a seek past what's downloaded waits for the download.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <stdio.h>
#include "rebornmf.h"

#define LIVE_LENGTH (1ULL << 40)  /* what the stream claims: 1 TB */
#define LIVE_TAIL   (1ULL << 30)  /* reads this close to the end find nothing */
#define STALL_MS    20000         /* no new data for this long: the stream ended */

struct live
{
    IMFByteStream IMFByteStream_iface;
    LONG ref;
    LONG users;             /* the COM side and the hold thread: the last one frees */
    CRITICAL_SECTION cs;
    HANDLE file;
    QWORD pos;
    HANDLE stop;            /* set by Close: waiting reads give up */
    HANDLE hold_thread;
    SOCKET sock;
    volatile LONG ended;    /* the recording won't grow any more */
    volatile LONG waits;    /* "wait"s from the helper (a Twitch ad break) */
    const char *kind;       /* "live", or "video" for a download, for the log */
    volatile LONG closed;
    char id[40];
    WCHAR *url;             /* the TV's link, for "restart" */
    QWORD most;             /* furthest byte read, for the log */
};

static struct live *impl(IMFByteStream *iface) { return CONTAINING_RECORD(iface, struct live, IMFByteStream_iface); }

/* ---------- hold connection ---------- */

static void put_user(struct live *s)
{
    if (InterlockedDecrement(&s->users)) return;
    if (s->sock != INVALID_SOCKET) closesocket(s->sock);
    CloseHandle(s->stop);
    DeleteCriticalSection(&s->cs);
    free(s->url);
    free(s);
}

/* ---------- restarts ---------- */

#define MAX_RESTARTS 8
#define RESTART_MS   30000          /* a restart nobody picked up is dropped after this */
static struct { WCHAR *url; char id[40]; DWORD at; } restarts[MAX_RESTARTS];
static SRWLOCK restarts_lock = SRWLOCK_INIT;
static volatile LONG restarts_pending;

static void want_restart(const WCHAR *url, const char *id)
{
    int slot = 0;

    AcquireSRWLockExclusive(&restarts_lock);
    for (int i = 0; i < MAX_RESTARTS; i++)
    {
        if (!restarts[i].url) { slot = i; break; }
        if (restarts[i].at - restarts[slot].at > 0x80000000u) slot = i;  /* else the oldest */
    }
    if (!restarts[slot].url) InterlockedIncrement(&restarts_pending);
    free(restarts[slot].url);
    restarts[slot].url = _wcsdup(url);
    lstrcpynA(restarts[slot].id, id, sizeof(restarts[slot].id));
    restarts[slot].at = GetTickCount();
    if (!restarts[slot].url) InterlockedDecrement(&restarts_pending);
    ReleaseSRWLockExclusive(&restarts_lock);
}

/* A recording that closed (its TV opened another one) needs no restart. */
static void drop_restart(const char *id)
{
    if (restarts_pending <= 0) return;
    AcquireSRWLockExclusive(&restarts_lock);
    for (int i = 0; i < MAX_RESTARTS; i++)
        if (restarts[i].url && !strcmp(restarts[i].id, id))
        {
            free(restarts[i].url);
            restarts[i].url = NULL;
            InterlockedDecrement(&restarts_pending);
        }
    ReleaseSRWLockExclusive(&restarts_lock);
}

/* Cheap check for the frame hook: is any TV waiting to be restarted? */
BOOL RebornLiveRestartPending(void)
{
    return restarts_pending > 0;
}

/* True (once) if the helper asked the TV playing URL to open it again. */
BOOL RebornLiveRestartWanted(const WCHAR *url)
{
    BOOL found = FALSE;
    DWORD now = GetTickCount();

    if (!url || restarts_pending <= 0) return FALSE;
    AcquireSRWLockExclusive(&restarts_lock);
    for (int i = 0; i < MAX_RESTARTS; i++)
    {
        if (!restarts[i].url) continue;
        if (now - restarts[i].at > RESTART_MS || (!found && !wcscmp(restarts[i].url, url)))
        {
            if (now - restarts[i].at <= RESTART_MS) found = TRUE;
            free(restarts[i].url);
            restarts[i].url = NULL;
            InterlockedDecrement(&restarts_pending);
        }
    }
    ReleaseSRWLockExclusive(&restarts_lock);
    return found;
}

static DWORD WINAPI hold_thread(void *arg)
{
    struct live *s = arg;
    char buf[256];
    int got;

    while ((got = recv(s->sock, buf, sizeof(buf) - 1, 0)) > 0)
    {
        buf[got] = 0;
        if (strstr(buf, "wait")) InterlockedIncrement(&s->waits);
        if (strstr(buf, "restart") && s->url)
        {
            log_msg("%s %s: the stream is on after a Twitch ad, restarting the TV", s->kind, s->id);
            want_restart(s->url, s->id);
        }
        if (strstr(buf, "end") && !InterlockedExchange(&s->ended, 1))
            log_msg("%s %s: %s", s->kind, s->id, strcmp(s->kind, "live") ? "downloaded" : "the stream ended");
    }
    if (!s->closed && !InterlockedExchange(&s->ended, 1))
        log_msg("%s %s: the helper stopped recording", s->kind, s->id);
    put_user(s);
    return 0;
}

static SOCKET hold_connect(const char *id, int port)
{
    struct sockaddr_in addr = { 0 };
    char req[128];
    SOCKET sock;
    WSADATA wsa;

    WSAStartup(MAKEWORD(2, 2), &wsa);
    if ((sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET) return sock;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    snprintf(req, sizeof(req), "GET /hold?id=%s HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n", id);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) || send(sock, req, strlen(req), 0) != (int)strlen(req))
    {
        closesocket(sock);
        return INVALID_SOCKET;
    }
    return sock;
}

static void stop_holding(struct live *s)
{
    if (InterlockedExchange(&s->closed, 1)) return;
    drop_restart(s->id);
    SetEvent(s->stop);
    if (s->sock != INVALID_SOCKET) shutdown(s->sock, SD_BOTH);  /* the helper stops recording */
}

/* ---------- reading ---------- */

static HRESULT read_at(struct live *s, BYTE *buf, ULONG len, QWORD pos, ULONG *read)
{
    LARGE_INTEGER size;
    LONGLONG last = -1;
    LONG waits = s->waits;
    DWORD changed = GetTickCount();

    *read = 0;
    if (pos >= LIVE_LENGTH - LIVE_TAIL) return S_OK;
    for (;;)
    {
        if (!GetFileSizeEx(s->file, &size)) return HRESULT_FROM_WIN32(GetLastError());
        if (size.QuadPart != last || s->waits != waits) { last = size.QuadPart; waits = s->waits; changed = GetTickCount(); }
        else if (!s->ended && GetTickCount() - changed > STALL_MS && !InterlockedExchange(&s->ended, 1))
            log_msg("%s %s: no new data for %u s, treating it as ended", s->kind, s->id, STALL_MS / 1000);
        if ((QWORD)size.QuadPart >= pos + len || s->ended || s->closed) break;
        WaitForSingleObject(s->stop, 50);
    }
    if ((QWORD)size.QuadPart > pos)
    {
        OVERLAPPED ov = { 0 };
        DWORD want = (DWORD)min((QWORD)len, (QWORD)size.QuadPart - pos), got = 0;

        ov.Offset = (DWORD)pos;
        ov.OffsetHigh = (DWORD)(pos >> 32);
        if (!ReadFile(s->file, buf, want, &got, &ov)) return HRESULT_FROM_WIN32(GetLastError());
        *read = got;
        if (pos + got > s->most) s->most = pos + got;
    }
    return S_OK;
}

/* ---------- IMFByteStream ---------- */

static HRESULT WINAPI live_QueryInterface(IMFByteStream *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFByteStream))
    {
        *out = iface;
        IMFByteStream_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI live_AddRef(IMFByteStream *iface) { return InterlockedIncrement(&impl(iface)->ref); }

static ULONG WINAPI live_Release(IMFByteStream *iface)
{
    struct live *s = impl(iface);
    ULONG ref = InterlockedDecrement(&s->ref);

    if (!ref)
    {
        stop_holding(s);
        if (s->hold_thread) CloseHandle(s->hold_thread);
        log_msg("%s %s: closed after %.1f MB", s->kind, s->id, s->most / 1e6);
        CloseHandle(s->file);
        put_user(s);
    }
    return ref;
}

static HRESULT WINAPI live_GetCapabilities(IMFByteStream *iface, DWORD *caps)
{
    *caps = MFBYTESTREAM_IS_READABLE | MFBYTESTREAM_IS_SEEKABLE;
    return S_OK;
}

static HRESULT WINAPI live_GetLength(IMFByteStream *iface, QWORD *length)
{
    *length = LIVE_LENGTH;
    return S_OK;
}

static HRESULT WINAPI live_SetLength(IMFByteStream *iface, QWORD length) { return E_NOTIMPL; }

static HRESULT WINAPI live_GetCurrentPosition(IMFByteStream *iface, QWORD *pos)
{
    struct live *s = impl(iface);
    EnterCriticalSection(&s->cs);
    *pos = s->pos;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT WINAPI live_SetCurrentPosition(IMFByteStream *iface, QWORD pos)
{
    struct live *s = impl(iface);
    if (pos > LIVE_LENGTH) return E_INVALIDARG;
    EnterCriticalSection(&s->cs);
    s->pos = pos;
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT WINAPI live_IsEndOfStream(IMFByteStream *iface, BOOL *eos)
{
    struct live *s = impl(iface);
    LARGE_INTEGER size;

    EnterCriticalSection(&s->cs);
    *eos = s->pos >= LIVE_LENGTH || ((s->ended || s->closed) && GetFileSizeEx(s->file, &size) &&
                                     s->pos >= (QWORD)size.QuadPart);
    LeaveCriticalSection(&s->cs);
    return S_OK;
}

static HRESULT WINAPI live_Read(IMFByteStream *iface, BYTE *buf, ULONG len, ULONG *read)
{
    struct live *s = impl(iface);
    HRESULT hr;
    QWORD pos;

    EnterCriticalSection(&s->cs);
    pos = s->pos;
    LeaveCriticalSection(&s->cs);
    /* Waits without the lock: Close must be able to stop the wait. */
    if (SUCCEEDED(hr = read_at(s, buf, len, pos, read)))
    {
        EnterCriticalSection(&s->cs);
        s->pos = pos + *read;
        LeaveCriticalSection(&s->cs);
    }
    return hr;
}

/* BeginRead/EndRead: the read happens at once; the result carries the count. */
struct read_result { IUnknown IUnknown_iface; LONG ref; ULONG read; };

static HRESULT WINAPI rr_QueryInterface(IUnknown *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown)) { *out = iface; IUnknown_AddRef(iface); return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI rr_AddRef(IUnknown *iface)
{
    return InterlockedIncrement(&CONTAINING_RECORD(iface, struct read_result, IUnknown_iface)->ref);
}
static ULONG WINAPI rr_Release(IUnknown *iface)
{
    struct read_result *r = CONTAINING_RECORD(iface, struct read_result, IUnknown_iface);
    ULONG ref = InterlockedDecrement(&r->ref);
    if (!ref) free(r);
    return ref;
}
static const IUnknownVtbl rr_vtbl = { rr_QueryInterface, rr_AddRef, rr_Release };

static HRESULT WINAPI live_BeginRead(IMFByteStream *iface, BYTE *buf, ULONG len, IMFAsyncCallback *callback,
                                     IUnknown *state)
{
    struct read_result *r;
    IMFAsyncResult *result;
    HRESULT hr;

    if (!(r = calloc(1, sizeof(*r)))) return E_OUTOFMEMORY;
    r->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&rr_vtbl;
    r->ref = 1;
    hr = MFCreateAsyncResult(&r->IUnknown_iface, callback, state, &result);
    IUnknown_Release(&r->IUnknown_iface);
    if (FAILED(hr)) return hr;
    IMFAsyncResult_SetStatus(result, live_Read(iface, buf, len, &r->read));
    hr = MFInvokeCallback(result);
    IMFAsyncResult_Release(result);
    return hr;
}

static HRESULT WINAPI live_EndRead(IMFByteStream *iface, IMFAsyncResult *result, ULONG *read)
{
    IUnknown *unk;
    HRESULT hr;

    *read = 0;
    if (FAILED(hr = IMFAsyncResult_GetObject(result, &unk))) return hr;
    *read = CONTAINING_RECORD(unk, struct read_result, IUnknown_iface)->read;
    IUnknown_Release(unk);
    return IMFAsyncResult_GetStatus(result);
}

static HRESULT WINAPI live_Write(IMFByteStream *iface, const BYTE *buf, ULONG len, ULONG *written)
{
    return E_ACCESSDENIED;
}
static HRESULT WINAPI live_BeginWrite(IMFByteStream *iface, const BYTE *buf, ULONG len,
                                      IMFAsyncCallback *callback, IUnknown *state)
{
    return E_ACCESSDENIED;
}
static HRESULT WINAPI live_EndWrite(IMFByteStream *iface, IMFAsyncResult *result, ULONG *written)
{
    return E_ACCESSDENIED;
}

static HRESULT WINAPI live_Seek(IMFByteStream *iface, MFBYTESTREAM_SEEK_ORIGIN origin, LONGLONG offset,
                                DWORD flags, QWORD *current)
{
    struct live *s = impl(iface);
    LONGLONG pos;

    EnterCriticalSection(&s->cs);
    pos = origin == msoCurrent ? (LONGLONG)s->pos + offset : offset;
    if (pos >= 0 && (QWORD)pos <= LIVE_LENGTH) s->pos = pos;
    if (current) *current = s->pos;
    LeaveCriticalSection(&s->cs);
    return pos >= 0 && (QWORD)pos <= LIVE_LENGTH ? S_OK : E_INVALIDARG;
}

static HRESULT WINAPI live_Flush(IMFByteStream *iface) { return S_OK; }

static HRESULT WINAPI live_Close(IMFByteStream *iface)
{
    stop_holding(impl(iface));
    return S_OK;
}

static const IMFByteStreamVtbl live_vtbl =
{
    live_QueryInterface, live_AddRef, live_Release,
    live_GetCapabilities, live_GetLength, live_SetLength,
    live_GetCurrentPosition, live_SetCurrentPosition, live_IsEndOfStream,
    live_Read, live_BeginRead, live_EndRead,
    live_Write, live_BeginWrite, live_EndWrite,
    live_Seek, live_Flush, live_Close,
};

/* ---------- live media source ---------- */

/* Wine's MP4 source reports the duration of what was recorded when it opened
   (a few seconds), and the media engine then caps the play time and seeking
   to that. The source should report what a live stream reports on Windows:
   no duration (the media engine then says "infinite"), live, not seekable.
   A wrapper object doesn't work: Wine's media session finds a stream's
   source through the stream, which knows only Wine's object. So the live
   source keeps its identity and gets a copy of its method table with these
   two methods changed. */
static const IMFMediaSourceVtbl *wine_source_vtbl;
static IMFMediaSourceVtbl live_source_vtbl;

/* Which recording each live source reads, so that Shutdown can wake a read
   that waits for new data: Wine's Shutdown waits for that read to return. */
#define MAX_LIVE 32
static struct { IMFMediaSource *source; IMFByteStream *stream; } live_sources[MAX_LIVE];
static SRWLOCK live_sources_lock = SRWLOCK_INIT;

static HRESULT WINAPI ls_GetCharacteristics(IMFMediaSource *iface, DWORD *flags)
{
    HRESULT hr = wine_source_vtbl->GetCharacteristics(iface, flags);
    if (SUCCEEDED(hr)) *flags = (*flags & ~(MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_HAS_SLOW_SEEK)) | MFMEDIASOURCE_IS_LIVE;
    return hr;
}

static HRESULT WINAPI ls_CreatePresentationDescriptor(IMFMediaSource *iface, IMFPresentationDescriptor **pd)
{
    HRESULT hr = wine_source_vtbl->CreatePresentationDescriptor(iface, pd);
    if (SUCCEEDED(hr)) IMFPresentationDescriptor_DeleteItem(*pd, &MF_PD_DURATION);
    return hr;
}

static HRESULT WINAPI ls_Shutdown(IMFMediaSource *iface)
{
    IMFByteStream *stream = NULL;
    HRESULT hr;

    AcquireSRWLockExclusive(&live_sources_lock);
    for (int i = 0; i < MAX_LIVE; i++)
        if (live_sources[i].source == iface)
        {
            stream = live_sources[i].stream;
            live_sources[i].source = NULL;
            live_sources[i].stream = NULL;
            break;
        }
    ReleaseSRWLockExclusive(&live_sources_lock);
    if (stream) IMFByteStream_Close(stream);  /* a waiting read returns at once */
    hr = wine_source_vtbl->Shutdown(iface);
    if (stream) IMFByteStream_Release(stream);
    return hr;
}

/* Makes SOURCE (Wine's source for live recording STREAM) report itself as live. */
BOOL RebornLiveSourceMark(IMFMediaSource *source, IMFByteStream *stream)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;

    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending)
    {
        wine_source_vtbl = source->lpVtbl;
        live_source_vtbl = *source->lpVtbl;
        live_source_vtbl.GetCharacteristics = ls_GetCharacteristics;
        live_source_vtbl.CreatePresentationDescriptor = ls_CreatePresentationDescriptor;
        live_source_vtbl.Shutdown = ls_Shutdown;
        InitOnceComplete(&once, 0, NULL);
    }
    if (source->lpVtbl != wine_source_vtbl) return FALSE;  /* not the kind of source seen first */
    AcquireSRWLockExclusive(&live_sources_lock);
    for (int i = 0; i < MAX_LIVE; i++)
        if (!live_sources[i].source)
        {
            live_sources[i].source = source;
            live_sources[i].stream = stream;
            IMFByteStream_AddRef(stream);
            break;
        }
    ReleaseSRWLockExclusive(&live_sources_lock);
    source->lpVtbl = &live_source_vtbl;
    return TRUE;
}

/* Opens the helper's recording PATH of live stream ID (helper on PORT). */
HRESULT RebornLiveStreamCreate(const WCHAR *path, const char *id, int port, BOOL video, const WCHAR *url,
                               IMFByteStream **out)
{
    struct live *s;

    *out = NULL;
    if (!(s = calloc(1, sizeof(*s)))) return E_OUTOFMEMORY;
    s->IMFByteStream_iface.lpVtbl = (IMFByteStreamVtbl *)&live_vtbl;
    s->ref = 1;
    s->users = 1;
    s->sock = INVALID_SOCKET;
    lstrcpynA(s->id, id, sizeof(s->id));
    s->kind = video ? "video" : "live";
    s->url = url ? _wcsdup(url) : NULL;
    InitializeCriticalSection(&s->cs);
    s->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (s->file == INVALID_HANDLE_VALUE)
    {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(s->stop);
        DeleteCriticalSection(&s->cs);
        free(s->url);
        free(s);
        return hr;
    }
    /* Without the hold connection the helper stops the recording soon, so a
       failure here ends the stream early instead of failing the TV. */
    if ((s->sock = hold_connect(id, port)) == INVALID_SOCKET)
        log_msg("%s %s: could not reach the helper (error %d)", s->kind, id, WSAGetLastError());
    else
    {
        s->users++;
        if (!(s->hold_thread = CreateThread(NULL, 0, hold_thread, s, 0, NULL)))
        {
            s->users--;
            log_msg("%s %s: could not start the hold thread (error %lu)", s->kind, id, GetLastError());
        }
    }
    log_msg("%s %s: playing the %s while it grows", s->kind, id, video ? "download" : "recording");
    *out = &s->IMFByteStream_iface;
    return S_OK;
}
