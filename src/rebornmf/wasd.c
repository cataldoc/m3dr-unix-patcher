/*
 * Reborn's WASD movement under Wine: diagnostics and a fix for stuck keys.
 *
 * Match3D.Native.dll moves the avatar in one function (+0x76640 in game
 * build reborn-2026.12.11.301, +0x20af20 in .326, +0x21ca10 in .355,
 * +0x22ceb0 in .392) that
 * runs every frame while the WASD setting is on. It reads the four movement
 * keys with Unity's Input.GetKey and gives up when:
 *  - Ctrl or Alt (left or right) is held, by Unity's account;
 *  - the free-fly camera (up to .313 and from .355), the home editor or a
 *    non-walking avatar is active;
 *  - a UI.InputField or TMP_InputField has keyboard focus.
 * It calls these through function pointers it stores in its .data section.
 *
 * Unity keeps its own key state (from raw input). If it misses a key release,
 * for example Alt after an Alt+Tab on X11, Unity thinks the key is still held.
 * The game seems fine, but WASD never moves. The wrappers here:
 *  - ignore a Ctrl/Alt that Unity reports as held while Wine says it is up;
 *  - report a movement key as held when Wine sees it held and the game window
 *    is in front, in case Unity misses it;
 *  - log once a second while a movement key is held: what Unity and Wine
 *    report, and which of the checks above the movement function reached.
 * They only change results for calls made from the movement function.
 *
 * The movement function also does nothing unless the game's "login" class
 * has its static byte +0x89 set. That byte is 0 while you host the room you
 * are in (in rooms hosted by others it is 1), so WASD never worked in your own
 * room. Nothing in the movement itself needs it: WASD sends the same
 * "~action2/walk" command as clicking the floor. The stop on key release
 * (a walk to the spot the avatar stands on) has the same check. Both are
 * skipped (skip_host_check). Set REBORN_WASD_HOSTFIX=0 in the environment to
 * keep them.
 *
 * Nothing here is at a fixed address. Game updates move this code and the
 * pointers around without changing the code itself (builds .298 and .301
 * moved the .data section each time), so the code is found by its bytes:
 * the patterns below. "??" stands for an address that moves with the code or
 * the data; every other byte must match. Builds .326 and .355 compiled the
 * movement function differently (same checks, other instructions; .355 calls
 * FLAG_FN for the login check and checks the free-fly camera first, in a
 * function of its own), so each has a layout of its own; the first one that
 * matches is used. .392 has .355's code with a bigger stack frame and longer
 * jumps (the function grew by 0x3f bytes after the login check), which are
 * part of the patterns, so it has a layout too. If the code changes again,
 * nothing matches: the movement hooks (the Ctrl/Alt fix and the diagnostics)
 * stay off, but a call-based fallback (find_host_checks_calls) still patches
 * the two login-check calls when they keep their shape — from .343 on both
 * are "call FLAG_FN; test al,al; je" — so WASD keeps working in rooms you
 * host until a layout for the new build is added. tools/m3dr_tool.py
 * (WASD_*) runs the same search for "m3dr-patcher check": keep the patterns
 * the same in both.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "rebornmf.h"

/* GameAssembly RVAs of the IL2CPP class variables the movement function checks.
   GameAssembly.dll has stayed the same; the patterns below contain the login
   class's (b9 e0 f1 63 06 = mov ecx,0x663f1e0). */
#define GA_WALK_CLASS    0x65a45c8  /* static field 0: the local avatar ("walk") */
#define GA_FLAG_CLASS    0x663f1e0  /* "login": static byte +0x89 must be set (0 while hosting) */
#define GA_FREEFLY_CLASS 0x663bab8  /* static field +8: the free-fly camera */

enum slot_id { SLOT_GETKEY, SLOT_CAMERA_MAIN, SLOT_ES_CURRENT, SLOT_TMP_FOCUSED, SLOT_UI_FOCUSED, SLOT_COUNT };

/* Where the movement function checks the free-fly camera (describe_checks). */
enum freefly { FREEFLY_NONE, FREEFLY_AFTER_MODE, FREEFLY_FIRST };

/* The movement function, in each layout the runtime has had. It is found by
 * its login check (anchor_code at anchor from its start; with anchor_call,
 * anchor_code follows a call of FLAG_FN there), which must occur once in the
 * code; then all of code[] must match. Calls returning into
 * [start, start + len) count as its own. slot_load[] are the offsets of the
 * instructions that read the runtime's pointers to the Unity functions:
 * "call [rip+x]" (ff 15), "mov rax,[rip+x]" (48 8b 05) or "mov r8,[rip+x]"
 * (4c 8b 05). host_code replaces host_len bytes at host_site so the login
 * check never leaves (skip_host_check). */
