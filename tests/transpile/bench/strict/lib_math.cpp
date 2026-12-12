#include <cmath>
#include <cstdio>
int main() {
	double x = 0.0;
	for (long long i = 0; i < 300000; i++) {
		double t = i * 0.001;
		x = x + std::sqrt((double)i) + std::sin(t) * std::cos(t) + std::hypot(t, 2.0) + (0.0 + ((t - 0.0) * (1.0 - 0.0)) / 300.0);
	}
	printf("%.10g\n", x);
}
