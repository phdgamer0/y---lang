// Signatures of external libraries for `#mode=strict` (docs/libraries.md). The library kit (y-lib-kit/ymmlib.hpp) writes a
// description file <Module>.json (YMM_LIB_DESCRIBE=<folder>), one `sig` row per function in the notation of src/strict_sigs.cpp.
// The checker reads that file from the folder of the liby-<name>.so the VM would load (same search path as Interpreter::resolveImport),
// registers the rows in the signature tables, and the library then types like a built-in module. A future ylib.json manifest carries
// the same rows in its `signatures` array (same row notation; an instance method is written without the leading '@').
#include "ylang/strict_sigs.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace {

// ---- a small JSON reader: the description files are machine-written, so this accepts exactly JSON and nothing clever
struct J {
	enum K { Null, Bool, Num, Str, Arr, Obj } k = Null;
	std::string s;
	double n = 0;
	bool b = false;
	std::vector<J> a;
	std::vector<std::pair<std::string, J>> o;
	const J *get(const std::string &key) const {
		for (auto &kv : o)
			if (kv.first == key) return &kv.second;
		return nullptr;
	}
	std::string str(const std::string &key) const {
		const J *v = get(key);
		return v && v->k == Str ? v->s : "";
	}
};
struct JP {
	const std::string &t;
	size_t i = 0;
	bool ok = true;
	explicit JP(const std::string &x) : t(x) {}
	void ws() {
		while (i < t.size() && isspace((unsigned char)t[i])) i++;
	}
	std::string string() {
		std::string r;
		i++; // the opening quote
		while (i < t.size() && t[i] != '"') {
			char c = t[i++];
			if (c != '\\' || i >= t.size()) { r += c; continue; }
			char e = t[i++];
			switch (e) {
			case 'n': r += '\n'; break;
			case 't': r += '\t'; break;
			case 'r': r += '\r'; break;
			case 'b': r += '\b'; break;
			case 'f': r += '\f'; break;
			case 'u': { // \uXXXX as UTF-8 (the descriptions are text; surrogate pairs are not joined)
				unsigned cp = 0;
				for (int d = 0; d < 4 && i < t.size(); d++) cp = cp * 16 + (unsigned)(isdigit((unsigned char)t[i]) ? t[i] - '0' : (tolower((unsigned char)t[i]) - 'a' + 10)), i++;
				if (cp < 0x80) r += (char)cp;
				else if (cp < 0x800) { r += (char)(0xC0 | (cp >> 6)); r += (char)(0x80 | (cp & 0x3F)); }
				else { r += (char)(0xE0 | (cp >> 12)); r += (char)(0x80 | ((cp >> 6) & 0x3F)); r += (char)(0x80 | (cp & 0x3F)); }
				break;
			}
			default: r += e;
			}
		}
		i++; // the closing quote
		return r;
	}
	J value(int depth = 0) {
		J v;
		ws();
		if (i >= t.size() || depth > 64) { ok = false; return v; }
		char c = t[i];
		if (c == '{') {
			v.k = J::Obj;
			i++;
			ws();
			if (i < t.size() && t[i] == '}') { i++; return v; }
			while (ok) {
				ws();
				if (i >= t.size() || t[i] != '"') { ok = false; break; }
				std::string key = string();
				ws();
				if (i >= t.size() || t[i] != ':') { ok = false; break; }
				i++;
				v.o.emplace_back(key, value(depth + 1));
				ws();
				if (i < t.size() && t[i] == ',') { i++; continue; }
				if (i < t.size() && t[i] == '}') { i++; break; }
				ok = false;
			}
		} else if (c == '[') {
			v.k = J::Arr;
			i++;
			ws();
			if (i < t.size() && t[i] == ']') { i++; return v; }
			while (ok) {
				v.a.push_back(value(depth + 1));
				ws();
				if (i < t.size() && t[i] == ',') { i++; continue; }
				if (i < t.size() && t[i] == ']') { i++; break; }
				ok = false;
			}
		} else if (c == '"') {
			v.k = J::Str;
			v.s = string();
		} else if (t.compare(i, 4, "true") == 0) {
			v.k = J::Bool, v.b = true, i += 4;
		} else if (t.compare(i, 5, "false") == 0) {
			v.k = J::Bool, i += 5;
		} else if (t.compare(i, 4, "null") == 0) {
			i += 4;
		} else {
			size_t b = i;
			while (i < t.size() && (isdigit((unsigned char)t[i]) || strchr("+-.eE", t[i]))) i++;
			if (b == i) { ok = false; return v; }
			v.k = J::Num;
			v.n = atof(t.substr(b, i - b).c_str());
		}
		return v;
	}
};