static const struct move_layout
{
    const char *builds;
    DWORD anchor;
    const char *anchor_code;
    BOOL anchor_call;
    DWORD len;
    struct { DWORD off; const char *code; } code[4];  /* unused entries: code NULL */
    DWORD slot_load[SLOT_COUNT];  /* in enum slot_id order */
    DWORD ga_call;                /* the call right after "mov ecx,<login class>"; 0: FLAG_FN's */
    DWORD host_site;
    const char *host_code;
    DWORD host_len;
    int first_mod;                /* the Ctrl/Alt key it reads first (Unity KeyCode) */
    enum freefly freefly;
} move_layouts[] =
{
    {
        "up to .313", 0x188,
        "38 98 89 00 00 00 0f 84 d3 06 00 00", FALSE,                   /* cmp [rax+0x89],bl; je <leave> */
        0x888,
        {
            { 0x000, "40 55 48 8d ac 24 70 fe ff ff 48 81 ec 90 02 00 00" },  /* push rbp; lea rbp,[rsp-0x190]; sub rsp,0x290 */
            { 0x08a, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3f 08 ff 15" },           /* lea r15,[keys]; mov ecx,[rdi+r15+8]; call [Input.GetKey] */
            { 0x159, "b9 e0 f1 63 06 e8" },                                   /* mov ecx,<login class>; call */
        },
        { 0x096, 0x357, 0x253, 0x2a6, 0x2d9 },
        0x15e,
        0x188, "\x48\x85\xe4\x0f\x1f\x00", 6,  /* the cmp becomes "test rsp,rsp; nop": ZF is 0 */
        305, FREEFLY_AFTER_MODE,
    },
    {
        ".326", 0x1bf,
        "80 b8 89 00 00 00 00 0f 84 4c 06 00 00", FALSE,                /* cmp byte [rax+0x89],0; je <leave> */
        0x8b6,
        {
            { 0x000, "40 55 48 8d ac 24 80 fe ff ff 48 81 ec 80 02 00 00" },  /* push rbp; lea rbp,[rsp-0x180]; sub rsp,0x280 */
            { 0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15" },           /* lea r15,[keys]; mov ecx,[rbx+r15+8]; call [Input.GetKey] */
            { 0x190, "b9 e0 f1 63 06 e8" },                                   /* mov ecx,<login class>; call */
        },
        { 0x09a, 0x377, 0x262, 0x2c0, 0x2fa },
        0x195,
        0x1c6, "\x0f\x80", 2,  /* the je becomes jo: a compare with 0 never overflows */
        306, FREEFLY_NONE,
    },
    {
        ".355", 0x19d,
        "84 c0 0f 84 4e 06 00 00", TRUE,                                /* call FLAG_FN; test al,al; je <leave> */
        0x831,
        {
            { 0x000, "40 55 48 8d ac 24 80 fe ff ff 48 81 ec 80 02 00 00" },  /* push rbp; lea rbp,[rsp-0x180]; sub rsp,0x280 */
            { 0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15" },           /* lea r15,[keys]; mov ecx,[rbx+r15+8]; call [Input.GetKey] */
            { 0x10f, "48 8b 05 ?? ?? ?? ?? 33 d2 b9 32 01 00 00 ff d0 84 c0 0f 85 eb 06 00 00 "
                     "48 8b 05 ?? ?? ?? ?? 33 d2 b9 31 01 00 00 ff d0" },      /* GetKey(LeftControl), GetKey(RightControl) */
            { 0x16f, "e8 ?? ?? ?? ?? 84 c0 0f 85 96 06 00 00 4c 89 a4 24 78 02 00 00 4c 89 ac 24 70 02 00 00 "
                     "e8 ?? ?? ?? ?? 48 8b f8 48 85 c0 0f 84 5b 06 00 00" },  /* free-fly check; the avatar; then the anchor */
        },
        { 0x09a, 0x357, 0x242, 0x2a0, 0x2da },
        0,
        0x1a4, "\x0f\x80", 2,  /* the je after the call becomes jo: "test al,al" never overflows */
        306, FREEFLY_FIRST,
    },
    {
        ".392", 0x19d,
        "84 c0 0f 84 8d 06 00 00", TRUE,                                /* call FLAG_FN; test al,al; je <leave> */
        0x870,
        {
            { 0x000, "40 55 48 8d ac 24 70 fe ff ff 48 81 ec 90 02 00 00" },  /* push rbp; lea rbp,[rsp-0x190]; sub rsp,0x290 */
            { 0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15" },           /* lea r15,[keys]; mov ecx,[rbx+r15+8]; call [Input.GetKey] */
            { 0x10f, "48 8b 05 ?? ?? ?? ?? 33 d2 b9 32 01 00 00 ff d0 84 c0 0f 85 2a 07 00 00 "
                     "48 8b 05 ?? ?? ?? ?? 33 d2 b9 31 01 00 00 ff d0" },      /* GetKey(LeftControl), GetKey(RightControl) */
            { 0x16f, "e8 ?? ?? ?? ?? 84 c0 0f 85 d5 06 00 00 4c 89 a4 24 88 02 00 00 4c 89 ac 24 80 02 00 00 "
                     "e8 ?? ?? ?? ?? 48 8b f8 48 85 c0 0f 84 9a 06 00 00" },  /* free-fly check; the avatar; then the anchor */
        },
        { 0x09a, 0x357, 0x242, 0x2a0, 0x2da },
        0,
        0x1a4, "\x0f\x80", 2,  /* as in .355 */
        306, FREEFLY_FIRST,
    },
};
#define MOVE_LAYOUTS (sizeof(move_layouts) / sizeof(move_layouts[0]))

/* The runtime's pointers to the Unity functions, in its .data section, lie at
 * these offsets from Input.GetKey's (the runtime keeps one table). */
static const struct
{
    DWORD slot;     /* offset of the pointer from Input.GetKey's */
    const char *name;
} slot_info[SLOT_COUNT] =
{
    { 0x00, "Input.GetKey" },
    { 0x18, "Camera.main" },
    { 0x30, "EventSystem.current" },
    { 0x40, "TMP_InputField.isFocused" },
    { 0x48, "InputField.isFocused" },
};

/* The function that tells whether the login flag is set (+0x75ce0 in .301,
   +0x21bfe0 in .355). Must occur once. */
#define FLAG_FN "48 83 ec 28 b9 e0 f1 63 06 e8 ?? ?? ?? ?? 48 8b 08 48 85 c9 74 21 f6 c1 01 75 1c " \
                "48 8b 81 b8 00 00 00 48 85 c0 74 10 80 b8 89 00 00 00 00 74 07 b0 01 48 83 c4 28 c3 " \
                "32 c0 48 83 c4 28 c3"
/* Its only call followed by STOP_AFTER, in the function that stops the
   avatar when the keys are released (+0x74bb0 in .301), which starts with
   STOP_HEAD right before the call. */
#define STOP_HEAD "40 53 48 83 ec 40 48 8b 02 48 8b da 48 8b 08 48 85 c9 0f 84 f1 00 00 00 " \
                  "48 89 74 24 50 48 8b 71 20 48 89 7c 24 58 48 8b 79 28 48 8b ce e8 ?? ?? ?? ?? " \
                  "84 c0 0f 84 a9 00 00 00 48 8b cf e8 ?? ?? ?? ?? 84 c0 0f 84 99 00 00 00"
#define STOP_AFTER "84 c0 0f 84 8c 00 00 00"
/* Shape of both host-check calls from .343 on ("call FLAG_FN; test al,al; je"),
   used by the call-based fallback (find_host_checks_calls). */
#define FLAG_TEST "84 c0 0f 84 ?? ?? 00 00"
/* The runtime's GameAssembly address helper, which the movement function calls
   right after "mov ecx,<login class>" (ga_call). Its second load
   reads the pointer to the variable holding GameAssembly's base, which only
   the diagnostics use (find_ga_base; check doesn't look for it). */
#define GA_HELPER "48 8b 05 ?? ?? ?? ?? 48 85 c0 74 0a 48 8b 15 ?? ?? ?? ?? 48 ff e0"

/* Found in the loaded DLL by find_code(). */
static const struct move_layout *layout;  /* the movement function's layout */
static DWORD flag_fn;            /* FLAG_FN, 0: not found */
static DWORD move_start;         /* the movement function */
static DWORD slot_rva[SLOT_COUNT];
static DWORD ga_base_ptr;        /* 0: not found, the diagnostics go without */

typedef unsigned char (*getkey_fn)(int key, void *method);
typedef void *(*static_obj_fn)(void *method);
typedef unsigned char (*bool_obj_fn)(void *obj, void *method);

static BYTE *base;
static BOOL host_check_skipped;
static void *volatile orig[SLOT_COUNT];
static void *hooks[SLOT_COUNT];

/* Counters for the current second (movement function calls only). */
static volatile LONG n_frames, n_modifier_checks, n_focus_checks, n_tmp_focused, n_ui_focused, n_camera;
static volatile LONG n_fix_modifier, n_fix_key;
static volatile LONG unity_key_true[6], unity_mod_true[4];

static const int move_keys[6] = { 'w', 'a', 's', 'd', 'z', 'q' };
static const int mod_keys[4] = { 305, 306, 307, 308 };  /* RightControl, LeftControl, RightAlt, LeftAlt */
static const int mod_vk[4] = { VK_RCONTROL, VK_LCONTROL, VK_RMENU, VK_LMENU };
static const int mod_vk_generic[4] = { VK_CONTROL, VK_CONTROL, VK_MENU, VK_MENU };
static const char *const mod_names[4] = { "RCtrl", "LCtrl", "RAlt", "LAlt" };

static BOOL from_move(void *ret)
{
#ifdef WASD_TEST_ALL_CALLERS
    return TRUE;
#endif
    return (BYTE *)ret >= base + move_start && (BYTE *)ret < base + move_start + layout->len;
}

static BOOL wine_down(int vk)
{
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

/* For the per-frame checks: Wine's state, read at most every 10 ms per key. */
static BOOL wine_down_cached(int vk)
{
    static DWORD stamp[256];
    static BOOL val[256];
    DWORD now = GetTickCount();

    if (!stamp[vk] || now - stamp[vk] >= 10)
    {
        val[vk] = wine_down(vk);
        stamp[vk] = now | 1;
    }
    return val[vk];
}

static BOOL game_in_front(void)
{
    DWORD pid = 0;
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return FALSE;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

static unsigned char hook_getkey(int key, void *method)
{
    unsigned char ret = ((getkey_fn)orig[SLOT_GETKEY])(key, method);

    if (!from_move(__builtin_return_address(0))) return ret;
    for (int i = 0; i < 6; i++)
    {
        if (key != move_keys[i]) continue;
        if (i == 0 || i == 4) InterlockedIncrement(&n_frames);  /* the forward key is read first */
        if (ret) InterlockedIncrement(&unity_key_true[i]);
        else if (wine_down_cached(move_keys[i] - 'a' + 'A') && game_in_front())
        {
            InterlockedIncrement(&n_fix_key);
            ret = 1;
        }
        return ret;
    }
    for (int i = 0; i < 4; i++)
    {
        if (key != mod_keys[i]) continue;
        if (key == layout->first_mod) InterlockedIncrement(&n_modifier_checks);
        if (ret)
        {
            InterlockedIncrement(&unity_mod_true[i]);
            if (!wine_down_cached(mod_vk[i]) && !wine_down_cached(mod_vk_generic[i]))
            {
                InterlockedIncrement(&n_fix_modifier);
                ret = 0;
            }
        }
        return ret;
    }
    return ret;
}

static void *hook_camera_main(void *method)
{
    if (from_move(__builtin_return_address(0))) InterlockedIncrement(&n_camera);
    return ((static_obj_fn)orig[SLOT_CAMERA_MAIN])(method);
}

static void *hook_es_current(void *method)
{
    if (from_move(__builtin_return_address(0))) InterlockedIncrement(&n_focus_checks);
    return ((static_obj_fn)orig[SLOT_ES_CURRENT])(method);
}

static unsigned char hook_tmp_focused(void *obj, void *method)
{
    unsigned char ret = ((bool_obj_fn)orig[SLOT_TMP_FOCUSED])(obj, method);
    if (ret && from_move(__builtin_return_address(0))) InterlockedIncrement(&n_tmp_focused);
    return ret;
}

static unsigned char hook_ui_focused(void *obj, void *method)
{
    unsigned char ret = ((bool_obj_fn)orig[SLOT_UI_FOCUSED])(obj, method);
    if (ret && from_move(__builtin_return_address(0))) InterlockedIncrement(&n_ui_focused);
    return ret;
}

/* ---------- the movement function's avatar checks, read from memory ---------- */

static BOOL rd(ULONG_PTR addr, void *out, SIZE_T size)
{
    SIZE_T got = 0;
    return addr >= 0x10000 && ReadProcessMemory(GetCurrentProcess(), (void *)addr, out, size, &got) && got == size;
}

static ULONG_PTR rdp(ULONG_PTR addr)
{
    ULONG_PTR v = 0;
    return rd(addr, &v, sizeof(v)) ? v : 0;
}

/* Il2CppObject -> class name ("ns.name") */
static void class_name(ULONG_PTR obj, char *out, int size)
{
    ULONG_PTR klass = rdp(obj), name = klass ? rdp(klass + 0x10) : 0, ns = klass ? rdp(klass + 0x18) : 0;
    char n[64] = "", s[64] = "";

    if (name) rd(name, n, sizeof(n) - 1);
    if (ns) rd(ns, s, sizeof(s) - 1);
    n[63] = s[63] = 0;
    for (char *c = n; *c; c++) if (*c < 32 || *c > 126) { *c = 0; break; }
    for (char *c = s; *c; c++) if (*c < 32 || *c > 126) { *c = 0; break; }
    wsprintfA(out, "%s%s%s", s, s[0] ? "." : "", n[0] ? n : "?");
    (void)size;
}

/* The class's static fields block (class + 0xb8) */
static ULONG_PTR class_statics(ULONG_PTR ga, DWORD class_var, char *name, int size)
{
    ULONG_PTR klass = rdp(ga + class_var), statics = 0;

    name[0] = 0;
    if (!klass || (klass & 1)) return 0;
    {
        ULONG_PTR n = rdp(klass + 0x10);
        if (n) { rd(n, name, size - 1); name[size - 1] = 0; }
        for (char *c = name; *c; c++) if (*c < 32 || *c > 126) { *c = 0; break; }
    }
    statics = rdp(klass + 0xb8);
    return statics;
}

/* The free-fly camera check: the free-fly class's static field +8 holds a
   "freeFly" object with +0x30 set (and, up to .313, +0x40 clear). Appends to
   out; returns TRUE where the movement function stops. */
static BOOL describe_freefly(ULONG_PTR ga, char *out)
{
    ULONG_PTR statics, ff = 0;
    char cname[64], ffname[96];
    BYTE ff30 = 0, ff40 = 0;
    BOOL stop;

    statics = class_statics(ga, GA_FREEFLY_CLASS, cname, sizeof(cname));
    if (statics) ff = rdp(statics + 8);
    ffname[0] = 0;
    if (ff && rdp(ff + 0x10))
    {
        class_name(ff, ffname, sizeof(ffname));
        rd(ff + 0x30, &ff30, 1);
        rd(ff + 0x40, &ff40, 1);
    }
    stop = !lstrcmpA(ffname, "freeFly") && ff30 && (layout->freefly == FREEFLY_FIRST || !ff40);
    wsprintfA(out + lstrlenA(out), "%s%s free-fly %s (%s +0x30 %u +0x40 %u)", out[0] ? ", " : "", cname,
              stop ? "STOP" : "ok", ffname[0] ? ffname : "none", ff30, ff40);
    return stop;
}

/* Describes each check in the order the movement function makes them; the
   first one marked "STOP" is where it gives up. */
static void describe_checks(char *out)
{
    ULONG_PTR ga = ga_base_ptr ? rdp(rdp((ULONG_PTR)base + ga_base_ptr)) : 0, statics, player = 0, str;
    char cname[64], pname[96], mode[80] = "";
    BYTE flag = 0, p70 = 0;
    int len = 0;
    BOOL stop = FALSE;

    out[0] = 0;
    if (!ga) { lstrcpyA(out, "GameAssembly base unknown"); return; }
    if (layout->freefly == FREEFLY_FIRST && describe_freefly(ga, out)) return;

    statics = class_statics(ga, GA_WALK_CLASS, cname, sizeof(cname));
    if (statics) player = rdp(statics);
    pname[0] = 0;
    if (player) class_name(player, pname, sizeof(pname));
    if (!player || !rdp(player + 0x10) || lstrcmpA(pname, "walk"))
    {
        wsprintfA(out + lstrlenA(out), "%savatar STOP (%s.static[0] = %s %s)", out[0] ? ", " : "", cname,
                  player ? pname : "null", player && !rdp(player + 0x10) ? "destroyed" : "");
        return;
    }
    lstrcatA(out, out[0] ? ", avatar ok" : "avatar ok");

    statics = class_statics(ga, GA_FLAG_CLASS, cname, sizeof(cname));
    if (!statics || !rd(statics + 0x89, &flag, 1))
    {
        wsprintfA(out + lstrlenA(out), ", %s statics STOP (not set)", cname);
        return;
    }
    stop = !flag && !host_check_skipped;
    wsprintfA(out + lstrlenA(out), ", %s+0x89 %s (%u)", cname,
              flag ? "ok" : stop ? "STOP" : "skipped (host fix)", flag);
    if (stop) return;

    rd(player + 0x70, &p70, 1);
    wsprintfA(out + lstrlenA(out), ", walk+0x70 %s (%u)", p70 ? "ok" : "STOP", p70);
    if (!p70) return;

    str = rdp(player + 0x100);
    if (str && rd(str + 0x10, &len, 4) && len >= 0 && len <= 64)
    {
        WCHAR w[65] = { 0 };
        rd(str + 0x14, w, len * sizeof(WCHAR));
        WideCharToMultiByte(CP_UTF8, 0, w, len, mode, sizeof(mode) - 1, NULL, NULL);
        CharLowerA(mode);
        stop = strstr(mode, "editor") != NULL;
    }
    else stop = TRUE;
    wsprintfA(out + lstrlenA(out), ", mode \"%s\"%s %s", mode, str ? "" : " (null)", stop ? "STOP" : "ok");
    if (stop || layout->freefly != FREEFLY_AFTER_MODE) return;
    describe_freefly(ga, out);
}

/* ---------- finding the code (patterns at the top of this file) ---------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0;
}

/* The number of bytes in a pattern. */
static DWORD pat_len(const char *pat)
{
    DWORD n = 0;

    for (; *pat; pat++) if (*pat != ' ') { n++; pat++; }
    return n;
}

static BOOL match(const BYTE *p, const char *pat)
{
    for (; *pat; pat++)
    {
        if (*pat == ' ') continue;
        if (*pat != '?' && *p != (BYTE)(hexval(pat[0]) << 4 | hexval(pat[1]))) return FALSE;
        p++;
        pat++;
    }
    return TRUE;
}

/* Is [rva, rva + len) inside one section that has all of flags? */
static BOOL in_section(DWORD rva, DWORD len, DWORD flags)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);

    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (rva >= sec[i].VirtualAddress && rva + len <= sec[i].VirtualAddress + sec[i].Misc.VirtualSize)
            return (sec[i].Characteristics & flags) == flags;
    return FALSE;
}

/* Looks through the code for pat or, with call_to, for "call <call_to>"
 * followed by pat. Returns how many places match (it stops counting at 2);
 * *rva gets the first. */
static int find_code(const char *pat, DWORD call_to, DWORD *rva)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD len = pat_len(pat) + (call_to ? 5 : 0);
    BYTE first = call_to ? 0xe8 : (BYTE)(hexval(pat[0]) << 4 | hexval(pat[1]));
    int hits = 0;

    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        BYTE *start = base + sec[i].VirtualAddress, *p, *end;
        SIZE_T size = sec[i].Misc.VirtualSize;

        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < len || !readable(start, size)) continue;
        end = start + size - len + 1;
        for (p = start; p < end && (p = memchr(p, first, end - p)); p++)
        {
            if (call_to)
            {
                LONG disp;
                memcpy(&disp, p + 1, 4);
                if ((DWORD)(p - base) + 5 + disp != call_to || !match(p + 5, pat)) continue;
            }
            else if (!match(p, pat)) continue;
            if (!hits++) *rva = (DWORD)(p - base);
            else return hits;
        }
    }
    return hits;
}

/* The pointer that the instruction at rva reads ("call [rip+x]",
   "mov rax,[rip+x]" or "mov r8,[rip+x]"), or 0. */
static DWORD rip_load(DWORD rva)
{
    const BYTE *p = base + rva;
    DWORD len;
    LONG disp;

    if (p[0] == 0xff && p[1] == 0x15) len = 6;
    else if ((p[0] == 0x48 || p[0] == 0x4c) && p[1] == 0x8b && p[2] == 0x05) len = 7;
    else return 0;
    memcpy(&disp, p + len - 4, 4);
    return rva + len + disp;
}

/* Tries one layout. Returns NULL, or what didn't match. */
static const char *find_move_as(const struct move_layout *l)
{
    DWORD anchor = 0;

    if (l->anchor_call && !flag_fn) return "movement code";
    if (find_code(l->anchor_code, l->anchor_call ? flag_fn : 0, &anchor) != 1 || anchor < l->anchor)
        return "movement code";
    move_start = anchor - l->anchor;
    if (!in_section(move_start, l->len, IMAGE_SCN_MEM_EXECUTE)) return "movement code";
    for (size_t i = 0; i < sizeof(l->code) / sizeof(l->code[0]); i++)
        if (l->code[i].code && !match(base + move_start + l->code[i].off, l->code[i].code)) return "movement code";
    for (int i = 0; i < SLOT_COUNT; i++)
    {
        slot_rva[i] = rip_load(move_start + l->slot_load[i]);
        if (!slot_rva[i] || slot_rva[i] != slot_rva[0] + slot_info[i].slot ||
            !in_section(slot_rva[i], sizeof(void *), IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE))
            return slot_info[i].name;
    }
    return NULL;
}

/* Finds the movement function and the pointers it calls through, in the
 * first layout that matches. Returns NULL, or what didn't match (in the
 * layout that got furthest). */
static const char *find_move(void)
{
    const char *bad = "movement code", *why;

    /* the stop function's check (find_host_checks), and the login check in .355 */
    if (find_code(FLAG_FN, 0, &flag_fn) != 1) flag_fn = 0;
    for (size_t i = 0; i < MOVE_LAYOUTS; i++)
    {
        if (!(why = find_move_as(&move_layouts[i])))
        {
            layout = &move_layouts[i];
            return NULL;
        }
        if (strcmp(why, "movement code")) bad = why;
    }
    move_start = 0;
    return bad;
}

/* For the diagnostics: the movement function's "mov ecx,<login class>" (or,
 * from .355 on, FLAG_FN's) is followed by a call of GA_HELPER. */
static void find_ga_base(void)
{
    DWORD call = layout->ga_call ? move_start + layout->ga_call : flag_fn ? flag_fn + 9 : 0, helper;
    LONG disp;

    if (!call) return;
    memcpy(&disp, base + call + 1, 4);
    helper = call + 5 + disp;
    if (!in_section(helper, pat_len(GA_HELPER), IMAGE_SCN_MEM_EXECUTE) || !match(base + helper, GA_HELPER)) return;
    memcpy(&disp, base + helper + 15, 4);
    ga_base_ptr = helper + 19 + disp;
}

/* Skips Reborn's "login+0x89" check (see the top of this file) in the two
 * places WASD needs:
 *
 * 1. Moving, in the movement function (addresses in build .301):
 *      +0x76799  mov ecx,0x663f1e0            ; the "login" class
 *      +0x767c8  cmp byte ptr [rax+0x89],bl   ; bl = 0 (anchor_code)
 *      +0x767ce  je  +0x76ea7                 ; leave
 *    The cmp becomes "test rsp,rsp; nop", so the je is never taken.
 *    In .326:
 *      +0x20b0b0 mov ecx,0x663f1e0
 *      +0x20b0df cmp byte ptr [rax+0x89],0
 *      +0x20b0e6 je  +0x20b738
 *    The cmp starts too close to the end of its 8-byte block, so the je
 *    becomes jo (0f 84 -> 0f 80), which a compare with 0 never takes.
 *    In .355 the check is a call of FLAG_FN (see 2.):
 *      +0x21cbad call +0x21bfe0
 *      +0x21cbb2 test al,al
 *      +0x21cbb4 je  +0x21d208
 *    The call doesn't fit its 8-byte block either, so the je becomes jo.
 *
 * 2. Stopping. When the keys are released, +0x74bb0 (STOP_HEAD; +0x20a080 in
 *    .326, +0x21bb70 in .355) sends a walk to the spot the avatar stands on,
 *    but only if +0x75ce0 (FLAG_FN; +0x20a4f0 in .326, +0x21bfe0 in .355)
 *    says the flag is set:
 *      +0x74bfa  call +0x75ce0                ; mov ecx,0x663f1e0 ... [rax+0x89]
 *      +0x74bff  test al,al                   ; (STOP_AFTER)
 *      +0x74c01  je  +0x74c93                 ; don't stop
 *    The call becomes "mov al,1; nop". Without this the avatar keeps walking
 *    after the keys are released.
 *
 * Each patch swaps the aligned 8-byte block holding the instruction in a
 * single atomic write that also checks it still holds the original code. */
static struct
{
    DWORD site;              /* the instruction that is replaced */
    DWORD rva;               /* the 8-aligned block holding it */
    BYTE orig[8], repl[8];
} host_patches[2];
static const char *const host_what[2] = { "moving", "stopping" };
#define HOST_PATCHES 2

/* Plans host patch i: code replaces the instruction at site. FALSE if that
   doesn't fit into one aligned 8-byte block. */
static BOOL plan_patch(int i, DWORD site, const char *code, DWORD len)
{
    DWORD block = site & ~7u;

    if (site - block + len > 8 || !in_section(block, 8, IMAGE_SCN_MEM_EXECUTE)) return FALSE;
    host_patches[i].site = site;
    host_patches[i].rva = block;
    memcpy(host_patches[i].orig, base + block, 8);
    memcpy(host_patches[i].repl, base + block, 8);
    memcpy(host_patches[i].repl + (site - block), code, len);
    return TRUE;
}

/* Finds both places (after find_move). Returns NULL, or which one is missing. */
static const char *find_host_checks(void)
{
    DWORD call = 0, head = pat_len(STOP_HEAD);

    if (!plan_patch(0, move_start + layout->host_site, layout->host_code, layout->host_len)) return host_what[0];
    if (!flag_fn || find_code(STOP_AFTER, flag_fn, &call) != 1 || call < head ||
        !in_section(call - head, head, IMAGE_SCN_MEM_EXECUTE) || !match(base + call - head, STOP_HEAD) ||
        !plan_patch(1, call, "\xb0\x01\x0f\x1f\x00", 5))
        return host_what[1];
    return NULL;
}

/* Builds 343 and later: the movement function no longer inlines the login check but calls
 * FLAG_FN like the stop function does ("call FLAG_FN; test al,al; je"). Exactly two such calls
 * must exist: the stop one (checked as above) and the movement one. Each becomes "mov al,1; nop",
 * or its "test al,al" becomes "or al,1" when the call crosses an 8-byte block.
 * Used when find_move() doesn't recognise the movement function, so only the host fix runs.
 * flag_fn is the one find_move() already found (it runs first). */
static const char *find_host_checks_calls(void)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD stop = 0, head = pat_len(STOP_HEAD), calls[3];
    int n = 0;

    if (!flag_fn) return host_what[0];
    if (find_code(STOP_AFTER, flag_fn, &stop) != 1 || stop < head ||
        !in_section(stop - head, head, IMAGE_SCN_MEM_EXECUTE) || !match(base + stop - head, STOP_HEAD))
        return host_what[1];
    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections && n < 3; i++)
    {
        BYTE *start = base + sec[i].VirtualAddress, *p, *end;
        SIZE_T size = sec[i].Misc.VirtualSize;
        DWORD len = 5 + pat_len(FLAG_TEST);

        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || size < len || !readable(start, size)) continue;
        end = start + size - len + 1;
        for (p = start; p < end && n < 3 && (p = memchr(p, 0xe8, end - p)); p++)
        {
            LONG disp;
            memcpy(&disp, p + 1, 4);
            if ((DWORD)(p - base) + 5 + disp == flag_fn && match(p + 5, FLAG_TEST)) calls[n++] = (DWORD)(p - base);
        }
    }
    if (n != 2 || (calls[0] != stop && calls[1] != stop)) return host_what[0];
    /* "call FLAG_FN" -> "mov al,1; nop" or, if the call crosses an 8-byte block, the "test al,al"
       after it -> "or al,1": either way the je is never taken. */
    {
        DWORD move = calls[0] == stop ? calls[1] : calls[0];
        if (!plan_patch(0, move, "\xb0\x01\x0f\x1f\x00", 5) && !plan_patch(0, move + 5, "\x0c\x01", 2))
            return host_what[0];
        if (!plan_patch(1, stop, "\xb0\x01\x0f\x1f\x00", 5) && !plan_patch(1, stop + 5, "\x0c\x01", 2))
            return host_what[1];
    }
    return NULL;
}

