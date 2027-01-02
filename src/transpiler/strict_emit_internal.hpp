// Private header of the strict native emitter (`#mode=strict`): the types, the shared helpers and the Emitter class.
// The emitter was one file of 13,190 lines; it is split into src/transpiler/strict_emit_*.cpp (D182), which all include this header.
// Nothing here is part of the library's public interface (the public entry points are in include/ylang/strict_emit.hpp).
#pragma once
#include "ylang/task_platform.hpp" // YS_NATIVE_TASKS
#include "ylang/strict_emit.hpp"
#include "ylang/strict_types.hpp"
#include "ylang/type_test.hpp"
#include "ylang/strict_sigs.hpp" // strictEnumUnder
#include "ylang/strict_types.hpp" // strictModuleSource
#include "strict_range.hpp" // value ranges: which checks a function can drop
#include "ylang/ffi.hpp" // extern functions: the declaration key
#include "ylang/errors.hpp" // findErrorType: the built-in error hierarchy
#include "ylang/objects.hpp" // Value and EvaluateConstBinary: literal-only operations are folded by the VM compiler, which rounds signed zeros differently from run-time arithmetic
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <unordered_map>
#include <set>
#include <sstream>
#include <unordered_map>
#include "if_chain.hpp"

namespace ysemit {

class Emitter;

// Names of the program's own things (classes, functions, methods, fields, variables) are written as `$<category><key>$` while the text is built and spelled
// at the end by resolveNames (strict_emit_names.cpp), which sees every name at once: a y-- name stays as it is unless C++ or the runtime has it.
inline std::string nameMark(char cat, const std::string &key) { return "$" + std::string(1, cat) + key + "$"; }
inline std::string CN(const std::string &n) { return nameMark('c', n); }  // a class
inline std::string VN(const std::string &n) { return nameMark('v', n); }  // a variable or parameter
inline std::string PN(const std::string &n) { return VN(n) + "_in"; }     // the incoming copy of a parameter that the function turns into a variable of its own
inline std::string FLD(const std::string &n) { return nameMark('d', n); } // a field
inline std::string TF(const std::string &n) { return "this->" + FLD(n); } // a field of this object, where a local of the generated code could hide the bare name
inline std::string FNC(const std::string &n, int idx) { return nameMark('f', std::to_string(idx) + "_" + n); } // the idx-th function of that name
inline std::string MNC(const std::string &n, int sig) { return nameMark('m', std::to_string(sig) + "_" + n); } // a method with signature number sig
// resolveNames(text, callees): spells every marked name; callees gets the spelled names of functions, methods and constructors' factories (polishCpp needs them)
std::string resolveNames(const std::string &text, std::set<std::string> &callees);


struct Unsup {
	std::string what;
	int line, col;
};
[[noreturn]] void unsup(const std::string &what, int line, int col);

enum class K { TO, CL, I, F, B, S, N, LI, LF, LB, G, X, O, LO, NL, P, ER, D, T, SE, FN, NM, U, RG, VC, TL, FX, LX, HD, M, TR }; // TR: the result of a function whose tuple holds fresh lists, dicts, sets or objects (tupRes); only unpacking, a literal index and `return f()` take it as it is // M: a matrix, a stack_array of stack_arrays (ys::SA<ys::SA<..>>, D191: index gives the row, everything else is the C++ value); HD: a native task handle (Task[R], Channel[T], Mutex[T], Atomic[T]: ys::tk::*, include/ylang/strict_task.hpp) // LX: a list of fixed-width numbers (a std::vector of the C++ type, int64 / float64 excluded); FX: a fixed-width number (int8 .. uint64, float32, float64) held as the C++ type of the same width (docs/strict-mode-log-fixed.md); // TL: a tuple that holds lists (LT3: the VM's tuple in a ys::V); VC: a vector (LT3: the VM's own VectorObject held in a ys::Vec, every operation through the VM); // U: a union of scalars with no cheaper kind (ys::Un, the VM's value); // NM: `int | float` (ys::Num); FN: a function value (ys::Fn: captureless, a lambda sees only its parameters and the globals); // SE: a set[int | str] (ys::Set, the VM's hash); T: a tuple of int, float, bool, str or tuples (a std::tuple); D: a dict[K, V] (K int or str, V int, float, bool or str) held as ys::Dict, the VM's hash and order; ER: a caught error held as a ys::Error (printing and `.message`/`.code`/`.line`/`.col` only); P: `T | None` for an int, float, bool, str or enum T (a std::optional of the scalar); G: a list whose elements are cells (strings or lists); O: a class instance (or None: the null handle); LO: a list of them; NL: the literal None

extern std::map<std::string, K> gEnumKind; // enum class -> the kind its members have at run time (int or str)
extern std::set<std::string> gMsgTuples; // tuples with lists that only travel through channels
extern bool gNoMsgTuples;
extern std::set<std::string> gValCls, gValOpt; // classes whose objects are held in place (strict_emit_value.cpp), and those of them whose place can hold None
extern bool gNoValues;
std::string objCpp(const std::string &cls);
extern std::set<std::string> gUserClasses; // classes the emitter compiles (filled before any type is looked at)
extern std::set<std::string> gHashCls; // 8J: classes usable as a set element / dict key (no base, scalar fields, no dunder that changes equality, copy or death): the VM hashes and compares them by their fields
extern std::map<std::string, std::vector<std::string>> gClassParents;
bool pureIndex(Expr *e); // strict_emit_nest.cpp: D226
bool classRelated(const std::string &a, const std::string &b);
const SType *classOfType(TypeP t);

// a class of a library with a signature file (src/strict_libs.cpp): the VM's own instance, held as a ys::V and used through the VM (docs/libraries.md)
bool libClassType(TypeP t);
bool libObjT(TypeP t); // a library object, or an optional / union with one
bool fileUnionT(TypeP t); // N3
bool libValT(TypeP t); // N3: file / Path / Permission
K kindOf(TypeP t);
bool tkName(const std::string &n);
uint8_t fxK(TypeP t);
std::string fxCpp(uint8_t k);
// a built-in (non-Warning) error type by name: the type of a parameter, a field or a variable that holds such an error (the VM's error object, a ys::Error)
bool builtinErrType(const std::string &n);
// a dict value that is a list of ints, floats, bools or strings is held as a shared cell (std::shared_ptr to the vector): `d[k].append(x)` changes the list the dict holds,
// `let l: list[int] = d[k]` and a list argument copy it, a list literal or a store into a dict keeps the very list (probed: docs/strict-mode-log-s11.md)
bool dictCell(TypeP vt);
bool flatCellElem(TypeP a);
bool flatListT(TypeP a);
bool tupleAlt(TypeP a);
bool isScalarUnion(TypeP t);
bool isClassUnion(TypeP t);
bool isGenUnion(TypeP t); // S2: a union of members with a C++ type of their own, held as one std::variant
bool genAlt(TypeP a);
std::string altCppT(TypeP a); // the C++ type of a member of a union (the alternative of the variant)
bool isIntBig(TypeP t);
bool bigT(TypeP t);
bool isOneStrAt(const std::string &c); // the text is one `ys::str_at1(...)` call (sp10)
inline bool putsInto(const MethodCallExpr *m) { // the method puts its last argument into a collection (`text.append(s)` copies the letters)
	const std::string &n = m->method;
	return (n == "append" || n == "insert" || n == "add" || n == "push" || n == "extend_one") && !(m->object->sty && m->object->sty->k == TK::Str);
}
std::string oneCh(const std::string &c); // ... and then the C++ `char` it is the text of; "" for any other text
bool plainNumFn(const CallExpr *c); // min / max / abs of ints
bool litNum(Expr *x, double &v); // an int literal, `-2` too (null: 0)
double literalTurns(ForEachStmt *f); // how often a loop over a literal range or list runs; HUGE_VAL: not known
std::string litArray(const std::string &base); // a list literal of scalars as a stack std::array (sp8)
bool hasMember(TypeP t, TK k);
bool noVmForm(TypeP t); // strict_emit_expr.cpp: a value without a form in the VM
bool isNumUnion(TypeP t);
// the scalar type T of `T | None` (int, float, bool, str, enum), else null
TypeP optInner(TypeP t);
// `uint8 | bigint`, `int16 | uint32 | bigint`: a fixed-width integer that widens to the next kind and finally to a bigint at run time (docs/strict-mode-log-fixed.md); held as the VM's own value in a ys::V, every operator goes through ys::binop
bool isWideUnion(TypeP t);
bool isFxUnion(TypeP t);
bool fxOrNone(TypeP t);
bool keyUnion(TypeP t);
bool tupKey(TypeP t);
bool libList(TypeP t);
// `json`, `list[json]`, `dict[str, json]` (docs/json-type.md): the VM's own value held as a ys::V; narrowing (`is dict as d`) and reads go through the VM
bool jsonT(TypeP t);
extern bool gUsesThreads; // a `Thread.start` was emitted
bool usesFfi(const std::string &cpp); // the generated code calls C (extern): its tasks stay on one worker, its threads are real
extern bool gUsesMeth; // N8: the program calls ys::sm:: functions (it includes ylang/strict_rt_methods.hpp)
extern bool gUsesConc; // the program uses native tasks: it includes ylang/strict_task.hpp and runs in the task scheduler
bool concHandleOk(TypeP t);
bool isList(K k);
bool isCellKind(K k);
bool heldKind(K k); // a list, dict or set
// the C++ type of a value of static type t (an element of a list is stored as std::shared_ptr of this when it is a string or a list)
// a type that holds a class instance at any depth: its list must die front to back (ys::Lst; libc++'s vector destroys back to front)
bool holdsObj(const TypeP &t);
std::string nativeCpp(TypeP t); // the C++ type of a stack_array / span / bitset / ordered_map (strict_emit_containers.cpp)
std::string nativeElemCpp(TypeP el);
std::string cppT(TypeP t);
std::string concCppT(TypeP t);
bool objKey(TypeP t);
std::string cppKey(TypeP t);
bool objKeyed(TypeP t);
// ---- native tasks: the C++ types of the handles (docs/concurrency.md, "Native tasks")
#ifdef YS_NATIVE_TASKS
static const bool kNativeTasks = true;
#else
static const bool kNativeTasks = false;
#endif
extern bool gDetachedSpawn; // concCallEmit: the spawn being emitted is `spawn detached<<...>>`
extern bool gSpawnTicks; // the source mentions `spawn`: every loop turn runs ys::tk::tick() (the back-edge budget, counted only while another task could run)
// Several workers (docs/concurrency-workers.md, section "Eligibility"): a program whose generated code reaches runtime parts that are not audited for threads (the VM bridge behind ys::V / Dict / Set /
// Un / Num / Vec / Bytes, big integers, the destructor and cycle registries, input) is marked `mt-unsafe` and runs on one worker. Conservative: a textual scan of the generated C++.
bool mtUnsafeCode(const std::string &cpp);
bool mtBridgeCode(const std::string &cpp); // N2: reaches the VM bridge (the runtime takes its lock when several workers run)
extern std::string gTaskFlags; // `--task-stack=..` etc. as given to `ymm -t`: baked into the program
extern bool gXferVm; // N10: a VM object (bytes, vector, Path, ...) crosses a task boundary: the program stays on one worker (the VM heap's object lists belong to the worker that made them)
// the C++ type of the value a task result / channel element / mutex value of static type t is held as ("" when the native backend cannot hold it)
std::string concElem(TypeP t, bool allowNone);
bool concHeldKind(K k);
bool concCopiedKind(K k);
extern bool (*gXferOk)(TypeP); // N7: set by the emitter: a value of this type may cross a task boundary (objects, nested lists, dicts, ...)
const char *cppOf(K k);
K elemOf(K k);
const char *elemCpp(K k);

// generics: an instance is emitted as `Stack_int`; the program sees the name it wrote (`Stack`)
extern std::map<std::string, std::string> gMonoDisplay;
std::string dn(const std::string &s);
std::string quote(const std::string &s);
std::string strLit(const std::string &s);
// c is exactly one strLit(...): its quoted text (with the quotes) and its length; false for any other expression text (A12, A13)
bool asStrLit(const std::string &c, std::string &q, size_t &n);


// the value the VM compiler folds a literal-only expression to (nullopt: not literal-only, or the fold raises: the VM then computes it at run time)
bool foldConst(Expr *e, Value &out);

std::string intLit(long long v);

// strict_emit_rxscan.cpp: the C++ struct `name` that scans for `pattern` exactly as PCRE2 does; false when the pattern is not in the class that can be scanned without backtracking
bool rxScanBuild(const std::string &pattern, const std::string &name, std::string &out);

// the shape of an int expression built from + - * % // over native ints: it can be evaluated in plain 64-bit arithmetic with an overflow flag, and only
// when the flag is set (a BigInt appears somewhere) through the generic ys::I code (docs/longtail.md, native speed 2)
struct FT {
	char op = 0; // 0: a leaf (a native int expression `leaf`), or one of + - * % /, or > < (the greater / the less of the two: max, min)
	std::string leaf, where; // where: "line, col" of a % or // (its zero-divide error)
	std::shared_ptr<FT> a, b;
};

struct Em {
	std::string c;
	K k = K::X;
	bool big = false; // int-typed: c is a ys::I (may hold a BigInt); otherwise native
	TypeP ty = nullptr; // the static type (set by ex for every expression)
	std::shared_ptr<FT> ft{}; // big: how c was built (valid only while ftc === c)
	std::string ftc{};
};

bool tupRes(TypeP t); // a tuple that only a function result can be (K::TR)
std::string tupResCpp(TypeP t);
struct Sink {
	const char *kind = "ys::S_TYPED";
	std::string name;
	int line = 0, col = 0;
	bool raw = false; // name is a C++ expression (const char *), not a text
	std::string nameText() const { // LT2: a module variable renamed apart from the file's (`count__ymod1`) shows its written name
		std::string shown = name;
		if (!raw) { size_t at = shown.find("__ymod"); if (at != std::string::npos) shown.resize(at); }
		return raw ? name : quote(shown);
	}
	std::string args() const { return std::string(kind) + ", " + nameText() + ", " + std::to_string(line) + ", " + std::to_string(col); }
};

bool plainConstLit(Expr *e);
struct VarInfo {
	std::string cpp;
	K k;
	TypeP ty = nullptr;
	bool boxed = false;	 // a string or list variable that is put in a list: held as a std::shared_ptr so the element and the name are one object
	bool locked = false; // declared with `:=` (the VM keeps the first value's type)
	bool global = false;
	bool refElem = false; // a `for @v in xs` variable: the element of a list (a failed store words its error as the list does)
	bool lockedDecl = false; // `let x: int := v`: typed AND locked: a failed store words its error as for a locked variable (S15 n21)
	bool typedBig = false; // declared `bigint` (with dyn): a plain store, no locked-variable rule
	std::string fkeep, fplace; // `let r := @obj.f` of an object field: the handle that keeps obj alive, and the field's member name (a closure holding the handle sees the same slot)
	bool acc = false;	 // the float local that intAccumulators made an int64: a read of this very variable is `(double)x`
	bool dyn = false;	 // an inferred int whose initialiser can leave 64 bits: held as a ys::I, assigned with the VM's locked-variable rule
	std::string table; // D240: a global `let const` list of numbers: the C++ name of the fixed array with the same elements,
	rng::Table tab;    // and what is known about them
	bool litc = false; // a global `let const` int written as a number (`lval`)
	long long lval = 0;
	std::string constLit; // `let const xs = [plain constants]` (local): the C++ initialiser, hoisted into a function-local static where `x is in xs` tests it (D154)
	bool aliasOk = false; // declared by a plain `let` or a by-value / reference parameter: a `let r = @x` may alias it (S16)
	bool viaRef = false; // a reference parameter or a `let r := @x`: a failed store says "...locked variable via reference" (S16)
	bool isAlias = false; // a `let r = @x` variable: a C++ reference to x
	std::string home;	  // an alias: the C++ name of the variable whose storage it names (empty: not an alias)
	const char *refSink = nullptr; // a reference loop variable of a dict: the sink of a failed store (S_DVALS / S_DVALI); empty: S_ELEM
	std::string elemKey;  // 8D: `let q = @l[<int literal>]`: "l[3]" (a later `q = @l[3]` rebinds q to the same place: nothing happens)
	bool rx = false;	  // `let const m := Regex.search(...)` that is only read as m[<int literal>] and length(m): a ylt::RxM (the groups are read in place)
	bool eref = false;	  // `let q = @l[i]` of a list the function shrinks or reorders (S20): a ys::ERef, read only by println / print / typeof, written by `q = v`
	bool vref = false;	  // 8F: a plain scalar local that `r = @y` / `r = @b.f` binds to another place: a ys::VRef (eref is set too, so a read is .val())
	std::string alive;	  // 8F: a scalar local that such an `r = @y` names: the C++ name of its ys::AliveG (the reference dies with the scope)
	std::string gcnt;	  // a local scalar list that has such references: the C++ name of its generation counter (bumped after each statement in bumpAfter)
	std::string constMsg; // S24: the ConstError text of a write when it is not "Cannot assign to const reference" (the variable of `for @v in <tuple>`)
	bool constRef = false; // S23: a reference to a const variable (or to an element of a const list): a write through it raises ConstError
	bool vmixed = false; // LT3: a vector whose element kinds may differ from the checker's type (mixed ints and floats, empty): only printed, measured and searched
	std::string vrefVec, vrefIdx; // LT3: the variable of `for @e in v`: a local copy of the element, written back to the vector at every assignment
	double bound = HUGE_VAL; // |value| never exceeds this (a range-loop variable the body does not assign)
	bool chDict = false; // a local dict[str, scalar] held as a ys::ChDict (chDictLocals): only `d[s[i]] = v` and `d.get(s[i], dflt)` may touch it
	bool borrowed = false; // a local handle of a handle-pure function held as a raw pointer (computePure)
	bool capBoxed = false; // docs/closures.md: the variable lives in a std::shared_ptr (`box`) so a closure that captures it with `@` may outlive the function; `cpp` is a reference into it
	std::string box;
	bool plainTexts = false; // a list of texts held as a std::vector<std::string>, without cells (Emitter::plainTexts)
	std::string held; // `cpp` names the value inside this cell of a list (letCell)
	std::vector<std::pair<size_t, std::string>> tlSyncs; // 8H: a tuple of lists whose list variables the function changes: (index, the variable); every read of the tuple first copies the variables into it
};

struct CInfo;
struct FnInfo {
	FuncStmt *f = nullptr;
	std::string cpp;
	K ret = K::N;
	TypeP retTy = nullptr;
	bool leaf = false;
	CInfo *cls = nullptr;	// a method or constructor of this class
	bool isCtor = false;
	bool isVirtual = false;
	int retElem = -1; // S24: every `return` is `@l[e]` / `l[e]` of this reference parameter (a list of scalars): a second C++ function `<name>__slot` returns the index
	bool retFld = false; // a method that hands back a member of `this` (a field, or an element of a field list) by C++ reference; the caller keeps the object alive (ys::op) for the binding
	bool retFldElem = false; // ... and some return is an element of a field list: the reference is only as good as the list (not resized while the binding is used)
	bool retGlob = false; // a function that hands back a global variable by C++ reference (a global never dies; `g = [7]` assigns in place, so a binding sees it)
	bool retRef = false; // S23: the function hands back one of its reference parameters: the C++ function returns it by reference
	bool refTwin = false; // generics v5.1 (5a for methods): a method of a generic class instance that hands back a field of `this` (`return self.value`): a second C++ method `<name>__ref` returns it by reference (an in-place method, an index base or a store target works on the field itself, as on the VM)
	bool cellTwin = false; // generics v5 (5a): an instance whose result the VM shares with a list (`return xs[0]`): a second C++ function `<name>__cell` returns the element cell (ys::Cp<T>)
	bool wide = false; // an override group whose declared results differ (int / float / int | float): the C++ method returns ys::Num and a call site narrows it
	std::string params;		// the C++ parameter list
	std::vector<std::string> argNames; // the parameters' C++ names, in order (forwarding)
	std::vector<bool> bref; // per parameter: declared `const T &` whatever the type (the call must not hand it a value the callee can change under another name)
	std::vector<std::string> decls; // the C++ parameters, one by one (params joins them)
	std::vector<bool> copyIn;		  // arrives as `const T &` because an override takes it so, and is copied at the top of the body
	std::vector<bool> cref; // per parameter: a list or string the callee only reads, taken as `const &` (the caller binds its variable as it is)
};
struct CInfo {
	ClassStmt *decl = nullptr;
	std::string name, parent; // parent: a user class or ""
	std::string errRoot; // the built-in error type this class (the root of its chain) inherits, else ""
	CInfo *par = nullptr;
	std::vector<CInfo *> parents; // every user parent (par is set only for exactly one)
	std::vector<CInfo *> mro;	// C3 linearisation, the class first (the VM's computeMRO); a single-inheritance chain is the par chain
	bool fam = false;		// part of an inheritance family with a multiple-inheritance class: virtual bases, run-time class id, cooperative super()
	int cid = 0;
	std::vector<LetStmt *> fields;
	std::vector<LetStmt *> statics; // `let obj.f = literal` in the class body (S13)
	std::vector<LetStmt *> cfields; // `let self.x` statements at the top of a constructor body: the field exists once the statement ran
	std::vector<FuncStmt *> methods; // includes constructors
	std::vector<FuncStmt *> ctors;
	int depth = 0;
	bool skipSuper = false; // 8G: its constructors do not call super().__construct__: the ancestors' fields do not exist (until a store makes one)
	std::map<FuncStmt *, std::string> factories; // constructor decl (null: none) -> C++ factory name
};

class Emitter {
public:
public:
	std::string globals, protos, defs, top;
	std::set<std::string> rebound; // LT2: top-level functions that a function body assigns another function to (`greet = shout`): held as a global ys::Fn `gfn_<name>`, every call and read goes through it
	std::string gfnDefs;
	std::vector<std::string> dynGlobals; // global ys::IOwn variables: freed when y_top ends (the process may leave without running static destructors)
	std::map<const FuncStmt *, FnInfo> fns;
	// a deque: pushing a scope while a VarInfo* is held (a lambda body inside an assignment) must not move the other scopes; MSVC copies the maps when a vector grows (its std::map move is not noexcept), which left the pointer dangling
	std::deque<std::map<std::string, VarInfo>> scopes;
	std::vector<std::string> blockNames; // for same-scope redeclaration detection
	FnInfo *cur = nullptr;
	int uniq = 0;
	bool hasMain = false;
	FuncStmt *mainF = nullptr;
	std::string vmTypeName(TypeP t, FuncStmt *f);
	std::string mainCall(FuncStmt *f, const std::string &script);
	struct ModInfo { std::string path; std::vector<Stmt *> program; int id = 0; std::string body; std::set<std::string> privateNames; std::vector<std::string> keyNames; bool keysOk = true; };
	std::vector<ModInfo> mods; // strict modules the file imports (docs/strict-mode-log-s9.md), each emitted once as `ymod_<id>()` that runs its top level when first imported
	std::map<std::string, int> modId;
	std::map<std::string, std::string> modFile; // the file -> the name it was first imported by: "m.ymm" and "sub/../m.ymm" are one module
	// The code of an imported file carries that file in its line numbers: 1,000,000 * its number + the line (src/strict_rt.cpp takes them apart when an error needs its place)
	std::vector<std::string> fileNames{""}; // number -> the file name an error shows; 0 is the program itself
	std::vector<Stmt *> stamped;
	void stampFile(Stmt *st, const std::string &path);
	~Emitter();
	static std::string countCall(bool leaf, int line, const std::string &ind) { // the first line of a function: its RecursionError knows only the file
		const std::string at = line < 1000000 ? "" : std::to_string(line / 1000000 * 1000000);
		return ind + (leaf ? "ys::leaf_check(" + at + ");\n" : "ys::Frame _frame" + (at.empty() ? at : "(" + at + ")") + ";\n");
	}
	// finds the strict modules imported anywhere in `prog` (top level, function and method bodies), nested ones first
	// the first top-level import of a module that is still being loaded: the VM raises CircularImportError there, while the program starts
	const StrictBadModule *badHit = nullptr; // the first top-level import of a file that does not parse: the VM raises its SyntaxError there
	std::string badLib;
	int badLine = 0, badCol = 0;
	bool cycHit = false;
	std::string cycLib;
	int cycLine = 0, cycCol = 0;
	void loadModules(const std::vector<Stmt *> &prog, int line, int col);
	// an import of a strict module file: validates the names and returns the call that runs the module's top level
	std::set<LetStmt *> splitVars; // module variables that the importer got its own copy of (see splitImportedVars)
	std::string fileImport(ImportStmt *im, bool scoped);
	struct LoopCtx { std::string skipStep; bool isSwitch = false; std::string label{}; std::string rng{}; }; // skipStep: C++ statement a `skip n` performs; a switch is a `for (;;)` entry; label: the end of the body a `continue` inside a switch jumps to
	std::vector<LoopCtx> loops;
	// try with finally: a return / break / continue inside it sets a flag and jumps to the end of the try, the finally block runs, then the jump goes on
	struct FinCtx { std::string id; size_t depth; bool ret = false, brk = false, cnt = false; std::string retT; };
	std::vector<FinCtx> fins;
	int tryDepth = 0;
	std::vector<std::vector<std::string>> tryCatches; // the catch types of the try blocks whose BODY is being emitted (this function only): a Warning thrown there is caught for sure (S15)
	bool anyWarnThrow = false; // the file has a throw of a Warning
	std::set<std::string> catchNames; // LT1: every type named by a catch anywhere in the program ("Error" for a catch without a type)
	Expr *discardExpr = nullptr; // the expression of the ExprStmt being emitted: its value is not used
	int zeroSign = 0; // the VM keeps one constant for 0.0 and -0.0 per function (the first one added): every zero literal takes its sign
	std::string fxLit(NumberExpr *n, TypeP t);
	std::string floatLit(double d);
	std::string tmp() { return "_t" + std::to_string(++uniq); }
	std::string tmp(const char *role) { return nameMark('t', std::to_string(++uniq) + "_" + role); } // a temporary named for its job (`stop`, `step`, `line`): resolveNames spells it, a program name wins

