// Regex engine of the built-in Regex module: PCRE2 (JIT), shared by the VM, the strict native backend and the old native backend (they all call ylt::Regex*).
// Patterns are compiled once per thread and cached; subjects are bytes (put `(*UTF)` at the start of a pattern for Unicode).
#include "ylang/lib_typed.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace ylt {
namespace {
struct Code {
	pcre2_code *search = nullptr, *full = nullptr; // full: anchored at both ends, compiled on first use
	std::string pattern;
	uint32_t groups = 0;
	std::vector<std::pair<std::string, uint32_t>> names;
	bool jitSearch = false, jitFull = false; // JIT code exists and the pattern is not UTF: pcre2_jit_match runs it without the checks of pcre2_match
	mutable pcre2_match_data *md = nullptr; // where a match is reported, kept for the next one (a Code belongs to one thread and no search runs inside another)
	~Code() {
		pcre2_match_data_free(md);
		pcre2_code_free(search);
		pcre2_code_free(full);
	}
};
using CodeP = std::shared_ptr<Code>;
struct MatchData {
	pcre2_match_data *md;
	explicit MatchData(const Code &cd) : md(cd.md ? cd.md : (cd.md = pcre2_match_data_create_from_pattern(cd.search, nullptr))) {}
};
[[noreturn]] void bad(const std::string &pattern, int code, PCRE2_SIZE off, int l, int c) {
	if (code == 109) // "quantifier does not follow a repeatable item"
		fail("RuntimeError", "Regex error: invalid pattern '" + pattern + "' (for example nothing before a repeat like '*')", l, c);
	PCRE2_UCHAR buf[256];
	pcre2_get_error_message(code, buf, sizeof buf);
	fail("RuntimeError", "Regex error: " + std::string((const char *)buf) + " at position " + std::to_string((size_t)off) + " of '" + pattern + "'", l, c);
}
pcre2_code *compileRaw(const std::string &pattern, uint32_t extra, int l, int c) {
	int err = 0;
	PCRE2_SIZE off = 0;
	pcre2_code *code = pcre2_compile((PCRE2_SPTR)pattern.data(), pattern.size(), extra, &err, &off, nullptr);
	if (!code) bad(pattern, err, off, l, c);
	pcre2_jit_compile(code, PCRE2_JIT_COMPLETE); // no JIT on this platform: the interpreter runs it
	return code;
}
// pcre2_jit_match skips the UTF check, so only a pattern without UTF may use it; any answer but a match or "no match" is left to pcre2_match
bool jitOk(const pcre2_code *code) {
	size_t size = 0;
	uint32_t all = 0;
	pcre2_pattern_info(code, PCRE2_INFO_JITSIZE, &size);
	pcre2_pattern_info(code, PCRE2_INFO_ALLOPTIONS, &all);
	return size > 0 && !(all & PCRE2_UTF);
}
CodeP compiled(const std::string &pattern, int l, int c) {
	thread_local std::unordered_map<std::string, CodeP> cache;
	thread_local CodeP recent[4]; // the patterns used last: a loop goes round between a few
	thread_local unsigned turn = 0;
	for (const CodeP &p : recent) if (p && p->pattern == pattern) return p;
	auto it = cache.find(pattern);
	if (it != cache.end()) return recent[turn++ % 4] = it->second;
	if (cache.size() >= 512) cache.clear();
	auto cd = std::make_shared<Code>();
	cd->pattern = pattern;
	cd->search = compileRaw(pattern, 0, l, c);
	cd->jitSearch = jitOk(cd->search);
	pcre2_pattern_info(cd->search, PCRE2_INFO_CAPTURECOUNT, &cd->groups);
	uint32_t n = 0, sz = 0;
	pcre2_pattern_info(cd->search, PCRE2_INFO_NAMECOUNT, &n);
	pcre2_pattern_info(cd->search, PCRE2_INFO_NAMEENTRYSIZE, &sz);
	PCRE2_SPTR tab = nullptr;
	pcre2_pattern_info(cd->search, PCRE2_INFO_NAMETABLE, &tab);
	for (uint32_t i = 0; i < n; i++, tab += sz) cd->names.push_back({std::string((const char *)tab + 2), (uint32_t)((tab[0] << 8) | tab[1])});
	std::sort(cd->names.begin(), cd->names.end(), [](const auto &a, const auto &b) { return a.second < b.second; }); // the name table is alphabetical: want pattern order
	cache[pattern] = cd;
	return recent[turn++ % 4] = cd;
}
bool exec(const Code &cd, pcre2_code *code, MatchData &m, const std::string &s, size_t from, uint32_t opts, int l, int c) {
	if (code == cd.search ? cd.jitSearch : cd.jitFull) {
		const int jr = pcre2_jit_match(code, (PCRE2_SPTR)s.data(), s.size(), from, opts & ~PCRE2_NO_UTF_CHECK, m.md, nullptr);
		if (jr >= 0) return true;
		if (jr == PCRE2_ERROR_NOMATCH) return false;
	}
	int rc = pcre2_match(code, (PCRE2_SPTR)s.data(), s.size(), from, opts, m.md, nullptr);
	if (rc == PCRE2_ERROR_JIT_STACKLIMIT) rc = pcre2_match(code, (PCRE2_SPTR)s.data(), s.size(), from, opts | PCRE2_NO_JIT, m.md, nullptr); // `(a|b)*` over a few KB: the interpreter works on the heap
	if (rc >= 0) return true;
	if (rc == PCRE2_ERROR_NOMATCH) return false;
	PCRE2_UCHAR buf[256]; // the search was given up (too much backtracking, text that is not UTF-8 for `(*UTF)`): that is not "no match"
	pcre2_get_error_message(rc, buf, sizeof buf);
	fail("RuntimeError", "Regex error: " + std::string((const char *)buf) + " (pattern '" + cd.pattern + "')", l, c);
}
void spansOf(const Code &cd, MatchData &m, std::vector<long long> &out) {
	PCRE2_SIZE *ov = pcre2_get_ovector_pointer(m.md);
	out.resize(2 * (size_t)cd.groups + 2);
	for (size_t g = 0; g <= cd.groups; g++) {
		const bool set = ov[2 * g] != PCRE2_UNSET;
		out[2 * g] = set ? (long long)ov[2 * g] : -1;
		out[2 * g + 1] = set ? (long long)ov[2 * g + 1] : -1;
	}
}
// every match, in order (after an empty match the next search forbids an empty match at the same place)
template <class F>
void each(const Code &cd, const std::string &s, const size_t &limit, int l, int c, F &&f) {
	MatchData m(cd);
	std::vector<long long> sp;
	size_t pos = 0, n = 0;
	uint32_t opts = 0;
	while (pos <= s.size() && n < limit && exec(cd, cd.search, m, s, pos, opts, l, c)) {
		spansOf(cd, m, sp);
		f(sp);
		n++;
		size_t e = (size_t)sp[1];
		opts = PCRE2_NO_UTF_CHECK | (e == (size_t)sp[0] ? PCRE2_NOTEMPTY_ATSTART : 0); // the first search checked the whole text; again for every match would be quadratic
		pos = e;
	}
}
std::string grp(const std::string &s, const std::vector<long long> &sp, size_t g) { return sp[2 * g] < 0 ? std::string() : s.substr((size_t)sp[2 * g], (size_t)(sp[2 * g + 1] - sp[2 * g])); }
// the replacement text: $1..$99 groups, $& the match, $` before, $' after, $<name>, $$ a dollar sign (anything else after $ is kept as written)
void expand(const Code &cd, const std::string &s, const std::vector<long long> &sp, const std::string &repl, std::string &out) {
	size_t ng = cd.groups;
	for (size_t i = 0; i < repl.size(); i++) {
		char ch = repl[i];
		if (ch != '$' || i + 1 >= repl.size()) {
			out += ch;
			continue;
		}
		char n = repl[i + 1];
		if (n == '$') { out += '$'; i++; }
		else if (n == '&') { out += grp(s, sp, 0); i++; }
		else if (n == '`') { out += s.substr(0, (size_t)sp[0]); i++; }
		else if (n == '\'') { out += s.substr((size_t)sp[1]); i++; }
		else if (n >= '0' && n <= '9') {
			size_t g = (size_t)(n - '0'), used = 1;
			if (i + 2 < repl.size() && repl[i + 2] >= '0' && repl[i + 2] <= '9' && g * 10 + (size_t)(repl[i + 2] - '0') <= ng) {
				g = g * 10 + (size_t)(repl[i + 2] - '0');
				used = 2;
			}
			if (g >= 1 && g <= ng) { out += grp(s, sp, g); i += used; }
			else out += ch;
		} else if (n == '<') {
			size_t e = repl.find('>', i + 2);
			bool done = false;
			if (e != std::string::npos) {
				std::string nm = repl.substr(i + 2, e - i - 2);
				for (auto &p : cd.names)
					if (p.first == nm) { out += grp(s, sp, p.second); i = e; done = true; break; }
			}
			if (!done) out += ch;
		} else out += ch;
	}
}

bool matchCode(Code &cd, const std::string &subject, int l, int c) {
	if (!cd.full) { cd.full = compileRaw(cd.pattern, PCRE2_ANCHORED | PCRE2_ENDANCHORED, l, c); cd.jitFull = jitOk(cd.full); }
	MatchData m(cd);
	return exec(cd, cd.full, m, subject, 0, 0, l, c);
}
std::vector<std::string> searchCode(Code &cd, const std::string &subject, int l, int c) {
	std::vector<std::string> r;
	each(cd, subject, 1, l, c, [&](const std::vector<long long> &sp) {
		r.reserve((size_t)cd.groups + 1);
		for (size_t g = 0; g <= cd.groups; g++) r.push_back(grp(subject, sp, g));
	});
	return r;
}
std::vector<std::string> findAllCode(Code &cd, const std::string &subject, int l, int c) {
	std::vector<std::string> r;
	each(cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &sp) { r.push_back(grp(subject, sp, 0)); });
	return r;
}
std::string replaceCode(Code &cd, const std::string &subject, const std::string &repl, int l, int c) {
	std::string out;
	size_t last = 0;
	bool plain = repl.find('$') == std::string::npos, any = false;
	each(cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &sp) {
		any = true;
		out.append(subject, last, (size_t)sp[0] - last);
		if (plain) out += repl;
		else expand(cd, subject, sp, repl, out);
		last = (size_t)sp[1];
	});
	if (!any) return subject;
	out.append(subject, last, std::string::npos);
	return out;
}
std::vector<std::vector<std::string>> findIterCode(Code &cd, const std::string &subject, int l, int c) {
	std::vector<std::vector<std::string>> r;
	each(cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &sp) {
		r.emplace_back().reserve((size_t)cd.groups + 1);
		for (size_t g = 0; g <= cd.groups; g++) r.back().push_back(grp(subject, sp, g));
	});
	return r;
}
// the code of a call site: kept in the site while the pattern is the same text, else looked up (a failed compile raises, as every call does)
Code &siteCode(RxSite &s, const std::string &pattern, int l, int c) {
	if (Code *cd = static_cast<Code *>(s.code.get()); cd && cd->pattern.size() == pattern.size() && !memcmp(cd->pattern.data(), pattern.data(), pattern.size())) return *cd;
	CodeP cp = compiled(pattern, l, c);
	s.code = cp;
	return *cp;
}
} // namespace

