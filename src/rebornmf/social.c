/*
 * The Reborn Social button on Wine.
 *
 * Since build 360, Match3D.Native.dll shows Reborn Social (social.match3d.top) in a Microsoft
 * Edge WebView2 view. A click starts a thread that registers the window class
 * "RebornSocialView43", creates a child window of the game window and puts WebView2 into it.
 * A Wine prefix has no WebView2 runtime, so the thread gives up and the button does nothing.
 * With the runtime installed, WebView2 draws through DirectComposition, which Wine 11.23 doesn't
 * have (its GPU process exits until WebView2 quits), unless Wine tells msedgewebview2.exe it runs
 * on Windows 8: then it draws without DirectComposition.
 *
 * This wraps user32!CreateWindowExW in Match3D.Native.dll's import table. When the runtime asks
 * for a "RebornSocialView..." window and no WebView2 runtime is installed, it opens
 * https://social.match3d.top/ in the system browser (Wine hands the link to xdg-open) and fails
 * the window. The runtime then ends that thread and tries again on the next click.
 *
 * A failed window makes the runtime set a flag that the game picks up on its own thread to show
 * "Cannot open Reborn Social". Right after its CreateWindowExW call the runtime does
 *     mov [rsp+disp8], rax          48 89 44 24 xx   (optional)
 *     test rax, rax                 48 85 c0
 *     je fail                       0f 84 rel32
 * and at fail:
 *     xchg [rip+disp32], reg8       40..47 86 (modrm: rip-relative) disp32
 * which sets that flag (build 360 jumps to fail from this call only). Clearing the flag afterwards
 * loses the race with the game's frame now and then, so when these bytes match, the xchg becomes
 * a 7-byte nop before the failed window returns, and gets its bytes back once the runtime's thread
 * has ended. When they don't match, the browser still opens and the game shows its message.
 *
 * "Browse poses" (RebornLibraryView44) uses WebView2 the same way, but its page sends the chosen
 * pose to the game through WebView2, so a browser can't stand in for it; it is left alone.
 *
 * When WebView2 is installed, both views are left to WebView2, with one change: the game window
 * has no WS_CLIPCHILDREN, and under Wine the game's picture (DXVK presenting to that window) then
 * covers its child windows, so the view flashes up and is gone. The hook adds WS_CLIPCHILDREN to
 * the game window before the view is created. Wine for macOS can't show WebView2 inside the game
 * window at all; there wv2mirror.c has the game draw Edge's page over the view.
 *
 * REBORN_SOCIAL_BROWSER=0 turns this off.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <string.h>
#include <wchar.h>
#include "rebornmf.h"

#define SOCIAL_CLASS L"RebornSocialView"
#define LIBRARY_CLASS L"RebornLibraryView"
#define SOCIAL_URL L"https://social.match3d.top/"
#define WEBVIEW2_CLIENT L"Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"

typedef HWND (WINAPI *create_window_fn)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int,
                                        HWND, HMENU, HINSTANCE, LPVOID);
static create_window_fn orig_create;
static const BYTE *native_base;
static SIZE_T native_size;
static LONG last_open;      /* GetTickCount() of the last browser start */
static LONG warned_layout;
static SRWLOCK store_lock = SRWLOCK_INIT;
static BYTE *store_at;      /* the runtime's flag store while it is a nop */
static BYTE store_bytes[7];
static LONG store_users;    /* runtime threads between a failed window and their end */

/* The WebView2 runtime registers itself here (machine-wide or for the user). */
static BOOL webview2_installed(void)
{
    static const struct { HKEY root; const WCHAR *key; } keys[] =
    {
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\" WEBVIEW2_CLIENT },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\" WEBVIEW2_CLIENT },
        { HKEY_CURRENT_USER, L"Software\\" WEBVIEW2_CLIENT },
    };

    for (int i = 0; i < ARRAYSIZE(keys); i++)
    {
        WCHAR pv[64];
        DWORD size = sizeof(pv);

        if (!RegGetValueW(keys[i].root, keys[i].key, L"pv", RRF_RT_REG_SZ, NULL, pv, &size)
            && pv[0] && wcscmp(pv, L"0.0.0.0"))
            return TRUE;
    }
    return FALSE;
}

static BOOL in_native(const BYTE *p, SIZE_T len)
{
    return p >= native_base && p + len <= native_base + native_size && readable(p, len);
}

