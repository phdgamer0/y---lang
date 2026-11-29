#include <cstdio>
int main() { long long total = 0; for (long long i = 0; i < 30000000; i++) total = total + i % 7; printf("%lld\n", total); }
