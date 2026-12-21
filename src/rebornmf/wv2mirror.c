/*
 * Reborn Social and Browse poses on Wine for macOS: WebView2's page drawn by the game.
 *
 * WebView2 shows its page in a window of Edge's process (msedgewebview2.exe, class
 * Chrome_WidgetWin_1) that it makes a child of a window in the game's process:
 *     game window > RebornSocialView43 / RebornLibraryView44 (the game's view)
 *         > Chrome_WidgetWin_0 (EmbeddedBrowserWebView.dll, in the game) > Edge's window
 * A child window of another process shows nothing under Wine for macOS (winemac.drv draws child
 * windows only into their own process's Mac window). Taking Edge's window out as a window of its
 * own doesn't help either: each Wine process is a separate Mac app, and while the game is the
 * active app, Wine lifts a game window that covers the screen above every other app's windows
 * (NSStatusWindowLevel + 1), "always on top" ones included. Only windows of the game's own process
 * can be above it: Wine makes a window owned by the game window a Mac child window of it.
 *
 * So on a Mac the game draws the page itself. Match3D.Native.dll links WebView2's loader in and
 * gets the runtime's CreateWebViewEnvironmentWithOptionsInternal with GetProcAddress; this wraps
 * that import, then the environment's CreateCoreWebView2Controller(WithOptions) (vtable slots 3
 * and 21), and so gets each view's ICoreWebView2. Through WebView2's DevTools channel
 * (CallDevToolsProtocolMethod) Edge sends the page as JPEG pictures (Page.startScreencast), which
 * a window owned by the game window ("M3DRWebView2Mirror", WS_EX_NOACTIVATE) shows over the view.
 * Its mouse input goes back as Input.dispatchMouseEvent; a click moves the keyboard focus into
 * Edge's window (controller MoveFocus), which takes the keys itself, and a click on the game takes
 * it back. Things Edge shows in windows of its own get stand-ins: JavaScript dialogs become message
 * boxes of the game, file choosers its open dialog, and a small script in the page draws <select>
 * lists in the page, shows Edge's mouse pointer (through a DevTools binding) and turns off Edge's
 * context menu.
 *
 * Edge's own drawing goes nowhere on a Mac, so the WebView2 policy
 * HKLM\Software\Policies\Microsoft\Edge\WebView2\AdditionalBrowserArguments (value name: the
 * program's file name) gets "--in-process-gpu --disable-gpu --disable-backgrounding-occluded-windows"
 * for the game: no GPU process, and Edge keeps drawing while the game's window covers its own.
 *
 * On when Wine runs on macOS (ntdll's wine_get_host_version says Darwin) and WebView2 is
 * installed. REBORN_WEBVIEW2_MIRROR=1 turns it on elsewhere too (to test it on Linux), =0 off.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commdlg.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include "rebornmf.h"

#define POLICY_KEY L"Software\\Policies\\Microsoft\\Edge\\WebView2\\AdditionalBrowserArguments"
#define ENV_EXPORT "CreateWebViewEnvironmentWithOptionsInternal"
#define MIRROR_CLASS L"M3DRWebView2Mirror"
#define BINDING L"__m3drCursor"
#define TICK_MS 30
#define NO_PICTURE_MS 15000

static const WCHAR *const edge_args[] =
{
    L"--in-process-gpu", L"--disable-gpu", L"--disable-backgrounding-occluded-windows",
};

/* WebView2's interfaces, as vtable slots. */
#define VT(o) (*(void ***)(o))
enum
{
    ENV_CREATE_CONTROLLER = 3,               /* ICoreWebView2Environment */
    ENV10_CREATE_CONTROLLER_OPTIONS = 21,    /* ICoreWebView2Environment10 */
    CTL_MOVE_FOCUS = 12,                     /* ICoreWebView2Controller */
    CTL_GET_WEBVIEW = 25,
    WV_CALL_DEVTOOLS = 36,                   /* ICoreWebView2 */
    WV_GET_RECEIVER = 42,
    RECV_ADD = 3, RECV_REMOVE = 4,           /* ICoreWebView2DevToolsProtocolEventReceiver */
    ARGS_GET_JSON = 3,                       /* ...EventReceivedEventArgs */
};

typedef HRESULT (STDMETHODCALLTYPE *create_env_fn)(BOOL, int, PCWSTR, IUnknown *, void *);
typedef HRESULT (STDMETHODCALLTYPE *create_ctl_fn)(void *, HWND, void *);
typedef HRESULT (STDMETHODCALLTYPE *create_ctl_opts_fn)(void *, HWND, void *, void *);
typedef HRESULT (STDMETHODCALLTYPE *invoke_obj_fn)(void *, HRESULT, void *);
typedef HRESULT (STDMETHODCALLTYPE *get_ptr_fn)(void *, void **);
typedef HRESULT (STDMETHODCALLTYPE *move_focus_fn)(void *, int);
typedef HRESULT (STDMETHODCALLTYPE *call_devtools_fn)(void *, LPCWSTR, LPCWSTR, void *);
typedef HRESULT (STDMETHODCALLTYPE *get_receiver_fn)(void *, LPCWSTR, void **);
typedef HRESULT (STDMETHODCALLTYPE *recv_add_fn)(void *, void *, INT64 *);
typedef HRESULT (STDMETHODCALLTYPE *recv_remove_fn)(void *, INT64);
typedef HRESULT (STDMETHODCALLTYPE *get_json_fn)(void *, LPWSTR *);
typedef HRESULT (STDMETHODCALLTYPE *qi_fn)(void *, REFIID, void **);
typedef ULONG (STDMETHODCALLTYPE *ref_fn)(void *);
typedef BOOL (WINAPI *open_name_fn)(OPENFILENAMEW *);

static const GUID iid_agile = { 0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 } };
static const GUID iid_env_done = { 0x4e8a3389, 0xc9d8, 0x4bd2, { 0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d } };
static const GUID iid_ctl_done = { 0x6c4819f3, 0xc9b7, 0x4260, { 0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c } };
static const GUID iid_event = { 0xe2fda4be, 0x5456, 0x406c, { 0xa2, 0x61, 0x3d, 0x45, 0x21, 0x38, 0x36, 0x2c } };
static const GUID iid_call_done = { 0x5c4889f0, 0x5ef6, 0x4c5a, { 0x95, 0x2c, 0xd8, 0xf1, 0xb9, 0x2d, 0x05, 0x74 } };
static const GUID iid_env10 = { 0xee0eb9df, 0x6f12, 0x46ce, { 0xb5, 0x3f, 0x3f, 0x47, 0xb9, 0xc9, 0x28, 0xe0 } };

