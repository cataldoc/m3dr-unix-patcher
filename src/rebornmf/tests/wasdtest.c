/* Runs wasd.c against a Match3D.Native.dll mapped into this process (in memory
   only; the file isn't changed). wasd.c finds the code by itself.
     x86_64-w64-mingw32-gcc -O2 -I src/rebornmf -o wasdtest.exe src/rebornmf/tests/wasdtest.c
     wine wasdtest.exe 'X:\Data\Runtime\native\Match3D.Native.dll'
     wine wasdtest.exe --fallback
   Expect "host check skipped", "watching", "slot now wrapped" and an LCtrl
   line ending in 0 (the fake Unity says LCtrl is held, Wine says it is up).
   With --fallback (synthetic in-memory PE, no DLL needed), exercises
   find_host_checks_calls: aligned call (mov al,1; nop), 8-byte-crossing call
   (or al,1), 3 sites, 1 site, and REBORN_WASD_HOSTFIX=0.
   With a real DLL whose code changed but whose host-check calls kept their
   shape, expect "host-check fallback in use" with the two patch lines and
   exit code 2 (not watching); if even that shape changed, expect "runtime
   build differs" instead. */
#define WASD_TEST_ALL_CALLERS
#include "../wasd.c"
#include <stdio.h>
#include <stdarg.h>
void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }
BOOL readable(const BYTE *start, SIZE_T size) { return TRUE; }
static unsigned char fake_getkey(int key, void *m) { return key == 'w' || key == 306; }
static void *fake_obj(void *m) { return NULL; }
static unsigned char fake_bool(void *o, void *m) { return 0; }

/* Writes pat (hex bytes, "??" for any) into dst; returns how many bytes. */
static DWORD put_pat(BYTE *dst, const char *pat)
{
    DWORD n = 0;
    for (; *pat; pat++)
    {
        if (*pat == ' ') continue;
        dst[n++] = *pat == '?' ? 0 : (BYTE)(hexval(pat[0]) << 4 | hexval(pat[1]));
        pat++;
    }
    return n;
}

static void put_call(BYTE *img, DWORD at, DWORD target)
{
    LONG disp = (LONG)(target - (at + 5));
    img[at] = 0xe8;
    memcpy(img + at + 1, &disp, 4);
}

/* Builds a small PE in memory with FLAG_FN at 0x1000, the stop site (STOP_HEAD
   + call + STOP_AFTER) at 0x1100, and — unless move_rva is 0 — a movement
   site at move_rva; extra_site adds a third call. Runs RebornWasdInstall on
   it and checks the fallback patched (or refused) as expected. */
static int test_fallback_case(const char *label, DWORD move_rva, BOOL extra_site, BOOL env_off,
                              BOOL want_patched, BOOL want_or_al)
{
    BYTE *img = VirtualAlloc(NULL, 0x2000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)img;
    IMAGE_NT_HEADERS *nt;
    IMAGE_SECTION_HEADER *sec;
    DWORD stop, old;
    BOOL ok;

    dos->e_lfanew = sizeof(*dos);
    nt = (IMAGE_NT_HEADERS *)(img + dos->e_lfanew);
    nt->FileHeader.NumberOfSections = 1;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER);
    sec = IMAGE_FIRST_SECTION(nt);
    sec[0].VirtualAddress = 0x1000;
    sec[0].Misc.VirtualSize = 0x1000;
    sec[0].Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;

    put_pat(img + 0x1000, FLAG_FN);
    stop = 0x1100 + put_pat(img + 0x1100, STOP_HEAD);
    put_call(img, stop, 0x1000);
    put_pat(img + stop + 5, STOP_AFTER);
    if (move_rva) { put_call(img, move_rva, 0x1000); put_pat(img + move_rva + 5, FLAG_TEST); }
    if (extra_site) { put_call(img, 0x1240, 0x1000); put_pat(img + 0x1245, FLAG_TEST); }
    VirtualProtect(img + 0x1000, 0x1000, PAGE_EXECUTE_READ, &old);

    layout = NULL; flag_fn = 0; move_start = 0; ga_base_ptr = 0; host_check_skipped = FALSE;
    memset(slot_rva, 0, sizeof(slot_rva));
    memset(host_patches, 0, sizeof(host_patches));
    SetEnvironmentVariableA("REBORN_WASD_HOSTFIX", env_off ? "0" : NULL);
    RebornWasdInstall((HMODULE)img);
    SetEnvironmentVariableA("REBORN_WASD_HOSTFIX", NULL);

    if (want_patched)
        ok = !layout && host_check_skipped &&
             !memcmp(img + stop, "\xb0\x01\x0f\x1f\x00", 5) &&
             (want_or_al ? img[move_rva] == 0xe8 && !memcmp(img + move_rva + 5, "\x0c\x01", 2)
                         : !memcmp(img + move_rva, "\xb0\x01\x0f\x1f\x00", 5));
    else
        ok = !layout && !host_check_skipped && img[stop] == 0xe8 &&
             (!move_rva || img[move_rva] == 0xe8);
    printf("%s %s\n", ok ? "PASS" : "FAIL", label);
    VirtualFree(img, 0, MEM_RELEASE);
    return ok ? 0 : 1;
}

