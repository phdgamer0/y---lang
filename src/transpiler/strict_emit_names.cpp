// The spelling of every name of a native program (D225, step 2). While the emitter builds its text, each class, function, method, field and variable of the y-- program
// is written as a mark `$<category><key>$` (strict_emit_internal.hpp: CN, VN, FLD, FNC, MNC). Here, with the finished text in hand, ONE function decides what each mark becomes:
// the y-- name itself, unless C++ or the runtime has that name (a keyword, a macro, a name of `std` / `ys`, an emitter name), or another name of the program would take it.
// The program is put into `namespace prog`, so a libc function of the same name is hidden and needs no change.
#include "strict_emit_lex.hpp"

namespace ysemit {

namespace {

bool idByte(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

struct Tok {
	size_t a, b;
	bool member; // written after `.`, `->` or `::`: a member or a qualified name cannot be hidden by (or hide) a variable
};

// the identifier-like tokens of the text, outside strings, characters, comments and preprocessor lines
std::vector<Tok> idTokens(const std::string &s) {
	std::vector<Tok> v;
	size_t i = 0, n = s.size();
	bool lineStart = true;
	while (i < n) {
		char c = s[i];
		if (c == '\n') { lineStart = true; i++; continue; }
		if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }
		if (c == '#' && lineStart) { while (i < n && s[i] != '\n') { if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') i++; i++; } continue; }
		lineStart = false;
		if (c == '/' && i + 1 < n && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
		if (c == '/' && i + 1 < n && s[i + 1] == '*') { size_t e = s.find("*/", i + 2); i = e == std::string::npos ? n : e + 2; continue; }
		if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) { // a number: `0x1p+0`, `1e-3`, `1'000`
			i++;
			while (i < n) {
				if (isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '.' || s[i] == '\'') i++;
				else if ((s[i] == '+' || s[i] == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E' || s[i - 1] == 'p' || s[i - 1] == 'P')) i++;
				else break;
			}
			continue;
		}
		if (isalpha((unsigned char)c) || c == '_' || c == '$' || (unsigned char)c >= 0x80) {
			size_t a = i;
			while (i < n && idByte((unsigned char)s[i])) i++;
			std::string w = s.substr(a, i - a);
			if (i < n && s[i] == '"' && (w == "R" || w == "LR" || w == "uR" || w == "UR" || w == "u8R")) { // a raw string
				size_t p = s.find('(', i);
				std::string d = ")" + s.substr(i + 1, p - i - 1) + "\"";
				size_t e = p == std::string::npos ? std::string::npos : s.find(d, p);
				i = e == std::string::npos ? n : e + d.size();
				continue;
			}
			if (i < n && (s[i] == '"' || s[i] == '\'') && (w == "L" || w == "u" || w == "U" || w == "u8")) { // an encoding prefix: the literal follows
				char q = s[i++];
				while (i < n && s[i] != q) i += s[i] == '\\' ? 2 : 1;
				i = std::min(n, i + 1);
				continue;
			}
			size_t p = a;
			while (p > 0 && (s[p - 1] == ' ' || s[p - 1] == '\t' || s[p - 1] == '\n')) p--;
			bool member = (p >= 1 && s[p - 1] == '.') || (p >= 2 && s[p - 1] == '>' && s[p - 2] == '-') || (p >= 2 && s[p - 1] == ':' && s[p - 2] == ':');
			v.push_back({a, i, member});
			continue;
		}
		if (c == '"' || c == '\'') {
			i++;
			while (i < n && s[i] != c) i += s[i] == '\\' ? 2 : 1;
			i = std::min(n, i + 1);
			continue;
		}
		i++;
	}
	return v;
}

// a mark `$<cat><key>$` at the start of w[at..]: its end (past the closing `$`), 0 if none
size_t markEnd(const std::string &w, size_t at) {
	if (at + 2 >= w.size() || w[at] != '$') return 0;
	size_t e = w.find('$', at + 1);
	return e == std::string::npos || e < at + 2 ? 0 : e + 1;
}

const std::set<std::string> &cppKeywords() {
	static const std::set<std::string> k = {
		"alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept",
		"const", "consteval", "constexpr", "constinit", "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype", "default", "delete", "do", "double", "dynamic_cast",
		"else", "enum", "explicit", "export", "extern", "false", "final", "float", "for", "friend", "goto", "if", "import", "inline", "int", "long", "module", "mutable", "namespace",
		"new", "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq", "override", "private", "protected", "public", "register", "reinterpret_cast", "requires", "return",
		"short", "signed", "sizeof", "static", "static_assert", "static_cast", "struct", "switch", "template", "this", "thread_local", "throw", "true", "try", "typedef", "typeid",
		"typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq",
		// C11 / GNU keywords and extensions that GCC and clang accept in C++ too
		"typeof", "typeof_unqual", "restrict", "_Bool", "_Complex", "_Imaginary", "_Atomic", "_Alignas", "_Alignof", "_Generic", "_Noreturn", "_Static_assert", "_Thread_local", "_Pragma", "__attribute__",
		"__asm__", "__extension__", "__int128", "__restrict", "__inline", "__typeof__", "__builtin_expect", "__FILE__", "__LINE__", "__func__", "__cplusplus", "__DATE__", "__TIME__",
		// macros of libc and the platform headers (a macro ignores namespaces)
		"errno", "NULL", "EOF", "stdin", "stdout", "stderr", "assert", "major", "minor", "makedev", "linux", "unix", "i386", "min", "max", "BUFSIZ", "FILENAME_MAX", "FOPEN_MAX", "L_tmpnam",
		"TMP_MAX", "RAND_MAX", "EXIT_SUCCESS", "EXIT_FAILURE", "SEEK_SET", "SEEK_CUR", "SEEK_END", "CHAR_BIT", "SCHAR_MIN", "SCHAR_MAX", "UCHAR_MAX", "CHAR_MIN", "CHAR_MAX", "SHRT_MIN",
		"SHRT_MAX", "USHRT_MAX", "INT_MIN", "INT_MAX", "UINT_MAX", "LONG_MIN", "LONG_MAX", "ULONG_MAX", "LLONG_MIN", "LLONG_MAX", "ULLONG_MAX", "SIZE_MAX", "PTRDIFF_MAX", "PTRDIFF_MIN",
		"INT8_MIN", "INT8_MAX", "INT16_MIN", "INT16_MAX", "INT32_MIN", "INT32_MAX", "INT64_MIN", "INT64_MAX", "UINT8_MAX", "UINT16_MAX", "UINT32_MAX", "UINT64_MAX", "INTMAX_MAX", "INTMAX_MIN",
		"HUGE_VAL", "HUGE_VALF", "INFINITY", "NAN", "FP_NAN", "FP_INFINITE", "FP_ZERO", "FP_NORMAL", "FP_SUBNORMAL", "M_PI", "M_E", "DOMAIN", "OVERFLOW", "UNDERFLOW", "SING", "TLOSS", "PLOSS",
		"va_start", "va_end", "va_arg", "va_copy", "offsetof", "setjmp", "alloca", "ERROR", "TRUE", "FALSE", "BOOL", "NEAR", "FAR", "IN", "OUT", "OPTIONAL", "CONST", "VOID", "interface",
		"near", "far", "small", "huge", "pascal", "cdecl", "stdcall", "fastcall", "unix", "sun", "mips", "sparc", "ppc", "vax", "BSD", "WIN32", "_WIN32", "_MSC_VER", "__GNUC__", "__clang__",
		"SIGINT", "SIGTERM", "SIGSEGV", "SIGABRT", "SIGFPE", "SIGILL", "SIG_DFL", "SIG_IGN", "SIG_ERR", "O_RDONLY", "O_WRONLY", "O_RDWR", "O_CREAT", "O_TRUNC",
		"O_APPEND", "S_ISDIR", "S_ISREG", "WNOHANG", "ENOENT", "EACCES", "EEXIST", "EINVAL", "EINTR", "EAGAIN", "EPERM", "EIO", "ENOMEM", "EBADF", "EPIPE", "ERANGE", "EDOM",
#include "strict_emit_macros.inc"
	};
	return k;
}

// the names of functions that a call with a `std` or `ys` argument finds by argument-dependent lookup
const std::set<std::string> &adlNames() {
	static const std::set<std::string> k = [] {
		std::set<std::string> r = {
#include "strict_emit_reserved.inc"
		};
		for (const char *n : {"swap", "move", "forward", "begin", "end", "cbegin", "cend", "rbegin", "rend", "size", "ssize", "data", "empty", "get", "find", "count", "sort", "min", "max", "distance",
		                      "advance", "next", "prev", "copy", "fill", "equal", "hash", "to_string", "stoi", "stol", "stod", "visit", "apply", "tie", "make_pair", "make_tuple", "ref", "cref",
		                      "any_of", "all_of", "none_of", "for_each", "transform", "accumulate", "reverse", "unique", "remove", "replace", "search", "merge", "partition", "rotate", "shuffle",
		                      "sample", "clamp", "abs", "pow", "sqrt", "exp", "log", "floor", "ceil", "round", "trunc", "fmod", "isnan", "isinf", "lcm", "gcd", "iota", "reduce", "format", "print", "println",
		                      "exchange", "launder", "addressof", "as_const", "bit_cast", "midpoint", "lerp", "getline", "stable_sort", "lower_bound", "upper_bound", "binary_search", "mismatch",
		                      "swap_ranges", "generate", "nth_element", "includes", "inplace_merge", "is_sorted", "max_element", "min_element", "minmax", "adjacent_find", "make_shared", "make_unique",
		                      "static_pointer_cast", "dynamic_pointer_cast", "const_pointer_cast", "to_chars", "from_chars", "async", "call_once", "lock", "try_lock", "terminate", "unexpected", "declval"})
			r.insert(n);
		return r;
	}();
	return k;
}

enum Cat { C_CLASS, C_FUNC, C_FIELD, C_METHOD, C_VAR, C_TEMP, NCAT };

int catOf(char c) {
	switch (c) {
	case 'c': return C_CLASS;
	case 'f': return C_FUNC;
	case 'd': return C_FIELD;
	case 'm': return C_METHOD;
	case 't': return C_TEMP;
	default: return C_VAR;
	}
}

struct Ent {
	char cat;
	std::string name; // the y-- name
	int idx = 0;	  // a function's index among those of its name / a method's signature number
	int bump = 0;	  // how many candidates were refused for a collision with a composite name
	std::string final;
};

} // namespace

std::string resolveNames(const std::string &text, std::set<std::string> &callees) {
	std::vector<Tok> toks = idTokens(text);
	// the bodies of the helper members the emitter generates (`ys_clone`, `ys_ideq`, ...): their locals (`o`, `m`, `x`) share no scope with a variable of the program
	std::vector<std::pair<size_t, size_t>> helperBodies;
	{
		std::vector<CTok> lt = lexCpp(text);
		std::vector<size_t> sg;
		for (size_t i = 0; i < lt.size(); i++) if (lt[i].k == CTK::Id || lt[i].k == CTK::Punct) sg.push_back(i);
		auto isP = [&](size_t k, char c) { return lt[sg[k]].k == CTK::Punct && lt[sg[k]].b - lt[sg[k]].a == 1 && text[lt[sg[k]].a] == c; };
		for (size_t k = 0; k < sg.size(); k++) {
			if (!isP(k, '{')) continue;
			size_t j = k;
			while (j >= 1 && lt[sg[j - 1]].k == CTK::Id && (text.compare(lt[sg[j - 1]].a, lt[sg[j - 1]].b - lt[sg[j - 1]].a, "const") == 0 || text.compare(lt[sg[j - 1]].a, lt[sg[j - 1]].b - lt[sg[j - 1]].a, "override") == 0)) j--;
			if (j < 2 || !isP(j - 1, ')')) continue;
			int d = 0;
			size_t o = j - 1;
			for (;; o--) { if (isP(o, ')')) d++; else if (isP(o, '(')) { if (--d == 0) break; } if (o == 0) break; }
			if (!isP(o, '(') || o == 0 || lt[sg[o - 1]].k != CTK::Id) continue;
			std::string fn = text.substr(lt[sg[o - 1]].a, lt[sg[o - 1]].b - lt[sg[o - 1]].a);
			static const char *const helpers[] = {"ys_str", "ys_ideq", "ys_clone", "ys_deepen_", "ys_xfer", "ys_xdeepen_", "ys_xkids", "ys_vhash"};
			bool helper = false;
			for (const char *h : helpers) if (fn.compare(0, strlen(h), h) == 0) helper = true;
			if (!helper) continue;
			int dd = 0;
			size_t e = k;
			for (; e < sg.size(); e++) { if (isP(e, '{')) dd++; else if (isP(e, '}')) { if (--dd == 0) break; } }
			if (e < sg.size()) helperBodies.push_back({lt[sg[k]].a, lt[sg[e]].b});
		}
	}
	auto inHelper = [&](size_t pos) {
		auto it = std::upper_bound(helperBodies.begin(), helperBodies.end(), std::make_pair(pos, (size_t)-1));
		return it != helperBodies.begin() && pos < std::prev(it)->second;
	};
	std::set<std::string> raw; // every plain word the emitter or the runtime wrote: no program name may take one
	std::set<std::string> rawUser; // ... outside the helper members: the words a variable of the program could meet in its own scope
	std::map<std::string, Ent> ents;
	std::vector<size_t> markTok; // the tokens that hold a mark (alone, or inside a longer word: `so_<x>`, `<x>_in`, `h_<field>`)
	std::vector<bool> composite;
	for (size_t t = 0; t < toks.size(); t++) {
		std::string w = text.substr(toks[t].a, toks[t].b - toks[t].a);
		if (w.find('$') == std::string::npos) { if (!toks[t].member) { raw.insert(w); if (!inHelper(toks[t].a)) rawUser.insert(w); } continue; }
		bool comp = markEnd(w, 0) != w.size();
		for (size_t at = 0; (at = w.find('$', at)) != std::string::npos;) {
			size_t e = markEnd(w, at);
			if (!e) { at++; continue; }
			std::string m = w.substr(at, e - at);
			if (!ents.count(m)) {
				Ent en;
				en.cat = m[1];
				std::string k = m.substr(2, m.size() - 3);
				if (en.cat == 'f' || en.cat == 'm' || en.cat == 't') { size_t u = k.find('_'); en.idx = atoi(k.substr(0, u).c_str()); en.name = k.substr(u + 1); }
				else en.name = k;
				ents[m] = en;
			}
			at = e;
		}
		markTok.push_back(t);
		composite.push_back(comp);
	}
	rawUser.erase("main");
	std::map<std::string, size_t> tempFirst;
	std::map<std::string, std::pair<size_t, size_t>> tempRange; // the text from the first use to the end of the block that holds it
	{
		std::vector<CTok> lt = lexCpp(text);
		std::vector<size_t> bmatch(text.size() + 1, 0); // '{' offset -> offset of its '}'
		std::vector<size_t> stk;
		for (auto &k : lt) if (k.k == CTK::Punct && k.b - k.a == 1) { if (text[k.a] == '{') stk.push_back(k.a); else if (text[k.a] == '}' && !stk.empty()) { bmatch[stk.back()] = k.a; stk.pop_back(); } }
		std::vector<std::pair<size_t, std::string>> firsts;
		for (size_t t = 0; t < toks.size(); t++) {
			std::string w = text.substr(toks[t].a, toks[t].b - toks[t].a);
			for (size_t at = 0; (at = w.find("$t", at)) != std::string::npos;) {
				size_t e = markEnd(w, at);
				if (!e) { at++; continue; }
				std::string m = w.substr(at, e - at);
				if (!tempFirst.count(m)) { tempFirst[m] = toks[t].a; firsts.push_back({toks[t].a, m}); }
				at = e;
			}
		}
		stk.clear();
		size_t fi = 0;
		for (auto &k : lt) {
			while (fi < firsts.size() && firsts[fi].first < k.a) {
				size_t end = stk.empty() ? text.size() : bmatch[stk.back()];
				tempRange[firsts[fi].second] = {firsts[fi].first, end ? end : text.size()};
				fi++;
			}
			if (k.k == CTK::Punct && k.b - k.a == 1) { if (text[k.a] == '{') stk.push_back(k.a); else if (text[k.a] == '}' && !stk.empty()) stk.pop_back(); }
		}
		for (; fi < firsts.size(); fi++) tempRange[firsts[fi].second] = {firsts[fi].first, text.size()};
	}
	raw.erase("main"); // the global `int main`: a y-- function `main` lives in the namespace
	// functions and methods: every one of a name gets its number when there are several, the name alone when there is one
	std::map<std::pair<int, std::string>, std::set<int>> group;
	for (auto &kv : ents) if (kv.second.cat == 'f' || kv.second.cat == 'm') group[{catOf(kv.second.cat), kv.second.name}].insert(kv.second.idx);
	static const std::set<std::string> pinned = {"message", "code", "line", "col"}; // the fields of an error object: the runtime declares them
	static const std::set<std::string> fixedWords = {"std", "ys", "prog", "y_top", "rc", "wk", "wk_kill", "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "intptr_t", "uintptr_t", "size_t", "ptrdiff_t", "nullptr_t",
	                                                  "INT64_C", "UINT64_C", "INT64_MAX", "INT64_MIN", "UINT64_MAX"}; // (polishCpp writes the `int64_t` family after the names are spelled)
	auto spell = [&](const std::string &w) { // a word with marks, spelled
		std::string out;
		for (size_t at = 0; at < w.size();) {
			size_t e = w[at] == '$' ? markEnd(w, at) : 0;
			if (e) { out += ents[w.substr(at, e - at)].final; at = e; }
			else out += w[at++];
		}
		return out;
	};
	std::set<std::string> composites; // the spelled words that hold a mark and text
	// three scopes, decided in this order: classes and functions; members (a member hides a function of its name inside the class); variables
	static const std::vector<std::vector<int>> scopes = {{C_CLASS, C_FUNC}, {C_FIELD, C_METHOD}, {C_VAR}};
	for (int round = 0; round < 40; round++) {
		for (auto &kv : ents) kv.second.final.clear();
		std::set<std::string> funcsClasses, members, vars;
		for (size_t sc = 0; sc < scopes.size(); sc++) {
			std::set<std::string> &mine = sc == 0 ? funcsClasses : sc == 1 ? members : vars;
			for (int pass = 0; pass < 2; pass++) { // pass 0: the names nothing disputes; pass 1: the others, which take the next free spelling
				for (int c : scopes[sc]) {
					for (auto &kv : ents) {
						Ent &e = kv.second;
						if (catOf(e.cat) != c || !e.final.empty()) continue;
						std::string base = e.name;
						if (e.cat == 'f' || e.cat == 'm') { if (group[{c, e.name}].size() > 1) base += "_" + std::to_string(e.idx); }
						bool pin = e.cat == 'd' && pinned.count(e.name);
						auto bad = [&](const std::string &n) {
							if (pin) return false;
							if (cppKeywords().count(n) || fixedWords.count(n)) return true;
							if (mine.count(n) || composites.count(n)) return true;
							if (c == C_FUNC && adlNames().count(n)) return true;
							if (c == C_CLASS && n.compare(0, 3, "ys_") == 0 && raw.count(n)) return true;
							if (c == C_CLASS && (n == "Obj" || n == "ErrObj" || n == "DReg" || n == "WeakAnchor")) return true; // the runtime's base classes: inside a class that derives from one, its own name is the injected class name and hides a class of the program
							if (c == C_CLASS || c == C_FUNC) { if (raw.count(n)) return true; }
							if (c == C_VAR) { if (rawUser.count(n)) return true; }
							if (c == C_VAR && funcsClasses.count(n)) return true;
							if (c == C_FIELD || c == C_METHOD) { // the helper members of the emitted classes: `ys_...`, `ctor_N`
								if (funcsClasses.count(n)) return true;
								if (raw.count(n) && (n.compare(0, 3, "ys_") == 0 || n.compare(0, 5, "ctor_") == 0)) return true;
								if (n.compare(0, 3, "ys_") == 0 && adlNames().count(n)) return true;
							}
							return false;
						};
						if (pass == 0) { if (bad(base)) continue; e.final = base; mine.insert(base); continue; }
						std::string cand = base;
						int skip = e.bump, k = 1;
						while ((bad(cand) || skip-- > 0) && k < 100000) { cand = base + (k == 1 ? "_" : "_" + std::to_string(k)); k++; }
						e.final = cand;
						mine.insert(cand);
					}
				}
			}
		}
		// temporaries named for their job: the role itself, unless a name of the program, a plain word, a keyword or a temporary whose scope overlaps has it
		{
			std::set<std::string> taken;
			for (auto &kv : ents) if (kv.second.cat != 't') taken.insert(kv.second.final);
			std::vector<std::pair<size_t, std::string>> order; // by first use
			for (auto &kv : ents) if (kv.second.cat == 't') order.push_back({tempFirst[kv.first], kv.first});
			std::sort(order.begin(), order.end());
			std::vector<std::pair<std::string, std::string>> done; // (spelling, mark) of the temporaries decided so far
			for (auto &[pos, mark] : order) {
				Ent &e = ents[mark];
				std::string cand = e.name;
				for (int k = 2; k < 100000; k++) {
					bool bad = cppKeywords().count(cand) || fixedWords.count(cand) || taken.count(cand) || raw.count(cand) || composites.count(cand);
					for (auto &d : done) {
						if (bad) break;
						if (d.first != cand) continue;
						const auto &a = tempRange[mark], &b = tempRange[d.second];
						if (a.first <= b.second && b.first <= a.second) bad = true;
					}
					if (!bad) break;
					cand = e.name + "_" + std::to_string(k);
				}
				e.final = cand;
				done.push_back({cand, mark});
			}
		}
		// a word of marks and text must be neither a plain word nor a name: bump the first name inside it and decide again
		composites.clear();
		std::set<std::string> finals;
		for (auto &kv : ents) finals.insert(kv.second.final);
		bool again = false;
		for (size_t i = 0; i < markTok.size(); i++) {
			if (!composite[i]) continue;
			std::string w = text.substr(toks[markTok[i]].a, toks[markTok[i]].b - toks[markTok[i]].a), out = spell(w);
			if (raw.count(out) || finals.count(out)) { size_t f = w.find('$'); ents[w.substr(f, markEnd(w, f) - f)].bump++; again = true; }
			composites.insert(out);
		}
		if (!again) break;
	}
	std::string res;
	res.reserve(text.size() + text.size() / 16);
	size_t last = 0;
	for (size_t i = 0; i < markTok.size(); i++) {
		const Tok &tk = toks[markTok[i]];
		res.append(text, last, tk.a - last);
		res += spell(text.substr(tk.a, tk.b - tk.a));
		last = tk.b;
	}
	res.append(text, last, std::string::npos);
	for (auto &kv : ents) if (kv.second.cat == 'f' || kv.second.cat == 'm') callees.insert(kv.second.final);
	for (const auto &[mark, repl] : {std::pair<char, const char *>{'\002', "namespace prog {\n\n"}, {'\003', "} // namespace prog\n\n"}}) { // the program's own namespace
		for (size_t at = res.find(mark); at != std::string::npos; at = res.find(mark, at + strlen(repl))) res.replace(at, 1, repl);
	}
	return res;
}

} // namespace ysemit
