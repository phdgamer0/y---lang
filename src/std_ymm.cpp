// Embedded y-- standard modules (see include/ylang/std_ymm.hpp). The texts live in src/stdymm/*.ymm; CMake turns them into std_ymm_data.inc.
#include "ylang/std_ymm.hpp"
#include "ylang/lexer.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace {
struct StdSrc {
	const char *file;
	const char *text;
};
// file name -> text; a long file is several rows (CMakeLists.txt says why)
const std::map<std::string, std::string> &stdFiles() {
	static const std::map<std::string, std::string> files = [] {
		const StdSrc rows[] = {
#include "std_ymm_data.inc"
		    {nullptr, nullptr}};
		std::map<std::string, std::string> m;
		for (const StdSrc *r = rows; r->file; r++) m[r->file] += r->text;
		return m;
	}();
	return files;
}

struct Export {
	const char *module, *name, *file;
};
// module.name -> the embedded file that defines it
const Export kExports[] = {
    {"Collections", "Deque", "deque.ymm"},
    {"Collections", "DefaultDict", "defaultdict.ymm"},
    {"Collections", "OrderedMap", "orderedmap.ymm"},
    {"Collections", "CappedList", "cappedlist.ymm"},
    {"Collections", "BitSet", "bitset.ymm"},
    {"Collections", "NativeBitSet", "nativebitset.ymm"},
    {"Collections", "NativeOrderedMap", "orderedmap.ymm"},
    {"Collections", "FixedArray", "fixedarray.ymm"},
    {"Time", "Date", "datetime.ymm"},
    {"Time", "DateTime", "datetime.ymm"},
    {"Time", "TimeDelta", "datetime.ymm"},
    {"Time", "date_from_days", "datetime.ymm"},
    {"Time", "date_today", "datetime.ymm"},
    {"Time", "datetime_from_micros", "datetime.ymm"},
    {"Time", "datetime_at", "datetime.ymm"},
    {"Time", "datetime_now", "datetime.ymm"},
    {"Time", "datetime_parse", "datetime.ymm"},
    {"Time", "datetime_parse_iso", "datetime.ymm"},
    {"Time", "datetime_local_now", "datetime.ymm"},
    {"Time", "timedelta_parse", "datetime.ymm"},
    {"Time", "Zone", "datetime.ymm"},
    {"Time", "Pick", "datetime.ymm"},
    {"Time", "zone_utc", "datetime.ymm"},
    {"Time", "zone_local", "datetime.ymm"},
    {"Time", "zone_posix", "datetime.ymm"},
    {"Time", "zone_dirs", "datetime.ymm"},
    {"Time", "datetime_zoned", "datetime.ymm"},
    {"Random", "Generator", "generator.ymm"},
    {"Random", "shuffle", "generator.ymm"},
    {"Random", "choice", "generator.ymm"},
    {"Random", "sample", "generator.ymm"},
    {"Strings", "replace_many", "strings.ymm"},
    {"Strings", "split_any", "strings.ymm"},
    {"Strings", "split_nonempty", "strings.ymm"},
    {"Strings", "longest_common_prefix", "strings.ymm"},
    {"Strings", "longest_common_suffix", "strings.ymm"},
    {"Types", "Number", "types.ymm"},
    {"Types", "Integral", "types.ymm"},
    {"Types", "Floating", "types.ymm"},
    {"Types", "Signed", "types.ymm"},
    {"Types", "Unsigned", "types.ymm"},
    {"Types", "FixedWidth", "types.ymm"},
    {"Types", "Scalar", "types.ymm"},
    {"Types", "Hashable", "types.ymm"},
    {"Types", "Ordered", "types.ymm"},
    {"Types", "Iterable", "types.ymm"},
    {"Types", "Collection", "types.ymm"},
    {"Process", "Child", "child.ymm"},
    {"Process", "start", "child.ymm"},
};
const Export *findExport(const std::string &mod, const std::string &name) {
	for (auto &e : kExports)
		if (mod == e.module && name == e.name) return &e;
	return nullptr;
}
bool isStdModule(const std::string &mod) {
	for (auto &e : kExports)
		if (mod == e.module) return true;
	return false;
}
} // namespace

