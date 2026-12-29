// BareMetal OS text editor.
//
// A small full-buffer editor for flat BMFS text files.
// Keys:
//   printable characters  insert
//   Enter                 new line
//   Backspace             delete before cursor
//   arrow keys            move cursor
//   Tab                   insert 4 spaces
//   Ctrl-S                save file
//   Ctrl-Q                quit (press twice if there are unsaved changes)
//   Ctrl-L                redraw screen
#include "../common/baremetal.h"
#include "../common/bmfs.h"
#include "../common/runtime.h"

#define EDIT_MAX      262144
#define VIEW_ROWS     20
#define VIEW_COLS     72
#define KEY_CONTROL   0x00110318u   // kernel sysvar: non-zero while Ctrl is held

static char text_buf[EDIT_MAX];
static char filename[32];
static u64 text_len;
static u64 cursor;
static int dirty;
static int top_line;
static int left_col;
static char status[128];

static int is_ctrl_down(void) {
	return *(volatile u8 *)KEY_CONTROL != 0;
}

static void set_status(const char *msg) {
	strncpy(status, msg, sizeof(status) - 1);
	status[sizeof(status) - 1] = 0;
}

static void set_status2(const char *msg, u64 n) {
	// Small formatted status without depending on printf width support.
	u64 i = 0;
	while (msg[i] && i < sizeof(status) - 1) {
		status[i] = msg[i];
		i++;
	}
	char num[24];
	int nlen = 0;
	if (n == 0) {
		num[nlen++] = '0';
	} else {
		while (n && nlen < 23) {
			num[nlen++] = (char)('0' + (n % 10));
			n /= 10;
		}
	}
	while (nlen && i < sizeof(status) - 1)
		status[i++] = num[--nlen];
	status[i] = 0;
}

static int line_start_of(u64 pos) {
	while (pos > 0 && text_buf[pos - 1] != '\n')
		pos--;
	return (int)pos;
}

static int line_end_of(u64 pos) {
	while (pos < text_len && text_buf[pos] != '\n')
		pos++;
	return (int)pos;
}

static void cursor_line_col(int *row, int *col) {
	int r = 0, c = 0;
	for (u64 i = 0; i < cursor; i++) {
		if (text_buf[i] == '\n') {
			r++;
			c = 0;
		} else {
			c++;
		}
	}
	*row = r;
	*col = c;
}

static int total_lines(void) {
	int lines = 1;
	for (u64 i = 0; i < text_len; i++)
		if (text_buf[i] == '\n')
			lines++;
	return lines;
}

static void insert_bytes(const char *s, u64 n) {
	if (n == 0)
		return;
	if (text_len + n >= EDIT_MAX) {
		set_status("Buffer full!");
		return;
	}
	memmove(text_buf + cursor + n, text_buf + cursor, (size_t)(text_len - cursor));
	memcpy(text_buf + cursor, s, (size_t)n);
	text_len += n;
	cursor += n;
	dirty = 1;
}

static void backspace(void) {
	if (cursor == 0)
		return;
	memmove(text_buf + cursor - 1, text_buf + cursor, (size_t)(text_len - cursor));
	cursor--;
	text_len--;
	dirty = 1;
}

static void move_up(void) {
	int start = line_start_of(cursor);
	int col = (int)cursor - start;
	if (start == 0)
		return;
	int prev_start = line_start_of((u64)(start - 1));
	int prev_end = start - 1;
	int prev_len = prev_end - prev_start;
	if (col > prev_len)
		col = prev_len;
	cursor = (u64)(prev_start + col);
}

static void move_down(void) {
	int start = line_start_of(cursor);
	int col = (int)cursor - start;
	int end = line_end_of(cursor);
	if (end >= (int)text_len)
		return;
	int next_start = end + 1;
	int next_end = line_end_of((u64)next_start);
	int next_len = next_end - next_start;
	if (col > next_len)
		col = next_len;
	cursor = (u64)(next_start + col);
}

static void save_file(void) {
	int rc = bmfs_write(filename, text_buf, text_len);
	if (rc == BMFS_OK) {
		dirty = 0;
		set_status2("Saved ", text_len);
		strcat(status, " bytes");
	} else {
		set_status2("Save failed (code ", (u64)(-rc));
		strcat(status, ")");
	}
}

