#include <cstdio>
#include <regex>
#include <string>
#include <filesystem>
int main() {
	long long k = 0;
	for (int i = 0; i < 2000; i++) {
		std::regex re("[0-9]+");
		if (std::regex_match(std::string("12345"), re)) k++;
		std::error_code ec;
		if (std::filesystem::is_directory(".", ec)) k++;
		std::string s = "\033[31m" + std::string("x") + "\033[0m";
		k += s.size();
	}
	printf("%lld\n", k);
}
