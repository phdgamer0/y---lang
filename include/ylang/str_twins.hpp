#pragma once
// D172: every string method that changes its receiver has a non-mutating twin that returns a new string and leaves the receiver alone.
// The twin is named with the past participle of the original: upper -> uppered, trim -> trimmed, replace -> replaced, trim_left -> trimmed_left.
// Runtime: Interpreter::Resolve_methods runs the original on a copy of the receiver. Strict mode: the checker rewrites `s.uppered()` to
// `($s).upper()` (a copy, so the native backends emit what they already emit for it) and refuses the mutating original on a const string.
#include <map>
#include <set>
#include <string>

inline const std::map<std::string, std::string> &strTwins() { // twin -> the mutating method it is the copy of
	static const std::map<std::string, std::string> t = {
		{"uppered", "upper"}, {"lowered", "lower"}, {"capitalized", "capitalize"}, {"casefolded", "casefold"}, {"swapcased", "swapcase"}, {"titled", "title"},
		{"reversed", "reverse"}, {"sorted", "sort"}, {"stripped", "strip"}, {"lstripped", "lstrip"}, {"rstripped", "rstrip"},
		{"trimmed", "trim"}, {"trimmed_left", "trim_left"}, {"trimmed_right", "trim_right"},
		{"centered", "center"}, {"ljusted", "ljust"}, {"rjusted", "rjust"}, {"padded_left", "pad_left"}, {"padded_right", "pad_right"}, {"zfilled", "zfill"},
		{"replaced", "replace"}, {"replaced_first", "replace_first"}, {"replaced_last", "replace_last"},
		{"removed", "remove"}, {"removed_prefix", "remove_prefix"}, {"removed_suffix", "remove_suffix"},
		{"inserted", "insert"}, {"appended", "append"}, {"indented", "indent"}, {"dedented", "dedent"}, {"wrapped", "wrap"}, {"truncated", "truncate"},
		{"repeated", "repeat"}, {"squeezed", "squeeze"}, {"snake_cased", "snake_case"}, {"kebab_cased", "kebab_case"}, {"camel_cased", "camel_case"},
		{"slugged", "slug"}, {"escaped", "escape"}, {"unescaped", "unescape"}, {"resized", "resize"}};
	return t;
}
inline std::string strTwinOriginal(const std::string &name) { // "" when `name` is not a twin
	auto it = strTwins().find(name);
	return it == strTwins().end() ? std::string() : it->second;
}
inline std::string strTwinOf(const std::string &original) { // "" when the method has no twin
	for (const auto &kv : strTwins())
		if (kv.second == original)
			return kv.first;
	return std::string();
}
inline bool strMutatingMethod(const std::string &name) { // the string methods that change the receiver (and return it); `reserve` is left out: it only asks for capacity
	static const std::set<std::string> s = [] {
		std::set<std::string> r;
		for (const auto &kv : strTwins())
			r.insert(kv.second);
		return r;
	}();
	return s.count(name) > 0;
}
