/*
 * rebornmf.dll - MediaFoundation http:/https: scheme handler for Wine 8.3.
 *
 * Wine 8.3 has no http scheme handler (MFCreateUrlmonSchemePlugin is a stub),
 * so AVPro's MediaFoundation backend can't open Match3D Reborn TV streams.
 * This handler sends each URL to reborn_tv_helper.py on 127.0.0.1:47851,
 * which downloads it with ffmpeg into an MP4 file and returns the file's
 * Windows path. The file is then opened the normal way (file byte stream +
 * Wine's GStreamer media source).
 *
 * If the helper isn't running, the handler starts it with the command stored
 * in HKCU\Software\Match3DRebornTV\HelperCommand (a Linux command line; Wine
 * runs Linux executables given as Z:\ paths).
 *
 * The Reborn runtime (Match3D.Native.dll) makes every TV use AVPro's WinRT
 * backend, which can't work in Wine. The DLL is also registered as the first
 * file: scheme handler, so the game loads it when the login video plays. In the
 * game process it then patches the runtime's two "videoApi = WinRT" writes to
 * "videoApi = MediaFoundation" in memory (nothing on disk changes) and hands
 * the file: request on to Wine's own file handler.
 *
 * Log: %TEMP%\rebornmf.log
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <wctype.h>
#include "rebornmf.h"

#define HELPER_PORT 47851  /* REBORN_TV_HELPER_PORT overrides it, as for the helper (tests) */
/* How long to wait for the helper to prepare a video: longer than its own
   30-minute limit per download (JOB_TIMEOUT_S in tv/reborn_tv_helper.py). */
#define HELPER_WAIT_MS (35 * 60 * 1000)

/* {5b1f2c3e-8d4a-4e6b-9c71-2a6f0e3d8b41} */
DEFINE_GUID(CLSID_RebornHttpSchemeHandler, 0x5b1f2c3e, 0x8d4a, 0x4e6b, 0x9c, 0x71, 0x2a, 0x6f, 0x0e, 0x3d, 0x8b, 0x41);
/* {268a16b7-6ca9-45d5-8890-0eb164de5562}: the http:/https: CLSID from now on. MF tries a
   scheme's handlers in name order, and Wine 9+ registers its own http handler
   {44cb442b-...}, which can't play HLS; this one sorts before it. */
DEFINE_GUID(CLSID_RebornHttpSchemeHandler2, 0x268a16b7, 0x6ca9, 0x45d5, 0x88, 0x90, 0x0e, 0xb1, 0x64, 0xde, 0x55, 0x62);
DEFINE_GUID(IID_IMFSchemeHandler_, 0x6d4c7b74, 0x52a0, 0x4bb7, 0xb0, 0xdb, 0x55, 0xf2, 0x9f, 0x47, 0xa6, 0x68);
/* {1c6f0a8e-3b52-4d7e-a9f4-7e2d5c1b6a93}: registered first under file: */
DEFINE_GUID(CLSID_RebornFileSchemeHook, 0x1c6f0a8e, 0x3b52, 0x4d7e, 0xa9, 0xf4, 0x7e, 0x2d, 0x5c, 0x1b, 0x6a, 0x93);
/* Wine's own file: scheme handler (mf.dll) */
DEFINE_GUID(CLSID_WineFileSchemeHandler, 0x477ec299, 0x1421, 0x4bdd, 0x97, 0x1f, 0x7c, 0xcb, 0x93, 0x3f, 0x21, 0xad);
/* Private interface id used to recognise our own operation objects. */
DEFINE_GUID(IID_RebornOp, 0x9a3e61d2, 0x4c0b, 0x4f7e, 0x8e, 0x15, 0x63, 0x2d, 0x9b, 0x71, 0x0c, 0x5a);

/* ---------- logging ---------- */

static CRITICAL_SECTION log_cs;

