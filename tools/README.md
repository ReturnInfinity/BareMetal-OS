# BareMetal On-Device Tools

This directory contains a small development toolset that runs inside BareMetal OS:

- `edit.app` - full-buffer text editor that loads and saves files on BMFS.
- `cc.app` - C99-subset compiler that emits flat BareMetal `.app` binaries.
- `common/` - shared freestanding runtime, BareMetal syscall wrappers, and a BMFS API
  (`bmfs_init`, `bmfs_list`, `bmfs_stat`, `bmfs_read`, `bmfs_write`, `bmfs_delete`).
- `examples/hello.c` - sample C source that uses `puts` and `b_output`.
- `examples/tour.c` - single-file interactive capability tour: printing, types,
  loops, pointers, keyboard input, system calls, and BMFS file read/write/list/delete.

## Building

The normal setup/build scripts build the tools into `sys/`:

```sh
./baremetal.sh setup      # full setup (clones, kernel, apps, tools)
./baremetal.sh build      # rebuild kernel, disk images, and tools
./baremetal.sh tools      # rebuild only edit.app, cc.app, and hello.c
```

The default `APPS` list includes `edit.app`, `cc.app`, `hello.c`, and `tour.c`,
so a normal `setup` installs them on the BMFS disk images.

To try the compiler feature tour, run `cc.app`, compile `tour.c`, then load and run
`tour.app`. The tour is interactive and demonstrates output, types, arrays,
pointers, functions, keyboard input, system calls, and BMFS file I/O.

Tools can also be built directly:

```sh
./tools/build.sh [output-dir]    # default: ../sys
```

The build uses GCC and `ld` with `common/app.ld`. Tool binaries are flat x86-64
images linked at `0xFFFF800000000000`, matching the BareMetal monitor's load address.
The BMFS volume capacity is set from `BMFS_SIZE` (default 128 MiB = 64 blocks) and
is compiled into `bmfs.o` as `BMFS_VOLUME_BLOCKS`. The same value is written into
the installed `tour.c` so its file allocator matches custom-sized volumes; pass
`BMFS_VOLUME_BLOCKS=N` to override the block count directly.

## Using the Tools

At the BareMetal monitor prompt, use `dir` to list BMFS files and `load`/`exec` to run an app:

```text
> dir
> load
Enter file number: 7
> exec
```

File numbers come from the `dir` listing.

### Editor

Start `edit.app`, enter a file name, and use these keys:

- Printable characters, Enter, Tab - insert text
- Backspace - delete before cursor
- Left/Right/Up/Down arrows - move cursor
- Ctrl-S - save the buffer to BMFS
- Ctrl-Q - quit (press twice if there are unsaved changes)
- Ctrl-L - redraw the screen

Control bytes also work over a serial connection.

### Compiler

Start `cc.app` and enter the source file name (for example `hello.c`). It compiles
into a `.app` file of the same base name (or a name you enter at the prompt), writes
it to BMFS, and returns to the monitor. Then load and execute the generated app.

Supported C99 subset:

- Types: `void`, `char`, `int`, `long`, `signed`, `unsigned`, pointers,
  and one-dimensional arrays.
- Functions and prototypes, parameters, local/global variables, `return`.
- `if`/`else`, `while`, `do`/`while`, `for`, `break`, `continue`.
- Arithmetic, comparison, logical (`&&`/`||` short-circuit), bitwise, shifts,
  assignment and compound assignment, `++`/`--`, casts, `sizeof`, `?:`, comma.
- String and character literals with common escapes, `//` and `/* */` comments.

Built-in declarations (already in scope, no headers needed):

```c
unsigned char  b_input(void);
void           b_output(const char *s, unsigned long n);
void           b_net_tx(void *mem, unsigned long len, unsigned long iid);
unsigned long  b_net_rx(void **mem, unsigned long iid);
unsigned long  b_nvs_read(void *mem, unsigned long start, unsigned long num, unsigned long drive);
unsigned long  b_nvs_write(void *mem, unsigned long start, unsigned long num, unsigned long drive);
unsigned long  b_system(unsigned long function, unsigned long var1, unsigned long var2);
int            puts(const char *s);
int            putchar(int c);
unsigned long  strlen(const char *s);
```

Not supported: preprocessor macros/includes (lines beginning with `#` are ignored),
structs/unions/enums/typedefs, `switch`/`goto`, floating point, variadic functions,
array initializers, and optimizing code generation. Global scalar/pointer initializers
are run by a synthetic `__init` before `main`.

Example (`tools/examples/hello.c`):

```c
int main(void) {
    puts("Hello, World!");
    b_output("direct b_output\n", 16);
    return 0;
}
```

## BMFS

`common/bmfs.c` implements BMFS v1 file operations using `b_nvs_read`/`b_nvs_write`.
It auto-detects the standard hybrid disk layout (BMFS at sector 32768, i.e. 128 MiB)
and standalone BMFS volumes at sector 0. File extents are allocated in contiguous
2 MiB blocks.

Note: deleting a file marks its directory entry with `0x01`, per the BMFS spec.
The stock BareMetal monitor `dir` command does not skip `0x01` entries and sends
that byte to the screen, which clears the display (and shows the remaining name
bytes without the first character). This is a monitor display bug, not disk
corruption; use the host `bmfs` utility (`./sys/bmfs disk.img list`) to inspect
the directory accurately. The tour leaves its created file in place to avoid
this monitor issue.

## Kernel Write Fix

The upstream VirtIO block driver used a malformed descriptor for disk writes (the
VirtIO write flag was set on the data descriptor, and the request opcode was wrong).
`baremetal.sh` applies `patches/virtio-blk-write.patch` to a temporary copy of
`src/BareMetal` when building the kernel, leaving the upstream clone untouched.
This makes `b_nvs_write` work under QEMU and allows the editor and compiler to save
files to BMFS.

## Host Tests

The host-side tests can be built and run on the development machine:

```sh
# BMFS library test against a copy of a disk image
gcc -std=gnu11 -I tools/common tools/tests/test_bmfs.c tools/common/bmfs.c -o /tmp/test_bmfs
cp sys/bmfs.img /tmp/bmfs-test.img
/tmp/test_bmfs /tmp/bmfs-test.img

# Compiler driver (compiles C to a flat .app with the host GCC)
gcc -std=c99 -I tools/common -I tools/cc tools/cc/cc.c tools/tests/cc_host.c -o /tmp/cc_host
/tmp/cc_host tools/examples/hello.c /tmp/hello.app
/tmp/cc_host tools/tests/features.c /tmp/features.app
```
