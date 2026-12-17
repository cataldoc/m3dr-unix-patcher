/* Tests tvscratch.c (leftovers of cut-off TV lookups).
 *   x86_64-w64-mingw32-gcc -O2 -I.. -o tvscratchtest.exe tvscratchtest.c ../tvscratch.c
 * Copy it into an empty scratch folder as GAME\Data\Game\tvscratchtest.exe and run
 *   wine GAME/Data/Game/tvscratchtest.exe
 * It builds GAME\.local\tv-tools-cache and a stand-in %LOCALAPPDATA% (GAME\lad)
 * with leftovers in them. Prints PASS or FAIL lines. */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <wchar.h>
#include "rebornmf.h"

void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }

static WCHAR game[MAX_PATH], cache[MAX_PATH], lad[MAX_PATH];
static int failures;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok) failures++;
}

static void path(WCHAR *out, const WCHAR *base, const WCHAR *rel) { _snwprintf(out, MAX_PATH, L"%ls\\%ls", base, rel); }

static void make_dir(const WCHAR *base, const WCHAR *rel)
{
    WCHAR p[MAX_PATH];
    path(p, base, rel);
    for (WCHAR *s = p + wcslen(base) + 1; ; s++)
        if (!*s || *s == '\\') { WCHAR c = *s; *s = 0; CreateDirectoryW(p, NULL); if (!c) break; *s = c; }
}

static void make_file(const WCHAR *base, const WCHAR *rel, DWORD attrs)
{
    WCHAR p[MAX_PATH];
    HANDLE f;
    DWORD n;
    path(p, base, rel);
    f = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, attrs, NULL);
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, "x", 1, &n, NULL); CloseHandle(f); }
}

static BOOL exists(const WCHAR *base, const WCHAR *rel)
{
    WCHAR p[MAX_PATH];
    path(p, base, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static HANDLE hold(const WCHAR *base, const WCHAR *rel)
{
    WCHAR p[MAX_PATH];
    path(p, base, rel);
    /* as the launcher: FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None */
    return CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

int main(void)
{
    WCHAR *slash;
    HANDLE lock;
    int n;

    GetModuleFileNameW(NULL, game, MAX_PATH);
    for (int i = 0; i < 3 && (slash = wcsrchr(game, '\\')); i++) *slash = 0;  /* GAME\Data\Game\x.exe -> GAME */
    path(cache, game, L".local\\tv-tools-cache");
    path(lad, game, L"lad");
    SetEnvironmentVariableW(L"LOCALAPPDATA", lad);
    CreateDirectoryW(lad, NULL);

    check(RebornTvScratchFind() == 1, "without GAME\\.local only the LOCALAPPDATA folder is watched");
    make_dir(game, L".local\\tv-tools-cache\\extract-312");
    check(RebornTvScratchFind() == 2, "finds GAME\\.local\\tv-tools-cache and LOCALAPPDATA\\Match3DReborn-TV312");
    check(RebornTvScratchSweep() == 0, "an empty extract-312 is fine");

    make_file(cache, L"extract-312.lock", 0);
    make_dir(cache, L"extract-312\\_MEFF51.tmp\\sub\\deeper");
    make_file(cache, L"extract-312\\_MEFF51.tmp\\a.dll", 0);
    make_file(cache, L"extract-312\\_MEFF51.tmp\\sub\\b.pyd", FILE_ATTRIBUTE_READONLY);
    make_file(cache, L"extract-312\\_MEFF51.tmp\\sub\\deeper\\c.txt", 0);
    make_dir(cache, L"extract-312\\_MEI12345");       /* the launcher's own kind: its business */
    make_dir(cache, L"extract-312\\other");
    make_dir(cache, L"extract-312\\_MEXYZ.tmp");      /* not hex */
    make_dir(cache, L"extract-312\\_ME12345.tmp");    /* 5 digits: not GetTempFileName's */
    make_file(cache, L"extract-312\\_ME1.tmp", 0);    /* a file, not a folder */
    make_dir(lad, L"Match3DReborn-TV312\\extract-312\\_MEA.tmp");
    make_file(lad, L"Match3DReborn-TV312\\extract-312\\_MEA.tmp\\f", 0);
    check(exists(lad, L"Match3DReborn-TV312\\extract-312\\_MEA.tmp\\f"), "(test) made the long-path leftover");

    lock = hold(cache, L"extract-312.lock");
    check(lock != INVALID_HANDLE_VALUE, "(test) holds the lock as a running lookup does");
    n = RebornTvScratchSweep();
    check(n == 0 && exists(cache, L"extract-312\\_MEFF51.tmp\\sub\\b.pyd"), "a running lookup's folder is left alone");
    check(exists(lad, L"Match3DReborn-TV312\\extract-312\\_MEA.tmp\\f"), "nothing happens where there is no lock file");
    CloseHandle(lock);

    make_file(lad, L"Match3DReborn-TV312\\extract-312.lock", 0);
    n = RebornTvScratchSweep();
    check(n == 2, "deletes both leftovers once nothing holds the lock");
    check(!exists(cache, L"extract-312\\_MEFF51.tmp"), "_MEFF51.tmp is gone, read-only file and subfolders included");
    check(!exists(lad, L"Match3DReborn-TV312\\extract-312\\_MEA.tmp"), "_MEA.tmp is gone in the long-path folder");
    check(exists(cache, L"extract-312\\_MEI12345") && exists(cache, L"extract-312\\other") &&
          exists(cache, L"extract-312\\_MEXYZ.tmp") && exists(cache, L"extract-312\\_ME12345.tmp") &&
          exists(cache, L"extract-312\\_ME1.tmp"), "other names and files stay");
    check(exists(cache, L"extract-312.lock"), "the lock file stays");
    lock = hold(cache, L"extract-312.lock");
    check(lock != INVALID_HANDLE_VALUE, "the lock is free again afterwards");
    CloseHandle(lock);
    check(RebornTvScratchSweep() == 0, "a second look finds nothing");

    RebornTvScratchInstall();
    make_dir(cache, L"extract-312\\_ME2B.tmp");
    make_file(cache, L"extract-312\\_ME2B.tmp\\g", 0);
    for (int i = 0; i < 50 && exists(cache, L"extract-312\\_ME2B.tmp"); i++) Sleep(100);
    check(!exists(cache, L"extract-312\\_ME2B.tmp"), "the watcher deletes a new leftover within 5 seconds");

    printf("%s\n", failures ? "SOME TESTS FAILED" : "ALL PASSED");
    return failures != 0;
}
