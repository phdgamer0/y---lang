#include <cstdio>
#include <vector>
int main() { long long total = 0; for (int rep = 0; rep < 300; rep++) { long long n = 900000; std::vector<unsigned char> sieve(n + 1, 1); long long i = 2;
  while (i * i <= n) { if (sieve[i]) { long long j = i * i; while (j <= n) { sieve[j] = 0; j += i; } } i += 1; }
  long long c = 0; for (long long k = 2; k < n + 1; k++) if (sieve[k]) c += 1; total += c; } printf("%lld\n", total); }
