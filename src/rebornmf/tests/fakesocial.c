/* A stand-in for Match3D.Native.dll to test social.c (see socialtest.c): a thread routine that
 * creates a "RebornSocialView43" window through its import of CreateWindowExW and, when that
 * fails, sets its "couldn't open" flag with the same instructions as build 360:
 *     call [CreateWindowExW]; mov [rsp+0x68],rax; test rax,rax; je fail
 *     fail: xchg [rip+flag],dil
 * The window class and the parent window come from fake_class and fake_parent (set by the test);
 * the style is the runtime's, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS.
 * Build:
 *   x86_64-w64-mingw32-gcc -O2 -shared -o fakesocial.dll fakesocial.c */
#include <windows.h>

__declspec(dllexport) volatile BYTE fake_fail_flag;
__declspec(dllexport) DWORD WINAPI fake_social_thread(void *arg);
static const WCHAR class_name[] = L"RebornSocialView43";
static const WCHAR empty[] = L"";
__declspec(dllexport) const WCHAR *fake_class = class_name;
__declspec(dllexport) HWND fake_parent;

__asm__(
    ".text\n"
    ".globl fake_social_thread\n"
    "fake_social_thread:\n"
    "    push %rdi\n"
    "    sub $0x80, %rsp\n"
    "    mov $1, %edi\n"
    "    xor %ecx, %ecx\n"                    /* ex style */
    "    mov fake_class(%rip), %rdx\n"
    "    lea empty(%rip), %r8\n"
    "    mov $0x46000000, %r9d\n"            /* style */
    "    movq $0, 0x20(%rsp)\n"
    "    movq $0, 0x28(%rsp)\n"
    "    movq $1, 0x30(%rsp)\n"
    "    movq $1, 0x38(%rsp)\n"
    "    mov fake_parent(%rip), %rax\n"
    "    mov %rax, 0x40(%rsp)\n"
    "    movq $0, 0x48(%rsp)\n"
    "    movq $0, 0x50(%rsp)\n"
    "    movq $0, 0x58(%rsp)\n"
    "    call *__imp_CreateWindowExW(%rip)\n"
    "    .byte 0x48, 0x89, 0x44, 0x24, 0x68\n" /* mov [rsp+0x68],rax */
    "    .byte 0x48, 0x85, 0xc0\n"             /* test rax,rax */
    "    .byte 0x0f, 0x84\n"                   /* je fail (rel32) */
    "    .long 1f - . - 4\n"
    "    mov %rax, %rcx\n"
    "    call *__imp_DestroyWindow(%rip)\n"
    "    xor %eax, %eax\n"
    "    jmp 2f\n"
    "1:\n"
    ".globl fake_fail_store\n"
    "fake_fail_store:\n"
    "    .byte 0x40, 0x86, 0x3d\n"             /* xchg [rip+fake_fail_flag],dil */
    "    .long fake_fail_flag - . - 4\n"
    "    mov $1, %eax\n"
    "2:\n"
    "    add $0x80, %rsp\n"
    "    pop %rdi\n"
    "    ret\n"
    ".section .drectve\n"
    "    .ascii \" -export:fake_social_thread -export:fake_fail_store\"\n"
    ".text\n"
);

/* Keeps the imports the routine calls through. */
__declspec(dllexport) void fake_keep_imports(void)
{
    CreateWindowExW(0, class_name, empty, 0, 0, 0, 0, 0, NULL, NULL, NULL, NULL);
    DestroyWindow(NULL);
}