/* Skips the host check with finder(). fallback: find_move() matched no layout, so this is the
 * call-based safety net (find_host_checks_calls) and the movement hooks stay off for this build.
 * Returns TRUE when both patches went in. */
static BOOL skip_host_check(const char *(*finder)(void), BOOL fallback)
{
    char env[8];
    const char *missing;
    int done = 0;

    if (GetEnvironmentVariableA("REBORN_WASD_HOSTFIX", env, sizeof(env)) && env[0] == '0')
    {
        log_msg("wasd: REBORN_WASD_HOSTFIX=0, WASD stays off in rooms you host");
        return FALSE;
    }
    /* Patch all or nothing: moving without stopping is worse than not moving. */
    if ((missing = finder()))
    {
        if (!fallback)
            log_msg("wasd: runtime build differs (host check, %s), WASD stays off in rooms you host", missing);
        return FALSE;
    }
    for (int i = 0; i < HOST_PATCHES; i++)
    {
        LONG64 *code = (LONG64 *)(base + host_patches[i].rva), want, repl;
        DWORD old;

        memcpy(&want, host_patches[i].orig, 8);
        memcpy(&repl, host_patches[i].repl, 8);
        if (!VirtualProtect(code, 8, PAGE_EXECUTE_READWRITE, &old))
        {
            log_msg("wasd: can't unprotect the host check (%s, error %lu)", host_what[i], GetLastError());
            continue;
        }
        if (InterlockedCompareExchange64(code, repl, want) == want) done++;
        VirtualProtect(code, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), code, 8);
    }
    host_check_skipped = done > 0;
    if (done == HOST_PATCHES)
    {
        if (fallback)
            log_msg("wasd: no layout for this build, host-check fallback in use (moving at Match3D.Native.dll+%#lx, "
                    "stopping at +%#lx): WASD works in rooms you host, the Ctrl/Alt fix stays off for this build",
                    (unsigned long)host_patches[0].site, (unsigned long)host_patches[1].site);
        else
            log_msg("wasd: host check skipped (moving at Match3D.Native.dll+%#lx, stopping at +%#lx), "
                    "WASD works in rooms you host",
                    (unsigned long)host_patches[0].site, (unsigned long)host_patches[1].site);
    }
    else
        log_msg("wasd: host check skipped in %d of %d places", done, (int)HOST_PATCHES);
    return done == HOST_PATCHES;
}

