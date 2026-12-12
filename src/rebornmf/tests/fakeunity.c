/* A stand-in for UnityPlayer.dll to test texlimit.c (see texlimittest.c), and
 * to make rebornmf.dll install its media engine hooks (livetest.c, FAKE_UNITY=1):
 * the script function tables (names and functions, 37 entries, the texture
 * limit at 20), the getter and setter as Unity 2021.3 compiles them, and a main
 * loop that calls PeekMessageA like Unity's.
 * Build:
 *   x86_64-w64-mingw32-gcc -O2 -shared -o UnityPlayer.dll fakeunity.c */
#include <windows.h>

__declspec(dllexport) int fake_limit, fake_set_calls;
int fake_get(void);
void fake_set(int);
static void dummy(void) {}

__asm__(
    ".text\n"
    "fake_get:\n"
    "    sub $0x28, %rsp\n"
    "    call quality_settings\n"
    "    movl (%rax), %eax\n"
    "    add $0x28, %rsp\n"
    "    ret\n"
    "fake_set:\n"
    "    .byte 0x40, 0x53\n"             /* rex push rbx */
    "    .byte 0x48, 0x83, 0xec, 0x20\n" /* sub rsp,0x20 */
    "    .byte 0x8b, 0xd9\n"             /* mov ebx,ecx */
    "    call quality_settings\n"
    "    movl %ebx, (%rax)\n"
    "    incl fake_set_calls(%rip)\n"
    "    add $0x20, %rsp\n"
    "    pop %rbx\n"
    "    ret\n"
    "quality_settings:\n"
    "    lea fake_limit(%rip), %rax\n"
    "    ret\n");

struct tables
{
    ULONG_PTR pad0[4];
    const char *names[37];
    ULONG_PTR pad1[4];
    void *funcs[37];
    ULONG_PTR pad2[4];
};
struct tables tables =
{
    { 1, 2, 3, 4 },
    {
        "UnityEngine.Fake::f00",
        "UnityEngine.Fake::f01",
        "UnityEngine.Fake::f02",
        "UnityEngine.Fake::f03",
        "UnityEngine.Fake::f04",
        "UnityEngine.Fake::f05",
        "UnityEngine.Fake::f06",
        "UnityEngine.Fake::f07",
        "UnityEngine.Fake::f08",
        "UnityEngine.Fake::f09",
        "UnityEngine.Fake::f10",
        "UnityEngine.Fake::f11",
        "UnityEngine.Fake::f12",
        "UnityEngine.Fake::f13",
        "UnityEngine.Fake::f14",
        "UnityEngine.Fake::f15",
        "UnityEngine.Fake::f16",
        "UnityEngine.Fake::f17",
        "UnityEngine.Fake::f18",
        "UnityEngine.QualitySettings::get_masterTextureLimit",
        "UnityEngine.QualitySettings::set_masterTextureLimit",
        "UnityEngine.Fake::f21",
        "UnityEngine.Fake::f22",
        "UnityEngine.Fake::f23",
        "UnityEngine.Fake::f24",
        "UnityEngine.Fake::f25",
        "UnityEngine.Fake::f26",
        "UnityEngine.Fake::f27",
        "UnityEngine.Fake::f28",
        "UnityEngine.Fake::f29",
        "UnityEngine.Fake::f30",
        "UnityEngine.Fake::f31",
        "UnityEngine.Fake::f32",
        "UnityEngine.Fake::f33",
        "UnityEngine.Fake::f34",
        "UnityEngine.Fake::f35",
        "UnityEngine.Fake::f36",
    },
    { 1, 2, 3, 4 },
    {
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)fake_get,
        (void *)fake_set,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
        (void *)dummy,
    },
    { 1, 2, 3, 4 },
};

/* frames of Unity's main loop; the other PeekMessageA calls Unity makes use other flags */
__declspec(dllexport) void run_frames(int n)
{
    MSG msg;
    for (int i = 0; i < n; i++)
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
        PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE | PM_QS_SENDMESSAGE);
        PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE);
        Sleep(16);
    }
}
