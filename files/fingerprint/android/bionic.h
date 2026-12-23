/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Minimal declarations for building against the phone's own Android libc */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>
int printf(const char *, ...); int dprintf(int, const char *, ...); int vsnprintf(char *, size_t, const char *, va_list); int snprintf(char *, size_t, const char *, ...);
void *dlopen(const char *, int); void *dlsym(void *, const char *); char *dlerror(void);
int strcmp(const char *, const char *); int strncmp(const char *, const char *, size_t); size_t strlen(const char *); char *strcpy(char *, const char *); void *memset(void *, int, size_t); void *memcpy(void *, const void *, size_t);
unsigned sleep(unsigned); int usleep(unsigned); void exit(int) __attribute__((noreturn)); int atoi(const char *); unsigned long strtoul(const char *, char **, int);
int open(const char *, int, ...); int close(int); long read(int, void *, size_t); long write(int, const void *, size_t); int ioctl(int, int, ...);
char *getenv(const char *); int *__errno(void); void *calloc(size_t, size_t); void free(void *);