/* Is p in one of Match3D.Native.dll's writable sections? */
static BOOL in_writable_section(const BYTE *p)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(native_base + ((IMAGE_DOS_HEADER *)native_base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);

    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        const BYTE *start = native_base + sec[i].VirtualAddress;
        if (p >= start && p < start + sec[i].Misc.VirtualSize)
            return (sec[i].Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    }
    return FALSE;
}

/* Where the runtime goes when its CreateWindowExW call (returning to ret) fails. */
static BYTE *find_fail_path(const BYTE *ret)
{
    const BYTE *p = ret, *target;

    if (!in_native(p, 14)) return NULL;
    if (p[0] == 0x48 && p[1] == 0x89 && p[2] == 0x44 && p[3] == 0x24) p += 5;
    if (p[0] != 0x48 || p[1] != 0x85 || p[2] != 0xc0 || p[3] != 0x0f || p[4] != 0x84) return NULL;
    target = p + 9 + *(const INT32 *)(p + 5);
    return in_native(target, 7) ? (BYTE *)target : NULL;
}

/* Does the fail path start by setting a flag byte in a writable section? */
static BOOL is_flag_store(const BYTE *at)
{
    if ((at[0] & 0xf8) != 0x40 || at[1] != 0x86 || (at[2] & 0xc7) != 0x05) return FALSE;
    at += 7 + *(const INT32 *)(at + 3);
    return in_native(at, 1) && in_writable_section(at);
}

static BOOL write_code(BYTE *at, const BYTE *bytes)
{
    DWORD old;

    if (!VirtualProtect(at, 7, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy(at, bytes, 7);
    VirtualProtect(at, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 7);
    return TRUE;
}

/* Called on the runtime's thread before its failed window returns, so it can't be running the
 * store. Other runtime threads only get there through this hook, which counts them. */
static BOOL silence_fail_store(BYTE *at)
{
    static const BYTE nop7[7] = { 0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00 };
    BOOL ok = TRUE;

    AcquireSRWLockExclusive(&store_lock);
    if (store_users) ok = (at == store_at);   /* already a nop for an earlier click */
    else if (!is_flag_store(at)) ok = FALSE;
    else
    {
        memcpy(store_bytes, at, 7);
        if ((ok = write_code(at, nop7))) store_at = at;
    }
    if (ok) store_users++;
    ReleaseSRWLockExclusive(&store_lock);
    return ok;
}

static void restore_fail_store(void)
{
    AcquireSRWLockExclusive(&store_lock);
    if (!--store_users && !write_code(store_at, store_bytes))
        log_msg("social: can't put back the runtime's \"Cannot open Reborn Social\" code");
    if (!store_users) store_at = NULL;
    ReleaseSRWLockExclusive(&store_lock);
}

/* Puts the store back once the runtime's thread (the current one) has ended. */
static DWORD WINAPI restore_thread(void *thread)
{
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    restore_fail_store();
    return 0;
}

static void restore_fail_store_later(void)
{
    HANDLE thread, t;

    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &thread,
                        SYNCHRONIZE, FALSE, 0))
    {
        if ((t = CreateThread(NULL, 0, restore_thread, thread, 0, NULL)))
        {
            CloseHandle(t);
            return;
        }
        CloseHandle(thread);
    }
    /* No way to wait: leave the nop, which only skips this "couldn't open" message. */
    log_msg("social: the runtime's \"Cannot open Reborn Social\" message stays off until the game ends");
}

static void open_in_browser(void)
{
    LONG now = (LONG)GetTickCount(), last = last_open;
    INT_PTR r;

    /* One browser start per click, even if the runtime retries at once. */
    if (last && (DWORD)(now - last) < 2000)
    {
        log_msg("social: Reborn Social was just opened in the browser, not again");
        return;
    }
    InterlockedExchange(&last_open, now ? now : 1);
    r = (INT_PTR)ShellExecuteW(NULL, L"open", SOCIAL_URL, NULL, NULL, SW_SHOWNORMAL);
    if (r > 32) log_msg("social: no WebView2 here, opened Reborn Social in the browser");
    else log_msg("social: no WebView2 here, and the browser didn't start (error %ld)", (long)r);
}

static BOOL starts_with(LPCWSTR s, LPCWSTR prefix)
{
    return !wcsncmp(s, prefix, wcslen(prefix));
}

