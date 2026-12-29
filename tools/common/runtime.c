// Minimal freestanding C runtime support for BareMetal OS tools.
#include "runtime.h"
#include <stdarg.h>

void *memcpy(void *dst, const void *src, size_t n) {
	u8 *d = (u8 *)dst;
	const u8 *s = (const u8 *)src;
	while (n--)
		*d++ = *s++;
	return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
	u8 *d = (u8 *)dst;
	const u8 *s = (const u8 *)src;
	if (d == s)
		return dst;
	if (d < s) {
		while (n--)
			*d++ = *s++;
	} else {
		d += n;
		s += n;
		while (n--)
			*--d = *--s;
	}
	return dst;
}

void *memset(void *dst, int c, size_t n) {
	u8 *d = (u8 *)dst;
	while (n--)
		*d++ = (u8)c;
	return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
	const u8 *pa = (const u8 *)a;
	const u8 *pb = (const u8 *)b;
	while (n--) {
		if (*pa != *pb)
			return (int)*pa - (int)*pb;
		pa++;
		pb++;
	}
	return 0;
}

size_t strlen(const char *s) {
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

int strcmp(const char *a, const char *b) {
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (int)(u8)*a - (int)(u8)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
	while (n && *a && *a == *b) {
		a++;
		b++;
		n--;
	}
	if (n == 0)
		return 0;
	return (int)(u8)*a - (int)(u8)*b;
}

char *strcpy(char *dst, const char *src) {
	char *r = dst;
	while ((*dst++ = *src++))
		;
	return r;
}

char *strncpy(char *dst, const char *src, size_t n) {
	size_t i;
	for (i = 0; i < n && src[i]; i++)
		dst[i] = src[i];
	for (; i < n; i++)
		dst[i] = 0;
	return dst;
}

char *strcat(char *dst, const char *src) {
	char *r = dst;
	while (*dst)
		dst++;
	while ((*dst++ = *src++))
		;
	return r;
}

char *strchr(const char *s, int c) {
	while (*s) {
		if (*s == (char)c)
			return (char *)s;
		s++;
	}
	return (c == 0) ? (char *)s : 0;
}

void con_write(const char *s, u64 n) {
	b_output(s, n);
}

void con_putc(char c) {
	b_output(&c, 1);
}

void con_puts(const char *s) {
	con_write(s, (u64)strlen(s));
}

void con_newline(void) {
	con_putc('\n');
}

void con_clear(void) {
	con_putc(0x01);
}

static void con_print_unsigned(u64 value, unsigned base, int hex_upper) {
	char buf[32];
	const char *digits = hex_upper ? "0123456789ABCDEF" : "0123456789abcdef";
	int i = 0;
	if (value == 0) {
		con_putc('0');
		return;
	}
	while (value) {
		buf[i++] = digits[value % base];
		value /= base;
	}
	while (i--)
		con_putc(buf[i]);
}

void con_print_u64(u64 value) {
	con_print_unsigned(value, 10, 0);
}

void con_print_i64(long value) {
	if (value < 0) {
		con_putc('-');
		con_print_unsigned((u64)(-(value + 1)) + 1, 10, 0);
	} else {
		con_print_unsigned((u64)value, 10, 0);
	}
}

void con_print_hex(u64 value) {
	con_puts("0x");
	con_print_unsigned(value, 16, 0);
}

void con_printf(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	while (*fmt) {
		if (*fmt != '%') {
			con_putc(*fmt++);
			continue;
		}
		fmt++;
		if (*fmt == '%') {
			con_putc('%');
			fmt++;
			continue;
		}
		int long_count = 0;
		while (*fmt == 'l') {
			long_count++;
			fmt++;
		}
		if (*fmt == 'z') {
			long_count = 1;
			fmt++;
		}
		switch (*fmt) {
		case 's': {
			const char *s = va_arg(ap, const char *);
			con_puts(s ? s : "(null)");
			break;
		}
		case 'c':
			con_putc((char)va_arg(ap, int));
			break;
		case 'd': {
			long v = long_count ? va_arg(ap, long) : (long)va_arg(ap, int);
			con_print_i64(v);
			break;
		}
		case 'u': {
			u64 v = long_count ? va_arg(ap, u64) : (u64)va_arg(ap, unsigned int);
			con_print_unsigned(v, 10, 0);
			break;
		}
		case 'x': {
			u64 v = long_count ? va_arg(ap, u64) : (u64)va_arg(ap, unsigned int);
			con_print_unsigned(v, 16, 0);
			break;
		}
		case 'X': {
			u64 v = long_count ? va_arg(ap, u64) : (u64)va_arg(ap, unsigned int);
			con_print_unsigned(v, 16, 1);
			break;
		}
		case 'p': {
			u64 v = (u64)va_arg(ap, void *);
			con_puts("0x");
			con_print_unsigned(v, 16, 0);
			break;
		}
		default:
			if (*fmt)
				con_putc(*fmt);
			break;
		}
		if (*fmt)
			fmt++;
	}
	va_end(ap);
}

u8 con_getkey(void) {
	return b_input();
}

u64 con_readline(char *buf, u64 max_len) {
	u64 len = 0;
	if (max_len == 0)
		return 0;
	for (;;) {
		u8 key = con_getkey();
		if (key == 0)
			continue;
		if (key == 0x1C || key == '\n' || key == '\r') {
			buf[len] = 0;
			return len;
		}
		if (key == 0x0E || key == 0x08 || key == 0x7F) {
			if (len > 0) {
				len--;
				buf[len] = 0;
				con_putc(0x03); // move cursor left
				con_putc(' ');
				con_putc(0x03);
			}
			continue;
		}
		if (key >= 32 && key <= 126 && len + 1 < max_len) {
			buf[len++] = (char)key;
			con_putc((char)key);
		}
	}
}
