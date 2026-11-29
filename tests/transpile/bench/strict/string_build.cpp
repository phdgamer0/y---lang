#include <cstdio>
#include <string>
int main() { std::string s; for (int i = 0; i < 200000; i++) s += "ab";
  long long n = 0; for (size_t i = 0; i < s.size(); i++) if (s[i] == 'a') n += 1; printf("%lld %lld\n", (long long)s.size(), n); }
