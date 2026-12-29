// Host-side test/driver for the on-device C compiler.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cc/compiler.h"

int main(int argc, char **argv) {
	if (argc < 3) {
		fprintf(stderr, "usage: %s source.c output.app\n", argv[0]);
		return 2;
	}
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror("open source"); return 2; }
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *src = malloc((size_t)len + 1);
	if (fread(src, 1, (size_t)len, f) != (size_t)len) { perror("read"); return 2; }
	fclose(f);
	src[len] = 0;
	u8 *out = malloc(2 * 1024 * 1024);
	char err[256];
	u64 out_len = 0;
	int rc = cc_compile(src, (u64)len, out, 2 * 1024 * 1024, &out_len, err, sizeof(err));
	if (rc != 0) {
		fprintf(stderr, "compile error: %s\n", err);
		free(src); free(out);
		return 1;
	}
	FILE *o = fopen(argv[2], "wb");
	if (!o) { perror("open output"); free(src); free(out); return 2; }
	size_t written = fwrite(out, 1, (size_t)out_len, o);
	int close_rc = fclose(o);
	if (written != (size_t)out_len || close_rc != 0) {
		fprintf(stderr, "failed to write %s\n", argv[2]);
		free(src); free(out);
		return 2;
	}
	printf("wrote %s (%llu bytes)\n", argv[2], (unsigned long long)out_len);
	free(src); free(out);
	return 0;
}
