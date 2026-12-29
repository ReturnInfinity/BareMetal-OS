// BMFS - BareMetal File System operations for BareMetal OS programs.
#include "bmfs.h"

// External routines supplied by runtime.c (or the host libc in tests).
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);

typedef struct __attribute__((packed)) {
	char name[32];
	u64 start_block;
	u64 reserved_blocks;
	u64 size;
	u64 unused;
} bmfs_dirent_t;

#define SECTORS_PER_BLOCK (BMFS_BLOCK_SIZE / BMFS_SECTOR_SIZE)
#define DIR_ENTRY_COUNT   ((int)(BMFS_SECTOR_SIZE / sizeof(bmfs_dirent_t)))
#define HYBRID_OFFSET     32768u

static u8 io_buf[BMFS_SECTOR_SIZE];
static u8 dir_buf[BMFS_SECTOR_SIZE];
static u64 disk_offset = 0;
static u64 disk_drive = 0;
static u32 disk_blocks = BMFS_VOLUME_BLOCKS;
static int initialized = 0;

static int valid_name(const char *name) {
	size_t i;
	if (!name || name[0] == 0 || name[0] == 1)
		return 0;
	for (i = 0; i < 32; i++) {
		if (name[i] == 0)
			return i > 0;
	}
	return 0;
}

static int entry_name_matches(const bmfs_dirent_t *de, const char *name) {
	int i;
	for (i = 0; i < 31; i++) {
		if (de->name[i] != name[i])
			return 0;
		if (name[i] == 0)
			return 1;
	}
	return name[31] == 0;
}

static void copy_name(char *dst, const char *name) {
	int i;
	for (i = 0; i < 31 && name[i]; i++)
		dst[i] = name[i];
	for (; i < 32; i++)
		dst[i] = 0;
}

static int read_directory(void) {
	if (b_nvs_read(dir_buf, disk_offset + 1, 1, disk_drive) != 1)
		return BMFS_ERR_IO;
	return BMFS_OK;
}

static int write_directory(void) {
	if (b_nvs_write(dir_buf, disk_offset + 1, 1, disk_drive) != 1)
		return BMFS_ERR_IO;
	return BMFS_OK;
}

static bmfs_dirent_t *directory_entry(int slot) {
	return (bmfs_dirent_t *)(dir_buf + (u64)slot * sizeof(bmfs_dirent_t));
}

static int find_slot(const char *name) {
	int i;
	for (i = 0; i < DIR_ENTRY_COUNT; i++) {
		bmfs_dirent_t *de = directory_entry(i);
		if (de->name[0] == 0)
			return -1;
		if (de->name[0] == 1)
			continue;
		if (entry_name_matches(de, name))
			return i;
	}
	return -1;
}

static int find_free_slot(void) {
	int i;
	for (i = 0; i < DIR_ENTRY_COUNT; i++) {
		u8 first = (u8)directory_entry(i)->name[0];
		if (first == 0 || first == 1) {
			// Make sure the record is completely empty.
			memset(directory_entry(i), 0, sizeof(bmfs_dirent_t));
			if (first == 0 && i + 1 < DIR_ENTRY_COUNT) {
				// Keep the end-of-directory sentinel at the next slot.
				directory_entry(i + 1)->name[0] = 0;
			}
			return i;
		}
	}
	return -1;
}

// Find 'need' contiguous free 2 MiB blocks in [1, disk_blocks - 1).
// 'skip_slot' is ignored as if it were deleted (used when relocating a file).
static u64 allocate_blocks(int skip_slot, u32 need) {
	struct interval { u64 start; u64 end; } used[BMFS_MAX_FILES];
	int used_count = 0;
	int i, j;

	if (need == 0)
		need = 1;
	if (disk_blocks < 3 || need > disk_blocks - 2)
		return 0;

	for (i = 0; i < DIR_ENTRY_COUNT; i++) {
		bmfs_dirent_t *de = directory_entry(i);
		u64 end;
		if (i == skip_slot)
			continue;
		if (de->name[0] == 0 || de->name[0] == 1)
			continue;
		if (de->reserved_blocks == 0)
			continue;
		end = de->start_block + de->reserved_blocks;
		if (end <= de->start_block)       // overflow / corrupt entry
			continue;
		// Clamp to the block range reserved for data.
		if (de->start_block < 1)
			continue;
		if (end > disk_blocks - 1)
			end = disk_blocks - 1;
		if (end > de->start_block) {
			used[used_count].start = de->start_block;
			used[used_count].end = end;
			used_count++;
		}
	}

	// Insertion sort by start block (small fixed array).
	for (i = 1; i < used_count; i++) {
		struct interval key = used[i];
		j = i - 1;
		while (j >= 0 && used[j].start > key.start) {
			used[j + 1] = used[j];
			j--;
		}
		used[j + 1] = key;
	}

	{
		u64 cursor = 1;
		u64 limit = (u64)disk_blocks - 1; // exclusive: last block is reserved
		for (i = 0; i < used_count; i++) {
			if (used[i].start > cursor) {
				if (used[i].start - cursor >= need)
					return cursor;
			}
			if (used[i].end > cursor)
				cursor = used[i].end;
		}
		if (limit > cursor && limit - cursor >= need)
			return cursor;
	}
	return 0;
}

