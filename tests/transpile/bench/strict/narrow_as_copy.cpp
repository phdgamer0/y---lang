// hand-written C++ of narrow_as_copy.ymm: one tag test per branch, the narrowed value is read in place
#include <cstdio>
#include <string>
#include <variant>
typedef std::variant<long long, std::string> V;
static long long score(const V &v) {
	if (std::holds_alternative<long long>(v)) { long long n = std::get<long long>(v); return n % 7; }
	if (std::holds_alternative<std::string>(v)) { const std::string &s = std::get<std::string>(v); return (long long)s.size(); }
	return 0;
}
int main() {
	V a = 1LL, b = std::string("hello");
	long long acc = 0;
	for (long long i = 0; i < 4000000; i++) {
		acc += score(a) + score(b);
		if (i % 1000 == 0) {
			a = i;
			b = "k" + std::to_string(i % 5);
		}
	}
	std::printf("%lld\n", acc);
}
