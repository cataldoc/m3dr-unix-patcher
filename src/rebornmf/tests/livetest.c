/* Plays a URL through Wine's media engine the way AVPro does (DXGI device
   manager, TransferVideoFrame), so http/https go through rebornmf.dll's
   scheme handler and the TV helper. Prints the play time, duration and
   frame count every second, then times Shutdown (a live stream's reads may
   be waiting for new data then).

   rebornmf.dll hooks the media engine only in the game's process. With
   FAKE_UNITY=1 this program loads UnityPlayer.dll (fakeunity.c, built next to
   it) first, so the hooks go in as in the game. With AVPRO_RELOAD=1 it then
   does at 3 s what the game and AVPro do right after a live TV starts: Play,
   Pause and Load, and no Play after that. The picture should go on a few
   seconds later. With RESIZE_TEXTURE=1 it makes a new texture when the video
   size changes but keeps drawing with the old rectangle (to test the DLL's fix
   for a Twitch restart), and DUMP_AT=SECONDS writes that second's frame to
   frame.bmp.

   x86_64-w64-mingw32-gcc -O2 -o livetest.exe livetest.c -lmfplat -lmfuuid -lole32 -ld3d11 -ldxguid -luuid -loleaut32
   REBORN_TV_HELPER_PORT=PORT wine livetest.exe URL [SECONDS [SEEK_AT_10S]] */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3d10.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static volatile LONG loaded, err, ended, canplay;
static HRESULT WINAPI n_qi(IMFMediaEngineNotify *i, REFIID r, void **o)
{
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_IMFMediaEngineNotify)) { *o = i; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI n_ar(IMFMediaEngineNotify *i) { return 2; }
static ULONG WINAPI n_rel(IMFMediaEngineNotify *i) { return 1; }
static HRESULT WINAPI n_ev(IMFMediaEngineNotify *i, DWORD ev, DWORD_PTR a, DWORD b)
{
    if (ev == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) loaded = 1;
    if (ev == MF_MEDIA_ENGINE_EVENT_ERROR) { err = 1; printf("error event %lu hr %08lx\n", (unsigned long)a, b); }
    if (ev == MF_MEDIA_ENGINE_EVENT_ENDED) ended = 1;
    if (ev == MF_MEDIA_ENGINE_EVENT_CANPLAY) canplay++;
    return S_OK;
}
static IMFMediaEngineNotifyVtbl vt = { n_qi, n_ar, n_rel, n_ev };

static void dump(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, const char *path)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *st;
    BITMAPFILEHEADER fh = { 0x4d42 };
    BITMAPINFOHEADER ih = { sizeof(ih) };
    FILE *f;

    ID3D11Texture2D_GetDesc(tex, &td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && (f = fopen(path, "wb")))
    {
        ih.biWidth = td.Width;
        ih.biHeight = -(LONG)td.Height;
        ih.biPlanes = 1;
        ih.biBitCount = 32;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize = fh.bfOffBits + td.Width * td.Height * 4;
        fwrite(&fh, sizeof(fh), 1, f);
        fwrite(&ih, sizeof(ih), 1, f);
        for (UINT y = 0; y < td.Height; y++) fwrite((BYTE *)m.pData + y * m.RowPitch, 4, td.Width, f);
        fclose(f);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        printf("wrote %s (%ux%u)\n", path, td.Width, td.Height);
    }
    ID3D11Texture2D_Release(st);
}