void log_msg(const char *fmt, ...)
{
    char buf[1024], path[MAX_PATH];
    va_list ap;
    SYSTEMTIME t;
    FILE *f;
    int n;

    GetLocalTime(&t);
    n = snprintf(buf, sizeof(buf), "%02u:%02u:%02u rebornmf: ", t.wHour, t.wMinute, t.wSecond);
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
    if (!GetTempPathA(sizeof(path) - 16, path)) return;
    strcat(path, "rebornmf.log");
    EnterCriticalSection(&log_cs);
    if ((f = fopen(path, "a"))) { fprintf(f, "%s\n", buf); fclose(f); }
    LeaveCriticalSection(&log_cs);
}

/* Hide the capability token (long hex path component) in logs. */
static void redact(const WCHAR *url, char *out, size_t size)
{
    size_t o = 0;
    for (const WCHAR *p = url; *p && o + 8 < size;)
    {
        if (*p == '/')
        {
            const WCHAR *q = p + 1;
            while (iswxdigit(*q)) q++;
            if (q - p - 1 >= 24) { memcpy(out + o, "/<id>", 5); o += 5; p = q; continue; }
        }
        out[o++] = *p < 0x80 ? (char)*p : '?';
        p++;
    }
    out[o] = 0;
}

/* ---------- helper communication ---------- */

static int helper_port(void)
{
    char value[16];
    int port;

    if (GetEnvironmentVariableA("REBORN_TV_HELPER_PORT", value, sizeof(value)) && (port = atoi(value)) > 0 &&
        port < 65536)
        return port;
    return HELPER_PORT;
}

static void start_helper(void)
{
    static LONG last_start;  /* tick count of the last attempt, 0 = never */
    LONG now = (LONG)GetTickCount() | 1, prev = last_start;
    WCHAR cmd[2048];
    DWORD size = sizeof(cmd) - sizeof(WCHAR), type;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE nul;
    HKEY key;

    /* At most one attempt per 30 s (several TV opens arrive at once). */
    if (prev && (DWORD)(now - prev) < 30000) return;
    if (InterlockedCompareExchange(&last_start, now, prev) != prev) return;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Match3DRebornTV", 0, KEY_READ, &key)) return;
    if (!RegQueryValueExW(key, L"HelperCommand", NULL, &type, (BYTE *)cmd, &size) && type == REG_SZ)
    {
        cmd[size / sizeof(WCHAR)] = 0;
        /* Don't hand the game's stdout/stderr to the helper. */
        nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_EXISTING, 0, NULL);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = si.hStdOutput = si.hStdError = nul;
        if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, DETACHED_PROCESS | CREATE_NO_WINDOW,
                           NULL, NULL, &si, &pi))
        {
            log_msg("started helper");
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        else log_msg("could not start helper (error %lu)", GetLastError());
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    }
    RegCloseKey(key);
}

/* Percent-encodes a URL for use as a query value. */
static WCHAR *encode_query(const WCHAR *url)
{
    int len = WideCharToMultiByte(CP_UTF8, 0, url, -1, NULL, 0, NULL, NULL);
    char *utf8 = malloc(len);
    WCHAR *out = malloc((len * 3 + 32) * sizeof(WCHAR)), *o;
    static const char hex[] = "0123456789ABCDEF";

    WideCharToMultiByte(CP_UTF8, 0, url, -1, utf8, len, NULL, NULL);
    wcscpy(out, L"/prepare?url=");
    o = out + wcslen(out);
    for (unsigned char *p = (unsigned char *)utf8; *p; p++)
    {
        if (isalnum(*p) || strchr("-._~", *p)) *o++ = *p;
        else { *o++ = '%'; *o++ = hex[*p >> 4]; *o++ = hex[*p & 15]; }
    }
    /* This DLL can play a live stream while the helper records it, and a
       video while the helper downloads it. */
    wcscpy(o, L"&live=1&grow=1");
    free(utf8);
    return out;
}

/* Asks the helper to prepare the URL; on success returns the local file path.
   For a live stream the helper answers "LIVE <id> <path>", for a video it
   plays while it downloads "GROW <id> <seconds> <path>": then LIVE_ID gets the
   id (otherwise it's empty), and VIDEO is set for GROW. */
