// Minimal C99-subset to x86-64 flat-binary compiler for BareMetal OS.
#include "compiler.h"
#include "../common/runtime.h"
#include <stdarg.h>

#define CC_BASE            0xFFFF800000000000ULL
#define CC_MAX_TOKENS      65536
#define CC_ARENA_SIZE      (8 * 1024 * 1024)
#define CC_MAX_CODE        (512 * 1024)
#define CC_MAX_DATA        (256 * 1024)
#define CC_MAX_STRPOOL     (256 * 1024)
#define CC_MAX_LABELS      8192
#define CC_MAX_FIXUPS      32768
#define CC_MAX_PARAMS      32
#define CC_MAX_ARGS        32
#define CC_MAX_LOOPS       64

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------
enum {
	TK_EOF = 0,
	TK_IDENT, TK_NUM, TK_STR,
	TK_VOID, TK_CHAR, TK_SHORT, TK_INT, TK_LONG, TK_UNSIGNED, TK_SIGNED,
	TK_CONST, TK_STATIC, TK_EXTERN,
	TK_IF, TK_ELSE, TK_WHILE, TK_FOR, TK_DO, TK_RETURN, TK_BREAK, TK_CONTINUE,
	TK_SIZEOF,
	TK_LPAREN, TK_RPAREN, TK_LBRACE, TK_RBRACE, TK_LBRACKET, TK_RBRACKET,
	TK_SEMI, TK_COMMA, TK_DOT, TK_ARROW, TK_COLON, TK_QUESTION,
	TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT, TK_AMP, TK_PIPE, TK_CARET,
	TK_TILDE, TK_BANG, TK_ASSIGN, TK_PLUS_ASSIGN, TK_MINUS_ASSIGN,
	TK_STAR_ASSIGN, TK_SLASH_ASSIGN, TK_PERCENT_ASSIGN, TK_AMP_ASSIGN,
	TK_PIPE_ASSIGN, TK_CARET_ASSIGN, TK_SHL_ASSIGN, TK_SHR_ASSIGN,
	TK_INC, TK_DEC, TK_EQ, TK_NE, TK_LT, TK_LE, TK_GT, TK_GE,
	TK_SHL, TK_SHR, TK_AND_AND, TK_OR_OR, TK_ELLIPSIS
};

enum { LT_NONE = 0, LT_INT, LT_UINT, LT_LONG, LT_ULONG };

typedef struct Token {
	int kind;
	int line;
	int len;
	const char *ptr;
	u64 val;
	int lit_type;
} Token;

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------
enum { TY_VOID, TY_CHAR, TY_INT, TY_LONG, TY_PTR, TY_ARRAY };

typedef struct Type {
	int kind;
	int size;
	int is_unsigned;
	struct Type *base;
	int array_len;
} Type;

static Type ty_void = { TY_VOID, 0, 0, 0, 0 };
static Type ty_char = { TY_CHAR, 1, 0, 0, 0 };
static Type ty_uchar = { TY_CHAR, 1, 1, 0, 0 };
static Type ty_int = { TY_INT, 4, 0, 0, 0 };
static Type ty_uint = { TY_INT, 4, 1, 0, 0 };
static Type ty_long = { TY_LONG, 8, 0, 0, 0 };
static Type ty_ulong = { TY_LONG, 8, 1, 0, 0 };
static Type ty_oom_ptr = { TY_PTR, 8, 1, &ty_int, 0 };
static Type ty_oom_array = { TY_ARRAY, 1, 0, &ty_int, 1 };

static Type *ptr_to(Type *base) {
	extern void *cc_arena_alloc(u64 size);
	Type *t = (Type *)cc_arena_alloc(sizeof(Type));
	if (!t)
		return &ty_oom_ptr;
	t->kind = TY_PTR;
	t->size = 8;
	t->is_unsigned = 1;
	t->base = base;
	t->array_len = 0;
	return t;
}

static Type *array_of(Type *base, int len) {
	extern void *cc_arena_alloc(u64 size);
	Type *t = (Type *)cc_arena_alloc(sizeof(Type));
	if (!t)
		return &ty_oom_array;
	t->kind = TY_ARRAY;
	t->size = base->size * len;
	t->is_unsigned = base->is_unsigned;
	t->base = base;
	t->array_len = len;
	return t;
}

static int is_ptr_like(Type *t) {
	return t->kind == TY_PTR || t->kind == TY_ARRAY;
}
static Type *decay_type(Type *t) {
	return t->kind == TY_ARRAY ? ptr_to(t->base) : t;
}
static int is_integer(Type *t) {
	return t->kind == TY_CHAR || t->kind == TY_INT || t->kind == TY_LONG;
}

// ---------------------------------------------------------------------------
// Symbols
// ---------------------------------------------------------------------------
enum {
	BI_NONE = 0,
	BI_B_INPUT, BI_B_OUTPUT, BI_B_NET_TX, BI_B_NET_RX,
	BI_B_NVS_READ, BI_B_NVS_WRITE, BI_B_SYSTEM,
	BI_PUTS, BI_PUTCHAR, BI_STRLEN
};

typedef struct Symbol Symbol;
struct Symbol {
	char *name;
	int name_len;
	Type *type;
	Type *ret_type;
	int is_function;
	int is_defined;
	int is_global;
	int is_builtin;
	int builtin;
	int offset;       // local: bytes below RBP; global: bytes into BSS
	int text_offset;
	Symbol *next;
};

// ---------------------------------------------------------------------------
// AST
// ---------------------------------------------------------------------------
enum {
	ND_NUM = 1, ND_STR, ND_VAR, ND_ADDR, ND_DEREF,
	ND_NEG, ND_BITNOT, ND_NOT,
	ND_ADD, ND_SUB, ND_MUL, ND_DIV, ND_MOD,
	ND_BITAND, ND_BITOR, ND_BITXOR, ND_SHL, ND_SHR,
	ND_EQ, ND_NE, ND_LT, ND_LE, ND_GT, ND_GE,
	ND_LOGAND, ND_LOGOR, ND_ASSIGN, ND_COMMA, ND_COND, ND_CALL, ND_CAST,
	ND_PREINC, ND_PREDEC, ND_POSTINC, ND_POSTDEC,
	// statements
	ND_BLOCK, ND_EXPR_STMT, ND_RETURN, ND_IF, ND_WHILE, ND_DO, ND_FOR,
	ND_BREAK, ND_CONTINUE, ND_NULL
};

typedef struct Node Node;
struct Node {
	int kind;
	Type *type;
	u64 val;
	Symbol *sym;
	Node *lhs, *rhs, *cond, *body, *next;
};

typedef struct Function {
	Symbol *sym;
	Node *body;
	int frame_size;
	Symbol *params[CC_MAX_PARAMS];
	int param_count;
	int is_init;
	struct Function *next;
} Function;

// ---------------------------------------------------------------------------
// Compiler state
// ---------------------------------------------------------------------------
static Token tokens[CC_MAX_TOKENS];
static int ntok;
static int tok_pos;

static u8 arena[CC_ARENA_SIZE];
static u64 arena_used;

static u8 str_pool[CC_MAX_STRPOOL];
static u64 str_used;

static u8 data_buf[CC_MAX_DATA];
static u64 data_len;

static u8 code_buf[CC_MAX_CODE];
static u64 code_len;

static char err_buf[256];
static int had_error;

static Symbol *local_syms;
static Symbol *global_syms;
static Function *funcs;
static Function *cur_func;
static Node *global_inits;
static Node *global_inits_tail;
static Symbol *init_sym;
static int bss_size;
static Symbol *main_sym;

// label offsets, -1 means unbound
static int label_off[CC_MAX_LABELS];
static int label_count;

enum { FIX_LABEL = 1, FIX_SYM, FIX_DATA, FIX_BSS, FIX_BSS_SIZE };
typedef struct Fixup {
	int pos;
	int kind;
	int target;     // label id, data offset, bss offset, or bss size mode
	Symbol *sym;
} Fixup;

static Fixup fixups[CC_MAX_FIXUPS];
static int fixup_count;

static void set_error(const char *msg);

void *cc_arena_alloc(u64 size) {
	if (size > CC_ARENA_SIZE - 8) {
		set_error("compiler out of memory");
		return 0;
	}
	size = (size + 7) & ~7ULL;
	if (size > CC_ARENA_SIZE - arena_used) {
		set_error("compiler out of memory");
		return 0;
	}
	void *p = arena + arena_used;
	arena_used += size;
	memset(p, 0, (size_t)size);
	return p;
}

static void set_error(const char *msg) {
	if (!had_error) {
		strncpy(err_buf, msg, sizeof(err_buf) - 1);
		err_buf[sizeof(err_buf) - 1] = 0;
		had_error = 1;
	}
}

static void set_error_line(int line, const char *msg) {
	char num[24];
	int n = 0;
	if (had_error)
		return;
	u64 v = (u64)line;
	if (v == 0) num[n++] = '0';
	while (v && n < 23) { num[n++] = (char)('0' + (v % 10)); v /= 10; }
	char buf[256];
	int p = 0;
	const char *prefix = "line ";
	for (int i = 0; prefix[i] && p < 250; i++) buf[p++] = prefix[i];
	while (n && p < 250) buf[p++] = num[--n];
	if (p < 250) buf[p++] = ':';
	if (p < 250) buf[p++] = ' ';
	for (int i = 0; msg[i] && p < 255; i++) buf[p++] = msg[i];
	buf[p] = 0;
	strcpy(err_buf, buf);
	had_error = 1;
}

// ---------------------------------------------------------------------------
// Lexer
// ---------------------------------------------------------------------------
static int kw_eq(const char *s, int len, const char *kw) {
	int i = 0;
	while (kw[i]) {
		if (i >= len || s[i] != kw[i]) return 0;
		i++;
	}
	return i == len;
}