static void draw_screen(void) {
	int row, col;
	cursor_line_col(&row, &col);

	if (row < top_line)
		top_line = row;
	if (row >= top_line + VIEW_ROWS)
		top_line = row - VIEW_ROWS + 1;
	if (top_line < 0)
		top_line = 0;

	if (col < left_col)
		left_col = col;
	if (col >= left_col + VIEW_COLS)
		left_col = col - VIEW_COLS + 1;
	if (left_col < 0)
		left_col = 0;

	con_clear();

	int lines = total_lines();
	int line_no = 0;
	u64 pos = 0;

	// Skip lines above the viewport.
	while (line_no < top_line && pos < text_len) {
		if (text_buf[pos] == '\n')
			line_no++;
		pos++;
	}
	if (line_no < top_line)
		pos = text_len;

	for (int screen_row = 0; screen_row < VIEW_ROWS; screen_row++) {
		int this_line = top_line + screen_row;
		if (this_line >= lines) {
			con_newline();
			continue;
		}
		con_puts(this_line == row ? ">" : " ");
		con_printf("%d ", this_line + 1);
		u64 line_end = (u64)line_end_of(pos);
		u64 col_index = 0;
		u64 p = pos;
		while (p < line_end) {
			if ((int)col_index >= left_col && (int)col_index < left_col + VIEW_COLS) {
				if (this_line == row && (int)p == cursor)
					con_putc('|');
				con_putc(text_buf[p]);
			}
			p++;
			col_index++;
		}
		if (this_line == row && (int)p == cursor &&
		    (int)col_index >= left_col && (int)col_index < left_col + VIEW_COLS)
			con_putc('|');
		con_newline();
		// Move pos to next line.
		if (line_end < text_len)
			pos = line_end + 1;
		else
			pos = text_len;
	}

	con_printf("%s%s | Ln %d Col %d | Ctrl-S save Ctrl-Q quit\n",
		filename, dirty ? " *" : "", row + 1, col + 1);
	con_printf("%s\n", status);
}

static int read_filename(void) {
	con_clear();
	con_puts("BareMetal OS text editor\n\nFile name: ");
	u64 n = con_readline(filename, sizeof(filename));
	con_newline();
	if (n == 0)
		return 0;
	return 1;
}

int main(void) {
	if (bmfs_init() != BMFS_OK) {
		con_puts("BMFS: no valid filesystem found.\n");
		return 1;
	}
	if (!read_filename())
		return 0;

	bmfs_entry_t entry;
	text_len = 0;
	int stat_rc = bmfs_stat(filename, &entry);
	if (stat_rc == BMFS_OK) {
		u64 read_len = 0;
		if (entry.size >= EDIT_MAX) {
			con_puts("File is too large for this editor (max 256 KiB).\n");
			return 1;
		}
		int rc = bmfs_read(filename, text_buf, EDIT_MAX - 1, &read_len);
		if (rc != BMFS_OK) {
			con_puts("Unable to read file.\n");
			return 1;
		}
		text_len = read_len;
		text_buf[text_len] = 0;
	} else if (stat_rc != BMFS_ERR_NOT_FOUND) {
		con_puts("Unable to access file.\n");
		return 1;
	}
	cursor = 0;
	dirty = 0;
	top_line = 0;
	left_col = 0;
	set_status("Ctrl-S save, Ctrl-Q quit");
	int force_quit_armed = 0;

	for (;;) {
		draw_screen();
		u8 key = 0;
		while (key == 0)
			key = con_getkey();

		int ctrl = is_ctrl_down();

		// Raw control bytes also work (e.g. over a serial connection).
		int is_save = key == 0x13 || (ctrl && (key == 's' || key == 'S'));
		int is_quit = key == 0x11 || (ctrl && (key == 'q' || key == 'Q'));
		if (is_save) {
			save_file();
			force_quit_armed = 0;
		} else if (is_quit) {
			if (dirty && !force_quit_armed) {
				set_status("Unsaved changes - save with Ctrl-S or press Ctrl-Q again to quit");
				force_quit_armed = 1;
			} else {
				return 0;
			}
		} else {
			force_quit_armed = 0;
			if (key == 0x0C || (ctrl && (key == 'l' || key == 'L'))) {
				top_line = 0;
				left_col = 0;
			} else if (key == 0x03) {
				if (cursor > 0) cursor--;
			} else if (key == 0x02) {
				if (cursor < text_len) cursor++;
			} else if (key == 0x04) {
				move_up();
			} else if (key == 0x05) {
				move_down();
			} else if (key == 0x1C || key == '\n' || key == '\r') {
				insert_bytes("\n", 1);
			} else if (key == 0x0E || key == 0x08 || key == 0x7F) {
				backspace();
			} else if (key == 0x09) {
				insert_bytes("    ", 4);
			} else if (key >= 32 && key <= 126) {
				char ch = (char)key;
				insert_bytes(&ch, 1);
			}
		}
	}
}