bool readFile(const std::string &path, std::string &out) {
	std::ifstream f(path, std::ios::binary);
	if (!f) return false;
	std::ostringstream ss;
	ss << f.rdbuf();
	out = ss.str();
	return true;
}
bool exists(const std::string &path) { return std::ifstream(path).good(); }

struct Entry {
	std::unique_ptr<StrictLib> lib;
	std::string problem;
	std::map<std::string, std::vector<std::pair<std::string, long long>>> enumMembers; // "Mod.Enum" -> members
};
std::map<std::string, Entry> &entries() {
	static std::map<std::string, Entry> m;
	return m;
}
std::map<std::string, std::string> &typeOwner() { // "KitTest.Buffer" -> "KitTest"
	static std::map<std::string, std::string> m;
	return m;
}
std::map<std::string, TypeP> &typeTable() {
	static std::map<std::string, TypeP> m;
	return m;
}

// the folder of the liby-<name>.so the VM would load: the VM's search order (Interpreter::resolveImport)
std::string libraryFolder(const std::string &lib, std::string &soFile) {
#ifdef _WIN32
	const std::string prefix = "y-", suffix = ".dll";
#elif defined(__APPLE__)
	const std::string prefix = "liby-", suffix = ".dylib";
#else
	const std::string prefix = "liby-", suffix = ".so";
#endif
	std::string lower = lib;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
	const char *home = getenv("HOME") ? getenv("HOME") : getenv("USERPROFILE");
	for (const std::string &name : {lib, lower}) {
		std::vector<std::string> dirs = {".", "build"};
		if (home) dirs.push_back(std::string(home) + "/.yenv/lib");
		for (const std::string &d : dirs)
			if (exists(d + "/" + prefix + name + suffix)) {
				soFile = d + "/" + prefix + name + suffix;
				return d;
			}
	}
	return "";
}

void addTypeName(std::map<std::string, TypeP> &names, const std::string &mod, const std::string &bare, TypeP t) {
	names[bare] = t;
	names[mod + "." + bare] = t;
	typeTable()[mod + "." + bare] = t;
	typeOwner()[mod + "." + bare] = mod;
}

// a library that builds several modules has one ylib.json with `modules: [{"module": "Http", ..., signatures}, ...]`
const J *moduleEntry(const J &root, const std::string &module) {
	const J *ms = root.get("modules");
	if (ms && ms->k == J::Arr)
		for (const J &m : ms->a)
			if (m.k == J::Obj && m.str("module") == module && (m.get("functions") || m.get("classes") || m.get("signatures"))) return &m;
	return nullptr;
}

