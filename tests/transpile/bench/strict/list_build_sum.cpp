#include <cstdio>
#include <vector>
int main() { std::vector<long long> xs; for (long long i = 0; i < 1000000; i++) xs.push_back(i * 2);
  long long s = 0; for (size_t k = 0; k < xs.size(); k++) s += xs[k];
  long long t = 0; for (long long i = 0; i < (long long)xs.size(); i++) t += xs[i];
  printf("%lld %lld %lld\n", s, t, (long long)xs.size()); }