static int write_data(u64 start_block, const void *data, u64 size) {
	const u8 *src = (const u8 *)data;
	u64 offset = 0;
	u64 start_sector = disk_offset + start_block * SECTORS_PER_BLOCK;
	u64 sector_index = 0;

	while (offset < size) {
		u64 chunk = size - offset;
		if (chunk > BMFS_SECTOR_SIZE)
			chunk = BMFS_SECTOR_SIZE;
		memcpy(io_buf, src + offset, (size_t)chunk);
		if (chunk < BMFS_SECTOR_SIZE)
			memset(io_buf + chunk, 0, (size_t)(BMFS_SECTOR_SIZE - chunk));
		if (b_nvs_write(io_buf, start_sector + sector_index, 1, disk_drive) != 1)
			return BMFS_ERR_IO;
		offset += chunk;
		sector_index++;
	}
	return BMFS_OK;
}

static int read_data(u64 start_block, void *dst, u64 size) {
	u8 *out = (u8 *)dst;
	u64 offset = 0;
	u64 start_sector = disk_offset + start_block * SECTORS_PER_BLOCK;
	u64 sector_index = 0;

	while (offset < size) {
		u64 chunk = size - offset;
		if (chunk > BMFS_SECTOR_SIZE)
			chunk = BMFS_SECTOR_SIZE;
		if (b_nvs_read(io_buf, start_sector + sector_index, 1, disk_drive) != 1)
			return BMFS_ERR_IO;
		memcpy(out + offset, io_buf, (size_t)chunk);
		offset += chunk;
		sector_index++;
	}
	return BMFS_OK;
}

int bmfs_init(void) {
	if (initialized)
		return BMFS_OK;

	disk_drive = 0;
	disk_blocks = BMFS_VOLUME_BLOCKS;
	if (disk_blocks < 3)
		return BMFS_ERR_INVALID;

	// Hybrid disk image used by baremetal.sh: BMFS begins at 128 MiB.
	if (b_nvs_read(io_buf, HYBRID_OFFSET, 1, disk_drive) == 1 &&
	    memcmp(io_buf + 1024, "BMFS", 4) == 0) {
		disk_offset = HYBRID_OFFSET;
	} else if (b_nvs_read(io_buf, 0, 1, disk_drive) == 1 &&
	           memcmp(io_buf + 1024, "BMFS", 4) == 0) {
		disk_offset = 0;
	} else {
		return BMFS_ERR_IO;
	}

	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;

	initialized = 1;
	return BMFS_OK;
}

int bmfs_list(bmfs_entry_t *entries, int max_entries) {
	int i, count = 0;
	if (bmfs_init() != BMFS_OK)
		return BMFS_ERR_IO;
	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;
	for (i = 0; i < DIR_ENTRY_COUNT; i++) {
		bmfs_dirent_t *de = directory_entry(i);
		if (de->name[0] == 0)
			break;
		if (de->name[0] == 1)
			continue;
		if (entries && count < max_entries) {
			bmfs_entry_t *out = &entries[count];
			memcpy(out->name, de->name, 32);
			out->name[32 - 1] = 0;
			out->start_block = de->start_block;
			out->reserved_blocks = de->reserved_blocks;
			out->size = de->size;
		}
		count++;
	}
	if (entries && count > max_entries)
		count = max_entries;
	return count;
}