bool load(const std::string &module, const std::string &path, const J &rootIn, Entry &e, std::string &problem) {
	const J &root = rootIn.k == J::Obj && moduleEntry(rootIn, module) ? *moduleEntry(rootIn, module) : rootIn;
	if (root.k != J::Obj) { problem = "the signature file '" + path + "' is not a JSON object"; return false; }
	auto lib = std::make_unique<StrictLib>();
	lib->module = module;
	lib->file = path;
	std::map<std::string, TypeP> names;
	const J *classes = root.get("classes"), *enums = root.get("enums"), *values = root.get("values"), *fns = root.get("functions"), *sigs = root.get("signatures");
	// the class and enum names first: the rows name them
	if (classes && classes->k == J::Arr)
		for (const J &c : classes->a) {
			std::string n = c.str("name");
			if (n.empty()) continue;
			std::string q = module + "." + n;
			lib->classes[n] = q;
			if (!c.str("parent").empty()) lib->parent[q] = module + "." + c.str("parent");
			strictAddLibOpaque(q, c.str("parent").empty() ? "" : module + "." + c.str("parent")); // before any row of the class is parsed
			addTypeName(names, module, n, tClass(q));
		}
	if (enums && enums->k == J::Arr)
		for (const J &en : enums->a) {
			std::string n = en.str("name");
			if (n.empty()) continue;
			lib->enums[n] = module + "." + n;
			addTypeName(names, module, n, tInt());
			const J *ms = en.get("members");
			if (ms && ms->k == J::Arr)
				for (const J &m : ms->a)
					if (m.k == J::Arr && m.a.size() == 2 && m.a[0].k == J::Str)
						e.enumMembers[module + "." + n].push_back({m.a[0].s, (long long)m.a[1].n});
		}
	auto row = [&](const J &f, bool instance) {
		std::string sig = f.str("sig");
		const J *ps = f.get("params");
		bool anyRef = false;
		if (ps && ps->k == J::Arr)
			for (const J &p : ps->a) { const J *r = p.get("ref"); anyRef |= r && r->k == J::Bool && r->b; }
		if (anyRef && !sig.empty()) { // a reference out-parameter is written `@T` in the row: the call passes `@x`
			size_t open = sig.find('('), close = sig.rfind(") -> ");
			if (open != std::string::npos && close != std::string::npos && ps->a.size() > 0) {
				std::string rebuilt = sig.substr(0, open + 1);
				for (size_t i = 0; i < ps->a.size(); i++) {
					const J &p = ps->a[i];
					const J *r = p.get("ref"), *v = p.get("variadic"), *o = p.get("optional");
					bool isRef = r && r->k == J::Bool && r->b;
					rebuilt += std::string(i ? ", " : "") + (v && v->k == J::Bool && v->b ? "*" : "") + (isRef ? "@" : "") + p.str("type") + (o && o->k == J::Bool && o->b && !(v && v->b) ? "?" : "");
				}
				sig = rebuilt + sig.substr(close);
			}
		}
		if (!sig.empty()) strictAddLibRow(sig, instance, names);
	};
	// module constants: `values`, and the name of every class or enum that has members to reach (`Shade.DARK`, `Pt.LIMIT`)
	std::map<std::string, TypeP> modConsts;
	if (values && values->k == J::Arr)
		for (const J &v : values->a)
			modConsts[v.str("name")] = strictParseLibType(v.str("type"), names);
	if (fns && fns->k == J::Arr)
		for (const J &f : fns->a) row(f, false);
	if (classes && classes->k == J::Arr)
		for (const J &c : classes->a) {
			std::string n = c.str("name"), q = module + "." + n;
			const J *ctor = c.get("constructor");
			bool hasCtor = ctor && ctor->k == J::Obj;
			if (hasCtor) row(*ctor, false);
			const J *ms = c.get("methods"), *ss = c.get("statics"), *ks = c.get("constants"), *props = c.get("properties");
			if (props && props->k == J::Arr)
				for (const J &pr : props->a) {
					const J *ro = pr.get("readonly");
					strictAddLibField(q, pr.str("name"), strictParseLibType(pr.str("type"), names), ro && ro->k == J::Bool && ro->b);
				}
			if (ms && ms->k == J::Arr)
				for (const J &m : ms->a) row(m, true);
			if (ss && ss->k == J::Arr)
				for (const J &m : ss->a) row(m, false);
			std::map<std::string, TypeP> kc;
			if (ks && ks->k == J::Arr)
				for (const J &k : ks->a) kc[k.str("name")] = strictParseLibType(k.str("type"), names);
			bool hasStatics = (ss && ss->k == J::Arr && !ss->a.empty()) || !kc.empty();
			if (hasStatics) {
				strictAddLibConstants(q, kc);
				modConsts[n] = tModule(q); // `Pt.origin()`, `Pt.LIMIT` (a class with a constructor is also called: `Mod.Class(...)` is a function row)
			}
		}
	if (enums && enums->k == J::Arr)
		for (const J &en : enums->a) {
			std::string n = en.str("name"), q = module + "." + n;
			std::map<std::string, TypeP> mc;
			for (auto &m : e.enumMembers[q]) mc[m.first] = tInt();
			strictAddLibConstants(q, mc);
			modConsts[n] = tModule(q);
			for (const char *r : {"names() -> list[str]", "values() -> list[int]", "items() -> list[tuple[str, int]]", "count() -> int", "name(int) -> str", "value(str) -> int"}) // what every y-- Enum has
				strictAddLibRow("@" + q + "." + r, false, names);
		}
	if (sigs && sigs->k == J::Arr) // a ylib.json manifest: the same rows, an instance method written without the '@'
		for (const J &r : sigs->a) {
			std::string t = r.k == J::Str ? r.s : r.str("sig");
			if (!t.empty()) strictAddLibRow(t, t[0] != '@', names);
		}
	strictAddLibConstants(module, modConsts);
	for (auto &kv : lib->parent) { // a child class has its parents' methods
		std::string p = kv.second;
		for (int depth = 0; depth < 20 && !p.empty(); depth++) {
			strictCopyParentRows(kv.first, p);
			auto up = lib->parent.find(p);
			p = up == lib->parent.end() ? "" : up->second;
		}
	}
	e.lib = std::move(lib);
	return true;
}

} // namespace

