/*
 * Shared-texture bridge for AVPro Video under DXVK on Wine 8.3.
 *
 * AVPro decodes video on its own D3D11 device and hands every frame to
 * Unity's device through a shared texture (CreateSharedHandle +
 * OpenSharedResource1, synchronised with a keyed mutex). DXVK needs
 * VK_KHR_external_memory_win32 for that, which Wine 8.3 doesn't have, so the
 * shared handle can't be created and the TV (and the login video) stay blank.
 *
 * This emulates the sharing inside the process. When DXVK can't make a shared
 * handle, a stand-in handle is returned. Opening it creates an ordinary texture
 * on the opening device. When the producer releases the keyed mutex after
 * writing a new frame, the frame is copied into a staging texture (no wait).
 * When the consumer acquires the keyed mutex, the newest finished copy is
 * uploaded to its texture.
 *
 * Only standard D3D11/DXGI calls are used. The hooks replace six entries in the
 * vtables of d3d11.dll's device, DXGI resource and keyed mutex classes. They
 * pass every call through unchanged unless real sharing failed first.
 * DXVK-macOS has no keyed mutex at all; there the texture's QueryInterface is
 * hooked instead and hands out the bridge's own (see own_keyed_mutex_for).
 *
 * It also hooks Wine's media engine: to skip re-copying unchanged frames, to
 * add seeking (a stub in Wine 8.3; Reborn seeks every TV to the room's shared
 * position), and to log what the game does with each player.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <math.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <mferror.h>
#include "rebornmf.h"

/* {7d2e9b41-5c3a-4f86-b1d2-0e4a6c8f3b15}: private data key for lifetime watchers */
static const GUID GUID_RebornBridgeWatch =
    { 0x7d2e9b41, 0x5c3a, 0x4f86, { 0xb1, 0xd2, 0x0e, 0x4a, 0x6c, 0x8f, 0x3b, 0x15 } };

#define MAX_BRIDGES 1024
#define FAKE_KMT_BASE 0x52420000u
#define RING 3

struct bridge
{
    CRITICAL_SECTION cs;
    ID3D11Texture2D *volatile src;  /* producer texture (weak; NULL once destroyed) */
    ID3D11Texture2D *volatile dst;  /* consumer texture (weak) */
    HANDLE nt_handle;               /* last stand-in NT handle given out */
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D *ring[RING];    /* staging copies on the producer's device */
    LONG ring_seq[RING];            /* 0 = empty/consumed */
    LONG seq, shown_seq;
    int next;
    BOOL written;                   /* TransferVideoFrame wrote a new frame since the last copy */
    BOOL have_pts;
    LONGLONG last_pts;
    BOOL unsupported, logged_in, logged_out;
    LONG frames_in, frames_out, skipped;
};

static CRITICAL_SECTION table_cs;
static struct bridge bridges[MAX_BRIDGES];
static volatile LONG bridge_count;
static BOOL engine_hooks;  /* TransferVideoFrame is hooked, so "written" is reliable */
/* Real shared handles are created but can't be opened (DXVK 2.x on upstream
   Wine 9+: no Proton shared-resource driver), so every shared texture is
   bridged. */
static BOOL bridge_all;

static HRESULT (STDMETHODCALLTYPE *orig_OpenSharedResource)(ID3D11Device *, HANDLE, REFIID, void **);
static HRESULT (STDMETHODCALLTYPE *orig_OpenSharedResource1)(ID3D11Device1 *, HANDLE, REFIID, void **);
static HRESULT (STDMETHODCALLTYPE *orig_GetSharedHandle)(IDXGIResource1 *, HANDLE *);
static HRESULT (STDMETHODCALLTYPE *orig_CreateSharedHandle)(IDXGIResource1 *, const SECURITY_ATTRIBUTES *, DWORD,
                                                            const WCHAR *, HANDLE *);
static HRESULT (STDMETHODCALLTYPE *orig_AcquireSync)(IDXGIKeyedMutex *, UINT64, DWORD);
static HRESULT (STDMETHODCALLTYPE *orig_ReleaseSync)(IDXGIKeyedMutex *, UINT64);

/* ---------- lifetime watcher (released by d3d11 when the texture dies) ---------- */

struct watcher { IUnknown iface; LONG ref; struct bridge *b; BOOL is_src; };

static HRESULT WINAPI w_QueryInterface(IUnknown *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown)) { *out = iface; IUnknown_AddRef(iface); return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI w_AddRef(IUnknown *iface) { return InterlockedIncrement(&((struct watcher *)iface)->ref); }
static ULONG WINAPI w_Release(IUnknown *iface)
{
    struct watcher *w = (struct watcher *)iface;
    ULONG ref = InterlockedDecrement(&w->ref);
    struct bridge *b = w->b;

    if (ref) return ref;
    EnterCriticalSection(&b->cs);
    if (w->is_src)
    {
        b->src = NULL;
        for (int i = 0; i < RING; i++)
            if (b->ring[i]) { ID3D11Texture2D_Release(b->ring[i]); b->ring[i] = NULL; }
        log_msg("d3d bridge %d: video texture closed (%ld frames copied, %ld shown, %ld repeats skipped)",
                (int)(b - bridges), b->frames_in, b->frames_out, b->skipped);
    }
    else b->dst = NULL;
    LeaveCriticalSection(&b->cs);
    free(w);
    return 0;
}
static const IUnknownVtbl watcher_vtbl = { w_QueryInterface, w_AddRef, w_Release };

static void watch(ID3D11Texture2D *tex, struct bridge *b, BOOL is_src)
{
    struct watcher *w = calloc(1, sizeof(*w));
    if (!w) return;
    w->iface.lpVtbl = (IUnknownVtbl *)&watcher_vtbl;
    w->ref = 1;
    w->b = b;
    w->is_src = is_src;
    if (FAILED(ID3D11Texture2D_SetPrivateDataInterface(tex, &GUID_RebornBridgeWatch, &w->iface)))
        log_msg("d3d bridge: SetPrivateDataInterface failed");
    IUnknown_Release(&w->iface);  /* the texture holds it now */
}

/* ---------- table ---------- */

static struct bridge *find_src(ID3D11Texture2D *tex)
{
    struct bridge *ret = NULL;
    EnterCriticalSection(&table_cs);
    for (LONG i = 0; i < bridge_count && !ret; i++) if (bridges[i].src == tex) ret = &bridges[i];
    LeaveCriticalSection(&table_cs);
    return ret;
}

static struct bridge *find_dst(ID3D11Texture2D *tex)
{
    struct bridge *ret = NULL;
    EnterCriticalSection(&table_cs);
    for (LONG i = 0; i < bridge_count && !ret; i++) if (bridges[i].dst == tex) ret = &bridges[i];
    LeaveCriticalSection(&table_cs);
    return ret;
}

static struct bridge *find_handle(HANDLE h)
{
    struct bridge *ret = NULL;
    ULONG_PTR v = (ULONG_PTR)h;

    if (!h) return NULL;
    EnterCriticalSection(&table_cs);
    if (v >= FAKE_KMT_BASE && v < FAKE_KMT_BASE + 4 * MAX_BRIDGES && !(v & 3))
    {
        LONG i = (LONG)((v - FAKE_KMT_BASE) / 4);
        if (i < bridge_count) ret = &bridges[i];
    }
    for (LONG i = 0; i < bridge_count && !ret; i++) if (bridges[i].nt_handle == h) ret = &bridges[i];
    LeaveCriticalSection(&table_cs);
    return ret;
}

static BOOL planar(DXGI_FORMAT f)
{
    return f == DXGI_FORMAT_NV12 || f == DXGI_FORMAT_P010 || f == DXGI_FORMAT_P016 ||
           f == DXGI_FORMAT_420_OPAQUE || f == DXGI_FORMAT_NV11 || f == DXGI_FORMAT_P208 ||
           f == DXGI_FORMAT_V208 || f == DXGI_FORMAT_V408;
}

/* Gives out a stand-in handle for a texture whose real sharing failed. */
static BOOL fake_handle(IUnknown *resource, BOOL nt, HANDLE *out)
{
    ID3D11Texture2D *tex;
    struct bridge *b;
    LONG index;

    if (FAILED(IUnknown_QueryInterface(resource, &IID_ID3D11Texture2D, (void **)&tex))) return FALSE;
    if (!(b = find_src(tex)))
    {
        EnterCriticalSection(&table_cs);
        /* Reuse the slot of a pair whose textures are both gone. */
        for (index = 0; index < bridge_count; index++)
            if (!bridges[index].src && !bridges[index].dst) break;
        if (index < MAX_BRIDGES)
        {
            b = &bridges[index];
            if (index == bridge_count) InitializeCriticalSection(&b->cs);
            EnterCriticalSection(&b->cs);
            memset((char *)b + offsetof(struct bridge, src), 0, sizeof(*b) - offsetof(struct bridge, src));
            ID3D11Texture2D_GetDesc(tex, &b->desc);
            b->src = tex;
            b->written = TRUE;
            if (planar(b->desc.Format)) b->unsupported = TRUE;
            LeaveCriticalSection(&b->cs);
            if (index == bridge_count) InterlockedIncrement(&bridge_count);
        }
        LeaveCriticalSection(&table_cs);
        if (!b) { ID3D11Texture2D_Release(tex); return FALSE; }
        watch(tex, b, TRUE);
        log_msg("d3d bridge %d: emulating shared texture %ux%u format %u%s", (int)index, b->desc.Width,
                b->desc.Height, b->desc.Format, b->unsupported ? " (planar format, not supported)" : "");
    }
    ID3D11Texture2D_Release(tex);

    if (nt)
    {
        /* A real handle, so the caller's CloseHandle() works. */
        HANDLE h = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!h) return FALSE;
        EnterCriticalSection(&table_cs);
        b->nt_handle = h;
        LeaveCriticalSection(&table_cs);
        *out = h;
    }
    else *out = (HANDLE)(ULONG_PTR)(FAKE_KMT_BASE + 4 * (b - bridges));
    return TRUE;
}

