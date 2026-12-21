/* Tests wv2mirror.c with the real WebView2 runtime, laid out as in the game: a stand-in game
 * window on the main thread, and on a second thread (as Match3D.Native.dll does) a
 * RebornSocialView43 child with WebView2 in it, and later a RebornLibraryView44 whose WebView2
 * comes from CreateCoreWebView2ControllerWithOptions. REBORN_WEBVIEW2_MIRROR=1, as on a Mac.
 *   x86_64-w64-mingw32-gcc -O2 -municode -I.. -o wv2mirrortest.exe wv2mirrortest.c ../wv2mirror.c ../social.c \
 *       -lole32 -lgdi32 -luuid
 *   wine wv2mirrortest.exe [SHOTDIR]
 * Needs a prefix with WebView2 159.0.4402.72 (m3dr-patcher webview2) and a display; use a hidden
 * one (e.g. a headless gnome-shell's Xwayland), as the test windows show up and take clicks and
 * keys. With SHOTDIR, it writes SHOTDIR\N.req before some checks and waits up to 4 s for
 * SHOTDIR\N.done, so a script on the host can take screenshots. Sets and then removes the policy
 * value HKLM\Software\Policies\Microsoft\Edge\WebView2\AdditionalBrowserArguments\wv2mirrortest.exe,
 * and writes C:\wv2mirror-upload.txt for the file chooser. Prints PASS or FAIL lines. */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "rebornmf.h"

#define WV2_DLL L"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\159.0.4402.72\\EBWebView\\x64\\EmbeddedBrowserWebView.dll"
#define POLICY_KEY L"Software\\Policies\\Microsoft\\Edge\\WebView2\\AdditionalBrowserArguments"
#define UPLOAD L"C:\\wv2mirror-upload.txt"
#define ARGS L"--in-process-gpu --disable-gpu --disable-backgrounding-occluded-windows"

static DWORD t0;
void log_msg(const char *fmt, ...)
{
    va_list a;
    printf("[%5lu]   log: ", GetTickCount() - t0);
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    printf("\n"); fflush(stdout);
}

/* social.c needs it; not used here */
BOOL readable(const BYTE *start, SIZE_T size) { return FALSE; }

static int failed;
static void check(BOOL ok, const char *fmt, ...)
{
    va_list a;
    printf("[%5lu] %s: ", GetTickCount() - t0, ok ? "PASS" : "FAIL");
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    printf("\n"); fflush(stdout);
    if (!ok) failed++;
}

#define VT(o) (*(void ***)(o))
typedef HRESULT (STDMETHODCALLTYPE *CreateCtlFn)(void *, HWND, void *);
typedef HRESULT (STDMETHODCALLTYPE *CreateCtlOptsFn)(void *, HWND, void *, void *);
typedef HRESULT (STDMETHODCALLTYPE *PutBoundsFn)(void *, RECT);
typedef HRESULT (STDMETHODCALLTYPE *PutBoolFn)(void *, BOOL);
typedef HRESULT (STDMETHODCALLTYPE *GetPtrFn)(void *, void **);
typedef HRESULT (STDMETHODCALLTYPE *QIFn)(void *, REFIID, void **);
typedef HRESULT (STDMETHODCALLTYPE *StrFn)(void *, PCWSTR);
typedef HRESULT (STDMETHODCALLTYPE *ScriptFn)(void *, PCWSTR, void *);
typedef HRESULT (STDMETHODCALLTYPE *NoArgFn)(void *);
typedef ULONG (STDMETHODCALLTYPE *RefFn)(void *);
typedef HRESULT (WINAPI *CreateEnvFn)(BOOL, int, PCWSTR, IUnknown *, void *);

static const GUID iid_env10 = { 0xee0eb9df, 0x6f12, 0x46ce, { 0xb5, 0x3f, 0x3f, 0x47, 0xb9, 0xc9, 0x28, 0xe0 } };

static HWND game, view, view2;
static void *env, *controller, *webview, *controller2;
static WCHAR script_result[512];
static BOOL script_done;
static volatile LONG dialogs_answered, files_answered;

