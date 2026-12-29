// tour.c -- BareMetal on-device C compiler capability tour.
//
// Compile this with cc.app (source "tour.c", output "tour.app"), then run it
// from the monitor with load/exec. It is interactive: it reads your name, a
// number, and a file name from the keyboard, then prints results and creates
// the file on BMFS.
//
// This single file is written for the compiler's C99 subset:
//   - no #include or preprocessor (lines starting with # are ignored)
//   - no structs, unions, enums, typedefs, variadics, or array initializers
//   - types: void, char, int, long, signed/unsigned, pointers, 1-D arrays
//   - functions, recursion, locals/globals, pointers, if/else, while, do,
//     for, break, continue, return, ?:, casts, sizeof, all usual operators
//
// Built-in functions already in scope (no headers):
//   puts, putchar, strlen
//   b_input, b_output
//   b_nvs_read, b_nvs_write
//   b_net_tx, b_net_rx
//   b_system
//
// BMFS file helpers are included below, built only from b_nvs_read/write, to
// show open/read/write/list/delete operations from a compiled app.

// ---------------------------------------------------------------------------
// Global state (uninitialised globals live in BSS and start at zero)
// ---------------------------------------------------------------------------
int g_multiplier = 3;
char *g_title = "BareMetal on-device C compiler tour";
char g_letter = 'A';
int g_squares[8];

unsigned char line_buf[160];
unsigned char name_buf[160];
unsigned char file_buf[4096];
unsigned char read_buf[4096];
unsigned char fs_dir[4096];
unsigned char fs_io[4096];

unsigned long fs_offset = 0;
// Number of 2 MiB blocks in the BMFS volume. Set to match BMFS_SIZE / 2
// (the default 128 MiB image has 64 blocks).
unsigned long fs_total_blocks = 64;
int fs_ready = 0;

// ---------------------------------------------------------------------------
// Output helpers: b_output writes exact bytes; puts() adds a newline
// ---------------------------------------------------------------------------
void print_str(const char *s) {
    b_output(s, strlen(s));
}

void print_char(int c) {
    putchar(c);
}

void print_unsigned(unsigned long v) {
    char buf[32];
    int n = 0;
    if (v == 0) {
        putchar('0');
        return;
    }
    while (v > 0) {
        buf[n] = '0' + (int)(v % 10);
        n++;
        v = v / 10;
    }
    while (n > 0) {
        n--;
        putchar(buf[n]);
    }
}

void print_signed(long v) {
    if (v < 0) {
        putchar('-');
        print_unsigned((unsigned long)(-v));
    } else {
        print_unsigned((unsigned long)v);
    }
}

void print_hex(unsigned long v) {
    const char *digits = "0123456789ABCDEF";
    print_str("0x");
    if (v == 0) {
        putchar('0');
        return;
    }
    int started = 0;
    int shift = 60;
    while (shift >= 0) {
        unsigned long nibble = (v >> shift) & 15;
        if (nibble != 0 || started || shift == 0) {
            putchar(digits[(int)nibble]);
            started = 1;
        }
        shift -= 4;
    }
}

// ---------------------------------------------------------------------------
// Input helper using b_input(): returns the line length, NUL-terminates buf
// ---------------------------------------------------------------------------
int read_line(unsigned char *buf, int max_len) {
    int len = 0;
    for (;;) {
        int key = (int)b_input();
        if (key == 0)
            continue; // no key yet
        if (key == '\r' || key == '\n' || key == 0x1C) {
            putchar('\n');
            break;
        }
        if (key == 8 || key == 127 || key == 0x0E) {
            if (len > 0) {
                len--;
                // 0x03 is the kernel "move cursor left" byte; serial maps it
                // to backspace, giving simple terminal line editing.
                b_output("\x03 \x03", 3);
            }
            continue;
        }
        if (key >= 32 && key <= 126 && len < max_len - 1) {
            buf[len] = (unsigned char)key;
            len++;
            putchar(key);
        }
    }
    buf[len] = 0;
    return len;
}