static HRESULT open_bridge(ID3D11Device *dev, struct bridge *b, REFIID riid, void **out)
{
    D3D11_TEXTURE2D_DESC desc = b->desc;
    ID3D11Texture2D *dst;
    HRESULT hr;

    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(dev, &desc, NULL, &dst)))
    {
        log_msg("d3d bridge %d: could not create the consumer texture (hr %08lx)", (int)(b - bridges), hr);
        return hr;
    }
    watch(dst, b, FALSE);
    EnterCriticalSection(&b->cs);
    b->dst = dst;
    b->shown_seq = 0;
    LeaveCriticalSection(&b->cs);
    log_msg("d3d bridge %d: opened on the second device", (int)(b - bridges));
    hr = ID3D11Texture2D_QueryInterface(dst, riid, out);
    ID3D11Texture2D_Release(dst);
    return hr;
}

/* ---------- frame copies ---------- */

/* Producer side: queue a GPU copy of the new frame into the next staging
   texture. Nothing waits for the GPU here. */
static void capture(struct bridge *b, ID3D11Texture2D *src)
{
    ID3D11DeviceContext *ctx;
    ID3D11Device *dev;
    HRESULT hr;
    int slot;

    EnterCriticalSection(&b->cs);
    if (b->src != src || b->unsupported || !b->written) goto done;
    b->written = FALSE;
    slot = b->next;
    ID3D11Texture2D_GetDevice(src, &dev);
    if (!b->ring[slot])
    {
        D3D11_TEXTURE2D_DESC desc = b->desc;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(dev, &desc, NULL, &b->ring[slot])))
        {
            log_msg("d3d bridge %d: no staging texture (hr %08lx)", (int)(b - bridges), hr);
            b->ring[slot] = NULL;
            b->unsupported = TRUE;
            ID3D11Device_Release(dev);
            goto done;
        }
    }
    ID3D11Device_GetImmediateContext(dev, &ctx);
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)b->ring[slot], 0, 0, 0, 0,
                                              (ID3D11Resource *)src, 0, NULL);
    ID3D11DeviceContext_Flush(ctx);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    b->ring_seq[slot] = ++b->seq;
    b->next = (slot + 1) % RING;
    b->frames_in++;
    if (!b->logged_in)
    {
        b->logged_in = TRUE;
        log_msg("d3d bridge %d: first frame captured (thread %lu)", (int)(b - bridges), GetCurrentThreadId());
    }
done:
    LeaveCriticalSection(&b->cs);
}

/* Consumer side: upload the newest copy the GPU has finished, if it's newer
   than what the consumer texture already shows. */
static void upload(struct bridge *b, ID3D11Texture2D *dst)
{
    ID3D11DeviceContext *src_ctx = NULL, *dst_ctx;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Device *dev;

    EnterCriticalSection(&b->cs);
    if (b->dst != dst || !b->src) goto done;
    for (;;)
    {
        int best = -1;
        for (int i = 0; i < RING; i++)
            if (b->ring_seq[i] > b->shown_seq && (best < 0 || b->ring_seq[i] > b->ring_seq[best])) best = i;
        if (best < 0) break;
        if (!src_ctx)
        {
            ID3D11Texture2D_GetDevice(b->ring[best], &dev);
            ID3D11Device_GetImmediateContext(dev, &src_ctx);
            ID3D11Device_Release(dev);
        }
        if (FAILED(ID3D11DeviceContext_Map(src_ctx, (ID3D11Resource *)b->ring[best], 0, D3D11_MAP_READ,
                                           D3D11_MAP_FLAG_DO_NOT_WAIT, &map)))
        {
            /* Still being copied: try an older finished copy that is newer
               than the one shown; otherwise wait for the next frame. */
            LONG s = b->ring_seq[best];
            b->ring_seq[best] = -s;  /* hide it for this pass */
            continue;
        }
        ID3D11Texture2D_GetDevice(dst, &dev);
        ID3D11Device_GetImmediateContext(dev, &dst_ctx);
        ID3D11Device_Release(dev);
        ID3D11DeviceContext_UpdateSubresource(dst_ctx, (ID3D11Resource *)dst, 0, NULL, map.pData, map.RowPitch, 0);
        ID3D11DeviceContext_Release(dst_ctx);
        ID3D11DeviceContext_Unmap(src_ctx, (ID3D11Resource *)b->ring[best], 0);
        b->shown_seq = b->ring_seq[best];
        b->frames_out++;
        if (!b->logged_out)
        {
            b->logged_out = TRUE;
            log_msg("d3d bridge %d: first frame shown (thread %lu)", (int)(b - bridges), GetCurrentThreadId());
        }
        break;
    }
    for (int i = 0; i < RING; i++) if (b->ring_seq[i] < 0) b->ring_seq[i] = -b->ring_seq[i];
    if (src_ctx) ID3D11DeviceContext_Release(src_ctx);
done:
    LeaveCriticalSection(&b->cs);
}

/* ---------- D3D11/DXGI hooks ---------- */

static HRESULT STDMETHODCALLTYPE hook_OpenSharedResource(ID3D11Device *dev, HANDLE h, REFIID riid, void **out)
{
    struct bridge *b = bridge_count ? find_handle(h) : NULL;
    if (!b) return orig_OpenSharedResource(dev, h, riid, out);
    return open_bridge(dev, b, riid, out);
}

static HRESULT STDMETHODCALLTYPE hook_OpenSharedResource1(ID3D11Device1 *dev, HANDLE h, REFIID riid, void **out)
{
    struct bridge *b = bridge_count ? find_handle(h) : NULL;
    if (!b) return orig_OpenSharedResource1(dev, h, riid, out);
    return open_bridge((ID3D11Device *)dev, b, riid, out);
}