/* In the page: Edge's mouse pointer to the binding, no context menu (Edge would show it in a
 * window of its own), and <select> lists drawn in the page. Single quotes only: it goes into JSON. */
static const WCHAR page_script[] =
    L"(function(){if(window.__m3drMirror)return;window.__m3drMirror=1;var cur='',box=null;"
    L"addEventListener('mousemove',function(e){var t=e.target,c='auto';try{c=getComputedStyle(t).cursor}catch(x){}"
    L"if(c=='auto'&&t&&(t.nodeName=='INPUT'||t.nodeName=='TEXTAREA'||t.isContentEditable))c='text';"
    L"if(c!=cur){cur=c;try{__m3drCursor(c)}catch(x){}}},true);"
    L"addEventListener('contextmenu',function(e){e.preventDefault()},true);"
    L"function close(){if(box){box.remove();box=null}}"
    L"addEventListener('mousedown',function(e){if(box&&box.contains(e.target))return;close();var s=e.target;"
    L"if(!s||s.nodeName!='SELECT'||s.multiple||s.size>1||s.disabled)return;e.preventDefault();s.focus();"
    L"var r=s.getBoundingClientRect(),below=innerHeight-r.bottom,above=r.top;box=document.createElement('div');"
    L"box.setAttribute('data-m3dr-select','');"
    L"box.style.cssText='position:fixed;z-index:2147483647;background:#fff;color:#000;border:1px solid #888;"
    L"overflow-y:auto;font:13px sans-serif;box-shadow:0 2px 8px rgba(0,0,0,.4)';"
    L"box.style.left=r.left+'px';box.style.minWidth=r.width+'px';"
    L"if(below>=Math.min(s.options.length*22+2,300)||below>=above){box.style.top=r.bottom+'px';"
    L"box.style.maxHeight=Math.max(below-4,60)+'px'}else{box.style.bottom=(innerHeight-r.top)+'px';"
    L"box.style.maxHeight=Math.max(above-4,60)+'px'}"
    L"Array.prototype.forEach.call(s.options,function(o,i){if(o.hidden)return;var d=document.createElement('div'),"
    L"on=function(v){d.style.background=v?'#1e6fd9':'';d.style.color=v?'#fff':(o.disabled?'#999':'')};"
    L"d.textContent=o.text;d.style.cssText='padding:3px 8px;white-space:nowrap;cursor:default';on(i==s.selectedIndex);"
    L"d.onmouseenter=function(){if(!o.disabled)on(true)};d.onmouseleave=function(){on(i==s.selectedIndex)};"
    L"d.onmousedown=function(v){v.preventDefault();v.stopPropagation();if(o.disabled)return;"
    L"if(s.selectedIndex!=i){s.selectedIndex=i;s.dispatchEvent(new Event('input',{bubbles:true}));"
    L"s.dispatchEvent(new Event('change',{bubbles:true}))}close()};box.appendChild(d)});"
    L"document.documentElement.appendChild(box)},true);"
    L"addEventListener('scroll',function(e){if(box&&!box.contains(e.target))close()},true);"
    L"addEventListener('keydown',function(e){if(e.key=='Escape')close()},true)})();";

struct mirror
{
    struct mirror *next;
    HWND view, top, box, popup;
    DWORD thread;
    void *controller, *webview;
    void *recv[4];
    INT64 token[4];
    IWICImagingFactory *wic;
    BYTE *bits;
    int bw, bh;               /* picture size */
    double css_w, css_h;      /* page size in CSS pixels */
    LONG frames;
    int buttons, clicks;      /* mouse buttons down (DevTools bits), last click count */
    POINT last_move;
    BOOL tracking, warned_none;
    HCURSOR cursor;
    DWORD started;
    WCHAR cls[32];
};

static BOOL enabled, policy_set;
static DWORD self_pid;
static HINSTANCE self_inst;
static SRWLOCK mirrors_lock = SRWLOCK_INIT;
static struct mirror *mirrors;
static FARPROC (WINAPI *orig_gpa)(HMODULE, LPCSTR);
static create_env_fn orig_create_env;
static create_ctl_fn volatile orig_create_ctl;
static create_ctl_opts_fn volatile orig_create_ctl_opts;
static LONG logged_hook, logged_iid, logged_call, logged_env10, logged_decode;

/* Does Wine run on macOS? */
static BOOL wine_on_macos(void)
{
    typedef void (CDECL *host_version_fn)(const char **sysname, const char **release);
    host_version_fn host_version = (host_version_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                          "wine_get_host_version");
    const char *sysname = NULL, *release = NULL;

    if (!host_version) return FALSE;
    host_version(&sysname, &release);
    return sysname && !strcmp(sysname, "Darwin");
}

/* Adds edge_args to the game's WebView2 policy value (read when the runtime starts Edge). */
static void set_policy(void)
{
    WCHAR exe[MAX_PATH], value[1024], added[256] = L"", *name;
    DWORD size = sizeof(value) - 256 * sizeof(WCHAR), type = 0;
    HKEY key;
    LONG err;

    if (!GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe))) return;
    name = wcsrchr(exe, L'\\') ? wcsrchr(exe, L'\\') + 1 : exe;
    if ((err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, POLICY_KEY, 0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                               NULL, &key, NULL)))
    {
        log_msg("webview2: can't open HKLM\\%ls (error %ld); Edge may stop drawing", POLICY_KEY, err);
        return;
    }
    policy_set = TRUE;
    if ((err = RegQueryValueExW(key, name, NULL, &type, (BYTE *)value, &size)) == ERROR_MORE_DATA)
    {
        log_msg("webview2: %ls in HKLM\\%ls is too long to add to; Edge may stop drawing", name, POLICY_KEY);
        RegCloseKey(key);
        return;
    }
    if (err || type != REG_SZ)
        value[0] = 0;
    else
        value[min(size / sizeof(WCHAR), ARRAYSIZE(value) - 257)] = 0;
    for (int i = 0; i < ARRAYSIZE(edge_args); i++)
    {
        if (wcsstr(value, edge_args[i])) continue;
        if (value[0]) wcscat(value, L" ");
        wcscat(value, edge_args[i]);
        if (added[0]) wcscat(added, L" ");
        wcscat(added, edge_args[i]);
    }
    if (!added[0])
    {
        log_msg("webview2: Edge's arguments for %ls are set (%ls)", name, value);
        RegCloseKey(key);
        return;
    }
    err = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, (DWORD)(wcslen(value) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
    if (err) log_msg("webview2: can't set Edge's arguments for %ls (error %ld); Edge may stop drawing", name, err);
    else log_msg("webview2: added %ls to Edge's arguments for %ls in HKLM\\%ls", added, name, POLICY_KEY);
}

