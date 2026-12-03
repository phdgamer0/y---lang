// hand-written C++ for dict_lists.ymm
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
int main() {
	std::unordered_map<std::string, std::vector<long long>> d;
	std::vector<std::string> keys;
	for (long long i = 0; i < 100; i++) {
		keys.push_back("k" + std::to_string(i));
		d["k" + std::to_string(i)] = {};
	}
	for (long long r = 0; r < 2000; r++)
		for (auto &k : keys) d[k].push_back(r);
	long long total = 0;
	for (auto &k : keys)
		for (long long v : d[k]) total += v;
	std::printf("%zu %lld\n", d.size(), total);
}