int bmfs_stat(const char *name, bmfs_entry_t *entry) {
	int slot;
	bmfs_dirent_t *de;
	if (!valid_name(name))
		return BMFS_ERR_INVALID;
	if (bmfs_init() != BMFS_OK)
		return BMFS_ERR_IO;
	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;
	slot = find_slot(name);
	if (slot < 0)
		return BMFS_ERR_NOT_FOUND;
	de = directory_entry(slot);
	if (entry) {
		memcpy(entry->name, de->name, 32);
		entry->name[31] = 0;
		entry->start_block = de->start_block;
		entry->reserved_blocks = de->reserved_blocks;
		entry->size = de->size;
	}
	return BMFS_OK;
}

int bmfs_read(const char *name, void *dst, u64 max_len, u64 *out_len) {
	int slot;
	bmfs_dirent_t de;
	if (!valid_name(name))
		return BMFS_ERR_INVALID;
	if (bmfs_init() != BMFS_OK)
		return BMFS_ERR_IO;
	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;
	slot = find_slot(name);
	if (slot < 0)
		return BMFS_ERR_NOT_FOUND;
	de = *directory_entry(slot); // copy before read_data uses disk buffers
	if (out_len)
		*out_len = de.size;
	if (de.size > max_len)
		return BMFS_ERR_TOO_BIG;
	u64 limit = (u64)disk_blocks - 1;
	if (de.start_block < 1 || de.start_block >= limit ||
	    de.reserved_blocks == 0 || de.reserved_blocks > limit - de.start_block ||
	    de.size > de.reserved_blocks * (u64)BMFS_BLOCK_SIZE)
		return BMFS_ERR_IO;
	return read_data(de.start_block, dst, de.size);
}

int bmfs_write(const char *name, const void *data, u64 size) {
	int slot, status;
	bmfs_dirent_t de;
	u32 need_blocks;
	u64 start_block;

	if (!valid_name(name))
		return BMFS_ERR_INVALID;
	if (size && !data)
		return BMFS_ERR_INVALID;
	if (bmfs_init() != BMFS_OK)
		return BMFS_ERR_IO;
	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;

	u64 data_blocks = (u64)disk_blocks - 2;
	if (disk_blocks < 3 || size > data_blocks * (u64)BMFS_BLOCK_SIZE)
		return BMFS_ERR_TOO_BIG;
	u64 need64 = size / BMFS_BLOCK_SIZE + (size % BMFS_BLOCK_SIZE != 0);
	if (need64 == 0)
		need64 = 1;
	if (need64 > data_blocks || need64 > 0xFFFFFFFFULL)
		return BMFS_ERR_TOO_BIG;
	need_blocks = (u32)need64;

	slot = find_slot(name);
	if (slot >= 0) {
		de = *directory_entry(slot);
		u64 limit = (u64)disk_blocks - 1;
		int extent_ok = de.start_block >= 1 && de.start_block < limit &&
		                de.reserved_blocks >= need_blocks &&
		                de.reserved_blocks <= limit - de.start_block;
		if (extent_ok) {
			start_block = de.start_block;
			need_blocks = (u32)de.reserved_blocks;
		} else {
			// Need a new contiguous extent; treat old entry as free.
			start_block = allocate_blocks(slot, need_blocks);
			if (start_block == 0)
				return BMFS_ERR_NO_SPACE;
		}
	} else {
		slot = find_free_slot();
		if (slot < 0)
			return BMFS_ERR_NO_SPACE;
		start_block = allocate_blocks(-1, need_blocks);
		if (start_block == 0)
			return BMFS_ERR_NO_SPACE;
	}

	status = write_data(start_block, data, size);
	if (status != BMFS_OK)
		return status;

	de.name[0] = 0;
	copy_name(de.name, name);
	de.start_block = start_block;
	de.reserved_blocks = need_blocks;
	de.size = size;
	de.unused = 0;
	*directory_entry(slot) = de;
	if (slot + 1 < DIR_ENTRY_COUNT && directory_entry(slot + 1)->name[0] == 0) {
		// Sentinel already zero; ensure it stays zero.
		directory_entry(slot + 1)->name[0] = 0;
	}
	return write_directory();
}

int bmfs_delete(const char *name) {
	int slot;
	if (!valid_name(name))
		return BMFS_ERR_INVALID;
	if (bmfs_init() != BMFS_OK)
		return BMFS_ERR_IO;
	if (read_directory() != BMFS_OK)
		return BMFS_ERR_IO;
	slot = find_slot(name);
	if (slot < 0)
		return BMFS_ERR_NOT_FOUND;
	directory_entry(slot)->name[0] = 1;
	return write_directory();
}
