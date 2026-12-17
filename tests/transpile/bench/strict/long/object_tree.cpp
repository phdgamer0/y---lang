#include <cstdio>
#include <memory>
struct Tree {
	long long key;
	std::unique_ptr<Tree> left, right;
	explicit Tree(long long k) : key(k) {}
	void insert(long long k) {
		if (k < key) {
			if (!left) left = std::make_unique<Tree>(k); else left->insert(k);
		} else {
			if (!right) right = std::make_unique<Tree>(k); else right->insert(k);
		}
	}
	long long sum() {
		long long t = key;
		if (left) t += left->sum();
		if (right) t += right->sum();
		return t;
	}
	long long height() {
		long long hl = 0, hr = 0;
		if (left) hl = left->height();
		if (right) hr = right->height();
		return 1 + (hl > hr ? hl : hr);
	}
};
int main() {
	Tree t(500000);
	long long x = 12345;
	for (long long i = 0; i < 1500000; i++) {
		x = (x * 1103515245 + 12345) % 15000003;
		t.insert(x);
	}
	printf("%lld %lld\n", t.sum(), t.height());
	return 0;
}
