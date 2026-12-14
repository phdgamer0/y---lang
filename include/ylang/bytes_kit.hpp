// The `bytes` type without any dependency on Value: text forms and UTF-8 checks shared by the VM and the strict native runtime,
// so both print and raise the same text.
#ifndef YLANG_BYTES_KIT_HPP
#define YLANG_BYTES_KIT_HPP
#include <cstdint>
#include <string>
#include <vector>

inline std::string bytesRepr(const std::vector<uint8_t> &d) { // bytes([1, 2, 255])
	std::string s = "bytes([";
	for (size_t i = 0; i < d.size(); i++) {
		if (i)
			s += ", ";
		s += std::to_string((int)d[i]);
	}
	return s + "])";
}
inline std::string bytesHex(const std::vector<uint8_t> &d) {
	static const char *dg = "0123456789abcdef";
	std::string s;
	for (uint8_t b : d)
		s += dg[b >> 4], s += dg[b & 15];
	return s;
}
// the index of the first byte that is not valid UTF-8 (overlongs, surrogates and > U+10FFFF refused), or -1
inline long long bytesBadUtf8(const std::vector<uint8_t> &d) {
	size_t i = 0, n = d.size();
	while (i < n) {
		uint8_t c = d[i];
		size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
		if (!len || i + len > n)
			return (long long)i;
		for (size_t k = 1; k < len; k++)
			if ((d[i + k] & 0xC0) != 0x80)
				return (long long)i;
		if (len == 3 && ((c == 0xE0 && d[i + 1] < 0xA0) || (c == 0xED && d[i + 1] > 0x9F)))
			return (long long)i;
		if (len == 4 && ((c == 0xF0 && d[i + 1] < 0x90) || (c == 0xF4 && d[i + 1] > 0x8F)))
			return (long long)i;
		i += len;
	}
	return -1;
}
#endif