	// ---------------------------------------------------------------------------------------------- scopes
	void push() { scopes.emplace_back(); }
	void pop() { scopes.pop_back(); }
	size_t hideLo = 0, hideHi = 0; // scopes [hideLo, hideHi) belong to a function around the lambda being emitted: invisible (a lambda sees its parameters and the globals)
	VarInfo *find(const std::string &n);
	std::set<std::string> boxedNames; // names that appear where the VM shares a string or list with a list element
	// D221: the same, per function. computeBoxed records the names each function body (its closures included) marks; while a function is analysed or emitted `boxedNames` is narrowed to
	// those, plus what the top level marks, plus the marked names that are global variables. Outside a function it is the union over the program, as before.
	std::set<std::string> boxedAll, boxedTop, globalVarNames;
	std::map<const FuncStmt *, std::set<std::string>> boxedPerFn;
	std::set<std::string> *boxTarget = nullptr;
	struct BoxScope {
		Emitter &e; std::set<std::string> saved; bool on = false;
		BoxScope(Emitter &em, const FuncStmt *f) : e(em) {
			auto it = e.boxedPerFn.find(f);
			if (!f || it == e.boxedPerFn.end()) return;
			on = true;
			saved = e.boxedNames;
			std::set<std::string> n = it->second;
			n.insert(e.boxedTop.begin(), e.boxedTop.end());
			for (auto &g : e.boxedAll) if (e.globalVarNames.count(g)) n.insert(g);
			e.boxedNames = std::move(n);
		}
		~BoxScope() { if (on) e.boxedNames = std::move(saved); }
	};
	std::set<const Expr *> boxedUses; // the very mentions computeBoxed marked
	// a loop variable whose own loop shares it with no list (another loop or variable of the same name does) needs no cell of its own: `for r in members do: { a.feed(r) }`
	struct LoopBox {
		Emitter &e; std::vector<std::string> gone;
		LoopBox(Emitter &em, const ForEachStmt *f);
		~LoopBox() { e.boxedNames.insert(gone.begin(), gone.end()); }
		LoopBox(const LoopBox &) = delete;
		LoopBox &operator=(const LoopBox &) = delete;
	};
	std::string cppK(K k, TypeP t) { return k == K::TR ? tupResCpp(t) : isStackArray(t) || isSpan(t) || isBitset(t) || isOrdered(t) ? cppT(t) : k == K::I && bigT(t) ? "ys::I" : (k == K::G || k == K::O || k == K::LO || k == K::P || k == K::D || k == K::T || k == K::TO || k == K::SE || k == K::FN || k == K::NM || k == K::U || k == K::RG || k == K::VC || k == K::TL || k == K::ER || k == K::CL || k == K::FX || k == K::LX || k == K::HD) ? cppT(t) : cppOf(k); }
	std::set<std::string> redeclNames; // S23: names of references and of what they refer to: a `let` of the same name again in the same scope is a new variable (the reference keeps the old one)
	VarInfo &declare(const std::string &n, K k, bool locked, int line, int col, TypeP ty = nullptr);
	static void kids(Expr *e, const std::function<void(Expr *)> &f);
	static void visit(Expr *e, const std::function<void(Expr *)> &f) {
		if (!e) return;
		f(e);
		kids(e, [&](Expr *k) { visit(k, f); });
	}
	static void visitStmts(const std::vector<Stmt *> &ss, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		for (Stmt *s : ss) visitStmt(s, sf, ef);
	}
	static void visitStmt(Stmt *s, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef);
	double mag(Expr *e);
	bool ownVmList(Expr *obj);
	bool safeInt(Expr *e) { return mag(e) <= 4.0e18; }
	bool readsOnly(FuncStmt *f, int depth = 0);
	bool selfFreeFn(const FuncStmt *f, std::set<const FuncStmt *> &seen); // D229: the body (and what it reaches through obj.m() / super().m()) never names `self`: it can run with no instance
	bool selfFreeName(const std::string &method);
	const std::vector<Stmt *> *prog0 = nullptr; // the top-level statements of the file being emitted
	bool memberNamed(const std::string &n); // D229: some `x.n` (read, store, call target) appears anywhere in the program
	bool effectful(Expr *e);
	bool plainUnionIdx(Expr *x);
	bool runsCode(Expr *e); // evaluating it can run user code or change something: its place among the other operands is visible
	bool bindInTurn(const std::vector<Expr *> &xs); // the compiler does not keep the order of the braced list `T{xs...}` (cl): each element goes into a temporary first
	bool replacesPlace(Expr *place, Expr *writer); // a call in the writer assigns a field or global of that name as a whole
	bool raises(Expr *e);
	std::string mcallText(MethodCallExpr *m, const std::string &pre, const std::string &recv, const std::string &post, const std::string &list, const std::string &where);
	bool actsInTurn(MethodCallExpr *m) { std::vector<Expr *> xs = m->args; xs.push_back(m->object); return orderSeen(xs); }
	void eachRefArg(Expr *x, const std::function<void(Expr *)> &fn);
	bool turnSeen(Expr *reader, Expr *writer); // evaluating `writer` can change something `reader` reads: which of the two runs first shows in the value of `reader`
	bool orderSeen(const std::vector<Expr *> &xs); // more than one of them can raise or run code: it shows which one is evaluated first, and C++ leaves the order of the arguments of a call open
	bool quiet(Expr *e);
	bool quietRow(Expr *e);
	bool globalReads = true;

	// 8J: an element of a tuple of objects is const for the VM (a write through it raises ConstError) unless the tuple came from `$`; the native tuple has no such flag, so an object element
	// may only be READ through (`t[0].n`, `t[0] is x`); anything else (a call on it, a store, a binding, a reference) is refused
	std::set<Expr *> toIdxOk;
	void computeTO(const std::vector<Stmt *> &program);
	void dropUnusedMethods(const std::vector<Stmt *> &program);

	// 8J: a set of objects or a dict keyed by objects is emitted only in a few shapes (a `let` from a literal, `length`, `is in`, a loop, an index read, a store `d[k] = v`, `println`): every
	// expression of such a type must be one of these uses, else the function is refused (the VM keeps a stale hash when an element changes; the other operations are not probed)
	std::set<Expr *> soOk;
	void computeSO(const std::vector<Stmt *> &program);

