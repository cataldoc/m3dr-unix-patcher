/*
 * tvscratch.c - clears what a cut-off TV lookup leaves behind (game process).
 *
 * The launcher (Match3D.Runtime.dll, build 312 and later) looks up a TV link
 * with Data\MediaTools\yt-dlp.exe, a PyInstaller program that unpacks itself
 * into a new folder in <game>\.local\tv-tools-cache\extract-312 (in
 * %LOCALAPPDATA%\Match3DReborn-TV312\extract-312 when the game's path is long).
 * Before each run the launcher deletes leftovers named the way Windows names
 * them, "_MEI" and digits, and refuses to run while anything else is there:
 * the game then says "video unavailable" for every link. Wine names the folder
 * "_ME" + up to 4 hex digits + ".tmp" (GetTempFileName). yt-dlp deletes it when
 * it exits, but when a lookup is cut off (the launcher stops yt-dlp after 45 s,
 * or the game closes) it stays, and every TV lookup after it fails.
 *
 * A thread looks every 2 seconds. When it finds such a folder it opens the
 * launcher's lock, extract-312.lock, without sharing, as the launcher does for
 * as long as each lookup runs, so it never touches a running lookup. It
 * deletes the folder (never following links) and closes the lock.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <wctype.h>
#include <stdio.h>
#include "rebornmf.h"

#define POLL_MS 2000
#define PATH_CAP 1024

static WCHAR folders[2][MAX_PATH];  /* the folders that hold extract-312 and its lock */
static int folder_count;

/* "_ME" + 1-4 hex digits + ".tmp": PyInstaller's unpack folder as Wine names it. */
static BOOL wine_unpack_name(const WCHAR *name)
{
    size_t n = wcslen(name);

    if (n < 8 || n > 11 || wcsncmp(name, L"_ME", 3) || _wcsicmp(name + n - 4, L".tmp")) return FALSE;
    for (size_t i = 3; i < n - 4; i++)
        if (!iswxdigit(name[i])) return FALSE;
    return TRUE;
}

/* Deletes the folder in path (len characters long; the buffer holds PATH_CAP).
   Links are left alone, and so is the folder holding one. Returns how many
   entries are still there. */
static int remove_tree(WCHAR *path, size_t len)
{
    WIN32_FIND_DATAW fd;
    HANDLE find;
    int left = 0;

    if (len + 3 >= PATH_CAP) return 1;
    wcscpy(path + len, L"\\*");
    find = FindFirstFileW(path, &fd);
    path[len] = 0;
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            size_t n = wcslen(fd.cFileName);

            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (len + 1 + n >= PATH_CAP) { left++; continue; }
            path[len] = '\\';
            wcscpy(path + len + 1, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) left++;
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) left += remove_tree(path, len + 1 + n);
            else
            {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(path)) left++;
            }
            path[len] = 0;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (!left && !RemoveDirectoryW(path)) left++;
    return left;
}

static void ascii(const WCHAR *in, char *out, size_t size)
{
    size_t i;
    for (i = 0; in[i] && i + 1 < size; i++) out[i] = in[i] < 128 ? (char)in[i] : '?';
    out[i] = 0;
}

/* Looks in one folder; returns how many leftovers it deleted. */
static int sweep(const WCHAR *folder)
{
    static WCHAR failed[16];  /* the last leftover that couldn't be deleted, logged once */
    WCHAR pattern[PATH_CAP], path[PATH_CAP];
    WIN32_FIND_DATAW fd;
    HANDLE find, lock;
    int removed = 0;

    if (_snwprintf(pattern, PATH_CAP, L"%ls\\extract-312\\_ME*.tmp", folder) < 0) return 0;
    find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;  /* the usual case: nothing there */
    FindClose(find);

    if (_snwprintf(path, PATH_CAP, L"%ls\\extract-312.lock", folder) < 0) return 0;
    lock = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (lock == INVALID_HANDLE_VALUE) return 0;  /* a lookup is running: look again later */

    find = FindFirstFileW(pattern, &fd);
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            char name[16];
            int len, left;

            if (!wine_unpack_name(fd.cFileName)) continue;
            if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
                continue;
            if ((len = _snwprintf(path, PATH_CAP, L"%ls\\extract-312\\%ls", folder, fd.cFileName)) < 0) continue;
            left = remove_tree(path, len);
            ascii(fd.cFileName, name, sizeof(name));
            if (!left)
            {
                log_msg("tv lookups: deleted %s, left by a cut-off TV lookup (it made every TV say \"video unavailable\")", name);
                removed++;
            }
            else if (wcscmp(failed, fd.cFileName))
            {
                log_msg("tv lookups: could not delete all of %s, left by a cut-off TV lookup (%d entries left)", name, left);
                wcscpy(failed, fd.cFileName);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    CloseHandle(lock);
    return removed;
}

int RebornTvScratchSweep(void)
{
    int removed = 0;
    for (int i = 0; i < folder_count; i++) removed += sweep(folders[i]);
    return removed;
}

static DWORD WINAPI sweep_thread(void *arg)
{
    for (;;)
    {
        RebornTvScratchSweep();
        Sleep(POLL_MS);
    }
    return 0;
}

/* Finds the folders: the game runs as <game>\Data\Game\3DXChat.exe, and the
   launcher keeps its files in <game>\.local. Returns how many it found. */
int RebornTvScratchFind(void)
{
    WCHAR dir[MAX_PATH], test[MAX_PATH], *slash;
    DWORD attrs;
    int n;

    folder_count = 0;
    n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
    {
        for (int up = 0; up < 4 && (slash = wcsrchr(dir, '\\')); up++)
        {
            *slash = 0;
            n = _snwprintf(test, MAX_PATH, L"%ls\\.local", dir);
            if (n < 0 || n >= MAX_PATH - 20) break;
            attrs = GetFileAttributesW(test);
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
            {
                _snwprintf(folders[folder_count++], MAX_PATH, L"%ls\\tv-tools-cache", test);
                break;
            }
        }
    }
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH - 24)
        _snwprintf(folders[folder_count++], MAX_PATH, L"%ls\\Match3DReborn-TV312", dir);
    return folder_count;
}

void RebornTvScratchInstall(void)
{
    HANDLE thread;

    if (!RebornTvScratchFind()) return;
    log_msg("tv lookups: watching for folders a cut-off TV lookup leaves behind");
    if ((thread = CreateThread(NULL, 0, sweep_thread, NULL, 0, NULL))) CloseHandle(thread);
    else log_msg("tv lookups: could not start thread (error %lu)", GetLastError());
}
