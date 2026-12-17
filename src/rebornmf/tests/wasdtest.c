/* Runs wasd.c against a Match3D.Native.dll mapped into this process (in memory
   only; the file isn't changed). wasd.c finds the code by itself.
     x86_64-w64-mingw32-gcc -O2 -I src/rebornmf -o wasdtest.exe src/rebornmf/tests/wasdtest.c
     wine wasdtest.exe 'X:\Data\Runtime\native\Match3D.Native.dll'
   Expect "host check skipped", "watching", "slot now wrapped" and an LCtrl
   line ending in 0 (the fake Unity says LCtrl is held, Wine says it is up).
   With a DLL whose code changed, expect "runtime build differs" instead. */
#define WASD_TEST_ALL_CALLERS
#include "../wasd.c"
#include <stdio.h>
#include <stdarg.h>
void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }
BOOL readable(const BYTE *start, SIZE_T size) { return TRUE; }
static unsigned char fake_getkey(int key, void *m) { return key == 'w' || key == 306; }
static void *fake_obj(void *m) { return NULL; }
static unsigned char fake_bool(void *o, void *m) { return 0; }
int main(int argc, char **argv)
{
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
