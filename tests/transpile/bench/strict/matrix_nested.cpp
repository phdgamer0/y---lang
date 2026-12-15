#include <cstdio>
#include <vector>
typedef std::vector<std::vector<long long>> M;
static M mul(const M &a, const M &b, long long n) {
  M c(n, std::vector<long long>(n, 0));
  for (long long i = 0; i < n; i++) for (long long j = 0; j < n; j++) { long long s = 0; for (long long k = 0; k < n; k++) s += a[i][k] * b[k][j] % 1000; c[i][j] = s; }
  return c;
}
int main() {
  long long n = 120;
  M a(n, std::vector<long long>(n)), b(n, std::vector<long long>(n));
  for (long long i = 0; i < n; i++) for (long long j = 0; j < n; j++) { a[i][j] = (i * 7 + j) % 10; b[i][j] = (i + j * 3) % 10; }
  M c = mul(a, b, n);
  long long t = 0; for (long long i = 0; i < n; i++) t += c[i][i];
  printf("%lld %lld %lld\n", t, c[3][5], (long long)c.size());
}