	// the names whose value is put into a list as the same object (docs/strict-mode-log-s4.md, aliasing table)
	std::set<const Expr *> trWant; // calls whose K::TR result the expression around them takes as it is
	Em trVal(Expr *e) { if (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL) trWant.insert(e); return ex(e); }
	std::string tupReturn(Expr *v, int line, int col);
	bool tupOwned(Expr *x, bool &isVar);
	static bool scalarTupleKey(TypeP t) { // a sort key `(-r.cpu, r.pid)`: a tuple of ints, floats and strings (the VM orders such keys element by element, as std::tuple does)
		if (!t || t->k != TK::Tuple || t->flex || t->args.empty()) return false;
		for (TypeP a : t->args) if (!a || !(a->k == TK::Int || a->k == TK::Float || a->k == TK::Str) || bigT(a)) return false;
		return true;
	}
	bool deadLocal(Expr *v, Stmt *at);
	std::map<const FuncStmt *, std::set<const Expr *>> deadArgs; // per function: the arguments of a method-call statement that name a local nobody mentions after it (and that nothing else holds)
	bool deadArg(Expr *x);
	std::set<const LetStmt *> narrowConst; // `if c.f is T as v` where c is a const name and v is written through (a method that writes, a field store): v is a const view, as on the VM
	void computeNarrowConst(const std::vector<Stmt *> &program);
	std::map<std::string, bool> fieldRO;
	bool fieldNeverMutated(const std::string &cls, const std::string &name); // no code of the program changes (index store, mutating method, `@` loop, argument of an unknown call) a collection read through a field of that name // `self.f = local`: a local `let` of the function's own top level that nothing mentions after this statement (nothing else holds the value: it is the field's alone)
	bool cellInit = false; // finishLet: the value is already the cell of a boxed variable
	void computeBoxed(const std::vector<Stmt *> &program);
	void lateCells();
	void checkConstFlows(const std::vector<Stmt *> &program); // 27 Dec 2026: an object taken out of a const container by a loop or an unpacking stays const in the VM: refused where the native variable cannot carry the mark
	void computeConstTags(const std::vector<Stmt *> &program); // D190: does the program store or return a const source (then references carry a const bit and writes check it)
	bool constTags = false;
	void computeFieldConst(const std::vector<Stmt *> &program); // the fields (by name) that may hold a const list, dict, set or text: a write through one raises ConstError, the cell of a list field carries the bit
	std::set<std::string> fieldConstKeys; // `Class.field` (the class that declares it; `*.field` when the object's class is not known)
	std::string fieldKey(TypeP objTy, const std::string &name);
	std::set<std::string> fieldHeldFns; // the functions and methods that may hand back something const (sw::heldTextFns)
	bool fieldHeld(Expr *x) { if (fieldConstKeys.empty()) return false; for (; x && (x->type == ExprType::INDEX || x->type == ExprType::GET); x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object) if (x->type == ExprType::GET && fieldConst(static_cast<GetExpr *>(x)->object->sty, static_cast<GetExpr *>(x)->name)) return true; return false; } // a place inside a field that may hold a const value
	std::set<const MethodCallExpr *> argsHeld; // the writes through a field whose arguments are already in temporaries
	bool fieldSrc(Expr *v); // a value that carries the const mark into a field
	std::string handleStore(Expr *v, bool marked) { if (marked && (v->type == ExprType::CALL || v->type == ExprType::METHOD_CALL)) return "ys::ctag(ys::mkc<" + cppT(v->sty) + ">(" + ex(v).c + "))"; /* what a function hands back is a new list, the VM marks it const */ std::string h = handle(v, v->sty); return marked && h.compare(0, 9, "ys::ctag(") != 0 ? "ys::ctag(" + h + ")" : h; } // the cell a list field takes (with the const bit when the value is const)
	bool fieldConst(TypeP objTy, const std::string &name) {
		if (fieldConstKeys.empty()) return false;
		const std::string k = fieldKey(objTy, name);
		if (fieldConstKeys.count(k) || fieldConstKeys.count("*." + name)) return true;
		if (k[0] != '*') return false;
		for (const std::string &x : fieldConstKeys) if (x.size() > name.size() && x.compare(x.size() - name.size() - 1, std::string::npos, "." + name) == 0) return true;
		return false;
	}
	std::set<std::string> constCls; // the classes a const object can have at run time (its own, the subclasses, those its fields hold)
	bool constAnyCls = false;		  // a const value of an open type
	bool mayBeConst(TypeP t);
	bool loopCarries(const ForEachStmt *f);
	Expr *writingCallback(MethodCallExpr *m); // `objs.map(f)`, `objs.each(f)`, ...: the function argument, when it may do more than read the object it is given
	std::string markedCallback(MethodCallExpr *m, Expr *f, const std::string &c); // the function `c` with its object marked const when the list is
	// 27 Dec 2026: the variable of a loop over objects keeps the const bit of its element (when the program can have a const object of that class, and the body does more than read)
	bool loopMarks(const ForEachStmt *f, TypeP t) { return mayBeConst(t) && (compBodies.count(f) || !loopReads(f)); }
	std::string markElem(Expr *col, const std::string &elem) { return gConstSrc.count(col) && !gConstMay.count(col) ? "ys::ctag(" + elem + ")" : ctagHeld(col, elem); }
	Expr *constHolder(Expr *x); // `h` of `h.f`, `h.f[i]`: an object that may be a const view at run time; what is reached through it is as const as it is
	std::set<std::string> constLeak; // methods that can hand out something reached through `self` to code that may write it: they take `ys_cs`, whether they run on a const object
	std::set<std::string> constWrite; // the methods that write to `self` (or call one that does) in a class a const object can have: they test ys_cs where they write
	bool selfRooted(Expr *x);
	bool selfPlace(Expr *x) { return selfCs() && x && (x->type == ExprType::GET || x->type == ExprType::INDEX) && selfRooted(x); } // a place in `self` of a method that may run on a const object
	std::set<std::string> selfWriterNames();
	bool writesSelf(const std::vector<Stmt *> &body, std::set<std::string> &callees);
	void computeConstLeaks();
	bool takesCs(const FnInfo &fi) { return fi.cls && !fi.isCtor && fi.f && constLeak.count(fi.f->name); }
	bool selfCs() { return cur && takesCs(*cur); }
	static bool isSelf(const Expr *x) { return x && x->type == ExprType::VAR && static_cast<const VarExpr *>(x)->name == "self"; }
	std::string csParams(const FnInfo &fi, bool decl) { return takesCs(fi) ? fi.params + (fi.params.empty() ? "" : ", ") + "bool ys_cs" + (decl ? " = false" : "") : fi.params; }
	Expr *csRecv = nullptr; // set by methodCall for the next bindCall: the receiver's expression
	std::string constOf(Expr *x, const std::string &c) { // is the object `x` (its C++ text c) a const view? "" when it cannot be
		if (isSelf(x)) return selfCs() ? "ys_cs" : "";
		if (gConstSrc.count(x) && !gConstMay.count(x)) return "true"; // the name is const, its handle has no bit
		Expr *h = constHolder(x);
		std::string r;
		if (h) {
			if (!constChain(h)) unsup("a method called on an object taken out of a field of a computed object that may be const (the VM keeps it const)", x->line, x->col);
			r = constOf(h, objRef(h));
		}
		return (r.empty() ? "" : r + " || ") + "ys::cvh(" + c + ")";
	}
	std::string ctagHeld(Expr *x, const std::string &c) {
		Expr *h = constHolder(x);
		if (!h) return c;
		if (isSelf(h)) return "ys::ctag_if(ys_cs, " + c + ")";
		if (!constChain(h)) unsup("an object or container taken out of a field of a computed object that may be const (the VM keeps it const)", x->line, x->col);
		return "ys::ctag_as(" + ctagHeld(h, ex(h).c) + ", " + c + ")";
	}
	// a union value `x` (text c) with an object inside: the object is what is const. A fresh cell for a list element (`mkc<...>(v)`) gets the mark on v, not on the cell
	std::string ctagUnion(Expr *x, const std::string &c) {
		if (!gConstSrc.count(x) && !mayBeConst(x->sty)) return c;
		const size_t at = c.compare(0, 21, "ys::mkc<std::variant<") == 0 && c.back() == ')' ? c.find(">(") : std::string::npos;
		const std::string pre = at == std::string::npos ? "" : c.substr(0, at + 2), v = at == std::string::npos ? c : c.substr(at + 2, c.size() - at - 3), post = pre.empty() ? "" : ")";
		if (gConstSrc.count(x)) {
			Expr *r = x;
			while (r->type == ExprType::INDEX || r->type == ExprType::GET || r->type == ExprType::METHOD_CALL) r = r->type == ExprType::INDEX ? static_cast<IndexExpr *>(r)->base : r->type == ExprType::GET ? static_cast<GetExpr *>(r)->object : static_cast<MethodCallExpr *>(r)->object;
			if (!gConstMay.count(x)) return pre + "ys::ctag(" + v + ")" + post;
			if (r == x) return c;
			if (r->sty && kindOf(r->sty) == K::O) return pre + "ys::ctag_as(" + ex(r).c + ", " + v + ")" + post;
			return pre + "ys::ctag(" + v + ")" + post;
		}
		Expr *h = constHolder(x);
		if (h && !isSelf(h) && !constChain(h)) { // `self.cell(i).value`: the holder is computed once, the value read from it is as const as it is
			const std::string suf = x->type == ExprType::GET ? "->" + FLD(static_cast<GetExpr *>(x)->name) + fsfx(static_cast<GetExpr *>(x)->name, x->sty) : "";
			if (!suf.empty() && v.size() > suf.size() && v.compare(v.size() - suf.size(), suf.size(), suf) == 0) {
				const std::string t = tmp();
				return pre + "\001 const auto " + t + " = " + v.substr(0, v.size() - suf.size()) + "; ys::ctag_as(" + t + ", " + t + suf + "); })" + post;
			}
		}
		return pre + ctagHeld(x, v) + post;
	}
	std::string ctagIf(Expr *x, const std::string &c) {
		if (!constTags) return c;
		if (isSelf(x)) return c; // (its value has the mark: ex)
		if (x && x->sty && kindOf(x->sty) == K::U) return ctagUnion(x, c);
		if (!gConstSrc.count(x)) return x && x->sty && kindOf(x->sty) == K::O ? ctagHeld(x, c) : c;
		if (x->sty && x->sty->k == TK::Str && c.compare(0, 7, "ys::at(") != 0 && c.compare(0, 8, "ys::dat(") != 0) return c; // D217: only the cell of a string element can carry the mark
		if (gConstMay.count(x)) {
			Expr *r = x;
			while (r->type == ExprType::INDEX || r->type == ExprType::GET || r->type == ExprType::METHOD_CALL) r = r->type == ExprType::INDEX ? static_cast<IndexExpr *>(r)->base : r->type == ExprType::GET ? static_cast<GetExpr *>(r)->object : static_cast<MethodCallExpr *>(r)->object;
			if (r == x) return c; // the variable's own handle has the bit when it holds a const object
			if (r->sty && kindOf(r->sty) == K::O) return "ys::ctag_as(" + ex(r).c + ", " + c + ")";
		}
		return "ys::ctag(" + c + ")";
	}
	// D217: marks on the elements of a copied const container
	bool tameParam(const FuncStmt *d, const std::string &name);
	bool loopReads(const ForEachStmt *f);
	bool fieldFromParam(const FuncStmt *d, const std::string &name);
	bool tameBody(const std::vector<Stmt *> &body, const std::string &name);
	int argMarks(Expr *x, Expr *call, size_t i);
	bool taggedCont(TypeP t);
	bool srcCont(Expr *x);
	bool flatNoMark(TypeP t);
	bool idxStrMut = false; // a lambda / nested function may do anything
	std::set<std::string> idxStrMutTypes; // the container types whose strings are changed in place through an index
	std::string ctagCont(Expr *x, const std::string &c);
	std::set<Expr *> markWant, markDone; // arguments that must be passed marked / that bindCall marked (the two must meet at the end)
	std::string convO(Expr *x, const Sink &sk);
	std::string handleRaw(Expr *x, TypeP et); // an object expression put where the VM shares it (a list, a field, a return): a const source keeps its const bit
	struct WCtx { bool on = false; std::string method; int line = 0, col = 0; bool index = false; } wctx; // D190: the expression being emitted is the target of a write (method or element / property store)
	WCtx twinW; // the write that goes to the object a twin call hands out (`o.get().append(1)`, `o.get()[0] = 1`): a const `o` raises there

	// ---------------------------------------------------------------------------------------------- program
	std::map<std::string, CInfo> classes;
	std::vector<CInfo *> classOrder; // parents first
	std::map<std::string, int> sigIds;
	std::vector<std::string> objGlobals; // global object variables: released when y_top ends (a long chain would overflow the small main stack at exit)

