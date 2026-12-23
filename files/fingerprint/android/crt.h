/* SPDX-License-Identifier: GPL-2.0-or-later */
__attribute__((noreturn)) void __libc_init(void *, void (*)(void), int (*)(int, char **, char **), void *);
static void *arr[] = { 0 }; struct { void **a, **b, **c; } sd = { arr, arr, arr };
__attribute__((used)) void start_c(void *sp) { __libc_init(sp, 0, (void *)main, &sd); }
__asm__(".globl _start\n_start:\n mov x0, sp\n mov x29, #0\n mov x30, #0\n b start_c\n");
