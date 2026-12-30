// The small-block allocator (include/ylang/slab.hpp, src/slab.cpp): threads that hand blocks to each other. Every block keeps its pattern until it is freed (no two live
// blocks overlap), blocks are aligned, and memory stays bounded when one thread makes what another one frees.
#include "ylang/strict_new.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
struct Block { unsigned char *p; size_t n; unsigned char pat; bool sized, direct; };
static std::mutex box_mu;
static std::deque<Block> box;
static std::atomic<long> bad{0};
static Block make(std::mt19937_64 &r) {
	const size_t n = r() % 100 < 90 ? 1 + r() % 200 : r() % 1500;
	Block b{nullptr, n, (unsigned char)r(), r() % 2 == 0, r() % 3 == 0};
	b.p = static_cast<unsigned char *>(b.direct ? ys::slab::alloc(n) : ::operator new(n));
	if ((uintptr_t)b.p % (b.direct ? 8 : 16)) bad++;
	std::memset(b.p, b.pat, n);
	return b;
}
static void drop(const Block &b) {
	for (size_t i = 0; i < b.n; i++) if (b.p[i] != b.pat) { bad++; break; }
	if (b.direct) ys::slab::release(b.p, b.n);
	else if (b.sized) ::operator delete(b.p, b.n);
	else ::operator delete(b.p);
}
static void work(int seed, int steps) {
	std::mt19937_64 r(seed);
	std::vector<Block> mine;
	for (int i = 0; i < steps; i++) {
		const int op = (int)(r() % 10);
		if (op < 5) mine.push_back(make(r));
		else if (op < 8 && !mine.empty()) { size_t k = r() % mine.size(); drop(mine[k]); mine[k] = mine.back(); mine.pop_back(); }
		else if (op == 8) { std::lock_guard<std::mutex> lk(box_mu); for (int k = 0; k < 20 && !mine.empty(); k++) { box.push_back(mine.back()); mine.pop_back(); } }
		else {
			std::vector<Block> got;
			{ std::lock_guard<std::mutex> lk(box_mu); while (got.size() < 20 && !box.empty()) { got.push_back(box.front()); box.pop_front(); } }
			for (auto &b : got) drop(b);
		}
		if (mine.size() > 20000) { for (auto &b : mine) drop(b); mine.clear(); }
	}
	for (auto &b : mine) drop(b);
}
static long rss_kb() {
	long a = 0, b = 0;
	if (FILE *f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &a, &b) != 2) b = 0; std::fclose(f); }
	return b * 4;
}
int main(int argc, char **) {
	const int steps = argc > 1 ? 20000 : 200000; // any argument: the short run (sanitizers)
	for (int round = 0; round < 4; round++) {
		std::vector<std::thread> t;
		for (int i = 0; i < 8; i++) t.emplace_back(work, round * 100 + i, steps);
		for (auto &x : t) x.join();
		for (auto &b : box) drop(b);
		box.clear();
	}
	if (bad) { std::printf("slab: %ld damaged or misaligned blocks\n", bad.load()); return 1; }
	const long before = rss_kb();
	std::deque<std::string *> q;
	std::mutex qm;
	std::atomic<bool> stop{false};
	std::thread eater([&] {
		for (;;) {
			std::deque<std::string *> g;
			{ std::lock_guard<std::mutex> l(qm); g.swap(q); }
			if (g.empty()) { if (stop) return; std::this_thread::yield(); }
			for (auto *s : g) delete s;
		}
	});
	for (int i = 0; i < steps * 10; i++) { // 2 million strings of 50 bytes: 130 MB if nothing came back
		auto *s = new std::string(50, 'y');
		for (;;) { std::lock_guard<std::mutex> l(qm); if (q.size() < 20000) { q.push_back(s); break; } }
	}
	stop = true;
	eater.join();
	for (int i = 0; i < 500; i++) std::thread([] { std::vector<std::string> v; for (int k = 0; k < 50; k++) v.push_back(std::string((size_t)(20 + k * 7), 'a')); }).join(); // short threads give their pages back
	const long grown = rss_kb() - before;
	if (argc == 1 && grown > 40000) { std::printf("slab: %ld KB more after blocks were made on one thread and freed on another\n", grown); return 1; }
	std::puts("slab ok");
}