bool RegexMatch(const std::string &pattern, const std::string &subject, int l, int c) { return matchCode(*compiled(pattern, l, c), subject, l, c); }
std::vector<std::string> RegexSearch(const std::string &pattern, const std::string &subject, int l, int c) { return searchCode(*compiled(pattern, l, c), subject, l, c); }
std::vector<std::string> RegexFindAll(const std::string &pattern, const std::string &subject, int l, int c) { return findAllCode(*compiled(pattern, l, c), subject, l, c); }
bool RegexMatchAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c) { return matchCode(siteCode(s, pattern, l, c), subject, l, c); }
std::vector<std::string> RegexFindAllAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c) { return findAllCode(siteCode(s, pattern, l, c), subject, l, c); }
std::string RegexReplaceAt(RxSite &s, const std::string &pattern, const std::string &subject, const std::string &repl, int l, int c) { return replaceCode(siteCode(s, pattern, l, c), subject, repl, l, c); }
void RegexSearchAt(RxSite &s, const std::string &pattern, const std::string &subject, RxM &out, int l, int c) {
	Code &cd = siteCode(s, pattern, l, c);
	out.n = 0;
	out.spill = cd.groups >= RxM::MaxG;
	if (out.spill) { out.all = searchCode(cd, subject, l, c); return; }
	MatchData m(cd);
	if (!exec(cd, cd.search, m, subject, 0, 0, l, c)) return;
	const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(m.md);
	out.n = (size_t)cd.groups + 1;
	for (size_t g = 0; g < out.n; g++) { // a group that took no part reads as ""
		const bool set = ov[2 * g] != PCRE2_UNSET;
		out.ov[2 * g] = set ? ov[2 * g] : 0;
		out.ov[2 * g + 1] = set ? ov[2 * g + 1] : 0;
	}
	if (subject.size() <= RxM::Inline) { memcpy(out.buf, subject.data(), subject.size()); out.base = out.buf; }
	else { out.heap = subject; out.base = out.heap.data(); }
}
std::vector<std::vector<std::string>> RegexFindIter(const std::string &pattern, const std::string &subject, int l, int c) { return findIterCode(*compiled(pattern, l, c), subject, l, c); }
std::vector<std::vector<std::string>> RegexFindIterAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c) { return findIterCode(siteCode(s, pattern, l, c), subject, l, c); }
namespace {
std::vector<long long> spanCode(Code &cd, const std::string &subject, long long from, int l, int c) {
	std::vector<long long> sp;
	if (from < 0) from += (long long)subject.size();
	if (from < 0 || from > (long long)subject.size()) return sp;
	MatchData m(cd);
	if (exec(cd, cd.search, m, subject, (size_t)from, 0, l, c)) spansOf(cd, m, sp);
	return sp;
}
long long countCode(Code &cd, const std::string &subject, int l, int c) {
	long long n = 0;
	each(cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &) { n++; });
	return n;
}
} // namespace
std::vector<long long> RegexSpan(const std::string &pattern, const std::string &subject, long long from, int l, int c) { return spanCode(*compiled(pattern, l, c), subject, from, l, c); }
std::vector<long long> RegexSpanAt(RxSite &s, const std::string &pattern, const std::string &subject, long long from, int l, int c) { return spanCode(siteCode(s, pattern, l, c), subject, from, l, c); }
size_t RegexSpanLenAt(RxSite &s, const std::string &pattern, const std::string &subject, long long from, int l, int c) {
	Code &cd = siteCode(s, pattern, l, c);
	if (from < 0) from += (long long)subject.size();
	if (from < 0 || from > (long long)subject.size()) return 0;
	MatchData m(cd);
	return exec(cd, cd.search, m, subject, (size_t)from, 0, l, c) ? 2 * (size_t)cd.groups + 2 : 0;
}
bool RegexFoundAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c) {
	Code &cd = siteCode(s, pattern, l, c);
	MatchData m(cd);
	return exec(cd, cd.search, m, subject, 0, 0, l, c);
}
long long RegexCountAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c) { return countCode(siteCode(s, pattern, l, c), subject, l, c); }
std::vector<std::vector<long long>> RegexSpans(const std::string &pattern, const std::string &subject, int l, int c) {
	CodeP cd = compiled(pattern, l, c);
	std::vector<std::vector<long long>> r;
	each(*cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &sp) { r.push_back(sp); });
	return r;
}
std::vector<std::string> RegexNamed(const std::string &pattern, const std::string &subject, int l, int c) {
	CodeP cd = compiled(pattern, l, c);
	std::vector<std::string> r;
	each(*cd, subject, 1, l, c, [&](const std::vector<long long> &sp) {
		for (auto &nm : cd->names) {
			r.push_back(nm.first);
			r.push_back(grp(subject, sp, nm.second));
		}
	});
	return r;
}
long long RegexCount(const std::string &pattern, const std::string &subject, int l, int c) { return countCode(*compiled(pattern, l, c), subject, l, c); }
std::vector<std::string> RegexSplit(const std::string &pattern, const std::string &subject, long long maxsplit, int l, int c) {
	CodeP cd = compiled(pattern, l, c);
	std::vector<std::string> r;
	size_t last = 0;
	size_t limit = maxsplit > 0 ? (size_t)maxsplit : (size_t)-1;
	each(*cd, subject, limit, l, c, [&](const std::vector<long long> &sp) {
		if (sp[1] == sp[0] && ((size_t)sp[0] == 0 || (size_t)sp[0] >= subject.size())) { // an empty match at either end splits nothing
			if (maxsplit > 0) limit++; // and does not count
			return;
		}
		r.push_back(subject.substr(last, (size_t)sp[0] - last));
		for (size_t g = 1; g <= cd->groups; g++) r.push_back(grp(subject, sp, g)); // captured groups stay in the result, as in Python
		last = (size_t)sp[1];
	});
	r.push_back(subject.substr(last));
	return r;
}
std::string RegexReplace(const std::string &pattern, const std::string &subject, const std::string &repl, int l, int c) { return replaceCode(*compiled(pattern, l, c), subject, repl, l, c); }
std::string RegexReplaceWith(const std::string &pattern, const std::string &subject, const std::function<std::string(const std::vector<std::string> &)> &f, int l, int c) {
	CodeP cd = compiled(pattern, l, c);
	std::vector<std::vector<long long>> all; // collected first: f may use Regex itself
	each(*cd, subject, (size_t)-1, l, c, [&](const std::vector<long long> &sp) { all.push_back(sp); });
	std::string out;
	size_t last = 0;
	std::vector<std::string> gs;
	for (auto &sp : all) {
		out.append(subject, last, (size_t)sp[0] - last);
		gs.clear();
		for (size_t g = 0; g <= cd->groups; g++) gs.push_back(grp(subject, sp, g));
		out += f(gs);
		last = (size_t)sp[1];
	}
	out.append(subject, last, std::string::npos);
	return out;
}
std::string RegexEscape(const std::string &s) {
	std::string r;
	for (char ch : s) {
		if (!(isalnum((unsigned char)ch) || ch == '_' || (unsigned char)ch >= 0x80)) r += '\\';
		r += ch;
	}
	return r;
}
} // namespace ylt
