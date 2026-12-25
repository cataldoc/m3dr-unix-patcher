/* Shared between the DLL's source files. */
#ifndef REBORNMF_H
#define REBORNMF_H
#include <windows.h>

void log_msg(const char *fmt, ...);
BOOL WINAPI RebornBridgeInstall(void);
void RebornWasdInstall(HMODULE native);
void RebornSocialInstall(HMODULE native);
void RebornWebView2Install(HMODULE native, BOOL webview2);
void RebornWebView2Track(HWND view);
void RebornWinHttpInstall(void);
/* social.c: mod's import table slot for dll!func, or NULL */
void **import_slot(HMODULE mod, const char *dll, const char *func);
void RebornTextureLimitInstall(void);
void RebornTvScratchInstall(void);
int RebornTvScratchFind(void);
int RebornTvScratchSweep(void);
BOOL readable(const BYTE *start, SIZE_T size);
struct IMFByteStream;
struct IMFMediaSource;
HRESULT RebornLiveStreamCreate(const WCHAR *path, const char *id, int port, BOOL video, const WCHAR *url,
                               struct IMFByteStream **out);
BOOL RebornLiveRestartPending(void);
BOOL RebornLiveRestartWanted(const WCHAR *url);
BOOL RebornLiveSourceMark(struct IMFMediaSource *source, struct IMFByteStream *stream);
/* httpstream.c: a seekable HTTP Range stream for a plain video the server can range-serve,
   or S_FALSE (nothing opened) to let the helper handle the URL. */
HRESULT RebornTryOpenHttpRangeStream(const WCHAR *url, struct IMFByteStream **out_stream,
                                     WCHAR *content_type_out, DWORD ct_len);

#endif
