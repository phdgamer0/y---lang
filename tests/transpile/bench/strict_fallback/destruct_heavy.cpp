// hand-written C++ for destruct_heavy.ymm
#include <cstdio>
struct Tmp {
	long long id;
	explicit Tmp(long long i) : id(i) {}
	~Tmp() { volatile long long z = id + 1; (void)z; }
};
int main() {
	long long total = 0;
	for (long long i = 0; i < 200000; i++) {
		Tmp t(i);
		total += t.id;
	}
	std::printf("%lld\n", total);
}
