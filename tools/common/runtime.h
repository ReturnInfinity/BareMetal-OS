// Minimal freestanding C runtime support for BareMetal OS tools.
#ifndef RUNTIME_H
#define RUNTIME_H

#include "baremetal.h"

// Memory/string helpers (also provided by the host libc in host tests).
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t n);
char *strcat(char *dst, const char *src);
char *strchr(const char *s, int c);

// Console output.
void con_write(const char *s, u64 n);
void con_putc(char c);
void con_puts(const char *s);
void con_newline(void);
void con_clear(void);
void con_print_u64(u64 value);
void con_print_i64(long value);
void con_print_hex(u64 value);
void con_printf(const char *fmt, ...);

// Line/keyboard input. Returned key codes match BareMetal's b_input().
u8 con_getkey(void);
u64 con_readline(char *buf, u64 max_len);

#endif
