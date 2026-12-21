/*
 * WinHTTP downloads inside the game ("Browse poses").
 *
 * Match3D.Native.dll hooks ws2_32's connect and WSAConnect for the whole game process and refuses
 * connections that go anywhere but the computer itself and a few allowed addresses (it writes
 * them to .local/runtime-observation.jsonl as "socket" events with "blocked":true). The game's
 * own traffic goes through the launcher's relay on 127.0.0.1. A pose picked in Browse poses
 * (build 366) is downloaded with WinHTTP straight from match3d.top
 * (/api/reborn/addons/v1/motion41/...). That works on Windows, so the filter doesn't stop
 * WinHTTP there; Wine's WinHTTP calls connect(), the filter refuses it, WinHttpSendRequest fails
 * at once with ERROR_WINHTTP_CANNOT_CONNECT, and no pose ever plays.
 *
 * This points connect in Wine's winhttp.dll import table at a function that connects with
 * ConnectEx instead, which the filter doesn't hook. Only WinHTTP's connections change; every
 * other connection in the game still goes through the filter.
 *
 * REBORN_WINHTTP_CONNECTEX=0 turns this off.
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include "rebornmf.h"

/* Wine's WinHTTP waits for the connection itself (non-blocking connect, then select); this waits
 * here instead, at most this long. */
#define CONNECT_WAIT_MS 30000

typedef int (WINAPI *connect_fn)(SOCKET, const struct sockaddr *, int);
static connect_fn orig_connect;
static LONG logged_ok, logged_fail;

/* 127.x.x.x or ::1: the TV's player also uses WinHTTP for the helper on this computer, and its
 * first try is refused while the helper starts. Those aren't Browse poses downloads: not logged. */
static BOOL loopback(const struct sockaddr *addr)
{
    if (addr->sa_family == AF_INET)
        return (ntohl(((const struct sockaddr_in *)addr)->sin_addr.s_addr) >> 24) == 127;
    return IN6_IS_ADDR_LOOPBACK(&((const struct sockaddr_in6 *)addr)->sin6_addr);
}

static int WINAPI connect_ex(SOCKET s, const struct sockaddr *addr, int len)
{
    GUID guid = WSAID_CONNECTEX;
    LPFN_CONNECTEX fn = NULL;
    struct sockaddr_storage local;
    int local_len = sizeof(local);
    WSAOVERLAPPED ov;
    DWORD bytes = 0, flags = 0, err;

    if (!addr || (addr->sa_family != AF_INET && addr->sa_family != AF_INET6)
        || WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &fn, sizeof(fn), &bytes,
                    NULL, NULL) || !fn)
        return orig_connect(s, addr, len);
    /* ConnectEx needs a bound socket; WinHTTP's isn't bound yet. */
    if (getsockname(s, (struct sockaddr *)&local, &local_len))
    {
        struct sockaddr_storage any;

        memset(&any, 0, sizeof(any));
        any.ss_family = addr->sa_family;
        if (bind(s, (struct sockaddr *)&any,
                 addr->sa_family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in)))
            return orig_connect(s, addr, len);
    }
    memset(&ov, 0, sizeof(ov));
    if (!(ov.hEvent = WSACreateEvent())) return orig_connect(s, addr, len);
    if (fn(s, addr, len, NULL, 0, NULL, &ov)) err = 0;
    else if ((err = WSAGetLastError()) == WSA_IO_PENDING)
    {
        if (WaitForSingleObject(ov.hEvent, CONNECT_WAIT_MS) == WAIT_OBJECT_0)
            err = WSAGetOverlappedResult(s, &ov, &bytes, FALSE, &flags) ? 0 : WSAGetLastError();
        else
        {
            CancelIoEx((HANDLE)s, &ov);
            WSAGetOverlappedResult(s, &ov, &bytes, TRUE, &flags);  /* the cancel has to finish */
            err = WSAETIMEDOUT;
        }
    }
    WSACloseEvent(ov.hEvent);
    if (err)
    {
        if (!loopback(addr) && InterlockedIncrement(&logged_fail) <= 3)
            log_msg("winhttp: a download couldn't connect (error %lu)", err);
        WSASetLastError(err);
        return SOCKET_ERROR;
    }
    setsockopt(s, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0);
    if (!loopback(addr) && !InterlockedExchange(&logged_ok, 1))
        log_msg("winhttp: a download connected past the runtime's socket filter");
    return 0;
}

/* Called in the game once Match3D.Native.dll (which imports winhttp.dll) is loaded. */
void RebornWinHttpInstall(void)
{
    char env[8];
    DWORD len = GetEnvironmentVariableA("REBORN_WINHTTP_CONNECTEX", env, sizeof(env)), old;
    HMODULE winhttp = GetModuleHandleW(L"winhttp.dll");
    void **slot;

    if (len == 1 && env[0] == '0')
    {
        log_msg("winhttp: REBORN_WINHTTP_CONNECTEX=0, WinHTTP connects as Wine does (Browse poses can't download)");
        return;
    }
    if (!winhttp || !(slot = import_slot(winhttp, "ws2_32.dll", "connect")))
    {
        log_msg("winhttp: Wine's winhttp.dll %s, Browse poses can't download",
                winhttp ? "doesn't import connect" : "isn't loaded");
        return;
    }
    /* The function lives in this DLL: keep it loaded. */
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (const WCHAR *)connect_ex, &winhttp);
    orig_connect = (connect_fn)*slot;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
    {
        log_msg("winhttp: can't change winhttp.dll's imports (error %lu), Browse poses can't download",
                GetLastError());
        return;
    }
    InterlockedExchangePointer(slot, (void *)connect_ex);
    VirtualProtect(slot, sizeof(*slot), old, &old);
    log_msg("winhttp: WinHTTP connects with ConnectEx, past the runtime's socket filter (Browse poses)");
}
