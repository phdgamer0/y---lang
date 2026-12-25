#include "ylang/diagnostics.hpp"
#include "ylang/explain.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cstring>
#include <unistd.h>

namespace {
bool useColor() {
	static const bool on = isatty(fileno(stderr)) && !std::getenv("NO_COLOR");
	return on;
}
string paint(const char *code, const string &s) {
	return useColor() ? string("\033[") + code + "m" + s + "\033[0m" : s;
}
const char *RED = "1;31", *YELLOW = "1;33", *BLUE = "1;34", *CYAN = "1;36", *BOLD = "1", *DIM = "2";

string sourceLine(const string &source, int line) {
	if (line <= 0)
		return "";
	size_t start = 0;
	for (int l = 1; l < line; l++) {
		start = source.find('\n', start);
		if (start == string::npos)
			return "";
		start++;
	}
	size_t end = source.find('\n', start);
	string text = source.substr(start, end == string::npos ? string::npos : end - start);
	if (!text.empty() && text.back() == '\r')
		text.pop_back();
	return text;
}

// A long line is quoted as a window around the column (like rustc), `...` marking what was cut. Columns are counted in code points so a caret stays under its character
// next to multi-byte UTF-8. `at` / `len` are byte positions in `text`; on return they are the caret's offset and length in displayed characters.
const size_t kMaxQuote = 120;
size_t cpCount(const string &t, size_t from, size_t to) {
	size_t n = 0;
	for (size_t i = from; i < to && i < t.size(); i++)
		if (((unsigned char)t[i] & 0xC0) != 0x80)
			n++;
	return n;
}
string quoteWindow(const string &text, size_t &at, size_t &len) {
	size_t total = cpCount(text, 0, text.size()), cpAt = cpCount(text, 0, at);
	size_t cpLen = cpCount(text, at, std::min(text.size(), at + len));
	if (len > 0 && cpLen == 0) cpLen = 1;
	if (total <= kMaxQuote) {
		at = cpAt;
		len = cpLen;
		return text;
	}
	cpLen = std::min<size_t>(cpLen, kMaxQuote / 2);
	size_t start = cpAt > kMaxQuote / 3 ? cpAt - kMaxQuote / 3 : 0; // a third before the column, the rest after
	size_t end = std::min(total, start + kMaxQuote);
	if (end - start < kMaxQuote) start = end > kMaxQuote ? end - kMaxQuote : 0;
	auto byteOf = [&](size_t cp) {
		size_t i = 0, n = 0;
		for (; i < text.size(); i++)
			if (((unsigned char)text[i] & 0xC0) != 0x80 && n++ == cp)
				break;
		return i;
	};
	size_t b0 = byteOf(start), b1 = byteOf(end);
	string r = text.substr(b0, b1 - b0);
	if (start > 0) r = "..." + r;
	if (end < total) r += "...";
	at = cpAt - start + (start > 0 ? 3 : 0);
	len = cpLen;
	return r;
}
std::map<string, string> &moduleSources() {
	static std::map<string, string> m;
	return m;
}
bool isWord(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

string location(const string &file, int line, int col) {
	string s = file + ":" + std::to_string(line);
	return col > 0 ? s + ":" + std::to_string(col) : s;
}
string callName(const string &fn) { return fn.empty() ? "<top level>" : fn + "()"; }
} // namespace

void registerModuleSource(const string &file, const string &source) { moduleSources()[file] = source; }
string diagSourceName = "<input>", diagSourceText;

Diagnostic toDiagnostic(const LangError &e, bool runtime) {
	Diagnostic d;
	d.severity = isWarningError(e) ? Severity::Warning : Severity::Error;
	d.kind = e.type;
	d.title = e.message;
	d.line = e.line;
	d.col = e.col;
	d.label = e.label;
	d.notes = e.notes;
	d.helps = e.helps;
	d.fixes = e.fixes;
	d.trace = e.trace;
	d.code = e.code;
	d.lineage = e.lineage;
	d.kindDoc = e.kindDoc;
	d.runtime = runtime;
	d.rethrown = e.rethrown;
	d.file = e.file;
	return d;
}

void renderDiagnostic(std::ostream &out, const Diagnostic &shown, const string &mainSource, const string &mainFileName) {
	Diagnostic d = shown;
	// an error inside an imported module quotes that module's file
	static const string noSource;
	const string *src = &mainSource;
	string fileName = mainFileName;
	if (!d.file.empty()) {
		fileName = d.file;
		auto it = moduleSources().find(d.file);
		src = it == moduleSources().end() ? &noSource : &it->second;
	}
	const string &source = *src;
	int atLine = 0; // the line quoted last: a diagnostic asks for its own line several times, each from the top of the file
	string atText;
	auto quoted = [&](int line) -> const string & {
		if (line != atLine)
			atText = sourceLine(source, line), atLine = line;
		return atText;
	};
	auto where_ = [&](const TraceEntry &t) { return location(t.file.empty() ? mainFileName : t.file, t.line, t.col); };
	// a position past the end of the file (an unclosed block): point at the end of the last line with text
	if (d.line > 0 && !source.empty() && quoted(d.line).empty()) {
		int last = d.line;
		while (last > 1 && sourceLine(source, last).find_first_not_of(" \t") == string::npos)
			last--;
		string t = sourceLine(source, last);
		if (last != d.line && !t.empty()) {
			d.line = last;
			d.col = (int)t.size();
		}
	}
	bool err = d.severity == Severity::Error;
	const char *color = err ? RED : YELLOW;
	out << paint(color, err ? "error" : "warning") << paint(color, "[" + (diagnosticCode(d.kind).empty() || (err && diagnosticCode(d.kind)[0] == 'W') ? "" : diagnosticCode(d.kind) + " ") + d.kind + "]") << paint(BOLD, ": " + d.title) << "\n";

	string text = quoted(d.line);
	int width = (int)std::to_string(std::max(d.line, 1)).size();
	string pad(width, ' ');
	// the header column is the one the underline lands on (the focused word), so it is printed once that is known
	auto header = [&](int col) {
		string where = d.line > 0 ? location(fileName, d.line, col) : fileName;
		if (!d.trace.empty() && !d.trace[0].function.empty() && !d.rethrown)
			where += "  in " + callName(d.trace[0].function);
		out << pad << paint(BLUE, "--> ") << where << "\n";
	};
	if (text.empty())
		header(d.col);

	if (!text.empty()) {
		// tabs become one space each so the underline lines up whatever the terminal's tab width
		std::replace(text.begin(), text.end(), '\t', ' ');
		int idx = d.col > 0 ? d.col - 1 : (int)text.find_first_not_of(' ');
		idx = std::clamp(idx, 0, (int)text.size());
		while (idx > 0 && idx < (int)text.size() && isWord(text[idx]) && isWord(text[idx - 1]))
			idx--; // land on the start of the word
		bool focused = false;
		for (size_t at = idx; !d.focus.empty() && (at = text.find(d.focus, at)) != string::npos; at++)
			if ((at == 0 || !isWord(text[at - 1])) && (at + d.focus.size() >= text.size() || !isWord(text[at + d.focus.size()]))) {
				idx = (int)at;
				focused = true;
				break;
			}
		header(focused ? idx + 1 : d.col);
		int len = 1;
		auto isOp = [](char c) { return c && std::strchr("+-=<>!&|*/", c); };
		if (idx < (int)text.size() && isOp(text[idx])) // `--`, `==`, `<=`: underline the whole operator
			while (idx + len < (int)text.size() && isOp(text[idx + len]))
				len++;
		else if (idx < (int)text.size() && isWord(text[idx]))
			while (idx + len < (int)text.size() && isWord(text[idx + len]))
				len++;
		else if (idx < (int)text.size() && (text[idx] == '"' || text[idx] == '\'')) {
			size_t close = text.find(text[idx], idx + 1);
			len = close == string::npos ? (int)text.size() - idx : (int)(close - idx) + 1;
		}
		out << pad << paint(BLUE, " |") << "\n";
		size_t qAt = idx, qLen = len;
		string shownText = quoteWindow(text, qAt, qLen);
		out << paint(BLUE, std::to_string(d.line) + " | ") << shownText << "\n";
		out << pad << paint(BLUE, " | ") << string(qAt, ' ') << paint(color, string(qLen, '^') + (d.label.empty() ? "" : " " + d.label)) << "\n";
	}

	auto line = [&](const char *what, const string &msg) {
		out << pad << paint(BLUE, " = ") << paint(BOLD, what) << ": " << msg << "\n";
	};
	if (d.runtime && err) {
		string chain; // a user-defined error: its ancestry; a built-in one: what it means
		for (size_t i = 1; i < d.lineage.size(); i++)
			chain += (i > 1 ? " -> " : "") + d.lineage[i];
		const ErrorTypeInfo *info = findErrorType(d.kind);
		// a built-in type always shows what it means; only a user-defined one shows the classes it inherits
		string about = info ? ": " + (d.kindDoc.empty() ? string(info->doc) : d.kindDoc) : (chain.empty() ? "" : " inherits " + chain);
		line("note", d.kind + " (code " + std::to_string(d.code) + ")" + about);
	}
	for (const auto &n : d.notes)
		line("note", n);
	for (const auto &h : d.helps)
		line("help", h);
	for (const auto &f : d.fixes) {
		string fixed = quoted(f.line);
		line("suggestion", f.what);
		if (!fixed.empty() && applyFix(fixed, f)) {
			std::replace(fixed.begin(), fixed.end(), '\t', ' ');
			string num = std::to_string(f.line);
			string orig = quoted(f.line);
			std::replace(orig.begin(), orig.end(), '\t', ' ');
			size_t diff = 0; // a long line is quoted around its first changed character
			while (diff < orig.size() && diff < fixed.size() && orig[diff] == fixed[diff]) diff++;
			size_t fLen = 0;
			fixed = quoteWindow(fixed, diff, fLen);
			out << string(num.size() < pad.size() ? pad.size() - num.size() : 0, ' ') << paint(BLUE, num + " ~ ") << paint(CYAN, fixed) << "\n";
		}
	}
	if (d.rethrown && !d.trace.empty() && d.trace[0].line > 0)
		line("note", "caught and thrown again in " + callName(d.trace[0].function) + " at " + where_(d.trace[0]));
	size_t first = 1;
	if (d.trace.size() > first && d.trace[first].line > 0) {
		// callers, most recent first; a run of identical frames (deep recursion) prints once with a count
		out << pad << paint(BLUE, " = ") << paint(BOLD, "called from") << ":\n";
		for (size_t i = first; i < d.trace.size();) {
			if (d.trace[i].line <= 0) { // the call that starts main() has no source line
				i++;
				continue;
			}
			auto &nx = d.trace[std::min(i + 1, d.trace.size() - 1)];
			if (d.trace[i].function.empty() && i + 1 < d.trace.size() && nx.line == d.trace[i].line && nx.col == d.trace[i].col && nx.file == d.trace[i].file) { // the entry frame of a callback a native ran: the call that follows is the real one
				i++;
				continue;
			}
			size_t j = i;
			while (j + 1 < d.trace.size() && d.trace[j + 1].function == d.trace[i].function && d.trace[j + 1].line == d.trace[i].line && d.trace[j + 1].file == d.trace[i].file)
				j++;
			out << pad << "     " << callName(d.trace[i].function) << paint(DIM, " at " + where_(d.trace[i]));
			if (j > i)
				out << paint(DIM, "  (x" + std::to_string(j - i + 1) + ")");
			out << "\n";
			i = j + 1;
		}
	}
	out << "\n";
}

void renderSummary(std::ostream &out, const string &fileName, int errors, int warnings, bool aborted) {
	auto plural = [](int n, const char *w) { return std::to_string(n) + " " + w + (n == 1 ? "" : "s"); };
	if (errors > 0) {
		string counts = plural(errors, "error") + (warnings ? ", " + plural(warnings, "warning") : "");
		out << paint(RED, "error") << paint(BOLD, ": " + string(aborted ? "could not compile " : "") + fileName + " (" + counts + ")") << "\n";
	} else if (warnings > 0)
		out << paint(YELLOW, "warning") << paint(BOLD, ": " + fileName + " (" + plural(warnings, "warning") + ")") << "\n";
}

bool applyFix(string &text, const Fix &f) {
	auto wordLike = [](const string &w) { return !w.empty() && isWord(w.front()) && isWord(w.back()); };
	auto find = [&](size_t from) {
		for (size_t at = from; (at = text.find(f.oldText, at)) != string::npos; at++) {
			// a name must match a whole word (`x` is not the x of `max`)
			if (wordLike(f.oldText) && ((at > 0 && isWord(text[at - 1])) || (at + f.oldText.size() < text.size() && isWord(text[at + f.oldText.size()]))))
				continue;
			return at;
		}
		return string::npos;
	};
	if (f.oldText.empty()) { // pure insertion at col
		size_t at = std::min<size_t>(f.col > 0 ? f.col - 1 : 0, text.size());
		while (at > 0 && text[at - 1] == ' ')
			at--; // `if x {` becomes `if x: {`
		text.insert(at, f.newText);
		return true;
	}
	size_t at = find(std::min<size_t>(f.col > 0 ? f.col - 1 : 0, text.size()));
	if (at == string::npos)
		at = find(0);
	if (at == string::npos)
		return false;
	text.replace(at, f.oldText.size(), f.newText);
	return true;
}

string closestMatch(const string &name, const std::vector<string> &candidates) {
	// optimal string alignment distance: insert, delete, substitute, swap two neighbours; case-insensitive
	auto distance = [](const string &a, const string &b) {
		std::vector<std::vector<int>> d(a.size() + 1, std::vector<int>(b.size() + 1));
		for (size_t i = 0; i <= a.size(); i++)
			d[i][0] = (int)i;
		for (size_t j = 0; j <= b.size(); j++)
			d[0][j] = (int)j;
		for (size_t i = 1; i <= a.size(); i++)
			for (size_t j = 1; j <= b.size(); j++) {
				int cost = std::tolower(a[i - 1]) != std::tolower(b[j - 1]);
				d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
				if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1])
					d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
			}
		return d[a.size()][b.size()];
	};
	string best;
	// about one typo per three letters; two-letter names may differ by one
	int bestDist = name.size() < 2 ? 0 : std::max<int>(2, (int)name.size() / 3 + 1);
	for (const auto &c : candidates) {
		if (c == name || c.empty())
			continue;
		// a typo rarely hits the first letter (`cnt` is not `int`, `MyCustomError` is not `SystemError`)
		if (std::tolower(name[0]) != std::tolower(c[0]) && !(name.size() > 1 && c.size() > 1 && std::tolower(name[0]) == std::tolower(c[1]) && std::tolower(name[1]) == std::tolower(c[0])))
			continue;
		int dist = distance(name, c);
		if (dist < bestDist) {
			best = c;
			bestDist = dist;
		}
	}
	return best;
}