static HRESULT prepare(const WCHAR *url, WCHAR *path, DWORD path_len, char *live_id, size_t live_id_len,
                       BOOL *video)
{
    WCHAR *query = encode_query(url);
    HINTERNET session = NULL, conn = NULL, req = NULL;
    DWORD status = 0, size = sizeof(status), got, total = 0, wait_ms = HELPER_WAIT_MS;
    char body[4096], *file = body;
    HRESULT hr = MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
    int attempt;

    *live_id = 0;
    *video = FALSE;
    session = WinHttpOpen(L"rebornmf", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) goto done;
    conn = WinHttpConnect(session, L"127.0.0.1", helper_port(), 0);
    if (!conn) goto done;

    for (attempt = 0; attempt < 120; attempt++)  /* up to ~30 s for the helper to start */
    {
        req = WinHttpOpenRequest(conn, L"GET", query, NULL, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (!req) goto done;
        /* Downloading a long video can take minutes, and the helper answers
           only when the file is ready. WinHttpSetTimeouts doesn't cover the
           wait for the reply's headers: that is its own option, which Wine
           11 otherwise limits to 21 s. */
        WinHttpSetTimeouts(req, 5000, 5000, 30000, HELPER_WAIT_MS);
        WinHttpSetOption(req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &wait_ms, sizeof(wait_ms));
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
            break;
        WinHttpCloseHandle(req);
        req = NULL;
        if (!attempt) start_helper();
        Sleep(250);
    }
    if (!req) { log_msg("helper not reachable"); goto done; }
    if (!WinHttpReceiveResponse(req, NULL)) { log_msg("no reply from helper (error %lu)", GetLastError()); goto done; }
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    while (total < sizeof(body) - 1 && WinHttpReadData(req, body + total, sizeof(body) - 1 - total, &got) && got)
        total += got;
    body[total] = 0;
    if (status != 200) { log_msg("helper: %lu %s", status, body); goto done; }
    if (!strncmp(body, "LIVE ", 5) || !strncmp(body, "GROW ", 5))
    {
        char *id = body + 5, *end = strchr(id, ' ');
        if (!end || (size_t)(end - id) >= live_id_len) { log_msg("helper: bad live reply"); goto done; }
        memcpy(live_id, id, end - id);
        live_id[end - id] = 0;
        file = end + 1;
        if (body[0] == 'G')
        {
            double seconds = strtod(file, &end);
            if (end == file || *end != ' ') { log_msg("helper: bad live reply"); goto done; }
            log_msg("video %s: %d:%02d long, playing it while it downloads", live_id,
                    (int)seconds / 60, (int)seconds % 60);
            *video = TRUE;
            file = end + 1;
        }
    }
    if (!MultiByteToWideChar(CP_UTF8, 0, file, -1, path, path_len)) goto done;
    hr = S_OK;

done:
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    if (session) WinHttpCloseHandle(session);
    free(query);
    return hr;
}

/* ---------- create-object operation ---------- */

struct op
{
    IUnknown IUnknown_iface;
    LONG ref;
    WCHAR *url;
    DWORD flags;
    IPropertyStore *props;
    IMFAsyncResult *result;
    MF_OBJECT_TYPE type;
    IUnknown *object;
};

static struct op *impl_op(IUnknown *iface) { return CONTAINING_RECORD(iface, struct op, IUnknown_iface); }

static HRESULT WINAPI op_QueryInterface(IUnknown *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_RebornOp))
    {
        *out = iface;
        IUnknown_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI op_AddRef(IUnknown *iface) { return InterlockedIncrement(&impl_op(iface)->ref); }

static ULONG WINAPI op_Release(IUnknown *iface)
{
    struct op *op = impl_op(iface);
    ULONG ref = InterlockedDecrement(&op->ref);
    if (!ref)
    {
        if (op->object) IUnknown_Release(op->object);
        if (op->props) IPropertyStore_Release(op->props);
        free(op->url);
        free(op);
    }
    return ref;
}

static const IUnknownVtbl op_vtbl = { op_QueryInterface, op_AddRef, op_Release };

static HRESULT open_file(struct op *op, const WCHAR *path, const char *live_id, BOOL video)
{
    IMFSourceResolver *resolver;
    IMFAttributes *attrs;
    IMFByteStream *stream;
    HRESULT hr;

    /* A live recording or a download is still growing (livestream.c); the
       resolver picks the MP4 handler by the path's extension. */
    if (*live_id) hr = RebornLiveStreamCreate(path, live_id, helper_port(), video, op->url, &stream);
    else hr = MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, path, &stream);
    if (FAILED(hr)) return hr;
    if (SUCCEEDED(IMFByteStream_QueryInterface(stream, &IID_IMFAttributes, (void **)&attrs)))
    {
        IMFAttributes_SetString(attrs, &MF_BYTESTREAM_CONTENT_TYPE, L"video/mp4");
        IMFAttributes_Release(attrs);
    }
    if (!(op->flags & MF_RESOLUTION_MEDIASOURCE))
    {
        op->type = MF_OBJECT_BYTESTREAM;
        op->object = (IUnknown *)stream;
        return S_OK;
    }
    if (SUCCEEDED(hr = MFCreateSourceResolver(&resolver)))
    {
        hr = IMFSourceResolver_CreateObjectFromByteStream(resolver, stream, path,
                MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE,
                op->props, &op->type, &op->object);
        IMFSourceResolver_Release(resolver);
    }
    if (SUCCEEDED(hr) && *live_id && !video && op->type == MF_OBJECT_MEDIASOURCE)
    {
        IMFMediaSource *source;
        if (SUCCEEDED(IUnknown_QueryInterface(op->object, &IID_IMFMediaSource, (void **)&source)))
        {
            if (!RebornLiveSourceMark(source, stream)) log_msg("live %s: unknown media source, its length stays", live_id);
            IMFMediaSource_Release(source);
        }
    }
    IMFByteStream_Release(stream);
    return hr;
}