long parse_number(const char *s) {
    int i = 0;
    int sign = 1;
    long value = 0;
    while (s[i] == ' ' || s[i] == '\t')
        i++;
    if (s[i] == '-') {
        sign = -1;
        i++;
    } else if (s[i] == '+') {
        i++;
    }
    while (s[i] >= '0' && s[i] <= '9') {
        value = value * 10 + (s[i] - '0');
        i++;
    }
    return value * sign;
}

// ---------------------------------------------------------------------------
// Language-feature helpers
// ---------------------------------------------------------------------------
long factorial(int n) {
    if (n <= 1)
        return 1;
    return (long)n * factorial(n - 1);
}

long fib(int n) {
    if (n < 2)
        return n;
    return fib(n - 1) + fib(n - 2);
}

void uppercase_copy(const unsigned char *src, unsigned char *dst) {
    int i = 0;
    while (src[i] != 0) {
        unsigned char c = src[i];
        if (c >= 'a' && c <= 'z')
            dst[i] = c - 32;
        else
            dst[i] = c;
        i++;
    }
    dst[i] = 0;
}

void reverse_in_place(unsigned char *s, int len) {
    unsigned char *left = s;
    unsigned char *right = s + len - 1;
    while (left < right) {
        unsigned char t = *left;
        *left = *right;
        *right = t;
        left++;
        right--;
    }
}

// ---------------------------------------------------------------------------
// Minimal BMFS helpers (BMFS v1) using only b_nvs_read()/b_nvs_write()
//
// Layout: sector 0 is the boot area; sector 1 is the directory (64 entries
// of 64 bytes each: 32-byte name, then u64 start_block, reserved_blocks,
// size). Data blocks are 2 MiB (512 sectors); the last block is reserved.
// Hybrid BareMetal disk images place BMFS at sector offset 32768 (128 MiB);
// standalone images place it at sector 0. Both are detected here.
// ---------------------------------------------------------------------------
unsigned long disk_get64(int off) {
    unsigned long v = 0;
    int i = 7;
    while (i >= 0) {
        v = (v << 8) | fs_dir[off + i];
        i--;
    }
    return v;
}

void disk_put64(int off, unsigned long v) {
    int i = 0;
    while (i < 8) {
        fs_dir[off + i] = (unsigned char)(v & 255);
        v = v >> 8;
        i++;
    }
}

int fs_init(void) {
    if (fs_ready)
        return 1;
    fs_offset = 32768;
    if (b_nvs_read(fs_io, 32768, 1, 0) != 1 ||
        fs_io[1024] != 'B' || fs_io[1025] != 'M' ||
        fs_io[1026] != 'F' || fs_io[1027] != 'S') {
        fs_offset = 0;
        if (b_nvs_read(fs_io, 0, 1, 0) != 1 ||
            fs_io[1024] != 'B' || fs_io[1025] != 'M' ||
            fs_io[1026] != 'F' || fs_io[1027] != 'S') {
            return 0;
        }
    }
    if (b_nvs_read(fs_dir, fs_offset + 1, 1, 0) != 1)
        return 0;
    fs_ready = 1;
    return 1;
}

int fs_name_match(int entry_base, const char *name) {
    int i = 0;
    while (i < 31) {
        unsigned char a = fs_dir[entry_base + i];
        unsigned char b = (unsigned char)name[i];
        if (a != b)
            return 0;
        if (b == 0)
            return 1;
        i++;
    }
    return name[31] == 0;
}

int fs_find_slot(const char *name) {
    int i = 0;
    while (i < 64) {
        int base = i * 64;
        unsigned char first = fs_dir[base];
        if (first == 0)
            return -1;
        if (first != 1 && fs_name_match(base, name))
            return i;
        i++;
    }
    return -1;
}

int fs_free_slot(void) {
    int i = 0;
    while (i < 64) {
        unsigned char first = fs_dir[i * 64];
        if (first == 0 || first == 1)
            return i;
        i++;
    }
    return -1;
}

int fs_block_used(int block, int skip_slot) {
    int i = 0;
    while (i < 64) {
        int base = i * 64;
        unsigned char first = fs_dir[base];
        if (first == 0)
            return 0;
        if (first != 1 && i != skip_slot) {
            unsigned long start = disk_get64(base + 32);
            unsigned long count = disk_get64(base + 40);
            if ((unsigned long)block >= start &&
                (unsigned long)block < start + count)
                return 1;
        }
        i++;
    }
    return 0;
}

