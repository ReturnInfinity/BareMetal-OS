// Minimal BareMetal OS system call bindings.
#include "baremetal.h"

u8 b_input(void) {
	u8 chr;
	__asm__ volatile ("call *0x00100010" : "=a" (chr) : : "memory");
	return chr;
}

void b_output(const char *str, u64 nbr) {
	if (nbr == 0)
		return;
	__asm__ volatile ("call *0x00100018" : : "S"(str), "c"(nbr) : "memory");
}

void b_net_tx(void *mem, u64 len, u64 iid) {
	__asm__ volatile ("call *0x00100020" : : "S"(mem), "c"(len), "d"(iid) : "memory");
}

u64 b_net_rx(void **mem, u64 iid) {
	u64 tlong;
	__asm__ volatile ("call *0x00100028" : "=D"(*mem), "=c"(tlong) : "d"(iid) : "memory");
	return tlong;
}

u64 b_nvs_read(void *mem, u64 start, u64 num, u64 drivenum) {
	u64 tlong;
	__asm__ volatile ("call *0x00100030" : "=c"(tlong)
		: "a"(start), "c"(num), "d"(drivenum), "D"(mem) : "memory");
	return tlong;
}

u64 b_nvs_write(void *mem, u64 start, u64 num, u64 drivenum) {
	u64 tlong = 0;
	__asm__ volatile ("call *0x00100038" : "=c"(tlong)
		: "a"(start), "c"(num), "d"(drivenum), "S"(mem) : "memory");
	return tlong;
}

u64 b_system(u64 function, u64 var1, u64 var2) {
	u64 tlong;
	__asm__ volatile ("call *0x00100040" : "=a"(tlong)
		: "c"(function), "a"(var1), "d"(var2) : "memory");
	return tlong;
}