/* ---------- small JSON helpers (DevTools messages) ---------- */

/* Just past "key": in json, or NULL. */
static const WCHAR *json_value(const WCHAR *json, const WCHAR *key)
{
    WCHAR pat[64];
    const WCHAR *p;

    wcscpy(pat, L"\"");
    wcsncat(pat, key, 48);
    wcscat(pat, L"\":");
    if (!(p = wcsstr(json, pat))) return NULL;
    for (p += wcslen(pat); *p == L' '; p++);
    return p;
}

static double json_num(const WCHAR *json, const WCHAR *key, double def)
{
    const WCHAR *p = json_value(json, key);
    return p && (iswdigit(*p) || *p == L'-') ? wcstod(p, NULL) : def;
}

/* The string value of key, unescaped. */
static BOOL json_str(const WCHAR *json, const WCHAR *key, WCHAR *out, size_t size)
{
    const WCHAR *p = json_value(json, key);
    size_t n = 0;

    if (!p || *p != L'"' || !size) return FALSE;
    for (p++; *p && *p != L'"' && n + 1 < size; p++)
    {
        if (*p != L'\\' || !p[1])
        {
            out[n++] = *p;
            continue;
        }
        switch (*++p)
        {
        case L'n': out[n++] = L'\n'; break;
        case L'r': out[n++] = L'\r'; break;
        case L't': out[n++] = L'\t'; break;
        case L'b': case L'f': break;
        case L'u':
        {
            WCHAR hex[5] = { 0 };
            int i;

            for (i = 0; i < 4 && iswxdigit(p[1 + i]); i++) hex[i] = p[1 + i];
            if (i == 4)
            {
                out[n++] = (WCHAR)wcstoul(hex, NULL, 16);
                p += 4;
            }
            break;
        }
        default: out[n++] = *p; break;
        }
    }
    out[n] = 0;
    return TRUE;
}

static size_t json_escape(const WCHAR *in, WCHAR *out, size_t size)
{
    size_t n = 0;

    for (; *in && n + 8 < size; in++)
    {
        if (*in == L'"' || *in == L'\\')
        {
            out[n++] = L'\\';
            out[n++] = *in;
        }
        else if (*in < 0x20)
            n += swprintf(out + n, size - n, L"\\u%04x", (unsigned)*in);
        else
            out[n++] = *in;
    }
    out[n] = 0;
    return n;
}

static int b64_digit(WCHAR c)
{
    if (c >= L'A' && c <= L'Z') return c - L'A';
    if (c >= L'a' && c <= L'z') return c - L'a' + 26;
    if (c >= L'0' && c <= L'9') return c - L'0' + 52;
    if (c == L'+') return 62;
    if (c == L'/') return 63;
    return -1;
}

/* Decodes the base64 string value of key; free() the result. */
static BYTE *json_base64(const WCHAR *json, const WCHAR *key, DWORD *len)
{
    const WCHAR *p = json_value(json, key), *end;
    BYTE *out;
    DWORD n = 0, acc = 0;
    int bits = 0, d;

    if (!p || *p != L'"' || !(end = wcschr(p + 1, L'"'))) return NULL;
    if (!(out = malloc((end - p) * 3 / 4 + 4))) return NULL;
    for (p++; p < end; p++)
    {
        if ((d = b64_digit(*p)) < 0) continue;
        acc = (acc << 6) | d;
        if ((bits += 6) >= 8)
        {
            bits -= 8;
            out[n++] = (BYTE)(acc >> bits);
        }
    }
    *len = n;
    return out;
}

/* ---------- COM handler objects ---------- */

enum { H_ENV, H_CTL, H_CALL, H_FRAME, H_DIALOG, H_FILE, H_BINDING, H_COUNT };
static const GUID *const handler_iid[H_COUNT] =
{
    &iid_env_done, &iid_ctl_done, &iid_call_done, &iid_event, &iid_event, &iid_event, &iid_event,
};
static const WCHAR *const event_name[H_COUNT] =
{
    NULL, NULL, NULL, L"Page.screencastFrame", L"Page.javascriptDialogOpening", L"Page.fileChooserOpened",
    L"Runtime.bindingCalled",
};

struct handler
{
    void **vtbl;
    LONG ref;
    int kind;
    BOOL heap;
    void *orig;        /* the game's handler we stand in for */
    HWND parent;       /* the controller's parent window */
    WCHAR what[40];    /* the DevTools method, for errors */
};

static void log_iid(REFIID riid)
{
    if (InterlockedIncrement(&logged_iid) > 6) return;
    log_msg("webview2: WebView2 asked for interface {%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}, "
            "which the patch's handler doesn't have", riid->Data1, riid->Data2, riid->Data3, riid->Data4[0],
            riid->Data4[1], riid->Data4[2], riid->Data4[3], riid->Data4[4], riid->Data4[5], riid->Data4[6],
            riid->Data4[7]);
}

static ULONG STDMETHODCALLTYPE h_addref(struct handler *h)
{
    return h->heap ? InterlockedIncrement(&h->ref) : 1;
}

static ULONG STDMETHODCALLTYPE h_release(struct handler *h)
{
    LONG ref;

    if (!h->heap) return 1;
    if ((ref = InterlockedDecrement(&h->ref))) return ref;
    if (h->orig) ((ref_fn)VT(h->orig)[2])(h->orig);
    free(h);
    return 0;
}

/* Interfaces the game's own handler has on the same pointer (its handler interface). */
static BOOL orig_has(struct handler *h, REFIID riid)
{
    void *p = NULL;
    BOOL same;

    if (!h->orig || FAILED(((qi_fn)VT(h->orig)[0])(h->orig, riid, &p)) || !p) return FALSE;
    same = p == h->orig;
    ((ref_fn)VT(p)[2])(p);
    return same;
}

static HRESULT STDMETHODCALLTYPE h_qi(struct handler *h, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &iid_agile) ||
        IsEqualGUID(riid, handler_iid[h->kind]) || orig_has(h, riid))
    {
        *out = h;
        h_addref(h);
        return S_OK;
    }
    log_iid(riid);
    *out = NULL;
    return E_NOINTERFACE;
}