/* Resolves a byte stream into what the game asked for: the stream itself, or a media
   source (httpstream.c's stream already carries its content type). */
static HRESULT open_bytestream(struct op *op, IMFByteStream *stream, const WCHAR *url_hint)
{
    IMFSourceResolver *resolver;
    HRESULT hr;

    if (!(op->flags & MF_RESOLUTION_MEDIASOURCE))
    {
        op->type = MF_OBJECT_BYTESTREAM;
        op->object = (IUnknown *)stream;
        IMFByteStream_AddRef(stream);
        return S_OK;
    }
    if (SUCCEEDED(hr = MFCreateSourceResolver(&resolver)))
    {
        hr = IMFSourceResolver_CreateObjectFromByteStream(resolver, stream, url_hint,
                MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE,
                op->props, &op->type, &op->object);
        IMFSourceResolver_Release(resolver);
    }
    return hr;
}

static DWORD WINAPI op_thread(void *arg)
{
    struct op *op = arg;
    WCHAR path[MAX_PATH * 2];
    char shown[512], live_id[40];
    BOOL video;
    DWORD start = GetTickCount();
    HRESULT hr;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    redact(op->url, shown, sizeof(shown));
    log_msg("open %s", shown);
    /* A plain video the server answers Range requests for is streamed straight from
       it (httpstream.c): no download, nothing on disk, instant seeks. HLS and servers
       without Range fall through to the helper below, untouched. */
    IMFByteStream *http_bs = NULL;
    if (RebornTryOpenHttpRangeStream(op->url, &http_bs, NULL, 0) == S_OK)
    {
        hr = open_bytestream(op, http_bs, L"stream.mp4");
        IMFByteStream_Release(http_bs);
        if (SUCCEEDED(hr))
        {
            log_msg("ready %s (hr %08lx, %lu ms)", shown, hr, GetTickCount() - start);
            goto done;
        }
        log_msg("httpstream: resolver failed (hr %08lx), asking the helper", hr);
    }
    hr = prepare(op->url, path, ARRAYSIZE(path), live_id, sizeof(live_id), &video);
    if (SUCCEEDED(hr)) hr = open_file(op, path, live_id, video);
    log_msg("%s %s (hr %08lx, %lu ms%s)", SUCCEEDED(hr) ? "ready" : "failed", shown, hr, GetTickCount() - start,
            !*live_id ? "" : video ? ", playing while it downloads" : ", live stream");

done:
    IMFAsyncResult_SetStatus(op->result, hr);
    MFInvokeCallback(op->result);
    IMFAsyncResult_Release(op->result);
    op->result = NULL;
    IUnknown_Release(&op->IUnknown_iface);
    CoUninitialize();
    return 0;
}

