// Entry point for freestanding BareMetal OS applications.
// BareMetal calls the first byte of the loaded program with a plain `call`
// and expects the program to return with `ret`.

extern int main(void);

extern char __bss_start;
extern char __bss_stop;

static void zero_bss(void) {
	for (char *c = &__bss_start; c < &__bss_stop; c++)
		*c = 0;
}

__attribute__((naked)) void _start(void) {
	__asm__ volatile (
		"pushq %%rbp\n\t"
		"movq %%rsp, %%rbp\n\t"
		"andq $-16, %%rsp\n\t"
		"call _start_c\n\t"
		"movq %%rbp, %%rsp\n\t"
		"popq %%rbp\n\t"
		"ret\n\t"
		::: "memory"
	);
}

int _start_c(void) {
	zero_bss();
	return main();
}
