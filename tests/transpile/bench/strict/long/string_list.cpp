#include <cstdio>
#include <string>
#include <vector>
int main() {
  std::vector<std::string> words;
  for (long long i = 0; i < 2000000; i++) words.push_back("w" + std::to_string(i % 1000));
  long long total = 0;
  for (auto &w : words) total += (long long)w.size();
  std::vector<std::string> caps;
  for (auto &w : words) if (w.size() > 3) caps.push_back(w + "!");
  long long n = 0;
  for (size_t i = 0; i < caps.size(); i++) n += (long long)caps[i].size();
  printf("%lld %lld %lld %s %s\n", total, (long long)caps.size(), n, words[1999999].c_str(), caps[0].c_str());
}