/* ---------- scheme handler ---------- */

typedef struct IMFSchemeHandler_ IMFSchemeHandler_;
typedef struct
{
    HRESULT (WINAPI *QueryInterface)(IMFSchemeHandler_ *, REFIID, void **);
    ULONG (WINAPI *AddRef)(IMFSchemeHandler_ *);
    ULONG (WINAPI *Release)(IMFSchemeHandler_ *);
    HRESULT (WINAPI *BeginCreateObject)(IMFSchemeHandler_ *, const WCHAR *, DWORD, IPropertyStore *,
                                        IUnknown **, IMFAsyncCallback *, IUnknown *);
    HRESULT (WINAPI *EndCreateObject)(IMFSchemeHandler_ *, IMFAsyncResult *, MF_OBJECT_TYPE *, IUnknown **);
    HRESULT (WINAPI *CancelObjectCreation)(IMFSchemeHandler_ *, IUnknown *);
} IMFSchemeHandler_Vtbl;
struct IMFSchemeHandler_ { const IMFSchemeHandler_Vtbl *lpVtbl; };

struct handler { IMFSchemeHandler_ iface; LONG ref; };

static HRESULT WINAPI handler_QueryInterface(IMFSchemeHandler_ *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFSchemeHandler_))
    {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI handler_AddRef(IMFSchemeHandler_ *iface)
{
    return InterlockedIncrement(&((struct handler *)iface)->ref);
}

static ULONG WINAPI handler_Release(IMFSchemeHandler_ *iface)
{
    struct handler *h = (struct handler *)iface;
    ULONG ref = InterlockedDecrement(&h->ref);
    if (!ref) free(h);
    return ref;
}

static HRESULT WINAPI handler_BeginCreateObject(IMFSchemeHandler_ *iface, const WCHAR *url, DWORD flags,
        IPropertyStore *props, IUnknown **cancel_cookie, IMFAsyncCallback *callback, IUnknown *state)
{
    struct op *op;
    HANDLE thread;
    HRESULT hr;

    if (cancel_cookie) *cancel_cookie = NULL;
    if (!url || !callback) return E_INVALIDARG;
    if (!(op = calloc(1, sizeof(*op)))) return E_OUTOFMEMORY;
    op->IUnknown_iface.lpVtbl = (IUnknownVtbl *)&op_vtbl;
    op->ref = 1;
    op->url = _wcsdup(url);
    op->flags = flags;
    if ((op->props = props)) IPropertyStore_AddRef(props);

    if (FAILED(hr = MFCreateAsyncResult(&op->IUnknown_iface, callback, state, &op->result)))
    {
        IUnknown_Release(&op->IUnknown_iface);
        return hr;
    }
    IUnknown_AddRef(&op->IUnknown_iface);  /* for the worker thread */
    if (!(thread = CreateThread(NULL, 0, op_thread, op, 0, NULL)))
    {
        IMFAsyncResult_Release(op->result);
        IUnknown_Release(&op->IUnknown_iface);
        IUnknown_Release(&op->IUnknown_iface);
        return HRESULT_FROM_WIN32(GetLastError());
    }
    CloseHandle(thread);
    IUnknown_Release(&op->IUnknown_iface);  /* the async result keeps it alive */
    return S_OK;
}

static HRESULT WINAPI handler_EndCreateObject(IMFSchemeHandler_ *iface, IMFAsyncResult *result,
                                              MF_OBJECT_TYPE *type, IUnknown **object)
{
    IUnknown *unk, *mine;
    struct op *op;
    HRESULT hr;

    *object = NULL;
    *type = MF_OBJECT_INVALID;
    if (FAILED(hr = IMFAsyncResult_GetObject(result, &unk))) return hr;
    hr = IUnknown_QueryInterface(unk, &IID_RebornOp, (void **)&mine);
    IUnknown_Release(unk);
    if (FAILED(hr)) return E_UNEXPECTED;
    op = impl_op(mine);
    if (SUCCEEDED(hr = IMFAsyncResult_GetStatus(result)))
    {
        *type = op->type;
        *object = op->object;
        op->object = NULL;
        if (!*object) hr = E_UNEXPECTED;
    }
    IUnknown_Release(mine);
    return hr;
}

static HRESULT WINAPI handler_CancelObjectCreation(IMFSchemeHandler_ *iface, IUnknown *cookie)
{
    return E_NOTIMPL;
}

static const IMFSchemeHandler_Vtbl handler_vtbl =
{
    handler_QueryInterface, handler_AddRef, handler_Release,
    handler_BeginCreateObject, handler_EndCreateObject, handler_CancelObjectCreation,
};

/* ---------- TV backend patch (game process only) ---------- */

/* PlatformOptionsWindows setup in Match3D.Native.dll, three stores to the
 * same object (reg = its base register):
 *   mov dword [reg+0x20], 2    ; videoApi = WinRT
 *   mov dword [reg+0x48], 0
 *   mov byte  [reg+0x5c], 0
 * The compiler has written the last two in three ways so far:
 *   c7 43 20 02 00 00 00 | c7 43 48 00 00 00 00 | c6 43 5c 00   (zeros in the instructions)
 *   c7 47 20 02 00 00 00 | 45 33 f6 | 44 89 77 48 | 44 88 77 5c  (.326: xor r14d,r14d, then r14d/r14b)
 *   41 c7 45 20 02 00 00 00 | 45 89 75 48 | 41 c6 45 5c 00       (.355: r13 as base, so a REX
 *                                                               prefix; r14d was zeroed earlier)
 * so match_site reads the instructions instead of comparing fixed bytes:
 * each store is mov to [reg+disp8] of an immediate (c7 dword, c6 byte) or of a
 * register (89 dword, 88 byte), with an optional REX prefix; a "xor rN,rN" may
 * stand between the first two, and then the register stores use rN.
 * The patch changes the 2 to 0 = MediaFoundation. */
struct store
{
    int base, disp, size, reg;  /* reg: the source register, -1 for an immediate */
    DWORD imm;
    int imm_off;                /* offset of the immediate in the instruction */
};

/* One "mov [base+disp8], imm/reg" at p (no SIB, no 64-bit store). Returns its
   length, 0 if p holds something else. */
static int parse_store(const BYTE *p, struct store *s)
{
    int n = 0, rex = 0;
    BYTE op, modrm;

    if ((p[0] & 0xf0) == 0x40) rex = p[n++];
    if (rex & 8) return 0;
    op = p[n++];
    modrm = p[n++];
    if ((modrm & 0xc0) != 0x40 || (modrm & 7) == 4) return 0;
    s->base = (modrm & 7) | (rex & 1) << 3;
    s->disp = p[n++];
    s->reg = -1;
    s->imm = 0;
    s->imm_off = n;
    switch (op)
    {
    case 0xc7:
    case 0xc6:
        /* the opcode needs only REX.B: a compiler emits no other REX bits */
        if (modrm & 0x38 || (rex && rex != 0x41)) return 0;
        s->size = op == 0xc7 ? 4 : 1;
        memcpy(&s->imm, p + n, s->size);
        return n + s->size;
    case 0x89:
    case 0x88:
        s->size = op == 0x89 ? 4 : 1;
        s->reg = (modrm >> 3 & 7) | (rex & 4) << 1;
        if (op == 0x88 && !rex && s->reg >= 4) return 0;  /* ah, ch, dh, bh */
        return n;
    }
    return 0;
}

/* "xor rN,rN" (32-bit, opcode 31 or 33) at p. Returns its length and sets *reg. */
static int parse_xor_self(const BYTE *p, int *reg)
{
    int n = 0, rex = 0;

    if ((p[0] & 0xf0) == 0x40) rex = p[n++];
    if ((rex & 0x0a) || (p[n] != 0x31 && p[n] != 0x33) || (p[n + 1] & 0xc0) != 0xc0) return 0;
    if ((p[n + 1] >> 3 & 7) != (p[n + 1] & 7) || !(rex & 4) != !(rex & 1)) return 0;
    *reg = (p[n + 1] & 7) | (rex & 1) << 3;
    return n + 2;
}

/* Is p the start of a site with the given videoApi value? Returns the site's
   length and sets *imm to the offset of the byte to patch; 0 if not. */
static int match_site(const BYTE *p, BYTE api, int *imm)
{
    struct store a, b, c;
    int n, len, zero = -1;

    if (!(n = parse_store(p, &a)) || a.disp != 0x20 || a.size != 4 || a.reg >= 0 || a.imm != api) return 0;
    *imm = a.imm_off;
    n += parse_xor_self(p + n, &zero);
    if (!(len = parse_store(p + n, &b)) || b.base != a.base || b.disp != 0x48 || b.size != 4) return 0;
    n += len;
    if (!(len = parse_store(p + n, &c)) || c.base != a.base || c.disp != 0x5c || c.size != 1) return 0;
    n += len;
    if (b.reg < 0 ? b.imm != 0 : zero >= 0 && b.reg != zero) return 0;
    if (c.reg < 0 ? c.imm != 0 : c.reg != (zero >= 0 ? zero : b.reg)) return 0;
    return n;
}

#define SITE_MAX 24  /* the longest site: REX on every store, two imm32 and a xor */
#define MAX_SITES 8

BOOL readable(const BYTE *start, SIZE_T size)
{
    const BYTE *p = start, *end = start + size;
    MEMORY_BASIC_INFORMATION mbi;

    while (p < end)
    {
        if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                             PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)))
            return FALSE;
        p = (const BYTE *)mbi.BaseAddress + mbi.RegionSize;
    }
    return TRUE;
}