static struct handler *new_handler(int kind, void **vtbl, void *orig, HWND parent)
{
    struct handler *h = calloc(1, sizeof(*h));

    if (!h) return NULL;
    h->vtbl = vtbl;
    h->ref = 1;
    h->kind = kind;
    h->heap = TRUE;
    h->parent = parent;
    if ((h->orig = orig)) ((ref_fn)VT(orig)[1])(orig);
    return h;
}

static void mirror_start(HWND parent, void *controller);

static HRESULT STDMETHODCALLTYPE hook_create_ctl(void *env, HWND parent, void *handler);
static HRESULT STDMETHODCALLTYPE hook_create_ctl_opts(void *env, HWND parent, void *options, void *handler);

/* Puts our CreateCoreWebView2Controller(WithOptions) into the environment's vtables. */
static void hook_slot(void **slot, void *hook, void *volatile *orig)
{
    DWORD old;

    if (*slot == hook) return;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) return;
    InterlockedCompareExchangePointer(orig, *slot, NULL);
    if (*orig == *slot) InterlockedExchangePointer(slot, hook);
    VirtualProtect(slot, sizeof(*slot), old, &old);
}

static void hook_environment(void *env)
{
    void *env10 = NULL;

    hook_slot(&VT(env)[ENV_CREATE_CONTROLLER], (void *)hook_create_ctl, (void *volatile *)&orig_create_ctl);
    if (SUCCEEDED(((qi_fn)VT(env)[0])(env, &iid_env10, &env10)) && env10)
    {
        hook_slot(&VT(env10)[ENV10_CREATE_CONTROLLER_OPTIONS], (void *)hook_create_ctl_opts,
                  (void *volatile *)&orig_create_ctl_opts);
        ((ref_fn)VT(env10)[2])(env10);
    }
    else if (!InterlockedExchange(&logged_env10, 1))
        log_msg("webview2: this WebView2 has no ICoreWebView2Environment10");
    if (!InterlockedExchange(&logged_hook, 1))
        log_msg("webview2: the game's WebView2 views will be drawn by the game");
}

/* ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler / ...ControllerCompletedHandler */
static HRESULT STDMETHODCALLTYPE h_invoke_created(struct handler *h, HRESULT hr, void *obj)
{
    HRESULT ret;

    if (h->kind == H_ENV && SUCCEEDED(hr) && obj) hook_environment(obj);
    ret = ((invoke_obj_fn)VT(h->orig)[3])(h->orig, hr, obj);   /* the game sets the view up first */
    if (h->kind == H_CTL && SUCCEEDED(hr) && obj) mirror_start(h->parent, obj);
    return ret;
}

static void *created_vtbl[] = { h_qi, h_addref, h_release, h_invoke_created };

static HRESULT STDMETHODCALLTYPE hook_create_env(BOOL check, int type, PCWSTR folder, IUnknown *options,
                                                  void *handler)
{
    struct handler *h = handler ? new_handler(H_ENV, created_vtbl, handler, NULL) : NULL;
    HRESULT hr;

    if (!h) return orig_create_env(check, type, folder, options, handler);
    hr = orig_create_env(check, type, folder, options, h);
    h_release(h);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_create_ctl(void *env, HWND parent, void *handler)
{
    struct handler *h = handler ? new_handler(H_CTL, created_vtbl, handler, parent) : NULL;
    HRESULT hr;

    if (!h) return orig_create_ctl(env, parent, handler);
    hr = orig_create_ctl(env, parent, h);
    h_release(h);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_create_ctl_opts(void *env, HWND parent, void *options, void *handler)
{
    struct handler *h = handler ? new_handler(H_CTL, created_vtbl, handler, parent) : NULL;
    HRESULT hr;

    if (!h) return orig_create_ctl_opts(env, parent, options, handler);
    hr = orig_create_ctl_opts(env, parent, options, h);
    h_release(h);
    return hr;
}

/* Match3D.Native.dll's GetProcAddress: hands out our CreateWebViewEnvironmentWithOptionsInternal. */
static FARPROC WINAPI hook_gpa(HMODULE mod, LPCSTR name)
{
    FARPROC p = orig_gpa(mod, name);

    if (!p || IS_INTRESOURCE(name) || strcmp(name, ENV_EXPORT)) return p;
    if (orig_create_env && orig_create_env != (create_env_fn)(void *)p)
        return p;   /* another runtime version in the same process: leave it alone */
    orig_create_env = (create_env_fn)(void *)p;
    return (FARPROC)(void *)hook_create_env;
}

/* ICoreWebView2CallDevToolsProtocolMethodCompletedHandler */
static HRESULT STDMETHODCALLTYPE h_invoke_call(struct handler *h, HRESULT hr, LPCWSTR json)
{
    if (FAILED(hr) && InterlockedIncrement(&logged_call) <= 6)
        log_msg("webview2: DevTools call %ls failed (%08lx): %.200ls", h->what[0] ? h->what : L"(input)",
                (unsigned long)hr, json ? json : L"");
    return S_OK;
}

static void *call_vtbl[] = { h_qi, h_addref, h_release, h_invoke_call };
static struct handler call_done = { call_vtbl, 1, H_CALL, FALSE };

/* Calls a DevTools method; setup calls get a handler that names them in errors. */
static void devtools(struct mirror *m, const WCHAR *method, const WCHAR *params, BOOL named)
{
    struct handler *h = named ? new_handler(H_CALL, call_vtbl, NULL, NULL) : NULL;
    HRESULT hr;

    if (h) lstrcpynW(h->what, method, ARRAYSIZE(h->what));
    hr = ((call_devtools_fn)VT(m->webview)[WV_CALL_DEVTOOLS])(m->webview, method, params ? params : L"{}",
                                                              h ? (void *)h : (void *)&call_done);
    if (FAILED(hr) && InterlockedIncrement(&logged_call) <= 6)
        log_msg("webview2: %ls: DevTools call %ls failed (%08lx)", m->cls, method, (unsigned long)hr);
    if (h) h_release(h);
}

static struct mirror *mirror_for(void *webview)
{
    struct mirror *m;

    AcquireSRWLockShared(&mirrors_lock);
    for (m = mirrors; m && m->webview != webview; m = m->next);
    ReleaseSRWLockShared(&mirrors_lock);
    return m && m->thread == GetCurrentThreadId() ? m : NULL;
}

/* ---------- the picture ---------- */

static BOOL decode(struct mirror *m, const BYTE *data, DWORD size)
{
    IWICStream *stream = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT w = 0, h = 0;
    HRESULT hr;

    if (!m->wic && FAILED(hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                                &IID_IWICImagingFactory, (void **)&m->wic)))
        goto done;
    if (FAILED(hr = IWICImagingFactory_CreateStream(m->wic, &stream)) ||
        FAILED(hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, size)) ||
        FAILED(hr = IWICImagingFactory_CreateDecoderFromStream(m->wic, (IStream *)stream, NULL,
                                                               WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(hr = IWICBitmapDecoder_GetFrame(dec, 0, &frame)) ||
        FAILED(hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h)))
        goto done;
    hr = E_UNEXPECTED;
    if (!w || !h || w > 8192 || h > 8192) goto done;
    if (FAILED(hr = IWICImagingFactory_CreateFormatConverter(m->wic, &conv)) ||
        FAILED(hr = IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA,
                                                   WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)))
        goto done;
    if ((int)w != m->bw || (int)h != m->bh)
    {
        BYTE *bits = realloc(m->bits, (size_t)w * h * 4);

        hr = E_OUTOFMEMORY;
        if (!bits) goto done;
        m->bits = bits;
        m->bw = w;
        m->bh = h;
    }
    hr = IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * 4 * h, m->bits);
