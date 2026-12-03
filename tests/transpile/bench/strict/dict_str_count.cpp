#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
int main() {
	std::unordered_map<std::string, long long> d;
	std::vector<std::string> keys;
	for (int i = 0; i < 500; i++) keys.push_back("w" + std::to_string(i));
	for (int r = 0; r < 400; r++)
		for (const auto &k : keys) {
			auto it = d.find(k);
			d[k] = (it == d.end() ? 0 : it->second) + 1;
		}
	printf("%zu %lld %lld\n", d.size(), d["w7"], d["w499"]);
	return 0;
}