int main(int argc, char **argv)
{
    IMFMediaEngineNotify nt = { &vt };
    IMFMediaEngineClassFactory *f;
    IMFDXGIDeviceManager *mgr;
    ID3D11DeviceContext *ctx;
    ID3D11Device *dev = NULL;
    ID3D10Multithread *mt;
    IMFAttributes *a;
    IMFMediaEngine *e;
    WCHAR url[2048];
    UINT token;
    int seconds = argc > 2 ? atoi(argv[2]) : 20, frames = 0, last_frames = 0;
    double seek = argc > 3 ? atof(argv[3]) : -1;
    DWORD t0;

    if (argc < 2) { printf("usage: livetest URL [SECONDS [SEEK_AT_10S]]\n"); return 1; }
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, url, 2048);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (getenv("FAKE_UNITY"))
    {
        HRESULT (WINAPI *get_class)(REFCLSID, REFIID, void **);
        HMODULE dll;
        void *obj;

        LoadLibraryA("d3d11.dll");
        LoadLibraryA("UnityPlayer.dll");
        dll = LoadLibraryA("rebornmf.dll");
        get_class = dll ? (void *)GetProcAddress(dll, "DllGetClassObject") : NULL;
        if (get_class) get_class(&IID_IUnknown, &IID_IUnknown, &obj);   /* starts the hooks */
        Sleep(1500);
    }
    D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                      NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx);
    if (!dev) { printf("no d3d11 device\n"); return 1; }
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&mt)))
    {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
    MFCreateDXGIDeviceManager(&token, &mgr);
    IMFDXGIDeviceManager_ResetDevice(mgr, (IUnknown *)dev, token);
    CoCreateInstance(&CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IMFMediaEngineClassFactory, (void **)&f);
    MFCreateAttributes(&a, 3);
    IMFAttributes_SetUnknown(a, &MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)&nt);
    IMFAttributes_SetUnknown(a, &MF_MEDIA_ENGINE_DXGI_MANAGER, (IUnknown *)mgr);
    IMFAttributes_SetUINT32(a, &MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (FAILED(IMFMediaEngineClassFactory_CreateInstance(f, 0, a, &e))) { printf("no media engine\n"); return 1; }

    t0 = GetTickCount();
    IMFMediaEngine_SetSource(e, SysAllocString(url));
    IMFMediaEngine_Play(e);
    for (int i = 0; i < 1200 && !loaded && !err; i++) Sleep(50);
    printf("metadata after %.1f s: loaded %ld error %ld\n", (GetTickCount() - t0) / 1000.0, loaded, err);
    if (!loaded) return 1;

    DWORD w = 0, h = 0;
    IMFMediaEngine_GetNativeVideoSize(e, &w, &h);
    double d = IMFMediaEngine_GetDuration(e);
    printf("size %lux%lu, duration %s%.2f\n", w, h, isinf(d) ? "inf " : "", d);
    {
        IMFMediaEngineEx *ex;
        DWORD ch = 0;
        if (SUCCEEDED(IMFMediaEngine_QueryInterface(e, &IID_IMFMediaEngineEx, (void **)&ex)))
        {
            IMFMediaEngineEx_GetResourceCharacteristics(ex, &ch);
            IMFMediaEngineEx_Release(ex);
        }
        printf("characteristics %#lx (live %d, can seek %d, can pause %d)\n", ch, !!(ch & 1), !!(ch & 2), !!(ch & 4));
    }
    D3D11_TEXTURE2D_DESC td = { w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    ID3D11Texture2D *tex;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
    RECT rc = { 0, 0, w, h };
    MFARGB bk = { 0, 0, 0, 255 };
    LONGLONG pts;

    int dump_at = getenv("DUMP_AT") ? atoi(getenv("DUMP_AT")) : -1;
    for (int i = 0; i < seconds * 50 && !err; i++)
    {
        Sleep(20);
        if (getenv("RESIZE_TEXTURE"))
        {
            DWORD cx = 0, cy = 0;

            IMFMediaEngine_GetNativeVideoSize(e, &cx, &cy);
            if (cx && cy && (cx != td.Width || cy != td.Height))
            {
                printf("video size %lux%lu: new texture, drawing with the old rectangle\n", cx, cy);
                ID3D11Texture2D_Release(tex);
                td.Width = cx;
                td.Height = cy;
                ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
            }
        }
        if (i == dump_at * 50) dump(dev, ctx, tex, "frame.bmp");
        if (IMFMediaEngine_OnVideoStreamTick(e, &pts) == S_OK &&
            SUCCEEDED(IMFMediaEngine_TransferVideoFrame(e, (IUnknown *)tex, NULL, &rc, &bk)))
            frames++;
        if (i == 10 * 50 && seek >= 0)
            printf("seek to %.1f: hr %08lx\n", seek, IMFMediaEngine_SetCurrentTime(e, seek));
        if (i == 3 * 50 && getenv("AVPRO_RELOAD"))
        {
            IMFMediaTimeRange *r = NULL;
            double s0 = -1, s1 = -1;
            LONG c = canplay;

            if (SUCCEEDED(IMFMediaEngine_GetSeekable(e, &r)) && r && IMFMediaTimeRange_GetLength(r))
            {
                IMFMediaTimeRange_GetStart(r, 0, &s0);
                IMFMediaTimeRange_GetEnd(r, 0, &s1);
            }
            printf("seekable %.2f..%.2f at time %.2f\n", s0, s1, IMFMediaEngine_GetCurrentTime(e));
            IMFMediaEngine_Pause(e);
            Sleep(500);
            IMFMediaEngine_Play(e);
            IMFMediaEngine_Pause(e);
            printf("Load: hr %08lx\n", IMFMediaEngine_Load(e));
            for (int k = 0; k < 200 && canplay == c; k++) Sleep(20);
            printf("loaded again: %d, time %.2f, duration %.2f, paused %d\n", canplay != c,
                   IMFMediaEngine_GetCurrentTime(e), IMFMediaEngine_GetDuration(e), IMFMediaEngine_IsPaused(e));
        }
        if (i % 50 == 49)
        {
            DWORD cx = 0, cy = 0;

            IMFMediaEngine_GetNativeVideoSize(e, &cx, &cy);
            printf("t=%2ds play time %.2f duration %.2f frames %d (+%d) ended %ld paused %d size %lux%lu\n",
                   (i + 1) / 50, IMFMediaEngine_GetCurrentTime(e), IMFMediaEngine_GetDuration(e), frames,
                   frames - last_frames, ended, IMFMediaEngine_IsPaused(e), cx, cy);
            last_frames = frames;
        }
    }
    t0 = GetTickCount();
    IMFMediaEngine_Shutdown(e);
    printf("Shutdown took %lu ms\n", GetTickCount() - t0);
    t0 = GetTickCount();
    IMFMediaEngine_Release(e);
    printf("Release took %lu ms\n", GetTickCount() - t0);
    Sleep(1500);
    return 0;
}
