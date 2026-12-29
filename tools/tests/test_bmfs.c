// Host-side test for tools/common/bmfs.c.
// Build: gcc -I common tests/test_bmfs.c common/bmfs.c -o /tmp/test_bmfs
// Run:   /tmp/test_bmfs /tmp/bmfs-test.img
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../common/bmfs.h"

static FILE *disk_file;

u64 b_nvs_read(void *mem, u64 start, u64 num, u64 drivenum) {
	(void)drivenum;
	if (fseeko(disk_file, (off_t)start * BMFS_SECTOR_SIZE, SEEK_SET) != 0)
		return 0;
	for (u64 i = 0; i < num; i++) {
		if (fread((u8 *)mem + i * BMFS_SECTOR_SIZE, 1, BMFS_SECTOR_SIZE, disk_file) != BMFS_SECTOR_SIZE)
			return i;
	}
	return num;
}

u64 b_nvs_write(void *mem, u64 start, u64 num, u64 drivenum) {
	(void)drivenum;
	if (fseeko(disk_file, (off_t)start * BMFS_SECTOR_SIZE, SEEK_SET) != 0)
		return 0;
	for (u64 i = 0; i < num; i++) {
		if (fwrite((u8 *)mem + i * BMFS_SECTOR_SIZE, 1, BMFS_SECTOR_SIZE, disk_file) != BMFS_SECTOR_SIZE)
			return i;
	}
	fflush(disk_file);
	return num;
}

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } else { printf("ok: %s\n", msg); } } while (0)

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s disk.img\n", argv[0]);
		return 2;
	}
	disk_file = fopen(argv[1], "r+b");
	if (!disk_file) {
		perror("fopen");
		return 2;
	}

	CHECK(bmfs_init() == BMFS_OK, "bmfs_init detects BMFS volume");

	bmfs_entry_t entries[BMFS_MAX_FILES];
	int count = bmfs_list(entries, BMFS_MAX_FILES);
	CHECK(count >= 0, "bmfs_list returns non-negative count");
	printf("initial files: %d\n", count);

	// Small file write/read.
	const char *msg = "Hello from BMFS library!\n";
	CHECK(bmfs_write("bmfs_test.txt", msg, strlen(msg)) == BMFS_OK, "write small file");
	bmfs_entry_t e;
	CHECK(bmfs_stat("bmfs_test.txt", &e) == BMFS_OK, "stat small file");
	CHECK(e.size == strlen(msg), "small file size matches");
	char buf[4096];
	u64 out_len = 0;
	CHECK(bmfs_read("bmfs_test.txt", buf, sizeof(buf), &out_len) == BMFS_OK, "read small file");
	CHECK(out_len == strlen(msg) && memcmp(buf, msg, out_len) == 0, "small file contents match");

	// Overwrite with a larger file that still fits one block (10 KiB + odd size).
	u64 big = 10000 + 77;
	u8 *data = malloc(big);
	for (u64 i = 0; i < big; i++)
		data[i] = (u8)(i * 31 + 7);
	CHECK(bmfs_write("bmfs_test.txt", data, big) == BMFS_OK, "overwrite with larger file");
	CHECK(bmfs_stat("bmfs_test.txt", &e) == BMFS_OK && e.size == big, "updated size matches");
	u8 *rdata = malloc(big);
	out_len = 0;
	CHECK(bmfs_read("bmfs_test.txt", rdata, big, &out_len) == BMFS_OK, "read larger file");
	CHECK(out_len == big && memcmp(rdata, data, big) == 0, "larger file contents match");
	CHECK(bmfs_read("bmfs_test.txt", rdata, 10, &out_len) == BMFS_ERR_TOO_BIG && out_len == big,
	      "read too small buffer reports TOO_BIG and full size");

	// Overwrite with a smaller file.
	const char *small = "shrink";
	CHECK(bmfs_write("bmfs_test.txt", small, strlen(small)) == BMFS_OK, "overwrite with smaller file");
	CHECK(bmfs_stat("bmfs_test.txt", &e) == BMFS_OK && e.size == strlen(small), "shrunk size matches");
	CHECK(bmfs_read("bmfs_test.txt", buf, sizeof(buf), &out_len) == BMFS_OK &&
	      out_len == strlen(small) && memcmp(buf, small, out_len) == 0, "shrunk contents match");

	// A file bigger than one 2 MiB block (tests multi-block allocation).
	u64 multi_size = BMFS_BLOCK_SIZE + 12345;
	u8 *multi = malloc(multi_size);
	for (u64 i = 0; i < multi_size; i++)
		multi[i] = (u8)(i ^ (i >> 8));
	CHECK(bmfs_write("bmfs_big.bin", multi, multi_size) == BMFS_OK, "write multi-block file");
	CHECK(bmfs_stat("bmfs_big.bin", &e) == BMFS_OK && e.size == multi_size &&
	      e.reserved_blocks >= 2, "multi-block stat");
	u8 *rmulti = malloc(multi_size);
	CHECK(bmfs_read("bmfs_big.bin", rmulti, multi_size, &out_len) == BMFS_OK &&
	      out_len == multi_size && memcmp(rmulti, multi, multi_size) == 0,
	      "multi-block contents match");

	// Delete and recreate.
	CHECK(bmfs_delete("bmfs_test.txt") == BMFS_OK, "delete file");
	CHECK(bmfs_stat("bmfs_test.txt", &e) == BMFS_ERR_NOT_FOUND, "deleted file not found");
	CHECK(bmfs_write("bmfs_test.txt", msg, strlen(msg)) == BMFS_OK, "recreate after delete");
	CHECK(bmfs_read("bmfs_test.txt", buf, sizeof(buf), &out_len) == BMFS_OK &&
	      out_len == strlen(msg) && memcmp(buf, msg, out_len) == 0, "recreated contents match");

	// Oversized sizes must be rejected before narrowing the block count.
	CHECK(bmfs_write("too_big.bin", msg, 1ULL << 53) == BMFS_ERR_TOO_BIG,
	      "reject size that would overflow block count");
	CHECK(bmfs_write("too_big.bin", msg, (u64)BMFS_BLOCK_SIZE * (BMFS_VOLUME_BLOCKS - 1)) == BMFS_ERR_TOO_BIG,
	      "reject size larger than volume data capacity");

	// Invalid names and missing files.
	CHECK(bmfs_write("", msg, 1) == BMFS_ERR_INVALID, "reject empty name");
	CHECK(bmfs_write("12345678901234567890123456789012", msg, 1) == BMFS_ERR_INVALID, "reject >31 char name");
	CHECK(bmfs_read("no_such_file.xyz", buf, sizeof(buf), &out_len) == BMFS_ERR_NOT_FOUND, "missing file");

	free(data);
	free(rdata);
	free(multi);
	free(rmulti);
	fclose(disk_file);
	printf(fails ? "FAILED (%d)\n" : "ALL PASSED\n", fails);
	return fails ? 1 : 0;
}
