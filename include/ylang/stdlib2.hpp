// Typed helpers of the Stdlib 2 modules (src/stdlib/stdlib2.cpp): Hash, Encoding, Csv, Process.
#pragma once
#include <string>
#include <vector>

namespace ylt {
std::string Sha256(const std::string &s);
std::string Sha1(const std::string &s);
std::string Md5(const std::string &s);
long long Fnv(const std::string &s);
long long Crc32(const std::string &s);
std::string Base64Encode(const std::string &s, bool url);
bool Base64Decode(const std::string &s, std::string &out);
std::string HexEncode(const std::string &s);
bool HexDecode(const std::string &s, std::string &out);
std::string UrlEncode(const std::string &s);
bool UrlDecode(const std::string &s, std::string &out);
std::vector<std::vector<std::string>> CsvParse(const std::string &text, char sep, int l, int c);
std::string CsvField(const std::string &f, char sep);
struct ProcessResult {
	std::string out, err;
	int code = 0;
};
std::string ProcessWhich(const std::string &name);
ProcessResult ProcessRun(const std::vector<std::string> &argv, const std::string &input, const std::string &cwd, double timeout, const std::vector<std::string> &env, int l, int c);
} // namespace ylt