	std::string sigKey(const FuncStmt *f) {
		std::string k = f->name + "(";
		for (auto &p : f->params) k += (p.sty ? p.sty->str() : std::string("?")) + (p.mode == CopyMode::REF ? "@," : ",");
		return k + ")";
	}
	bool isAncestor(const CInfo *a, const CInfo *d) { for (const CInfo *x : d->mro) if (x == a) return true; return false; }
	void checkEarlyReads();
	static bool topCallsSuperCtor(const FuncStmt *f);
	static bool hasInspect(const CInfo &ci) {
		for (const CInfo *x : ci.mro)
			for (FuncStmt *f : x->methods) if (f->name == "__inspect__") return true;
		return false;
	}
	static bool allowedMagic(const std::string &n);
	FuncStmt *findDunder(const CInfo *c, const std::string &n) {
		for (const CInfo *x : c->mro)
			for (FuncStmt *f : x->methods) if (f->name == n) return f;
		return nullptr;
	}
	std::string fallOff(FuncStmt *f, const FnInfo &fi, const char *ind);
	bool travIter(Expr *col, int line, int cl, const std::string &I, std::string &out, Em &c, std::string *lazyFill = nullptr);
	bool freshListReturns(FuncStmt *f);
	static bool hasListAlt(const SType *t);
	bool ownedReturns(FuncStmt *f);
	static bool returnsConstParam(const FuncStmt *f); // D189
	static bool getChainOfVar(Expr *e) { while (e && e->type == ExprType::GET) e = static_cast<GetExpr *>(e)->object; return e && e->type == ExprType::VAR; } // `a.b.c`: fields of a variable
	bool freshListExpr(Expr *e);
	bool freshContExpr(Expr *e);
	bool descDefines(const CInfo *c, const std::string &n); // a subclass of c (not c) defines n
	FnInfo *dunderOn(TypeP t, const std::string &n);
	struct EnumVal { bool isStr = false, isF = false; long long i = 0; double d = 0; std::string s; };
	std::map<std::string, std::vector<std::pair<std::string, EnumVal>>> enumMembers; // enum class -> its members (inherited ones first)
	std::map<std::string, ClassStmt *> enumDecls;
	void collectEnum(ClassStmt *c);
	void plainEnumUnions(const std::vector<Stmt *> &program);
	void computeHashCls(const std::vector<Stmt *> &program);
	void collectClasses(const std::vector<Stmt *> &program);
	std::set<LetStmt *> dupField; // a field a derived class declares again at the ancestor's type: no second C++ member
	bool kindOnlyScalar(TypeP t) { K k = kindOf(t); return k == K::I || k == K::F || k == K::B || k == K::S; }
	std::vector<LetStmt *> allFields(const CInfo &ci) { std::vector<LetStmt *> r = ci.fields; r.insert(r.end(), ci.cfields.begin(), ci.cfields.end()); return r; }
	bool narrowedOpt(GetExpr *g);
	bool isErrC(const CInfo *c) { for (const CInfo *x : c->mro) if (!x->errRoot.empty()) return true; return false; } // a class inheriting a built-in error (directly or through user classes)
	Em newObject(CInfo &ci, FuncStmt *d, const std::vector<Expr *> &args, int line, int col);
	std::vector<std::pair<CInfo *, LetStmt *>> lateFields; // `let self.n: int` without a value
	static Expr *firstValue(TypeP t);
	bool setBeforeRead(CInfo &ci, const std::string &name);
	void collectCtorFields(CInfo &ci, FuncStmt *f);
	// static fields: the nearest class (from ci up) that declares `let obj.name`
	LetStmt *staticDecl(CInfo *ci, const std::string &name) {
		for (CInfo *x : ci->mro)
			for (LetStmt *l : x->statics) if (l->name == "obj." + name) return l;
		return nullptr;
	}
	std::vector<std::string> staticNames(CInfo *ci); // every static field visible in ci (declared there or in an ancestor)
	struct StaticRef { CInfo *cls = nullptr; LetStmt *decl = nullptr; int mode = 0; std::string name; }; // mode 0: `obj.f` in a method, 1: `Class.f`, 2: `instance.f`
	bool staticRefOf(GetExpr *g, StaticRef &r);
	bool ancHasDtor(CInfo *ci) { for (size_t xi = 1; xi < ci->mro.size(); xi++) for (FuncStmt *f : ci->mro[xi]->methods) if (f->name == "__destruct__") return true; return false; }
	bool ancHasCtor(CInfo *ci) { for (size_t xi = 1; xi < ci->mro.size(); xi++) if (!ci->mro[xi]->ctors.empty()) return true; return false; }
	// the constructors `new` of class ci runs: its own, else the nearest ancestor's (empty: none)
	std::vector<FuncStmt *> effectiveCtors(CInfo *ci) {
		for (CInfo *x : ci->mro) if (!x->ctors.empty()) return x->ctors;
		return {};
	}
	std::set<std::string> refilled; // the classes whose dead objects are filled again (ys::Spare)
	bool refills(CInfo &ci);
	bool cachedIsPure(FuncStmt *f);
	// sp13: a function that only reads (no write outside its own locals, no output, no object made) gets a fast copy in which an inferred int variable is a plain int64: a BigInt at its
	// `let` throws ys::Deopt and the call runs again from the start in the ordinary copy (nothing was changed, so the second run is the same call)
	bool deoptPure(const FuncStmt *f);
	bool writesNothing(const FuncStmt *f);
	bool quietCrew(const FuncStmt *f); // a task body that loops over a channel and prints nothing (ys::SpawnSite::crew)
	bool storesNothing(const FuncStmt *method);
	bool hookWrites(TypeP t);
	bool readsOnly(ForEachStmt *f); // readOnlyBody, and no hook that the body can run (`println(x)` runs __display__) stores anything
	bool cellsStay(ForEachStmt *f, const std::string &var, TypeP et, TypeP coll); // sp15: nothing in a loop body can change the element cell the variable `var` names, or the collection that holds it
	bool partsStay(ForEachStmt *f, TypeP et, TypeP coll);
	bool nameStays(const std::vector<Stmt *> &body, const std::string &var);
	bool loopVarStays(ForEachStmt *f, const std::string &var) { return nameStays(f->body, var); }
	bool frozenCell(TypeP et);
	std::string letCell(const std::string &name, TypeP sty, const std::string &val);
	bool letRow(const std::string &name, TypeP sty);
	bool heldField(Expr *x, const std::string &c, std::string &obj, std::string &field);
	bool localStays(const std::string &name);
	bool lentPath(Expr *x, const std::vector<Stmt *> &rest);
	bool lentLet(const std::string &name, TypeP sty);
	bool constUnread(const std::vector<Stmt *> &rest, const std::string &name);
	bool letterStays(const std::vector<Stmt *> &body, const std::string &n);
	static bool staysInFrame(const std::vector<Stmt *> &body); // no closure, nested function or task in it
	bool fieldFixed(const std::string &field);
	std::set<std::string> fieldsSet; // the names of the fields that some statement outside of a `let self.f` writes (fieldFixed)
	bool fieldsSetDone = false;
	std::string operandT(const std::string &T, Expr *x, const std::vector<Expr *> &later = {});
	std::string operandDecl(const std::string &T, const std::string &name, const std::string &c, Expr *x, const std::vector<Expr *> &later = {});
	std::string cellFor(Expr *x, TypeP et, const std::string &r);
	bool splitPiece(Expr *x, double *at = nullptr);
	bool holdsCell(ForEachStmt *f, const std::string &var, TypeP et);
	bool holdsPart(ForEachStmt *f, const std::string &var);
	std::map<const FuncStmt *, int> deoptMemo; // 0 in progress (taken as pure), 1 pure, 2 not
	bool deoptMode = false, deoptHit = false;
	// the copy of a function that runs after a test at its entry (parameters inside a range, a list field of `self` long enough): checks the test makes useless are left out
	bool guardMode = false;
	std::string guardInner;
	rng::Facts gf; // the facts that hold after the test, for the copy being emitted
	std::string entryGuard(FuncStmt *f, FnInfo &fi, rng::Facts &got);
	bool fieldLenStable(const FuncStmt *f, const std::string &name);
	std::set<std::string> refFields; // names of the fields some `@` in the program reaches
	bool refFieldsBuilt = false;
	int coldMsg = 0;
	std::string deoptInner;
	void checkCached(const std::vector<ParamSpec> &ps, TypeP ret, bool method, int line, int col);
	static std::string depthCheck(const std::string &body) { // the VM raises RecursionError for a call too deep before it looks for a kept result
		const size_t f = body.find("ys::Frame _frame"), l = body.find("ys::leaf_check(");
		if (f == std::string::npos && l == std::string::npos) return "";
		const size_t p = std::min(f, l), open = body.find_first_of("(;", p), end = body.find(';', p);
		return "    ys::leaf_check" + (body[open] == '(' ? body.substr(open, end - open) : std::string("()")) + ";\n";
	}
	std::string memoWrap(const std::vector<ParamSpec> &ps, K ret, TypeP retTy, const std::string &inner, const std::string &I, bool lam);
	static bool plainParamElem(const FuncStmt *f, Expr *v);
	static bool returnsAtRef(const FuncStmt *f);
	bool returnsMemberOrGlobal(FnInfo &fi);
	void prepFn(FnInfo &fi);
	void sameParams();
	// the VM keeps `self` alive for the whole call; a native method keeps it alive when the body can drop the last other reference to it
	// (it runs user code, or stores into an object or object-list place)
	// A method needs no guard when every call of its name has a receiver that something else holds for the whole call: a local variable that is never
	// passed as `@name` (the callee cannot reassign it), `self` (alive by the same argument one frame up), a super call, a fresh constructor result.
	// docs/strict-mode-log-s11.md. Off when the file imports strict modules (their calls were not scanned).
	std::set<std::string> constNames; // names declared `let const` anywhere: an in-place method on such a variable raises in the VM (ConstError), the native code would run it
	// D221: the same, per function. While a function is emitted, a name counts as const when this function (its closures included) declares it `let const`, or the top level does;
	// a `let const body` of another function says nothing about this one. Outside a function (a field initialiser, the top level) the program-wide set is used.
	std::set<std::string> globalConsts;
	const std::set<std::string> *fnConsts = nullptr;
	std::set<std::string> fnConstSet;
	bool isConstName(const std::string &n) { return fnConsts ? (fnConsts->count(n) > 0 || globalConsts.count(n) > 0) : constNames.count(n) > 0; }
	void enterFnConsts(const FuncStmt *f);
	// D221: no code of the program changes a string in place (`s[i] = c`, `+=` on an element, a reference to a string element, an in-place string method on an element): two lists that
	// hold one string cell cannot be told apart from two lists that hold equal strings, so the sharing of the cells need not be reproduced
	bool strFrozen = false;
	bool strAnyInPlace = false; // some text of the program is changed in place (`s.upper()`, `s[0] = c`)
	int textRefWrites(const FuncStmt *f, const std::string &n); // strict_emit_borrow.cpp
	bool frozenStrs(TypeP t) { return strFrozen && t && t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Str && kindOf(t) == K::G; } // `$x` of such a list can hold the same cells
	const Expr *slotGet = nullptr; // the `d.get(k, c)` of `d[k] = d.get(k, c) + 1`: the slot is looked up once, slotName points to it (slotMade: it is the slot, made when the key is new)
	bool slotMade = false;
	std::string slotName;
	static bool sameRead(Expr *a, Expr *b); // the same variable, field, element or literal
	bool strCallMut = false; // some in-place string method is called on the result of a call (`f(x).upper()`): a function that returns a shared string is then observable
	void computeStrFrozen(const std::vector<Stmt *> &program);
	static bool cellType(TypeP t);
	bool constCell(Expr *x);
	void checkConstAlias(const std::vector<Stmt *> &program);
	void computeConsts(const std::vector<Stmt *> &program);
	// isConst(x) / isLocked(x) of a plain name (S13): answered at compile time when the name is bound exactly once in the whole program by a `let`, a parameter or a
	// loop variable. Measured on the VM (docs/strict-mode-log-s13.md): isConst is `let const`; isLocked is `:=` (also with const) or a parameter; a loop variable is neither.
	struct BindInfo { int n = 0; bool isConst = false, locked = false, odd = false; };
	std::map<std::string, BindInfo> binds;
	bool anyLambda = false;
	void computeBinds(const std::vector<Stmt *> &program);
	bool keepOpt = false;
	std::set<std::string> unsafeKeep;
	// names of functions / methods whose result is, somewhere, kept as the value of a variable, a list element, a receiver ...: a result that is
	// the very string or list of a list (`return xs[0]`) would then be shared there by the VM. A result that is only passed on, printed or combined is a copy.
	std::unique_ptr<std::set<std::string>> constResults, constSelfResults; // functions and methods that may hand back something const; those of a const object (sw::heldTextFns)
	void constResult(Expr *x);
	std::set<std::string> riskyResults;
	// N1 (D196): names of list / dict fields held as a `ys::FCell` (a method hands the field out as a shared cell); the decision is by name and kind, so a class
	// declaration and every access of any class agree without resolving the owner
	std::set<std::string> cellFieldNames;
	static bool inTuple(Expr *x) { // a place inside an object that a tuple holds (`t[0].n`): const, as the tuple is
		for (; x; x = x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : nullptr)
			if (x->type == ExprType::INDEX && static_cast<IndexExpr *>(x)->base->sty && static_cast<IndexExpr *>(x)->base->sty->k == TK::Tuple) return true;
		return false;
	}
	bool cellField(const std::string &name, const TypeP &sty) { return !cellFieldNames.empty() && cellFieldNames.count(name) && sty && isCellKind(kindOf(sty)) && kindOf(sty) != K::S; }
	std::string fsfx(const std::string &name, const TypeP &sty) { return cellField(name, sty) ? ".r()" : ""; }
	bool twinShared(Expr *rv);
	// the call (a function call or a method call) `e` when it calls a function or method that has a cell twin (cellOnly) or any twin (a cell or a reference twin)
	Expr *twinCallOf(Expr *e, bool cellOnly = true) {
		if (!e || !e->res) return nullptr;
		if (e->type == ExprType::CALL ? e->res->kind != Resolved::UserFunction : !(e->type == ExprType::METHOD_CALL && e->res->kind == Resolved::Method)) return nullptr;
		auto it = fns.find(e->res->decl);
		if (it == fns.end()) return nullptr;
		return it->second.cellTwin || (!cellOnly && it->second.refTwin) ? e : nullptr;
	}
	// a position that takes a cell: a twin call, or `a if c else b` / `a and b` / `a or b` with such a call in it (the VM hands back the chosen operand itself)
	bool cellShape(Expr *e, bool cellOnly = true) {
		if (!e) return false;
		if (twinCallOf(e, cellOnly)) return true;
		if (e->type == ExprType::TERNARY) return cellShape(static_cast<TernaryExpr *>(e)->trueBranch, cellOnly) || cellShape(static_cast<TernaryExpr *>(e)->falseBranch, cellOnly);
		if (e->type == ExprType::BINARY) { auto *b = static_cast<BinExpr *>(e); return (b->op == TokenType::AND || b->op == TokenType::OR) && b->left && !b->bar && (cellShape(b->left, cellOnly) || cellShape(b->right, cellOnly)); }
		return false;
	}
	WCtx twinCur; // the write that follows, while the branches of a shape (`a() if c else b()`) are emitted
	std::string twinCell(Expr *c) { return twinCell(c, twinCur); }
	std::string twinCell(Expr *c, const WCtx &w); // w: the write that follows
	// the C++ that binds the shared object of `e` (a twin call or a shape with one) to the reference `vc`: a cell version holds the cell, a reference version the field itself
	std::string twinBind(Expr *e, const std::string &vc);
	// `body` emits an expression whose receiver / base is the twin call (or shape) held in `slot`: the call is made once, its object is held for the expression and the receiver is a name for it
	template <class F> Em withTwinRecv(Expr *&slot, F body) {
		Expr *tc = twinCallOf(slot, false);
		if (!tc && !cellShape(slot)) return body();
		Expr *tcx = slot;
		K tk = kindOf(tcx->sty);
		if (!(isList(tk) || tk == K::G || tk == K::S)) unsup("a generic call whose result the VM shares, of this type", tcx->line, tcx->col);
		std::string nm = "__tw" + std::to_string(++uniq);
		push();
		std::string vc = declare(nm, tk, false, tcx->line, tcx->col, tcx->sty).cpp;
		std::string bind = twinBind(tcx, vc);
		auto *v = new VarExpr(nm);
		v->sty = tcx->sty; v->line = tcx->line; v->col = tcx->col;
		Expr *saved = slot;
		slot = v;
		Em r;
		try { r = body(); } catch (...) { slot = saved; pop(); throw; }
		slot = saved;
		pop();
		r.c = "\001 " + bind + r.c + "; })";
		return r;
	}
	std::set<const Expr *> twinOk; // twin calls whose position keeps no sharing (a value copy is what the VM gives there too)
	std::set<const Expr *> twinKept; // twin calls in a position that keeps the very object (a list element, an operand of and / or, a stored value ...): only the sites that take the cell may emit them
	bool allRisky = false;
	void computeRisky(const std::vector<Stmt *> &program);
	void computeKeepOpt(const std::vector<Stmt *> &program);
	// ---------------------------------------------------------------------------------------------- handle-pure functions, borrowed handles
	// A function is handle-pure when nothing it runs can change which objects exist or what an object place holds: no store into an object place (a scalar field
	// or element store is fine), no object created, no user hook run (operators and printing on objects, `$`, constructors), and every call it makes goes to a
	// handle-pure function (per method NAME: an override is another function of that name). While such a function runs the object graph is frozen, so an
	// object reachable from `self` (or from a parameter nobody reassigns) stays alive for the whole call: a local that only walks that graph (`cur = cur.next`)
	// can be a raw pointer instead of a counted handle, and the function needs no keep-alive guard.
	const std::vector<Stmt *> *progPtr = nullptr;
	std::set<const FuncStmt *> pureFns;
	std::set<std::string> pureMethodNames;
	bool pureDone = false;
	std::set<std::string> pGlobals;
	// D227: what a call can write: the C++ types of the variables, fields and containers it (and all it calls) can store into. `sub`: types written through a
	// reference to a single value (an element or field of any holder of that type). `all`: not known (a closure, a function value, another task ...).
	struct Writes { bool all = false, obj = false; std::set<std::string> t, sub, fields, ip, names, refT; std::set<TypeP> drops; std::vector<const FuncStmt *> reach; }; // fields, names: names of the fields / variables that are assigned as a whole; refT: types assigned as a whole through a reference; ip: types a built-in method changes in place (the same object, not a new one)
	struct DirectWrites { Writes w; std::vector<const FuncStmt *> calls; };
	std::map<const FuncStmt *, DirectWrites> directW;
	std::map<const FuncStmt *, Writes> totalW;
	std::map<const FuncStmt *, DirectWrites> directWQ; // loopElemStable: the same without the task yields
	std::map<const FuncStmt *, Writes> totalWQ;
	std::set<std::string> wGlobals;
	std::map<std::string, std::vector<const FuncStmt *>> wMethods; // methods by name
	bool wReady = false;
	const DirectWrites &directWrites(const FuncStmt *f);
	const Writes &writesOf(const FuncStmt *f, bool method);
	// Can the code of `body`, with all it calls, replace or drop a stored function value, or an object or a container that may hold one? Then a closure can be freed while it runs.
	bool mayFreeClosures(const std::vector<Stmt *> &body);
	bool mayHoldFn(TypeP t);
	bool mayHoldClass(TypeP t, const CInfo *c);
	bool freesFns(std::vector<const std::vector<Stmt *> *> todo, bool viaValues); // the walk behind mayFreeClosures; viaValues: a call of a function value counts by itself (false while the function values are being looked at)
	int valueFrees = -1; // calling some function value of the program (or a hook) may do it: -1 not known yet
	bool fnHoldersDone = false;
	std::set<std::string> sharedNames; // the names of globals, captures and reference parameters anywhere in the program: an assignment to such a name can reach more than a variable of the function
	std::set<std::string> fnHolders; // the classes whose objects can hold a function value, directly or through what their fields hold
	bool onlyOwnWork(const FuncStmt *f);
	bool sameTree(const FuncStmt *a, const FuncStmt *b); // two methods of one name that can stand for each other in a call: the class of one is the class of the other or below it
	bool snapKind(const Em &L, TypeP lt, std::string &ty); // the left operand can be bound to a temporary (a plain value kind): its C++ type
	int laterWrites(Expr *reader, Expr *writer); // evaluating `writer` after `reader` was read: 0 changes nothing the reader read, 1 it stores a new value (the VM kept the old object: copy first), 2 it changes the object in place (the VM sees it)
	bool rowArg(Expr *x, const ParamSpec &p, const FuncStmt *f, bool method);
	bool mayOverwrite(const FuncStmt *f, bool method, Expr *arg, TypeP t, bool held = false); // the call can change or free the value `arg` (of type t) names while it runs
	bool replacesField(const std::vector<Stmt *> &body, const std::string &field); // the statements, or what they call, assign a field of that name
	bool liveList(Expr *col, const std::vector<Stmt *> &body, const std::string &I, std::string &out, Em &c); // D227: a loop over a field or a row reads the very list, as the VM does
	// A list, dict or set the VM holds while calls in the rest of the expression (or the loop body) give its variable, field or row a new value: `xs[f()]`, `xs.append(f())`,
	// `println(xs, f())`, `for x in xs: f()`. The C++ name would show the new value (or a row that is gone), so the place is held for as long as it is read (ys::Pin, a copy of the cell).
	struct Eff { bool all = false; std::set<std::string> names, fields, refT, t, ip, given; }; // what the calls of some expressions store as a whole; given: variables passed as `@name` to a call that may store into them
	void effNode(Eff &e, Expr *x); // adds the call x itself makes (not those of its operands)
	Eff effOf(const std::vector<Expr *> &xs);
	bool objMoves(Expr *obj, const Eff &e, bool dry = false);
	Eff bodyEff(ForEachStmt *f);
	bool strLoopLive(ForEachStmt *f, Expr *col);
	bool strTouched(Expr *place, const Eff &e);
	bool strPlace(Expr *x); // a variable, field or element that holds a string
	bool refCaptured(const std::string &n); // a closure of the current function holds the variable by reference
	int strChange(Expr *place, const std::vector<Expr *> &later); // what `later` can do to the string read from `place`: 1 give the place a new string, 2 change the string in place, 3 both
	bool loopList(ForEachStmt *f, Expr *col, const std::string &I, std::string &out, Em &c);
	bool rebinds(const Eff &e, Expr *base, bool dry, bool str = false); // str: a string variable counts too (the receiver of a change in place)
	bool holdPlace(Expr *base, std::string &bind, std::string &place);
	// `mk().xs`, `mk().inner.rows[0]`, `rows()[0]`: a field or element of a value nothing else holds dies with it, so a C++ reference to it would dangle. Such a place that is about to be
	// bound by reference is emitted under a TempObj: `pre` binds the value the chain starts from to a name, ex(x) then reads through that name.
	struct TempObj {
		Emitter &e;
		Expr *obj = nullptr;
		std::string pre;
		TempObj(Emitter &em, Expr *x);
		~TempObj() { if (obj) e.rawEm.erase(obj); }
		TempObj(const TempObj &) = delete;
		TempObj &operator=(const TempObj &) = delete;
	};
	Expr *tempRoot(Expr *x); // the value the chain x starts from, null when x is no field or element or the chain starts from a variable
	bool holdFor(Expr *x, const std::vector<Expr *> &later, std::string &pre, std::string &c); // c: how x is read now; true: x is held in `pre` and c names the held place
	std::set<std::string> pinned; // the places holdPlace made
	bool pinsOn(); // some place of the program is held: whole-list stores go through ys::rebind
	std::string rebindTo(const std::string &place, K k, const std::string &val); // `place = val`
	std::map<const ForEachStmt *, std::vector<Expr *>> compParts; // the loops of a comprehension: the expressions that run inside them
	Eff everEff;
	std::set<std::string> everStr; // what the whole program stores
	std::set<std::string> everCaptured; // the names its closures capture by reference
	bool everReady = false;
	int pinState = -1;
	bool strPins = false; // set with pinState: some string variable is held, stores into string variables go through ys::rebind too
	std::string hoist(Expr *&slot); // the value of `slot` in a temporary (C++ gives the operands of a call no order, or reads the object first)
	// `body` runs with the held place in `slot` and the values of `first`, worked out after the place was taken, in temporaries; false: nothing to hold
	template <class F> bool withHeld(Expr *&slot, const std::vector<Expr *> &writers, const std::vector<Expr **> &first, std::string &bind, F body) {
		if (!slot || !slot->sty || !rebinds(effOf(writers), slot, false, slot->type == ExprType::INDEX)) return false; // (a string element is a cell: held like a row)
		std::string place;
		const K k = kindOf(slot->sty);
		if (!holdPlace(slot, bind, place)) return false;
		std::string nm = "__hold" + std::to_string(++uniq);
		push();
		declare(nm, k, false, slot->line, slot->col, slot->sty).cpp = place;
		auto *v = new VarExpr(nm);
		v->sty = slot->sty; v->line = slot->line; v->col = slot->col;
		std::vector<std::pair<Expr **, Expr *>> saved = {{&slot, slot}};
		struct Back { Emitter *e; std::vector<std::pair<Expr **, Expr *>> &s; ~Back() { for (auto &p : s) *p.first = p.second; e->pop(); } } back{this, saved};
		slot = v;
		for (Expr **x : first) { Expr *was = *x; bind += hoist(*x); if (*x != was) saved.push_back({x, was}); }
		body();
		return true;
	}
	std::map<const FuncStmt *, std::set<std::string>> capWrittenIn; // see localArg
	bool localArg(Expr *x, K want); // a variable nothing but the caller's own statements can reach
	std::map<std::string, std::vector<const FuncStmt *>> pByName;
	std::function<bool(Expr *, const FuncStmt *)> pExprOk;
	std::function<bool(const std::vector<Stmt *> &, const FuncStmt *, const std::set<std::string> &)> pBlockOk;
	static bool isPlainCls(const SType *t) { return t && classOfType(t) && kindOf(t) == K::O; }
	std::set<std::string> borrowSet; // the locals of the function being emitted that are raw pointers
	static bool scalarKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX; }
	static bool scalarListKind(K k) { return k == K::LI || k == K::LF || k == K::LB; }
	void computePure();
	// ---------------------------------------------------------------------------------------------- escape analysis 1 (docs/longtail.md "Escape analysis 1")
	// A local `let c := C(args)` that provably never leaves its function lives on the C++ stack (no allocation, no count traffic; the variable is a raw pointer to it).
	// The rule is syntactic: every mention of `c` is `c.field` (a scalar, string or object field, read or written) or `c.m(...)` where m returns a scalar and lets
	// `self` escape nowhere (same rule, checked in m's body); `c` is declared once and never rebound; the class has no inheritance, no `__` method but the constructor
	// (no __destruct__, __copy__, __clone__, __display__...), is not an error class, and the file has no cycle collector. Anything else keeps the heap object.
	std::set<std::string> stackSet; // the locals of the function being emitted that are stack objects
	std::set<std::string> iSet; // the locals of the function being emitted that can be a ys::IDict
	std::set<std::string> chSet; // the locals of the function being emitted that can be a ys::ChDict
	std::set<std::string> chDictLocals(FuncStmt *f);
	void stackFields(const std::vector<Stmt *> &program); // a list field that always holds N numbers and is only indexed, measured and looped over becomes a stack_array in the object
	std::set<std::string> idictLocals(FuncStmt *f); // the locals that can be a ys::IDict
	bool reachesSelf(const FuncStmt *f); // a call of f can lead to a call of f
	void intAccumulators(FuncStmt *f); // a float local that only adds int terms in counted loops is an int64 (reads convert)
	std::set<const Expr *> accReads; // the reads of such locals: `(double)x`
	std::set<const LetStmt *> accLets; // their lets (letStmt marks the variable it declares)
	void stackListLocals(FuncStmt *f); // a local `[x] * N` list of numbers (N constant, 1..64) that is only indexed, measured and looped over becomes a stack_array
	void sinkInits(const std::vector<Stmt *> &program); // `let x := y` of a list, then an `if` that assigns x on some path: y is copied on the other paths only
	bool chDictVar(Expr *base) { if (!base || base->type != ExprType::VAR) return false; VarInfo *v = find(static_cast<VarExpr *>(base)->name); return v && v->chDict; }
	bool escMentions(Expr *e, const std::string &n); // total: an unknown or unwalked node counts as a mention
	static Expr *escRoot(Expr *e) {
		while (e && (e->type == ExprType::GET || e->type == ExprType::INDEX)) e = e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : static_cast<IndexExpr *>(e)->base;
		return e;
	}
	static bool escValueKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::O; }
	bool escBodyOk(const std::vector<Stmt *> &body, const std::string &n, bool selfMode, const Stmt *decl, std::set<const FuncStmt *> &seen);
	bool escSelfSafe(const FuncStmt *f, std::set<const FuncStmt *> &seen); // the body lets `self` go nowhere (a cycle of calls is assumed safe: it only adds uses that are checked once)
	std::set<std::string> stackObjects(FuncStmt *f);
	bool onlyWalkUses(const std::vector<Stmt *> &body, const std::string &n);
	std::set<std::string> borrowNames(FuncStmt *f, FnInfo &fi);
	bool needsKeep(FuncStmt *f);
	bool hasCalls(FuncStmt *f, std::vector<const FuncStmt *> *callees = nullptr, bool *known = nullptr);
	struct Depth {
		int levels = 0, sites = 0; // sites: its calls of functions with a known depth
		size_t bytes = 0, own = 0;
		bool small = false; // a short function without calls: its plain version is the one that checks the depth, no `__deep` is written
		std::vector<const FuncStmt *> calls;
		void atLeast(const Depth &o) { levels = std::max(levels, o.levels); bytes = std::max(bytes, o.bytes); }
	};
	std::map<const FuncStmt *, Depth> depths; // strict_emit_levels.cpp: functions that do not count their calls
	std::map<std::string, std::vector<const FuncStmt *>> byMark;
	std::map<std::string, Depth> inNames; // the functions, methods and factories whose calls in an `__in` body go to the `__in` version
	const Depth &depthOf(const FuncStmt *f);
	void findDepths();
	bool mainCalled = true; // does the program itself call `main`?
	bool hasTwin(const FnInfo &fi), hasDeep(const FnInfo &fi), onceMain(const FnInfo &fi), asksOnce(const FnInfo &fi), twinForm(const FnInfo &fi);
	std::string callTwin(const std::string &text, const char *suffix, Depth *most = nullptr);
	std::string depthTwins(const FnInfo &fi, const std::string &sig, const std::string &inner, const std::string &params);
	enum HookKind { ANY_HOOK, COPY_HOOK, EQUAL_HOOK };
	std::set<std::string> hookHold[3];
	bool hookHoldDone[3] = {};
	const std::set<std::string> &hookHolders(HookKind kind);
	bool holdsAny(TypeP t, const std::set<std::string> &cls) { std::set<std::string> s; typeClasses(t, s); for (auto &n : s) if (cls.count(n)) return true; return false; }
	void renameModuleVar(ModInfo &m, const std::string n, const std::vector<Stmt *> &fileProg, bool allowImport = false);

	std::set<AssignStmt *> topRebind; // LT3: assignments that stand for a top-level `let` of a name the file already declared
	bool run(const std::vector<Stmt *> &program0, const std::string &script, std::string &cpp);

	// __copy__ (ruling 3 of 2026-12-14): a plain binding of an object that something else holds runs the hook. Native: a `let`, a `=` to a variable, a by-value argument of a user function /
	// method / constructor and the loop variable of `for x in list` (ys::hk_held: always, the source is a variable, a field or an element; ys::hk_fresh: the result of a call, only when
	// something else holds it, the VM's use_count test). A binding anywhere else (a field or element store, append / insert / extend, `@`, `*args`, a lambda, a comprehension) is refused.
	// `__ref__` stays refused. A class with the hook is in no hierarchy.
	std::set<std::string> copyClasses;
	std::map<const Expr *, int> hookAt; // 1: ys::hk_held, 2: ys::hk_fresh
	bool hookedT(TypeP t) { const SType *c = t ? classOfType(t) : nullptr; return c && copyClasses.count(c->name); }
	bool hookMentions(TypeP t) { std::set<std::string> s; typeClasses(t, s); for (auto &n : s) if (copyClasses.count(n)) return true; return false; }
	// LT-B3: `__ref__` whose every `return` is `self`: `@x` is then the plain reference plus the hook's side effects, which run at each `@x`. The hook is called before the statement
	// `let r = @x` / `f(@x, pure args)` / `o.m(@x, pure args)` (the only places taken); `@x` anywhere else, or a hook that may return another object, is refused.
	std::map<Stmt *, std::vector<VarExpr *>> refHookStmts;
	std::set<Expr *> pendingRefs;
	bool refGeneral = false; // some `__ref__` may return another object: `let r = @x` then binds a reference to the variable when the hook returned x's object, else to the hook's result (a run-time choice)
	FuncStmt *refHookOf(const std::string &cls);
	void checkRefHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs);
	bool dfltDiff(FuncStmt *f, size_t i);
	void checkHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs);

	// __destruct__ (ruling 2 of 2026-12-14, docs/strict-mode-log-rulings.md): the objects are shared_ptr owned like the VM's refcount, so a local dies at its scope end
	// (reverse declaration order), a returned object in the caller, a reassigned one at the assignment: the same events as the VM. What C++ does differently is
	// handled by the runtime (survivors at `exit` / the end of the program, newest first: DReg; fields newest first: release_kids) or refused here:
	// a class in a hierarchy, `self` used as a value, a cycle of holders (the VM collects it later), try/finally, a temporary in the middle of an expression
	// (the VM destroys it as soon as nothing holds it, C++ at the end of the statement), a destructor that can fail in a file with a catch of Error / Warning.
	std::string gcT(const std::string &c) { return c; } // a new list is an allocation the VM counts toward its next collection
	bool pendOn = false; // pending-warning points: the end of a try body, the end of a function
	std::set<std::string> dtorClasses, holderClasses; // classes with a __destruct__; classes that can hold such an object (directly or through fields)
	void typeClasses(TypeP t, std::set<std::string> &out, int depth = 0) {
		if (!t || depth > 12) return;
		if (t->k == TK::Class) out.insert(t->name);
		for (TypeP a : t->args) typeClasses(a, out, depth + 1);
	}
	std::set<const Expr *> dtorWrap; // calls and field reads with a temporary operand that holds an object with a destructor: the temporary dies when the call is over, not at the end of the statement
	bool dtorHolds(TypeP t) { return holdsAny(t, holderClasses); }
	bool dtorDirect(TypeP t) { return holdsAny(t, dtorClasses); }
	void checkDestructors(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs);
	// D208: weak fields. weakAnchors: the topmost class of a hierarchy that a weak field can point at (it carries the ys::WeakAnchor); weakFamily: those and their descendants (their ys_predtor clears the control block first)
	std::set<std::string> weakAnchors, weakFamily;
	void computeValueClasses(const std::vector<Stmt *> &program); // strict_emit_value.cpp
	void computeMessageTuples(const std::vector<Stmt *> &program);
	bool valDeep(CInfo &ci); // a value class with a handle in it (or in a value it holds)
	std::map<std::string, std::string> valStructs; // class: its C++ struct
	std::string clsDecls; // the forward declarations of every class
	void computeWeak();
	void emitClass(CInfo &ci, std::string &fwd, std::string &structs, std::string &d);

	bool usesLibs = false; // a library with a signature file is imported: its objects are the VM's, their __destruct__ runs through the VM
	bool libImport(ImportStmt *im) {
		if (!strictLibrary(im->libName)) return false;
		static const std::set<std::string> direct = {"Math", "Random", "Time", "Os", "System", "Regex", "FileStream", "Vector", "Events", "Serial", "Ffi", "Process", "Itertools", "Collections"};
		if (direct.count(im->libName)) unsup("a library with the name of the built-in module " + im->libName, im->line, im->col); // calls of these are emitted by name
		usesLibs = true;
		if (kNativeTasks && libSpawnsTasks(im->libName)) { gUsesConc = true; libTasks = true; } // its handlers run as tasks: the program gets the task runtime and its workers
		return true;
	}
	bool libTasks = false; // an imported library starts tasks of its own (Http.Server)
	static bool libSpawnsTasks(const std::string &module);
	// D214: why the tasks of this program must share one worker ("" when they need not): ordinary values have plain reference counts and no locks, so a value that two tasks can
	// reach without a copy (a global, a static field, what a handler closure captured, a cached function's results) is only safe on several workers when nobody can change or count it
	std::string sharedStateOf(const std::vector<Stmt *> &program0);
	bool taskExit = false, taskFfi = false, taskLib = false; // sharedStateOf: code that tasks can reach ends the program, calls C, holds an object of a library
	void topStmt(Stmt *s);
	// S25: a call in a top-level initialiser of the main file. The VM runs the top level in order: what the call reaches (by name: every function of that name,
	// every constructor of a class, every magic method) must already be defined, and every global it names must already be declared (otherwise the VM raises
	// NameError and the native program would read the zero-initialised global).
	const std::vector<Stmt *> *mainTop = nullptr;
	// S25: a function defined in a function body (no capture list): hoisted to a plain function. The VM defines it when the statement runs and only the code of the enclosing
	// function can call it (probed: another function's call of the name is a NameError), so it must be a direct statement of the body and every call of it must come after
	// the `define` inside that body.
	std::set<FuncStmt *> nestedOk;
	void hoistNested(const std::vector<Stmt *> &program, std::vector<FuncStmt *> &funcs);
	// S25: a global list of ints / floats that no code of the program ever resizes, reassigns, aliases or passes on: its elements never move, so `return @g[i]` can hand
	// out a C++ reference (every mention is an index, a length / print / println argument or a method that does not change the list)
	std::vector<FuncStmt *> rootFuncs;
	const std::vector<Stmt *> *progRef = nullptr;
	std::map<std::string, bool> frozenCache;
	bool globalListFrozen(const std::string &g);
	bool globalElemRet(const FuncStmt *f, Expr *v);
	std::set<const CallExpr *> nameErrCalls; // top-level initialiser calls of a function defined later: NameError when run
	void checkNoCalls(Expr *e, Stmt *at = nullptr);
	static void usedNames(const std::vector<Stmt *> &body, std::set<std::string> &out); // every variable name a body mentions, nested closures included
	static std::set<std::string> capRefNames(const std::vector<Stmt *> &body, bool withConst);
	static std::set<std::string> capWritten(const std::vector<Stmt *> &body) { return capRefNames(body, false); }
	static bool lamLocal(const std::vector<Stmt *> &body, LambdaExpr *l);
	static bool handleRebound(const std::vector<Stmt *> &body, const std::string &n); // strict_emit_borrow.cpp
	bool objParamOwn(const FuncStmt *f, size_t i);
	bool objParamBorrowed(const FuncStmt *f, const FnInfo &fi, size_t i);
	bool loopElemStable(ForEachStmt *f, Expr *col);
	bool loopLeaves(ForEachStmt *f, Expr *col, bool &refOk); // the loop leaves the function after any change of the list: it walks the list itself
	std::set<const Expr *> divSafe; // the divisors `x / w` that markGuardedDivs proved not zero
	void markGuardedDivs(FuncStmt *f);
	std::map<std::string, std::string> lookupViews; // C++ text of a set place -> the look-up view of it that the loops being emitted hold (setViews)
	std::vector<std::string> setViews(ForEachStmt *f, std::string &pre); // the sets `x is in S` reads in f that nothing in f changes: `pre` makes their views, the result lists their places
	std::set<std::string> tsShared; // taskShared()
	bool tsDone = false;
	const std::set<std::string> &taskShared();
	// the variables of this body that a closure which may outlive the call holds by reference: they are declared in a heap box
	std::set<std::string> capBox;
	std::set<std::string> capBoxScan(const std::vector<Stmt *> &body);
	bool capBoxParam(const ParamSpec &p) { return capBox.count(p.name) && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && !bigT(p.sty) && !(isCellKind(kindOf(p.sty)) && boxedNames.count(p.name)); }
	bool strPlainWrites(const std::vector<Stmt *> &body, const std::string &n);
	bool plainTexts(const std::string &name, TypeP t, std::string &val);
	bool plainBase(Expr *base) { VarInfo *v = base->type == ExprType::VAR ? find(static_cast<VarExpr *>(base)->name) : nullptr; return v && v->plainTexts; }
	std::set<std::string> mutatedNames(const std::vector<Stmt *> &body);
	void keyKeepsText(Expr *key, const std::vector<Expr *> &later);
	bool writesParam(const FuncStmt *f, const std::string &name);
	std::string rootName(Expr *x);
	bool sharesInner(TypeP t);
	bool writesInner(const std::vector<Stmt *> &body, const std::string &name);
	std::set<std::pair<const FuncStmt *, std::string>> sharedLocals; // locals that share inner lists or objects with a field of self
	TypeP kwargsDict(const ParamSpec &p); // `**kw: T` is a dict[str, T] (run-time dict, insertion order of the call's keywords)
	bool dictScalar(TypeP t) { // dict[int | str, int | float | bool | str]: a table of plain values
		if (!t || t->k != TK::Dict || t->args.size() != 2 || bigT(t->args[0]) || bigT(t->args[1])) return false;
		K kk = kindOf(t->args[0]), vk = kindOf(t->args[1]);
		return (kk == K::I || kk == K::S) && (vk == K::I || vk == K::F || vk == K::B || vk == K::S);
	}
	// D218: `$x` of a dict held in a field: the objects it holds are copied through the memo of the whole copy (sharing between fields is kept), the cells of lists and dicts by a deep copy
	std::string dictDeep(const std::string &f, TypeP t) { return kindOf(t->args[1]) == K::O ? "ys::dp(" + f + ", m)" : "ys::deep(" + f + ")"; }
	// D218: `let self.f : list[...] = <non-literal>`: the VM copies the list and shares the element cells. Lists of lists share them as the native cells do (probed, list_field_init_forms);
	// a string cell that two lists hold sees an in-place `+=` of the other (probed: the native vector does not), so a list with strings is taken only from what makes new strings
	static bool typeHasStr(TypeP t) { if (!t) return false; if (t->k == TK::Str) return true; for (TypeP a : t->args) if (typeHasStr(a)) return true; return false; }
	bool gFieldInitOk(LetStmt *l) {
		if (l->value->type == ExprType::LIST || !typeHasStr(l->sty) || strFrozen || (!listStrChanged && kindOf(l->sty) == K::G && l->sty->k == TK::List && l->sty->args.size() == 1 && l->sty->args[0]->k == TK::Str)) return true; // (no text of a list[str] is ever changed in place: a copy of the list and the cells are not told apart)
		return l->value->type == ExprType::METHOD_CALL && l->value->res && l->value->res->kind == Resolved::BuiltinMethod && static_cast<MethodCallExpr *>(l->value)->object->sty && static_cast<MethodCallExpr *>(l->value)->object->sty->k == TK::Str; // `text.chars()`, `s.split(",")`
	}
	static bool numUnionV(const Em &v) { // a union value whose members are all int, bigint or float
		if (v.k != K::U || !v.ty || v.ty->k != TK::Union) return false;
		for (TypeP a : v.ty->args) if (!(a->k == TK::Int || a->k == TK::BigInt || a->k == TK::Float)) return false;
		return true;
	}
	TypeP variadicList(const ParamSpec &p) {
		if (!p.isVariadic || !p.sty || bigT(p.sty) || p.sty->k == TK::Enum) return nullptr;
		K k = kindOf(p.sty);
		return (k == K::I || k == K::F || k == K::B || k == K::S || (k == K::O && p.sty->k == TK::Class) || (k == K::U && kindOf(tList(p.sty)) == K::G)) ? tList(p.sty) : nullptr; // LT8B: a union of scalars / lists: a list of shared cells
	}
	std::set<Expr *> varTuple; // S23: a variadic parameter that is an argument of println / print / typeof: shown as the tuple it is in the VM
	void variadicGuard(FuncStmt *f, const std::string &name, TypeP lt);
	std::string paramDecl(const ParamSpec &p, const std::set<std::string> &mut, int line, int col);

	static bool takesOver(const FuncStmt *f, const ParamSpec &p); // a constructor's list parameter whose one use is `let self.x = $p`
	bool diesInReturn(Expr *x); // a local list whose last use is this argument of `return C(xs, ...)`
	const Expr *retNow = nullptr; // the value of the `return` being written
	static bool deepScalarList(TypeP t) { // list[str], list[list[int]], ...: shared cells without objects
		if (!t || t->k != TK::List || t->args.size() != 1) return false;
		TypeP e = t->args[0];
		return e && (e->k == TK::Str || e->k == TK::Int || e->k == TK::Float || e->k == TK::Bool || deepScalarList(e));
	}
	std::set<std::string> intRangeVars; // S21: const range variables whose bounds are all ints (the checker types every element of a range as int; a float range would print floats)
	bool intRangeExpr(Expr *e);
	// S22: the checker types a range's elements from its bounds (`range[int]` / `range[float]`); a declared `range` (no element type) is still refused where its elements matter
	bool rangeKnown(Expr *e) { if (e->type == ExprType::METHOD_CALL && (static_cast<MethodCallExpr *>(e)->method == "reverse" || static_cast<MethodCallExpr *>(e)->method == "copy") && rangeKnown(static_cast<MethodCallExpr *>(e)->object)) return true; /* 8L: a reversed range keeps its bounds' type */ return (e->sty && (e->sty->k == TK::Class || e->sty->k == TK::Bytes)) || (e->sty && e->sty->k == TK::Range && !e->sty->args.empty()) || intRangeExpr(e); }
	// S24: the copy of a plain function whose parameters in `mask` are reference parameters (for the call sites that write `@` there)
	std::map<std::pair<const FuncStmt *, unsigned>, FuncStmt *> variantF;
	std::vector<FuncStmt *> pendingVariants;
	FnInfo *refVariant(FnInfo &base, unsigned mask, int line, int col);
	// LT1: the copy of a plain function whose reference parameters in `mask` are bound to a const variable of the caller: reads work, a write raises ConstError
	std::set<const Expr *> atArgs; // the arguments written `f(@x)` of a call by name (a method call has an OWNERSHIP node instead)
	std::set<const ParamSpec *> constRefP; // LT1: the reference parameters (of a constVariant copy) bound to a const variable of the caller
	FnInfo *constVariant(FnInfo &base, unsigned mask, int line, int col);
	std::set<const ParamSpec *> cellP; // the reference parameters (of a cellVariant copy) that are the cell of an inner list
	FnInfo *cellVariant(FnInfo &base, unsigned mask, int line, int col);
	// speed 3b: value-range facts (strict_range.hpp), accumulated over the functions emitted so far (the nodes are unique to their function)
	rng::Facts rf;
	bool proofsOn = std::getenv("YS_NO_PROOFS") == nullptr;
	std::map<const void *, std::string> verFlags; // B8: accesses a counted loop proved inside the list once, before the loop: IndexExpr -> the name of its flag
	std::map<const FuncStmt *, std::pair<int, long long>> recInfo; // B4: functions whose depth is bounded by a decreasing int parameter: (parameter, lowest value at a self call)
	std::map<std::string, std::set<size_t>> refPosMap;
	bool refPosBuilt = false;
	void computeFacts(FuncStmt *f, const std::set<const void *> *assume = nullptr, rng::Facts *only = nullptr, const rng::Entry *entry = nullptr);
	rng::Facts rfv; // D226: the facts of the versioned copies whose element values were checked at run time
	bool verVal = false; // the copy being emitted is one of them
	const std::string &tableOf(const Em &e, Expr *x) { static const std::string none; if (!x || x->type != ExprType::VAR) return none; VarInfo *v = find(static_cast<VarExpr *>(x)->name); return v && v->global && e.c == v->cpp ? v->table : none; }
	std::map<const FuncStmt *, rng::Table> resultR; // resultRange
	const std::set<const void *> noNodes;
	const rng::Table *resultRange(const Resolved *r);
	bool factSafe(const void *k) const { return rf.safe.count(k) || verSafe.count(k) || verCalc.count(k) || (verVal && rfv.safe.count(k)) || (guardMode && gf.safe.count(k)); }
	bool factNonneg(const void *k) const { return rf.nonneg.count(k) || verCalc.count(k) || (verVal && rfv.nonneg.count(k)) || (guardMode && gf.nonneg.count(k)); }
	std::string atR(const std::string &base, const std::string &iv, const std::string &where, const void *ix, bool bigIdx);
	std::string atW(const std::string &base, const std::string &iv, const std::string &where, const void *ix);
	// --int-overflow=raise|wrap: both operands are plain native ints (a `bigint` or an operand that can already be a BigInt keeps the generic path)
	bool intModeOn(const Em &L, const Em &R, TypeP lt, TypeP rt) {
		return gIntOverflow && L.k == K::I && R.k == K::I && !L.big && !R.big && lt && rt && lt->k == TK::Int && rt->k == TK::Int;
	}
	struct Fill { std::string list; double most = 0; bool sure = true, inner = false; }; // a list the turns of a loop append to: at most how many a turn, whether every turn does, whether an inner loop does
	std::vector<Fill> fillsOf(const std::vector<Stmt *> &body);
	std::set<std::string> roomMade; // the lists a loop around this one has made the room for
	struct Room { std::vector<std::string> front, turn, made; };
	Room roomFor(ForEachStmt *f, const std::string &turns, double known, const std::string &span, const std::string &walked = "");
	void bodyWithRoom(ForEachStmt *f, const Room &room, std::string &out, int d);
	bool cellMode = false; // generics v5 (5a): emitting the `__cell` twin of an instance (it returns the element cell)
	bool shapeAny = false; // handle() of a `?:` / `and` / `or` whose branches are shared elements (not only twin calls): set while a cell twin returns one
	bool refMode = false; // generics v5.1: emitting the `__ref` twin of a method (it returns the field of `this` by reference)
	bool toMode = false; // speed/text 5: emitting the `__to` twin of a function that returns a text: it puts the result into a ys::Wr (the writer of a join) and returns nothing
	std::vector<FnInfo *> toWanted; // the twins a join asked for, emitted after all functions
	std::set<FnInfo *> toSeen;
	bool toEligible(const FnInfo &fi);
	std::string wrTwin(Expr *x, const std::string &text, const std::string &w);
	bool slotMode = false; // S24: emitting the `__slot` variant of a function that returns an element reference
	std::vector<Unsup> refused; // the functions the emitter refused (emitFuncKeep): reported together
	void emitFuncKeep(FnInfo &fi) { // emit one function; a refusal is kept and the next function is tried, so one run names every refused function
		const size_t nProtos = protos.size(), nDefs = defs.size(), nScopes = scopes.size(), nLoops = loops.size(), nBlk = blkPos.size(), nSm = smStack.size();
		try { emitFunc(fi); }
		catch (const Unsup &u) { refused.push_back(u); scopes.resize(nScopes); loops.resize(nLoops); blkPos.resize(nBlk); smStack.resize(nSm); protos.resize(std::min(protos.size(), nProtos)); defs.resize(std::min(defs.size(), nDefs)); cur = nullptr; slotMode = cellMode = refMode = false; }
	}
	void emitFunc(FnInfo &fi) {
		if (fi.retElem >= 0 && !slotMode) { emitFunc0(fi); slotMode = true; emitFunc0(fi); slotMode = false; return; }
		if (fi.cellTwin && !cellMode && !refMode) { emitFunc0(fi); cellMode = true; try { emitFunc0(fi); } catch (...) { cellMode = false; throw; } cellMode = false; return; }
		if (fi.refTwin && !cellMode && !refMode) { emitFunc0(fi); refMode = true; try { emitFunc0(fi); } catch (...) { refMode = false; throw; } refMode = false; return; }
		emitFunc0(fi);
	}
	void emitFunc0(FnInfo &fi);
	std::string typeWord(K k, TypeP t = nullptr);

	// ---------------------------------------------------------------------------------------------- statements
	std::string ind(int n) { return std::string(4 * n, ' '); }

	std::vector<std::pair<const std::vector<Stmt *> *, size_t>> blkPos; // the statement being emitted in each enclosing block
	struct ScopeMk { std::string name; size_t loopDepth; };
	std::vector<ScopeMk> smStack; // the ys::tk::ScopeMark objects of the blocks being emitted (task handles live there: an early exit marks them)
	static bool taskHandleType(TypeP t) { return t && ((t->k == TK::Class && tkName(t->name)) || (t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Class && tkName(t->args[0]->name))); }
	void block(const std::vector<Stmt *> &ss, std::string &out, int depth);
	bool elemRefSafe(const std::string &alias);
	void scoped(const std::vector<Stmt *> &ss, std::string &out, int depth) {
		push();
		block(ss, out, depth);
		pop();
	}
	std::string conv(Em e, K want, const Sink &sk, int line, int col, TypeP wty = nullptr);
	// LT8B: a list into a union with a list member: a new cell holding a copy (a let, a parameter, a result copy the container), or with `share` the shared cell
	// of a variable / element (a list literal, append: the VM puts the very object there)
	std::string unList(Expr *x, TypeP wty, bool share) {
		for (auto *m : wty->args)
			if (flatListT(m) && cppT(m) == cppT(x->sty)) return cppT(wty) + "(std::in_place_type<" + altCpp(m) + ">, " + (share ? handle(x, m) : "ys::mkc<" + cppT(m) + ">(" + ex(x).c + ")") + ")";
		unsup("list of another type into a union", x->line, x->col);
	}
	std::string convE(Expr *x, K want, const Sink &sk, TypeP wty = nullptr);

	// ---- S18: type tests and `as` bindings on unions of scalars and optionals
	static std::string altCpp(TypeP a) { return altCppT(a); }
	std::set<LetStmt *> asElide; // an `as n` of a string that is never written, in a block where its source does not change: n is a const reference, not a copy
	static bool tagKind(K k) { return k == K::N || k == K::U || k == K::P || k == K::NM || k == K::I || k == K::F || k == K::B || k == K::S || k == K::NL; }
	static bool jsonPure(Expr *x);
	Em tagTest(const StrictTest &t, int line, int col);
	Em elemTest(BinExpr *b); // generics 6: `x is list[int]`
	void prepAs(const std::vector<Stmt *> &body);
	void asLet(LetStmt *l, std::string &out, bool global);
	LetStmt *letNow = nullptr;
	void stackLet(LetStmt *l, std::string &out);
	void letStmt(LetStmt *l, std::string &out, bool global);
	// `let r = @x` (S16): r is another name of the local variable x (a C++ reference), for a plain variable of the same function that stays alive as long as r
	// (no `delete`, which strict refuses for names) and is never rebound by `r = @y`. A reference to an element or a field, or to a variable that can die first, is refused.
	// `let r = @l[i]` of a local list of int / float / bool (S16): r is the element, a C++ reference into the vector. The VM's reference dies when the list shrinks or is
	// replaced; so every mention of `l` in the function must be one that keeps the vector as it is (an index, println / length, a method that is not in place), and the
	// function calls no user code (a list that came in by sharing could change under it).
	// S20: a local scalar list that has `@l[i]` references and statements that shrink or reorder it (the VM kills those references): the statements that
	// bump the list's generation get `++counter` after them (bumpAfter). The list must be mentioned only as an index base, a print / length argument,
	// a method receiver, `l += x`, and its initialiser must be a fresh value (so no other code can change it). Else the counter is not made and the
	// reference falls to the old rule (refused when the list changes).
	// 8F: the scalar locals of a function that `r = @y` / `r = @b.f` rebinds (targets) and the locals such a statement names (srcs). A function with a lambda or a nested
	// function gets no entry; a target also used as `@r`, `r += x`, `r++`, a loop variable, a multi-assignment target or a parameter is dropped.
	struct VRefInfo { std::set<std::string> targets, srcs; };
	std::map<FuncStmt *, VRefInfo> vrefCache;
	VRefInfo &vrefInfo(FuncStmt *f);
	VarInfo *erefOf(Expr *e) {
		if (!e || e->type != ExprType::VAR) return nullptr;
		VarInfo *v = find(static_cast<VarExpr *>(e)->name);
		return v && v->eref ? v : nullptr;
	}
	static Expr *refArgVar(CallExpr *c, int i);
	std::map<Stmt *, std::vector<std::string>> bumpAfter;
	std::map<Stmt *, std::array<std::string, 4>> rebindHold; // 8D: `l = ...` in a reference loop over l: holds, cur, list, list type
	std::map<Stmt *, std::string> guardBefore; // 8D: C++ text emitted before a statement (the dead-reference test of a dict reference loop)
	std::map<Stmt *, std::pair<std::string, std::string>> rebindList; // `l = ...` of a list with references: counter, list
	std::map<std::string, std::vector<Stmt *>> bumpStmts; // counter name -> the statements that bump it
	void listBumps(VarInfo &vi, const std::string &ln, std::string &out);
	void erefCheck(LetStmt *l, const std::string &ln, VarInfo *lv);
	void elemERef(LetStmt *l, IndexExpr *ix, VarInfo *lv, std::string &out);
	bool quietBody(const std::vector<Stmt *> &body);
	bool growSafeBody(const std::vector<Stmt *> &body, const std::string &ln, const std::string &vn, const std::vector<Stmt *> &fbody);
	bool erefLoopOk(ForEachStmt *f);
	bool rebindOnlyBody(const std::vector<Stmt *> &body, const std::string &ln, std::set<Stmt *> &out);
	bool badRefIndex(Expr *e);
	std::string refIndexRaise(Expr *e) {
		return "ys::raise(\"TypeError\", \"List index must be an integer\", " + loc(static_cast<OwnershipExpr *>(e)->expr) + ")";
	}
	static std::string elemKeyOf(Expr *e);
	void nestedAlias(LetStmt *l, OwnershipExpr *o, std::string &out);
	void elemAlias(LetStmt *l, OwnershipExpr *o, std::string &out);
	bool constRefUsesOk(const std::string &name, K k);
	void fieldAlias(LetStmt *l, GetExpr *g, std::string &out);
	void aliasLet(LetStmt *l, std::string &out, bool global);
	void finishLet(const std::string &name, K k, bool locked, const std::string &val0, int line, int col, std::string &out, bool global, bool dyn = false, TypeP sty = nullptr);
	void multiLet(MultiLetStmt *l, std::string &out, bool global);
	std::string condOf(Expr *e);
	std::string truthy(const Em &v);
	void stmt(Stmt *s, std::string &out, int d);
	void stmt0(Stmt *s, std::string &out, int d);
	bool hasJump(const std::vector<Stmt *> &ss);
	void emitJump(char kind, const std::string &I, std::string &out, const std::string &rv, int line, int col);
	void tryStmt(TryStmt *t, std::string &out, int d);
	std::string relabel(const std::string &code);
	std::set<std::string> errVars;
	bool isBuiltinErr(const std::string &n) {
		static const std::set<std::string> names = {"Error", "RuntimeError", "TypeError", "ValueError", "IndexError", "LookupError", "KeyError", "DivisionByZeroError", "MathError",
			"AssertionError", "RecursionError", "RangeError", "ArgumentError", "EmptyContainerError", "FormatError", "OverflowError", "CastError", "NameError", "NotImplementedError", "InvalidStateError", "MemoryError", "IOError", "ConstError", "OwnershipError"};
		return names.count(n) > 0 || findErrorType(n) != nullptr;
	}
	bool isWarnName(const std::string &n);
	std::vector<std::string> errLineage(const std::string &n); // the class, its user ancestors, the built-in ones
	void throwStmt(ThrowStmt *t, std::string &out, int d);
	std::string incCheck(IncDecExpr *inc, const std::string &I);
	AssignStmt *incToAssign(IncDecExpr *inc);
	std::string varAssignExpr(AssignStmt *a);
	void assign(AssignStmt *a, std::string &out, int d);
	Em compound(AssignStmt *a, const Em &cur2);
	void multiAssign(MultiAssignStmt *m, std::string &out, int d);
	void forStmt(ForStmt *f, std::string &out, int d);

	void forEach(ForEachStmt *f, std::string &out, int d);
	void forEachBody(ForEachStmt *f, std::string &out, int d);
	void versioned(Stmt *f, std::string &out, int d, const std::function<void(std::string &, int)> &emit);
	void versionedInner(Stmt *f, std::string &out, int d, const std::function<void(std::string &, int)> &emit);
	// B8 for nests (strict_emit_nest.cpp, report D226): the innermost loops of a counted loop nest that cannot resize a list run unchecked behind one question asked before the nest
	struct NestRow { IndexExpr *node; std::string key; std::vector<const void *> nodes; };
	struct NestInner { std::string guard; std::vector<const void *> nodes, safe, div; std::vector<NestRow> rows; bool valued = false; std::string calcGuard; std::vector<const void *> calc; bool gain = false, mid = false; };
	std::map<const void *, std::string> verRow; // `x[i]` of the unchecked copy being emitted -> the reference to that row, fetched in front of the loop
	std::map<const Stmt *, NestInner> nestInner; // innermost loop -> the flags it needs and the accesses it may run unchecked
	std::set<const void *> verFast; // the accesses of the copy being emitted that run unchecked
	std::set<const void *> verCalc; // D236: the int operations of that copy that run unchecked: the results stay in 64 bits, the operands of `% //` are not negative
	std::set<const void *> verSafe, verDiv; // D235: the arithmetic of the indexes of that copy: `+ - *` that stay in 64 bits, `% //` by a positive divisor
	std::map<const ForStmt *, WhileStmt *> forWhile;
	WhileStmt *forAsWhile(ForStmt *f); // `for init if cond then step` after its init: what the planner looks at
	bool inNest = false;
	bool nestOwn = false; // the plan of the nest covers a loop around the innermost ones only: those may have their own
	bool nestPlain = false; // emitting a loop as written, the loops in it too
	std::vector<Expr *> hoistFields(Stmt *f, std::string &out, int d);
	void nestPlan(Stmt *f, std::string &out, int d);
	std::map<const FuncStmt *, bool> helperFns;
	bool helperFn(FnInfo &fi);
	bool exactMode = false; // emitting the `__x` copy of a helper
	std::vector<FuncStmt *> pendingExact; // the helpers that need one
	void emitExact(FuncStmt *f);
	Em provenSteps(TokenType op, const std::string &l, const std::string &r);
	Em fxExact(TokenType op, const Em &L, const Em &R);
	bool otherCalls(Expr *e, bool pure); // does e call anything but the exact copy of a helper (pure: and but the built-ins of an int expression)?
	// ---- LT3 vectors
	std::set<Expr *> mixedVec;
	TypeP vecTarget = nullptr;
	std::set<const Expr *> andOrCopy; // N6: `a or b` on collections whose value goes to a `let`, `return` or `println` (copied there, as on the VM)
	Expr *printArg = nullptr;
	std::vector<Expr *> *printSiblings = nullptr; // the arguments of the println that printArg is one of
	std::string lateText; // the call that makes the text of the argument just written, without its `<objects>))`
	bool lastInLine(Expr *arg); // no argument behind `arg` runs code: its text can be made at once (the VM evaluates every argument, then the text hooks run)
	std::set<Expr *> forColls; // the collection expressions of the for loops met so far
	bool isMixed(Expr *x);
	void noMixed(Expr *x) { if (isMixed(x)) unsup("a vector whose element kinds the checker types differently (mixed ints and floats, empty, a 2D cross product)", x->line, x->col); }
	bool vecPure(Expr *x); // no call that could change a vector or a variable
	static char vecChar(TypeP t) { return t && t->k == TK::Vector && t->args[0]->k == TK::Int ? 'I' : 'F'; }
	std::string vecElemV(const Em &e, char want, int line, int col); // the VM value of an element; want: 'I' / 'F' (the declared element type), 0: as it is
	Em incObj(IncDecExpr *inc, bool value = false);
	Em tlLit(TupleExpr *t);
	std::string tlLetName;
	bool tlLetOk = false; // 8H: the tuple literal being emitted is the whole value of a `let` (it may share changing list variables)
	std::vector<std::pair<size_t, std::string>> tlPend;
	bool tlUsesOk(const std::string &name, const std::string &list, const std::vector<Stmt *> &body);
	Em tlMutCall(MethodCallExpr *m);
	Em tlBinary(BinExpr *b);
	Em vecLit(VectorExpr *v);
	Em vecCall(CallExpr *c);
	Em vecBinary(BinExpr *b);
	Em vecOp(BinExpr *b, const Em &L, const Em &R);
	Em vecMethod(MethodCallExpr *m, const Em &recv);
	void vecLoop(ForEachStmt *f, std::string &out, int d);
	void vecAssign(AssignStmt *a, std::string &out, int d);
	std::string callUser(CallExpr *c, int line, int col);

	// ---------------------------------------------------------------------------------------------- expressions
	Expr *retLit = nullptr; // the list literal of the `return` being emitted (8M: a local dict in it dies with the call, so the list may own it)
	std::map<Expr *, Em> rawEm; // synthetic argument expressions of a run-time `**dict` binding (bindCall): their C++ text is known already
	// N9 (D206, strict_emit_alias.cpp): an in-place method returns the receiver itself in the VM; a node that holds two operands, the first of them the receiver, the second a change of it
	struct AliasIn { int kind = 0; std::string key; };
	std::map<Expr *, bool> aliasMemo;
	std::set<Expr *> aliasBusy;
	std::string aliasKey(Expr *x);
	int aliasMutKind(MethodCallExpr *m);
	static bool copyAsked(MethodCallExpr *m);
	Expr *chainRoot(MethodCallExpr *m);
	bool handsOut(Expr *x);
	bool sharedResult(Expr *x);
	AliasIn aliasOf(Expr *c);
	void aliasMuts(Expr *c, std::vector<std::string> &out);
	std::vector<Expr *> aliasKids(Expr *x);
	bool aliasConflict(Expr *x);
	bool aliasChangedAfter(const std::string &key, Expr *v, const std::vector<Stmt *> *body = nullptr);
	void checkStrCells(const std::vector<Stmt *> &program);
	bool listStrChanged = true; // set by checkStrCells: a text held by a list (or joined with one) is changed in place somewhere
	void aliasStore(Expr *v);
	Em aliasEmit(Expr *x, bool discard);
	Em ex(Expr *e, bool discard = false);
	Em ex0(Expr *e, bool discard);
	Em compExpr(CompExpr *c);
	Em lambdaExpr(LambdaExpr *l);
	Em methodValue(GetExpr *g);
	// a tuple literal that is the value of a `return` or of a typed `let`: an int element that outgrows 64 bits makes the VM raise a tuple type mismatch with a text
	// that depends on that statement (docs/strict-mode-log-s8.md); everywhere else such a literal makes the file fall back
	// S25 (D81 b): an int comprehension whose element can outgrow 64 bits. The VM keeps the BigInt in an untyped list: a typed `let` / `return` of it raises a type mismatch that
	// names the element types, `println` shows the BigInt. Only those three places are matched (compSinkExpr); anywhere else the comprehension stays refused.
	bool compFast = false; // Perf 1: compExpr is writing the typed pass of an int comprehension that can overflow
	bool compPure(CompExpr *c); // no call, lambda, increment or comprehension anywhere in it: evaluating it twice cannot be seen
	std::string compSize(CompExpr *c);
	const Expr *compSinkExpr = nullptr;
	std::string compSinkPre;
	int compSinkLine = 0, compSinkCol = 0;
	bool compSinkPrint = false;
	bool joinSepOn = false; // `[s for ...].join("lit")`: the comprehension that is emitted next appends its strings into one string (sp3)
	std::string joinSepC;
	bool joinUsed = false;
	bool compSinkSum = false, compSumDone = false; // 8L: `sum([int expression that can overflow for ...])`: the list of BigInts is summed on the spot
	const Expr *tupSinkExpr = nullptr; // where the value of this tuple or list literal goes: what the VM says when an element outgrew 64 bits
	std::string tupSinkPre, tupSinkInto; // tupSinkInto: the type of the collection it is stored in ("Cannot put ... into ...")
	int tupSinkLine = 0, tupSinkCol = 0;
	struct TupSink { // one sink for the emission of `x`; the outer one comes back afterwards
		Emitter &e;
		const Expr *x0;
		std::string pre0, into0;
		int l0, c0;
		TupSink(Emitter &em, const Expr *x, const std::string &pre, const std::string &into, int line, int col) : e(em), x0(em.tupSinkExpr), pre0(em.tupSinkPre), into0(em.tupSinkInto), l0(em.tupSinkLine), c0(em.tupSinkCol) {
			if (x && (x->type == ExprType::TUPLE || x->type == ExprType::LIST)) { e.tupSinkExpr = x; e.tupSinkPre = pre; e.tupSinkInto = into; e.tupSinkLine = line; e.tupSinkCol = col; }
		}
		~TupSink() { e.tupSinkExpr = x0; e.tupSinkPre = pre0; e.tupSinkInto = into0; e.tupSinkLine = l0; e.tupSinkCol = c0; }
	};
	std::string vmTypeWord(TypeP t);
	bool hasTypeWord(TypeP t); // vmTypeWord knows it
	Em namedFnValue(const std::string &name, Expr *e);
	Em namedFnValueRaw(const std::string &name, Expr *e);
	Em callValue(CallExpr *c);
	Em classCall(CallExpr *c, const Em &fv);
	int fitOf(FuncStmt *f, const std::vector<Expr *> &args);
	std::map<const ForEachStmt *, std::function<void(std::string &, int)>> compBodies;
	// a loop body; when a `continue` inside a switch jumps to its end the body gets its own scope and the label
	bool shortLoop(ForEachStmt *f);
	void wrapBody(const std::string &body0, std::string &out, int d, bool tick = true) {
		const std::string body = (gSpawnTicks && tick ? ind(d) + "ys::tk::tick();\n" : std::string()) + body0;
		if (loops.back().label.empty()) { out += body; return; }
		out += ind(d) + "{\n" + body + ind(d) + "}\n" + ind(d) + loops.back().label + ": ;\n";
	}
	void bodyOf(ForEachStmt *f, std::string &out, int d) {
		auto it = compBodies.find(f);
		if (it != compBodies.end()) it->second(out, d);
		else { std::string b; push(); block(f->body, b, d); pop(); wrapBody(b, out, d, !gSpawnTicks || !shortLoop(f)); }
	}
	void switchStmt(SwitchStmt *sw, std::string &out, int d);
	static std::string vmTypeName(TypeP t, int line, int col); // the VM's typeName of the value a hook returned
	int nonStrHookV = -1;
	bool nonStrHook(); // some class has a __display__ / __to_string__ / __inspect__ that does not return a string: the print site is kept for the VM's TypeError
	std::string fmtAny(const Em &v, int line, int col);
	// A text made of several values (an f-string, a chain of `+`) is written as one ys::text({..}): each piece is an int, a literal or a string held by address
	struct Piece { std::string c; bool kept; std::string pad = {}; }; // kept: nothing that runs after it can change it (a literal, an int, a temporary); pad: `, 8, '>', ' '`
	struct Text { std::vector<Piece> p; bool quiet; }; // quiet: working the pieces out runs no code of the program
	std::unordered_map<std::string, Text> textOf; // the C++ text of a string expression -> its pieces
	bool quietText(Expr *e);
	Text textPieces(const Em &v, Expr *e, int line, int col);
	static void keepPieces(Text &t);
	std::string makeText(const Text &t);
	bool formatted(CallExpr *c, const Em &v, Piece &p); // `{x:>8}` as one piece (false: the general way)
	static std::string pieceList(const Text &t);
	std::string wrAppend(const std::string &w, const std::string &text); // `w += text` for the writer of a join
	std::string strAppend(const std::string &place, const std::string &text, bool own = false); // `place += text`; own: a local the emitter made
	// the text `head(...)` whose last `)` closes the first: what is inside. Any other text: ""
	static std::string inCall(const std::string &c, const std::string &head) {
		if (c.compare(0, head.size(), head) != 0) return "";
		int depth = 0;
		for (size_t i = head.size() - 1; i < c.size(); i++) {
			if (c[i] == '"' || c[i] == '\'') { const char q = c[i]; while (++i < c.size() && c[i] != q) if (c[i] == '\\') i++; }
			else if (c[i] == '(' || c[i] == '\001') depth++; // (`\001 ` opens a statement block that `})` closes)
			else if (c[i] == ')' && --depth == 0) return i + 1 == c.size() ? c.substr(head.size(), i - head.size()) : "";
		}
		return "";
	}
	static std::string cellIn(const std::string &c) { const std::string x = inCall(c, "ys::cp("); return x.empty() ? inCall(c, "ys::dr(") : x; } // a copy of what the cell X holds: X
	// evaluates v and throws the value away; a BigInt box it holds is freed
	std::string dropOf(const Em &v) { const std::string cell = v.big ? "" : cellIn(v.c); return v.big ? "ys::drop(" + v.c + ")" : "(void)(" + (cell.empty() ? v.c : cell) + ")"; }
	std::string asI(const Em &v) { return v.big ? v.c : "ys::mk(" + v.c + ")"; }
	std::string asIntLike(const Em &v) { // an int-like operand (int, bool) as ys::I
		if (v.k == K::B) return "ys::mk((long long)(" + v.c + "))";
		return asI(v);
	}
	std::string asDouble(const Em &v) {
		if (v.k == K::F) return v.c;
		if (v.k == K::B) return "(double)(" + v.c + ")";
		return v.big ? "ys::tof(" + v.c + ")" : "(double)(" + v.c + ")";
	}
	Em binary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col, TypeP lt, TypeP rt);
	std::shared_ptr<FT> ftOf(const Em &e);
	// the value of a decimal literal leaf such as `3LL` (0 when the leaf is anything else)
	static long long litVal(const std::string &l) {
		if (l.size() < 3 || l.size() > 12 || l.compare(l.size() - 2, 2, "LL") != 0 || l[0] < '1' || l[0] > '9') return 0;
		for (size_t i = 0; i + 2 < l.size(); i++) if (l[i] < '0' || l[i] > '9') return 0;
		return std::stoll(l.substr(0, l.size() - 2));
	}
	std::shared_ptr<FT> ftBind(const FT &f, std::string &pre, std::vector<std::shared_ptr<FT>> *divs = nullptr, bool noCalls = false); // every leaf into a temporary, left to right (none when no leaf calls anything)
	size_t ftLastAt = std::string::npos; // in ftBind's `pre`: where the declaration of the last leaf's temporary starts
	void ftInlineLast(std::string &pre, std::string &text);
	std::string ftGen(const FT &f);
	std::string ftFast(const FT &f);
	// the operands es (int expressions with a shape) evaluated left to right into native ints with one overflow flag; `fin(fast names, generic code of each)` builds the use of
	// the values; when the flag is set the generic ys::I code computes it instead (`fin` is then given the generic code twice as many times)
	// the generic recompute of an expression after an overflow, out of line (A3): its calls and temporaries stay out of the fast path's registers and layout; it only names value temporaries
	std::string cold(const std::string &gen) { return "([=]() __attribute__((noinline, cold)) { return " + gen + "; })()"; }
	std::string ftUse(const std::vector<const Em *> &es, const std::function<std::string(const std::vector<std::string> &)> &finFast, const std::function<std::string(const std::vector<std::string> &)> &finGen);
	std::string ftSink(const Em &e, const Sink &sk);
	Em withFT(Em r, const Em &L, const Em &R, char op, const std::string &where);
	Em ixNative(const Em &e); // an index as a plain int64
	// Facts of a straight run of plain statements (`let x := xs[a * 2]`, then `let y := xs[a * 2 + 1]`, `a++`): an index that came back from ys::at is below 2^40 in size, so the one
	// int variable or field it was worked out from is small too, and the next operations on it cannot overflow. Kept only through `let`s of scalars that run no code; any other
	// statement, and the end of the block, drops them. A fact is |leaf| <= bound, the leaf being the C++ text of a plain read.
	std::map<std::string, rng::W> ixFacts;
	std::vector<std::pair<std::string, rng::W>> ixPending;
	bool plainFactExpr(Expr *e);
	bool plainFactStmt(Stmt *s);
	void ixNote(const FT &f, rng::W bound);
	bool ftIv(const FT &f, rng::W &lo, rng::W &hi);
	bool ftOk(const Em &e) { return e.k == K::I && e.big && e.ft && e.ftc == e.c; }
	std::map<const BinExpr *, MethodCallExpr *> libOps; // the operators of library objects as the method calls they are
	Em binExpr(BinExpr *b);
	Em fxBinary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col);
	Em fxCall(CallExpr *c, uint8_t k);
	Em fxMethod(MethodCallExpr *m, Em recv);
	Em callExpr(CallExpr *c);
	Em bindCall(FnInfo &fi, const std::vector<Expr *> &cargs, int line, int col, const std::string &recv, const std::string &name, K retK);
	Em nsCall(MethodCallExpr *m);
	std::string objRef(Expr *x) {
		if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self" && cur && cur->cls) return "this";
		return "(" + ex(x).c + ")";
	}
	// can the handle x be None at run time (declared `C | None`)? The checker narrows plain variables, and a `f(@x)` call can still clear one
	// Only a plain name can be narrowed (every other `C | None` access is refused by the checker), and a narrowed name can only become None behind the
	// checker's back when a call clears it through `@name`, or when it is a global another function resets: those get the guard, the rest do not (speed).
	std::set<std::string> refNames; // the names the current function passes as `@name`
	std::set<std::string> trackedOwners; // 8G: classes whose fields may be missing (an ancestor of a class whose constructor skips super().__construct__)
	bool trackedF(TypeP ty, const std::string &fname);
	bool weakF(TypeP ty, const std::string &fname) { // D208: `fname` of the class `ty` is a weak field (its reads are `.lock()`)
		const SType *ct = ty ? classOfType(ty) : nullptr;
		if (weakFamily.empty() || !ct || !classes.count(ct->name)) return false;
		for (CInfo *x : classes[ct->name].mro) for (LetStmt *l : allFields(*x)) if (l->name == "self." + fname) return l->isWeak;
		return false;
	}
	bool trackedName(const std::string &fname) {
		for (auto &o : trackedOwners) for (LetStmt *l : allFields(classes[o])) if (l->name == "self." + fname) return true;
		return false;
	}
	std::set<std::string> copyNone; // classes whose __copy__ returns None: a variable bound with the hook is null
	bool mayBeNull(Expr *x);
	std::string guardObj(Expr *x, char kind, const std::string &name, int line, int col);
	struct Guard { bool on = false; std::string name; int line = 0, col = 0; } guard; // set by methodCall for the next bindCall
	int recvBorrow = 0; // set by methodCall for the next bindCall: the receiver is a plain local handle nothing can rebind during the call, so a temporary may borrow it (no refcount traffic)
	// as simpleObj, and an element by a variable or a literal: read twice (once for its const bit, once for the value) it gives the same object
	static bool pureIdx(Expr *x) { return x->type == ExprType::VAR || x->type == ExprType::NUMBER || (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::PLUS || static_cast<BinExpr *>(x)->op == TokenType::MINUS) && static_cast<BinExpr *>(x)->left && static_cast<BinExpr *>(x)->right && pureIdx(static_cast<BinExpr *>(x)->left) && pureIdx(static_cast<BinExpr *>(x)->right)); } // `i`, `n - 1`: read twice, the same
	bool constChain(Expr *x) { return x->type == ExprType::INDEX ? constChain(static_cast<IndexExpr *>(x)->base) && (pureIdx(static_cast<IndexExpr *>(x)->index) || simpleObj(x)) : x->type == ExprType::GET ? constChain(static_cast<GetExpr *>(x)->object) : simpleObj(x); }
	static bool userFn(const Resolved *r) { return r && (r->kind == Resolved::UserFunction || r->kind == Resolved::ImportedFunction); } // a top-level function of this file or of an imported module
	static bool virt(const Resolved *r) { return r && !userFn(r) && r->kind != Resolved::Constructor; } // a call that may run an override (a constructor is named by its class)
	bool simpleObj(Expr *x); // a variable, self or a chain of fields / elements of those: evaluating it has no effect
	Em methodCall(MethodCallExpr *m);
	bool builtinListFn(CallExpr *c, Em &out); // N9: sorted / reversed / enumerate / zip of native lists
	bool strMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out); // N8: str methods as plain C++
	bool setMethodNative(MethodCallExpr *m, const Em &recv, Em &out); // N8
	bool dictMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out); // N8
	bool listMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out); // N8: list methods as plain C++
	bool spawnLam = false; // the lambda being emitted is the body of a `spawn<<..>>`: its captures are copies (a handle is shared)
	std::map<std::string, std::vector<TypeP>> selElems; // select object -> the element type of each case
	bool concCallEmit(CallExpr *c, Em &out);
	// N7: what may cross a task boundary (src/transpiler/strict_emit_conc.cpp)
	bool xferClassOk(const std::string &name);
	bool xferTypeOk(TypeP t, int depth = 0); // a value of this type is copied by ys::xfer / ys::deep in xf mode
	bool xferNew(TypeP t); // a kind that only the transfer layer holds (objects, containers, optionals, tuples, sets): ok to cross
	bool xferNeeded(TypeP t); // the copy has to walk the value (it holds an object or a shared cell); a scalar, a string, a flat list is copied by the plain C++ copy
	std::string xferCode(const std::string &c, TypeP t, bool fresh); // `c` wrapped for the sender side of a transfer
	bool concMethodEmit(MethodCallExpr *m, Em &out);
	bool spawnNamedEmit(CallExpr *in, TypeP styT, const std::string &R, int line, int col, const std::string &L, const std::string &spawnTail, Em &out);
	bool concStaticEmit(MethodCallExpr *m, Em &out);
	bool concGetEmit(GetExpr *g, Em &out);
	bool concLetEmit(LetStmt *l, std::string &out, bool global);
	Em indexExpr(IndexExpr *ix);
	Em stackLit(ListExpr *l);	 // stack_array[T, N] (strict_emit_containers.cpp)
	Em stackRep(BinExpr *b);
	Em containerMethod(MethodCallExpr *m);
	Em nativeCtor(CallExpr *c);
	Em bitsetMethod(MethodCallExpr *m);
	Em orderedMethod(MethodCallExpr *m);
	Em bitsetBinary(TokenType op, const Em &l, const Em &r, TypeP bt, int line, int col);
	bool nativeBinEmit(BinExpr *b, Em &out); // bitset operators (strict_emit_containers.cpp)
	std::string handle(Expr *x, TypeP et);
	bool isPlace(Expr *x);
	std::string vOf(const Em &v, int line, int col);
	Em fromV(const std::string &v, TypeP t, int line, int col);
	static bool libHeldT(Expr *e); // a list or dict that a library object holds (strict_emit_libheld.cpp)
	bool libHeld(Expr *e, std::string &v);
	std::string heldArg(Expr *e, TypeP want); // a value put into such a list or dict, or into a property
	bool libHeldMethod(MethodCallExpr *m, Em &out);
	bool libHeldIn(BinExpr *b, Em &out);
	bool libHeldStore(AssignStmt *a, std::string &out, const std::string &I);
	void checkLibHeld(const std::vector<Stmt *> &body);
	std::string loc(Expr *e) { return std::to_string(e->line) + ", " + std::to_string(e->col); }
	Em libCall(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col);
	bool rxLet(LetStmt *l, std::string &out);
	bool nthLet(LetStmt *l, std::string &out);
	bool onlyIndexLen(LetStmt *l, bool lit, int *idx, int *len);
	bool rxLib(Expr *e, const char *fn, std::vector<Expr *> &args, const Resolved *&rs);
	std::map<std::string, std::string> constStrs;  // `let const NAME = "text"` (a plain literal), by name: a name bound once in the program is that text everywhere
	std::map<std::string, std::string> rxScans;	  // Regex pattern text -> the name of its scanner struct, empty when PCRE2 keeps it
	std::string rxScanFor(Expr *pat);			  // the scanner of a pattern known at compile time (a literal or a global const text), or empty
	Em libLit(Expr *e);
	Em libArg(Expr *a, std::string &refDecls, std::string &refBack);
	Em withRefs(const Em &res, const std::string &refDecls, const std::string &refBack);
	Em libCall0(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col);
	// FFI (docs/ffi.md): `extern` functions are direct calls through function pointers that are resolved when the program starts (src/transpiler/ffi_emit.inc)
	std::set<uint64_t> ffiDeclared;
	void ffiPrepare(const std::vector<Stmt *> &prog);
	void ffiTop(LetStmt *l);
	std::string ffiBind(LetStmt *l, bool local);
	std::string ffiBody(FuncStmt *f);
};

