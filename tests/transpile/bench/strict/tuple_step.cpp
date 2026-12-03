#include <cstdio>
#include <tuple>
static std::tuple<double, double> step(std::tuple<double, double> p) { return {std::get<1>(p), std::get<0>(p) * 0.5 + std::get<1>(p) * 0.25}; }
int main() {
	std::tuple<double, double> p{1.0, 2.0};
	long long n = 0;
	for (long long i = 0; i < 3000000; i++) {
		p = step(p);
		n += 1;
	}
	// the y-- program prints with its own float format: this file only measures the loop
	printf("(%g, %g) %lld\n", std::get<0>(p), std::get<1>(p), n);
	return 0;
}