static HRESULT STDMETHODCALLTYPE hook_GetSharedHandle(IDXGIResource1 *res, HANDLE *out)
{
    HRESULT hr;
    if (bridge_all && out && fake_handle((IUnknown *)res, FALSE, out)) return S_OK;
    hr = orig_GetSharedHandle(res, out);
    if ((FAILED(hr) || (out && !*out)) && out && fake_handle((IUnknown *)res, FALSE, out)) return S_OK;
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_CreateSharedHandle(IDXGIResource1 *res, const SECURITY_ATTRIBUTES *sa,
                                                         DWORD access, const WCHAR *name, HANDLE *out)
{
    HRESULT hr;
    if (bridge_all && out && !name && fake_handle((IUnknown *)res, TRUE, out)) return S_OK;
    hr = orig_CreateSharedHandle(res, sa, access, name, out);
    if (FAILED(hr) && out && !name && fake_handle((IUnknown *)res, TRUE, out)) return S_OK;
    return hr;
}

/* Keyed-mutex calls on a bridged texture are the frame signals: the consumer
   acquiring it shows the newest frame, the producer releasing it captures one.
   They return FALSE for textures that aren't bridged. */
static BOOL bridge_acquire(ID3D11Texture2D *tex)
{
    struct bridge *b;

    if (!bridge_count) return FALSE;
    if ((b = find_dst(tex))) { upload(b, tex); return TRUE; }
    return find_src(tex) != NULL;
}

static BOOL bridge_release(ID3D11Texture2D *tex)
{
    struct bridge *b;

    if (!bridge_count) return FALSE;
    if ((b = find_src(tex))) { capture(b, tex); return TRUE; }
    return find_dst(tex) != NULL;
}

static HRESULT STDMETHODCALLTYPE hook_AcquireSync(IDXGIKeyedMutex *km, UINT64 key, DWORD ms)
{
    ID3D11Texture2D *tex;

    if (bridge_count && SUCCEEDED(IDXGIKeyedMutex_QueryInterface(km, &IID_ID3D11Texture2D, (void **)&tex)))
    {
        BOOL mine = bridge_acquire(tex);
        ID3D11Texture2D_Release(tex);
        if (mine) return S_OK;
    }
    return orig_AcquireSync(km, key, ms);
}

static HRESULT STDMETHODCALLTYPE hook_ReleaseSync(IDXGIKeyedMutex *km, UINT64 key)
{
    ID3D11Texture2D *tex;

    if (bridge_count && SUCCEEDED(IDXGIKeyedMutex_QueryInterface(km, &IID_ID3D11Texture2D, (void **)&tex)))
    {
        BOOL mine = bridge_release(tex);
        ID3D11Texture2D_Release(tex);
        if (mine) return S_OK;
    }
    return orig_ReleaseSync(km, key);
}

/* ---------- a keyed mutex where d3d11.dll has none (DXVK-macOS) ----------

   DXVK-macOS 1.10.3 doesn't implement IDXGIKeyedMutex, and AVPro gets no
   picture without one. The texture's QueryInterface is hooked: when d3d11.dll
   has no keyed mutex for a texture created with SHARED_KEYEDMUTEX (or one the
   bridge made), it gets this object. Its AcquireSync and ReleaseSync only
   signal the bridge, as the hooks above do with a real keyed mutex. It is a
   tear-off: AddRef and Release go to the texture, and the texture's private
   data holds it until the texture is destroyed. */

/* {3f8a6c21-9d4e-4b57-a0c3-6e1d2b9f7a48}: private data key that holds it */
static const GUID GUID_RebornKeyedMutex =
    { 0x3f8a6c21, 0x9d4e, 0x4b57, { 0xa0, 0xc3, 0x6e, 0x1d, 0x2b, 0x9f, 0x7a, 0x48 } };

struct own_km
{
    IDXGIKeyedMutex iface;  /* shares the texture's reference count */
    IUnknown holder;        /* held by the texture's private data */
    LONG holder_ref;
    ID3D11Texture2D *tex;   /* weak: this object dies with the texture */
};

static BOOL own_keyed_mutex;  /* d3d11.dll has no IDXGIKeyedMutex; the bridge supplies one */
static struct own_km *own_kms[MAX_BRIDGES];  /* under table_cs */
static HRESULT (STDMETHODCALLTYPE *orig_TexQueryInterface)(ID3D11Texture2D *, REFIID, void **);

static struct own_km *okm_impl(IDXGIKeyedMutex *iface) { return CONTAINING_RECORD(iface, struct own_km, iface); }

static HRESULT STDMETHODCALLTYPE okm_QueryInterface(IDXGIKeyedMutex *iface, REFIID riid, void **out)
{
    struct own_km *k = okm_impl(iface);

    if (!IsEqualIID(riid, &IID_IDXGIKeyedMutex)) return orig_TexQueryInterface(k->tex, riid, out);
    ID3D11Texture2D_AddRef(k->tex);
    *out = iface;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE okm_AddRef(IDXGIKeyedMutex *iface) { return ID3D11Texture2D_AddRef(okm_impl(iface)->tex); }
static ULONG STDMETHODCALLTYPE okm_Release(IDXGIKeyedMutex *iface) { return ID3D11Texture2D_Release(okm_impl(iface)->tex); }

/* IDXGIObject and IDXGIDeviceSubObject: answered by the texture's IDXGIResource. */
static IDXGIResource *okm_resource(IDXGIKeyedMutex *iface)
{
    IDXGIResource *r;
    return SUCCEEDED(orig_TexQueryInterface(okm_impl(iface)->tex, &IID_IDXGIResource, (void **)&r)) ? r : NULL;
}
#define OKM_FORWARD(call) do { IDXGIResource *r = okm_resource(iface); HRESULT hr = E_NOINTERFACE; \
        if (r) { hr = call; IDXGIResource_Release(r); } return hr; } while (0)
static HRESULT STDMETHODCALLTYPE okm_SetPrivateData(IDXGIKeyedMutex *iface, REFGUID g, UINT size, const void *data)
{ OKM_FORWARD(IDXGIResource_SetPrivateData(r, g, size, data)); }
static HRESULT STDMETHODCALLTYPE okm_SetPrivateDataInterface(IDXGIKeyedMutex *iface, REFGUID g, const IUnknown *unk)
{ OKM_FORWARD(IDXGIResource_SetPrivateDataInterface(r, g, unk)); }
static HRESULT STDMETHODCALLTYPE okm_GetPrivateData(IDXGIKeyedMutex *iface, REFGUID g, UINT *size, void *data)
{ OKM_FORWARD(IDXGIResource_GetPrivateData(r, g, size, data)); }
static HRESULT STDMETHODCALLTYPE okm_GetParent(IDXGIKeyedMutex *iface, REFIID riid, void **parent)
{ OKM_FORWARD(IDXGIResource_GetParent(r, riid, parent)); }
static HRESULT STDMETHODCALLTYPE okm_GetDevice(IDXGIKeyedMutex *iface, REFIID riid, void **device)
{ OKM_FORWARD(IDXGIResource_GetDevice(r, riid, device)); }

static HRESULT STDMETHODCALLTYPE okm_AcquireSync(IDXGIKeyedMutex *iface, UINT64 key, DWORD ms)
{
    bridge_acquire(okm_impl(iface)->tex);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE okm_ReleaseSync(IDXGIKeyedMutex *iface, UINT64 key)
{
    bridge_release(okm_impl(iface)->tex);
    return S_OK;
}

static const IDXGIKeyedMutexVtbl own_km_vtbl =
{
    okm_QueryInterface, okm_AddRef, okm_Release, okm_SetPrivateData, okm_SetPrivateDataInterface,
    okm_GetPrivateData, okm_GetParent, okm_GetDevice, okm_AcquireSync, okm_ReleaseSync,
};

static HRESULT STDMETHODCALLTYPE okh_QueryInterface(IUnknown *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown)) { *out = iface; IUnknown_AddRef(iface); return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE okh_AddRef(IUnknown *iface)
{
    return InterlockedIncrement(&CONTAINING_RECORD(iface, struct own_km, holder)->holder_ref);
}
static ULONG STDMETHODCALLTYPE okh_Release(IUnknown *iface)
{
    struct own_km *k = CONTAINING_RECORD(iface, struct own_km, holder);
    ULONG ref = InterlockedDecrement(&k->holder_ref);

    if (ref) return ref;
    EnterCriticalSection(&table_cs);
    for (int i = 0; i < MAX_BRIDGES; i++) if (own_kms[i] == k) own_kms[i] = NULL;
    LeaveCriticalSection(&table_cs);
    free(k);
    return 0;
}
static const IUnknownVtbl own_km_holder_vtbl = { okh_QueryInterface, okh_AddRef, okh_Release };

/* Returns the texture's stand-in keyed mutex, made on first use. */
static HRESULT own_keyed_mutex_for(ID3D11Texture2D *tex, void **out)
{
    struct own_km *k = NULL;
    int i, free_slot = -1;
    HRESULT hr = S_OK;

    EnterCriticalSection(&table_cs);
    for (i = 0; i < MAX_BRIDGES && !k; i++)
    {
        if (own_kms[i] && own_kms[i]->tex == tex) k = own_kms[i];
        else if (!own_kms[i] && free_slot < 0) free_slot = i;
    }
    if (!k)
    {
        if (free_slot < 0 || !(k = calloc(1, sizeof(*k)))) hr = E_OUTOFMEMORY;
        else
        {
            k->iface.lpVtbl = (IDXGIKeyedMutexVtbl *)&own_km_vtbl;
            k->holder.lpVtbl = (IUnknownVtbl *)&own_km_holder_vtbl;
            k->tex = tex;  /* holder_ref 0: the texture's AddRef makes it 1 */
            if (FAILED(hr = ID3D11Texture2D_SetPrivateDataInterface(tex, &GUID_RebornKeyedMutex, &k->holder)))
            {
                log_msg("d3d bridge: could not attach a keyed mutex to a texture (hr %08lx)", hr);
                free(k);
                k = NULL;
            }
            else own_kms[free_slot] = k;
        }
    }
    LeaveCriticalSection(&table_cs);
    if (!k) { *out = NULL; return FAILED(hr) ? hr : E_NOINTERFACE; }
    ID3D11Texture2D_AddRef(tex);
    *out = &k->iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE hook_TexQueryInterface(ID3D11Texture2D *tex, REFIID riid, void **out)
{
    HRESULT hr = orig_TexQueryInterface(tex, riid, out);
    D3D11_TEXTURE2D_DESC desc;

    if (SUCCEEDED(hr) || !out || !IsEqualIID(riid, &IID_IDXGIKeyedMutex)) return hr;
    ID3D11Texture2D_GetDesc(tex, &desc);
    if (!(desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) && !find_src(tex) && !find_dst(tex)) return hr;
    return own_keyed_mutex_for(tex, out);
}

/* ---------- media engine hooks ---------- */

/* The start of Wine 8.3's struct media_engine (dlls/mfmediaengine/main.c),
   to reach its media session for seeking. Checked against a test engine
   before it's used. */
struct wine_media_engine
{
    void *ifaces[5];
    LONG refcount;
    IMFMediaEngineNotify *callback;
    IMFAttributes *attributes;
    IMFDXGIDeviceManager *device_manager;
    HANDLE device_handle;
    int mode;
    unsigned int flags;
    double playback_rate, default_playback_rate, volume, duration;
    int network_state, error_code;
    HRESULT extended_code;
    int ready_state, preload;
    IMFMediaSession *session;
    IMFPresentationClock *clock;
};

#define WINE_ENGINE_IS_ENDED 0x4000  /* FLAGS_ENGINE_IS_ENDED */

/* Per-player record: log numbering and throttling, and seek state. */
struct engine_info
{
    void *engine;
    int id;
    DWORD last_state;
    int calls;
    IMFMediaSession *session;
    BOOL pending;   /* seek applies at the next session start (player paused or still loading) */
    BOOL seeking;   /* a seek is on its way; report its target as the position */
    double target;
    LONG seek_gen;
    BSTR url;            /* the TV stream's URL, to reload a live stream (hook_Load) */
    DWORD reload_since;
    int reloads;
    DWORD play_at;       /* when Play was last called */
    DWORD restart_at;    /* when restart_live last opened the link again */
    DWORD shown_cx, shown_cy;  /* the picture size AVPro opened the video with (GetNativeVideoSize) */
    BOOL size_logged;    /* the size kept after a restart was logged */
    UINT drawn_cx, drawn_cy;  /* AVPro's picture and rectangle after a restart, as last logged */
    LONG drawn_right, drawn_bottom;
    int drawn_logs;
    BOOL scale_logged;   /* scaled_transfer's first use after a restart was logged */
    IUnknown *scaled_surface;  /* scaled_transfer's last picture and frame */
    LONGLONG scaled_pts;
};
static struct engine_info engines[64];
static int engine_next_id = 1;
static BOOL seek_supported;
static IMFMediaEngineClassFactory *engine_factory;

static struct engine_info *engine_get(void *engine)
{
    struct engine_info *e = NULL, *oldest = &engines[0];

    EnterCriticalSection(&table_cs);
    for (int i = 0; i < 64 && !e; i++)
    {
        if (engines[i].engine == engine) e = &engines[i];
        else if (engines[i].id < oldest->id) oldest = &engines[i];
    }
    if (!e)
    {
        e = oldest;
        memset(e, 0, sizeof(*e));
        e->engine = engine;
        e->id = engine_next_id++;
    }
    LeaveCriticalSection(&table_cs);
    return e;
}

#define LOG_CALLS 200  /* per player */

static HRESULT (STDMETHODCALLTYPE *orig_TransferVideoFrame)(IMFMediaEngine *, IUnknown *, const MFVideoNormalizedRect *,
                                                            const RECT *, const MFARGB *);
static HRESULT (STDMETHODCALLTYPE *orig_OnVideoStreamTick)(IMFMediaEngine *, LONGLONG *);
static HRESULT (STDMETHODCALLTYPE *orig_Play)(IMFMediaEngine *);
static HRESULT (STDMETHODCALLTYPE *orig_Pause)(IMFMediaEngine *);
static HRESULT (STDMETHODCALLTYPE *orig_SetCurrentTime)(IMFMediaEngine *, double);
static HRESULT (STDMETHODCALLTYPE *orig_SetCurrentTimeEx)(IMFMediaEngineEx *, double, MF_MEDIA_ENGINE_SEEK_MODE);
static double (STDMETHODCALLTYPE *orig_GetCurrentTime)(IMFMediaEngine *);
static BOOL (STDMETHODCALLTYPE *orig_IsSeeking)(IMFMediaEngine *);
static HRESULT (STDMETHODCALLTYPE *orig_GetSeekable)(IMFMediaEngine *, IMFMediaTimeRange **);
static HRESULT (STDMETHODCALLTYPE *orig_SetMuted)(IMFMediaEngine *, BOOL);
static HRESULT (STDMETHODCALLTYPE *orig_SetVolume)(IMFMediaEngine *, double);
static HRESULT (STDMETHODCALLTYPE *orig_SetPlaybackRate)(IMFMediaEngine *, double);
static HRESULT (STDMETHODCALLTYPE *orig_SetSource)(IMFMediaEngine *, BSTR);
static HRESULT (STDMETHODCALLTYPE *orig_Load)(IMFMediaEngine *);
static HRESULT (STDMETHODCALLTYPE *orig_Shutdown)(IMFMediaEngine *);
static HRESULT (STDMETHODCALLTYPE *orig_GetNativeVideoSize)(IMFMediaEngine *, DWORD *, DWORD *);
static HRESULT (STDMETHODCALLTYPE *orig_SessionStart)(IMFMediaSession *, const GUID *, const PROPVARIANT *);

static void log_state(IMFMediaEngine *engine, struct engine_info *e, const char *why)
{
    IMFMediaError *err = NULL;
    USHORT code = 0;

    if (SUCCEEDED(IMFMediaEngine_GetError(engine, &err)) && err)
    {
        code = IMFMediaError_GetErrorCode(err);
        IMFMediaError_Release(err);
    }
    log_msg("player %d %s: time %.2f / %.2f, paused %d, ended %d, ready %u, network %u, muted %d, volume %.2f, "
            "rate %.2f, error %u", e->id, why, orig_GetCurrentTime(engine), IMFMediaEngine_GetDuration(engine),
            IMFMediaEngine_IsPaused(engine), IMFMediaEngine_IsEnded(engine), IMFMediaEngine_GetReadyState(engine),
            IMFMediaEngine_GetNetworkState(engine), IMFMediaEngine_GetMuted(engine), IMFMediaEngine_GetVolume(engine),
            IMFMediaEngine_GetPlaybackRate(engine), code);
}

#define CALL_LOG(engine, fmt, ...) do { \
        struct engine_info *e_ = engine_get(engine); \
        if (e_->calls++ < LOG_CALLS) log_msg("player %d: " fmt, e_->id, ##__VA_ARGS__); \
    } while (0)

static void notify(IMFMediaEngine *engine, DWORD event)
{
    IMFMediaEngineNotify *cb = ((struct wine_media_engine *)engine)->callback;
    if (cb) IMFMediaEngineNotify_EventNotify(cb, event, 0, 0);
}

static HRESULT transfer_frame(IMFMediaEngine *engine, IUnknown *surface,
        const MFVideoNormalizedRect *src_rect, const RECT *dst_rect, const MFARGB *color)
{
    ID3D11Texture2D *tex;
    struct engine_info *e;
    struct bridge *b = NULL;
    LONGLONG pts = 0;
    BOOL have_pts;
    HRESULT hr;
    DWORD now;

    if (bridge_count && surface && SUCCEEDED(IUnknown_QueryInterface(surface, &IID_ID3D11Texture2D, (void **)&tex)))
    {
        b = find_src(tex);
        ID3D11Texture2D_Release(tex);
    }
    e = engine_get(engine);
    now = GetTickCount();
    if (!e->last_state || now - e->last_state >= 3000)
    {
        e->last_state = now | 1;
        log_state(engine, e, b ? "playing" : "playing (not bridged)");
    }
    if (!b) return orig_TransferVideoFrame(engine, surface, src_rect, dst_rect, color);

    /* Wine's OnVideoStreamTick reports the current frame every time, not
       only new ones, so AVPro copies the same frame every rendered frame. */
    have_pts = orig_OnVideoStreamTick(engine, &pts) == S_OK;
    EnterCriticalSection(&b->cs);
    if (have_pts && b->have_pts && pts == b->last_pts)
    {
        b->skipped++;
        LeaveCriticalSection(&b->cs);
        return S_OK;
    }
    LeaveCriticalSection(&b->cs);
    hr = orig_TransferVideoFrame(engine, surface, src_rect, dst_rect, color);
    if (SUCCEEDED(hr))
    {
        EnterCriticalSection(&b->cs);
        b->have_pts = have_pts;
        b->last_pts = pts;
        b->written = TRUE;
        LeaveCriticalSection(&b->cs);
    }
    return hr;
}

/* A TV started during a Twitch ad shows the ad, whose picture size differs
   from the stream's (Wine's player stops where it changes). Once the stream
   is on, the helper asks for a restart (livestream.c): open the link again,
   which makes a new recording that starts with the stream, as hook_Load does.
   AVPro asks for every frame here, so the restart comes within a frame. */
static void restart_live(IMFMediaEngine *engine)
{
    struct engine_info *e = engine_get(engine);
    BSTR url = NULL;
    BOOL play;

    /* Not while the TV is still loading (a restart or AVPro's own Load): two
       loads at once can leave Wine's engine on the older one, stuck. The
       request waits for a later frame. */
    if (IMFMediaEngine_GetReadyState(engine) < MF_MEDIA_ENGINE_READY_HAVE_METADATA ||
        IMFMediaEngine_GetNetworkState(engine) != MF_MEDIA_ENGINE_NETWORK_IDLE) return;
    EnterCriticalSection(&table_cs);
    if (e->url) url = SysAllocString(e->url);
    LeaveCriticalSection(&table_cs);
    if (!url) return;
    if (RebornLiveRestartWanted(url))
    {
        e->restart_at = GetTickCount() | 1;
        e->drawn_logs = 0;
        e->scale_logged = FALSE;
        e->scaled_surface = NULL;
        e->size_logged = FALSE;
        play = !IMFMediaEngine_IsPaused(engine);
        log_msg("player %d: the stream is on after a Twitch ad, opening it again (%s)", e->id,
                play ? "playing when it's loaded" : "staying paused");
        /* Wine's Play does nothing while an earlier Play still counts as
           waiting (only Pause clears that), and the new video then never
           starts: the TV keeps the ad's last frame (seen in game). AVPro
           pauses before its Load too. */
        if (play) orig_Pause(engine);
        if (SUCCEEDED(orig_SetSource(engine, url)) && play) orig_Play(engine);
    }
    SysFreeString(url);
}

/* After a restart the stream can have another picture size than the ad AVPro
   opened with (a Twitch ad is 1920x1080, the stream the game asks for
   1280x720). So that AVPro has nothing to set up again, the TV keeps reporting
   the size AVPro opened it with after a restart, and Wine scales the stream's
   frames to it. */
static HRESULT STDMETHODCALLTYPE hook_GetNativeVideoSize(IMFMediaEngine *engine, DWORD *cx, DWORD *cy)
{
    HRESULT hr = orig_GetNativeVideoSize(engine, cx, cy);
    struct engine_info *e;

    if (FAILED(hr) || !cx || !cy) return hr;
    e = engine_get(engine);
    if (!e->restart_at)
    {
        if (*cx && *cy) { e->shown_cx = *cx; e->shown_cy = *cy; }
        return hr;
    }
    if (e->shown_cx && (*cx != e->shown_cx || *cy != e->shown_cy))
    {
        if (*cx && *cy && !e->size_logged)
        {
            e->size_logged = TRUE;
            log_msg("player %d: after the restart, keeping AVPro's picture size %lux%lu for the stream's %lux%lu",
                    e->id, e->shown_cx, e->shown_cy, *cx, *cy);
        }
        *cx = e->shown_cx;
        *cy = e->shown_cy;
    }
    return hr;
}

/* Logs (a few times) where AVPro draws after a restart, for the next look. */
static void log_restart_rect(IMFMediaEngine *engine, IUnknown *surface, const RECT *dst_rect)
{
    struct engine_info *e = engine_get(engine);
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D *tex;
    RECT r = { 0 };

    if (!e->restart_at || e->drawn_logs >= 4 || !surface ||
        FAILED(IUnknown_QueryInterface(surface, &IID_ID3D11Texture2D, (void **)&tex))) return;
    ID3D11Texture2D_GetDesc(tex, &desc);
    ID3D11Texture2D_Release(tex);
    if (dst_rect) r = *dst_rect;
    if (desc.Width == e->drawn_cx && desc.Height == e->drawn_cy && r.right == e->drawn_right &&
        r.bottom == e->drawn_bottom) return;
    e->drawn_logs++;
    e->drawn_cx = desc.Width;
    e->drawn_cy = desc.Height;
    e->drawn_right = r.right;
    e->drawn_bottom = r.bottom;
    log_msg("player %d: after the restart AVPro draws to %ld,%ld-%ld,%ld%s of its %ux%u picture", e->id,
            r.left, r.top, r.right, r.bottom, dst_rect ? "" : " (all)", desc.Width, desc.Height);
}

/* Wine 11.23 copies a video frame that fits into AVPro's picture pixel for
   pixel, unscaled (media_engine_transfer_d3d11); only a frame that doesn't fit
   goes through its scaling shader. After a restart the stream's frames can be
   smaller than AVPro's picture (whose size hook_GetNativeVideoSize keeps), and
   they filled only its top left, the old picture the rest (seen with a made-up
   stream). So this asks for a frame region s times the frame, with the target
   rectangle s times the picture: the copy doesn't fit, and the shader draws
   the whole frame over the whole picture. Only for the same shape of picture,
   since the shader centers a different shape on the enlarged rectangle. Wine
   reads such frames back through memory, so a frame AVPro already has isn't
   drawn again. Returns FALSE when the normal transfer should run. */
static BOOL scaled_transfer(IMFMediaEngine *engine, struct engine_info *e, IUnknown *surface,
        const MFVideoNormalizedRect *src_rect, const RECT *dst_rect, const MFARGB *color, HRESULT *hr)
{
    D3D11_TEXTURE2D_DESC desc;
    MFVideoNormalizedRect big_src;
    ID3D11Texture2D *tex;
    DWORD cx = 0, cy = 0;
    LONGLONG pts = 0;
    BOOL have_pts;
    RECT big_dst;
    float scale;

    if (!surface || (src_rect && (src_rect->left || src_rect->top || src_rect->right != 1.0f ||
                                  src_rect->bottom != 1.0f))) return FALSE;
    if (FAILED(IUnknown_QueryInterface(surface, &IID_ID3D11Texture2D, (void **)&tex))) return FALSE;
    ID3D11Texture2D_GetDesc(tex, &desc);
    ID3D11Texture2D_Release(tex);
    if (dst_rect && (dst_rect->left || dst_rect->top || dst_rect->right != (LONG)desc.Width ||
                     dst_rect->bottom != (LONG)desc.Height)) return FALSE;
    if (FAILED(orig_GetNativeVideoSize(engine, &cx, &cy)) || !cx || !cy) return FALSE;
    if (cx == desc.Width && cy == desc.Height) return FALSE;
    if (llabs((LONGLONG)cx * desc.Height - (LONGLONG)cy * desc.Width) * 50 > (LONGLONG)cx * desc.Height)
        return FALSE;
    have_pts = orig_OnVideoStreamTick(engine, &pts) == S_OK;
    if (have_pts && e->scaled_surface == surface && pts == e->scaled_pts)
    {
        *hr = S_OK;
        return TRUE;
    }
    scale = (float)(desc.Width + cx) / cx;
    big_src.left = big_src.top = 0.0f;
    big_src.right = big_src.bottom = scale;
    SetRect(&big_dst, 0, 0, lroundf(desc.Width * scale), lroundf(desc.Height * scale));
    if (!e->scale_logged)
    {
        e->scale_logged = TRUE;
        log_msg("player %d: after the restart, scaling the stream's %lux%lu frames to AVPro's %ux%u picture",
                e->id, cx, cy, desc.Width, desc.Height);
    }
    *hr = transfer_frame(engine, surface, &big_src, &big_dst, color);
    e->scaled_surface = SUCCEEDED(*hr) && have_pts ? surface : NULL;
    e->scaled_pts = pts;
    return TRUE;
}

static HRESULT STDMETHODCALLTYPE hook_TransferVideoFrame(IMFMediaEngine *engine, IUnknown *surface,
        const MFVideoNormalizedRect *src_rect, const RECT *dst_rect, const MFARGB *color)
{
    struct engine_info *e = engine_get(engine);
    HRESULT hr;

    /* While a restart loads, a frame request makes Wine set its frame texture
       up again at the old video's size (it learns the new size only once the
       new video is loaded) and keep it: the stream then filled only the top
       left of the picture, the ad's last frame the rest (seen with a made-up
       stream). AVPro keeps its last picture until the stream is loaded. */
    if (e->restart_at && IMFMediaEngine_GetReadyState(engine) < MF_MEDIA_ENGINE_READY_HAVE_METADATA) return S_OK;
    if (!e->restart_at || !scaled_transfer(engine, e, surface, src_rect, dst_rect, color, &hr))
        hr = transfer_frame(engine, surface, src_rect, dst_rect, color);
    log_restart_rect(engine, surface, dst_rect);
    if (RebornLiveRestartPending()) restart_live(engine);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_Play(IMFMediaEngine *engine)
{
    struct engine_info *e = engine_get(engine);
    e->play_at = GetTickCount();
    CALL_LOG(engine, "Play");
    return orig_Play(engine);
}

static HRESULT STDMETHODCALLTYPE hook_Pause(IMFMediaEngine *engine)
{
    CALL_LOG(engine, "Pause");
    return orig_Pause(engine);
}

/* ----- seeking. Wine 8.3's SetCurrentTime is a stub, and its media session
   can't seek while playing. Restarting it at the new position from paused
   leaves frames from the old position queued in the video sink, which then
   block newer frames after a backward seek. A stop flushes the sinks and
   decoders, so a seek is Stop + Start(position), like the first start. ----- */

struct seek_watch { IMFMediaEngine *engine; LONG gen; BOOL fire; DWORD start; LONGLONG old_pts; BOOL had_pts; };

/* Waits until the clock and the video frame are at the new position, then
   stops reporting the target and (if asked) tells the player the seek ended. */
static DWORD WINAPI seek_watch_thread(void *arg)
{
    struct seek_watch *w = arg;
    struct engine_info *e = engine_get(w->engine);
    BOOL video = IMFMediaEngine_HasVideo(w->engine), done = FALSE, current = TRUE;
    double target, now = 0;
    LONGLONG pts = 0;
    HRESULT hr = S_OK;

    EnterCriticalSection(&table_cs);
    target = e->target;
    LeaveCriticalSection(&table_cs);
    while (GetTickCount() - w->start < 5000)
    {
        Sleep(15);
        EnterCriticalSection(&table_cs);
        current = e->engine == w->engine && e->seek_gen == w->gen;
        LeaveCriticalSection(&table_cs);
        if (!current) break;
        if ((hr = orig_OnVideoStreamTick(w->engine, &pts)) == MF_E_SHUTDOWN) { current = FALSE; break; }
        now = orig_GetCurrentTime(w->engine);
        if (now > target - 1.0 && now < target + 1.0 &&
            (!video || (hr == S_OK && (!w->had_pts || pts != w->old_pts) &&
                        pts / 1e7 > target - 1.0 && pts / 1e7 < target + 2.0)))
        {
            done = TRUE;
            break;
        }
    }
    if (current)
    {
        EnterCriticalSection(&table_cs);
        if (e->engine == w->engine && e->seek_gen == w->gen) e->seeking = FALSE;
        else current = FALSE;
        LeaveCriticalSection(&table_cs);
    }
    if (current)
    {
        if (done) CALL_LOG(w->engine, "seek to %.2f done after %lu ms", target, GetTickCount() - w->start);
        else CALL_LOG(w->engine, "seek to %.2f: not there after 5 s (time %.2f, frame %.2f)", target, now, pts / 1e7);
        if (w->fire)
        {
            notify(w->engine, MF_MEDIA_ENGINE_EVENT_SEEKED);
            notify(w->engine, MF_MEDIA_ENGINE_EVENT_TIMEUPDATE);
        }
    }
    IMFMediaEngine_Release(w->engine);
    free(w);
    return 0;
}

static void start_seek_watch(IMFMediaEngine *engine, LONG gen, BOOL fire)
{
    struct seek_watch *w = calloc(1, sizeof(*w));
    HANDLE thread = NULL;

    if (w)
    {
        w->engine = engine;
        w->gen = gen;
        w->fire = fire;
        w->start = GetTickCount();
        w->had_pts = orig_OnVideoStreamTick(engine, &w->old_pts) == S_OK;
        IMFMediaEngine_AddRef(engine);
        if (!(thread = CreateThread(NULL, 0, seek_watch_thread, w, 0, NULL)))
        {
            IMFMediaEngine_Release(engine);
            free(w);
        }
    }
    if (thread) CloseHandle(thread);
    else
    {
        struct engine_info *e = engine_get(engine);
        EnterCriticalSection(&table_cs);
        if (e->seek_gen == gen) e->seeking = FALSE;
        LeaveCriticalSection(&table_cs);
        if (fire)
        {
            notify(engine, MF_MEDIA_ENGINE_EVENT_SEEKED);
            notify(engine, MF_MEDIA_ENGINE_EVENT_TIMEUPDATE);
        }
    }
}

static HRESULT do_seek(IMFMediaEngine *engine, double t, HRESULT orig_hr)
{
    struct wine_media_engine *impl = (struct wine_media_engine *)engine;
    struct engine_info *e = engine_get(engine);
    double from, duration;
    BOOL paused, ended, now, restart, again = FALSE;
    USHORT ready;
    LONG gen = 0;

    if (orig_hr != E_NOTIMPL || !seek_supported) return orig_hr;
    from = orig_GetCurrentTime(engine);
    duration = IMFMediaEngine_GetDuration(engine);
    paused = IMFMediaEngine_IsPaused(engine);
    ended = IMFMediaEngine_IsEnded(engine);
    ready = IMFMediaEngine_GetReadyState(engine);
    if (!(t >= 0)) t = 0;
    if (duration > 0 && isfinite(duration) && t > duration) t = duration;
    /* Wine leaves a player that played to the end "not paused" (and ignores
       Play), so the game sees nothing to restart. On Windows a seek there
       plays on from the new position; do the same. */
    restart = ended && !paused && ready >= MF_MEDIA_ENGINE_READY_HAVE_METADATA;
    if (restart && duration > 0 && isfinite(duration) && t >= duration - 0.5)
    {
        CALL_LOG(engine, "seek to %.2f: already at the end", t);
        notify(engine, MF_MEDIA_ENGINE_EVENT_SEEKING);
        notify(engine, MF_MEDIA_ENGINE_EVENT_SEEKED);
        notify(engine, MF_MEDIA_ENGINE_EVENT_TIMEUPDATE);
        return S_OK;
    }
    now = (!paused && !ended && ready >= MF_MEDIA_ENGINE_READY_HAVE_METADATA) || restart;

    EnterCriticalSection(&table_cs);
    if (now && e->seeking && t > e->target - 1.0 && t < e->target + 1.0) again = TRUE;
    else
    {
        e->session = impl->session;
        e->target = t;
        e->pending = !now;
        e->seeking = now;
        gen = ++e->seek_gen;
    }
    LeaveCriticalSection(&table_cs);
    if (again)
    {
        CALL_LOG(engine, "seek to %.2f: already on the way", t);
        return S_OK;
    }

    CALL_LOG(engine, "seek to %.2f from %.2f (%s)", t, from, restart ? "now, playing again after the end" :
             now ? "now" : paused ? "at next play, paused" : ended ? "at next play, ended" : "when loaded");
    notify(engine, MF_MEDIA_ENGINE_EVENT_SEEKING);
    if (now)
    {
        PROPVARIANT pos;
        pos.vt = VT_I8;
        pos.hVal.QuadPart = (LONGLONG)(t * 10000000.0);
        /* No frames arrive after the end, so nothing else changes the flags
           now; the player counts as playing again (it never left "playing"). */
        if (restart) InterlockedAnd((LONG volatile *)&impl->flags, ~WINE_ENGINE_IS_ENDED);
        start_seek_watch(engine, gen, TRUE);
        IMFMediaSession_Stop(impl->session);
        orig_SessionStart(impl->session, &GUID_NULL, &pos);
    }
    else
    {
        notify(engine, MF_MEDIA_ENGINE_EVENT_SEEKED);
        notify(engine, MF_MEDIA_ENGINE_EVENT_TIMEUPDATE);
    }
    return S_OK;
}

/* The player's own start (Play) uses the current position; a seek made while
   paused or loading replaces that with its target. */
static HRESULT STDMETHODCALLTYPE hook_SessionStart(IMFMediaSession *session, const GUID *format, const PROPVARIANT *pos)
{
    struct engine_info *e = NULL;
    PROPVARIANT seek;
    IMFMediaEngine *engine = NULL;
    double target = 0;
    LONG gen = 0;

    if (pos && pos->vt == VT_EMPTY && seek_supported)
    {
        EnterCriticalSection(&table_cs);
        for (int i = 0; i < 64 && !e; i++)
            if (engines[i].engine && engines[i].session == session && engines[i].pending) e = &engines[i];
        if (e)
        {
            e->pending = FALSE;
            e->seeking = TRUE;
            gen = ++e->seek_gen;
            target = e->target;
            engine = e->engine;
        }
        LeaveCriticalSection(&table_cs);
        if (e)
        {
            /* Starting exactly at the end shows nothing (no frame comes);
               Windows shows the last frame. Play the last half second. */
            double duration = IMFMediaEngine_GetDuration(engine);
            if (duration > 1.0 && isfinite(duration) && target > duration - 0.5)
            {
                target = duration - 0.5;
                EnterCriticalSection(&table_cs);
                if (e->engine == engine && e->seek_gen == gen) e->target = target;
                LeaveCriticalSection(&table_cs);
            }
            CALL_LOG(engine, "starting at %.2f (seek made earlier)", target);
            seek.vt = VT_I8;
            seek.hVal.QuadPart = (LONGLONG)(target * 10000000.0);
            start_seek_watch(engine, gen, FALSE);
            IMFMediaSession_Stop(session);  /* flush; harmless if already stopped */
            return orig_SessionStart(session, format, &seek);
        }
    }
    return orig_SessionStart(session, format, pos);
}

static HRESULT STDMETHODCALLTYPE hook_SetCurrentTime(IMFMediaEngine *engine, double t)
{
    return do_seek(engine, t, orig_SetCurrentTime(engine, t));
}

static HRESULT STDMETHODCALLTYPE hook_SetCurrentTimeEx(IMFMediaEngineEx *engine, double t, MF_MEDIA_ENGINE_SEEK_MODE mode)
{
    return do_seek((IMFMediaEngine *)engine, t, orig_SetCurrentTimeEx(engine, t, mode));
}

static double STDMETHODCALLTYPE hook_GetCurrentTime(IMFMediaEngine *engine)
{
    struct engine_info *e = engine_get(engine);
    BOOL seeking;
    double t;

    EnterCriticalSection(&table_cs);
    seeking = e->pending || e->seeking;
    t = e->target;
    LeaveCriticalSection(&table_cs);
    return seeking ? t : orig_GetCurrentTime(engine);
}

static BOOL STDMETHODCALLTYPE hook_IsSeeking(IMFMediaEngine *engine)
{
    struct engine_info *e = engine_get(engine);
    BOOL seeking;

    EnterCriticalSection(&table_cs);
    seeking = e->seeking;
    LeaveCriticalSection(&table_cs);
    return seeking || orig_IsSeeking(engine);
}

/* Wine 8.3 has no seekable ranges; the whole file is seekable here. */
static HRESULT STDMETHODCALLTYPE hook_GetSeekable(IMFMediaEngine *engine, IMFMediaTimeRange **out)
{
    HRESULT hr = orig_GetSeekable(engine, out);
    double duration = IMFMediaEngine_GetDuration(engine), now;

    if (hr == E_NOTIMPL && out && engine_factory && seek_supported)  /* Wine 8.3 */
    {
        if (FAILED(hr = IMFMediaEngineClassFactory_CreateTimeRange(engine_factory, out))) return hr;
        if (duration > 0 && isfinite(duration)) IMFMediaTimeRange_AddRange(*out, 0.0, duration);
        return S_OK;
    }
    /* A live stream (livestream.c): Wine 11 reports 0 to infinity (it reads
       the source's "can pause" flag as "seekable"). What's recorded so far,
       up to the current position, is what's really there: the player is at
       the live edge. (AVPro restarts a live stream anyway; see hook_Load.) */
    if (SUCCEEDED(hr) && out && *out && isinf(duration) && duration > 0)
    {
        now = orig_GetCurrentTime(engine);
        IMFMediaTimeRange_Clear(*out);
        IMFMediaTimeRange_AddRange(*out, 0.0, now > 0 && isfinite(now) ? now : 0.0);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_SetMuted(IMFMediaEngine *engine, BOOL muted)
{
    if (IMFMediaEngine_GetMuted(engine) != muted) CALL_LOG(engine, "SetMuted %d", muted);
    return orig_SetMuted(engine, muted);
}

static HRESULT STDMETHODCALLTYPE hook_SetVolume(IMFMediaEngine *engine, double volume)
{
    double old = IMFMediaEngine_GetVolume(engine);
    if (old - volume > 0.05 || volume - old > 0.05 || (volume == 0) != (old == 0))
        CALL_LOG(engine, "SetVolume %.2f", volume);
    return orig_SetVolume(engine, volume);
}

static HRESULT STDMETHODCALLTYPE hook_SetPlaybackRate(IMFMediaEngine *engine, double rate)
{
    if (IMFMediaEngine_GetPlaybackRate(engine) != rate) CALL_LOG(engine, "SetPlaybackRate %.2f", rate);
    return orig_SetPlaybackRate(engine, rate);
}

static HRESULT STDMETHODCALLTYPE hook_SetSource(IMFMediaEngine *engine, BSTR url)
{
    struct engine_info *e = engine_get(engine);
    BSTR copy = url ? SysAllocString(url) : NULL, old;

    log_msg("player %d: SetSource (%s)", e->id, url && !wcsncmp(url, L"http", 4) ? "TV stream" : "file");
    EnterCriticalSection(&table_cs);
    old = e->url;
    e->url = copy;
    e->reloads = 0;
    e->restart_at = 0;  /* a new video: AVPro sets its picture up again */
    e->shown_cx = e->shown_cy = 0;
    LeaveCriticalSection(&table_cs);
    SysFreeString(old);
    return orig_SetSource(engine, url);
}

/* Wine's Load does nothing (E_NOTIMPL). AVPro calls it on a live stream right
   after the game's Play, with a Pause in between, to start at the live edge;
   on Windows that reloads the stream, which then starts by itself (autoplay;
   Wine keeps the setting but never acts on it). Setting the same URL again
   reloads: the helper starts a new recording from the live edge and Wine drops
   the old one once the new one is loaded. Play while that loads starts it when
   it's ready, if autoplay is on or Play came just before. At most 3 reloads a
   minute, so a player that keeps asking can't loop. */
static HRESULT STDMETHODCALLTYPE hook_Load(IMFMediaEngine *engine)
{
    HRESULT hr = orig_Load(engine);
    double duration = IMFMediaEngine_GetDuration(engine);
    struct engine_info *e;
    DWORD now = GetTickCount();
    BSTR url = NULL;
    BOOL autoplay, play;

    if (hr != E_NOTIMPL) return hr;
    e = engine_get(engine);
    autoplay = IMFMediaEngine_GetAutoPlay(engine);
    play = autoplay || now - e->play_at < 1000;
    if (e->restart_at && now - e->restart_at < 15000 &&
        IMFMediaEngine_GetReadyState(engine) < MF_MEDIA_ENGINE_READY_HAVE_METADATA)
    {
        /* restart_live is already loading the stream from the live edge. */
        CALL_LOG(engine, "Load: the live stream is loading again already (after a Twitch ad)%s",
                 play ? ", playing when it's loaded" : "");
        if (play) orig_Play(engine);
        return S_OK;
    }
    if (!isinf(duration) || duration < 0) return hr;
    EnterCriticalSection(&table_cs);
    if (now - e->reload_since > 60000) { e->reload_since = now; e->reloads = 0; }
    if (e->url && e->reloads < 3)
    {
        e->reloads++;
        url = SysAllocString(e->url);
    }
    LeaveCriticalSection(&table_cs);
    if (!url)
    {
        CALL_LOG(engine, "Load: not reloading the live stream again within a minute");
        return hr;
    }
    CALL_LOG(engine, "Load: reloading the live stream (autoplay %d, %s)", autoplay,
             play ? "playing when it's loaded" : "staying paused");
    hr = orig_SetSource(engine, url);
    SysFreeString(url);
    if (SUCCEEDED(hr) && play) orig_Play(engine);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hook_Shutdown(IMFMediaEngine *engine)
{
    struct engine_info *e = engine_get(engine);
    BSTR url;
    log_state(engine, e, "shutdown");
    EnterCriticalSection(&table_cs);
    e->pending = e->seeking = FALSE;
    e->seek_gen++;
    url = e->url;
    e->url = NULL;
    LeaveCriticalSection(&table_cs);
    SysFreeString(url);
    return orig_Shutdown(engine);
}

/* A throwaway media engine, only to reach the vtables of Wine's engine and
   media session. */
struct dummy_notify { IMFMediaEngineNotify iface; };
static HRESULT WINAPI dn_QueryInterface(IMFMediaEngineNotify *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFMediaEngineNotify)) { *out = iface; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI dn_AddRef(IMFMediaEngineNotify *iface) { return 2; }
static ULONG WINAPI dn_Release(IMFMediaEngineNotify *iface) { return 1; }
static HRESULT WINAPI dn_EventNotify(IMFMediaEngineNotify *iface, DWORD event, DWORD_PTR p1, DWORD p2) { return S_OK; }
static const IMFMediaEngineNotifyVtbl dummy_notify_vtbl = { dn_QueryInterface, dn_AddRef, dn_Release, dn_EventNotify };
static struct dummy_notify dummy_notify = { { (IMFMediaEngineNotifyVtbl *)&dummy_notify_vtbl } };

static void *patch_slot(void *obj, size_t offset, void *hook);

static BOOL same_object(void *obj, REFIID riid)
{
    IUnknown *unk;
    BOOL ret;

    if (!obj || FAILED(IUnknown_QueryInterface((IUnknown *)obj, riid, (void **)&unk))) return FALSE;
    ret = unk == obj;
    IUnknown_Release(unk);
    return ret;
}

static void install_engine_hooks(void)
{
    IMFMediaEngineClassFactory *factory = NULL;
    IMFAttributes *attrs = NULL;
    IMFMediaEngine *engine = NULL;
    struct wine_media_engine *impl;
    HRESULT hr;

    if (FAILED(hr = CoCreateInstance(&CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_INPROC_SERVER,
                                     &IID_IMFMediaEngineClassFactory, (void **)&factory)) ||
        FAILED(hr = MFCreateAttributes(&attrs, 2)) ||
        FAILED(hr = IMFAttributes_SetUnknown(attrs, &MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)&dummy_notify.iface)) ||
        FAILED(hr = IMFAttributes_SetUINT32(attrs, &MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM)) ||
        FAILED(hr = IMFMediaEngineClassFactory_CreateInstance(factory, 0, attrs, &engine)))
    {
        log_msg("media engine hooks: no test engine (hr %08lx), not installed", hr);
        goto done;
    }
    impl = (struct wine_media_engine *)engine;
    seek_supported = impl->callback == &dummy_notify.iface && same_object(impl->session, &IID_IMFMediaSession) &&
                     same_object(impl->clock, &IID_IMFPresentationClock);
    orig_OnVideoStreamTick = engine->lpVtbl->OnVideoStreamTick;
    orig_GetCurrentTime = engine->lpVtbl->GetCurrentTime;
    orig_GetNativeVideoSize = patch_slot(engine, offsetof(IMFMediaEngineVtbl, GetNativeVideoSize),
                                         hook_GetNativeVideoSize);
    orig_TransferVideoFrame = patch_slot(engine, offsetof(IMFMediaEngineVtbl, TransferVideoFrame), hook_TransferVideoFrame);
    orig_Play = patch_slot(engine, offsetof(IMFMediaEngineVtbl, Play), hook_Play);
    orig_Pause = patch_slot(engine, offsetof(IMFMediaEngineVtbl, Pause), hook_Pause);
    orig_SetMuted = patch_slot(engine, offsetof(IMFMediaEngineVtbl, SetMuted), hook_SetMuted);
    orig_SetVolume = patch_slot(engine, offsetof(IMFMediaEngineVtbl, SetVolume), hook_SetVolume);
    orig_SetPlaybackRate = patch_slot(engine, offsetof(IMFMediaEngineVtbl, SetPlaybackRate), hook_SetPlaybackRate);
    orig_SetSource = patch_slot(engine, offsetof(IMFMediaEngineVtbl, SetSource), hook_SetSource);
    orig_Shutdown = patch_slot(engine, offsetof(IMFMediaEngineVtbl, Shutdown), hook_Shutdown);
    orig_Load = patch_slot(engine, offsetof(IMFMediaEngineVtbl, Load), hook_Load);
    orig_GetSeekable = patch_slot(engine, offsetof(IMFMediaEngineVtbl, GetSeekable), hook_GetSeekable);
    if (seek_supported)
    {
        IMFMediaEngineEx *ex;

        orig_SessionStart = patch_slot(impl->session, offsetof(IMFMediaSessionVtbl, Start), hook_SessionStart);
        orig_SetCurrentTime = patch_slot(engine, offsetof(IMFMediaEngineVtbl, SetCurrentTime), hook_SetCurrentTime);
        orig_IsSeeking = patch_slot(engine, offsetof(IMFMediaEngineVtbl, IsSeeking), hook_IsSeeking);
        /* Only if IMFMediaEngineEx shares the vtable, so the Ex slot exists. */
        if (SUCCEEDED(IMFMediaEngine_QueryInterface(engine, &IID_IMFMediaEngineEx, (void **)&ex)))
        {
            if (ex->lpVtbl == (IMFMediaEngineExVtbl *)engine->lpVtbl)
                orig_SetCurrentTimeEx = patch_slot(engine, offsetof(IMFMediaEngineExVtbl, SetCurrentTimeEx),
                                                   hook_SetCurrentTimeEx);
            IMFMediaEngineEx_Release(ex);
        }
        patch_slot(engine, offsetof(IMFMediaEngineVtbl, GetCurrentTime), hook_GetCurrentTime);
        seek_supported = orig_SessionStart && orig_SetCurrentTime && orig_IsSeeking && orig_GetSeekable;
        engine_factory = factory;
        factory = NULL;
    }
    engine_hooks = orig_TransferVideoFrame && orig_OnVideoStreamTick;
    log_msg("media engine hooks: %s, seeking %s", engine_hooks ? "installed" : "failed",
            seek_supported ? "added" : "not added (unknown media engine layout)");
    /* Our own hooks run for this one too; it never logs (no frames). */
    orig_Shutdown ? orig_Shutdown(engine) : IMFMediaEngine_Shutdown(engine);
done:
    if (engine) IMFMediaEngine_Release(engine);
    if (attrs) IMFAttributes_Release(attrs);
    if (factory) IMFMediaEngineClassFactory_Release(factory);
}

/* ---------- installation ---------- */

static void *patch_slot(void *obj, size_t offset, void *hook)
{
    void **slot = (void **)((BYTE *)*(void ***)obj + offset);
    void *orig = *slot;
    DWORD old;

    if (orig == hook) return NULL;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) return NULL;
    *slot = hook;
    VirtualProtect(slot, sizeof(void *), old, &old);
    return orig;
}

/* Installs the hooks once. Needs d3d11.dll to be loaded already. */
BOOL WINAPI RebornBridgeInstall(void)
{
    static LONG done;
    PFN_D3D11_CREATE_DEVICE create;
    D3D11_TEXTURE2D_DESC desc = { 16, 16, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                  D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
                                  D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX };
    ID3D11Device *dev = NULL;
    ID3D11Texture2D *tex = NULL;
    IDXGIResource1 *res = NULL;
    IDXGIKeyedMutex *km = NULL;
    HMODULE d3d11;
    HRESULT hr;
    BOOL ok = FALSE;

    if (InterlockedExchange(&done, 1)) return TRUE;
    InitializeCriticalSection(&table_cs);
    if (!(d3d11 = GetModuleHandleW(L"d3d11.dll")) ||
        !(create = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(d3d11, "D3D11CreateDevice")))
    {
        log_msg("d3d bridge: d3d11.dll not loaded, not installed");
        return FALSE;
    }
    /* A throwaway device, only to reach d3d11.dll's vtables. */
    if (FAILED(hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, NULL)))
    {
        log_msg("d3d bridge: D3D11CreateDevice failed (hr %08lx)", hr);
        return FALSE;
    }
    if (FAILED(hr = ID3D11Device_CreateTexture2D(dev, &desc, NULL, &tex)))
    {
        log_msg("d3d bridge: test texture failed (hr %08lx)", hr);
        goto done;
    }
    if (FAILED(ID3D11Texture2D_QueryInterface(tex, &IID_IDXGIResource1, (void **)&res)))
    {
        log_msg("d3d bridge: texture lacks IDXGIResource1, not installed");
        goto done;
    }
    if (FAILED(ID3D11Texture2D_QueryInterface(tex, &IID_IDXGIKeyedMutex, (void **)&km)))
    {
        /* DXVK-macOS: no keyed mutexes, and no shared textures either. */
        km = NULL;
        if (!(orig_TexQueryInterface = patch_slot(tex, offsetof(ID3D11Texture2DVtbl, QueryInterface),
                                                  hook_TexQueryInterface)))
        {
            log_msg("d3d bridge: texture lacks IDXGIKeyedMutex, not installed");
            goto done;
        }
        own_keyed_mutex = bridge_all = TRUE;
        log_msg("d3d bridge: textures have no keyed mutex here (DXVK-macOS); the bridge supplies one "
                "and bridging all of them");
    }
    /* Can a real shared texture be opened again? With DXVK 2.x on upstream
       Wine the handle is created, but opening it fails and AVPro then uses a
       NULL texture. Test before hooking, with the original methods. */
    if (!own_keyed_mutex)
    {
        ID3D11Device1 *dev1 = NULL;
        ID3D11Texture2D *opened = NULL;
        HANDLE h = NULL;

        if (FAILED(hr = IDXGIResource1_CreateSharedHandle(res, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                                          NULL, &h)))
            log_msg("d3d bridge: shared handles fail here (hr %08lx), bridging those", hr);
        else if (FAILED(ID3D11Device_QueryInterface(dev, &IID_ID3D11Device1, (void **)&dev1)) ||
                 FAILED(hr = ID3D11Device1_OpenSharedResource1(dev1, h, &IID_ID3D11Texture2D, (void **)&opened)) ||
                 !opened)
        {
            bridge_all = TRUE;
            log_msg("d3d bridge: shared textures can't be opened here (hr %08lx), bridging all of them", hr);
        }
        else log_msg("d3d bridge: shared textures work here, bridging only failed ones");
        if (opened) ID3D11Texture2D_Release(opened);
        if (dev1) ID3D11Device1_Release(dev1);
        if (h) CloseHandle(h);
    }
    orig_OpenSharedResource = patch_slot(dev, offsetof(ID3D11DeviceVtbl, OpenSharedResource), hook_OpenSharedResource);
    orig_OpenSharedResource1 = patch_slot(dev, offsetof(ID3D11Device1Vtbl, OpenSharedResource1), hook_OpenSharedResource1);
    orig_GetSharedHandle = patch_slot(res, offsetof(IDXGIResource1Vtbl, GetSharedHandle), hook_GetSharedHandle);
    orig_CreateSharedHandle = patch_slot(res, offsetof(IDXGIResource1Vtbl, CreateSharedHandle), hook_CreateSharedHandle);
    if (km)
    {
        orig_AcquireSync = patch_slot(km, offsetof(IDXGIKeyedMutexVtbl, AcquireSync), hook_AcquireSync);
        orig_ReleaseSync = patch_slot(km, offsetof(IDXGIKeyedMutexVtbl, ReleaseSync), hook_ReleaseSync);
    }
    ok = orig_OpenSharedResource && orig_OpenSharedResource1 && orig_GetSharedHandle &&
         orig_CreateSharedHandle && (own_keyed_mutex || (orig_AcquireSync && orig_ReleaseSync));
    log_msg("d3d bridge: %s", ok ? "installed" : "partly installed (some hooks failed)");
done:
    if (km) IDXGIKeyedMutex_Release(km);
    if (res) IDXGIResource1_Release(res);
    if (tex) ID3D11Texture2D_Release(tex);
    ID3D11Device_Release(dev);
    if (ok) install_engine_hooks();
    return ok;
}