done:
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (stream) IWICStream_Release(stream);
    if (FAILED(hr) && InterlockedIncrement(&logged_decode) <= 3)
        log_msg("webview2: %ls: can't decode Edge's picture (%08lx)", m->cls, (unsigned long)hr);
    return SUCCEEDED(hr);
}

static void on_frame(struct mirror *m, const WCHAR *json)
{
    DWORD size = 0;
    BYTE *jpeg = json_base64(json, L"data", &size);
    WCHAR ack[64];
    BOOL ok = jpeg && decode(m, jpeg, size);

    free(jpeg);
    swprintf(ack, ARRAYSIZE(ack), L"{\"sessionId\":%ld}", (long)json_num(json, L"sessionId", 0));
    devtools(m, L"Page.screencastFrameAck", ack, FALSE);
    if (!ok) return;
    m->css_w = json_num(json, L"deviceWidth", m->bw);
    m->css_h = json_num(json, L"deviceHeight", m->bh);
    if (!m->frames++)
        log_msg("webview2: %ls: Edge's page shows in the game window (%dx%d, after %lu ms)%s", m->cls, m->bw,
                m->bh, GetTickCount() - m->started, m->box ? "" : "; no WebView2 window in the view yet");
    InvalidateRect(m->popup, NULL, FALSE);
}

static void paint(struct mirror *m, HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT r;

    GetClientRect(hwnd, &r);
    if (m && m->bits)
    {
        BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), m->bw, -m->bh, 1, 32, BI_RGB } };

        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, m->bw, m->bh, m->bits, &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    else
        FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
    EndPaint(hwnd, &ps);
}

/* ---------- Edge's windows, stood in for ---------- */

static void on_dialog(struct mirror *m, const WCHAR *json)
{
    WCHAR type[16] = L"", *msg = malloc(4096 * sizeof(WCHAR)), *prompt = malloc(1024 * sizeof(WCHAR));
    WCHAR *params = malloc(2200 * sizeof(WCHAR));
    BOOL accept;
    int n;

    if (!msg || !prompt || !params) goto done;
    msg[0] = prompt[0] = 0;
    json_str(json, L"type", type, ARRAYSIZE(type));
    json_str(json, L"message", msg, 4096);
    json_str(json, L"defaultPrompt", prompt, 1024);
    /* An alert needs OK only; confirm, prompt (with its default answer) and leaving the page ask. */
    accept = MessageBoxW(m->popup, msg, L"Match3D Reborn",
                         (wcscmp(type, L"alert") ? MB_OKCANCEL : MB_OK) | MB_ICONINFORMATION) == IDOK;
    n = swprintf(params, 64, L"{\"accept\":%ls,\"promptText\":\"", accept ? L"true" : L"false");
    n += json_escape(prompt, params + n, 2100 - n);
    wcscpy(params + n, L"\"}");
    devtools(m, L"Page.handleJavaScriptDialog", params, TRUE);
done:
    free(msg);
    free(prompt);
    free(params);
}

static void on_file_chooser(struct mirror *m, const WCHAR *json)
{
    static open_name_fn open_name;
    WCHAR mode[32] = L"", *names = calloc(32768, sizeof(WCHAR)), *params = malloc(70000 * sizeof(WCHAR));
    OPENFILENAMEW ofn = { sizeof(ofn) };
    long node = (long)json_num(json, L"backendNodeId", 0);
    size_t n;

    if (!names || !params) goto done;
    log_msg("webview2: %ls: the page asks for a file; the game's open dialog stands in for Edge's", m->cls);
    if (!open_name)
    {
        HMODULE dlg = LoadLibraryW(L"comdlg32.dll");
        if (dlg) open_name = (open_name_fn)(void *)GetProcAddress(dlg, "GetOpenFileNameW");
        if (!open_name) goto done;
    }
    json_str(json, L"mode", mode, ARRAYSIZE(mode));
    ofn.hwndOwner = m->popup;
    ofn.lpstrFile = names;
    ofn.nMaxFile = 32768;
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY |
                (wcscmp(mode, L"selectMultiple") ? 0 : OFN_ALLOWMULTISELECT);
    if (!open_name(&ofn)) goto done;   /* cancelled: the page gets no files, as with Edge's dialog */
    n = swprintf(params, 64, L"{\"backendNodeId\":%ld,\"files\":[", node);
    if (!names[wcslen(names) + 1])   /* one file: its full path */
    {
        params[n++] = L'"';
        n += json_escape(names, params + n, 69000 - n);
        params[n++] = L'"';
    }
    else   /* the folder, then each name */
    {
        const WCHAR *dir = names;
        for (const WCHAR *f = dir + wcslen(dir) + 1; *f && n < 66000; f += wcslen(f) + 1)
        {
            WCHAR path[MAX_PATH * 2];

            swprintf(path, ARRAYSIZE(path), L"%ls\\%ls", dir, f);
            if (f != dir + wcslen(dir) + 1) params[n++] = L',';
            params[n++] = L'"';
            n += json_escape(path, params + n, 69000 - n);
            params[n++] = L'"';
        }
    }
    wcscpy(params + n, L"]}");
    devtools(m, L"DOM.setFileInputFiles", params, TRUE);
done:
    free(names);
    free(params);
}