static int run_fallback_tests(void)
{
    int failed = 0;
    failed += test_fallback_case("2 sites, call inside 8-byte block (mov al,1; nop)", 0x1200, FALSE, FALSE, TRUE, FALSE);
    failed += test_fallback_case("2 sites, call crosses 8-byte block (or al,1)", 0x1205, FALSE, FALSE, TRUE, TRUE);
    failed += test_fallback_case("3 sites: refused, nothing patched", 0x1200, TRUE, FALSE, FALSE, FALSE);
    failed += test_fallback_case("1 site only (stop): refused, nothing patched", 0, FALSE, FALSE, FALSE, FALSE);
    failed += test_fallback_case("REBORN_WASD_HOSTFIX=0: refused, nothing patched", 0x1200, FALSE, TRUE, FALSE, FALSE);
    printf("%s\n", failed ? "FAILED" : "ALL PASSED");
    return failed != 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--fallback")) return run_fallback_tests();
    if (argc < 2) { printf("usage: wasdtest.exe <Match3D.Native.dll> | --fallback\n"); return 1; }
    HMODULE mod = LoadLibraryExA(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    BYTE *b = (BYTE *)mod;
    void *fakes[SLOT_COUNT] = { fake_getkey, fake_obj, fake_obj, fake_bool, fake_bool };
    DWORD t = GetTickCount();
    printf("module %p\n", mod); if (!mod) return 1;
    base = b;
    BOOL found = !find_move();  /* asked first: after the install the login check is patched */
    RebornWasdInstall(mod);
    printf("search took %lu ms; layout %s; movement +%#lx, GameAssembly base pointer +%#lx, slots:", GetTickCount() - t,
           layout ? layout->builds : "none", (unsigned long)move_start, (unsigned long)ga_base_ptr);
    for (int i = 0; i < SLOT_COUNT; i++) printf(" %s +%#lx", slot_info[i].name, (unsigned long)slot_rva[i]);
    printf("\n");
    for (int p = 0; p < HOST_PATCHES; p++)
    {
        printf("%s +%#lx (block +%#lx):", host_what[p], (unsigned long)host_patches[p].site, (unsigned long)host_patches[p].rva);
        for (int i = 0; i < 8; i++) printf(" %02x", host_patches[p].rva ? b[host_patches[p].rva + i] : 0);
        printf("\n");
    }
    if (!found) return 2;  /* not watching */
    Sleep(300);
    for (int i = 0; i < SLOT_COUNT; i++) *(void **)(b + slot_rva[i]) = fakes[i];   /* runtime fills them later */
    Sleep(1500);
    unsigned char (*gk)(int, void *) = *(void **)(b + slot_rva[SLOT_GETKEY]);
    printf("slot now %s\n", (void *)gk == (void *)fake_getkey ? "unwrapped" : "wrapped");
    for (int f = 0; f < 120; f++) { gk('w', 0); gk('a', 0); gk('s', 0); gk('d', 0); if (gk('w', 0)) { gk(305, 0); printf(f == 0 ? "LCtrl (stuck in fake Unity, up in Wine) -> %d\n" : "", gk(306, 0)); } Sleep(16); }
    Sleep(1200);
    return 0;
}
