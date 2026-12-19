/* Shared between rebornmf.c, d3dbridge.c, wasd.c, texlimit.c and tvscratch.c. */
#ifndef REBORNMF_H
#define REBORNMF_H
#include <windows.h>

void log_msg(const char *fmt, ...);
BOOL WINAPI RebornBridgeInstall(void);
void RebornWasdInstall(HMODULE native);
void RebornSocialInstall(HMODULE native);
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

#endif