static void on_cursor(struct mirror *m, const WCHAR *json)
{
    static const struct { const WCHAR *css; const void *id; } map[] =
    {
        { L"pointer", IDC_HAND }, { L"text", IDC_IBEAM }, { L"vertical-text", IDC_IBEAM },
        { L"wait", IDC_WAIT }, { L"progress", IDC_APPSTARTING }, { L"move", IDC_SIZEALL },
        { L"grab", IDC_SIZEALL }, { L"grabbing", IDC_SIZEALL }, { L"all-scroll", IDC_SIZEALL },
        { L"not-allowed", IDC_NO }, { L"no-drop", IDC_NO }, { L"crosshair", IDC_CROSS },
        { L"ew-resize", IDC_SIZEWE }, { L"col-resize", IDC_SIZEWE }, { L"e-resize", IDC_SIZEWE },
        { L"w-resize", IDC_SIZEWE }, { L"ns-resize", IDC_SIZENS }, { L"row-resize", IDC_SIZENS },
        { L"n-resize", IDC_SIZENS }, { L"s-resize", IDC_SIZENS }, { L"nwse-resize", IDC_SIZENWSE },
        { L"nesw-resize", IDC_SIZENESW }, { L"help", IDC_HELP },
    };
    WCHAR name[32] = L"", css[64] = L"";
    const void *id = IDC_ARROW;
    POINT pt;

    if (!json_str(json, L"name", name, ARRAYSIZE(name)) || wcscmp(name, BINDING)) return;
    json_str(json, L"payload", css, ARRAYSIZE(css));
    for (int i = 0; i < ARRAYSIZE(map); i++)
        if (!wcscmp(css, map[i].css)) id = map[i].id;
    m->cursor = wcscmp(css, L"none") ? LoadCursorW(NULL, (LPCWSTR)id) : NULL;
    if (GetCursorPos(&pt) && WindowFromPoint(pt) == m->popup) SetCursor(m->cursor);
}

/* ICoreWebView2DevToolsProtocolEventReceivedEventHandler */
static HRESULT STDMETHODCALLTYPE h_invoke_event(struct handler *h, void *sender, void *args)
{
    struct mirror *m = mirror_for(sender);
    LPWSTR json = NULL;

    if (!m || !args || FAILED(((get_json_fn)VT(args)[ARGS_GET_JSON])(args, &json)) || !json) return S_OK;
    switch (h->kind)
    {
    case H_FRAME: on_frame(m, json); break;
    case H_DIALOG: on_dialog(m, json); break;
    case H_FILE: on_file_chooser(m, json); break;
    case H_BINDING: on_cursor(m, json); break;
    }
    CoTaskMemFree(json);
    return S_OK;
}

static void *event_vtbl[] = { h_qi, h_addref, h_release, h_invoke_event };
static struct handler event_handlers[H_COUNT] =
{
    [H_FRAME] = { event_vtbl, 1, H_FRAME, FALSE },
    [H_DIALOG] = { event_vtbl, 1, H_DIALOG, FALSE },
    [H_FILE] = { event_vtbl, 1, H_FILE, FALSE },
    [H_BINDING] = { event_vtbl, 1, H_BINDING, FALSE },
};

/* ---------- input ---------- */

static int modifiers(void)
{
    return (GetKeyState(VK_MENU) < 0 ? 1 : 0) | (GetKeyState(VK_CONTROL) < 0 ? 2 : 0) |
           (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0 ? 4 : 0) | (GetKeyState(VK_SHIFT) < 0 ? 8 : 0);
}

static void send_mouse(struct mirror *m, const WCHAR *type, int x, int y, const WCHAR *button, double dx,
                       double dy)
{
    WCHAR params[320];
    RECT r;
    double sx = 1, sy = 1;

    GetClientRect(m->popup, &r);
    if (m->css_w > 0 && r.right > 0) sx = m->css_w / r.right;
    if (m->css_h > 0 && r.bottom > 0) sy = m->css_h / r.bottom;
    swprintf(params, ARRAYSIZE(params),
             L"{\"type\":\"%ls\",\"x\":%.1f,\"y\":%.1f,\"button\":\"%ls\",\"buttons\":%d,\"clickCount\":%d,"
             L"\"modifiers\":%d,\"deltaX\":%.1f,\"deltaY\":%.1f}",
             type, x * sx, y * sy, button, m->buttons, m->clicks, modifiers(), dx, dy);
    devtools(m, L"Input.dispatchMouseEvent", params, FALSE);
}

static const WCHAR *button_name(UINT msg, int *bit)
{
    switch (msg)
    {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: *bit = 1; return L"left";
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK: *bit = 2; return L"right";
    default: *bit = 4; return L"middle";
    }
}

static void tick(struct mirror *m);

/* Has Edge's window (or WebView2's window in the view) the keyboard focus? */
static BOOL edge_has_focus(struct mirror *m)
{
    HWND focus = GetFocus();
    return focus && m->box && (focus == m->box || IsChild(m->box, focus));
}