// helpers defined after the class in the original file, used from more than one translation unit
std::string hoistStatic(const std::string &c);
bool constCellList(Expr *e);
bool reassigns(const std::vector<Stmt *> &body, const std::string &name, const std::set<Stmt *> *skip = nullptr);
bool readOnlyBody(const std::vector<Stmt *> &body);
bool isOperatorHook(const std::string &n); // strict_emit_levels.cpp
inline bool isHookName(const std::string &n) { return n.size() > 4 && n.compare(0, 2, "__") == 0 && n.compare(n.size() - 2, 2, "__") == 0 && n != "__construct__"; } // `__destruct__`, `__display__`, ...; `__flood` is a private method
size_t skipLit(const std::string &s, size_t i);
std::string lowerStmtExprs(const std::string &s);
std::string formatCpp(const std::string &s);
std::string pickRtHeaders(const std::string &text); // strict_emit_headers.cpp: the runtime parts and standard headers a program includes
std::string polishCpp(const std::string &s, const std::set<std::string> &callees); // strict_emit_polish.cpp: int64_t, literals without LL
std::string shapeCpp(const std::string &s); // strict_emit_shape.cpp: redundant parentheses, `(void)((x, 0))`, unreachable raise
std::string concNamed(Emitter *, MethodCallExpr *m, const char *name, Expr *&val);
std::string ffiCType(const ffi::Type &t);
bool ffiNative(const ffi::Sig &s, std::string &why);

} // namespace ysemit
