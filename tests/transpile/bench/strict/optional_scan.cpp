#include <cstdio>
#include <optional>
static std::optional<long long> half(long long n) {
	if (n % 2 == 0) return n / 2;
	return std::nullopt;
}
int main() {
	long long acc = 0, nones = 0;
	for (long long i = 0; i < 5000000; i++) {
		std::optional<long long> h = half(i);
		if (!h) nones += 1;
		else acc += *h;
	}
	printf("%lld %lld\n", acc, nones);
	return 0;
}