static LRESULT CALLBACK mirror_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct mirror *m = (struct mirror *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), bit;
    const WCHAR *button;

    switch (msg)
    {
    case WM_NCCREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        break;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(m, hwnd);
        return 0;
    case WM_SETCURSOR:
        if (m && LOWORD(lp) == HTCLIENT)
        {
            SetCursor(m->cursor);
            return TRUE;
        }
        break;
    case WM_TIMER:
        if (m) tick(m);
        return 0;
    }
    if (!m || !m->webview) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg)
    {
    case WM_MOUSEMOVE:
        if (!m->tracking)
        {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
            m->tracking = TrackMouseEvent(&t);
        }
        if (x == m->last_move.x && y == m->last_move.y) return 0;
        m->last_move.x = x;
        m->last_move.y = y;
        send_mouse(m, L"mouseMoved", x, y, L"none", 0, 0);
        return 0;
    case WM_MOUSELEAVE:
        m->tracking = FALSE;
        m->last_move.x = m->last_move.y = -1;
        if (!m->buttons && m->box && IsWindow(m->box)) send_mouse(m, L"mouseMoved", -1, -1, L"none", 0, 0);
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK:
        button = button_name(msg, &bit);
        m->clicks = (msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK) ? 2 : 1;
        m->buttons |= bit;
        SetCapture(hwnd);
        /* The keys go to Edge's window, as when the page is clicked on Windows. */
        if (!edge_has_focus(m)) ((move_focus_fn)VT(m->controller)[CTL_MOVE_FOCUS])(m->controller, 0 /* programmatic */);
        send_mouse(m, L"mousePressed", x, y, button, 0, 0);
        return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        button = button_name(msg, &bit);
        m->buttons &= ~bit;
        if (!m->buttons) ReleaseCapture();
        send_mouse(m, L"mouseReleased", x, y, button, 0, 0);
        return 0;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
    {
        POINT pt = { x, y };   /* screen coordinates */
        double d = GET_WHEEL_DELTA_WPARAM(wp) * 100.0 / WHEEL_DELTA;

        ScreenToClient(hwnd, &pt);
        if (msg == WM_MOUSEWHEEL) send_mouse(m, L"mouseWheel", pt.x, pt.y, L"none", 0, -d);
        else send_mouse(m, L"mouseWheel", pt.x, pt.y, L"none", d, 0);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (m->buttons && (HWND)lp != hwnd)
        {
            int buttons = m->buttons;
            m->buttons = 0;
            send_mouse(m, L"mouseReleased", m->last_move.x, m->last_move.y,
                       buttons & 1 ? L"left" : buttons & 2 ? L"right" : L"middle", 0, 0);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------- each view ---------- */

/* EmbeddedBrowserWebView's window (in the game's process) somewhere in the view. */
static BOOL CALLBACK find_box_proc(HWND w, LPARAM lp)
{
    WCHAR cls[32];
    DWORD pid = 0;

    GetWindowThreadProcessId(w, &pid);
    if (pid != self_pid || !GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcscmp(cls, L"Chrome_WidgetWin_0"))
        return TRUE;
    *(HWND *)lp = w;
    return FALSE;
}

static HWND find_box(HWND view)
{
    HWND box = NULL;

    EnumChildWindows(view, find_box_proc, (LPARAM)&box);
    return box;
}

/* The game's view (RebornSocialView43, RebornLibraryView44, ...) that is or holds hwnd. */
static BOOL reborn_view(HWND hwnd, WCHAR *cls, int size)
{
    for (; hwnd && hwnd != GetDesktopWindow(); hwnd = GetAncestor(hwnd, GA_PARENT))
        if (GetClassNameW(hwnd, cls, size) &&
            (!wcsncmp(cls, L"RebornSocialView", 16) || !wcsncmp(cls, L"RebornLibraryView", 17)))
            return TRUE;
    return FALSE;
}

static void mirror_free(struct mirror *m, const char *why)
{
    struct mirror **p;

    AcquireSRWLockExclusive(&mirrors_lock);
    for (p = &mirrors; *p && *p != m; p = &(*p)->next);
    if (*p) *p = m->next;
    ReleaseSRWLockExclusive(&mirrors_lock);
    log_msg("webview2: %ls: %s (%ld pictures from Edge)", m->cls, why, m->frames);
    for (int i = 0; i < ARRAYSIZE(m->recv); i++)
        if (m->recv[i])
        {
            ((recv_remove_fn)VT(m->recv[i])[RECV_REMOVE])(m->recv[i], m->token[i]);
            ((ref_fn)VT(m->recv[i])[2])(m->recv[i]);
        }
    if (m->popup)
    {
        KillTimer(m->popup, 1);
        SetWindowLongPtrW(m->popup, GWLP_USERDATA, 0);
        DestroyWindow(m->popup);
    }
    if (m->wic) IWICImagingFactory_Release(m->wic);
    if (m->webview) ((ref_fn)VT(m->webview)[2])(m->webview);
    if (m->controller) ((ref_fn)VT(m->controller)[2])(m->controller);
    free(m->bits);
    free(m);
}

/* Every TICK_MS on the view's thread: keeps the picture over the view. */
static void tick(struct mirror *m)
{
    HWND under;
    RECT r, cur;
    BOOL want;

    if (!IsWindow(m->view))
    {
        mirror_free(m, "the view closed");
        return;
    }
    if (!m->box || !IsWindow(m->box)) m->box = find_box(m->view);
    under = m->box ? m->box : m->view;
    GetWindowRect(under, &r);
    want = m->frames && m->box && IsWindowVisible(under) && !IsIconic(m->top) && r.right > r.left &&
           r.bottom > r.top;
    if (want)
    {
        GetWindowRect(m->popup, &cur);
        if (!EqualRect(&cur, &r) || !IsWindowVisible(m->popup))
            SetWindowPos(m->popup, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    }
    else if (IsWindowVisible(m->popup))
        ShowWindow(m->popup, SW_HIDE);

    if (!m->frames && !m->warned_none && GetTickCount() - m->started > NO_PICTURE_MS)
    {
        m->warned_none = TRUE;
        log_msg("webview2: %ls: no picture from Edge after %d s", m->cls, NO_PICTURE_MS / 1000);
    }
}

/* On the game window's thread: a click on the game takes the keys back from Edge's window (on
 * Windows, Edge's window is a child of the game's and the click lands next to it). */
static LRESULT CALLBACK game_mouse(int code, WPARAM wp, LPARAM lp)
{
    MOUSEHOOKSTRUCT *ms = (MOUSEHOOKSTRUCT *)lp;
    HWND focus, top = NULL;
    struct mirror *m;

    if (code == HC_ACTION && ms && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN) &&
        (focus = GetFocus()))
    {
        HWND root = GetAncestor(ms->hwnd, GA_ROOT);

        AcquireSRWLockShared(&mirrors_lock);
        for (m = mirrors; m; m = m->next)
            if (m->top == root && m->box && (focus == m->box || IsChild(m->box, focus))) top = m->top;
        ReleaseSRWLockShared(&mirrors_lock);
        if (top) SetFocus(top);
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

static void hook_game_mouse(HWND top)
{
    static DWORD hooked_thread;
    DWORD thread = GetWindowThreadProcessId(top, NULL);

    if (!thread || thread == hooked_thread) return;
    if (SetWindowsHookExW(WH_MOUSE, game_mouse, NULL, thread)) hooked_thread = thread;
    else log_msg("webview2: can't watch the game's clicks (error %lu); clicking the game may not take the keys "
                 "back from Reborn Social", GetLastError());
}

static void subscribe(struct mirror *m, int slot, int kind)
{
    void *recv = NULL;

    if (FAILED(((get_receiver_fn)VT(m->webview)[WV_GET_RECEIVER])(m->webview, event_name[kind], &recv)) || !recv)
        return;
    if (FAILED(((recv_add_fn)VT(recv)[RECV_ADD])(recv, &event_handlers[kind], &m->token[slot])))
    {
        ((ref_fn)VT(recv)[2])(recv);
        log_msg("webview2: %ls: can't listen to %ls", m->cls, event_name[kind]);
        return;
    }
    m->recv[slot] = recv;
}

/* A controller for one of the game's views is ready (on the view's thread). */
static void mirror_start(HWND parent, void *controller)
{
    static LONG registered;
    WCHAR cls[32] = L"", *params;
    struct mirror *m, *old;
    size_t n;

    if (!enabled || !IsWindow(parent)) return;
    if (!reborn_view(parent, cls, ARRAYSIZE(cls)))
    {
        GetClassNameW(parent, cls, ARRAYSIZE(cls));
        log_msg("webview2: a WebView2 in a %ls window, not one of the game's views: left alone", cls);
        return;
    }
    if (!(m = calloc(1, sizeof(*m)))) return;
    m->view = parent;
    m->top = GetAncestor(parent, GA_ROOT);
    m->box = find_box(parent);
    m->thread = GetCurrentThreadId();
    m->started = GetTickCount();
    m->cursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    m->last_move.x = m->last_move.y = -1;
    lstrcpynW(m->cls, cls, ARRAYSIZE(m->cls));
    m->controller = controller;
    ((ref_fn)VT(controller)[1])(controller);
    if (FAILED(((get_ptr_fn)VT(controller)[CTL_GET_WEBVIEW])(controller, &m->webview)) || !m->webview)
    {
        log_msg("webview2: %ls: no ICoreWebView2 from the controller", cls);
        mirror_free(m, "not drawn by the game");
        return;
    }

    /* A view gets a new controller when it opens again: the old one's mirror goes. */
    AcquireSRWLockShared(&mirrors_lock);
    for (old = mirrors; old && old->view != parent; old = old->next);
    ReleaseSRWLockShared(&mirrors_lock);
    if (old && old->thread == m->thread) mirror_free(old, "the view got a new WebView2");

    if (!InterlockedExchange(&registered, 1))
    {
        WNDCLASSW wc = { CS_DBLCLKS, mirror_proc, 0, 0, self_inst, NULL, NULL, NULL, NULL, MIRROR_CLASS };
        RegisterClassW(&wc);
    }
    m->popup = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, MIRROR_CLASS, L"", WS_POPUP | WS_CLIPSIBLINGS,
                               0, 0, 1, 1, m->top, NULL, self_inst, m);
    if (!m->popup)
    {
        log_msg("webview2: %ls: can't create the window for Edge's page (error %lu)", cls, GetLastError());
        mirror_free(m, "not drawn by the game");
        return;
    }
    AcquireSRWLockExclusive(&mirrors_lock);
    m->next = mirrors;
    mirrors = m;
    ReleaseSRWLockExclusive(&mirrors_lock);

    subscribe(m, 0, H_FRAME);
    subscribe(m, 1, H_DIALOG);
    subscribe(m, 2, H_FILE);
    subscribe(m, 3, H_BINDING);
    devtools(m, L"Page.enable", NULL, TRUE);
    devtools(m, L"Runtime.enable", NULL, TRUE);
    devtools(m, L"Runtime.addBinding", L"{\"name\":\"" BINDING L"\"}", TRUE);
    if ((params = malloc(3 * sizeof(page_script) + 64 * sizeof(WCHAR))))
    {
        n = swprintf(params, 32, L"{\"source\":\"");
        n += json_escape(page_script, params + n, 3 * ARRAYSIZE(page_script));
        wcscpy(params + n, L"\"}");
        devtools(m, L"Page.addScriptToEvaluateOnNewDocument", params, TRUE);
        n = swprintf(params, 32, L"{\"expression\":\"");
        n += json_escape(page_script, params + n, 3 * ARRAYSIZE(page_script));
        wcscpy(params + n, L"\"}");
        devtools(m, L"Runtime.evaluate", params, TRUE);
        free(params);
    }
    devtools(m, L"Page.setInterceptFileChooserDialog", L"{\"enabled\":true}", TRUE);
    devtools(m, L"Page.startScreencast",
             L"{\"format\":\"jpeg\",\"quality\":90,\"maxWidth\":4096,\"maxHeight\":4096,\"everyNthFrame\":1}", TRUE);
    SetTimer(m->popup, 1, TICK_MS, NULL);
    hook_game_mouse(m->top);
    log_msg("webview2: %ls: WebView2 is ready; Edge's page will be drawn by the game", cls);
}

/* social.c: a RebornSocialView / RebornLibraryView window was just created and WebView2 is installed. */
void RebornWebView2Track(HWND view)
{
    if (enabled && view && !policy_set) set_policy();   /* WebView2 came after the game started */
}

/* social.c, from RebornSocialInstall: decides whether the game draws WebView2's page. */
void RebornWebView2Install(HMODULE native, BOOL webview2)
{
    char env[8];
    DWORD len = GetEnvironmentVariableA("REBORN_WEBVIEW2_MIRROR", env, sizeof(env)), old;
    BOOL mac = wine_on_macos();
    HMODULE self;
    void **slot;

    self_pid = GetCurrentProcessId();
    if (len == 1 && env[0] == '0')
    {
        if (mac) log_msg("webview2: REBORN_WEBVIEW2_MIRROR=0, Edge's page stays in Edge's own window");
        return;
    }
    if (!mac && !(len == 1 && env[0] == '1')) return;
    if (!(slot = import_slot(native, "kernel32.dll", "GetProcAddress")))
    {
        log_msg("webview2: Match3D.Native.dll doesn't import GetProcAddress; Reborn Social and Browse poses "
                "stay invisible");
        return;
    }
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (const WCHAR *)hook_gpa, &self);
    self_inst = self;
    orig_gpa = (FARPROC (WINAPI *)(HMODULE, LPCSTR))*slot;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
    {
        log_msg("webview2: can't change Match3D.Native.dll's imports (error %lu); Reborn Social and Browse "
                "poses stay invisible", GetLastError());
        return;
    }
    InterlockedExchangePointer(slot, (void *)hook_gpa);
    VirtualProtect(slot, sizeof(*slot), old, &old);
    enabled = TRUE;
    log_msg("webview2: %s: the game draws WebView2's page itself (REBORN_WEBVIEW2_MIRROR=0 turns this off)",
            mac ? "Wine runs on macOS" : "REBORN_WEBVIEW2_MIRROR=1");
    if (webview2) set_policy();
}
