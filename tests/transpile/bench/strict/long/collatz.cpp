#include <cstdio>
static long long collatz_len(long long n) { long long steps = 0; while (n != 1) { if (n % 2 == 0) n = n / 2; else n = 3 * n + 1; steps += 1; } return steps; }
int main() { long long best = 0, best_n = 0; for (long long n = 1; n < 3000000; n++) { long long l = collatz_len(n); if (l > best) { best = l; best_n = n; } } printf("%lld %lld\n", best_n, best); }