std::string stdYmmFile(const std::string &file) {
	namespace fs = std::filesystem;
	const auto found = stdFiles().find(file);
	if (found == stdFiles().end()) return "";
	const std::string &text = found->second;
	unsigned long long h = 1469598103934665603ULL; // the cache folder is named after the content, so an older ymm never reads a newer module
	for (const auto &f : stdFiles())
		for (const char c : f.second) h = (h ^ (unsigned char)c) * 1099511628211ULL;
	std::error_code ec;
	fs::path dir = fs::temp_directory_path(ec) / ("ymm-std-" + std::to_string(h));
	fs::path target = dir / file;
	auto holds = [](const fs::path &p, const std::string &want) { // the folder is in a shared temp directory: only a file with exactly this text is used
		std::ifstream in(p, std::ios::binary);
		return in && std::string(std::istreambuf_iterator<char>(in), {}) == want;
	};
	if (holds(target, text)) return target.string();
	fs::create_directories(dir, ec);
	for (const auto &f : stdFiles()) { // every module is written: nativebitset.ymm imports bitset.ymm by its file name
		const std::string b = f.second;
		fs::path tgt = dir / f.first;
		if (holds(tgt, b)) continue;
		fs::path part = dir / (f.first + ".part" + std::to_string((unsigned long long)(size_t)&b));
		{
			std::ofstream out(part, std::ios::binary);
			out << b;
		}
		fs::rename(part, tgt, ec); // atomic: parallel runs see the whole file or none
		if (ec) fs::remove(part, ec);
	}
	return holds(target, text) ? target.string() : "";
}

// The path of `file` with some of its names replaced (outside strings), next to the original in the cache folder.
static std::string stdYmmRenamed(const std::string &file, const std::map<std::string, std::string> &names) {
	namespace fs = std::filesystem;
	const std::string base = stdYmmFile(file);
	if (base.empty() || names.empty()) return base;
	const std::string &text = stdFiles().at(file);
	std::string out, tag;
	auto word = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
	for (size_t i = 0; i < text.size();) {
		size_t j = i + 1;
		if (text[i] == '"') {
			while (j < text.size() && text[j] != '"') j += text[j] == '\\' ? 2 : 1;
			j = std::min(j + 1, text.size());
		} else if (text[i] == '~') // a comment
			while (j < text.size() && text[j] != '\n') j++;
		else if (word(text[i]))
			while (j < text.size() && word(text[j])) j++;
		const std::string w = text.substr(i, j - i);
		auto it = i > 0 && text[i - 1] == '.' ? names.end() : names.find(w);
		out += it == names.end() ? w : it->second;
		i = j;
	}
	for (auto &kv : names) tag += kv.second + ".";
	const fs::path target = fs::path(base).parent_path() / (tag + file);
	auto holds = [&] {
		std::ifstream in(target, std::ios::binary);
		return in && std::string(std::istreambuf_iterator<char>(in), {}) == out;
	};
	if (!holds()) {
		std::error_code ec;
		const fs::path part = target.string() + ".part" + std::to_string((unsigned long long)(size_t)&out);
		{ std::ofstream(part, std::ios::binary) << out; }
		fs::rename(part, target, ec);
		if (ec) fs::remove(part, ec);
	}
	return holds() ? target.string() : "";
}