int fs_find_free_blocks(int need, int skip_slot) {
    int start = 1;
    // Block 0 is the superblock/directory and the last block is reserved,
    // so a valid extent [start, start + need) must end before fs_total_blocks.
    while ((unsigned long)(start + need) < fs_total_blocks) {
        int ok = 1;
        int j = 0;
        while (j < need) {
            if (fs_block_used(start + j, skip_slot)) {
                ok = 0;
                break;
            }
            j++;
        }
        if (ok)
            return start;
        start++;
    }
    return 0;
}

// Create or replace a file. Returns 0 on success, negative on error.
int fs_write_file(const char *name, const unsigned char *data,
                  unsigned long size) {
    if (!fs_init())
        return -1;
    int name_len = (int)strlen(name);
    if (name_len < 1 || name_len > 31)
        return -2;

    int slot = fs_find_slot(name);
    unsigned long blocks = (size + 2097151) / 2097152;
    if (blocks == 0)
        blocks = 1;
    if (fs_total_blocks < 3 || blocks > fs_total_blocks - 2)
        return -3;

    unsigned long start = 0;
    if (slot >= 0) {
        unsigned long old_blocks = disk_get64(slot * 64 + 40);
        if (old_blocks >= blocks)
            start = disk_get64(slot * 64 + 32);
    }
    if (start == 0) {
        start = (unsigned long)fs_find_free_blocks((int)blocks, slot);
        if (start == 0)
            return -4;
    }

    unsigned long written = 0;
    unsigned long sector_index = 0;
    while (written < size) {
        unsigned long chunk = size - written;
        if (chunk > 4096)
            chunk = 4096;
        int i = 0;
        while (i < 4096) {
            fs_io[i] = 0;
            i++;
        }
        i = 0;
        while ((unsigned long)i < chunk) {
            fs_io[i] = data[written + (unsigned long)i];
            i++;
        }
        unsigned long sector = fs_offset + start * 512 + sector_index;
        if (b_nvs_write(fs_io, sector, 1, 0) != 1)
            return -5;
        written += chunk;
        sector_index++;
    }

    if (slot < 0)
        slot = fs_free_slot();
    if (slot < 0)
        return -4;
    int base = slot * 64;
    int j = 0;
    while (j < 64) {
        fs_dir[base + j] = 0;
        j++;
    }
    j = 0;
    while (j < name_len) {
        fs_dir[base + j] = (unsigned char)name[j];
        j++;
    }
    disk_put64(base + 32, start);
    disk_put64(base + 40, blocks);
    disk_put64(base + 48, size);
    if (b_nvs_write(fs_dir, fs_offset + 1, 1, 0) != 1)
        return -5;
    return 0;
}

// Read a whole file into dst. Returns byte size, or negative on error.
long fs_read_file(const char *name, unsigned char *dst, unsigned long max_len) {
    if (!fs_init())
        return -1;
    int slot = fs_find_slot(name);
    if (slot < 0)
        return -2;
    unsigned long start = disk_get64(slot * 64 + 32);
    unsigned long size = disk_get64(slot * 64 + 48);
    if (size > max_len)
        return -3;

    unsigned long offset = 0;
    unsigned long sector_index = 0;
    while (offset < size) {
        unsigned long sector = fs_offset + start * 512 + sector_index;
        if (b_nvs_read(fs_io, sector, 1, 0) != 1)
            return -4;
        unsigned long chunk = size - offset;
        if (chunk > 4096)
            chunk = 4096;
        unsigned long i = 0;
        while (i < chunk) {
            dst[offset + i] = fs_io[i];
            i++;
        }
        offset += chunk;
        sector_index++;
    }
    if (size < max_len)
        dst[size] = 0;
    return (long)size;
}

