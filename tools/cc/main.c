// On-device BareMetal C99-subset compiler.
// Reads a C source file from BMFS, compiles it, and writes a flat .app file.
#include "compiler.h"
#include "../common/baremetal.h"
#include "../common/bmfs.h"
#include "../common/runtime.h"

#define MAX_SOURCE (256 * 1024)
#define MAX_OUTPUT (1024 * 1024)

static char source[MAX_SOURCE];
static u8 output[MAX_OUTPUT];

static void make_output_name(const char *src, char *dst, u64 cap) {
	if (cap < 5) {
		if (cap)
			dst[0] = 0;
		return;
	}
	u64 len = strlen(src);
	u64 base_len = len;
	// If source ends in ".c", replace the extension with ".app".
	if (len >= 2 && src[len - 2] == '.' && src[len - 1] == 'c')
		base_len = len - 2;
	// Always reserve room for ".app" and the terminating NUL.
	u64 max_base = cap - 5;
	if (base_len > max_base)
		base_len = max_base;
	u64 i;
	for (i = 0; i < base_len; i++)
		dst[i] = src[i];
	dst[base_len] = '.';
	dst[base_len + 1] = 'a';
	dst[base_len + 2] = 'p';
	dst[base_len + 3] = 'p';
	dst[base_len + 4] = 0;
}

int main(void) {
	char srcname[32];
	char outname[32];
	char errbuf[256];

	con_puts("BareMetal C99 compiler\n");
	con_puts("Subset: int/char/long/pointers/arrays/functions/if/while/for/do/return.\n");
	con_puts("Built-ins: b_input, b_output, b_nvs_read, b_nvs_write, b_system,\n");
	con_puts("           puts, putchar, strlen. No preprocessor or structs.\n\n");

	if (bmfs_init() != BMFS_OK) {
		con_puts("BMFS: no valid filesystem found.\n");
		return 1;
	}

	for (;;) {
		con_puts("Source file: ");
		u64 len = con_readline(srcname, sizeof(srcname));
		con_newline();
		if (len == 0)
			return 0;

		bmfs_entry_t entry;
		if (bmfs_stat(srcname, &entry) != BMFS_OK) {
			con_puts("File not found.\n");
			continue;
		}
		if (entry.size > MAX_SOURCE - 1) {
			con_printf("Source file is too large (max %lu bytes).\n",
			           (u64)(MAX_SOURCE - 1));
			continue;
		}
		u64 read_len = 0;
		if (bmfs_read(srcname, source, MAX_SOURCE - 1, &read_len) != BMFS_OK) {
			con_puts("Unable to read source file.\n");
			continue;
		}
		source[read_len] = 0;

		make_output_name(srcname, outname, sizeof(outname));
		con_printf("Output file [%s]: ", outname);
		char input_name[32];
		u64 olen = con_readline(input_name, sizeof(input_name));
		con_newline();
		if (olen > 0) {
			strncpy(outname, input_name, sizeof(outname) - 1);
			outname[sizeof(outname) - 1] = 0;
		}

		u64 out_len = 0;
		con_puts("Compiling...\n");
		int rc = cc_compile(source, read_len, output, sizeof(output),
		                    &out_len, errbuf, sizeof(errbuf));
		if (rc != 0) {
			con_printf("Compile error: %s\n", errbuf);
			continue;
		}
		rc = bmfs_write(outname, output, out_len);
		if (rc != BMFS_OK) {
			con_printf("Failed to write %s (code %ld).\n", outname, (long)(-rc));
			continue;
		}
		con_printf("Wrote %s (%lu bytes). Run it from the monitor with 'load' then 'exec'.\n",
		           outname, out_len);
	}
}
