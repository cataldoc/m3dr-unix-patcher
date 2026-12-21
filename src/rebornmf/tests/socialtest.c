/* Tests social.c against fakesocial.c (built next to this program).
 *   x86_64-w64-mingw32-gcc -O2 -shared -o fakesocial.dll fakesocial.c
 *   x86_64-w64-mingw32-gcc -O2 -I.. -o socialtest.exe socialtest.c ../social.c ../wv2mirror.c \
 *       -lole32 -lgdi32 -luuid
 *   wine socialtest.exe          (REBORN_SOCIAL_BROWSER=0 in the environment: nothing is hooked)
 * Use a scratch prefix whose browser only records the link, so no real browser opens:
 *   wine reg add 'HKCU\Software\Wine\WineBrowser' /v Browsers /d /path/to/record-link.sh /f
 * The program adds and removes HKCU\Software\Microsoft\EdgeUpdate\Clients\{F3017226-...}
 * itself to stand in for an installed WebView2. Prints PASS or FAIL lines. */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "rebornmf.h"

void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }

BOOL readable(const BYTE *start, SIZE_T size)
{
    MEMORY_BASIC_INFORMATION mbi;
    for (const BYTE *p = start; p < start + size; p = (const BYTE *)mbi.BaseAddress + mbi.RegionSize)
        if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return FALSE;
    return TRUE;
}

#define WV2_KEY L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"

static volatile BYTE *flag;
static const BYTE *store;   /* the fake runtime's flag store */
static BYTE store_bytes[7];
static LPTHREAD_START_ROUTINE social_thread;
static const WCHAR **fake_class;
static BYTE flag_at_end;    /* the flag right when the threads ended, before anything could clear it */
static int failed;

/* n clicks at once; returns the first thread's exit code. */
static DWORD run_clicks(int n)
{
    DWORD code = 99;
    HANDLE t[4];

    DWORD until = GetTickCount() + 5000;
    MSG msg;

    for (int i = 0; i < n; i++) t[i] = CreateThread(NULL, 0, social_thread, NULL, 0, NULL);
    /* Like the game's main thread, keep handling messages: a child window's creation and a style
     * change on the game window send messages to the thread that owns the game window. */
    while (WaitForMultipleObjects(n, t, TRUE, 0) == WAIT_TIMEOUT && GetTickCount() < until)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }
    flag_at_end = *flag;
    GetExitCodeThread(t[0], &code);
    for (int i = 0; i < n; i++) CloseHandle(t[i]);
    Sleep(300);  /* the store gets its bytes back once the threads have ended */
    return code;
}

static DWORD run_click(void) { return run_clicks(1); }

static BOOL store_back(void) { return !memcmp(store, store_bytes, 7); }

static void expect(const char *what, BOOL ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failed++;
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(w, m, wp, lp); }

int main(void)
{
    WNDCLASSW wc = {0};
    HMODULE fake = LoadLibraryA("fakesocial.dll");
    BOOL off = GetEnvironmentVariableA("REBORN_SOCIAL_BROWSER", NULL, 0) > 0;
    DWORD code;
    HWND game;

    if (!fake) { printf("FAIL no fakesocial.dll\n"); return 1; }
    flag = (volatile BYTE *)GetProcAddress(fake, "fake_fail_flag");
    social_thread = (LPTHREAD_START_ROUTINE)GetProcAddress(fake, "fake_social_thread");
    store = (const BYTE *)GetProcAddress(fake, "fake_fail_store");
    memcpy(store_bytes, store, 7);
    wc.style = CS_GLOBALCLASS;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RebornSocialView43";
    RegisterClassW(&wc);
    wc.lpszClassName = L"RebornLibraryView44";
    RegisterClassW(&wc);
    wc.lpszClassName = L"FakeGameWindow";
    RegisterClassW(&wc);
    /* The game window, without WS_CLIPCHILDREN like Unity's. */
    game = CreateWindowExW(0, L"FakeGameWindow", L"game", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240,
                           NULL, NULL, wc.hInstance, NULL);
    *(HWND *)GetProcAddress(fake, "fake_parent") = game;
    fake_class = (const WCHAR **)GetProcAddress(fake, "fake_class");
    RegDeleteTreeW(HKEY_CURRENT_USER, WV2_KEY);

    RebornSocialInstall(fake);
    if (off)
    {
        code = run_click();
        expect("REBORN_SOCIAL_BROWSER=0: the window is created as usual", code == 0 && !*flag);
        return failed;
    }

    printf("click 1 (no WebView2): the browser opens\n");
    code = run_click();
    expect("the window call failed", code == 1);
    expect("the \"couldn't open\" flag wasn't set", !flag_at_end && !*flag);
    expect("the runtime's code is back as it was", store_back());

    printf("click 2 right after: no second browser\n");
    code = run_click();
    expect("the window call failed again", code == 1 && !flag_at_end && !*flag);

    Sleep(2000);
    printf("click 3, two seconds later: the browser opens again\n");
    code = run_click();
    expect("the window call failed, flag not set, code back", code == 1 && !flag_at_end && store_back());

    Sleep(2000);
    printf("clicks 4 and 5 at once: one browser\n");
    code = run_clicks(2);
    expect("both failed, flag not set, code back", code == 1 && !flag_at_end && store_back());

    printf("Browse poses without WebView2: left alone\n");
    *fake_class = L"RebornLibraryView44";
    code = run_click();
    expect("the window was created, the game window unchanged",
           code == 0 && !*flag && !(GetWindowLongPtrW(game, GWL_STYLE) & WS_CLIPCHILDREN));
    *fake_class = L"RebornSocialView43";

    printf("click 6 with WebView2 installed: the window is created, the game window leaves room\n");
    RegSetKeyValueW(HKEY_CURRENT_USER, WV2_KEY, L"pv", REG_SZ, L"159.0.4402.72", sizeof(L"159.0.4402.72"));
    code = run_click();
    expect("the window was created", code == 0 && *flag == 0);
    expect("the game window has WS_CLIPCHILDREN", (GetWindowLongPtrW(game, GWL_STYLE) & WS_CLIPCHILDREN) != 0);

    printf("Browse poses with WebView2 installed (game window already has it)\n");
    *fake_class = L"RebornLibraryView44";
    code = run_click();
    expect("the window was created", code == 0 && *flag == 0);
    *fake_class = L"RebornSocialView43";
    RegDeleteTreeW(HKEY_CURRENT_USER, WV2_KEY);

    printf("%s\n", failed ? "FAILED" : "ALL PASSED");
    return failed;
}