// Delete marks an entry with a 0x01 tombstone, as required by the BMFS spec.
// Note: the stock BareMetal monitor's `dir` command does not skip 0x01
// entries and sends that byte to the screen, which clears the display and
// leaves a truncated file name. The tour does not call this function; use the
// host `bmfs list` utility to see files after a tombstone.
int fs_delete_file(const char *name) {
    if (!fs_init())
        return -1;
    int slot = fs_find_slot(name);
    if (slot < 0)
        return -2;
    fs_dir[slot * 64] = 1; // tombstone
    if (b_nvs_write(fs_dir, fs_offset + 1, 1, 0) != 1)
        return -3;
    return 0;
}

int fs_list_files(void) {
    if (!fs_init()) {
        puts("  (no BMFS volume found)");
        return -1;
    }
    int count = 0;
    int i = 0;
    while (i < 64) {
        int base = i * 64;
        unsigned char first = fs_dir[base];
        if (first == 0)
            break;
        if (first != 1) {
            print_str("  ");
            int j = 0;
            while (j < 31 && fs_dir[base + j] != 0) {
                putchar(fs_dir[base + j]);
                j++;
            }
            print_str("  ");
            print_unsigned(disk_get64(base + 48));
            print_str(" bytes\n");
            count++;
        }
        i++;
    }
    return count;
}

// Append a string to a byte buffer; returns the new position.
int append_str(unsigned char *dst, int pos, const char *s) {
    int i = 0;
    while (s[i] != 0) {
        dst[pos] = (unsigned char)s[i];
        pos++;
        i++;
    }
    return pos;
}

int append_num(unsigned char *dst, int pos, long value) {
    char tmp[32];
    int n = 0;
    if (value < 0) {
        dst[pos] = '-';
        pos++;
        value = -value;
    }
    if (value == 0) {
        tmp[n] = '0';
        n++;
    }
    while (value > 0) {
        tmp[n] = '0' + (int)(value % 10);
        n++;
        value = value / 10;
    }
    while (n > 0) {
        n--;
        dst[pos] = (unsigned char)tmp[n];
        pos++;
    }
    return pos;
}

