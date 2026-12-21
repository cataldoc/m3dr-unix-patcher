/*
 * Tests winhttp.c: WinHTTP downloads past a socket filter like the runtime's.
 *
 *   x86_64-w64-mingw32-gcc -O2 -I.. -o winhttptest.exe winhttptest.c ../winhttp.c ../social.c \
 *       ../wv2mirror.c -lwinhttp -lws2_32 -lole32 -lgdi32 -luuid
 *   python3 -m http.server 8765 --bind 127.0.0.1 &
 *   WINHTTP_TEST_PORT=8765 wine winhttptest.exe
 *
 * The test puts its own filter on ws2_32's connect (a jump at its start, as the runtime does) that
 * refuses everything, then checks that WinHTTP fails, that it gets through once winhttp.c is in,
 * and that other connections still meet the filter.
 */
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "rebornmf.h"

static int failed, filtered;

void log_msg(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); va_end(a); printf("\n"); fflush(stdout); }
BOOL readable(const BYTE *start, SIZE_T size) { return TRUE; }

static void expect(const char *what, BOOL ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failed++;
}

static int WINAPI refuse(SOCKET s, const struct sockaddr *addr, int len)
{
    filtered++;
    WSASetLastError(WSAEACCES);
    return SOCKET_ERROR;
}

static void put_filter(void)
{
    BYTE *at = (BYTE *)GetProcAddress(GetModuleHandleA("ws2_32.dll"), "connect");
    BYTE jump[12] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};   /* mov rax, refuse; jmp rax */
    void *target = (void *)refuse;
    DWORD old;

    memcpy(jump + 2, &target, 8);
    VirtualProtect(at, sizeof(jump), PAGE_EXECUTE_READWRITE, &old);
    memcpy(at, jump, sizeof(jump));
    VirtualProtect(at, sizeof(jump), old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof(jump));
}

/* GET http://127.0.0.1:port/ the way the runtime asks for a pose; returns the status or 0. */
static DWORD get(int port, DWORD *error)
{
    DWORD v = 3, status = 0, size = sizeof(status);
    HINTERNET s = WinHttpOpen(L"RebornMotion/41", 4, NULL, NULL, 0);
    HINTERNET c, r;

    *error = 0;
    WinHttpSetTimeouts(s, 5000, 6000, 12000, 12000);
    c = WinHttpConnect(s, L"127.0.0.1", port, 0);
    r = WinHttpOpenRequest(c, L"GET", L"/", NULL, NULL, NULL, WINHTTP_FLAG_BYPASS_PROXY_CACHE);
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &v, sizeof(v));
    if (WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL))
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL);
    else *error = GetLastError();
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return status;
}

int main(void)
{
    char buf[16];
    int port = GetEnvironmentVariableA("WINHTTP_TEST_PORT", buf, sizeof(buf)) ? atoi(buf) : 0;
    struct sockaddr_in to = {0};
    WSADATA wsa;
    DWORD status, error;
    SOCKET s;
    int before;

    if (!port) { printf("FAIL set WINHTTP_TEST_PORT to a local HTTP server's port\n"); return 1; }
    WSAStartup(MAKEWORD(2, 2), &wsa);
    LoadLibraryA("winhttp.dll");

    printf("without a filter: WinHTTP gets the page\n");
    status = get(port, &error);
    expect("status 200", status == 200);

    put_filter();
    printf("with the filter: WinHTTP can't connect, as in the game\n");
    status = get(port, &error);
    expect("ERROR_WINHTTP_CANNOT_CONNECT, refused by the filter",
           !status && error == ERROR_WINHTTP_CANNOT_CONNECT && filtered == 1);

    RebornWinHttpInstall();
    printf("with winhttp.c: WinHTTP gets past the filter\n");
    before = filtered;
    status = get(port, &error);
    expect("status 200, the filter not asked", status == 200 && filtered == before);
    status = get(port, &error);
    expect("again: status 200", status == 200 && filtered == before);

    printf("a closed port: WinHTTP still reports it can't connect\n");
    status = get(1, &error);
    expect("ERROR_WINHTTP_CANNOT_CONNECT", !status && error == ERROR_WINHTTP_CANNOT_CONNECT);

    printf("other connections still meet the filter\n");
    s = socket(AF_INET, SOCK_STREAM, 0);
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    before = filtered;
    expect("connect() refused", connect(s, (struct sockaddr *)&to, sizeof(to)) == SOCKET_ERROR && filtered == before + 1);
    closesocket(s);

    printf(failed ? "FAILED\n" : "ALL PASSED\n");
    return failed != 0;
}
