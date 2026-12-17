#include <cstdio>
int main() {
	long long count = 0;
	for (long long i = 0; i < 500000000; i++) {
		int st = 0;
		for (;;) {
			if (st == 0) { st = 1; count += 1; }
			else if (st == 1) { st = 2; count += 2; }
			else if (st == 2) { count += i % 3; break; }
			else break;
		}
	}
	printf("%lld\n", count);
	return 0;
}
