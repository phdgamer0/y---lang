#include <cstdio>
#include <memory>
#include <string>
// hand-written version: a heap-allocated error object (as the y-- program has one) thrown and caught by pointer
struct Odd {
	std::string message = "odd";
	long long code = 0, n = 0;
};
static long long check(long long n) {
	if (n % 2 == 1) {
		auto o = std::make_shared<Odd>();
		o->code = n;
		o->n = n;
		throw o;
	}
	return n;
}
int main() {
	long long sum = 0, caught = 0;
	for (long long i = 0; i < 400000; i++) {
		try {
			sum += check(i);
		} catch (const std::shared_ptr<Odd> &e) {
			caught += e->n;
		}
	}
	printf("%lld %lld\n", sum, caught);
	return 0;
}
