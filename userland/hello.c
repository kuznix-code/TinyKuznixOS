#include "ulib.h"
int main(void) { char u[390]; sc1(63, u); puts_("Hello from a Linux-ABI program on "); puts_(u + 195); puts_("!\n"); return 0; }
__attribute__((naked, noreturn)) void _start(void) { __asm__ volatile("andq $-16,%rsp\n call main\n movl %eax,%edi\n movl $231,%eax\n syscall\n"); }