/* The game's handlers (WebView2 gets the patch's wrappers around them). */
typedef struct Handler { void **vtbl; LONG ref; int kind; } Handler;
static HRESULT STDMETHODCALLTYPE H_QI(Handler *h, REFIID riid, void **pp) { *pp = h; h->ref++; return S_OK; }
static ULONG STDMETHODCALLTYPE H_AddRef(Handler *h) { return ++h->ref; }
static ULONG STDMETHODCALLTYPE H_Release(Handler *h) { return --h->ref; }
static HRESULT STDMETHODCALLTYPE H_Invoke(Handler *h, HRESULT hr, void *obj);
static void *hvtbl[] = { H_QI, H_AddRef, H_Release, H_Invoke };
static Handler env_handler = { hvtbl, 1, 0 }, ctl_handler = { hvtbl, 1, 1 }, script_handler = { hvtbl, 1, 2 },
               ctl2_handler = { hvtbl, 1, 3 };

/* Green square top left, yellow square bottom right, a click counter, a text field, a list, a file
 * field, a pointer area, and a long page to scroll. */
static const WCHAR page[] =
    L"<html><body style='margin:0;background:#e0109a;color:white;font:20px sans-serif;height:3000px'>"
    L"<div style='position:fixed;left:0;top:0;width:60px;height:60px;background:#00ff40'></div>"
    L"<div style='position:fixed;right:0;bottom:0;width:60px;height:60px;background:#ffee00'></div>"
    L"<p style='position:fixed;left:80px;top:10px;margin:0'>wv2mirrortest clicks <span id=c>0</span></p>"
    L"<input id=t style='position:fixed;left:80px;top:60px;width:150px;height:28px'>"
    L"<select id=s style='position:fixed;left:260px;top:60px;width:120px;height:28px'>"
    L"<option>one<option>two<option>three</select>"
    L"<input id=f type=file style='position:fixed;left:80px;top:110px;width:200px'>"
    L"<div id=p style='position:fixed;left:80px;top:160px;width:150px;height:60px;background:#2040ff;"
    L"cursor:pointer'>link</div>"
    L"<script>var c=0,changes=0;document.addEventListener('mousedown',function(){document.getElementById('c')"
    L".textContent=++c;});document.getElementById('s').addEventListener('change',function(){changes++;});"
    L"</script></body></html>";

static void put_bounds(void *ctl, int w, int h)
{
    RECT r = { 0, 0, w, h };
    ((PutBoundsFn)VT(ctl)[6])(ctl, r);
}

static HRESULT STDMETHODCALLTYPE H_Invoke(Handler *h, HRESULT hr, void *obj)
{
    RECT r;

    switch (h->kind)
    {
    case 0:
        if (FAILED(hr) || !obj) { printf("FAIL: no WebView2 environment (%08lx)\n", hr); return S_OK; }
        env = obj;
        ((RefFn)VT(obj)[1])(obj);
        ((CreateCtlFn)VT(obj)[3])(obj, view, &ctl_handler);
        break;
    case 1:
    case 3:
        if (FAILED(hr) || !obj) { printf("FAIL: no WebView2 controller (%08lx)\n", hr); return S_OK; }
        ((RefFn)VT(obj)[1])(obj);
        if (h->kind == 1)
        {
            controller = obj;
            GetClientRect(view, &r);
            put_bounds(obj, r.right, r.bottom);
            ((PutBoolFn)VT(obj)[4])(obj, TRUE);
            ((GetPtrFn)VT(obj)[25])(obj, &webview);
            ((StrFn)VT(webview)[6])(webview, page);   /* NavigateToString */
        }
        else
        {
            void *wv = NULL;
            controller2 = obj;
            GetClientRect(view2, &r);
            put_bounds(obj, r.right, r.bottom);
            ((PutBoolFn)VT(obj)[4])(obj, TRUE);
            ((GetPtrFn)VT(obj)[25])(obj, &wv);
            ((StrFn)VT(wv)[6])(wv, L"<body style='background:#00ff40'>library</body>");
        }
        break;
    case 2:
        lstrcpynW(script_result, SUCCEEDED(hr) && obj ? (const WCHAR *)obj : L"(error)", ARRAYSIZE(script_result));
        script_done = TRUE;
        break;
    }
    return S_OK;
}