// ---------------------------------------------------------------------------
// Main demo
// ---------------------------------------------------------------------------
int main(void) {
    puts("==============================================");
    puts(g_title);
    puts("==============================================");

    // [1] Output styles
    puts("[1] Printing strings and characters");
    puts("puts() writes a string and a newline.");
    print_str("b_output() writes exact bytes with a length.\n");
    print_str("putchar() writes single characters: ");
    putchar('O');
    putchar('K');
    putchar('!');
    putchar('\n');
    print_str("g_title comes from a global pointer: ");
    puts(g_title);

    // [2] Types, arrays, pointers, functions, control flow, operators
    puts("\n[2] Values, arrays, pointers, functions, loops");
    int i = 0;
    int sum = 0;
    while (i < 8) {
        g_squares[i] = i * i;
        sum += g_squares[i];
        i++;
    }
    print_str("squares[0..7]:");
    i = 0;
    while (i < 8) {
        putchar(' ');
        print_unsigned((unsigned long)g_squares[i]);
        i++;
    }
    putchar('\n');
    print_str("sum of squares = ");
    print_unsigned((unsigned long)sum);
    print_str("; 6! = ");
    print_unsigned((unsigned long)factorial(6));
    print_str("; fib(10) = ");
    print_unsigned((unsigned long)fib(10));
    putchar('\n');

    int *ptr = &g_squares[3];
    print_str("pointer to g_squares[3] = ");
    print_unsigned((unsigned long)*ptr);
    print_str("; shifted value = ");
    print_unsigned((unsigned long)*(ptr + 2));
    putchar('\n');

    unsigned int bits = 0x5A;
    print_str("0x5A & 0x0F = ");
    print_unsigned((unsigned long)(bits & 0x0F));
    print_str("; 0x5A << 2 = ");
    print_hex((unsigned long)(bits << 2));
    print_str("; signed -7 / 3 = ");
    print_signed(-7 / 3);
    print_str("; -7 % 3 = ");
    print_signed(-7 % 3);
    putchar('\n');
    print_str("ternary/short-circuit: ");
    print_unsigned((unsigned long)((3 > 2 && 0 || 4) ? 111 : 222));
    print_str("; sizeof(long) = ");
    print_unsigned(sizeof(long));
    print_str("; sizeof(g_squares) = ");
    print_unsigned(sizeof(g_squares));
    putchar('\n');

    print_str("do/while + continue/break: ");
    int k = 0;
    do {
        k++;
        if (k == 2)
            continue;
        if (k == 5)
            break;
        print_unsigned((unsigned long)k);
        putchar(' ');
    } while (k < 9);
    putchar('\n');

    // [3] Keyboard input
    puts("\n[3] Keyboard input with b_input()");
    print_str("Enter a line of text: ");
    int line_len = read_line(line_buf, 160);
    print_str("You entered ");
    print_unsigned((unsigned long)line_len);
    print_str(" characters: ");
    puts((const char *)line_buf);

    uppercase_copy(line_buf, name_buf);
    print_str("Uppercase copy: ");
    puts((const char *)name_buf);
    reverse_in_place(name_buf, (int)strlen((const char *)name_buf));
    print_str("Reversed copy: ");
    puts((const char *)name_buf);

    print_str("Enter an integer: ");
    read_line(name_buf, 80);
    long number = parse_number((const char *)name_buf);
    print_str("Parsed value: ");
    print_signed(number);
    print_str("; doubled: ");
    print_signed(number * 2);
    print_str("; hex: ");
    print_hex((unsigned long)number);
    putchar('\n');

    // [4] File I/O on BMFS
    puts("\n[4] BMFS files via b_nvs_read()/b_nvs_write()");
    print_str("File name to create [TOUR.TXT]: ");
    int name_len = read_line(name_buf, 80);
    const char *fname = (const char *)name_buf;
    if (name_len == 0)
        fname = "TOUR.TXT";

    int pos = 0;
    pos = append_str(file_buf, pos, "Created by tour.c\n");
    pos = append_str(file_buf, pos, "Your text: ");
    pos = append_str(file_buf, pos, (const char *)line_buf);
    pos = append_str(file_buf, pos, "\nYour number: ");
    pos = append_num(file_buf, pos, number);
    pos = append_str(file_buf, pos, "\n");

    int rc = fs_write_file(fname, file_buf, (unsigned long)pos);
    if (rc != 0) {
        print_str("Write failed, error ");
        print_signed((long)rc);
        putchar('\n');
    } else {
        print_str("Wrote ");
        print_str(fname);
        print_str(" (");
        print_unsigned((unsigned long)pos);
        print_str(" bytes)\n");
    }

    print_str("Files now on BMFS:\n");
    fs_list_files();

    long got = fs_read_file(fname, read_buf, 4096);
    if (got < 0) {
        print_str("Read failed, error ");
        print_signed(got);
        putchar('\n');
    } else {
        print_str("Read back ");
        print_unsigned((unsigned long)got);
        print_str(" bytes:\n---\n");
        if (got > 0)
            b_output((const char *)read_buf, (unsigned long)got);
        print_str("---\n");
    }

    print_str("The file is left on BMFS so you can load it in edit.app.\n");

    // [5] System calls
    puts("\n[5] System information through b_system()");
    unsigned long mem = b_system(0x01, 0, 0); // FREE_MEMORY
    unsigned long cores = b_system(0x11, 0, 0); // SMP_NUMCORES
    unsigned long cpu = b_system(0x10, 0, 0); // SMP_ID
    unsigned long sx = b_system(0x21, 0, 0); // SCREEN_X_GET
    unsigned long sy = b_system(0x22, 0, 0); // SCREEN_Y_GET
    unsigned long bpp = b_system(0x24, 0, 0); // SCREEN_BPP_GET
    print_str("free memory (MiB): ");
    print_unsigned(mem);
    print_str("; cores: ");
    print_unsigned(cores);
    print_str("; cpu id: ");
    print_unsigned(cpu);
    putchar('\n');
    print_str("screen: ");
    print_unsigned(sx);
    putchar('x');
    print_unsigned(sy);
    print_str(" @ ");
    print_unsigned(bpp);
    print_str(" bpp; timecounter: ");
    print_hex(b_system(0x00, 0, 0));
    putchar('\n');

    puts("\nTour complete. You can compile and run your own .c files now.");
    return 0;
}
