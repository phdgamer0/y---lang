// The runtime headers a native strict program includes: only the parts of include/ylang/strict_rt_*.hpp it uses, and the standard headers that its own
// `std::` names need (the runtime headers include only what they use themselves). scripts/gen_emit_layers.py writes the table of names per part.
#include "strict_emit_internal.hpp"
#include <cctype>
#include <cstdlib>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace {
struct Part { const char *name, *header; std::vector<const char *> names; };
const std::vector<Part> &parts() {
	static const std::vector<Part> p = {
#include "strict_emit_layers.inc"
	};
	return p;
}
// standard names the emitted code writes that the runtime core does not bring: name -> header
const char *stdHeader(const std::string &n) {
	static const std::vector<std::pair<const char *, const char *>> t = {
		{"function", "functional"}, {"map", "map"}, {"multimap", "map"}, {"set", "set"}, {"multiset", "set"}, {"unordered_set", "unordered_set"}, {"optional", "optional"}, {"nullopt", "optional"},
		{"tuple", "tuple"}, {"make_tuple", "tuple"}, {"tuple_cat", "tuple"}, {"tie", "tuple"}, {"apply", "tuple"}, {"array", "array"}, {"bitset", "bitset"}, {"regex", "regex"},
		{"fabs", "cmath"}, {"isfinite", "cmath"}, {"isnan", "cmath"}, {"isinf", "cmath"}, {"floor", "cmath"}, {"ceil", "cmath"}, {"sqrt", "cmath"}, {"pow", "cmath"}, {"fmod", "cmath"},
		{"trunc", "cmath"}, {"round", "cmath"}, {"llround", "cmath"}, {"lround", "cmath"}, {"log", "cmath"}, {"exp", "cmath"}, {"abs", "cmath"}, {"signbit", "cmath"}, {"nearbyint", "cmath"},
		{"isalnum", "cctype"}, {"isalpha", "cctype"}, {"isdigit", "cctype"}, {"isspace", "cctype"}, {"isupper", "cctype"}, {"islower", "cctype"}, {"toupper", "cctype"}, {"tolower", "cctype"},
		{"istreambuf_iterator", "iterator"}, {"back_inserter", "iterator"}, {"make_move_iterator", "iterator"}, {"getenv", "cstdlib"}, {"strtod", "cstdlib"}, {"strtoll", "cstdlib"}, {"exit", "cstdlib"},
		{"cout", "iostream"}, {"cerr", "iostream"}, {"cin", "iostream"}, {"ostringstream", "sstream"}, {"istringstream", "sstream"}, {"stringstream", "sstream"},
		{"ifstream", "fstream"}, {"ofstream", "fstream"}, {"mt19937", "random"}, {"mt19937_64", "random"}, {"chrono", "chrono"}, {"thread", "thread"}, {"mutex", "mutex"}, {"deque", "deque"},
		{"list", "list"}, {"unique_ptr", "memory"}, {"iota", "numeric"}, {"accumulate", "numeric"}, {"gcd", "numeric"}, {"exception", "exception"}, {"runtime_error", "stdexcept"},
	};
	for (auto &e : t) if (n == e.first) return e.second;
	return nullptr;
}
// names strict_rt_core.hpp brings on its own: a program needs no header for them. Any other `std::` name sends the program the whole runtime, as before.
bool inCore(const std::string &n) {
	static const std::unordered_set<std::string> k = {
		"string", "vector", "to_string", "move", "pair", "swap", "make_shared", "shared_ptr", "get", "min", "max", "decay_t", "stoul", "stoi", "stoll", "stod", "nullptr_t", "monostate", "make_pair", "hash", "any_of", "none_of", "all_of",
		"in_place_type", "holds_alternative", "stable_sort", "sort", "reverse", "find", "visit", "true_type", "false_type", "memory_order_relaxed", "memory_order_acquire", "memory_order_release", "memory_order_seq_cst", "size_t", "forward",
		"upper_bound", "lower_bound", "type_info", "variant", "unordered_map", "atomic", "numeric_limits", "initializer_list", "is_same", "is_same_v", "enable_if_t", "is_convertible", "integral_constant", "uintptr_t", "exchange", "ptrdiff_t",
		"begin", "end", "size", "max_element", "min_element", "fill", "copy", "equal", "unique", "count", "count_if", "find_if", "binary_search", "nth_element", "rotate", "swap_ranges", "remove_if", "transform", "is_sorted",
		"memcpy", "memcmp", "strlen", "strcmp", "memset", "memmove", "snprintf", "printf", "fprintf", "fputs", "fwrite", "fflush", "puts", "int64_t", "uint64_t", "uint8_t", "int32_t", "int8_t", "int16_t", "uint16_t", "uint32_t",
		"conditional_t", "remove_cv_t", "remove_reference_t", "is_integral_v", "is_floating_point_v", "invoke_result_t", "declval", "addressof", "bad_variant_access", "bad_alloc", "enable_shared_from_this", "weak_ptr",
		"static_pointer_cast", "dynamic_pointer_cast", "move_backward", "is_base_of_v", "is_void_v", "is_pointer_v", "is_const_v", "underlying_type_t", "basic_string", "char_traits", "allocator", "ref", "cref",
		"variant_size_v", "variant_alternative_t", "in_place_index", "is_arithmetic_v", "is_signed_v", "is_unsigned_v", "common_type_t", "remove_const_t", "add_const_t",
	};
	return k.count(n) != 0;
}
bool idc(char c) { return std::isalnum((unsigned char)c) || c == '_'; }
} // namespace

