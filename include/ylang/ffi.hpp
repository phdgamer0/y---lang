// FFI declarations (docs/ffi.md): the `extern` block is turned into ordinary tokens by the parser; the declaration travels as a text key
// (`ffi::makeKey`), parsed back here by the checker (S-codes), the VM (src/ffi_call.cpp) and the strict native emitter. No libffi in this header.
#ifndef YLANG_FFI_HPP
#define YLANG_FFI_HPP
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "fixed_kinds.hpp"

namespace ffi {
enum class K { Void, Fixed, Bool, Str, OwnedStr, Bytes, Ptr, List, Struct, Callback, Bad };
struct Type {
	K k = K::Bad;
	uint8_t fw = 0;		  // k == Fixed: the FW_* kind (FW_PTR is K::Ptr)
	bool nullable = false; // `T | None` (str, ptr)
	bool ref = false;		  // `@T`: an out-parameter
	bool isConst = false;
	std::string name;		  // k == Struct: the struct name; k == Bad: the text that was refused
	std::shared_ptr<Type> elem; // k == List: the element
	std::vector<Type> cbParams; // k == Callback
	std::shared_ptr<Type> cbRet;
	bool retained = false;
	std::string text; // the canonical text of the whole type (what the checker prints)
};
struct Problem {
	std::string code; // a strictTable name: ffi-type, ffi-plain-number, ffi-callback
	std::string msg, help;
};
struct Sig {
	std::vector<std::string> libs; // alternatives, in order
	std::string symbol;
	bool errnoMark = false;
	bool varargs = false;
	Type ret;
	std::string freeName; // `-> owned_str free "name"`: "" is the C runtime's free
	std::vector<std::pair<std::string, Type>> params;
	std::vector<Problem> problems;
};
// the key the parser writes: one line per fact. makeKey is used by the parser, parseKey by everything else
std::string makeKey(const std::vector<std::string> &libs, const std::string &symbol, bool errnoMark, bool varargs, const std::string &retText, const std::string &freeName, const std::vector<std::pair<std::string, std::string>> &params);
bool parseKey(const std::string &key, Sig &out);
Type parseTypeText(const std::string &text, std::vector<Problem> &problems, bool isResult);
// the C type an alias such as c_long stands for on this machine ("" when `name` is not an alias)
std::string aliasFor(const std::string &name);
uint64_t keyHash(const std::string &key); // 48 bits: fits a NumberExpr exactly
// `extern struct`: C layout. The key is `N:name`, `K:pack,align`, `O:1` (opaque), then one `F:name:type:count` per field (count 0 = a scalar, n = an array)
struct SField {
	std::string name;
	Type t;
	size_t count = 0;
	size_t off = 0, size = 0, align = 1; // size of one element; the field takes size * max(count, 1)
};
struct SInfo {
	std::string name;
	std::vector<SField> fields;
	size_t pack = 0, alignAttr = 0; // packed(n) / align(n); 0 = natural
	bool opaque = false;
	size_t size = 0, align = 1;
	std::vector<Problem> problems;
};
std::string makeStructKey(const std::string &name, size_t pack, size_t alignAttr, bool opaque, const std::vector<std::vector<std::string>> &fields);
bool parseStructKey(const std::string &key, SInfo &out);
// offsets and size; `lookup` finds an already declared struct (nested fields). A problem is added for an unknown or opaque field type.
void layoutStruct(SInfo &s, const std::function<const SInfo *(const std::string &)> &lookup);
// run-time services shared by the VM (src/ffi_call.cpp) and the strict native runtime (src/strict_rt.cpp), so both load libraries the same way and word errors alike
bool resolveSymbol(const std::vector<std::string> &libs, const std::string &symbol, void **out, std::string &errType, std::string &errMsg); // ImportError texts
void *freeFunction(const std::vector<std::string> &libs, const std::string &name); // `-> owned_str free "name"`: the library's own, else the C runtime's (null: not found)
void setErrno(int e);
int lastErrno();
std::string msgNul(const std::string &sym, const std::string &param);
std::string msgNullResult(const std::string &sym, const std::string &typeText);
std::string msgBadUtf8(const std::string &sym, long long at);
// the C++ spelling of a fixed kind for the native backend / the C test library
const char *cTypeName(uint8_t fw);
} // namespace ffi
#endif