const StrictLib *strictLibrary(const std::string &module, std::string *problem) {
	if (module.empty() || !isupper((unsigned char)module[0]) || module.find_first_of("./\\") != std::string::npos) return nullptr;
	auto &m = entries();
	auto it = m.find(module);
	if (it == m.end()) {
		Entry e;
		std::string so;
		std::string dir = libraryFolder(module, so);
		if (dir.empty())
			e.problem = "no liby-" + module + " library file was found (looked in ./, build/ and ~/.yenv/lib, as `import` does)";
		else {
			std::string lower = module;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
			std::string found;
			std::string text;
			for (const std::string &cand : {module + ".json", lower + ".json", lower + ".ylib.json", std::string("ylib.json")}) {
				std::string path = dir + "/" + cand;
				if (!readFile(path, text)) continue;
				JP p(text);
				J root = p.value();
				if (!p.ok) { e.problem = "the signature file '" + path + "' is not valid JSON"; found = "bad"; break; }
				// a shared ylib.json names its module: only the library it belongs to may use it
				if (cand == "ylib.json" && root.str("module") != module && root.str("name") != module && !moduleEntry(root, module)) continue;
				found = path;
				if (!load(module, path, root, e, e.problem)) found = "bad";
				break;
			}
			if (found.empty())
				e.problem = "the library '" + module + "' (" + so + ") has no signature file: expected " + dir + "/" + module + ".json (written with YMM_LIB_DESCRIBE=<folder>) or a ylib.json with a `signatures` array next to it";
		}
		it = m.emplace(module, std::move(e)).first;
	}
	if (problem) *problem = it->second.problem;
	return it->second.lib.get();
}
const StrictLib *strictLibraryOfType(const std::string &q) {
	auto it = typeOwner().find(q);
	return it == typeOwner().end() ? nullptr : strictLibrary(it->second);
}
TypeP strictLibType(const std::string &q) {
	auto it = typeTable().find(q);
	return it == typeTable().end() ? nullptr : it->second;
}
// members of a library enum, in declaration order (the native backend folds `Mod.Enum.MEMBER` to its value)
const std::vector<std::pair<std::string, long long>> *strictLibEnumMembers(const std::string &qualified) {
	auto o = typeOwner().find(qualified);
	if (o == typeOwner().end()) return nullptr;
	auto e = entries().find(o->second);
	if (e == entries().end()) return nullptr;
	auto it = e->second.enumMembers.find(qualified);
	return it == e->second.enumMembers.end() ? nullptr : &it->second;
}
