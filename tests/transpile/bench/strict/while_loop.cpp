#include <cstdio>
int main() { long long i = 0, s = 0; while (i < 20000000) { if (i % 3 == 0) s += i; i += 1; } printf("%lld\n", s); }