/* Finds the sites with the given videoApi value in the module's code. sites[]
   gets their starts, imms[] the offset of the byte to patch in each. */
static int find_sites(HMODULE mod, BYTE api, BYTE **sites, int *imms)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int count = 0;

    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        BYTE *start = base + sec[i].VirtualAddress;
        SIZE_T size = sec[i].Misc.VirtualSize;
        int len, imm;

        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < SITE_MAX) continue;
        if (!readable(start, size)) { log_msg("tv patch: section %.8s not readable", sec[i].Name); continue; }
        for (BYTE *p = start; p + SITE_MAX <= start + size; p++)
            if ((*p == 0xc7 || (*p == 0x41 && p[1] == 0xc7)) && (len = match_site(p, api, &imm)))
            {
                if (count < MAX_SITES) { sites[count] = p; imms[count] = imm; }
                count++;
                p += len - 1;
            }
    }
    return count;
}

static DWORD WINAPI patch_thread(void *arg)
{
    BYTE *sites[MAX_SITES];
    int imms[MAX_SITES];
    HMODULE mod = NULL;
    int count, done = 0;

    /* Match3D.Native.dll is injected by the launcher; wait up to 30 minutes. */
    for (int i = 0; i < 30 * 60 * 5; i++)
    {
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"Match3D.Native.dll", &mod)) break;
        mod = NULL;
        Sleep(200);
    }
    if (!mod) { log_msg("tv patch: Match3D.Native.dll never loaded, nothing patched"); return 0; }
    RebornWasdInstall(mod);    /* wasd.c */
    RebornSocialInstall(mod);  /* social.c: the Reborn Social button without WebView2 */
    RebornWinHttpInstall();    /* winhttp.c: Browse poses downloads past the runtime's socket filter */

    count = find_sites(mod, 2, sites, imms);
    if (count != 2)
    {
        int already = find_sites(mod, 0, sites, imms);
        if (!count && already == 2) log_msg("tv patch: already applied");
        else log_msg("tv patch: found %d WinRT sites (expected 2), runtime changed - nothing patched", count);
        return 0;
    }
    for (int i = 0; i < count; i++)
    {
        BYTE *imm = sites[i] + imms[i];
        DWORD old;

        if (!VirtualProtect(imm, 1, PAGE_EXECUTE_READWRITE, &old))
        {
            log_msg("tv patch: VirtualProtect failed at +%#lx (error %lu)",
                    (unsigned long)(sites[i] - (BYTE *)mod), GetLastError());
            continue;
        }
        *imm = 0;
        VirtualProtect(imm, 1, old, &old);
        log_msg("tv patch: videoApi WinRT -> MediaFoundation at Match3D.Native.dll+%#lx",
                (unsigned long)(sites[i] - (BYTE *)mod));
        done++;
    }
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    log_msg("tv patch: %d of %d sites patched", done, count);
    return 0;
}

