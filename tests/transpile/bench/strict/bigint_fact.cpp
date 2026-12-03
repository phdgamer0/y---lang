// the same program in C++, on the same BigInt class the VM uses
#include "ylang/objects.hpp"
#include <cstdio>
int main() {
	long long total = 0;
	for (int rep = 0; rep < 3; rep++) {
		BigIntObject r(1LL);
		for (long long i = 1; i <= 3000; i++) r = r * BigIntObject(i);
		std::string s = valueToString(Value::BigInt(std::make_shared<BigIntObject>(r)));
		total += (long long)s.size();
		printf("%zu %s\n", s.size(), s.substr(0, 12).c_str());
	}
	printf("%lld\n", total);
	return 0;
}
