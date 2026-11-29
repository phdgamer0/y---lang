#include <cstdio>
int main() { long long count = 0; for (long long i = 0; i < 3000; i++) for (long long j = 0; j < 3000; j++) if ((i + j) % 5 == 0) count += 1; printf("%lld\n", count); }