static void pump_for(DWORD ms)
{
    DWORD start = GetTickCount();
    MSG m;

    while (GetTickCount() - start < ms)
    {
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
    }
}

/* Runs js in the page (ExecuteScript) and returns its JSON result. */
static const WCHAR *run_script(const WCHAR *js)
{
    DWORD start = GetTickCount();

    script_done = FALSE;
    lstrcpyW(script_result, L"(no answer)");
    if (webview) ((ScriptFn)VT(webview)[29])(webview, js, &script_handler);
    while (!script_done && GetTickCount() - start < 3000) pump_for(20);
    return script_result;
}

static BOOL script_is(const WCHAR *js, const WCHAR *want)
{
    return !wcscmp(run_script(js), want);
}

static WCHAR shotdir[MAX_PATH];
static int shotno;
static void shot(const char *label)
{
    WCHAR path[MAX_PATH];
    DWORD start = GetTickCount(), w;
    HANDLE f;

    if (!shotdir[0]) return;
    swprintf(path, MAX_PATH, L"%ls\\%d.req", shotdir, ++shotno);
    if ((f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL)) != INVALID_HANDLE_VALUE)
    {
        WriteFile(f, label, (DWORD)strlen(label), &w, NULL);
        CloseHandle(f);
    }
    swprintf(path, MAX_PATH, L"%ls\\%d.done", shotdir, shotno);
    while (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && GetTickCount() - start < 4000) pump_for(50);
}

/* The patch's window for a view: owned by the game window, over the view's WebView2 window. */
static HWND mirror_of(HWND v)
{
    HWND box = GetWindow(v, GW_CHILD), w = NULL;
    RECT b, r;

    if (!box) return NULL;
    GetWindowRect(box, &b);
    while ((w = FindWindowExW(NULL, w, L"M3DRWebView2Mirror", NULL)))
    {
        GetWindowRect(w, &r);
        if (EqualRect(&r, &b)) return w;
    }
    return NULL;
}

static HWND box_of(HWND v)
{
    return GetWindow(v, GW_CHILD);
}

static BOOL over_box(HWND mirror, HWND v)
{
    RECT m, b;

    if (!mirror || !box_of(v)) return FALSE;
    GetWindowRect(mirror, &m);
    GetWindowRect(box_of(v), &b);
    return EqualRect(&m, &b);
}

static COLORREF pixel(HWND w, int x, int y)
{
    HDC dc = GetDC(w);
    COLORREF c = GetPixel(dc, x, y);
    ReleaseDC(w, dc);
    return c;
}

static BOOL near_color(COLORREF c, int r, int g, int b)
{
    return abs(GetRValue(c) - r) < 40 && abs(GetGValue(c) - g) < 40 && abs(GetBValue(c) - b) < 40;
}

static void mouse(DWORD flags, int x, int y, int wheel)
{
    INPUT in = {0};
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);

    in.type = INPUT_MOUSE;
    in.mi.dx = x * 65535 / (sw - 1);
    in.mi.dy = y * 65535 / (sh - 1);
    in.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
    in.mi.mouseData = wheel;
    SendInput(1, &in, sizeof(INPUT));
}

/* Clicks at x, y in w's client area. */
static void click(HWND w, int x, int y)
{
    POINT pt = { x, y };

    ClientToScreen(w, &pt);
    SetCursorPos(pt.x, pt.y);
    mouse(0, pt.x, pt.y, 0);
    pump_for(100);
    mouse(MOUSEEVENTF_LEFTDOWN, pt.x, pt.y, 0);
    mouse(MOUSEEVENTF_LEFTUP, pt.x, pt.y, 0);
    pump_for(400);
}

static void key(WORD vk)
{
    INPUT in[2] = {0};

    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    pump_for(80);
}

