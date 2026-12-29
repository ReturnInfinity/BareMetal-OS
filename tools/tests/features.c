int counter = 3;
char gbuf[64];

int add(int a, int b) {
    return a + b;
}

int fact(int n) {
    if (n <= 1) return 1;
    return n * fact(n - 1);
}

void print_num(long n) {
    if (n < 0) { putchar('-'); n = -n; }
    if (n >= 10) print_num(n / 10);
    putchar('0' + (int)(n % 10));
}

int main(void) {
    char msg[32];
    char *p = msg;
    *p++ = 'o';
    *p++ = 'k';
    *p = 0;
    puts(msg);
    int sum = 0;
    for (int i = 0; i < 10; i++) {
        if (i % 2 == 0) sum += i;
        else sum -= 1;
    }
    print_num(sum);
    putchar(' ');
    print_num(fact(6));
    putchar(' ');
    print_num(add(counter, 7));
    putchar('\n');
    gbuf[0] = 'A';
    gbuf[1] = 'B';
    gbuf[2] = 0;
    puts(gbuf);
    int x = 5;
    int y = x++ + ++x;
    print_num(x);
    putchar(' ');
    print_num(y);
    putchar(' ');
    print_num(sum > 10 ? 111 : 222);
    putchar('\n');
    int k = 0;
    while (k < 5) {
        k++;
        if (k == 2) continue;
        if (k == 4) break;
        print_num(k);
    }
    putchar('\n');
    return 0;
}