namespace ysemit {
// text: the finished C++ of a program; its runtime include lines are replaced by the parts it needs
std::string pickRtHeaders(const std::string &text) {
	const std::string head = "#include \"ylang/strict_rt.hpp\"\n#include \"ylang/strict_rt_files.hpp\"\n";
	size_t at = text.find(head);
	if (at == std::string::npos) return text;
	if (text.find("#include \"ylang/strict_task.hpp\"") != std::string::npos) return text; // tasks use most of the runtime
	if (std::getenv("YMM_FULL_RUNTIME")) return text; // the whole runtime header, to compare a program with and without the parts
	std::unordered_set<std::string> ids;
	std::set<std::string> stdHeaders;
	bool unknownStd = false;
	for (size_t i = at + head.size(); i < text.size();) {
		if (text[i] == '"' || text[i] == '\'') { // a literal: nothing in it is a name
			char q = text[i++];
			while (i < text.size() && text[i] != q) i += text[i] == '\\' ? 2 : 1;
			i++;
			continue;
		}
		if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/') { while (i < text.size() && text[i] != '\n') i++; continue; }
		if (!idc(text[i])) { i++; continue; }
		size_t j = i;
		while (j < text.size() && idc(text[j])) j++;
		std::string w = text.substr(i, j - i);
		if (w == "std" && j + 1 < text.size() && text[j] == ':' && text[j + 1] == ':') {
			size_t e = j + 2;
			while (e < text.size() && idc(text[e])) e++;
			std::string n = text.substr(j + 2, e - j - 2);
			if (const char *h = stdHeader(n)) stdHeaders.insert(h);
			else if (!inCore(n) && !n.empty() && !isdigit((unsigned char)n[0])) unknownStd = true;
			ids.insert(n);
			i = e;
			continue;
		}
		ids.insert(w);
		if (w == "ys" && text.compare(j, 2, "::") == 0) { // `:name`: the names that count only as `ys::name`
			size_t e = j + 2;
			while (e < text.size() && idc(text[e])) e++;
			ids.insert(text.substr(j + 1, e - j - 1));
		}
		i = j;
	}
	if (unknownStd) return text;
	std::string r = "#include \"ylang/strict_rt_core.hpp\"\n";
	for (auto &p : parts()) {
		bool hit = false;
		for (const char *n : p.names) if (ids.count(n)) { hit = true; break; }
		if (hit) r += std::string("#include \"ylang/") + p.header + "\"\n";
	}
	if (ids.count("ylt")) r += "#include \"ylang/lib_typed.hpp\"\n";
	for (auto &h : stdHeaders) r += "#include <" + h + ">\n";
	std::string out = text;
	out.replace(at, head.size(), r);
	return out;
}
} // namespace ysemit
