// BMFS - BareMetal File System operations for BareMetal OS programs.
//
// The on-disk format is the standard BMFS v1 layout:
//   block 0: boot area (4096 bytes), directory at byte offset 4096
//   blocks 1 .. n-2: contiguous file data (2 MiB per block)
//   block n-1: reserved copy of block 0
//
// On the standard hybrid BareMetal-OS disk image the BMFS volume starts at
// byte offset 128 MiB (sector 32768 at 4 KiB per sector). A plain BMFS disk
// starts at sector 0. Both are detected automatically.
#ifndef BMFS_H
#define BMFS_H

#include "baremetal.h"

#define BMFS_OK            0
#define BMFS_ERR_NOT_FOUND -1
#define BMFS_ERR_NO_SPACE  -2
#define BMFS_ERR_TOO_BIG   -3
#define BMFS_ERR_IO        -4
#define BMFS_ERR_INVALID   -5
#define BMFS_ERR_EXISTS    -6

#define BMFS_MAX_NAME      31
#define BMFS_MAX_FILES     64
#define BMFS_BLOCK_SIZE    (2u * 1024u * 1024u)
#define BMFS_SECTOR_SIZE   4096u
// Number of 2 MiB blocks in the BMFS volume (block 0 is metadata and the
// last block is reserved, so usable data blocks are 1 .. BMFS_VOLUME_BLOCKS-2).
// The build system sets this from BMFS_SIZE; override with -DBMFS_VOLUME_BLOCKS=N.
#ifndef BMFS_VOLUME_BLOCKS
#define BMFS_VOLUME_BLOCKS 64u   // default disk size: 128 MiB
#endif
#define BMFS_MAX_BLOCKS    BMFS_VOLUME_BLOCKS

typedef struct {
	char name[32];
	u64 start_block;
	u64 reserved_blocks;
	u64 size;
} bmfs_entry_t;

// Initialise/detect the BMFS volume. Safe to call more than once.
int bmfs_init(void);

// List files. Returns the number of entries copied (0..max_entries).
int bmfs_list(bmfs_entry_t *entries, int max_entries);

// Look up a file by name.
int bmfs_stat(const char *name, bmfs_entry_t *entry);

// Read a whole file into dst. If the file is larger than max_len, returns
// BMFS_ERR_TOO_BIG and sets *out_len to the full file size (if out_len != 0).
int bmfs_read(const char *name, void *dst, u64 max_len, u64 *out_len);

// Create or replace a file. The file is allocated in 2 MiB contiguous blocks.
int bmfs_write(const char *name, const void *data, u64 size);

// Delete a file.
int bmfs_delete(const char *name);

#endif