void rewriteStdImports(std::vector<Token> &t) {
	// A name of ours that the program also uses bare, without importing it from the module, is the program's own (`Process.start` next to a function
	// `start`): our class or function gets the name Module_name in this file.
	std::set<std::string> bare, asked;
	for (size_t i = 0; i < t.size(); i++) {
		if (t[i].type == TokenType::IDENTIFIER && (i == 0 || t[i - 1].type != TokenType::DOT)) bare.insert(t[i].value);
		if (t[i].type != TokenType::FROM || i + 1 >= t.size() || t[i + 1].type != TokenType::IDENTIFIER || !isStdModule(t[i + 1].value)) continue;
		for (size_t k = i; k-- > 0 && t[k].type != TokenType::IMPORT;) asked.insert(t[i + 1].value + "." + t[k].value);
	}
	auto shown = [&](const std::string &mod, const std::string &name) {
		const bool own = bare.count(name) && !asked.count(mod + "." + name) && !asked.count(mod + ".*") && name.compare(0, 6, "Native") != 0;
		return own ? mod + "_" + name : name;
	};
	std::set<std::string> need; // "Module.Name" of the classes to import from their embedded file
	std::vector<Token> out;
	out.reserve(t.size());
	for (size_t i = 0; i < t.size();) {
		if (t[i].type == TokenType::IMPORT && i + 1 < t.size() && t[i + 1].value == "Types" && (i + 2 >= t.size() || (t[i + 2].type != TokenType::FROM && t[i + 2].type != TokenType::COMMA)))
			need.insert("Types.Number"); // `import Types` that nothing uses: there is no module at run time, so the import has to go
		if (t[i].type == TokenType::IMPORT) { // import a, B, c from Module
			size_t k = i + 1;
			std::vector<size_t> names;
			bool star = false;
			while (k < t.size() && (t[k].type == TokenType::IDENTIFIER || t[k].type == TokenType::STAR || t[k].type == TokenType::COMMA)) {
				if (t[k].type == TokenType::IDENTIFIER) names.push_back(k);
				if (t[k].type == TokenType::STAR) star = true;
				k++;
			}
			if (k + 1 < t.size() && t[k].type == TokenType::FROM && t[k + 1].type == TokenType::IDENTIFIER && isStdModule(t[k + 1].value) && (k + 2 >= t.size() || t[k + 2].type != TokenType::STRING)) {
				const std::string mod = t[k + 1].value;
				std::vector<size_t> keep;
				for (size_t n : names) {
					if (findExport(mod, t[n].value)) need.insert(mod + "." + t[n].value);
					else keep.push_back(n);
				}
				if (star)
					for (auto &e : kExports)
						if (mod == e.module) need.insert(mod + "." + e.name);
				if (names.size() == keep.size() && !star) { // nothing of ours: copy as is
					for (size_t j = i; j <= k + 1; j++) out.push_back(t[j]);
				} else if (!keep.empty() || (star && mod != "Types")) { // (Types has nothing at run time)
					out.push_back(t[i]);
					bool first = true;
					if (star) {
						Token s = t[i];
						s.type = TokenType::STAR;
						s.value = "*";
						out.push_back(s);
						first = false;
					}
					for (size_t n : keep) {
						if (!first) {
							Token c = t[n];
							c.type = TokenType::COMMA;
							c.value = ",";
							out.push_back(c);
						}
						out.push_back(t[n]);
						first = false;
					}
					out.push_back(t[k]);
					out.push_back(t[k + 1]);
				} // else: the whole statement was ours, drop it
				i = k + 2;
				continue;
			}
		}
		if (t[i].type == TokenType::IDENTIFIER && i + 2 < t.size() && t[i + 1].type == TokenType::DOT && t[i + 2].type == TokenType::IDENTIFIER && (i == 0 || t[i - 1].type != TokenType::DOT) && isStdModule(t[i].value))
			if (findExport(t[i].value, t[i + 2].value)) { // Module.Name -> Name
				need.insert(t[i].value + "." + t[i + 2].value);
				out.push_back(t[i + 2]);
				out.back().value = shown(t[i].value, t[i + 2].value);
				i += 3;
				continue;
			}
		if (t[i].type == TokenType::IDENTIFIER && (t[i].value == "bitset" || t[i].value == "ordered_map") && i + 1 < t.size() && t[i + 1].type == TokenType::LBRACKET && (i == 0 || t[i - 1].type != TokenType::DOT) && !g_stdNativeContainers)
			need.insert(t[i].value == "bitset" ? "Collections.NativeBitSet" : "Collections.NativeOrderedMap"); // the strict native types run on these classes (D187)
		out.push_back(t[i]);
		i++;
	}
	if (need.empty()) return;
	{ // `import Collections` whose every use was a class we moved: the import would only warn "unused"
		std::set<std::string> mods;
		for (auto &mn : need) mods.insert(mn.substr(0, mn.find('.')));
		for (auto &m : mods) {
			int uses = 0;
			for (size_t i = 0; i < out.size(); i++)
				if (out[i].type == TokenType::IDENTIFIER && out[i].value == m && !(i > 0 && (out[i - 1].type == TokenType::IMPORT || out[i - 1].type == TokenType::FROM))) uses++;
			if (uses) continue;
			for (size_t i = 0; i + 1 < out.size(); i++)
				if (out[i].type == TokenType::IMPORT && out[i + 1].type == TokenType::IDENTIFIER && out[i + 1].value == m && (i + 2 >= out.size() || (out[i + 2].type != TokenType::COMMA && out[i + 2].type != TokenType::FROM))) {
					out.erase(out.begin() + i, out.begin() + i + 2);
					break;
				}
		}
	}
	std::set<std::string> files; // a file is imported whole: a function of it may return one of its classes
	for (auto &mn : need) files.insert(findExport(mn.substr(0, mn.find('.')), mn.substr(mn.find('.') + 1))->file);
	for (auto &e : kExports)
		if (files.count(e.file)) need.insert(std::string(e.module) + "." + e.name);
	std::vector<Token> head;
	std::map<std::string, std::vector<std::string>> perFile; // one import statement per file: a generic class imported twice would be defined twice
	std::map<std::string, std::map<std::string, std::string>> renamed;
	for (auto &mn : need) {
		size_t dot = mn.find('.');
		const Export *e = findExport(mn.substr(0, dot), mn.substr(dot + 1));
		const std::string as = shown(e->module, e->name);
		perFile[e->file].push_back(as);
		if (as != e->name) renamed[e->file][e->name] = as;
	}
	for (auto &pf : perFile) {
		std::string path = stdYmmRenamed(pf.first, renamed[pf.first]);
		if (path.empty()) continue;
		auto mk = [&](TokenType ty, const std::string &v) { head.push_back(Token{ty, v, 1, 1, {}}); };
		mk(TokenType::IMPORT, "import");
		for (size_t i = 0; i < pf.second.size(); i++) {
			if (i) mk(TokenType::COMMA, ",");
			mk(TokenType::IDENTIFIER, pf.second[i]);
		}
		mk(TokenType::FROM, "from");
		mk(TokenType::STRING, path);
	}
	out.insert(out.begin(), head.begin(), head.end());
	t.swap(out);
}
