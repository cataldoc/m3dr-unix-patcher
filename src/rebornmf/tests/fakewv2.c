/* A stand-in for Microsoft's MicrosoftEdgeWebView2RuntimeInstallerX64.exe, to test the patchers'
 * WebView2 steps (install, settings, check) without the 295 MB download. Run with /silent
 * /install, it registers WebView2 159 the way the real installer does (pv and location in the
 * 32-bit view, msedgewebview2.exe in that folder), adds Edge Update's two services (edgeupdate
 * started automatically, edgeupdatem on demand) and two MicrosoftEdgeUpdateTask* files, and
 * leaves a process running for 300 s, as Edge Update does. /linger is that process.
 * Use it from a copy of a patch folder whose manifest.json names it under webview2 (a file://
 * link, its SHA-256 and size), passed to the patcher with --patch-dir.
 * Build:
 *   x86_64-w64-mingw32-gcc -municode -O2 -o MicrosoftEdgeWebView2RuntimeInstallerX64.exe \
 *       fakewv2.c -ladvapi32 -lshell32 */
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>

#define VER L"159.0.4402.72"
#define LOC L"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application"
#define UPD L"C:\\Program Files (x86)\\Microsoft\\EdgeUpdate"

static void svc(SC_HANDLE scm, const wchar_t *name, DWORD start, const wchar_t *exe) {
    wchar_t cmd[MAX_PATH + 16];
    swprintf(cmd, MAX_PATH + 16, L"\"%ls\" /linger", exe);
    SC_HANDLE s = CreateServiceW(scm, name, name, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, start,
                                 SERVICE_ERROR_NORMAL, cmd, NULL, NULL, NULL, NULL, NULL);
    printf("service %ls: %s\n", name, s ? "created" : "failed");
    if (s) CloseServiceHandle(s);
}

int wmain(int argc, wchar_t **argv) {
    wchar_t self[MAX_PATH], path[MAX_PATH];
    if (argc > 1 && !lstrcmpiW(argv[1], L"/linger")) { Sleep(300000); return 0; }
    GetModuleFileNameW(NULL, self, MAX_PATH);
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}", 0, NULL, 0,
            KEY_WRITE | KEY_WOW64_32KEY, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"pv", 0, REG_SZ, (const BYTE *)VER, sizeof(VER));
        RegSetValueExW(k, L"location", 0, REG_SZ, (const BYTE *)LOC, sizeof(LOC));
        RegCloseKey(k);
    }
    SHCreateDirectoryExW(NULL, LOC L"\\" VER, NULL);
    CopyFileW(self, LOC L"\\" VER L"\\msedgewebview2.exe", FALSE);
    SHCreateDirectoryExW(NULL, UPD, NULL);
    CopyFileW(self, UPD L"\\MicrosoftEdgeUpdate.exe", FALSE);
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (scm) {
        svc(scm, L"edgeupdate", SERVICE_AUTO_START, UPD L"\\MicrosoftEdgeUpdate.exe");
        svc(scm, L"edgeupdatem", SERVICE_DEMAND_START, UPD L"\\MicrosoftEdgeUpdate.exe");
        CloseServiceHandle(scm);
    }
    const wchar_t *tasks[] = {L"MicrosoftEdgeUpdateTaskMachineCore{1A2B}", L"MicrosoftEdgeUpdateTaskMachineUA{3C4D}"};
    for (int i = 0; i < 2; i++) {
        GetSystemDirectoryW(path, MAX_PATH);
        lstrcatW(path, L"\\tasks");
        CreateDirectoryW(path, NULL);
        lstrcatW(path, L"\\");
        lstrcatW(path, tasks[i]);
        HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    wchar_t cmd[MAX_PATH + 16];
    swprintf(cmd, MAX_PATH + 16, L"\"%ls\" /linger", self);
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    printf("installed\n");
    return 0;
}