/* Starts the patch thread once, and only inside the Unity game process. */
static void maybe_start_patch(void)
{
    static LONG started;
    HANDLE thread;

    if (started || !GetModuleHandleW(L"UnityPlayer.dll")) return;
    if (InterlockedExchange(&started, 1)) return;
    log_msg("tv patch: game process, waiting for Match3D.Native.dll");
    if ((thread = CreateThread(NULL, 0, patch_thread, NULL, 0, NULL))) CloseHandle(thread);
    else log_msg("tv patch: could not start thread (error %lu)", GetLastError());
    RebornTextureLimitInstall();  /* texlimit.c */
    RebornTvScratchInstall();     /* tvscratch.c: leftovers of cut-off TV lookups */
    /* AVPro's frames reach Unity through a shared texture, which DXVK can't
       create on Wine 8.3 (see d3dbridge.c). */
    RebornBridgeInstall();
}

/* ---------- class factory / exports ---------- */

static HRESULT WINAPI cf_QueryInterface(IClassFactory *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI cf_AddRef(IClassFactory *iface) { return 2; }
static ULONG WINAPI cf_Release(IClassFactory *iface) { return 1; }

static HRESULT WINAPI cf_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    struct handler *h;
    HRESULT hr;

    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(h = calloc(1, sizeof(*h)))) return E_OUTOFMEMORY;
    h->iface.lpVtbl = &handler_vtbl;
    h->ref = 1;
    hr = handler_QueryInterface(&h->iface, riid, out);
    handler_Release(&h->iface);
    return hr;
}