static int is_ident_start(int c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static int is_ident_char(int c) {
	return is_ident_start(c) || (c >= '0' && c <= '9');
}
static int hex_val(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static void add_token(int kind, int line, const char *ptr, int len, u64 val) {
	if (ntok >= CC_MAX_TOKENS - 1) {
		set_error("source has too many tokens");
		return;
	}
	Token *t = &tokens[ntok++];
	t->kind = kind;
	t->line = line;
	t->ptr = ptr;
	t->len = len;
	t->val = val;
	t->lit_type = LT_NONE;
}

static void lex_source(const char *src, u64 len) {
	u64 i = 0;
	int line = 1;
	ntok = 0;
	while (i < len && !had_error) {
		int c = (u8)src[i];
		if (c == '\n') { line++; i++; continue; }
		if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { i++; continue; }
		if (c == '/' && i + 1 < len && src[i + 1] == '/') {
			i += 2;
			while (i < len && src[i] != '\n') i++;
			continue;
		}
		if (c == '/' && i + 1 < len && src[i + 1] == '*') {
			i += 2;
			int closed = 0;
			while (i + 1 < len) {
				if (src[i] == '\n') line++;
				if (src[i] == '*' && src[i + 1] == '/') { i += 2; closed = 1; break; }
				i++;
			}
			if (!closed) { set_error_line(line, "unterminated block comment"); return; }
			continue;
		}
		if (c == '#') {
			// No preprocessor: ignore directive lines (includes/defines etc.).
			while (i < len && src[i] != '\n') {
				if (src[i] == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; line++; continue; }
				i++;
			}
			continue;
		}
		if (is_ident_start(c)) {
			u64 start = i;
			i++;
			while (i < len && is_ident_char((u8)src[i])) i++;
			int tl = (int)(i - start);
			const char *p = src + start;
			int kind = TK_IDENT;
			if (kw_eq(p, tl, "void")) kind = TK_VOID;
			else if (kw_eq(p, tl, "char")) kind = TK_CHAR;
			else if (kw_eq(p, tl, "short")) kind = TK_SHORT;
			else if (kw_eq(p, tl, "int")) kind = TK_INT;
			else if (kw_eq(p, tl, "long")) kind = TK_LONG;
			else if (kw_eq(p, tl, "unsigned")) kind = TK_UNSIGNED;
			else if (kw_eq(p, tl, "signed")) kind = TK_SIGNED;
			else if (kw_eq(p, tl, "const")) kind = TK_CONST;
			else if (kw_eq(p, tl, "static")) kind = TK_STATIC;
			else if (kw_eq(p, tl, "extern")) kind = TK_EXTERN;
			else if (kw_eq(p, tl, "if")) kind = TK_IF;
			else if (kw_eq(p, tl, "else")) kind = TK_ELSE;
			else if (kw_eq(p, tl, "while")) kind = TK_WHILE;
			else if (kw_eq(p, tl, "for")) kind = TK_FOR;
			else if (kw_eq(p, tl, "do")) kind = TK_DO;
			else if (kw_eq(p, tl, "return")) kind = TK_RETURN;
			else if (kw_eq(p, tl, "break")) kind = TK_BREAK;
			else if (kw_eq(p, tl, "continue")) kind = TK_CONTINUE;
			else if (kw_eq(p, tl, "sizeof")) kind = TK_SIZEOF;
			add_token(kind, line, p, tl, 0);
			continue;
		}
		if (c >= '0' && c <= '9') {
			u64 start = i;
			u64 val = 0;
			int base = 10;
			int overflow = 0;
			if (c == '0' && i + 1 < len && (src[i + 1] == 'x' || src[i + 1] == 'X')) {
				i += 2; base = 16;
				int digits = 0;
				while (i < len && hex_val((u8)src[i]) >= 0) {
					int d = hex_val((u8)src[i]);
					if (val > (~0ULL - (u64)d) / 16) overflow = 1;
					else val = val * 16 + (u64)d;
					digits++;
					i++;
				}
				if (digits == 0) {
					set_error_line(line, "invalid hexadecimal constant");
					return;
				}
			} else if (c == '0') {
				base = 8;
				i++;
				while (i < len && src[i] >= '0' && src[i] <= '9') {
					int d = (u8)src[i] - '0';
					if (d >= base) {
						set_error_line(line, "invalid digit in octal constant");
						return;
					}
					if (val > (~0ULL - (u64)d) / 8) overflow = 1;
					else val = val * 8 + (u64)d;
					i++;
				}
			} else {
				base = 10;
				while (i < len && src[i] >= '0' && src[i] <= '9') {
					int d = (u8)src[i] - '0';
					if (val > (~0ULL - (u64)d) / 10) overflow = 1;
					else val = val * 10 + (u64)d;
					i++;
				}
			}
			int suffix_u = 0, suffix_l = 0, suffix_error = 0;
			while (i < len) {
				int sc = (u8)src[i];
				if (sc == 'u' || sc == 'U') {
					if (suffix_u) suffix_error = 1;
					suffix_u = 1;
					i++;
				} else if (sc == 'l' || sc == 'L') {
					suffix_l++;
					if (suffix_l > 2) suffix_error = 1;
					i++;
				} else {
					break;
				}
			}
			if (suffix_error || (i < len && is_ident_char((u8)src[i]))) {
				set_error_line(line, "invalid integer constant");
				return;
			}
			if (overflow) {
				set_error_line(line, "integer constant too large");
				return;
			}
			int lit;
			if (suffix_u && suffix_l) {
				lit = LT_ULONG;
			} else if (suffix_u) {
				lit = (val <= 0xFFFFFFFFULL) ? LT_UINT : LT_ULONG;
			} else if (suffix_l) {
				lit = (val <= 0x7FFFFFFFFFFFFFFFULL) ? LT_LONG : LT_ULONG;
			} else if (base == 10) {
				if (val <= 0x7FFFFFFFULL) lit = LT_INT;
				else if (val <= 0x7FFFFFFFFFFFFFFFULL) lit = LT_LONG;
				else lit = LT_ULONG;
			} else {
				if (val <= 0x7FFFFFFFULL) lit = LT_INT;
				else if (val <= 0xFFFFFFFFULL) lit = LT_UINT;
				else if (val <= 0x7FFFFFFFFFFFFFFFULL) lit = LT_LONG;
				else lit = LT_ULONG;
			}
			add_token(TK_NUM, line, src + start, (int)(i - start), val);
			tokens[ntok - 1].lit_type = lit;
			continue;
		}
		if (c == '\'') {
			i++;
			u64 val = 0;
			if (i >= len) { set_error_line(line, "unterminated character literal"); return; }
			if (src[i] == '\\') {
				i++;
				if (i >= len) { set_error_line(line, "bad escape"); return; }
				int e = (u8)src[i++];
				if (e == 'n') val = '\n';
				else if (e == 'r') val = '\r';
				else if (e == 't') val = '\t';
				else if (e == '0') val = 0;
				else if (e == '\\') val = '\\';
				else if (e == '\'') val = '\'';
				else if (e == '"') val = '"';
				else if (e == 'a') val = 7;
				else if (e == 'b') val = 8;
				else if (e == 'f') val = 12;
				else if (e == 'v') val = 11;
				else if (e == 'x') {
					int hv = hex_val((u8)src[i]);
					while (i < len && hv >= 0) { val = val * 16 + (u64)hv; i++; hv = hex_val((u8)src[i]); }
				} else val = (u64)e;
			} else {
				val = (u8)src[i++];
			}
			if (i >= len || src[i] != '\'') { set_error_line(line, "character literal not terminated"); return; }
			i++;
			add_token(TK_NUM, line, src, 0, val);
			tokens[ntok - 1].lit_type = LT_INT;
			continue;
		}
		if (c == '"') {
			i++;
			u64 off = str_used;
			int closed = 0;
			while (i < len) {
				int ch = (u8)src[i];
				if (ch == '"') { i++; closed = 1; break; }
				if (ch == '\n') { set_error_line(line, "unterminated string literal"); return; }
				char emit_ch = 0;
				if (ch == '\\') {
					i++;
					if (i >= len) break;
					int e = (u8)src[i++];
					if (e == 'n') emit_ch = '\n';
					else if (e == 'r') emit_ch = '\r';
					else if (e == 't') emit_ch = '\t';
					else if (e == '0') emit_ch = 0;
					else if (e == '\\') emit_ch = '\\';
					else if (e == '\'') emit_ch = '\'';
					else if (e == '"') emit_ch = '"';
					else if (e == 'a') emit_ch = 7;
					else if (e == 'b') emit_ch = 8;
					else if (e == 'f') emit_ch = 12;
					else if (e == 'v') emit_ch = 11;
					else if (e == 'x') {
						int hv = hex_val((u8)src[i]);
						int v = 0;
						while (i < len && hv >= 0) { v = v * 16 + hv; i++; hv = hex_val((u8)src[i]); }
						emit_ch = (char)v;
					} else emit_ch = (char)e;
				} else {
					emit_ch = (char)ch;
					i++;
				}
				if (str_used >= CC_MAX_STRPOOL) { set_error("string pool exhausted"); return; }
				str_pool[str_used++] = (u8)emit_ch;
			}
			if (!closed) { set_error_line(line, "unterminated string literal"); return; }
			add_token(TK_STR, line, src, (int)(str_used - off), off);
			continue;
		}

		// Operators and punctuation (longest match first).
		int kind = 0, adv = 1;
		int c2 = (i + 1 < len) ? (u8)src[i + 1] : 0;
		int c3 = (i + 2 < len) ? (u8)src[i + 2] : 0;
		if (c == '>' && c2 == '>' && c3 == '=') { kind = TK_SHR_ASSIGN; adv = 3; }
		else if (c == '<' && c2 == '<' && c3 == '=') { kind = TK_SHL_ASSIGN; adv = 3; }
		else if (c == '.' && c2 == '.' && c3 == '.') { kind = TK_ELLIPSIS; adv = 3; }
		else if (c == '=' && c2 == '=') { kind = TK_EQ; adv = 2; }
		else if (c == '!' && c2 == '=') { kind = TK_NE; adv = 2; }
		else if (c == '<' && c2 == '=') { kind = TK_LE; adv = 2; }
		else if (c == '>' && c2 == '=') { kind = TK_GE; adv = 2; }
		else if (c == '&' && c2 == '&') { kind = TK_AND_AND; adv = 2; }
		else if (c == '|' && c2 == '|') { kind = TK_OR_OR; adv = 2; }
		else if (c == '+' && c2 == '+') { kind = TK_INC; adv = 2; }
		else if (c == '-' && c2 == '-') { kind = TK_DEC; adv = 2; }
		else if (c == '-' && c2 == '>') { kind = TK_ARROW; adv = 2; }
		else if (c == '+' && c2 == '=') { kind = TK_PLUS_ASSIGN; adv = 2; }
		else if (c == '-' && c2 == '=') { kind = TK_MINUS_ASSIGN; adv = 2; }
		else if (c == '*' && c2 == '=') { kind = TK_STAR_ASSIGN; adv = 2; }
		else if (c == '/' && c2 == '=') { kind = TK_SLASH_ASSIGN; adv = 2; }
		else if (c == '%' && c2 == '=') { kind = TK_PERCENT_ASSIGN; adv = 2; }
		else if (c == '&' && c2 == '=') { kind = TK_AMP_ASSIGN; adv = 2; }
		else if (c == '|' && c2 == '=') { kind = TK_PIPE_ASSIGN; adv = 2; }
		else if (c == '^' && c2 == '=') { kind = TK_CARET_ASSIGN; adv = 2; }
		else if (c == '<' && c2 == '<') { kind = TK_SHL; adv = 2; }
		else if (c == '>' && c2 == '>') { kind = TK_SHR; adv = 2; }
		else {
			switch (c) {
			case '(': kind = TK_LPAREN; break;
			case ')': kind = TK_RPAREN; break;
			case '{': kind = TK_LBRACE; break;
			case '}': kind = TK_RBRACE; break;
			case '[': kind = TK_LBRACKET; break;
			case ']': kind = TK_RBRACKET; break;
			case ';': kind = TK_SEMI; break;
			case ',': kind = TK_COMMA; break;
			case '.': kind = TK_DOT; break;
			case ':': kind = TK_COLON; break;
			case '?': kind = TK_QUESTION; break;
			case '+': kind = TK_PLUS; break;
			case '-': kind = TK_MINUS; break;
			case '*': kind = TK_STAR; break;
			case '/': kind = TK_SLASH; break;
			case '%': kind = TK_PERCENT; break;
			case '&': kind = TK_AMP; break;
			case '|': kind = TK_PIPE; break;
			case '^': kind = TK_CARET; break;
			case '~': kind = TK_TILDE; break;
			case '!': kind = TK_BANG; break;
			case '=': kind = TK_ASSIGN; break;
			case '<': kind = TK_LT; break;
			case '>': kind = TK_GT; break;
			default:
				set_error_line(line, "unexpected character");
				return;
			}
		}
		add_token(kind, line, src + i, adv, 0);
		i += (u64)adv;
	}
	add_token(TK_EOF, line, src, 0, 0);
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------
static int tk(void) {
	return tokens[tok_pos].kind;
}
static int peekk(int n) {
	int p = tok_pos + n;
	return p < ntok ? tokens[p].kind : TK_EOF;
}
static Token *cur_token(void) {
	return &tokens[tok_pos];
}
static int consume(int kind) {
	if (tk() == kind) {
		tok_pos++;
		return 1;
	}
	return 0;
}
static int expect(int kind, const char *msg) {
	if (tk() == kind) {
		tok_pos++;
		return 1;
	}
	set_error_line(cur_token()->line, msg);
	return 0;
}

static int is_type_start(int k) {
	return k == TK_VOID || k == TK_CHAR || k == TK_SHORT || k == TK_INT ||
	       k == TK_LONG || k == TK_UNSIGNED || k == TK_SIGNED ||
	       k == TK_CONST || k == TK_STATIC || k == TK_EXTERN;
}

static char *copy_name(const Token *t) {
	static char empty_name[1] = { 0 };
	char *p = (char *)cc_arena_alloc((u64)t->len + 1);
	if (!p)
		return empty_name;
	if (t->len) memcpy(p, t->ptr, (size_t)t->len);
	p[t->len] = 0;
	return p;
}

static int names_equal(const char *a, int alen, const char *b) {
	int i = 0;
	while (b[i]) {
		if (i >= alen || a[i] != b[i]) return 0;
		i++;
	}
	return i == alen;
}

static Symbol *new_symbol(const char *name, int len, int is_global) {
	static Symbol oom_sym = { "", 0, &ty_int, &ty_long, 0, 0, 1, 0, 0, 0, 0, 0 };
	Symbol *s = (Symbol *)cc_arena_alloc(sizeof(Symbol));
	if (!s)
		return &oom_sym;
	s->name = (char *)cc_arena_alloc((u64)len + 1);
	if (!s->name)
		return &oom_sym;
	memcpy(s->name, name, (size_t)len);
	s->name[len] = 0;
	s->name_len = len;
	s->is_global = is_global;
	if (is_global) {
		s->next = global_syms;
		global_syms = s;
	} else {
		s->next = local_syms;
		local_syms = s;
	}
	return s;
}

static Symbol *find_global(const char *name, int len) {
	for (Symbol *s = global_syms; s; s = s->next)
		if (names_equal(name, len, s->name))
			return s;
	return 0;
}

static Symbol *find_local(const char *name, int len) {
	for (Symbol *s = local_syms; s; s = s->next)
		if (names_equal(name, len, s->name))
			return s;
	return 0;
}

static Symbol *get_or_create_func(const char *name, int len) {
	Symbol *s = find_global(name, len);
	if (s) return s;
	s = new_symbol(name, len, 1);
	s->is_function = 1;
	s->ret_type = &ty_long;
	return s;
}

static void add_builtin(const char *name, int builtin, Type *ret) {
	int len = (int)strlen(name);
	Symbol *s = new_symbol(name, len, 1);
	s->is_function = 1;
	s->is_defined = 1;
	s->is_builtin = 1;
	s->builtin = builtin;
	s->ret_type = ret;
	s->type = ret;
}

static Type *parse_declspec(void) {
	int is_unsigned = 0, is_long = 0, saw_char = 0, saw_void = 0, saw_int = 0, saw_short = 0;
	for (;;) {
		int k = tk();
		if (k == TK_UNSIGNED) { is_unsigned = 1; tok_pos++; }
		else if (k == TK_SIGNED) { tok_pos++; }
		else if (k == TK_LONG) { is_long = 1; tok_pos++; }
		else if (k == TK_SHORT) { saw_short = 1; tok_pos++; }
		else if (k == TK_INT) { saw_int = 1; tok_pos++; }
		else if (k == TK_CHAR) { saw_char = 1; tok_pos++; }
		else if (k == TK_VOID) { saw_void = 1; tok_pos++; }
		else if (k == TK_CONST || k == TK_STATIC || k == TK_EXTERN) { tok_pos++; }
		else break;
	}
	if (saw_void && !saw_char && !saw_int && !is_long) return &ty_void;
	if (saw_char) return is_unsigned ? &ty_uchar : &ty_char;
	if (is_long) return is_unsigned ? &ty_ulong : &ty_long;
	(void)saw_short; (void)saw_int;
	return is_unsigned ? &ty_uint : &ty_int;
}

static Type *parse_type_name(void) {
	Type *t = parse_declspec();
	while (tk() == TK_STAR) {
		tok_pos++;
		t = ptr_to(t);
	}
	return t;
}

static Type *parse_array_suffix(Type *base) {
	if (tk() != TK_LBRACKET)
		return base;
	tok_pos++;
	int len = 0;
	if (tk() == TK_NUM) {
		len = (int)cur_token()->val;
		tok_pos++;
	}
	if (!expect(TK_RBRACKET, "expected ']'"))
		return base;
	if (len <= 0)
		len = 1;
	return array_of(base, len);
}

static Node *new_node(int kind, int line) {
	static Node oom_node;
	(void)line;
	Node *n = (Node *)cc_arena_alloc(sizeof(Node));
	if (!n) {
		memset(&oom_node, 0, sizeof(oom_node));
		n = &oom_node;
	}
	n->kind = kind;
	n->type = &ty_int;
	return n;
}

static Node *new_num(u64 val, Type *type) {
	Node *n = new_node(ND_NUM, cur_token()->line);
	n->val = val;
	n->type = type;
	return n;
}

static Node *new_var(Symbol *sym) {
	Node *n = new_node(ND_VAR, cur_token()->line);
	n->sym = sym;
	n->type = sym->type;
	return n;
}

static Node *stmt_expr(Node *e) {
	Node *n = new_node(ND_EXPR_STMT, cur_token()->line);
	n->lhs = e;
	return n;
}

static void append_node(Node **head, Node **tail, Node *n) {
	if (!n) return;
	n->next = 0;
	if (!*head) *head = n;
	else (*tail)->next = n;
	*tail = n;
}

static Type *promote_type(Type *t) {
	if (!t) return &ty_int;
	t = decay_type(t);
	if (t->kind == TY_CHAR)
		return &ty_int;
	return t;
}

static int type_rank(Type *t) {
	return t->kind == TY_LONG ? 2 : 1;
}

static Type *usual_type(Type *a, Type *b) {
	a = promote_type(a);
	b = promote_type(b);
	if (!is_integer(a) || !is_integer(b)) {
		if (a->kind == TY_PTR) return a;
		if (b->kind == TY_PTR) return b;
		return &ty_long;
	}
	int ra = type_rank(a);
	int rb = type_rank(b);
	if (ra > rb) return a; // long can represent all unsigned int values
	if (rb > ra) return b;
	if (a->is_unsigned) return a;
	if (b->is_unsigned) return b;
	return a;
}

static Node *make_binary(int kind, Node *lhs, Node *rhs) {
	Node *n = new_node(kind, cur_token()->line);
	n->lhs = lhs;
	n->rhs = rhs;
	if (had_error || !lhs || !rhs || !lhs->type || !rhs->type) {
		n->type = &ty_int;
		return n;
	}
	Type *lt = decay_type(lhs->type);
	Type *rt = decay_type(rhs->type);
	switch (kind) {
	case ND_ADD:
		if (is_ptr_like(lt) && is_integer(rt)) n->type = lt;
		else if (is_integer(lt) && is_ptr_like(rt)) n->type = rt;
		else n->type = usual_type(lt, rt);
		break;
	case ND_SUB:
		if (is_ptr_like(lt) && is_integer(rt)) n->type = lt;
		else if (is_ptr_like(lt) && is_ptr_like(rt)) n->type = &ty_long;
		else n->type = usual_type(lt, rt);
		break;
	case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_GT: case ND_GE:
	case ND_LOGAND: case ND_LOGOR:
		n->type = &ty_int;
		break;
	case ND_SHL: case ND_SHR:
		n->type = promote_type(lt);
		break;
	default:
		n->type = usual_type(lt, rt);
		break;
	}
	return n;
}

static int is_lvalue(Node *n) {
	if (!n) return 0;
	if (n->kind == ND_VAR) return n->type && n->type->kind != TY_ARRAY;
	if (n->kind == ND_DEREF) return n->type && n->type->kind != TY_ARRAY;
	return 0;
}

static Node *parse_assign(void);
static Node *parse_expr(void);
static Node *parse_unary(void);
static Node *parse_conditional(void);

static Node *parse_primary(void) {
	if (had_error) return new_node(ND_NULL, cur_token()->line);
	int k = tk();
	if (k == TK_NUM) {
		u64 v = cur_token()->val;
		Type *nt = &ty_int;
		switch (cur_token()->lit_type) {
		case LT_UINT: nt = &ty_uint; break;
		case LT_LONG: nt = &ty_long; break;
		case LT_ULONG: nt = &ty_ulong; break;
		default: nt = &ty_int; break;
		}
		tok_pos++;
		return new_num(v, nt);
	}
	if (k == TK_STR) {
		u64 start = data_len;
		while (tk() == TK_STR && !had_error) {
			Token *t = cur_token();
			if (data_len + (u64)t->len + 1 > CC_MAX_DATA) {
				set_error("data segment too large");
				return new_node(ND_NULL, t->line);
			}
			memcpy(data_buf + data_len, str_pool + t->val, (size_t)t->len);
			data_len += (u64)t->len;
			tok_pos++;
		}
		if (data_len >= CC_MAX_DATA) {
			set_error("data segment too large");
			return new_node(ND_NULL, cur_token()->line);
		}
		data_buf[data_len++] = 0;
		int str_len = (int)(data_len - start);
		Node *n = new_node(ND_STR, cur_token()->line);
		n->val = start;
		n->type = array_of(&ty_char, str_len);
		return n;
	}
	if (k == TK_LPAREN) {
		tok_pos++;
		Node *n = parse_expr();
		expect(TK_RPAREN, "expected ')'");
		return n;
	}
	if (k == TK_IDENT) {
		Token *t = cur_token();
		tok_pos++;
		Symbol *s = find_local(t->ptr, t->len);
		if (!s) s = find_global(t->ptr, t->len);
		if (!s) {
			if (tk() == TK_LPAREN) {
				s = get_or_create_func(t->ptr, t->len);
			} else {
				set_error_line(t->line, "undefined identifier");
				return new_node(ND_NULL, t->line);
			}
		}
		if (s->is_function && tk() != TK_LPAREN) {
			set_error_line(t->line, "function used without call");
			return new_node(ND_NULL, t->line);
		}
		return new_var(s);
	}
	if (k == TK_RPAREN || k == TK_SEMI || k == TK_EOF) {
		set_error_line(cur_token()->line, "expected expression");
		return new_node(ND_NULL, cur_token()->line);
	}
	set_error_line(cur_token()->line, "unexpected token in expression");
	tok_pos++;
	return new_node(ND_NULL, cur_token()->line);
}

static Node *parse_postfix(void) {
	Node *node = parse_primary();
	while (!had_error) {
		if (tk() == TK_LPAREN) {
			if (node->kind != ND_VAR || !node->sym || !node->sym->is_function) {
				set_error_line(cur_token()->line, "called object is not a function");
				break;
			}
			Symbol *fn = node->sym;
			tok_pos++;
			Node *args = 0, *tail = 0;
			int argc = 0;
			if (tk() != TK_RPAREN) {
				for (;;) {
					Node *arg = parse_assign();
					argc++;
					if (argc > CC_MAX_ARGS) {
						set_error_line(cur_token()->line, "too many arguments");
						break;
					}
					append_node(&args, &tail, arg);
					if (!consume(TK_COMMA))
						break;
				}
			}
			expect(TK_RPAREN, "expected ')' after arguments");
			Node *call = new_node(ND_CALL, cur_token()->line);
			call->sym = fn;
			call->lhs = args;
			call->val = (u64)argc;
			call->type = fn->ret_type ? fn->ret_type : &ty_long;
			node = call;
			continue;
		}
		if (tk() == TK_LBRACKET) {
			tok_pos++;
			Node *idx = parse_expr();
			expect(TK_RBRACKET, "expected ']'");
			Type *bt = decay_type(node->type);
			if (!is_ptr_like(bt)) {
				set_error_line(cur_token()->line, "subscripted value is not a pointer or array");
				break;
			}
			Node *add = make_binary(ND_ADD, node, idx);
			add->type = bt;
			Node *d = new_node(ND_DEREF, cur_token()->line);
			d->lhs = add;
			d->type = bt->base;
			node = d;
			continue;
		}
		if (tk() == TK_INC || tk() == TK_DEC) {
			int kind = tk() == TK_INC ? ND_POSTINC : ND_POSTDEC;
			tok_pos++;
			if (!is_lvalue(node)) {
				set_error_line(cur_token()->line, "operand is not assignable");
				break;
			}
			Node *n = new_node(kind, cur_token()->line);
			n->lhs = node;
			n->type = node->type;
			node = n;
			continue;
		}
		if (tk() == TK_DOT || tk() == TK_ARROW) {
			set_error_line(cur_token()->line, "struct/union members are not supported");
			break;
		}
		break;
	}
	return node;
}

static Node *parse_unary(void) {
	if (had_error) return new_node(ND_NULL, cur_token()->line);
	int line = cur_token()->line;
	if (tk() == TK_PLUS) {
		tok_pos++;
		Node *child = parse_unary();
		if (child && child->type && is_integer(child->type) &&
		    child->type->kind == TY_CHAR) {
			Node *n = new_node(ND_CAST, line);
			n->lhs = child;
			n->type = &ty_int;
			return n;
		}
		return child;
	}
	if (tk() == TK_MINUS) {
		tok_pos++;
		Node *n = new_node(ND_NEG, line);
		n->lhs = parse_unary();
		n->type = promote_type(n->lhs->type);
		return n;
	}
	if (tk() == TK_BANG) {
		tok_pos++;
		Node *n = new_node(ND_NOT, line);
		n->lhs = parse_unary();
		n->type = &ty_int;
		return n;
	}
	if (tk() == TK_TILDE) {
		tok_pos++;
		Node *n = new_node(ND_BITNOT, line);
		n->lhs = parse_unary();
		n->type = promote_type(n->lhs->type);
		return n;
	}
	if (tk() == TK_STAR) {
		tok_pos++;
		Node *child = parse_unary();
		Type *ct = decay_type(child->type);
		if (!is_ptr_like(ct)) {
			set_error_line(line, "cannot dereference non-pointer");
			return new_node(ND_NULL, line);
		}
		Node *n = new_node(ND_DEREF, line);
		n->lhs = child;
		n->type = ct->base;
		return n;
	}
	if (tk() == TK_AMP) {
		tok_pos++;
		Node *child = parse_unary();
		if (!is_lvalue(child) && child->kind != ND_VAR) {
			set_error_line(line, "cannot take address of rvalue");
			return new_node(ND_NULL, line);
		}
		Node *n = new_node(ND_ADDR, line);
		n->lhs = child;
		n->type = ptr_to(child->type);
		return n;
	}
	if (tk() == TK_INC || tk() == TK_DEC) {
		int kind = tk() == TK_INC ? ND_PREINC : ND_PREDEC;
		tok_pos++;
		Node *child = parse_unary();
		if (!is_lvalue(child)) {
			set_error_line(line, "operand is not assignable");
			return new_node(ND_NULL, line);
		}
		Node *n = new_node(kind, line);
		n->lhs = child;
		n->type = child->type;
		return n;
	}
	if (tk() == TK_SIZEOF) {
		tok_pos++;
		Type *t = 0;
		if (tk() == TK_LPAREN && is_type_start(peekk(1))) {
			tok_pos++;
			t = parse_type_name();
			expect(TK_RPAREN, "expected ')' after type");
		} else {
			Node *e = parse_unary();
			t = e->type;
		}
		if (!t) t = &ty_int;
		return new_num((u64)t->size, &ty_ulong);
	}
	if (tk() == TK_LPAREN && is_type_start(peekk(1))) {
		tok_pos++;
		Type *t = parse_type_name();
		expect(TK_RPAREN, "expected ')' after cast");
		Node *child = parse_unary();
		Node *n = new_node(ND_CAST, line);
		n->lhs = child;
		n->type = t;
		return n;
	}
	return parse_postfix();
}

static int binop_kind(int k, int *prec) {
	switch (k) {
	case TK_OR_OR: *prec = 1; return ND_LOGOR;
	case TK_AND_AND: *prec = 2; return ND_LOGAND;
	case TK_PIPE: *prec = 3; return ND_BITOR;
	case TK_CARET: *prec = 4; return ND_BITXOR;
	case TK_AMP: *prec = 5; return ND_BITAND;
	case TK_EQ: *prec = 6; return ND_EQ;
	case TK_NE: *prec = 6; return ND_NE;
	case TK_LT: *prec = 7; return ND_LT;
	case TK_LE: *prec = 7; return ND_LE;
	case TK_GT: *prec = 7; return ND_GT;
	case TK_GE: *prec = 7; return ND_GE;
	case TK_SHL: *prec = 8; return ND_SHL;
	case TK_SHR: *prec = 8; return ND_SHR;
	case TK_PLUS: *prec = 9; return ND_ADD;
	case TK_MINUS: *prec = 9; return ND_SUB;
	case TK_STAR: *prec = 10; return ND_MUL;
	case TK_SLASH: *prec = 10; return ND_DIV;
	case TK_PERCENT: *prec = 10; return ND_MOD;
	default: *prec = 0; return 0;
	}
}

static Node *parse_binary(int min_prec) {
	Node *lhs = parse_unary();
	while (!had_error) {
		int prec = 0;
		int op = binop_kind(tk(), &prec);
		if (!op || prec < min_prec)
			break;
		tok_pos++;
		Node *rhs = parse_binary(prec + 1);
		if (had_error)
			return lhs;
		lhs = make_binary(op, lhs, rhs);
	}
	return lhs;
}

static Node *parse_conditional(void) {
	Node *cond = parse_binary(1);
	if (tk() == TK_QUESTION && !had_error) {
		tok_pos++;
		Node *then_n = parse_expr();
		expect(TK_COLON, "expected ':' in conditional expression");
		Node *else_n = parse_conditional();
		Node *n = new_node(ND_COND, cur_token()->line);
		n->cond = cond;
		n->lhs = then_n;
		n->rhs = else_n;
		Type *tt = decay_type(then_n->type);
		Type *et = decay_type(else_n->type);
		if (is_ptr_like(tt)) n->type = tt;
		else if (is_ptr_like(et)) n->type = et;
		else n->type = usual_type(tt, et);
		return n;
	}
	return cond;
}

static Node *parse_assign(void) {
	Node *lhs = parse_conditional();
	int op = 0;
	switch (tk()) {
	case TK_ASSIGN: op = 0; break;
	case TK_PLUS_ASSIGN: op = ND_ADD; break;
	case TK_MINUS_ASSIGN: op = ND_SUB; break;
	case TK_STAR_ASSIGN: op = ND_MUL; break;
	case TK_SLASH_ASSIGN: op = ND_DIV; break;
	case TK_PERCENT_ASSIGN: op = ND_MOD; break;
	case TK_AMP_ASSIGN: op = ND_BITAND; break;
	case TK_PIPE_ASSIGN: op = ND_BITOR; break;
	case TK_CARET_ASSIGN: op = ND_BITXOR; break;
	case TK_SHL_ASSIGN: op = ND_SHL; break;
	case TK_SHR_ASSIGN: op = ND_SHR; break;
	default: return lhs;
	}
	tok_pos++;
	Node *rhs = parse_assign();
	if (!is_lvalue(lhs)) {
		set_error_line(cur_token()->line, "left side of assignment is not assignable");
		return new_node(ND_NULL, cur_token()->line);
	}
	Node *n = new_node(ND_ASSIGN, cur_token()->line);
	n->lhs = lhs;
	n->rhs = rhs;
	n->val = (u64)op;
	n->type = lhs->type;
	return n;
}

static Node *parse_expr(void) {
	Node *n = parse_assign();
	while (tk() == TK_COMMA && !had_error) {
		tok_pos++;
		Node *rhs = parse_assign();
		Node *c = new_node(ND_COMMA, cur_token()->line);
		c->lhs = n;
		c->rhs = rhs;
		c->type = rhs->type;
		n = c;
	}
	return n;
}

// Local variable allocation (frame_offset = bytes below RBP).
static Symbol *alloc_local_sym(const char *name, int len, Type *type) {
	Symbol *s = new_symbol(name, len, 0);
	s->type = type;
	int size = type->size;
	if (size <= 0) size = 1;
	int align = size >= 8 ? 8 : (size >= 4 ? 4 : 1);
	int off = cur_func ? cur_func->frame_size : 0;
	off = (off + align - 1) / align * align;
	off += size;
	cur_func->frame_size = off;
	s->offset = off;
	return s;
}

static Node *parse_local_decl(void) {
	Type *base = parse_declspec();
	Node *head = 0, *tail = 0;
	for (;;) {
		if (had_error) break;
		Type *t = base;
		while (tk() == TK_STAR) { tok_pos++; t = ptr_to(t); }
		if (tk() != TK_IDENT) {
			set_error_line(cur_token()->line, "expected variable name");
			break;
		}
		Token *id = cur_token();
		tok_pos++;
		t = parse_array_suffix(t);
		Symbol *sym = alloc_local_sym(id->ptr, id->len, t);
		if (tk() == TK_ASSIGN) {
			tok_pos++;
			if (t->kind == TY_ARRAY) {
				set_error_line(id->line, "array initializers are not supported");
				break;
			}
			Node *init = parse_assign();
			Node *var = new_var(sym);
			Node *asn = new_node(ND_ASSIGN, id->line);
			asn->lhs = var;
			asn->rhs = init;
			asn->type = t;
			append_node(&head, &tail, stmt_expr(asn));
		}
		if (tk() == TK_COMMA) {
			tok_pos++;
			continue;
		}
		expect(TK_SEMI, "expected ';' after declaration");
		break;
	}
	if (!head) return new_node(ND_NULL, cur_token()->line);
	Node *blk = new_node(ND_BLOCK, cur_token()->line);
	blk->body = head;
	return blk;
}

static Node *parse_stmt(void);
static Node *parse_compound(void) {
	int line = cur_token()->line;
	expect(TK_LBRACE, "expected '{'");
	Symbol *saved_locals = local_syms;
	Node *head = 0, *tail = 0;
	while (tk() != TK_RBRACE && tk() != TK_EOF && !had_error) {
		Node *s = parse_stmt();
		append_node(&head, &tail, s);
	}
	expect(TK_RBRACE, "expected '}'");
	local_syms = saved_locals;
	Node *n = new_node(ND_BLOCK, line);
	n->body = head;
	return n;
}

static Node *parse_stmt(void) {
	if (had_error) return new_node(ND_NULL, cur_token()->line);
	int line = cur_token()->line;
	int k = tk();
	if (k == TK_LBRACE)
		return parse_compound();
	if (k == TK_SEMI) {
		tok_pos++;
		return new_node(ND_NULL, line);
	}
	if (is_type_start(k))
		return parse_local_decl();
	if (k == TK_IF) {
		tok_pos++;
		expect(TK_LPAREN, "expected '(' after if");
		Node *cond = parse_expr();
		expect(TK_RPAREN, "expected ')' after if condition");
		Node *then_s = parse_stmt();
		Node *else_s = 0;
		if (consume(TK_ELSE))
			else_s = parse_stmt();
		Node *n = new_node(ND_IF, line);
		n->cond = cond;
		n->lhs = then_s;
		n->rhs = else_s;
		return n;
	}
	if (k == TK_WHILE) {
		tok_pos++;
		expect(TK_LPAREN, "expected '(' after while");
		Node *cond = parse_expr();
		expect(TK_RPAREN, "expected ')' after while condition");
		Node *body = parse_stmt();
		Node *n = new_node(ND_WHILE, line);
		n->cond = cond;
		n->body = body;
		return n;
	}
	if (k == TK_DO) {
		tok_pos++;
		Node *body = parse_stmt();
		expect(TK_WHILE, "expected 'while' after do body");
		expect(TK_LPAREN, "expected '(' after while");
		Node *cond = parse_expr();
		expect(TK_RPAREN, "expected ')' after while condition");
		expect(TK_SEMI, "expected ';' after do-while");
		Node *n = new_node(ND_DO, line);
		n->body = body;
		n->cond = cond;
		return n;
	}
	if (k == TK_FOR) {
		tok_pos++;
		expect(TK_LPAREN, "expected '(' after for");
		Symbol *saved_locals = local_syms;
		Node *init = 0;
		if (tk() == TK_SEMI) {
			tok_pos++;
		} else if (is_type_start(tk())) {
			init = parse_local_decl();
		} else {
			Node *e = parse_expr();
			init = stmt_expr(e);
			expect(TK_SEMI, "expected ';' after for initializer");
		}
		Node *cond = 0;
		if (tk() != TK_SEMI)
			cond = parse_expr();
		expect(TK_SEMI, "expected ';' after for condition");
		Node *inc = 0;
		if (tk() != TK_RPAREN)
			inc = parse_expr();
		expect(TK_RPAREN, "expected ')' after for clauses");
		Node *body = parse_stmt();
		local_syms = saved_locals;
		Node *n = new_node(ND_FOR, line);
		n->lhs = init;
		n->cond = cond;
		n->rhs = inc;
		n->body = body;
		return n;
	}
	if (k == TK_RETURN) {
		tok_pos++;
		Node *e = 0;
		if (tk() != TK_SEMI)
			e = parse_expr();
		expect(TK_SEMI, "expected ';' after return");
		if (e && cur_func && cur_func->sym && cur_func->sym->ret_type &&
		    cur_func->sym->ret_type->kind != TY_VOID) {
			Node *cast = new_node(ND_CAST, line);
			cast->lhs = e;
			cast->type = cur_func->sym->ret_type;
			e = cast;
		}
		Node *n = new_node(ND_RETURN, line);
		n->lhs = e;
		return n;
	}
	if (k == TK_BREAK) {
		tok_pos++;
		expect(TK_SEMI, "expected ';' after break");
		return new_node(ND_BREAK, line);
	}
	if (k == TK_CONTINUE) {
		tok_pos++;
		expect(TK_SEMI, "expected ';' after continue");
		return new_node(ND_CONTINUE, line);
	}
	if (k == TK_ELSE) {
		set_error_line(line, "unexpected 'else'");
		tok_pos++;
		return new_node(ND_NULL, line);
	}
	Node *e = parse_expr();
	expect(TK_SEMI, "expected ';' after expression");
	return stmt_expr(e);
}

static void append_global_init(Node *n) {
	if (!n) return;
	append_node(&global_inits, &global_inits_tail, n);
}

// Parse function parameters after '(' has been consumed.
// Returns 1 if a function definition body was parsed, 0 for a prototype.
static int parse_function(Symbol *sym, Type *ret_type, int line) {
	Type *ptypes[CC_MAX_PARAMS];
	char *pnames[CC_MAX_PARAMS];
	int pnamelens[CC_MAX_PARAMS];
	int pcount = 0;
	if (tk() != TK_RPAREN) {
		if (tk() == TK_VOID && peekk(1) == TK_RPAREN) {
			tok_pos += 2;
		} else {
			for (;;) {
				if (pcount >= CC_MAX_PARAMS) {
					set_error_line(line, "too many parameters");
					return 0;
				}
				Type *pt = parse_declspec();
				while (tk() == TK_STAR) { tok_pos++; pt = ptr_to(pt); }
				char *pname = 0;
				int pnlen = 0;
				if (tk() == TK_IDENT) {
					Token *nt = cur_token();
					tok_pos++;
					pname = copy_name(nt);
					pnlen = nt->len;
				}
				if (tk() == TK_LBRACKET) {
					// Array parameter decays to pointer (adding a level even
					// when the element type is already a pointer).
					tok_pos++;
					if (tk() == TK_NUM) tok_pos++;
					expect(TK_RBRACKET, "expected ']'");
					pt = ptr_to(pt);
				}
				ptypes[pcount] = pt;
				pnames[pcount] = pname;
				pnamelens[pcount] = pnlen;
				pcount++;
				if (!consume(TK_COMMA))
					break;
				if (tk() == TK_ELLIPSIS) {
					set_error_line(line, "variadic functions are not supported");
					tok_pos++;
					break;
				}
			}
			expect(TK_RPAREN, "expected ')' after parameters");
		}
	} else {
		tok_pos++; // consume ')'
	}

	sym->is_function = 1;
	sym->is_global = 1;
	sym->ret_type = ret_type;
	sym->type = ret_type;

	if (tk() != TK_LBRACE) {
		// Prototype.
		if (tk() == TK_SEMI) {
			tok_pos++;
		} else if (tk() == TK_COMMA) {
			while (tk() != TK_SEMI && tk() != TK_EOF) tok_pos++;
			if (tk() == TK_SEMI) tok_pos++;
		} else {
			set_error_line(cur_token()->line, "expected function body or ';'");
		}
		return 0;
	}
	if (sym->is_defined) {
		set_error_line(line, "function redefined");
		return 0;
	}

	Function *fn = (Function *)cc_arena_alloc(sizeof(Function));
	if (!fn)
		return 0;
	fn->sym = sym;
	fn->param_count = pcount;
	fn->is_init = 0;
	cur_func = fn;
	local_syms = 0;
	for (int i = 0; i < pcount; i++) {
		if (!pnames[i]) {
			set_error_line(line, "parameter name required in function definition");
			break;
		}
		Symbol *ps = alloc_local_sym(pnames[i], pnamelens[i], ptypes[i]);
		fn->params[i] = ps;
	}
	fn->body = parse_compound();
	fn->frame_size = cur_func->frame_size;
	sym->is_defined = 1;
	fn->next = funcs;
	funcs = fn;
	cur_func = 0;
	local_syms = 0;
	return 1;
}

static void parse_program(void) {
	// Pre-create the two entry symbols so the startup stub can reference them.
	init_sym = new_symbol("__init", 6, 1);
	init_sym->is_function = 1;
	init_sym->ret_type = &ty_void;
	init_sym->is_defined = 1;
	main_sym = new_symbol("main", 4, 1);
	main_sym->is_function = 1;
	main_sym->ret_type = &ty_int;

	add_builtin("b_input", BI_B_INPUT, &ty_ulong);
	add_builtin("b_output", BI_B_OUTPUT, &ty_void);
	add_builtin("b_net_tx", BI_B_NET_TX, &ty_void);
	add_builtin("b_net_rx", BI_B_NET_RX, &ty_ulong);
	add_builtin("b_nvs_read", BI_B_NVS_READ, &ty_ulong);
	add_builtin("b_nvs_write", BI_B_NVS_WRITE, &ty_ulong);
	add_builtin("b_system", BI_B_SYSTEM, &ty_ulong);
	add_builtin("puts", BI_PUTS, &ty_int);
	add_builtin("putchar", BI_PUTCHAR, &ty_int);
	add_builtin("strlen", BI_STRLEN, &ty_ulong);

	while (tk() != TK_EOF && !had_error) {
		Type *base = parse_declspec();
		if (had_error) break;
		if (tk() == TK_SEMI) { tok_pos++; continue; }
		for (;;) {
			if (had_error) break;
			Type *t = base;
			while (tk() == TK_STAR) { tok_pos++; t = ptr_to(t); }
			if (tk() != TK_IDENT) {
				set_error_line(cur_token()->line, "expected declarator name");
				break;
			}
			Token *id = cur_token();
			tok_pos++;
			if (tk() == TK_LPAREN) {
				tok_pos++;
				Symbol *sym = find_global(id->ptr, id->len);
				if (!sym) sym = new_symbol(id->ptr, id->len, 1);
				if (sym && sym->is_builtin) {
					set_error_line(id->line, "cannot redefine builtin");
					break;
				}
				parse_function(sym, t, id->line);
				break;
			}
			t = parse_array_suffix(t);
			Symbol *sym = find_global(id->ptr, id->len);
			if (!sym) sym = new_symbol(id->ptr, id->len, 1);
			sym->type = t;
			sym->is_function = 0;
			sym->is_global = 1;
			int size = t->size;
			if (size <= 0) size = 1;
			int align = size >= 8 ? 8 : (size >= 4 ? 4 : 1);
			bss_size = (bss_size + align - 1) / align * align;
			sym->offset = bss_size;
			bss_size += size;

			if (tk() == TK_ASSIGN) {
				tok_pos++;
				if (t->kind == TY_ARRAY) {
					set_error_line(id->line, "array initializers are not supported");
					break;
				}
				Node *init = parse_assign();
				Node *var = new_var(sym);
				Node *asn = new_node(ND_ASSIGN, id->line);
				asn->lhs = var;
				asn->rhs = init;
				asn->type = t;
				append_global_init(stmt_expr(asn));
			}
			if (tk() == TK_COMMA) {
				tok_pos++;
				continue;
			}
			expect(TK_SEMI, "expected ';' after global declaration");
			break;
		}
	}

	// Build synthetic __init function from global initializers.
	Function *initf = (Function *)cc_arena_alloc(sizeof(Function));
	if (!initf)
		return;
	initf->sym = init_sym;
	initf->is_init = 1;
	initf->body = new_node(ND_BLOCK, 0);
	initf->body->body = global_inits;
	initf->frame_size = 0;
	initf->next = funcs;
	funcs = initf;
}

// ---------------------------------------------------------------------------
// Machine code emitter and code generation
// ---------------------------------------------------------------------------
static void emit8(u8 b) {
	if (code_len >= CC_MAX_CODE) { set_error("generated code too large"); return; }
	code_buf[code_len++] = b;
}
static void emit_bytes(const u8 *b, int n) {
	for (int i = 0; i < n; i++) emit8(b[i]);
}
static void emit32(u32 v) {
	emit8((u8)v); emit8((u8)(v >> 8)); emit8((u8)(v >> 16)); emit8((u8)(v >> 24));
}
static void emit64(u64 v) {
	for (int i = 0; i < 8; i++) emit8((u8)(v >> (i * 8)));
}
static void add_fixup(int pos, int kind, int target, Symbol *sym) {
	if (fixup_count >= CC_MAX_FIXUPS) { set_error("too many relocations"); return; }
	Fixup *f = &fixups[fixup_count++];
	f->pos = pos; f->kind = kind; f->target = target; f->sym = sym;
}
static void emit_mov_r64_imm64(int reg, u64 val) {
	if (reg >= 8) { emit8(0x49); emit8((u8)(0xB8 + (reg - 8))); }
	else { emit8(0x48); emit8((u8)(0xB8 + reg)); }
	emit64(val);
}
static void emit_mov_rax_abs(int kind, int target) {
	emit8(0x48); emit8(0xB8);
	int pos = (int)code_len;
	emit64(0);
	add_fixup(pos, kind, target, 0);
}
static int new_label(void) {
	if (label_count >= CC_MAX_LABELS) { set_error("too many labels"); return 0; }
	int id = label_count++;
	label_off[id] = -1;
	return id;
}
static void bind_label(int id) {
	if (id >= 0 && id < label_count) label_off[id] = (int)code_len;
}
static void emit_jmp_label(int label) {
	emit8(0xE9);
	int pos = (int)code_len;
	emit32(0);
	add_fixup(pos, FIX_LABEL, label, 0);
}
static void emit_jcc_label(int cc, int label) {
	emit8(0x0F); emit8((u8)cc);
	int pos = (int)code_len;
	emit32(0);
	add_fixup(pos, FIX_LABEL, label, 0);
}
static void emit_call_sym(Symbol *sym) {
	emit8(0xE8);
	int pos = (int)code_len;
	emit32(0);
	add_fixup(pos, FIX_SYM, 0, sym);
}
static void emit_test_rax(void) {
	emit8(0x48); emit8(0x85); emit8(0xC0);
}
static void emit_xor_eax(void) {
	emit8(0x31); emit8(0xC0);
}
static void emit_mov_eax_one(void) {
	emit8(0xB8); emit32(1);
}

static void emit_local_addr(Symbol *s) {
	int disp = -s->offset;
	emit8(0x48); emit8(0x8D); emit8(0x85); emit32((u32)disp);
}
static void emit_load_from_rax(Type *t) {
	if (t->kind == TY_CHAR) {
		if (t->is_unsigned) emit_bytes((const u8 *)"\x0f\xb6\x00", 3);
		else emit_bytes((const u8 *)"\x48\x0f\xbe\x00", 4);
	} else if (t->kind == TY_INT) {
		if (t->is_unsigned) emit_bytes((const u8 *)"\x8b\x00", 2);
		else emit_bytes((const u8 *)"\x48\x63\x00", 3);
	} else {
		emit_bytes((const u8 *)"\x48\x8b\x00", 3);
	}
}
// Normalize the value in RAX to the canonical 64-bit representation of type t
// (sign-extended for signed types, zero-extended for unsigned types).
static void emit_normalize_rax(Type *t) {
	if (!t) return;
	if (t->kind == TY_CHAR) {
		if (t->is_unsigned) emit_bytes((const u8 *)"\x0f\xb6\xc0", 3);
		else emit_bytes((const u8 *)"\x48\x0f\xbe\xc0", 4);
	} else if (t->kind == TY_INT) {
		if (t->is_unsigned) emit_bytes((const u8 *)"\x89\xc0", 2);
		else emit_bytes((const u8 *)"\x48\x63\xc0", 3);
	}
}
// Store value in RAX through address in RDI.
static void emit_store_to_rdi(Type *t) {
	if (t->kind == TY_CHAR) emit_bytes((const u8 *)"\x88\x07", 2);
	else if (t->kind == TY_INT) emit_bytes((const u8 *)"\x89\x07", 2);
	else emit_bytes((const u8 *)"\x48\x89\x07", 3);
	emit_normalize_rax(t);
}
// Store value in RAX to local [rbp - off].
static void emit_store_to_local(Type *t, int off) {
	u32 disp = (u32)(-off);
	if (t->kind == TY_CHAR) { emit8(0x88); emit8(0x85); emit32(disp); }
	else if (t->kind == TY_INT) { emit8(0x89); emit8(0x85); emit32(disp); }
	else { emit8(0x48); emit8(0x89); emit8(0x85); emit32(disp); }
}
static void emit_load_from_rbp_disp(u32 disp) {
	emit8(0x48); emit8(0x8B); emit8(0x85); emit32(disp);
}

static int cg_epilogue_label;
static int loop_break[CC_MAX_LOOPS];
static int loop_continue[CC_MAX_LOOPS];
static int loop_depth;

static void gen_expr(Node *n);
static void gen_stmt(Node *n);

static void gen_addr(Node *n) {
	if (!n || had_error) return;
	if (n->kind == ND_VAR) {
		Symbol *s = n->sym;
		if (s->is_global) {
			emit_mov_rax_abs(FIX_BSS, s->offset);
		} else {
			emit_local_addr(s);
		}
		return;
	}
	if (n->kind == ND_DEREF) {
		gen_expr(n->lhs);
		return;
	}
	set_error_line(cur_token()->line, "expression is not an lvalue");
}

// Rhs in RAX, Lhs in RDI, result in RAX.
static void emit_binary_op(int op, Type *type) {
	switch (op) {
	case ND_ADD:
		emit_bytes((const u8 *)"\x48\x01\xf8", 3); // add rax, rdi
		break;
	case ND_SUB:
		emit_bytes((const u8 *)"\x48\x29\xc7", 3); // sub rdi, rax
		emit_bytes((const u8 *)"\x48\x89\xf8", 3); // mov rax, rdi
		break;
	case ND_MUL:
		emit_bytes((const u8 *)"\x48\x0f\xaf\xc7", 4); // imul rax, rdi
		break;
	case ND_DIV:
	case ND_MOD:
		emit_bytes((const u8 *)"\x48\x89\xc1", 3); // mov rcx, rax
		emit_bytes((const u8 *)"\x48\x89\xf8", 3); // mov rax, rdi
		if (type && type->is_unsigned) {
			emit_bytes((const u8 *)"\x31\xd2", 2); // xor edx, edx
			emit_bytes((const u8 *)"\x48\xf7\xf1", 3); // div rcx
		} else {
			emit_bytes((const u8 *)"\x48\x99", 2); // cqo
			emit_bytes((const u8 *)"\x48\xf7\xf9", 3); // idiv rcx
		}
		if (op == ND_MOD)
			emit_bytes((const u8 *)"\x48\x89\xd0", 3); // mov rax, rdx
		break;
	case ND_BITAND:
		emit_bytes((const u8 *)"\x48\x21\xf8", 3); // and rax, rdi
		break;
	case ND_BITOR:
		emit_bytes((const u8 *)"\x48\x09\xf8", 3); // or rax, rdi
		break;
	case ND_BITXOR:
		emit_bytes((const u8 *)"\x48\x31\xf8", 3); // xor rax, rdi
		break;
	case ND_SHL:
	case ND_SHR:
		emit_bytes((const u8 *)"\x48\x89\xc1", 3); // mov rcx, rax
		emit_bytes((const u8 *)"\x48\x89\xf8", 3); // mov rax, rdi
		if (op == ND_SHL)
			emit_bytes((const u8 *)"\x48\xd3\xe0", 3); // shl rax, cl
		else if (type && type->is_unsigned)
			emit_bytes((const u8 *)"\x48\xd3\xe8", 3); // shr rax, cl
		else
			emit_bytes((const u8 *)"\x48\xd3\xf8", 3); // sar rax, cl
		break;
	default:
		break;
	}
}

static void emit_scale_rax(int size) {
	if (size <= 1) return;
	if (size <= 127) {
		emit_bytes((const u8 *)"\x48\x6b\xc0", 3); // imul rax, rax, imm8
		emit8((u8)size);
	} else {
		emit_bytes((const u8 *)"\x48\x69\xc0", 3); // imul rax, rax, imm32
		emit32((u32)size);
	}
}

static int builtin_arity(int builtin) {
	switch (builtin) {
	case BI_B_INPUT: return 0;
	case BI_B_OUTPUT: return 2;
	case BI_B_NET_TX: return 3;
	case BI_B_NET_RX: return 2;
	case BI_B_NVS_READ: return 4;
	case BI_B_NVS_WRITE: return 4;
	case BI_B_SYSTEM: return 3;
	case BI_PUTS: return 1;
	case BI_PUTCHAR: return 1;
	case BI_STRLEN: return 1;
	default: return -1;
	}
}

static void gen_call(Node *n) {
	Symbol *fn = n->sym;
	Node *args[CC_MAX_ARGS];
	int argc = 0;
	for (Node *a = n->lhs; a; a = a->next) {
		if (argc >= CC_MAX_ARGS) {
			set_error_line(cur_token()->line, "too many call arguments");
			return;
		}
		args[argc++] = a;
	}
	if (fn->is_builtin) {
		int want = builtin_arity(fn->builtin);
		if (want < 0 || argc != want) {
			set_error_line(cur_token()->line, "incorrect number of builtin arguments");
			return;
		}
	}
	// Evaluate arguments right-to-left and push them.
	for (int i = argc - 1; i >= 0; i--) {
		gen_expr(args[i]);
		emit8(0x50); // push rax
	}
	if (!fn->is_builtin) {
		emit_call_sym(fn);
		if (argc) {
			emit_bytes((const u8 *)"\x48\x81\xc4", 3); // add rsp, imm32
			emit32((u32)(argc * 8));
		}
		return;
	}

	switch (fn->builtin) {
	case BI_B_INPUT:
		emit_mov_r64_imm64(0, 0x100010ULL);
		emit_bytes((const u8 *)"\xff\x10", 2); // call qword ptr [rax]
		emit_bytes((const u8 *)"\x0f\xb6\xc0", 3); // movzx eax, al
		break;
	case BI_B_OUTPUT: {
		emit8(0x5E); // pop rsi
		emit8(0x59); // pop rcx
		int skip_lbl = new_label();
		emit_bytes((const u8 *)"\x48\x85\xc9", 3); // test rcx, rcx
		emit_jcc_label(0x84, skip_lbl); // skip zero-length output
		emit_mov_r64_imm64(0, 0x100018ULL);
		emit_bytes((const u8 *)"\xff\x10", 2);
		bind_label(skip_lbl);
		break;
	}
	case BI_B_NET_TX:
		emit8(0x5E); // rsi
		emit8(0x59); // rcx
		emit8(0x5A); // rdx
		emit_mov_r64_imm64(0, 0x100020ULL);
		emit_bytes((const u8 *)"\xff\x10", 2);
		break;
	case BI_B_NET_RX:
		emit8(0x5E); // pop rsi = mem_ptr
		emit8(0x5A); // pop rdx = id
		emit8(0x56); // push rsi
		emit_mov_r64_imm64(10, 0x100028ULL);
		emit_bytes((const u8 *)"\x41\xff\x12", 3); // call qword ptr [r10]
		emit8(0x5E); // pop rsi
		emit_bytes((const u8 *)"\x48\x89\x3e", 3); // mov [rsi], rdi
		emit_bytes((const u8 *)"\x48\x89\xc8", 3); // mov rax, rcx
		break;
	case BI_B_NVS_READ:
		emit8(0x5F); // pop rdi (mem)
		emit8(0x58); // pop rax (start)
		emit8(0x59); // pop rcx (num)
		emit8(0x5A); // pop rdx (drive)
		emit_mov_r64_imm64(10, 0x100030ULL);
		emit_bytes((const u8 *)"\x41\xff\x12", 3);
		emit_bytes((const u8 *)"\x48\x89\xc8", 3); // mov rax, rcx
		break;
	case BI_B_NVS_WRITE:
		emit8(0x5E); // pop rsi (mem)
		emit8(0x58); // pop rax (start)
		emit8(0x59); // pop rcx (num)
		emit8(0x5A); // pop rdx (drive)
		emit_mov_r64_imm64(10, 0x100038ULL);
		emit_bytes((const u8 *)"\x41\xff\x12", 3);
		emit_bytes((const u8 *)"\x48\x89\xc8", 3);
		break;
	case BI_B_SYSTEM:
		emit8(0x59); // rcx = function
		emit8(0x58); // rax = var1
		emit8(0x5A); // rdx = var2
		emit_mov_r64_imm64(10, 0x100040ULL);
		emit_bytes((const u8 *)"\x41\xff\x12", 3);
		break;
	case BI_PUTS: {
		emit8(0x5E); // pop rsi (string)
		int loop_lbl = new_label();
		int done_lbl = new_label();
		int skip_lbl = new_label();
		emit_xor_eax();
		emit8(0x89); emit8(0xC1); // mov ecx, eax (zero ecx)
		bind_label(loop_lbl);
		emit_bytes((const u8 *)"\x80\x3c\x0e\x00", 4); // cmp byte [rsi+rcx], 0
		emit_jcc_label(0x84, done_lbl);
		emit_bytes((const u8 *)"\x48\xff\xc1", 3); // inc rcx
		emit_jmp_label(loop_lbl);
		bind_label(done_lbl);
		emit_bytes((const u8 *)"\x48\x85\xc9", 3); // test rcx,rcx
		emit_jcc_label(0x84, skip_lbl);
		emit_mov_r64_imm64(0, 0x100018ULL);
		emit_bytes((const u8 *)"\xff\x10", 2);
		bind_label(skip_lbl);
		emit_bytes((const u8 *)"\x48\x83\xec\x08", 4); // sub rsp,8
		emit_bytes((const u8 *)"\xc6\x04\x24\x0a", 4); // mov byte [rsp],10
		emit_bytes((const u8 *)"\x48\x89\xe6", 3); // mov rsi,rsp
		emit_bytes((const u8 *)"\xb9\x01\x00\x00\x00", 5); // mov ecx,1
		emit_mov_r64_imm64(0, 0x100018ULL);
		emit_bytes((const u8 *)"\xff\x10", 2);
		emit_bytes((const u8 *)"\x48\x83\xc4\x08", 4); // add rsp,8
		emit_xor_eax();
		break;
	}
	case BI_PUTCHAR:
		emit8(0x58); // pop rax (char)
		emit_bytes((const u8 *)"\x48\x83\xec\x08", 4);
		emit_bytes((const u8 *)"\x88\x04\x24", 3); // mov [rsp],al
		emit_bytes((const u8 *)"\x48\x89\xe6", 3);
		emit_bytes((const u8 *)"\xb9\x01\x00\x00\x00", 5);
		emit_mov_r64_imm64(0, 0x100018ULL);
		emit_bytes((const u8 *)"\xff\x10", 2);
		emit_bytes((const u8 *)"\x0f\xb6\x04\x24", 4); // movzx eax, byte [rsp]
		emit_bytes((const u8 *)"\x48\x83\xc4\x08", 4);
		break;
	case BI_STRLEN: {
		emit8(0x5E); // pop rsi
		int loop_lbl = new_label();
		int done_lbl = new_label();
		emit_xor_eax();
		emit8(0x89); emit8(0xC1); // mov ecx, eax -> 0
		bind_label(loop_lbl);
		emit_bytes((const u8 *)"\x80\x3c\x0e\x00", 4);
		emit_jcc_label(0x84, done_lbl);
		emit_bytes((const u8 *)"\x48\xff\xc1", 3);
		emit_jmp_label(loop_lbl);
		bind_label(done_lbl);
		emit_bytes((const u8 *)"\x48\x89\xc8", 3); // mov rax, rcx
		break;
	}
	default:
		set_error_line(cur_token()->line, "unknown builtin call");
		break;
	}
}

static void gen_expr(Node *n) {
	if (!n || had_error) return;
	switch (n->kind) {
	case ND_NUM:
		emit_mov_r64_imm64(0, n->val);
		break;
	case ND_STR:
		emit_mov_rax_abs(FIX_DATA, (int)n->val);
		break;
	case ND_VAR:
		gen_addr(n);
		if (n->type->kind != TY_ARRAY)
			emit_load_from_rax(n->type);
		break;
	case ND_ADDR:
		gen_addr(n->lhs);
		break;
	case ND_DEREF:
		gen_expr(n->lhs);
		if (n->type->kind != TY_ARRAY)
			emit_load_from_rax(n->type);
		break;
	case ND_NEG:
		gen_expr(n->lhs);
		emit_bytes((const u8 *)"\x48\xf7\xd8", 3); // neg rax
		emit_normalize_rax(n->type);
		break;
	case ND_BITNOT:
		gen_expr(n->lhs);
		emit_bytes((const u8 *)"\x48\xf7\xd0", 3); // not rax
		emit_normalize_rax(n->type);
		break;
	case ND_NOT:
		gen_expr(n->lhs);
		emit_test_rax();
		emit_bytes((const u8 *)"\x0f\x94\xc0", 3); // sete al
		emit_bytes((const u8 *)"\x0f\xb6\xc0", 3); // movzx eax,al
		break;
	case ND_CAST:
		gen_expr(n->lhs);
		emit_normalize_rax(n->type);
		break;
	case ND_COMMA:
		gen_expr(n->lhs);
		gen_expr(n->rhs);
		break;
	case ND_COND: {
		int else_lbl = new_label();
		int end_lbl = new_label();
		gen_expr(n->cond);
		emit_test_rax();
		emit_jcc_label(0x84, else_lbl);
		gen_expr(n->lhs);
		emit_normalize_rax(n->type);
		emit_jmp_label(end_lbl);
		bind_label(else_lbl);
		gen_expr(n->rhs);
		emit_normalize_rax(n->type);
		bind_label(end_lbl);
		break;
	}
	case ND_LOGAND: {
		int false_lbl = new_label();
		int end_lbl = new_label();
		gen_expr(n->lhs);
		emit_test_rax();
		emit_jcc_label(0x84, false_lbl);
		gen_expr(n->rhs);
		emit_test_rax();
		emit_jcc_label(0x84, false_lbl);
		emit_mov_eax_one();
		emit_jmp_label(end_lbl);
		bind_label(false_lbl);
		emit_xor_eax();
		bind_label(end_lbl);
		break;
	}
	case ND_LOGOR: {
		int true_lbl = new_label();
		int end_lbl = new_label();
		gen_expr(n->lhs);
		emit_test_rax();
		emit_jcc_label(0x85, true_lbl);
		gen_expr(n->rhs);
		emit_test_rax();
		emit_jcc_label(0x85, true_lbl);
		emit_xor_eax();
		emit_jmp_label(end_lbl);
		bind_label(true_lbl);
		emit_mov_eax_one();
		bind_label(end_lbl);
		break;
	}
	case ND_ADD: case ND_SUB: {
		Type *lt = decay_type(n->lhs->type);
		Type *rt = decay_type(n->rhs->type);
		int lp = is_ptr_like(lt);
		int rp = is_ptr_like(rt);
		if (n->kind == ND_ADD && lp) {
			gen_expr(n->lhs);
			emit8(0x50);
			gen_expr(n->rhs);
			emit_scale_rax(lt->base ? lt->base->size : 1);
			emit8(0x5F); // pop rdi
			emit_bytes((const u8 *)"\x48\x01\xf8", 3); // add rax,rdi
		} else if (n->kind == ND_ADD && rp) {
			gen_expr(n->lhs);
			emit_scale_rax(rt->base ? rt->base->size : 1);
			emit8(0x50);
			gen_expr(n->rhs);
			emit8(0x5F);
			emit_bytes((const u8 *)"\x48\x01\xf8", 3);
		} else if (n->kind == ND_SUB && lp && rp) {
			gen_expr(n->lhs);
			emit8(0x50);
			gen_expr(n->rhs);
			emit8(0x5F);
			emit_bytes((const u8 *)"\x48\x29\xc7", 3); // sub rdi,rax
			emit_bytes((const u8 *)"\x48\x89\xf8", 3); // mov rax,rdi
			int esz = lt->base ? lt->base->size : 1;
			if (esz > 1) {
				emit_mov_r64_imm64(1, (u64)esz); // mov rcx, esz
				emit_bytes((const u8 *)"\x48\x99", 2); // cqo
				emit_bytes((const u8 *)"\x48\xf7\xf9", 3); // idiv rcx
			}
		} else if (n->kind == ND_SUB && lp) {
			// Pointer minus integer.
			gen_expr(n->lhs);
			emit8(0x50);
			gen_expr(n->rhs);
			emit_scale_rax(lt->base ? lt->base->size : 1);
			emit8(0x5F);
			emit_bytes((const u8 *)"\x48\x29\xc7", 3);
			emit_bytes((const u8 *)"\x48\x89\xf8", 3);
		} else {
			gen_expr(n->lhs);
			emit_normalize_rax(n->type);
			emit8(0x50);
			gen_expr(n->rhs);
			emit_normalize_rax(n->type);
			emit8(0x5F);
			emit_binary_op(n->kind, n->type);
			emit_normalize_rax(n->type);
		}
		break;
	}
	case ND_MUL: case ND_DIV: case ND_MOD:
	case ND_BITAND: case ND_BITOR: case ND_BITXOR:
	case ND_SHL: case ND_SHR:
		gen_expr(n->lhs);
		emit_normalize_rax(n->type);
		emit8(0x50);
		gen_expr(n->rhs);
		if (n->kind != ND_SHL && n->kind != ND_SHR)
			emit_normalize_rax(n->type);
		emit8(0x5F);
		emit_binary_op(n->kind, n->type);
		emit_normalize_rax(n->type);
		break;
	case ND_EQ: case ND_NE: case ND_LT: case ND_LE: case ND_GT: case ND_GE: {
		Type *lt = decay_type(n->lhs->type);
		Type *rt = decay_type(n->rhs->type);
		Type *ct;
		int uns;
		if (is_ptr_like(lt) || is_ptr_like(rt)) {
			ct = is_ptr_like(lt) ? lt : rt;
			uns = 1;
		} else {
			ct = usual_type(lt, rt);
			uns = ct->is_unsigned;
		}
		gen_expr(n->lhs);
		emit_normalize_rax(ct);
		emit8(0x50);
		gen_expr(n->rhs);
		emit_normalize_rax(ct);
		emit8(0x5F);
		emit_bytes((const u8 *)"\x48\x39\xc7", 3); // cmp rdi, rax
		int cc = 0x94;
		if (n->kind == ND_EQ) cc = 0x94;
		else if (n->kind == ND_NE) cc = 0x95;
		else if (n->kind == ND_LT) cc = uns ? 0x92 : 0x9C;
		else if (n->kind == ND_LE) cc = uns ? 0x96 : 0x9E;
		else if (n->kind == ND_GT) cc = uns ? 0x97 : 0x9F;
		else if (n->kind == ND_GE) cc = uns ? 0x93 : 0x9D;
		emit8(0x0F); emit8((u8)cc); emit8(0xC0);
		emit_bytes((const u8 *)"\x0f\xb6\xc0", 3);
		break;
	}
	case ND_ASSIGN:
		if (n->val == 0) {
			gen_addr(n->lhs);
			emit8(0x50);
			gen_expr(n->rhs);
			emit8(0x5F);
			emit_store_to_rdi(n->lhs->type);
		} else {
			Type *lt = n->lhs->type;
			int op = (int)n->val;
			int ptr_arith = is_ptr_like(lt) && (op == ND_ADD || op == ND_SUB);
			Type *op_type = lt;
			if (!ptr_arith) {
				if (op == ND_SHL || op == ND_SHR)
					op_type = promote_type(lt);
				else
					op_type = usual_type(lt, n->rhs->type);
			}
			gen_addr(n->lhs);
			emit8(0x50); // addr
			emit_load_from_rax(lt); // old value
			if (!ptr_arith)
				emit_normalize_rax(op_type);
			emit8(0x50); // old
			gen_expr(n->rhs); // rhs
			if (ptr_arith)
				emit_scale_rax(lt->base ? lt->base->size : 1);
			else if (op != ND_SHL && op != ND_SHR)
				emit_normalize_rax(op_type);
			emit8(0x5F); // old in rdi
			if (op == ND_ADD) {
				emit_bytes((const u8 *)"\x48\x01\xf8", 3);
			} else if (op == ND_SUB) {
				emit_bytes((const u8 *)"\x48\x29\xc7", 3);
				emit_bytes((const u8 *)"\x48\x89\xf8", 3);
			} else {
				emit_binary_op(op, op_type);
			}
			emit8(0x5F); // addr
			emit_store_to_rdi(lt);
		}
		break;
	case ND_PREINC: case ND_PREDEC: case ND_POSTINC: case ND_POSTDEC: {
		Type *lt = n->lhs->type;
		int delta = is_ptr_like(lt) && lt->base ? lt->base->size : 1;
		int inc = (n->kind == ND_PREINC || n->kind == ND_POSTINC);
		int pre = (n->kind == ND_PREINC || n->kind == ND_PREDEC);
		gen_addr(n->lhs);
		emit8(0x50); // addr
		emit_load_from_rax(lt);
		if (!pre)
			emit_bytes((const u8 *)"\x48\x89\xc1", 3); // mov rcx, rax (old)
		if (inc) {
			emit_bytes((const u8 *)"\x48\x05", 2); emit32((u32)delta); // add rax, imm32
		} else {
			emit_bytes((const u8 *)"\x48\x2d", 2); emit32((u32)delta); // sub rax, imm32
		}
		emit8(0x5F); // addr
		emit_store_to_rdi(lt);
		if (!pre)
			emit_bytes((const u8 *)"\x48\x89\xc8", 3); // mov rax, rcx
		break;
	}
	case ND_CALL:
		gen_call(n);
		break;
	default:
		set_error_line(cur_token()->line, "unsupported expression");
		break;
	}
}

static void gen_stmt(Node *n) {
	if (!n || had_error) return;
	switch (n->kind) {
	case ND_NULL:
		break;
	case ND_BLOCK:
		for (Node *s = n->body; s; s = s->next)
			gen_stmt(s);
		break;
	case ND_EXPR_STMT:
		gen_expr(n->lhs);
		break;
	case ND_RETURN:
		if (n->lhs) gen_expr(n->lhs);
		else emit_xor_eax();
		emit_jmp_label(cg_epilogue_label);
		break;
	case ND_IF: {
		int else_lbl = new_label();
		int end_lbl = new_label();
		gen_expr(n->cond);
		emit_test_rax();
		emit_jcc_label(0x84, else_lbl);
		gen_stmt(n->lhs);
		if (n->rhs) {
			emit_jmp_label(end_lbl);
			bind_label(else_lbl);
			gen_stmt(n->rhs);
			bind_label(end_lbl);
		} else {
			bind_label(else_lbl);
		}
		break;
	}
	case ND_WHILE: {
		if (loop_depth >= CC_MAX_LOOPS) {
			set_error_line(cur_token()->line, "loop nesting too deep");
			break;
		}
		int begin_lbl = new_label();
		int end_lbl = new_label();
		bind_label(begin_lbl);
		gen_expr(n->cond);
		emit_test_rax();
		emit_jcc_label(0x84, end_lbl);
		loop_break[loop_depth] = end_lbl;
		loop_continue[loop_depth] = begin_lbl;
		loop_depth++;
		gen_stmt(n->body);
		loop_depth--;
		emit_jmp_label(begin_lbl);
		bind_label(end_lbl);
		break;
	}
	case ND_DO: {
		if (loop_depth >= CC_MAX_LOOPS) {
			set_error_line(cur_token()->line, "loop nesting too deep");
			break;
		}
		int begin_lbl = new_label();
		int cond_lbl = new_label();
		int end_lbl = new_label();
		bind_label(begin_lbl);
		loop_break[loop_depth] = end_lbl;
		loop_continue[loop_depth] = cond_lbl;
		loop_depth++;
		gen_stmt(n->body);
		loop_depth--;
		bind_label(cond_lbl);
		gen_expr(n->cond);
		emit_test_rax();
		emit_jcc_label(0x85, begin_lbl);
		bind_label(end_lbl);
		break;
	}
	case ND_FOR: {
		if (loop_depth >= CC_MAX_LOOPS) {
			set_error_line(cur_token()->line, "loop nesting too deep");
			break;
		}
		int cond_lbl = new_label();
		int inc_lbl = new_label();
		int end_lbl = new_label();
		gen_stmt(n->lhs);
		bind_label(cond_lbl);
		if (n->cond) {
			gen_expr(n->cond);
			emit_test_rax();
			emit_jcc_label(0x84, end_lbl);
		}
		loop_break[loop_depth] = end_lbl;
		loop_continue[loop_depth] = inc_lbl;
		loop_depth++;
		gen_stmt(n->body);
		loop_depth--;
		bind_label(inc_lbl);
		if (n->rhs) gen_expr(n->rhs);
		emit_jmp_label(cond_lbl);
		bind_label(end_lbl);
		break;
	}
	case ND_BREAK:
		if (loop_depth <= 0) set_error_line(cur_token()->line, "'break' outside loop");
		else emit_jmp_label(loop_break[loop_depth - 1]);
		break;
	case ND_CONTINUE:
		if (loop_depth <= 0) set_error_line(cur_token()->line, "'continue' outside loop");
		else emit_jmp_label(loop_continue[loop_depth - 1]);
		break;
	default:
		gen_expr(n);
		break;
	}
}

static void gen_function(Function *fn) {
	fn->sym->text_offset = (int)code_len;
	emit8(0x55); // push rbp
	emit_bytes((const u8 *)"\x48\x89\xe5", 3); // mov rbp,rsp
	int frame = (fn->frame_size + 15) & ~15;
	if (frame > 0) {
		emit_bytes((const u8 *)"\x48\x81\xec", 3); // sub rsp, imm32
		emit32((u32)frame);
	}
	for (int i = 0; i < fn->param_count; i++) {
		Symbol *p = fn->params[i];
		if (!p) continue;
		emit_load_from_rbp_disp((u32)(16 + i * 8));
		emit_store_to_local(p->type, p->offset);
	}
	cg_epilogue_label = new_label();
	loop_depth = 0;
	gen_stmt(fn->body);
	emit_xor_eax(); // default return 0
	bind_label(cg_epilogue_label);
	emit8(0xC9); // leave
	emit8(0xC3); // ret
}

static void emit_stub(void) {
	emit8(0x55); // push rbp
	emit_bytes((const u8 *)"\x48\x89\xe5", 3); // mov rbp,rsp
	emit8(0xFC); // cld
	emit_bytes((const u8 *)"\x48\xbf", 2); // mov rdi, imm64 (bss base)
	int p = (int)code_len;
	emit64(0);
	add_fixup(p, FIX_BSS, 0, 0);
	emit_bytes((const u8 *)"\x48\xb9", 2); // mov rcx, imm64 (bss size)
	p = (int)code_len;
	emit64(0);
	add_fixup(p, FIX_BSS_SIZE, 0, 0);
	emit_xor_eax();
	emit_bytes((const u8 *)"\xf3\xaa", 2); // rep stosb
	emit_call_sym(init_sym);
	emit_call_sym(main_sym);
	emit_bytes((const u8 *)"\x48\x89\xec", 3); // mov rsp,rbp
	emit8(0x5D); // pop rbp
	emit8(0xC3); // ret
}

static void resolve_fixups(u64 data_base, u64 bss_base) {
	for (int i = 0; i < fixup_count; i++) {
		Fixup *f = &fixups[i];
		if (f->kind == FIX_LABEL) {
			if (f->target < 0 || f->target >= label_count || label_off[f->target] < 0) {
				set_error("internal error: unresolved label");
				return;
			}
			u32 disp = (u32)((u64)label_off[f->target] - (u64)(f->pos + 4));
			for (int j = 0; j < 4; j++) code_buf[f->pos + j] = (u8)(disp >> (j * 8));
		} else if (f->kind == FIX_SYM) {
			if (!f->sym || !f->sym->is_defined) {
				set_error("call to undefined function");
				return;
			}
			u32 disp = (u32)((u64)f->sym->text_offset - (u64)(f->pos + 4));
			for (int j = 0; j < 4; j++) code_buf[f->pos + j] = (u8)(disp >> (j * 8));
		} else {
			u64 val = 0;
			if (f->kind == FIX_DATA) val = CC_BASE + data_base + (u64)f->target;
			else if (f->kind == FIX_BSS) val = CC_BASE + bss_base + (u64)f->target;
			else if (f->kind == FIX_BSS_SIZE) val = (u64)bss_size;
			for (int j = 0; j < 8; j++) code_buf[f->pos + j] = (u8)(val >> (j * 8));
		}
	}
}

int cc_compile(const char *source, u64 source_len,
               u8 *output, u64 output_capacity, u64 *output_len,
               char *error, u64 error_capacity) {
	// Reset state.
	had_error = 0;
	err_buf[0] = 0;
	ntok = 0;
	tok_pos = 0;
	arena_used = 0;
	str_used = 0;
	data_len = 0;
	code_len = 0;
	local_syms = 0;
	global_syms = 0;
	funcs = 0;
	cur_func = 0;
	global_inits = 0;
	global_inits_tail = 0;
	init_sym = 0;
	main_sym = 0;
	bss_size = 0;
	label_count = 0;
	fixup_count = 0;
	loop_depth = 0;
	for (int i = 0; i < CC_MAX_LABELS; i++) label_off[i] = -1;

	if (!source || source_len == 0) {
		set_error("empty source");
	} else {
		lex_source(source, source_len);
	}
	if (!had_error) {
		parse_program();
	}
	if (!had_error) {
		emit_stub();
		for (Function *fn = funcs; fn && !had_error; fn = fn->next)
			gen_function(fn);
	}
	if (had_error) {
		if (error && error_capacity) {
			strncpy(error, err_buf[0] ? err_buf : "compile error", (size_t)error_capacity - 1);
			error[error_capacity - 1] = 0;
		}
		return 1;
	}

	u64 text_end = code_len;
	u64 data_base = (text_end + 15) & ~15ULL;
	u64 data_end = data_base + data_len;
	u64 bss_base = (data_end + 15) & ~15ULL;
	u64 image_len = data_end;
	if (image_len > output_capacity) {
		if (error && error_capacity) {
			strncpy(error, "output binary does not fit in destination buffer", (size_t)error_capacity - 1);
			error[error_capacity - 1] = 0;
		}
		return 1;
	}
	resolve_fixups(data_base, bss_base);
	if (had_error) {
		if (error && error_capacity) {
			strncpy(error, err_buf, (size_t)error_capacity - 1);
			error[error_capacity - 1] = 0;
		}
		return 1;
	}
	if (output) {
		memset(output + text_end, 0, (size_t)(data_base - text_end));
		memcpy(output, code_buf, (size_t)text_end);
		memcpy(output + data_base, data_buf, (size_t)data_len);
	} else {
		return 1;
	}
	if (output_len) *output_len = image_len;
	if (error && error_capacity) error[0] = 0;
	return 0;
}