/* Keeps the game's picture off the WebView2 view that is about to become a child of parent. */
static void make_room_for_view(LPCWSTR cls, HWND parent)
{
    static LONG logged_social, logged_library;
    LONG *logged = starts_with(cls, SOCIAL_CLASS) ? &logged_social : &logged_library;
    LONG_PTR style;

    if (!parent || !IsWindow(parent)) return;
    style = GetWindowLongPtrW(parent, GWL_STYLE);
    if (style & WS_CLIPCHILDREN)
    {
        if (!InterlockedExchange(logged, 1))
            log_msg("social: %ls opens in WebView2 (the game window already leaves room for it)", cls);
        return;
    }
    SetWindowLongPtrW(parent, GWL_STYLE, style | WS_CLIPCHILDREN);
    if (!InterlockedExchange(logged, 1))
        log_msg("social: %ls opens in WebView2; the game window now leaves room for it "
                "(style %08lx -> %08lx)", cls, (unsigned long)style,
                (unsigned long)GetWindowLongPtrW(parent, GWL_STYLE));
}

static HWND WINAPI hook_create(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y,
                               int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    BYTE *store;

    if (IS_INTRESOURCE(cls) || (!starts_with(cls, SOCIAL_CLASS) && !starts_with(cls, LIBRARY_CLASS)))
        return orig_create(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (webview2_installed())
    {
        HWND view;

        make_room_for_view(cls, parent);
        view = orig_create(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
        RebornWebView2Track(view);   /* wv2mirror.c: on a Mac, the game draws the page */
        return view;
    }
    if (!starts_with(cls, SOCIAL_CLASS))
        return orig_create(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    open_in_browser();
    if ((store = find_fail_path(__builtin_return_address(0))) && silence_fail_store(store))
        restore_fail_store_later();
    else if (!InterlockedExchange(&warned_layout, 1))
        log_msg("social: the runtime's code after its window call changed; "
                "the game may say \"Cannot open Reborn Social\" (the browser still opens)");
    SetLastError(ERROR_NOT_SUPPORTED);
    return NULL;
}

/* mod's import slot for dll!func. */
void **import_slot(HMODULE mod, const char *dll, const char *func)
{
    const BYTE *base = (const BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    void *target = GetProcAddress(GetModuleHandleA(dll), func);

    if (!dir->VirtualAddress) return NULL;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); d->Name; d++)
    {
        IMAGE_THUNK_DATA *names, *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);

        if (lstrcmpiA((const char *)base + d->Name, dll)) continue;
        if (!d->OriginalFirstThunk)
        {
            for (; slots->u1.Function; slots++)
                if (target && (void *)slots->u1.Function == target) return (void **)&slots->u1.Function;
            continue;
        }
        names = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        for (; names->u1.AddressOfData; names++, slots++)
        {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            if (!strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, func))
                return (void **)&slots->u1.Function;
        }
    }
    return NULL;
}

/* Called with Match3D.Native.dll once it is loaded. */
void RebornSocialInstall(HMODULE native)
{
    char env[8];
    DWORD len = GetEnvironmentVariableA("REBORN_SOCIAL_BROWSER", env, sizeof(env));
    IMAGE_NT_HEADERS *nt;
    HMODULE self;
    void **slot;
    DWORD old;

    if (len == 1 && env[0] == '0')
    {
        log_msg("social: REBORN_SOCIAL_BROWSER=0, the Reborn Social button stays as it is");
        return;
    }
    if (!(slot = import_slot(native, "user32.dll", "CreateWindowExW")))
    {
        log_msg("social: Match3D.Native.dll doesn't import CreateWindowExW, "
                "the Reborn Social button stays as it is");
        return;
    }
    native_base = (const BYTE *)native;
    nt = (IMAGE_NT_HEADERS *)(native_base + ((IMAGE_DOS_HEADER *)native_base)->e_lfanew);
    native_size = nt->OptionalHeader.SizeOfImage;
    /* The hook lives in this DLL: keep it loaded. */
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (const WCHAR *)hook_create, &self);
    orig_create = (create_window_fn)*slot;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
    {
        log_msg("social: can't change Match3D.Native.dll's imports (error %lu), "
                "the Reborn Social button stays as it is", GetLastError());
        return;
    }
    InterlockedExchangePointer(slot, (void *)hook_create);
    VirtualProtect(slot, sizeof(*slot), old, &old);
    log_msg("social: the Reborn Social button opens %ls in the browser while there's no WebView2 (%s now)",
            SOCIAL_URL, webview2_installed() ? "WebView2 installed" : "none installed");
    RebornWebView2Install(native, webview2_installed());
}