static HRESULT WINAPI cf_LockServer(IClassFactory *iface, BOOL lock) { return S_OK; }

static const IClassFactoryVtbl cf_vtbl = { cf_QueryInterface, cf_AddRef, cf_Release, cf_CreateInstance, cf_LockServer };
static IClassFactory factory = { (IClassFactoryVtbl *)&cf_vtbl };

/* file: hook: hand every request to Wine's file scheme handler unchanged. */
static HRESULT WINAPI file_cf_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    return CoCreateInstance(&CLSID_WineFileSchemeHandler, NULL, CLSCTX_INPROC_SERVER, riid, out);
}

static const IClassFactoryVtbl file_cf_vtbl = { cf_QueryInterface, cf_AddRef, cf_Release, file_cf_CreateInstance, cf_LockServer };
static IClassFactory file_factory = { (IClassFactoryVtbl *)&file_cf_vtbl };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    maybe_start_patch();
    if (IsEqualCLSID(clsid, &CLSID_RebornHttpSchemeHandler) || IsEqualCLSID(clsid, &CLSID_RebornHttpSchemeHandler2))
        return cf_QueryInterface(&factory, riid, out);
    if (IsEqualCLSID(clsid, &CLSID_RebornFileSchemeHook))
        return cf_QueryInterface(&file_factory, riid, out);
    *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;  /* worker threads may still be running */
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        InitializeCriticalSection(&log_cs);
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}