/* Answers the patch's message box (OK) and its open dialog (the upload file), as a player would. */
static BOOL CALLBACK answer(HWND w, LPARAM lp)
{
    static HWND answered[8];
    WCHAR cls[32], title[64];
    HWND owner = GetWindow(w, GW_OWNER);
    int i;

    for (i = 0; i < ARRAYSIZE(answered) && answered[i] != w; i++);
    if (i < ARRAYSIZE(answered)) return TRUE;   /* still closing */
    if (!IsWindowVisible(w) || !GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcscmp(cls, L"#32770")) return TRUE;
    if (!owner || !GetClassNameW(owner, cls, ARRAYSIZE(cls)) || wcscmp(cls, L"M3DRWebView2Mirror")) return TRUE;
    GetWindowTextW(w, title, ARRAYSIZE(title));
    memmove(answered + 1, answered, sizeof(answered) - sizeof(*answered));
    answered[0] = w;
    if (!wcscmp(title, L"Match3D Reborn"))
    {
        PostMessageW(w, WM_COMMAND, IDOK, 0);
        InterlockedIncrement(&dialogs_answered);
    }
    else
    {
        if (!SetDlgItemTextW(w, 1148, UPLOAD)) SetDlgItemTextW(w, 1152, UPLOAD);
        PostMessageW(w, WM_COMMAND, IDOK, 0);
        InterlockedIncrement(&files_answered);
    }
    return TRUE;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Match3D.Native.dll's thread for the views. */
static DWORD WINAPI views_thread(void *arg)
{
    WNDCLASSW wc = {0};
    HMODULE dll, from = NULL;
    CreateEnvFn create;
    HWND mirror, mirror2, focus;
    RECT b, gr;
    WCHAR expect[64];
    POINT pt;
    void *env10 = NULL, *opts = NULL;

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = CreateSolidBrush(RGB(20, 20, 20));
    wc.lpszClassName = L"RebornSocialView43";
    RegisterClassW(&wc);
    wc.lpszClassName = L"RebornLibraryView44";
    RegisterClassW(&wc);
    view = CreateWindowExW(0, L"RebornSocialView43", L"", WS_CHILD | WS_VISIBLE, 150, 100, 560, 380, game, NULL,
                           wc.hInstance, NULL);
    RebornWebView2Track(view);

    if (!(dll = LoadLibraryW(WV2_DLL)) ||
        !(create = (CreateEnvFn)GetProcAddress(dll, "CreateWebViewEnvironmentWithOptionsInternal")))
    {
        printf("FAIL: no WebView2 159.0.4402.72 in this prefix\n");
        failed++;
        return 1;
    }
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (const WCHAR *)create, &from);
    check(from && from != dll, "GetProcAddress hands out the patch's CreateWebViewEnvironmentWithOptionsInternal");
    create(TRUE, 0, L"C:\\wv2mirrortest-data", NULL, &env_handler);
    for (DWORD start = GetTickCount(); GetTickCount() - start < 15000 && !(mirror = mirror_of(view)); ) pump_for(100);
    pump_for(1500);
    mirror = mirror_of(view);
    check(mirror != NULL, "the patch's window %p is over the view's WebView2 window", mirror);
    if (!mirror) return 1;
    check(GetWindow(mirror, GW_OWNER) == game, "the game window owns it");
    check(IsWindowVisible(mirror), "it is visible");
    GetClientRect(mirror, &b);
    check(near_color(pixel(mirror, 10, 10), 0x00, 0xff, 0x40), "it shows the page's green square top left (%06lx)",
          pixel(mirror, 10, 10));
    /* the page has a scroll bar on the right */
    check(near_color(pixel(mirror, b.right - 40, b.bottom - 10), 0xff, 0xee, 0x00),
          "and the yellow one bottom right (%06lx)", pixel(mirror, b.right - 40, b.bottom - 10));
    shot("1 mirror");

    click(mirror, 400, 300);
    check(script_is(L"'clicks '+c", L"\"clicks 1\""), "a click reaches the page (%ls)", script_result);

    click(mirror, 120, 74);
    key('A'); key('B'); key(VK_BACK); key('C');
    pump_for(300);
    check(script_is(L"document.getElementById('t').value", L"\"ac\""), "typing reaches the clicked field (%ls)",
          script_result);
    shot("2 typed");

    GetClientRect(game, &gr);
    click(game, 40, gr.bottom - 40);
    focus = GetFocus();
    {
        WCHAR fc[64] = L"";
        if (focus) GetClassNameW(focus, fc, ARRAYSIZE(fc));
        check(focus == game, "a click on the game gives the keys back to it (focus %p %ls)", focus, fc);
    }

    pt.x = 150; pt.y = 190;
    ClientToScreen(mirror, &pt);
    SetCursorPos(pt.x, pt.y);
    mouse(0, pt.x + 1, pt.y, 0);
    pump_for(150);
    mouse(0, pt.x, pt.y, 0);
    pump_for(500);
    check(GetCursor() == LoadCursorW(NULL, (LPCWSTR)IDC_HAND), "the page's pointer shows over a link");

    click(mirror, 320, 74);
    check(script_is(L"!!document.querySelector('[data-m3dr-select]')", L"true"), "a click on a list opens it in the page");
    shot("3 list open");
    run_script(L"(function(){var r=document.querySelector('[data-m3dr-select]').children[1].getBoundingClientRect();"
               L"return Math.round(r.left+10)+','+Math.round(r.top+r.height/2)})()");
    {
        int x = 0, y = 0;
        swscanf(script_result, L"\"%d,%d\"", &x, &y);
        click(mirror, x, y);
    }
    check(script_is(L"document.getElementById('s').value+' '+changes", L"\"two 1\""), "picking an entry selects it (%ls)",
          script_result);

    pt.x = 300; pt.y = 300;
    ClientToScreen(mirror, &pt);
    SetCursorPos(pt.x, pt.y);
    mouse(0, pt.x, pt.y, 0);
    pump_for(100);
    mouse(MOUSEEVENTF_WHEEL, pt.x, pt.y, -WHEEL_DELTA);
    pump_for(700);
    check(wcscmp(run_script(L"scrollY"), L"0") && wcscmp(script_result, L"(no answer)"),
          "the mouse wheel scrolls the page (scrollY %ls)", script_result);
    run_script(L"scrollTo(0,0)");

    run_script(L"setTimeout(function(){document.title='confirm '+confirm('wv2mirrortest question')},50);1");
    pump_for(1500);
    check(dialogs_answered == 1 && script_is(L"document.title", L"\"confirm true\""),
          "a JavaScript dialog becomes a message box of the game (%ls)", script_result);

    click(mirror, 120, 122);
    pump_for(700);
    shot("4 file chooser");
    pump_for(800);
    check(files_answered == 1 && script_is(L"(function(){var f=document.getElementById('f').files;"
                                          L"return f.length+' '+(f[0]&&f[0].name)})()", L"\"1 wv2mirror-upload.txt\""),
          "a file field opens the game's open dialog (%ls)", script_result);

    SetWindowPos(game, NULL, 250, 120, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ((NoArgFn)VT(controller)[23])(controller);   /* NotifyParentWindowPositionChanged */
    pump_for(500);
    check(over_box(mirror, view), "it follows the game window");

    SetWindowPos(view, NULL, 60, 40, 700, 460, SWP_NOZORDER | SWP_NOACTIVATE);
    put_bounds(controller, 700, 460);
    pump_for(1500);
    GetClientRect(mirror, &b);
    swprintf(expect, ARRAYSIZE(expect), L"\"%dx%d\"", 700, 460);
    check(over_box(mirror, view) && script_is(L"innerWidth+'x'+innerHeight", expect),
          "after the view grew, it covers it and the page fits (%ls)", script_result);
    check(near_color(pixel(mirror, b.right - 40, b.bottom - 10), 0xff, 0xee, 0x00),
          "and the picture follows (%06lx)", pixel(mirror, b.right - 40, b.bottom - 10));
    shot("5 view grew");

    ShowWindow(view, SW_HIDE);
    ((PutBoolFn)VT(controller)[4])(controller, FALSE);
    pump_for(500);
    check(!IsWindowVisible(mirror), "it hides with the view");
    ShowWindow(view, SW_SHOW);
    ((PutBoolFn)VT(controller)[4])(controller, TRUE);
    pump_for(800);
    check(IsWindowVisible(mirror) && over_box(mirror, view), "it comes back with the view");

    ShowWindow(game, SW_MINIMIZE);
    pump_for(500);
    check(!IsWindowVisible(mirror), "it hides while the game is minimized");
    ShowWindow(game, SW_RESTORE);
    pump_for(800);
    check(IsWindowVisible(mirror) && over_box(mirror, view), "it comes back when the game is restored");

    ((NoArgFn)VT(controller)[24])(controller);   /* Close */
    pump_for(800);
    check(!IsWindowVisible(mirror), "it hides when the view's WebView2 closes");
    DestroyWindow(view);
    pump_for(300);
    check(!IsWindow(mirror), "it goes away with the view");

    view2 = CreateWindowExW(0, L"RebornLibraryView44", L"", WS_CHILD | WS_VISIBLE, 300, 60, 400, 400, game, NULL,
                            wc.hInstance, NULL);
    RebornWebView2Track(view2);
    if (SUCCEEDED(((QIFn)VT(env)[0])(env, &iid_env10, &env10)) && env10 &&
        SUCCEEDED(((GetPtrFn)VT(env10)[20])(env10, &opts)) && opts)   /* CreateCoreWebView2ControllerOptions */
        ((CreateCtlOptsFn)VT(env10)[21])(env10, view2, opts, &ctl2_handler);
    else
        printf("FAIL: no ICoreWebView2Environment10\n");
    for (DWORD start = GetTickCount(); GetTickCount() - start < 10000 && !(mirror2 = mirror_of(view2)); ) pump_for(100);
    pump_for(1000);
    mirror2 = mirror_of(view2);
    check(mirror2 && IsWindowVisible(mirror2) && near_color(pixel(mirror2, 20, 20), 0x00, 0xff, 0x40),
          "a view from CreateCoreWebView2ControllerWithOptions is drawn too");
    shot("6 library");
    if (controller2) ((NoArgFn)VT(controller2)[24])(controller2);
    DestroyWindow(view2);
    pump_for(500);
    return 0;
}

int wmain(int argc, WCHAR **argv)
{
    WNDCLASSW wc = {0};
    WCHAR exe[MAX_PATH], *name, value[512];
    DWORD size = sizeof(value), w;
    HANDLE thread, f;
    MSG m;

    t0 = GetTickCount();
    if (argc > 1) lstrcpynW(shotdir, argv[1], MAX_PATH);
    SetEnvironmentVariableW(L"REBORN_WEBVIEW2_MIRROR", L"1");
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    name = wcsrchr(exe, L'\\') + 1;
    /* What patch 1.4.1's first Mac test left: only --in-process-gpu. */
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, POLICY_KEY, name, REG_SZ, L"--in-process-gpu", sizeof(L"--in-process-gpu"));
    RebornWebView2Install(GetModuleHandleW(NULL), TRUE);
    value[0] = 0;
    RegGetValueW(HKEY_LOCAL_MACHINE, POLICY_KEY, name, RRF_RT_REG_SZ, NULL, value, &size);
    check(!wcscmp(value, ARGS), "policy for %ls is \"%ls\"", name, value);
    if ((f = CreateFileW(UPLOAD, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL)) != INVALID_HANDLE_VALUE)
    {
        WriteFile(f, "upload\n", 7, &w, NULL);
        CloseHandle(f);
    }

    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = CreateSolidBrush(RGB(30, 60, 200));
    wc.lpszClassName = L"M3DRMirrorTestGame";
    RegisterClassW(&wc);
    game = CreateWindowExW(0, L"M3DRMirrorTestGame", L"wv2mirrortest game",
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_VISIBLE, 100, 60, 900, 640, NULL, NULL,
                           wc.hInstance, NULL);
    SetForegroundWindow(game);
    SetFocus(game);
    thread = CreateThread(NULL, 0, views_thread, NULL, 0, NULL);
    while (MsgWaitForMultipleObjects(1, &thread, FALSE, 100, QS_ALLINPUT) != WAIT_OBJECT_0)
    {
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        EnumWindows(answer, 0);
    }
    DestroyWindow(game);
    RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, POLICY_KEY, name);
    DeleteFileW(UPLOAD);
    printf("%s\n", failed ? "FAILED" : "ALL PASSED");
    return failed != 0;
}
