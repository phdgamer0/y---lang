// FFI declarations: the text key written by the parser (src/parser_extern.cpp) and its parsed form. No libffi here.
#include "ylang/ffi.hpp"
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <set>

namespace ffi {

std::string aliasFor(const std::string &n) {
	if (n == "c_char") return "int8";
	if (n == "c_uchar") return "uint8";
	if (n == "c_short") return "int16";
	if (n == "c_ushort") return "uint16";
	if (n == "c_int") return "int32";
	if (n == "c_uint") return "uint32";
	if (n == "c_long") return sizeof(long) == 8 ? "int64" : "int32";
	if (n == "c_ulong") return sizeof(long) == 8 ? "uint64" : "uint32";
	if (n == "c_longlong") return "int64";
	if (n == "c_ulonglong") return "uint64";
	if (n == "c_size") return sizeof(size_t) == 8 ? "uint64" : "uint32";
	if (n == "c_ssize") return sizeof(size_t) == 8 ? "int64" : "int32";
	if (n == "c_wchar") return sizeof(wchar_t) == 2 ? "uint16" : "int32";
	if (n == "c_float") return "float32";
	if (n == "c_double") return "float64";
	return "";
}

uint64_t keyHash(const std::string &key) {
	uint64_t h = 1469598103934665603ULL;
	for (unsigned char c : key) {
		h ^= c;
		h *= 1099511628211ULL;
	}
	return (h ^ (h >> 48)) & ((1ULL << 48) - 1);
}

const char *cTypeName(uint8_t fw) {
	switch (fw) {
	case FW_I8: return "int8_t";
	case FW_I16: return "int16_t";
	case FW_I32: return "int32_t";
	case FW_I64: return "int64_t";
	case FW_U8: return "uint8_t";
	case FW_U16: return "uint16_t";
	case FW_U32: return "uint32_t";
	case FW_U64: return "uint64_t";
	case FW_F32: return "float";
	case FW_F64: return "double";
	case FW_PTR: return "void *";
	default: return "void";
	}
}

std::string makeKey(const std::vector<std::string> &libs, const std::string &symbol, bool errnoMark, bool varargs, const std::string &retText, const std::string &freeName, const std::vector<std::pair<std::string, std::string>> &params) {
	std::string k = "L:";
	for (size_t i = 0; i < libs.size(); i++)
		k += (i ? "\x01" : "") + libs[i];
	k += "\nS:" + symbol + "\nE:" + (errnoMark ? "1" : "0") + "\nV:" + (varargs ? "1" : "0") + "\nR:" + retText + "\nF:" + freeName;
	for (auto &p : params)
		k += "\nP:" + p.first + "\x02" + p.second;
	return k;
}

namespace {
struct Scan {
	std::vector<std::string> t;
	size_t i = 0;
	bool done() const { return i >= t.size(); }
	const std::string &peek() const {
		static const std::string empty;
		return i < t.size() ? t[i] : empty;
	}
	bool eat(const char *s) {
		if (!done() && t[i] == s) {
			i++;
			return true;
		}
		return false;
	}
};
std::vector<std::string> scanText(const std::string &s) {
	std::vector<std::string> out;
	for (size_t i = 0; i < s.size();) {
		char c = s[i];
		if (isspace((unsigned char)c)) {
			i++;
		} else if (isalnum((unsigned char)c) || c == '_' || c == '.' ) {
			if (c == '.' && s.compare(i, 3, "...") == 0) {
				out.push_back("...");
				i += 3;
				continue;
			}
			size_t j = i;
			while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_' || s[j] == '.')) j++;
			out.push_back(s.substr(i, j - i));
			i = j;
		} else if (c == '-' && i + 1 < s.size() && s[i + 1] == '>') {
			out.push_back("->");
			i += 2;
		} else {
			out.push_back(std::string(1, c));
			i++;
		}
	}
	return out;
}

const char *kindHelp = "the types an extern signature takes: int8..int64, uint8..uint64, byte, float32, float64, c_int/c_long/c_size/... , bool, str, owned_str (result only), bytes, ptr, ptr[T], list[scalar], an extern struct, callback(...) -> R";

Type parseOne(Scan &sc, std::vector<Problem> &pr, bool isResult);

Type parseBase(Scan &sc, std::vector<Problem> &pr, bool isResult) {
	Type t;
	std::string n = sc.peek();
	if (n.empty()) {
		t.k = K::Bad;
		pr.push_back({"ffi-type", "an extern signature has an empty type", kindHelp});
		return t;
	}
	sc.i++;
	t.name = n;
	std::string al = aliasFor(n);
	if (!al.empty())
		n = al;
	uint8_t fk = fwFromName(n);
	if (fk == FW_PTR || n == "ptr") {
		t.k = K::Ptr;
		t.fw = FW_PTR;
		if (sc.eat("[")) { // ptr[T]: the element is for the reader and the checker; the machine value is an address
			parseOne(sc, pr, false);
			if (!sc.eat("]"))
				pr.push_back({"ffi-type", "ptr[...] is missing its closing bracket", ""});
		}
	} else if (fk != FW_NONE) {
		t.k = K::Fixed;
		t.fw = fk;
	} else if (n == "bool") {
		t.k = K::Bool;
	} else if (n == "str" || n == "string") {
		t.k = K::Str;
	} else if (n == "owned_str") {
		t.k = K::OwnedStr;
		if (!isResult)
			pr.push_back({"ffi-type", "'owned_str' is only a result type: a parameter is passed as str", "write `str` for a parameter; `-> owned_str` for a result C expects the caller to free"});
	} else if (n == "bytes") {
		t.k = K::Bytes;
	} else if (n == "None") {
		t.k = K::Void;
		if (!isResult)
			pr.push_back({"ffi-type", "None is only a result type (C `void`)", "a C function without parameters is written with an empty parameter list"});
	} else if (n == "int") {
		t.k = K::Bad;
		pr.push_back({"ffi-plain-number", "plain `int` is not allowed in an extern signature: C `int` is 32 bits and y-- `int` is 64 bits", "write int32 or int64 (c_int, c_long, c_size, ... follow the platform's C types)"});
	} else if (n == "float") {
		t.k = K::Bad;
		pr.push_back({"ffi-plain-number", "plain `float` is not allowed in an extern signature: say how many bits the C function takes", "write float32 (C `float`) or float64 (C `double`)"});
	} else if (n == "list") {
		t.k = K::List;
		if (sc.eat("[")) {
			Type e = parseOne(sc, pr, false);
			if (!sc.eat("]"))
				pr.push_back({"ffi-type", "list[...] is missing its closing bracket", ""});
			if (e.k != K::Fixed && e.k != K::Bool && e.k != K::Bad)
				pr.push_back({"ffi-type", "an FFI list holds scalars (int8..float64, bool), not '" + e.text + "'", "use bytes for byte data and ptr for anything else"});
			t.elem = std::make_shared<Type>(e);
		} else {
			t.k = K::Bad;
			pr.push_back({"ffi-type", "a list in an extern signature needs an element type: list[float32]", kindHelp});
		}
	} else if (n == "callback") {
		t.k = K::Callback;
		if (!sc.eat("(")) {
			pr.push_back({"ffi-callback", "callback needs a parameter list: callback(a: ptr, b: ptr) -> int32", ""});
			t.k = K::Bad;
		} else {
			while (!sc.done() && sc.peek() != ")") {
				if (sc.i + 1 < sc.t.size() && sc.t[sc.i + 1] == ":") // an optional name
					sc.i += 2;
				t.cbParams.push_back(parseOne(sc, pr, false));
				if (!sc.eat(","))
					break;
			}
			sc.eat(")");
			t.cbRet = std::make_shared<Type>();
			if (sc.eat("->"))
				*t.cbRet = parseOne(sc, pr, true);
			else
				t.cbRet->k = K::Void;
			if (sc.peek() == "retained") {
				sc.i++;
				t.retained = true;
			}
			if (t.cbRet->k == K::Str || t.cbRet->k == K::OwnedStr || t.cbRet->k == K::Bytes || t.cbRet->k == K::List)
				pr.push_back({"ffi-callback", "a callback cannot return '" + t.cbRet->text + "' (C would not know who frees it)", "return a scalar, bool, ptr or None"});
		}
	} else if (!(n == "dict" || n == "set" || n == "tuple" || n == "vector" || n == "range" || n == "function" || n == "lambda" || n == "object" || n == "NoType" || n == "bigint" || n == "slice" || n == "file" || n == "class" || n == "json" || n == "pair")) {
		t.k = K::Struct; // an extern struct: the caller checks the name is declared
	} else {
		t.k = K::Bad;
		pr.push_back({"ffi-type", "'" + n + "' cannot cross the C boundary", kindHelp});
	}
	return t;
}

std::string render(const Type &t) {
	std::string s;
	if (t.ref) s += '@';
	switch (t.k) {
	case K::Void: s += "None"; break;
	case K::Fixed: s += fwName(t.fw); break;
	case K::Bool: s += "bool"; break;
	case K::Str: s += "str"; break;
	case K::OwnedStr: s += "owned_str"; break;
	case K::Bytes: s += "bytes"; break;
	case K::Ptr: s += "ptr"; break;
	case K::List: s += "list[" + (t.elem ? t.elem->text : std::string("?")) + "]"; break;
	case K::Struct: s += t.name; break;
	case K::Callback: {
		s += "callback(";
		for (size_t i = 0; i < t.cbParams.size(); i++)
			s += (i ? ", " : "") + t.cbParams[i].text;
		s += ") -> " + (t.cbRet ? t.cbRet->text : std::string("None"));
		if (t.retained) s += " retained";
		break;
	}
	default: s += t.name; break;
	}
	if (t.nullable) s += " | None";
	return s;
}

Type parseOne(Scan &sc, std::vector<Problem> &pr, bool isResult) {
	bool ref = false, isConst = false;
	while (true) {
		if (sc.eat("@")) ref = true;
		else if (sc.eat("const")) isConst = true;
		else break;
	}
	Type t = parseBase(sc, pr, isResult);
	t.ref = ref;
	t.isConst = isConst;
	t.text = ""; // rendered after the union tail is known
	while (sc.peek() == "|") {
		sc.i++;
		std::string alt = sc.peek();
		sc.i++;
		if (alt == "None" && (t.k == K::Str || t.k == K::Ptr)) {
			t.nullable = true;
		} else if (alt == "None" && t.k == K::OwnedStr) {
			t.nullable = true;
		} else {
			pr.push_back({"ffi-type", "a union in an extern signature may only be `str | None` or `ptr | None` (C has no tagged unions)", kindHelp});
			t.k = K::Bad;
		}
	}
	t.text = render(t);
	return t;
}
} // namespace

Type parseTypeText(const std::string &text, std::vector<Problem> &problems, bool isResult) {
	Scan sc;
	sc.t = scanText(text);
	if (sc.t.empty()) {
		Type v;
		v.k = K::Void;
		v.text = "None";
		return v;
	}
	Type t = parseOne(sc, problems, isResult);
	if (!sc.done() && sc.peek() != "retained") {
		problems.push_back({"ffi-type", "unexpected '" + sc.peek() + "' after the type '" + t.text + "'", kindHelp});
	}
	return t;
}

bool parseKey(const std::string &key, Sig &out) {
	size_t i = 0;
	bool any = false;
	while (i <= key.size()) {
		size_t e = key.find('\n', i);
		if (e == std::string::npos) e = key.size();
		std::string line = key.substr(i, e - i);
		i = e + 1;
		if (line.size() < 2 || line[1] != ':') {
			if (e >= key.size()) break;
			continue;
		}
		any = true;
		std::string v = line.substr(2);
		switch (line[0]) {
		default: break;
		case 'L': {
			size_t a = 0;
			while (a <= v.size() && !v.empty()) {
				size_t b = v.find('\x01', a);
				if (b == std::string::npos) b = v.size();
				out.libs.push_back(v.substr(a, b - a));
				a = b + 1;
			}
			break;
		}
		case 'S': out.symbol = v; break;
		case 'E': out.errnoMark = v == "1"; break;
		case 'V': out.varargs = v == "1"; break;
		case 'F': out.freeName = v; break;
		case 'R': out.ret = parseTypeText(v, out.problems, true); break;
		case 'P': {
			size_t sep = v.find('\x02');
			std::string name = sep == std::string::npos ? v : v.substr(0, sep);
			std::string ty = sep == std::string::npos ? "" : v.substr(sep + 1);
			out.params.push_back({name, parseTypeText(ty, out.problems, false)});
			break;
		}
		}
		if (e >= key.size()) break;
	}
	if (any && out.ret.text.empty())
		out.ret.k = K::Void, out.ret.text = "None";
	return any;
}

std::string msgNul(const std::string &sym, const std::string &param) { return "extern " + sym + "(): a str passed to C may not contain a NUL byte (parameter '" + param + "')"; }
std::string msgNullResult(const std::string &sym, const std::string &typeText) { return "extern " + sym + "(): the function returned NULL for a `" + typeText + "` result"; }
std::string msgBadUtf8(const std::string &sym, long long at) { return "extern " + sym + "(): the str result is not valid UTF-8 at byte " + std::to_string(at); }

std::string makeStructKey(const std::string &name, size_t pack, size_t alignAttr, bool opaque, const std::vector<std::vector<std::string>> &fields) {
	std::string k = "N:" + name + "\nK:" + std::to_string(pack) + "," + std::to_string(alignAttr) + "\nO:" + (opaque ? "1" : "0");
	for (auto &f : fields)
		k += "\nF:" + f[0] + ":" + f[1] + ":" + f[2];
	return k;
}

bool parseStructKey(const std::string &key, SInfo &out) {
	size_t i = 0;
	bool any = false;
	while (i <= key.size()) {
		size_t e = key.find('\n', i);
		if (e == std::string::npos) e = key.size();
		std::string line = key.substr(i, e - i);
		i = e + 1;
		if (line.size() >= 2 && line[1] == ':') {
			any = true;
			std::string v = line.substr(2);
			if (line[0] == 'N') out.name = v;
			else if (line[0] == 'K') {
				size_t c = v.find(',');
				out.pack = (size_t)std::strtoull(v.substr(0, c).c_str(), nullptr, 10);
				out.alignAttr = c == std::string::npos ? 0 : (size_t)std::strtoull(v.substr(c + 1).c_str(), nullptr, 10);
			} else if (line[0] == 'O') out.opaque = v == "1";
			else if (line[0] == 'F') {
				size_t a = v.find(':'), b = v.rfind(':');
				SField f;
				f.name = v.substr(0, a);
				std::string ty = v.substr(a + 1, b - a - 1);
				f.count = (size_t)std::strtoull(v.substr(b + 1).c_str(), nullptr, 10);
				std::vector<Problem> pr;
				f.t = parseTypeText(ty, pr, false);
				for (auto &p : pr) {
					p.code = p.code == "ffi-plain-number" ? p.code : "ffi-struct";
					p.msg = "extern struct " + out.name + ", field '" + f.name + "': " + p.msg;
					out.problems.push_back(p);
				}
				out.fields.push_back(f);
			}
		}
		if (e >= key.size()) break;
	}
	return any;
}

void layoutStruct(SInfo &s, const std::function<const SInfo *(const std::string &)> &lookup) {
	size_t off = 0, maxAlign = 1;
	for (auto &f : s.fields) {
		size_t sz = 0, al = 1;
		switch (f.t.k) {
		case K::Fixed: sz = (size_t)fwBits(f.t.fw) / 8; al = sz; break;
		case K::Bool: sz = 1; al = 1; break;
		case K::Ptr: sz = sizeof(void *); al = sz; break;
		case K::Struct: {
			const SInfo *n = lookup ? lookup(f.t.name) : nullptr;
			if (!n || n->opaque) {
				s.problems.push_back({"ffi-struct", "extern struct " + s.name + ", field '" + f.name + "': '" + f.t.name + "' is " + (n ? "an opaque struct: only a ptr to it exists" : "not an extern struct declared above"), "declare `extern struct " + f.t.name + ": { ... }` before this struct"});
				break;
			}
			sz = n->size;
			al = n->align;
			break;
		}
		case K::Bad: break; // already a problem
		default:
			s.problems.push_back({"ffi-struct", "extern struct " + s.name + ", field '" + f.name + "': a field of type " + f.t.text + " has no C layout here", "use a scalar, bool, ptr, another extern struct or a fixed array T[n]"});
		}
		if (s.pack && al > s.pack) al = s.pack;
		if (al < 1) al = 1;
		off = (off + al - 1) / al * al;
		f.off = off;
		f.size = sz;
		f.align = al;
		off += sz * (f.count ? f.count : 1);
		if (al > maxAlign) maxAlign = al;
	}
	if (s.alignAttr > maxAlign) maxAlign = s.alignAttr;
	s.align = maxAlign;
	s.size = s.opaque ? 0 : (off + maxAlign - 1) / maxAlign * maxAlign;
}
} // namespace ffi