/* Wraps any slot that holds a function other than our hook. */
static int wrap_slots(void)
{
    int wrapped = 0;

    for (int i = 0; i < SLOT_COUNT; i++)
    {
        void *volatile *slot = (void *volatile *)(base + slot_rva[i]);
        void *cur = *slot;

        if (!cur || cur == hooks[i]) continue;
        orig[i] = cur;
        if (InterlockedCompareExchangePointer((void **)slot, hooks[i], cur) == cur) wrapped++;
    }
    return wrapped;
}

static void flags_str(char *buf, const char *const *names, const volatile LONG *counts, int n, const BOOL *wine)
{
    buf[0] = 0;
    for (int i = 0; i < n; i++)
    {
        char part[32];
        wsprintfA(part, "%s%s%s", buf[0] ? " " : "", names[i], counts ? (counts[i] ? "+" : "-") : (wine[i] ? "+" : "-"));
        lstrcatA(buf, part);
    }
}

static DWORD WINAPI wasd_thread(void *arg)
{
    static const char *const key_names[6] = { "W", "A", "S", "D", "Z", "Q" };
    int lines = 0, rewraps = 0;

    /* The runtime fills the pointers when its WASD module installs. */
    for (int i = 0; i < 600; i++)
    {
        BOOL ready = TRUE;
        for (int j = 0; j < SLOT_COUNT; j++) if (!*(void *volatile *)(base + slot_rva[j])) ready = FALSE;
        if (ready) break;
        Sleep(100);
    }
    if (wrap_slots() != SLOT_COUNT)
    {
        log_msg("wasd: runtime's key functions not set, not watching");
        return 0;
    }
    log_msg("wasd: watching the runtime's WASD movement at Match3D.Native.dll+%#lx (Unity key reads at +%#lx, "
            "layout %s)", (unsigned long)move_start, (unsigned long)slot_rva[SLOT_GETKEY], layout->builds);

    for (;;)
    {
        BOOL wkeys[6], wmods[4], any = FALSE;
        LONG frames, mods, focus, tmp, ui, cam, fixm, fixk, ukeys[6], umods[4];
        char s_ukeys[64], s_wkeys[64], s_umods[64], s_wmods[64];

        Sleep(1000);
        if (wrap_slots() && rewraps++ < 5) log_msg("wasd: runtime reset its key functions, watching again");

        for (int i = 0; i < 6; i++) { wkeys[i] = wine_down(key_names[i][0]); any |= wkeys[i]; }
        for (int i = 0; i < 4; i++) wmods[i] = wine_down(mod_vk[i]);
        frames = InterlockedExchange(&n_frames, 0);
        mods = InterlockedExchange(&n_modifier_checks, 0);
        focus = InterlockedExchange(&n_focus_checks, 0);
        tmp = InterlockedExchange(&n_tmp_focused, 0);
        ui = InterlockedExchange(&n_ui_focused, 0);
        cam = InterlockedExchange(&n_camera, 0);
        fixm = InterlockedExchange(&n_fix_modifier, 0);
        fixk = InterlockedExchange(&n_fix_key, 0);
        for (int i = 0; i < 6; i++) { ukeys[i] = InterlockedExchange(&unity_key_true[i], 0); any |= ukeys[i] != 0; }
        for (int i = 0; i < 4; i++) umods[i] = InterlockedExchange(&unity_mod_true[i], 0);

        if (!any || lines >= 400) continue;
        lines++;
        flags_str(s_ukeys, key_names, ukeys, 6, NULL);
        flags_str(s_wkeys, key_names, NULL, 6, wkeys);
        flags_str(s_umods, mod_names, umods, 4, NULL);
        flags_str(s_wmods, mod_names, NULL, 4, wmods);
        log_msg("wasd: keys unity [%s] wine [%s]; ctrl/alt unity [%s] wine [%s]; game in front %d; "
                "movement runs %ld, past keys %ld, past avatar checks %ld, text focused %ld/%ld, moved %ld; "
                "fixed: ctrl/alt %ld, keys %ld",
                s_ukeys, s_wkeys, s_umods, s_wmods, game_in_front(), frames, mods, focus, tmp, ui, cam, fixm, fixk);
        if (mods && !focus && lines < 400)
        {
            char checks[512];
            describe_checks(checks);
            log_msg("wasd: avatar checks: %s", checks);
        }
    }
    return 0;
}

void RebornWasdInstall(HMODULE native)
{
    HANDLE thread;
    const char *bad;

    base = (BYTE *)native;
    hooks[SLOT_GETKEY] = hook_getkey;
    hooks[SLOT_CAMERA_MAIN] = hook_camera_main;
    hooks[SLOT_ES_CURRENT] = hook_es_current;
    hooks[SLOT_TMP_FOCUSED] = hook_tmp_focused;
    hooks[SLOT_UI_FOCUSED] = hook_ui_focused;
    if ((bad = find_move()))
    {
        /* No layout matches this build: the movement hooks stay off, but the
           call-based host-check fallback can still keep WASD working in rooms
           you host until a layout for it is added. */
        if (!skip_host_check(find_host_checks_calls, TRUE))
            log_msg("wasd: runtime build differs (%s), not watching", bad);
        return;
    }
    find_ga_base();
    skip_host_check(find_host_checks, FALSE);
    if ((thread = CreateThread(NULL, 0, wasd_thread, NULL, 0, NULL))) CloseHandle(thread);
}
