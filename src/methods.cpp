#include "ylang/stable_sort.hpp"
#include "ylang/conc.hpp"
#include "ylang/fixed.hpp"
#include "ylang/vm.hpp"
#include "ylang/diagnostics.hpp"
#include <cstring>
#include "objects.hpp"
#include "types.hpp"
#include "methods_ext.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/str_twins.hpp"

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

// method names per receiver type, for "did you mean" on a typo
// shortcut: copied from the dispatch below; add a name here when a method is added
static bool isCallable(const Value &v) {
	if (v.type == ValueType::INSTANCE) // an object with __call__ is called like a function
		for (auto *c : static_cast<InstanceObject *>(v.ref.get())->klass->mro)
			if (c->methods.count("__call__"))
				return true;
	return v.type == ValueType::FUNCTION || v.type == ValueType::NATIVE_FUNCTION;
}

static bool setErase(ValueSet &elems, const Value &val) {
	auto it = setFind(elems, val);
	if (it == elems.cend())
		return false;
	elems.erase(it);
	return true;
}
// min() / max() of a list or tuple: numbers by value, strings by text; elements that do not compare keep the first one
static Value extremeOf(const std::vector<Value> &elems, bool wantMax) {
	Value best = elems[0];
	for (size_t i = 1; i < elems.size(); i++) {
		const Value &a = wantMax ? best : elems[i], &b = wantMax ? elems[i] : best; // is a < b?
		bool better = false;
		if (a.type == ValueType::INT && b.type == ValueType::INT)
			better = a.iVal < b.iVal;
		else if (a.type == ValueType::FIXED || b.type == ValueType::FIXED || (a.isNumber() && b.isNumber() && (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)))
			better = EvaluateConstBinary(TokenType::LT, a, b).bVal;
		else if (a.type == ValueType::FLOAT || b.type == ValueType::FLOAT)
			better = a.asFloat() < b.asFloat();
		else if (a.type == ValueType::STRING && b.type == ValueType::STRING)
			better = a.asString() < b.asString();
		if (better)
			best = elems[i];
	}
	return best;
}

string removedFileName(const string &name); // stdlib/filestream.cpp
static const std::vector<string> &methodNames(const string &kind) {
	static const std::map<string, std::vector<string>> names = {
		{"string", {"ascii", "capitalize", "chars", "casefold", "center", "count", "endswith", "index", "isalnum", "isalpha", "isdecimal", "islower", "isupper", "ljust", "lower", "lstrip", "rstrip", "rjust", "strip", "split", "upper", "reverse", "reserve", "resize", "append", "sort", "All_Of", "Any_Of", "None_Of", "One_Of", "find", "select", "reject", "partition", "map"}},
		{"range", {"min", "max", "step"}},
		{"list", {"get", "count", "index", "insert", "pop", "remove", "clear", "extend", "sum", "min", "max", "average", "shuffle", "sample", "flatten", "chunk", "rotate", "unique", "join", "fill", "MaxHeapify", "MinHeapify", "MaxHeapPop", "MinHeapPop", "MaxHeapPush", "MinHeapPush", "reverse", "reserve", "resize", "append", "sort", "All_Of", "Any_Of", "None_Of", "One_Of", "find", "select", "reject", "partition", "map"}},
		{"set", {"add", "remove", "discard", "pop", "clear", "union", "intersection", "difference", "symmetric_difference", "issubset", "issuperset", "isdisjoint", "join"}},
		{"tuple", {"count", "index", "join", "sum", "min", "max", "average", "sample"}},
		{"dict", {"get", "get_default", "clear", "update", "pop", "keys", "values", "items"}},
		{"file", {"is_open", "write", "clear", "read", "read_lines", "close"}},
		{"vector", {"dimension", "magnitude", "vector_reversal", "expand", "shrink", "unitVec", "projectOnto", "dot", "cross"}},
	};
	static const std::vector<string> none;
	static std::map<string, std::vector<string>> merged; // old list + the names in methods_ext*.cpp
	auto cached = merged.find(kind);
	if (cached != merged.end())
		return cached->second;
	auto it = names.find(kind);
	std::vector<string> all = it == names.end() ? none : it->second;
	for (auto &n : extMethodNames(kind))
		if (std::find(all.begin(), all.end(), n) == all.end())
			all.push_back(n);
	if (kind == "string")
		for (auto &kv : strTwins()) // the non-mutating twins (include/ylang/str_twins.hpp)
			if (std::find(all.begin(), all.end(), kv.first) == all.end())
				all.push_back(kv.first);
	return merged[kind] = all;
}

// the method names of a built-in type, for the strict signature table's coverage check (--dump-methods)
const std::vector<string> &builtinMethodNames(const string &kind) { return methodNames(kind); }

// is `name` a method of any built-in container (a property read of anything else is an error)
bool isMethodName(const string &name) {
	for (const string kind : {"string", "range", "list", "set", "tuple", "dict", "file", "vector", "int", "bytes"}) {
		auto &n = methodNames(kind);
		if (std::find(n.begin(), n.end(), name) != n.end())
			return true;
	}
	return name == "adress" || name == "base" || name == "__delete__";
}

// the gate of every file method: wait for another task's operation on the file, then a closed file or a missing direction is an error
void fileGate(const Value &file, const string &method, int line, int col) {
	auto *f = static_cast<FileObject *>(file.ref.get());
	concFileWait(f, line, col);
	if (!f->isOpen && method != "is_open" && method != "close") // closing twice is harmless
		throw FileClosedError("Cannot perform operation on closed file", line, col);
	// a handle opened with Direction.READ / WRITE only does what it was opened for
	if (f->isOpen && ((!f->canRead && (method == "read" || method == "read_lines")) || (!f->canWrite && (method == "write" || method == "clear"))))
		throw PermissionError(string("file was not opened for ") + (f->canRead ? "writing" : "reading") + ": " + f->path, line, col)
			.help(f->canRead ? "open it with Direction.WRITE or Direction.READ_WRITE" : "open it with Direction.READ or Direction.READ_WRITE");
}
// read, write, close and is_open of a file, after fileGate, with the arguments already evaluated (write: n is 1 or 2, else args is not read); false for any other method.
// The VM's method call and the native backend's ys::call_method both end here
bool fileOp(const Value &file, const string &method, const Value *args, size_t n, int line, int col, Value &out) {
	auto *f = static_cast<FileObject *>(file.ref.get());
	if (method == "is_open") {
		if (n)
			throw ArgumentError("is_open() takes no arguments", line, col);
		out = Value::Bool(f->isOpen);
		return true;
	}
	if (method == "write") {
		if (n == 0 || n > 2)
			throw ArgumentError("write() expects message and optional replace bool", line, col);
		string msg = valueToString(args[0]);
		bool replace = false;
		if (n == 2) {
			if (args[1].type != ValueType::BOOL)
				throw TypeError("write() replace flag must be a bool", line, col);
			replace = args[1].asBool();
		}
		concFileOp(f, [&] {
			if (replace)
				f->Reset(); // replace means the old contents go, not just the first bytes
			f->stream.clear();
			if (f->append || replace) // APPEND handles always write at the end; replace starts from an empty file
				f->stream.seekp(0, std::ios::end);
			// otherwise at the current position: reads and writes share one file position
			if (!(f->stream << msg))
				throw PermissionError("Failed to write to file", line, col);
			if (!f->buffered)
				f->stream.flush();
		}, line, col, replace || msg.size() >= 16384);
		out = Value::None();
		return true;
	}
	if (method == "read") {
		if (n)
			throw ArgumentError("read() takes no arguments", line, col);
		string text;
		concFileOp(f, [&] {
			f->again();
			size_t got_n = 0;
			try {
				for (size_t want = 8192;; want = got_n) { // the rest of the file, in steps that double
					text.resize(got_n + want);
					const size_t got = (size_t)f->stream.rdbuf()->sgetn(&text[got_n], (std::streamsize)want);
					got_n += got;
					if (got < want) break;
				}
			} catch (const std::ios_base::failure &) {} // a read error of the disk ends the text, as it did for `<< rdbuf()`
			text.resize(got_n);
		}, line, col, true, LLONG_MAX);
		out = Value::String(std::move(text));
		return true;
	}
	if (method == "close") {
		if (f->isOpen) {
			concFileOp(f, [&] { f->stream.close(); }, line, col, f->canWrite);
			f->isOpen = false;
		}
		out = Value::None();
		return true;
	}
	return false;
}

// the calls of a program that writes a file record by record, after fileGate: write_bytes of a bytes or a text, and flush; false: the method table of FileStream has the
// call (also every call that is an error). Only for a caller that has evaluated the arguments (the native backend)
bool fileWriteBytes(const Value &file, const string &method, const Value *args, size_t n, int line, int col, Value &out) {
	auto *f = static_cast<FileObject *>(file.ref.get());
	if (!f->isOpen)
		return false;
	if (method == "flush" && n == 0) {
		f->stream.clear();
		concFileOp(f, [&] { f->stream.flush(); }, line, col, false);
		out = Value::None();
		return true;
	}
	if (method != "write_bytes" || n != 1 || !f->canWrite || (args[0].type != ValueType::BYTES && args[0].type != ValueType::STRING))
		return false;
	const Value d = args[0];
	auto view = [&]() -> std::string_view {
		if (d.type == ValueType::STRING)
			return d.asString();
		return {reinterpret_cast<const char *>(bytesOf(d).data()), bytesOf(d).size()};
	};
	const size_t size = view().size();
	const bool large = size >= 16384;
	const string copy(large && concCanYield() ? view() : std::string_view()); // another task may change the bytes while a helper thread writes them
	f->stream.clear();
	concFileOp(f, [&] {
		if (f->append)
			f->stream.seekp(0, std::ios::end);
		const std::string_view text = copy.empty() ? view() : std::string_view(copy);
		if (!f->stream.write(text.data(), (std::streamsize)text.size()))
			throw PermissionError("Failed to write to file", line, col);
	}, line, col, large);
	out = Value::Int((long long)size);
	return true;
}

Value Interpreter::Resolve_methods(MethodCallExpr *m) {
	auto error = [&](const string &msg, const string &type = "RuntimeError") {
		if (type == "TypeError")
			throw TypeError(msg, m->line, m->col);
		if (type == "ValueError")
			throw ValueError(msg, m->line, m->col);
		if (type == "IndexError")
			throw IndexError(msg, m->line, m->col);
		if (type == "ConstError")
			throw ConstError(msg, m->line, m->col);
		if (type == "KeyError")
			throw KeyError(msg, m->line, m->col);
		if (type == "ArgumentError")
			throw ArgumentError(msg, m->line, m->col);
		if (type == "EmptyContainerError")
			throw EmptyContainerError(msg, m->line, m->col);
		if (type == "AttributeError")
			throw AttributeError(msg, m->line, m->col);
		if (type == "MathError")
			throw MathError(msg, m->line, m->col);
		throw RuntimeError(msg, m->line, m->col);
	};
	// an integer argument: a float, string, bool or None is a TypeError (not silently truncated), a BigInt a ValueError
	auto intArg = [&](size_t i) -> long long {
		Value v = eval(m->args[i]);
		while (v.type == ValueType::REFERENCE && v.get_ptr_safe())
			v = *v.get_ptr_safe();
		if (v.type == ValueType::BIGINT) {
			if (m->method == "get" || m->method == "insert" || m->method == "pop")
				throw IndexError(m->method == "pop" ? "pop index out of bounds" : "Index out of bounds", m->line, m->col);
			throw ValueError(m->method + "() argument is too large", m->line, m->col);
		}
		if (v.type != ValueType::INT)
			throw TypeError(m->method + "() needs an int argument, got " + typeSpecName(v.type), m->line, m->col);
		return v.iVal;
	};
	auto needArgs = [&](size_t lo, size_t hi) { // MissingArgumentError / TooManyArgumentsError for a method that reads args[0..hi)
		string usage = m->method + "() takes " + (lo == hi ? std::to_string(lo) : std::to_string(lo) + " to " + std::to_string(hi)) + " argument" + (hi == 1 ? "" : "s") + ", got " + std::to_string(m->args.size());
		if (m->args.size() < lo)
			throw MissingArgumentError(usage, m->line, m->col);
		if (m->args.size() > hi)
			throw TooManyArgumentsError(usage, m->line, m->col);
	};
	Value *targetPtr = nullptr;
	Value tempVal;
	auto noMethod = [&](const char *kind) {
		LangError e = AttributeError(string(kind) + "() has no method '" + m->method + "'", m->line, m->col + 1); // m->col is the dot
		auto names = methodNames(kind);
		if (targetPtr && targetPtr->type == ValueType::DICT) // a module is a dict: its keys are callable names too
			for (auto &kv : static_cast<DictObject *>(targetPtr->ref.get())->items)
				if (kv.first.type == ValueType::STRING)
					names.push_back(kv.first.asString());
		string guess = closestMatch(m->method, names);
		if (!guess.empty())
			e.help("did you mean '" + guess + "'?");
		throw e;
	};
	bool isConstView = false;
	auto mRes = [this](MethodCallExpr *mc) {
		return this->Resolve_methods(mc);
	};

	auto iRes = [this](std::string lib, std::vector<std::string> sym, std::shared_ptr<Env> targetEnv) {
		this->resolveImport(lib, sym, targetEnv);
	};
	tempVal = eval(m->object);
	targetPtr = &tempVal;
	isConstView = tempVal.isConst;
	Value &target = *targetPtr;
	while (target.type == ValueType::REFERENCE) {
		if (!target.get_ptr_safe())
			throw RuntimeError("Dead-end reference", m->line, m->col);
		target = *(target.get_ptr_safe());
	}
	if (target.type == ValueType::STRING && static_cast<StringObject *>(target.ref.get())->literal) {
		bool wasConst = target.isConst, wasLocked = target.isLocked;
		target = Value::String(static_cast<StringObject *>(target.ref.get())->value);
		target.isConst = wasConst;
		target.isLocked = wasLocked;
	}
	if (target.type == ValueType::STRING) { // D172: `s.uppered()` is `upper` on a copy of s: a new string, s stays as it is
		std::string original = strTwinOriginal(m->method);
		if (!original.empty()) {
			ValueExpr copyOf(Value::String(static_cast<StringObject *>(target.ref.get())->value));
			MethodCallExpr onCopy(&copyOf, original, m->args);
			onCopy.line = m->line;
			onCopy.col = m->col;
			return this->Resolve_methods(&onCopy);
		}
	}
	// a Warning must not abort the method: it is printed and the call carries on
	auto warnAndReturn = [&](const LangError &w) {
		printWarning(w);
		return target; // reserve()/resize() hand back the receiver, like the other mutators
	};
	auto checkConst = [&]() {
		if (target.isConst || isConstView) {
			error(
				"Cannot call mutating method '" + m->method + "' on const object",
				"ConstError");
		}
	};
	{ // methods that read no arguments: an extra one is an error, like copy(5)
		static const std::map<ValueType, std::set<string>> noArgs = {
			{ValueType::LIST, {"clear", "min", "max", "sum", "average", "unique", "flatten", "shuffle"}},
			{ValueType::TUPLE, {"min", "max", "sum", "average"}},
			{ValueType::DICT, {"clear", "keys", "values", "items"}}};
		auto it = noArgs.find(target.type);
		if (it != noArgs.end() && it->second.count(m->method))
			needArgs(0, 0);
		if (target.type == ValueType::STRING && m->method == "chars")
			needArgs(0, 2);
		if (target.type == ValueType::LIST && m->method == "join")
			needArgs(0, 1);
	}
	{
		Value extOut;
		if (extDispatch(*this, m, target, isConstView, extOut))
			return extOut;
	}
	// if (m->method == "swap") {
	// 	if (m->args.size() != 1) error("swap() takes one argument",
	// "ArgumentError"); 	auto* base = &eval(m->args[0]);
	// 	//std::swap(base, target);
	// 	auto* temp = base;
	// 	base = targetPtr;
	// 	targetPtr = temp;
	// 	return Value::None();
	// }
	if (m->method == "__delete__") { // `delete x[i]`: the element or key goes away
		string kind = string(typeName(target.type)) + "()";
		if (target.isConst || isConstView)
			error("Cannot delete from a const " + kind, "ConstError");
		if (m->args.size() != 1)
			error("__delete__() takes one argument", "ArgumentError");
		Value key = eval(m->args[0]);
		if (target.type == ValueType::LIST) {
			auto &elems = static_cast<ListObject *>(target.ref.get())->elements;
			if (key.type != ValueType::INT)
				error("delete needs an integer list index", "TypeError");
			long long idx = key.asInt(), n = (long long)elems.size();
			if (idx < 0)
				idx += n;
			if (idx < 0 || idx >= n)
				error("Cannot delete index " + valueToString(key) + ": the list has " + std::to_string(n) + " elements", "IndexError");
			elems.erase(elems.begin() + idx);
			return Value::None();
		}
		if (target.type == ValueType::DICT) {
			auto *d = static_cast<DictObject *>(target.ref.get());
			if (!d->items.erase(key))
				error("Cannot delete key " + valueToString(key) + ": it is not in the dictionary", "KeyError");
			++d->gen;
			return Value::None();
		}
		error("Cannot delete an element of a " + kind + (target.type == ValueType::TUPLE || target.type == ValueType::RANGE || target.type == ValueType::STRING ? " (it cannot change)" : ""), target.type == ValueType::TUPLE ? "ConstError" : "TypeError");
	}
	if (m->method == "adress") {
		if (!m->args.empty())
			error("adress() takes no arguments", "ArgumentError");
		if (target.ref) {
			return Value::pInt(target.ref.get());
		}
		return Value::pInt(nullptr);
	}
	if (m->method == "base") {
		if (m->args.size() != 1)
			error("base() takes exactly one argument", "ArgumentError");
		const long long base = intArg(0);
		if (base < 2 || base > 36)
			error("base() target must be between 2 and 36", "ValueError");
		if (target.type == ValueType::INT || target.type == ValueType::FLOAT) {
			string res;
			const bool isInt = target.type == ValueType::INT, isNeg = isInt ? target.iVal < 0 : target.fVal < 0;
			const double val = std::fabs(target.asFloat());
			if (!isInt && !(val < 18446744073709551616.0))
				error("base() needs a number below 2**64", "ValueError");
			unsigned long long intPart = isInt ? (isNeg ? 0ULL - (unsigned long long)target.iVal : (unsigned long long)target.iVal) : (unsigned long long)val;
			double fracPart = isInt ? 0 : val - (double)intPart;
			if (intPart == 0)
				res = "0";
			else {
				while (intPart > 0) {
					const int rem = (int)(intPart % (unsigned long long)base);
					res += (char)(rem < 10 ? '0' + rem : 'A' + (rem - 10));
					intPart /= (unsigned long long)base;
				}
			}
			if (isNeg)
				res += '-';
			std::reverse(res.begin(), res.end());
			if (fracPart > 0) {
				res += '.';
				int precision = 8;
				while (fracPart > 0 && precision-- > 0) {
					fracPart *= (double)base;
					int digit = (int)fracPart;
					res += (char)(digit < 10 ? '0' + digit : 'A' + (digit - 10));
					fracPart -= digit;
					if (fracPart < 1e-9)
						break;
				}
			}
			return Value::String(res);
		}
		error("base() requires an int or float", "TypeError");
	}
	// ---------------- REVERSE ---------------
	if (m->method == "reverse") {
		if (m->args.size() > 2)
			error("reverse() accepts 2 optional arguments (modify_original:bool(true), custom_lambda = None)", "ArgumentError");
		bool modifyOriginal = true;
		if (!m->args.empty()) {
			Value b = eval(m->args[0]);
			if (b.type != ValueType::BOOL)
				error("reverse() needs a bool for 'modify_original', got " + string(typeName(b.type)) + "()", "TypeError");
			modifyOriginal = b.asBool();
		}
		Value customLambda = Value::None();
		if (m->args.size() == 2) {
			customLambda = eval(m->args[1]);
			if (!isCallable(customLambda) && customLambda.type != ValueType::NONE) {
				error("reverse() second argument must be a function/lambda or None", "TypeError");
			}
		}
		if (modifyOriginal) {
			checkConst();
		}
		auto applyLambda = [&](Value &elem) { elem = callFunction(customLambda, &elem, 1, m->line, m->col); };
		if (target.type == ValueType::STRING) {
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string s = strObj->value;
			std::reverse(s.begin(), s.end());
			if (isCallable(customLambda)) {
				string mappedStr;
				for (char c : s) {
					Value charVal = Value::String(string(1, c));
					applyLambda(charVal);
					mappedStr += charVal.asString();
				}
				s = mappedStr;
			}
			if (modifyOriginal) {
				strObj->value = s;
				return target;
			}
			return Value::String(s);
		}
		if (target.type == ValueType::LIST) {
			auto *listObj = static_cast<ListObject *>(target.ref.get());
			vector<Value> elems = listObj->elements;
			std::reverse(elems.begin(), elems.end());
			if (isCallable(customLambda)) {
				for (auto &elem : elems) {
					applyLambda(elem);
					if (modifyOriginal)
						checkElementWrite(target, elem, m->line, m->col);
				}
			}
			if (modifyOriginal) {
				listObj->elements = std::move(elems);
				return target;
			}
			return Value::List(elems);
		}
		if (target.type == ValueType::RANGE) {
			if (isCallable(customLambda)) {
				error("Cannot apply a lambda to a reversed Range directly. Cast to a list first.", "TypeError");
			}
			auto *rang = static_cast<RangeObject *>(target.ref.get());
			double newStart = rang->end;
			double newEnd = rang->start;
			bool newStartInc = rang->endInclusive;
			bool newEndInc = rang->startInclusive;
			double newStep = -rang->step;
			if (modifyOriginal) {
				rang->start = newStart;
				rang->end = newEnd;
				rang->startInclusive = newStartInc;
				rang->endInclusive = newEndInc;
				rang->step = newStep;
				return target;
			} else {
				auto newRange = std::make_shared<RangeObject>(*rang);
				newRange->start = newStart;
				newRange->end = newEnd;
				newRange->step = newStep;
				newRange->startInclusive = newStartInc;
				newRange->endInclusive = newEndInc;
				return Value::Range(newRange->start, newRange->end, newRange->step, newRange->startInclusive, newRange->endInclusive, newRange->isFloat);
			}
		}
		error("reverse() not supported on this type", "TypeError");
	}
	//----------------- RESERVE ---------------
	if (m->method == "reserve") {
		checkConst();
		if (m->args.size() != 1)
			error("reserve() takes exactly one argument (size)", "ArgumentError");
		Value v = Value::Int(intArg(0));
		if (v.iVal < 0)
			error("reserve() size cannot be negative", "ValueError");
		if (v.iVal > 500000000)
			throw MemoryError("reserve() size too large", m->line, m->col);
		switch (target.type) {
		case ValueType::LIST: {
			auto *val = static_cast<ListObject *>(target.ref.get());
			if (v.asInt() <= (long long)val->elements.capacity())
				return warnAndReturn(RuntimeWarning("reserve() has no effect: the container already has at least the requested capacity", m->line, m->col));
			val->elements.reserve(v.asInt());
			break;
		}
		case ValueType::SET: {
			auto *val = static_cast<SetObject *>(target.ref.get());
			if (v.asInt() <= static_cast<long>((double)val->elements.bucket_count() * (double)val->elements.max_load_factor()))
				return warnAndReturn(RuntimeWarning("calling reserve() on a map that already has sufficient bucket capacity is redundant", m->line, m->col));
			val->elements.reserve(v.asInt());
			break;
		}
		case ValueType::STRING: {
			auto *val = static_cast<StringObject *>(target.ref.get());
			if (v.asInt() <= (long long)val->value.capacity())
				return warnAndReturn(RuntimeWarning("reserve() has no effect: the container already has at least the requested capacity", m->line, m->col));
			val->value.reserve(v.asInt());
			break;
		}
		case ValueType::DICT: {
			auto *val = static_cast<DictObject *>(target.ref.get());
			if (v.asInt() <= static_cast<long>((double)val->items.bucket_count() * (double)val->items.max_load_factor()))
				return warnAndReturn(RuntimeWarning("calling reserve() on a map that already has sufficient bucket capacity is redundant", m->line, m->col));
			val->items.reserve(v.asInt());
			break;
		}
		default:
			error("reserve() can only be used on Lists, Sets, Dictionaries and Strings", "TypeError");
			break;
		}
		return target;
	}
	//----------------- RESIZE ----------------
	if (m->method == "resize") {
		checkConst();
		if (m->args.size() != 1)
			error("resize() takes exactly one argument (size)", "ArgumentError");
		Value v = eval(m->args[0]);
		switch (target.type) {
		case ValueType::LIST: {
			auto *val = static_cast<ListObject *>(target.ref.get());
			if (v.asInt() < 0)
				error("resize() size cannot be negative", "ValueError");
			if (v.asInt() > 50000000)
				throw MemoryError("List resize too large", m->line, m->col);
			bool shrinks = v.asInt() < (long long)val->elements.size();
			if (v.asInt() > (long long)val->elements.size()) {
				try {
					checkElementWrite(target, Value(), m->line, m->col); // new slots hold NoType
				} catch (LangError &) {
					error("resize() cannot grow a typed list: the new slots would hold NoType, which " + val->elemSpec->str() + " does not allow", "TypeError");
				}
			}
			val->elements.resize(v.asInt());
			if (shrinks) // warn after the work: a caught Warning must not undo the shrink
				return warnAndReturn(DeprecationWarning("Using a value smaller than the length of the container might cause loss of data...", m->line, m->col));
			break;
		}
		case ValueType::STRING: {
			auto *val = static_cast<StringObject *>(target.ref.get());
			if (v.asInt() < 0)
				error("resize() size cannot be negative", "ValueError");
			if (v.asInt() > 500000000)
				throw MemoryError("String resize too large", m->line, m->col);
			bool shrinks = v.asInt() < (long long)val->value.size();
			val->value.resize(v.asInt(), ' '); // growing pads with spaces, not NUL bytes
			if (shrinks)
				return warnAndReturn(DeprecationWarning("Using a value smaller than the length of the container might cause loss of data...", m->line, m->col));
			break;
		}
		default: {
			error("resize() can only be used on Lists and Strings", "TypeError");
			break;
		}
		}
		return target;
	}
	// ---------------- APPEND ----------------
	if (m->method == "append") {
		checkConst();
		if (m->args.size() != 1)
			error("append() takes exactly one argument", "ArgumentError");
		Value v = eval(m->args[0]);
		if (target.type == ValueType::LIST) {
			auto *list = static_cast<ListObject *>(target.ref.get());
			bindCopyHook(v, m->line, m->col); // append stores a bound copy: __copy__ runs (ruling 3, 2026-12-14)
			checkElementWrite(target, v, m->line, m->col);
			ownStored(v);
			list->elements.push_back(v);
			return target;
		}
		if (target.type == ValueType::STRING) {
			auto *str = static_cast<StringObject *>(target.ref.get());
			str->value += valueToString(v);
			return target;
		}
		error("append() not supported on this type", "TypeError");
	}
	// ---------------- SORT ----------------
	if (m->method == "sort") {
		if (m->args.size() > 3)
			error("sort() accepts up to 3 arguments (reverse_sort:bool(false), modify_original:bool(true), custom_lambda = None)", "ArgumentError");
		bool reverseSort = false;
		if (!m->args.empty()) {
			Value rv = eval(m->args[0]);
			if (rv.type != ValueType::BOOL)
				error("sort() needs a bool for 'reverse_sort', got " + nativeTypeName(rv), "TypeError");
			reverseSort = rv.asBool();
		}
		bool modifyOriginal = true;
		if (m->args.size() >= 2) {
			Value mv = eval(m->args[1]);
			if (mv.type != ValueType::BOOL)
				error("sort() needs a bool for 'modify_original', got " + nativeTypeName(mv), "TypeError");
			modifyOriginal = mv.asBool();
		}
		Value customLambda = Value::None();
		if (m->args.size() == 3) {
			customLambda = eval(m->args[2]);
			if (!isCallable(customLambda) && customLambda.type != ValueType::NONE)
				error("sort() third argument must be a function/lambda or None", "TypeError");
		}
		if (modifyOriginal) {
			checkConst();
		}
		if (target.type == ValueType::STRING) {
			auto *str = static_cast<StringObject *>(target.ref.get());
			string s = str->value;
			if (s.size() > 1) {
				std::sort(s.begin(), s.end());
				if (reverseSort)
					std::reverse(s.begin(), s.end());
			}
			if (modifyOriginal) {
				str->value = s;
				return target;
			}
			return Value::String(s);
		}
		if (target.type == ValueType::LIST) {
			auto *listObj = static_cast<ListObject *>(target.ref.get());
			vector<Value> elems = listObj->elements;
			if (elems.size() > 1) {
				auto less = [&](const Value &a, const Value &b) {
					if (!isCallable(customLambda))
						return lessValue(a, b, this->env, mRes, iRes);
					const Value args[] = {a, b};
					return callFunction(customLambda, args, 2, m->line, m->col).isTruthy();
				};
				if (reverseSort) // descending and stable: equal elements keep their order
					stableSort(elems, [&](const Value &a, const Value &b) { return less(b, a); });
				else
					stableSort(elems, less);
			}
			if (modifyOriginal) {
				listObj->elements = std::move(elems);
				return target;
			}
			return Value::List(elems);
		}
		error("sort() only works on mutable types", "TypeError");
	}
	// ---------------- FUNCTIONAL METHODS ----------------
	if (m->method == "All_Of" || m->method == "Any_Of" || m->method == "None_Of" || m->method == "One_Of" || m->method == "find" || m->method == "select" || m->method == "reject" || m->method == "partition" || m->method == "map") {
		if (m->args.size() != 1)
			error(
				m->method + "() expects exactly one argument (a lambda function)",
				"ArgumentError");
		Value lambda = eval(m->args[0]);
		if (!isCallable(lambda))
			error(m->method + "() argument must be a function or lambda",
				"TypeError");
		vector<Value> elements;
		if (target.type == ValueType::LIST)
			elements = static_cast<ListObject *>(target.ref.get())->elements;
		else if (target.type == ValueType::SET) {
			auto *s = static_cast<SetObject *>(target.ref.get());
			elements.assign(s->elements.begin(), s->elements.end());
		} else if (target.type == ValueType::TUPLE)
			elements = static_cast<TupleObject *>(target.ref.get())->elements;
		else if (target.type == ValueType::VECTOR) {
			for (const auto &d : static_cast<VectorObject *>(target.ref.get())->elements)
				elements.push_back(d);
		} else if (target.type == ValueType::DICT) {
			auto *d = static_cast<DictObject *>(target.ref.get());
			for (auto &pair : d->items)
				elements.push_back(dictKeyOut(pair.first)); // Iterate keys
		} else if (target.type == ValueType::STRING) {
			string &s = static_cast<StringObject *>(target.ref.get())->value;
			for (char c : s)
				elements.push_back(Value::String(string(1, c)));
		} else
			error("Method '" + m->method + "' requires a container (List, Set, Tuple, Vector, Dict, or " + "String)", "TypeError");
		vector<Value> resultsTrue;
		vector<Value> resultsFalse;
		vector<Value> resultsMap;
		int matchCount = 0;
		for (const auto &elem : elements) {
			Value arg = elem;
			if (arg.type == ValueType::INSTANCE && target.type != ValueType::TUPLE && (target.isConst || target.frozen || isConstView))
				arg.frozen = true; // an object of a const collection stays const in the callback, as in a `for` loop (ruling of 30 Dec 2026)
			Value ret = callFunction(lambda, &arg, 1, m->line, m->col);
			bool matches = ret.isTruthy();
			if (m->method == "All_Of") {
				if (!matches)
					return Value::Bool(false);
			} else if (m->method == "Any_Of") {
				if (matches)
					return Value::Bool(true);
			} else if (m->method == "None_Of") {
				if (matches)
					return Value::Bool(false);
			} else if (m->method == "One_Of") {
				if (matches) {
					matchCount++;
					if (matchCount > 1)
						return Value::Bool(false);
				}
			} else if (m->method == "find") {
				if (matches)
					return elem;
			} else if (m->method == "select") {
				if (matches)
					resultsTrue.push_back(elem);
			} else if (m->method == "reject") {
				if (!matches)
					resultsTrue.push_back(elem);
			} else if (m->method == "partition") {
				if (matches)
					resultsTrue.push_back(elem);
				else
					resultsFalse.push_back(elem);
			} else if (m->method == "map") {
				resultsMap.push_back(ret);
			}
		}
		if (m->method == "All_Of")
			return Value::Bool(true);
		if (m->method == "Any_Of")
			return Value::Bool(false);
		if (m->method == "None_Of")
			return Value::Bool(true);
		if (m->method == "One_Of")
			return Value::Bool(matchCount == 1);
		if (m->method == "find")
			return Value::None();
		auto reconstruct = [&](const vector<Value> &src) -> Value {
			if (target.type == ValueType::DICT) {
				ValueMap kept;
				auto *srcDict = static_cast<DictObject *>(target.ref.get());
				for (auto &k : src)
					kept[k] = srcDict->items.at(k);
				return Value::Dict(kept);
			}
			if (target.type == ValueType::LIST)
				return Value::List(src);
			if (target.type == ValueType::TUPLE)
				return Value::Tuple(src);
			if (target.type == ValueType::SET)
				return Value::Set([&src]() -> ValueSet {
					ValueSet s;
					for (auto &v : src)
						s.insert(v);
					return s;
				}());
			if (target.type == ValueType::VECTOR) {
				vector<Value> nums;
				bool allNums = true;
				for (auto &v : src) {
					if (!v.isNumber()) {
						allNums = false;
						break;
					}
					nums.push_back(v);
				}
				if (allNums)
					return Value::Vector(nums);
				return Value::List(src);
			}
			if (target.type == ValueType::STRING) {
				string s;
				bool allStr = true;
				if (src.empty() && m->method == "map" && lambda.type == ValueType::FUNCTION) { // no element to look at: the declared result decides (`-> int` gives a list)
					auto *fo = static_cast<FunctionObject *>(lambda.ref.get());
					allStr = !fo->returnSpec && (fo->returnType == ValueType::STRING || fo->returnType == ValueType::NOTYPE);
				}
				for (auto &v : src) {
					if (v.type != ValueType::STRING) {
						allStr = false;
						break;
					}
					s += v.asString();
				}
				if (allStr)
					return Value::String(s);
				return Value::List(src);
			}
			return Value::List(src);
		};
		if (m->method == "select" || m->method == "reject")
			return reconstruct(resultsTrue);
		if (m->method == "partition")
			return Value::List(
				{reconstruct(resultsTrue), reconstruct(resultsFalse)});
		if (m->method == "map") {
			if (target.type == ValueType::DICT)
				return Value::List(resultsMap);
			return reconstruct(resultsMap);
		}
	}
	// ------- STRING TRANSFORMATIONS -------
	if (target.type == ValueType::STRING) {
		if (m->method == "ascii") {
			if (!m->args.empty())
				error("ascii() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			if (str->value.empty())
				return target;
			if (str->value.size() != 1)
				error("string size cannot exceed 1", "ArgumentError");
			return Value::Int(static_cast<int>(str->value[0]));
		}
		if (m->method == "capitalize") {
			if (m->args.size() > 1)
				error("capitalize() accepts at most 1 argument (modify_original:bool(true))", "ArgumentError");
			bool modifyOriginal = true;
			if (m->args.size() == 1) {
				modifyOriginal = eval(m->args[0]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = capitalize(strObj->value);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "chars") {
			auto *str = static_cast<StringObject *>(target.ref.get());
			long long start = 0;
			long long end = LLONG_MAX;
			if (!m->args.empty())
				start = intArg(0);
			if (m->args.size() >= 2)
				end = intArg(1);
			std::vector<std::string> parts = chars(str->value, start, end);
			std::vector<Value> valList;
			valList.reserve(parts.size());
			for (const auto &p : parts)
				valList.push_back(Value::String(p));
			return Value::List(valList);
		}
		if (m->method == "casefold") {
			if (m->args.size() > 1)
				error("casefold() accepts at most 1 argument (modify_original:bool(true))", "ArgumentError");
			bool modifyOriginal = true;
			if (m->args.size() == 1) {
				modifyOriginal = eval(m->args[0]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = casefold(strObj->value);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "center") {
			if (m->args.empty() || m->args.size() > 3)
				error("center() needs 1 to 3 arguments (width, fillchar:string(' '), modify_original:bool(true))", "ArgumentError");
			const long long asked = intArg(0);
			int width = (int)std::clamp(asked, 0LL, 500000001LL); // a negative width pads nothing
			if (width > 500000000)
				throw MemoryError(m->method + "() width too large", m->line, m->col);
			bool useFillChar = false;
			char fillChar = ' ';
			bool modifyOriginal = true;
			if (m->args.size() >= 2) {
				Value arg1 = eval(m->args[1]);
				if (arg1.type == ValueType::BOOL) {
					modifyOriginal = arg1.asBool();
				} else {
					string a = arg1.asString();
					if (a.empty() || a.size() > 1)
						error("padding can only be one character", "ValueError");
					fillChar = a[0];
					useFillChar = true;
				}
			}
			if (m->args.size() == 3) {
				modifyOriginal = eval(m->args[2]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result;
			if (useFillChar) {
				result = center(strObj->value, width, fillChar);
			} else {
				result = center(strObj->value, width);
			}
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "count") {
			if (m->args.empty() || m->args.size() > 3)
				error("count() needs 1 to 3 arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			switch (m->args.size()) {
			case 1:
				return Value::Int(
					::count(str->value, eval(m->args[0]).asString()));
			case 2:
				if (intArg(1) < 0)
					error("starting position cannot be negative", "ValueError");
				return Value::Int(::count(str->value,
					eval(m->args[0]).asString(),
					intArg(1)));
			case 3:
				if (intArg(1) < 0)
					error("starting position cannot be negative", "ValueError");
				return Value::Int(
					::count(str->value, eval(m->args[0]).asString(),
						intArg(1), intArg(2)));
			default: break;
			}
		}
		if (m->method == "endswith") {
			if (m->args.empty() || m->args.size() > 1)
				error("endswith() needs one argument", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(endswith(str->value, eval(m->args[0]).asString()));
		}
		if (m->method == "index") {
			if (m->args.empty() || m->args.size() > 1)
				error("index() needs one argument", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			int found = index(str->value, eval(m->args[0]).asString());
			if (found < 0)
				error("substring not found", "ValueError");
			return Value::Int(found);
		}
		if (m->method == "isalnum") {
			if (!m->args.empty())
				error("isalnum() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(isalnum_str(str->value));
		}
		if (m->method == "isalpha") {
			if (!m->args.empty())
				error("isalpha() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(isalpha_str(str->value));
		}
		if (m->method == "isdecimal") {
			if (!m->args.empty())
				error("isdecimal() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(isdecimal_str(str->value));
		}
		if (m->method == "islower") {
			if (!m->args.empty())
				error("islower() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(islower_str(str->value));
		}
		if (m->method == "isupper") {
			if (!m->args.empty())
				error("isupper() does not accept arguments", "ArgumentError");
			auto *str = static_cast<StringObject *>(target.ref.get());
			return Value::Bool(isupper_str(str->value));
		}
		if (m->method == "ljust") {
			if (m->args.empty() || m->args.size() > 3)
				error("ljust() needs 1 to 3 arguments (width, fillchar, modify_original)", "ArgumentError");
			const long long asked = intArg(0);
			int width = (int)std::clamp(asked, 0LL, 500000001LL); // a negative width pads nothing
			if (width > 500000000)
				throw MemoryError(m->method + "() width too large", m->line, m->col);
			bool useFillChar = false;
			char fillChar = ' ';
			bool modifyOriginal = true;
			if (m->args.size() >= 2) {
				Value arg1 = eval(m->args[1]);
				if (arg1.type == ValueType::BOOL) {
					modifyOriginal = arg1.asBool();
				} else {
					string p = arg1.asString();
					if (p.size() != 1)
						error("padding can only be one character", "ValueError");
					fillChar = p[0];
					useFillChar = true;
				}
			}
			if (m->args.size() == 3) {
				modifyOriginal = eval(m->args[2]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result;
			if (useFillChar) {
				result = ljust(strObj->value, width, fillChar);
			} else {
				result = ljust(strObj->value, width);
			}
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "lower") {
			if (m->args.size() > 1)
				error("lower() accepts at most 1 argument (modify_original:bool)", "ArgumentError");
			bool modifyOriginal = true;
			if (m->args.size() == 1) {
				modifyOriginal = eval(m->args[0]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = lower(strObj->value);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "lstrip") {
			if (m->args.size() > 2)
				error("lstrip() takes at most 2 arguments (chars, modify_original)", "ArgumentError");
			string chars = " \t\n\r\v\f";
			bool modifyOriginal = true;
			if (!m->args.empty()) {
				Value arg0 = eval(m->args[0]);
				if (arg0.type == ValueType::BOOL) {
					modifyOriginal = arg0.asBool();
				} else {
					chars = arg0.asString();
				}
			}
			if (m->args.size() == 2) {
				modifyOriginal = eval(m->args[1]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = lstrip(strObj->value, chars);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "rstrip") {
			if (m->args.size() > 2)
				error("rstrip() takes at most 2 arguments (chars, modify_original)", "ArgumentError");
			string chars = " \t\n\r\v\f";
			bool modifyOriginal = true;
			if (!m->args.empty()) {
				Value arg0 = eval(m->args[0]);
				if (arg0.type == ValueType::BOOL) {
					modifyOriginal = arg0.asBool();
				} else {
					chars = arg0.asString();
				}
			}
			if (m->args.size() == 2) {
				modifyOriginal = eval(m->args[1]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = rstrip(strObj->value, chars);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "rjust") {
			if (m->args.empty() || m->args.size() > 3)
				error("rjust() needs 1 to 3 arguments (width, fillchar, modify_original)", "ArgumentError");
			const long long asked = intArg(0);
			int width = (int)std::clamp(asked, 0LL, 500000001LL); // a negative width pads nothing
			if (width > 500000000)
				throw MemoryError(m->method + "() width too large", m->line, m->col);
			bool useFillChar = false;
			char fillChar = ' ';
			bool modifyOriginal = true;
			if (m->args.size() >= 2) {
				Value arg1 = eval(m->args[1]);
				if (arg1.type == ValueType::BOOL) {
					modifyOriginal = arg1.asBool();
				} else {
					string p = arg1.asString();
					if (p.size() != 1)
						error("padding can only be one character", "ValueError");
					fillChar = p[0];
					useFillChar = true;
				}
			}
			if (m->args.size() == 3) {
				modifyOriginal = eval(m->args[2]).asBool();
			}
			if (modifyOriginal) {
				checkConst(); // Added this since it was missing in your original code!
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result;
			if (useFillChar) {
				result = rjust(strObj->value, width, fillChar);
			} else {
				result = rjust(strObj->value, width, ' ');
			}
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "strip") {
			if (m->args.size() > 2)
				error("strip() takes at most 2 arguments (chars, modify_original)", "ArgumentError");
			string chars = " \t\n\r\v\f";
			bool modifyOriginal = true;
			if (!m->args.empty()) {
				Value arg0 = eval(m->args[0]);
				if (arg0.type == ValueType::BOOL) {
					modifyOriginal = arg0.asBool();
				} else {
					chars = arg0.asString();
				}
			}
			if (m->args.size() == 2) {
				modifyOriginal = eval(m->args[1]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = strip(strObj->value, chars);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		if (m->method == "split") {
			string delimiter = " ";
			if (m->args.empty()) {
				vector<Value> words;
				std::istringstream in(target.asString());
				for (string w; in >> w;)
					words.push_back(Value::String(w));
				return Value::List(words);
			}
			if (!m->args.empty()) {
				if (m->args.size() > 1)
					error("split() expects at most 1 argument", "ArgumentError");
				Value delimVal = eval(m->args[0]);
				if (delimVal.type != ValueType::STRING)
					error("split() delimiter must be a string", "TypeError");
				delimiter = delimVal.asString();
			}
			vector<string> parts = delimiter.empty() ? chars(target.asString()) : split(target.asString(), delimiter);
			vector<Value> resultList;
			resultList.reserve(parts.size());
			for (const auto &part : parts)
				resultList.push_back(Value::String(part));
			return Value::List(resultList);
		}
		if (m->method == "upper") {
			if (m->args.size() > 1)
				error("upper() accepts at most 1 argument (modify_original:bool)", "ArgumentError");
			bool modifyOriginal = true;
			if (m->args.size() == 1) {
				modifyOriginal = eval(m->args[0]).asBool();
			}
			if (modifyOriginal) {
				checkConst();
			}
			auto *strObj = static_cast<StringObject *>(target.ref.get());
			string result = upper(strObj->value);
			if (modifyOriginal) {
				strObj->value = result;
				return target;
			}
			return Value::String(result);
		}
		noMethod("string");
	}
	// ---------- RANGE METHODS ----------
	if (target.type == ValueType::RANGE) {
		if (m->method == "min") {
			if (!m->args.empty())
				error("min() does not accept arguments", "ArgumentError");
			auto *rang = static_cast<RangeObject *>(target.ref.get());
			if (!rang->isValid || rangeLength(rang) == 0)
				error("min() arg is an empty range", "ValueError");
			double first = rang->startInclusive ? rang->start : rang->start + rang->step;
			double last = first + (double)(rangeLength(rang) - 1) * rang->step;
			double lo = std::min(first, last);
			return rang->isFloat ? Value::Float(lo) : Value::Int((long long)lo);
		}
		if (m->method == "max") {
			if (!m->args.empty())
				error("max() does not accept arguments", "ArgumentError");
			auto *rang = static_cast<RangeObject *>(target.ref.get());
			if (!rang->isValid || rangeLength(rang) == 0)
				error("max() arg is an empty range", "ValueError");
			double first = rang->startInclusive ? rang->start : rang->start + rang->step;
			double last = first + (double)(rangeLength(rang) - 1) * rang->step;
			double hi = std::max(first, last);
			return rang->isFloat ? Value::Float(hi) : Value::Int((long long)hi);
		}
		if (m->method == "step") {
			if (!m->args.empty())
				error("step() does not accept arguments", "ArgumentError");
			auto *rang = static_cast<RangeObject *>(target.ref.get());
			if (!rang->isValid)
				error("step() arg is an empty range", "ValueError");
			return rang->isFloat ? Value::Float(rang->step) : Value::Int((long long)rang->step);
		}
		noMethod("range");
	}
	// ---------------- LIST METHODS ----------------
	if (target.type == ValueType::LIST) {
		auto *listObj = static_cast<ListObject *>(target.ref.get());
		auto &elems = listObj->elements;
		if (m->method == "get") {
			if (m->args.size() != 1 && m->args.size() != 2)
				error(
					"list.get() takes one mandatory argument index, and an "
					"optional "
					"argument default_return",
					"ArgumentError");
			auto idx = intArg(0);
			if (idx < 0 && elems.size() > elems.size() + idx)
				return elems[idx + elems.size()];
			else if (idx >= 0 and (long long)elems.size() > idx)
				return elems[idx];
			if (m->args.size() == 2)
				return eval(m->args[1]);
			else
				return Value::None();
		}
		if (m->method == "count") {
			if (m->args.size() != 1)
				error("list.count() takes exactly one argument", "ArgumentError");
			Value needle = eval(m->args[0]);
			long long c = 0;
			for (const auto &el : elems) {
				if (el.strictEquals(needle))
					c++;
			}
			return Value::Int(c);
		}
		if (m->method == "index") {
			if (m->args.size() != 1)
				error("list.index() takes exactly one argument", "ArgumentError");
			Value needle = eval(m->args[0]);
			for (size_t i = 0; i < elems.size(); i++) {
				if (elems[i].strictEquals(needle))
					return Value::Int((long long)i);
			}
			return Value::Int(-1);
		}
		if (m->method == "insert") {
			checkConst();
			if (m->args.size() != 2)
				error("insert() takes exactly two arguments (index, value)",
					"ArgumentError");
			long long idx = intArg(0);
			Value val = eval(m->args[1]);
			bindCopyHook(val, m->line, m->col); // ruling 3
			if (idx < 0)
				idx += (long long)elems.size();
			if (idx < 0 || idx > (long long)elems.size())
				error("Index out of bounds", "IndexError");
			checkElementWrite(target, val, m->line, m->col);
			ownStored(val);
			elems.insert(elems.begin() + idx, val);
			return target;
		}
		if (m->method == "pop") {
			checkConst();
			if (m->args.size() > 1)
				error("pop() takes at most one argument", "ArgumentError");
			if (elems.empty())
				error("pop from empty list", "EmptyContainerError");
			long long idx = (long long)elems.size() - 1;
			if (!m->args.empty())
				idx = intArg(0);
			if (idx < 0)
				idx += (long long)elems.size();
			if (idx < 0 || idx >= (long long)elems.size())
				error("pop index out of bounds", "IndexError");
			Value val = elems[idx];
			elems.erase(elems.begin() + idx);
			return val;
		}
		if (m->method == "remove") {
			checkConst();
			if (m->args.size() != 1)
				error("remove() takes exactly one argument", "ArgumentError");
			Value val = eval(m->args[0]);
			for (auto it = elems.begin(); it != elems.end(); ++it) {
				if (it->strictEquals(val)) {
					elems.erase(it);
					return target;
				}
			}
			error("list.remove(x): x not in list", "ValueError");
		}
		if (m->method == "clear") {
			checkConst();
			std::vector<Value> gone;
			gone.swap(elems); // the list is empty when a destructor runs, and keeps what one appends
			for (auto &g : gone) g = Value(); // front to back on every platform: libc++'s clear() destroys back to front
			gone.clear();
			if (elems.empty()) gone.swap(elems); // the storage is used again
			return target;
		}
		if (m->method == "extend") {
			checkConst();
			if (m->args.size() != 1)
				error("extend() takes exactly one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			size_t before = elems.size();
			unsigned gen0 = elems.gen;
			struct Undo { // a rejected element leaves the list as it was
				vector<Value> &e;
				size_t n;
				bool done = false;
				~Undo() { if (!done) e.resize(n); }
			} undo{elems, before};
			if (other.type == ValueType::LIST) {
				auto *o = static_cast<ListObject *>(other.ref.get());
				if ((const void *)&o->elements == (const void *)&elems) { // `l.extend(l)`: inserting a range of the vector into itself is undefined (it crashed for strings)
					auto snap = o->elements;
					elems.insert(elems.end(), snap.begin(), snap.end());
				} else
					elems.insert(elems.end(), o->elements.begin(), o->elements.end());
			} else if (other.type == ValueType::SET) {
				auto *o = static_cast<SetObject *>(other.ref.get());
				elems.insert(elems.end(), o->elements.begin(), o->elements.end());
			} else if (other.type == ValueType::TUPLE) {
				auto *o = static_cast<TupleObject *>(other.ref.get());
				elems.insert(elems.end(), o->elements.begin(), o->elements.end());
			} else if (other.type == ValueType::VECTOR) {
				auto *o = static_cast<VectorObject *>(other.ref.get());
				elems.insert(elems.end(), o->elements.begin(), o->elements.end());
			} else if (other.type == ValueType::RANGE) {
				auto *r = static_cast<RangeObject *>(other.ref.get());
				long long rk = 0; // ruling 10: start + step * k
				double current = rangeNth(r, 0);
				while (true) {
					bool cond = (r->step > 0) ? (r->endInclusive ? current <= r->end : current < r->end) : (r->endInclusive ? current >= r->end : current > r->end);
					if (!cond)
						break;
					elems.push_back(r->isFloat ? Value::Float(current) : Value::Int((long long)current));
					current = rangeNth(r, ++rk);
				}
			} else
				error("extend() requires an iterable (list, tuple, set, vector, or range)", "TypeError");
			for (size_t k = before; k < elems.size(); k++) {
				if (elems[k].type == ValueType::INSTANCE)
					bindCopyHook(elems[k], m->line, m->col); // each stored element is a bound copy (ruling 3); the source container still holds the original
				checkElementWrite(target, elems[k], m->line, m->col);
				ownStored(elems[k]);
			}
			undo.done = true;
			elems.gen = gen0; // like append: nothing moved, element references stay alive
			return target;
		}
		if (m->method == "sum") {
			if (elems.empty())
				return seqStart(target, 0); // N9: a list typed list[float] sums to a float even when empty (the checker says float)
			Value total = Value::Int(0); // exact: int overflow becomes a BigInt, a float makes the result a float
			total.fw = 0x40; // FW_LITERAL: the seed adopts the first fixed-width element silently
			for (const auto &el : elems) {
				if (el.type != ValueType::INT && el.type != ValueType::FLOAT && el.type != ValueType::BIGINT && el.type != ValueType::FIXED)
					error("sum() requires numeric values", "TypeError");
				total = EvaluateConstBinary(TokenType::PLUS, total, el);
			}
			return total;
		}
		if (m->method == "min") {
			if (elems.empty())
				error("min() on empty list", "ValueError");
			return extremeOf(elems, false);
		}
		if (m->method == "max") {
			if (elems.empty())
				error("max() on empty list", "ValueError");
			return extremeOf(elems, true);
		}
		if (m->method == "average") {
			if (elems.empty())
				return Value::Float(0);
			Value total = Value::Int(0);
			for (const auto &el : elems) {
				if (el.type != ValueType::INT && el.type != ValueType::FLOAT && el.type != ValueType::BIGINT && el.type != ValueType::FIXED)
					error("average() requires numeric values", "TypeError");
				total = EvaluateConstBinary(TokenType::PLUS, total, el.type == ValueType::FIXED ? fixedToPlain(el) : el);
			}
			if (!elems.empty() && elems[0].type == ValueType::FIXED)
				return Value::FixedFloat(FW_F64, total.asFloat() / (double)elems.size());
			return Value::Float(total.asFloat() / (double)elems.size());
		}
		if (m->method == "shuffle") {
			checkConst();
			if (elems.empty())
				return target;
			std::mt19937 &gen = taskCtx().rng();
			std::shuffle(elems.begin(), elems.end(), gen);
			elems.gen++; // elements changed places: references to positions are dead, as after sort()
			return target;
		}
		if (m->method == "sample") {
			needArgs(1, 1);
			long long k = intArg(0);
			if (k < 0)
				error("Sample size cannot be negative", "ValueError");
			if (k > (long long)elems.size())
				error("Sample larger than population", "ValueError");
			std::mt19937 &gen = taskCtx().rng();
			vector<Value> result = elems;
			for (int i = 0; i < k; i++) {
				std::uniform_int_distribution<> dis(i, (int)result.size() - 1);
				int j = dis(gen);
				std::swap(result[i], result[j]);
			}
			result.resize(k);
			return Value::List(result);
		}
		if (m->method == "flatten") {
			checkConst();
			vector<Value> flatResult;
			std::function<void(const vector<Value> &)> recursiveFlatten;
			std::unordered_set<const void *> onPath{&elems}; // lists being flattened right now: meeting one again is a cycle
			recursiveFlatten = [&](const vector<Value> &currentElems) {
				NestGuard nestGuard;
				for (const auto &el : currentElems) {
					if (el.type == ValueType::LIST) {
						auto *sub = static_cast<ListObject *>(el.ref.get());
						if (!onPath.insert(&sub->elements).second)
							error("Cannot flatten a list that contains itself", "ValueError");
						recursiveFlatten(sub->elements);
						onPath.erase(&sub->elements);
					} else
						flatResult.push_back(el);
				}
			};
			recursiveFlatten(elems);
			elems = flatResult;
			return target;
		}
		if (m->method == "chunk") {
			needArgs(1, 1);
			long long size = intArg(0);
			if (size <= 0)
				error("Chunk size must be > 0", "ValueError");
			vector<Value> chunks;
			vector<Value> current;
			for (const auto &el : elems) {
				current.push_back(el);
				if ((long long)current.size() == size) {
					chunks.push_back(Value::List(current));
					current.clear();
				}
			}
			if (!current.empty())
				chunks.push_back(Value::List(current));
			return Value::List(chunks);
		}
		if (m->method == "rotate") {
			needArgs(1, 1);
			checkConst();
			if (elems.empty())
				return target;
			long long n = intArg(0);
			n %= (long long)elems.size();
			if (n < 0)
				n += elems.size();
			std::rotate(elems.rbegin(), elems.rbegin() + n, elems.rend());
			elems.gen++;
			return target;
		}
		if (m->method == "unique") {
			checkConst();
			vector<Value> unique;
			for (const auto &item : elems) {
				bool exists = false;
				for (const auto &u : unique)
					if (u.strictEquals(item)) {
						exists = true;
						break;
					}
				if (!exists)
					unique.push_back(item);
			}
			elems = unique;
			return target;
		}
		if (m->method == "join") {
			string sep;
			if (!m->args.empty())
				sep = eval(m->args[0]).asString();
			string res;
			for (size_t i = 0; i < elems.size(); i++) {
				if (elems[i].type == ValueType::STRING)
					res += elems[i].asString();
				else
					res += valueToString(elems[i]);
				if (i + 1 < elems.size())
					res += sep;
			}
			return Value::String(res);
		}
		if (m->method == "fill") {
			needArgs(1, 2);
			checkConst();
			Value val = eval(m->args[0]);
			checkElementWrite(target, val, m->line, m->col);
			if (m->args.size() > 1) {
				long long count = intArg(1);
				if (count < 0)
					count = 0;
				if (count > 50000000)
					throw MemoryError("fill() count too large", m->line, m->col);
				elems.clear();
				elems.reserve(count);
				for (int i = 0; i < count; i++)
					elems.push_back(deepCopy(val));
			} else
				for (size_t i = 0; i < elems.size(); i++) { // by index: a __clone__ or __destruct__ met here is user code and may change the list
					Value fresh = deepCopy(val);
					if (i < elems.size())
						elems[i] = std::move(fresh);
				}
			return target;
		}
		if (m->method == "MaxHeapify") {
			checkConst();
			if (!m->args.empty())
				error("MaxHeapify() takes no arguments", "ArgumentError");
			std::make_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(a, b, this->env, mRes, iRes); });
			elems.gen++;
			return target;
		}
		if (m->method == "MinHeapify") {
			checkConst();
			if (!m->args.empty())
				error("MinHeapify() takes no arguments", "ArgumentError");
			std::make_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(b, a, this->env, mRes, iRes); });
			elems.gen++;
			return target;
		}
		if (m->method == "MaxHeapPop") {
			checkConst();
			if (!m->args.empty())
				throw ArgumentError("MaxHeapPop() takes no arguments", m->line, m->col);
			if (elems.empty())
				throw EmptyContainerError("pop from empty heap", m->line, m->col);
			std::pop_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(a, b, this->env, mRes, iRes); });
			auto result = elems.back();
			elems.pop_back();
			return result;
		}
		if (m->method == "MinHeapPop") {
			checkConst();
			if (!m->args.empty())
				throw ArgumentError("MinHeapPop() takes no arguments", m->line, m->col);
			if (elems.empty())
				throw EmptyContainerError("pop from empty heap", m->line, m->col);
			std::pop_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(b, a, this->env, mRes, iRes); });
			auto result = elems.back();
			elems.pop_back();
			return result;
		}
		if (m->method == "MaxHeapPush") {
			checkConst();
			if (m->args.size() != 1)
				throw ArgumentError("MaxHeapPush() takes one argument", m->line, m->col);
			elems.push_back(eval(m->args[0]));
			try {
				checkElementWrite(target, elems.back(), m->line, m->col);
			} catch (...) {
				elems.pop_back();
				throw;
			}
			std::push_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(a, b, this->env, mRes, iRes); });
			elems.gen++;
			return target;
		}
		if (m->method == "MinHeapPush") {
			checkConst();
			if (m->args.size() != 1)
				throw ArgumentError("MinHeapPush() takes one argument", m->line, m->col);
			elems.push_back(eval(m->args[0]));
			try {
				checkElementWrite(target, elems.back(), m->line, m->col);
			} catch (...) {
				elems.pop_back();
				throw;
			}
			std::push_heap(elems.begin(), elems.end(),
				[&](const Value &a, const Value &b) { return lessValue(b, a, this->env, mRes, iRes); });
			elems.gen++;
			return target;
		}
		noMethod("list");
	}
	//--------- SET METHODS ----------
	if (target.type == ValueType::SET) {
		auto *setObj = static_cast<SetObject *>(target.ref.get());
		//--- MODIFIERS ---
		if (m->method == "add") {
			checkConst();
			if (m->args.size() != 1)
				error("add() takes exactly one argument", "ArgumentError");
			Value v = eval(m->args[0]);
			bindCopyHook(v, m->line, m->col); // ruling 3
			checkElementWrite(target, v, m->line, m->col);
			setAdd(setObj->elements, v);
			return target;
		}
		if (m->method == "remove") {
			checkConst();
			if (m->args.size() != 1)
				error("remove() takes exactly one argument", "ArgumentError");
			Value val = eval(m->args[0]);
			if (setErase(setObj->elements, val))
				return target;
			error("Element not found in set: " + valueToString(val), "KeyError");
		}
		if (m->method == "discard") {
			checkConst();
			if (m->args.size() != 1)
				error("discard() takes exactly one argument", "ArgumentError");
			Value val = eval(m->args[0]);
			if (setErase(setObj->elements, val))
				return target;
			return target;
		}
		if (m->method == "pop") {
			checkConst();
			if (!m->args.empty())
				error("pop() takes no arguments", "ArgumentError");
			if (setObj->elements.empty())
				error("pop from empty set", "EmptyContainerError");
			auto it = setObj->elements.begin();
			Value val = *it;
			setObj->elements.erase(it);
			return val;
		}
		if (m->method == "clear") {
			checkConst();
			if (!m->args.empty())
				error("clear() takes no arguments", "ArgumentError");
			{ // emptied first, freed after: a __destruct__ of an element is user code and may use this set
				auto dying = std::move(setObj->elements);
				setObj->elements.clear();
			}
			return target;
		}
		//--- OPERATIONS ---
		if (m->method == "union") {
			if (m->args.size() != 1)
				error("union() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("union() requires a set", "TypeError");
			ValueSet result = setObj->elements;
			auto *otherSet = static_cast<SetObject *>(other.ref.get());
			result.insert(otherSet->elements.begin(), otherSet->elements.end());
			return Value::Set(result);
		}
		if (m->method == "intersection") {
			if (m->args.size() != 1)
				error("intersection() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("intersection() requires a set", "TypeError");
			ValueSet result;
			auto *otherSet = static_cast<SetObject *>(other.ref.get());
			for (const auto &v : setObj->elements) {
				if (otherSet->elements.count(v) > 0) {
					result.insert(v);
				}
			}
			return Value::Set(result);
		}
		if (m->method == "difference") {
			if (m->args.size() != 1)
				error("difference() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("difference() requires a set", "TypeError");
			ValueSet result;
			auto *otherSet = static_cast<SetObject *>(other.ref.get());
			for (const auto &v : setObj->elements) {
				if (otherSet->elements.count(v) == 0) {
					result.insert(v);
				}
			}
			return Value::Set(result);
		}
		if (m->method == "symmetric_difference") {
			if (m->args.size() != 1)
				error("symmetric_difference() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("symmetric_difference() requires a set", "TypeError");
			ValueSet result;
			auto *s2 = static_cast<SetObject *>(other.ref.get());
			for (const auto &v1 : setObj->elements) {
				if (s2->elements.count(v1) == 0)
					result.insert(v1);
			}
			for (const auto &v2 : s2->elements) {
				if (setObj->elements.count(v2) == 0)
					result.insert(v2);
			}
			return Value::Set(result);
		}
		if (m->method == "issubset") {
			if (m->args.size() != 1)
				error("issubset() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("issubset() requires a set", "TypeError");
			auto *parent = static_cast<SetObject *>(other.ref.get());
			for (const auto &childElem : setObj->elements) {
				if (parent->elements.count(childElem) == 0) {
					return Value::Bool(false);
				}
			}
			return Value::Bool(true);
		}
		if (m->method == "issuperset") {
			if (m->args.size() != 1)
				error("issuperset() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("issuperset() requires a set", "TypeError");
			auto *child = static_cast<SetObject *>(other.ref.get());
			for (const auto &cElem : child->elements) {
				if (setObj->elements.count(cElem) == 0) {
					return Value::Bool(false);
				}
			}
			return Value::Bool(true);
		}
		if (m->method == "isdisjoint") {
			if (m->args.size() != 1)
				error("isdisjoint() takes one argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::SET)
				error("isdisjoint() requires a set", "TypeError");
			auto *otherSet = static_cast<SetObject *>(other.ref.get());
			for (const auto &v : setObj->elements) {
				if (otherSet->elements.count(v) > 0) {
					return Value::Bool(false);
				}
			}
			return Value::Bool(true);
		}
		if (m->method == "join") {
			string sep;
			if (!m->args.empty())
				sep = eval(m->args[0]).asString();
			string res;
			size_t i = 0;
			size_t total = setObj->elements.size();
			for (const auto &elem : setObj->elements) {
				if (elem.type == ValueType::STRING)
					res += elem.asString();
				else
					res += valueToString(elem);
				if (i + 1 < total)
					res += sep;
				i++;
			}
			return Value::String(res);
		}
		noMethod("set");
	}
	//-------- TUPLE METHODS ---------
	if (target.type == ValueType::TUPLE) {
		auto *tObj = static_cast<TupleObject *>(target.ref.get());
		if (m->method == "count") {
			if (m->args.size() != 1)
				error("tuple.count() takes 1 arg", "ArgumentError");
			Value needle = eval(m->args[0]);
			long long c = 0;
			for (const auto &el : tObj->elements)
				if (el.strictEquals(needle))
					c++;
			return Value::Int(c);
		}
		if (m->method == "index") {
			if (m->args.size() != 1)
				error("tuple.index() takes 1 arg", "ArgumentError");
			Value needle = eval(m->args[0]);
			for (size_t i = 0; i < tObj->elements.size(); i++) {
				if (tObj->elements[i].strictEquals(needle))
					return Value::Int((long long)i);
			}
			return Value::Int(-1);
		}
		if (m->method == "join") {
			string sep;
			if (!m->args.empty())
				sep = eval(m->args[0]).asString();
			string res;
			auto &elems = tObj->elements;
			for (size_t i = 0; i < elems.size(); i++) {
				if (elems[i].type == ValueType::STRING)
					res += elems[i].asString();
				else
					res += valueToString(elems[i]);
				if (i + 1 < elems.size())
					res += sep;
			}
			return Value::String(res);
		}
		auto elems = tObj->elements;
		if (m->method == "sum") {
			Value total = Value::Int(0); // exact: int overflow becomes a BigInt, a float makes the result a float
			total.fw = 0x40; // FW_LITERAL: the seed adopts the first fixed-width element silently
			for (const auto &el : elems) {
				if (el.type != ValueType::INT && el.type != ValueType::FLOAT && el.type != ValueType::BIGINT && el.type != ValueType::FIXED)
					error("sum() requires numeric values", "TypeError");
				total = EvaluateConstBinary(TokenType::PLUS, total, el);
			}
			return total;
		}
		if (m->method == "min") {
			if (elems.empty())
				error("min() on empty tuple", "ValueError");
			return extremeOf(elems, false);
		}
		if (m->method == "max") {
			if (elems.empty())
				error("max() on empty tuple", "ValueError");
			return extremeOf(elems, true);
		}
		if (m->method == "average") {
			if (elems.empty())
				return Value::Float(0);
			Value total = Value::Int(0);
			for (const auto &el : elems) {
				if (el.type != ValueType::INT && el.type != ValueType::FLOAT && el.type != ValueType::BIGINT && el.type != ValueType::FIXED)
					error("average() requires numeric values", "TypeError");
				total = EvaluateConstBinary(TokenType::PLUS, total, el.type == ValueType::FIXED ? fixedToPlain(el) : el);
			}
			if (!elems.empty() && elems[0].type == ValueType::FIXED)
				return Value::FixedFloat(FW_F64, total.asFloat() / (double)elems.size());
			return Value::Float(total.asFloat() / (double)elems.size());
		}
		if (m->method == "sample") {
			needArgs(1, 1);
			long long k = intArg(0);
			if (k < 0)
				error("Sample size cannot be negative", "ValueError");
			if (k > (long long)elems.size())
				error("Sample larger than population", "ValueError");
			std::mt19937 &gen = taskCtx().rng();
			vector<Value> result = elems;
			for (int i = 0; i < k; i++) {
				std::uniform_int_distribution<> dis(i, (int)result.size() - 1);
				int j = dis(gen);
				std::swap(result[i], result[j]);
			}
			result.resize(k);
			return Value::Tuple(result);
		}
		noMethod("tuple");
	}
	// -------- DICTIONARY METHODS ---------
	if (target.type == ValueType::DICT) {
		auto *d = static_cast<DictObject *>(target.ref.get());
		if (m->method == "get") {
			if (m->args.empty() || m->args.size() > 2)
				error("get() takes 1 or 2 arguments", "ArgumentError");
			Value key = eval(m->args[0]);
			Value defVal =
				(m->args.size() == 2) ? eval(m->args[1]) : Value::None();

			if (d->items.count(key))
				return d->items.at(key);
			return defVal;
		}
		if (m->method == "get_default") {
			checkConst();
			if (m->args.empty() || m->args.size() > 2)
				error("get_default() takes 1 or 2 arguments", "ArgumentError");
			Value key = eval(m->args[0]);
			if (d->items.count(key))
				return d->items.at(key);
			Value defVal =
				(m->args.size() == 2) ? eval(m->args[1]) : Value::None();
			Value insertKey = key;
			if (insertKey.type == ValueType::LIST ||
				 insertKey.type == ValueType::SET) {
				insertKey = deepCopy(insertKey);
				insertKey.isConst = true;
			}
			if (insertKey.type == ValueType::DICT)
				error("Dictionary cannot be used as a key", "TypeError");
			checkDictWrite(target, insertKey, defVal, m->line, m->col);
			dictSlot(d->items, insertKey) = defVal;
			return defVal;
		}
		if (m->method == "clear") {
			checkConst();
			{ // emptied first, freed after: a __destruct__ of a value is user code and may use this dict
				auto dying = std::move(d->items);
				d->items.clear();
				++d->gen;
			}
			return target;
		}
		if (m->method == "update") {
			checkConst();
			if (m->args.size() != 1)
				error("update() takes exactly 1 argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::DICT)
				error("update() requires a dictionary argument", "TypeError");
			auto *otherDict = static_cast<DictObject *>(other.ref.get());
			for (const auto &[k, v] : otherDict->items) // all checked first: a bad entry adds nothing
				checkDictWrite(target, k, v, m->line, m->col);
			for (const auto &[k, v] : otherDict->items) {
				dictSlot(d->items, k) = v;
			}
			return target;
		}
		if (m->method == "pop") {
			checkConst();
			if (m->args.size() > 1)
				error("pop() takes 0 or 1 argument", "ArgumentError");
			if (m->args.empty()) {
				if (d->items.empty())
					error("pop from empty dictionary", "EmptyContainerError");
				auto it = d->items.begin();
				Value val = it->second;
				d->items.erase(it);
				++d->gen;
				return val;
			} else {
				Value key = eval(m->args[0]);
				auto it = d->items.find(key);
				if (it == d->items.end())
					error("Key " + valueToString(key) + " is not in the dictionary", "KeyError");
				Value val = it->second;
				d->items.erase(it);
				++d->gen;
				return val;
			}
		}
		if (m->method == "keys") {
			vector<Value> keys;
			keys.reserve(d->items.size());
			for (auto &[k, v] : d->items)
				keys.push_back(dictKeyOut(k));
			return Value::List(keys);
		}
		if (m->method == "values") {
			vector<Value> vals;
			vals.reserve(d->items.size());
			for (auto &[k, v] : d->items)
				vals.push_back(v);
			return Value::List(vals);
		}
		if (m->method == "items") {
			vector<Value> pairs;
			pairs.reserve(d->items.size());
			for (auto &[k, v] : d->items) {
				vector<Value> pair = {k, v};
				if (pair[1].type == ValueType::INSTANCE && (pair[1].isConst || pair[1].frozen || target.isConst || target.frozen))
					pair[1].frozen = true; // an object of a const dict stays const in the pair (27 Dec 2026)
				pairs.push_back(Value::Tuple(pair));
			}
			return Value::List(pairs);
		}
		if (d->items.count(Value::String(m->method))) {
			Value callee = d->items[Value::String(m->method)];
			vector<Value> callArgs;
			callArgs.reserve(m->args.size());
			for (Expr *a : m->args)
				callArgs.push_back(eval(a));
			return callFunction(callee, callArgs.data(), callArgs.size(), m->line, m->col);
		}
		noMethod("dict");
	}
	// ------------------ FILE METHODS ------------------
	if (target.type == ValueType::FILE) {
		auto *f = static_cast<FileObject *>(target.ref.get());
		fileGate(target, m->method, m->line, m->col);
		vector<Value> av;
		if (m->method == "write" && m->args.size() >= 1 && m->args.size() <= 2)
			for (Expr *a : m->args)
				av.push_back(eval(a));
		Value fileOut;
		if (fileOp(target, m->method, av.data(), m->args.size(), m->line, m->col, fileOut))
			return fileOut;
		if (m->method == "clear") {
			needArgs(0, 0);
			concFileOp(f, [&] { f->Reset(); }, m->line, m->col);
			return Value::None();
		}
		if (m->method == "read_lines") {
			bool includeN = false;
			if (m->args.size() == 1) {
				Value r = eval(m->args[0]);
				if (r.type != ValueType::BOOL)
					throw TypeError("read_lines() flag must be a bool", m->line, m->col);
				includeN = r.asBool();
			} else if (m->args.size() > 1)
				error("read_lines() takes optional boolean", "ArgumentError");
			vector<string> raw;
			concFileOp(f, [&] {
				f->again();
				string line;
				while (std::getline(f->stream, line)) {
					if (!f->binary && !line.empty() && line.back() == '\r')
						line.pop_back();
					if (includeN && !f->stream.eof()) // the last line has no newline to show when the file has none
						line += '\n';
					raw.push_back(line);
				}
				f->stream.clear(); // the position stays at the end, so tell() and write() work
			}, m->line, m->col, true, LLONG_MAX);
			vector<Value> lines;
			lines.reserve(raw.size());
			for (auto &r : raw)
				lines.push_back(Value::String(r));
			return Value::List(lines);
		}
		if (!removedFileName(m->method).empty())
			throw AttributeError("file() has no method '" + m->method + "'", m->line, m->col + 1).help("'" + m->method + "' was renamed '" + removedFileName(m->method) + "'");
		noMethod("file");
	}
	//-------- VECTOR METHODS --------
	if (target.type == ValueType::VECTOR) {
		auto *v = static_cast<VectorObject *>(target.ref.get());
		if (m->method == "dimension") {
			if (!m->args.empty())
				error("dimension() takes no arguments", "ArgumentError");
			return Value::Int((long long)v->elements.size());
		}
		if (m->method == "magnitude") {
			if (!m->args.empty())
				error("magnitude() takes no arguments", "ArgumentError");
			Value sum = Value::Int(0);
			for (const auto &d : v->elements) {
				Value sq;
				if (d.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(d.iVal, d.iVal, &r);
					if (ovf)
						sq = BigIntObject::mul(Value::BigInt(d.iVal),
							Value::BigInt(d.iVal));
					else
						sq = Value::Int(r);
				} else if (d.type == ValueType::BIGINT)
					sq = BigIntObject::mul(d, d);
				else
					sq = Value::Float(d.asFloat() * d.asFloat());
				if (sum.type == ValueType::INT && sq.type == ValueType::INT) {
					long long r = wrapAdd(sum.iVal, sq.iVal);
					bool ovf = ((sum.iVal ^ r) & (sq.iVal ^ r)) < 0;
					if (ovf)
						sum = BigIntObject::add(Value::BigInt(sum.iVal),
							Value::BigInt(sq.iVal));
					else
						sum = Value::Int(r);
				} else if (sum.type == ValueType::BIGINT ||
							  sq.type == ValueType::BIGINT)
					sum = BigIntObject::add(sum, sq);
				else
					sum = Value::Float(sum.asFloat() + sq.asFloat());
			}
			return Value::Float(std::sqrt(sum.asFloat()));
		}
		if (m->method == "vector_reversal") {
			checkConst();
			std::reverse(v->elements.begin(), v->elements.end());
			v->gen++;
			return target;
		}
		if (m->method == "expand") {
			checkConst();
			if (m->args.size() != 1)
				error("expand() takes 1 argument", "ArgumentError");
			long long n = intArg(0);
			if (n < 0)
				error("Cannot expand by negative amount", "ValueError");
			if (n > 50000000)
				throw MemoryError("expand() amount too large", m->line, m->col);
			const bool floats = !v->elements.empty() && v->elements[0].type == ValueType::FLOAT; // a vector with one float holds only floats
			for (int i = 0; i < n; i++)
				v->elements.push_back(floats ? Value::Float(0.0) : Value::Int(0));
			return target;
		}
		if (m->method == "shrink") {
			checkConst();
			if (m->args.size() != 1)
				error("shrink() takes 1 argument", "ArgumentError");
			long long n = intArg(0);
			if (n < 0)
				error("Cannot shrink by negative amount", "ValueError");
			if ((long long)v->elements.size() - n < 1)
				error("Vector cannot be shrunk below 1 dimension", "ValueError");
			for (int i = 0; i < n; i++)
				v->elements.pop_back();
			return target;
		}
		if (m->method == "unitVec") {
			Value sum = Value::Int(0);
			for (const auto &d : v->elements) {
				Value sq;
				if (d.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(d.iVal, d.iVal, &r);
					if (ovf)
						sq = BigIntObject::mul(Value::BigInt(d.iVal),
							Value::BigInt(d.iVal));
					else
						sq = Value::Int(r);
				} else if (d.type == ValueType::BIGINT)
					sq = BigIntObject::mul(d, d);
				else
					sq = Value::Float(d.asFloat() * d.asFloat());
				if (sum.type == ValueType::INT && sq.type == ValueType::INT) {
					long long r = wrapAdd(sum.iVal, sq.iVal);
					bool ovf = ((sum.iVal ^ r) & (sq.iVal ^ r)) < 0;
					if (ovf)
						sum = BigIntObject::add(Value::BigInt(sum.iVal),
							Value::BigInt(sq.iVal));
					else
						sum = Value::Int(r);
				} else if (sum.type == ValueType::BIGINT ||
							  sq.type == ValueType::BIGINT)
					sum = BigIntObject::add(sum, sq);
				else
					sum = Value::Float(sum.asFloat() + sq.asFloat());
			}
			double mag = std::sqrt(sum.asFloat());
			if (mag == 0)
				error("Cannot get unit vector of zero vector", "MathError");
			std::vector<Value> res;
			res.reserve(v->elements.size());
			for (const auto &d : v->elements)
				res.push_back(Value::Float(d.asFloat() / mag));
			return Value::Vector(res);
		}
		if (m->method == "projectOnto") {
			if (m->args.size() != 1)
				error("projectOnto() takes 1 argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::VECTOR)
				error("Argument must be a vector", "TypeError");
			auto *u = v;
			auto *v2 = static_cast<VectorObject *>(other.ref.get());
			if (u->elements.size() != v2->elements.size())
				error("Dimension mismatch", "ValueError");
			Value dot = Value::Int(0);
			Value mag2 = Value::Int(0);
			for (size_t i = 0; i < u->elements.size(); i++) {
				Value valU = u->elements[i];
				Value valV = v2->elements[i];
				Value prod;
				if (valU.type == ValueType::INT && valV.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(valU.iVal, valV.iVal, &r);
					if (ovf)
						prod = BigIntObject::mul(Value::BigInt(valU.iVal),
							Value::BigInt(valV.iVal));
					else
						prod = Value::Int(r);
				} else if (valU.type == ValueType::BIGINT ||
							  valV.type == ValueType::BIGINT)
					prod = BigIntObject::mul(valU, valV);
				else
					prod = Value::Float(valU.asFloat() * valV.asFloat());
				if (dot.type == ValueType::INT && prod.type == ValueType::INT) {
					long long r = wrapAdd(dot.iVal, prod.iVal);
					bool ovf = ((dot.iVal ^ r) & (prod.iVal ^ r)) < 0;
					if (ovf)
						dot = BigIntObject::add(Value::BigInt(dot.iVal),
							Value::BigInt(prod.iVal));
					else
						dot = Value::Int(r);
				} else if (dot.type == ValueType::BIGINT ||
							  prod.type == ValueType::BIGINT)
					dot = BigIntObject::add(dot, prod);
				else
					dot = Value::Float(dot.asFloat() + prod.asFloat());
				Value sq;
				if (valV.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(valV.iVal, valV.iVal, &r);
					if (ovf)
						sq = BigIntObject::mul(Value::BigInt(valV.iVal),
							Value::BigInt(valV.iVal));
					else
						sq = Value::Int(r);
				} else if (valV.type == ValueType::BIGINT)
					sq = BigIntObject::mul(valV, valV);
				else
					sq = Value::Float(valV.asFloat() * valV.asFloat());
				if (mag2.type == ValueType::INT && sq.type == ValueType::INT) {
					long long r = mag2.iVal + sq.iVal;
					bool ovf = ((mag2.iVal ^ r) & (sq.iVal ^ r)) < 0;
					if (ovf)
						mag2 = BigIntObject::add(Value::BigInt(mag2.iVal),
							Value::BigInt(sq.iVal));
					else
						mag2 = Value::Int(r);
				} else if (mag2.type == ValueType::BIGINT ||
							  sq.type == ValueType::BIGINT)
					mag2 = BigIntObject::add(mag2, sq);
				else
					mag2 = Value::Float(mag2.asFloat() + sq.asFloat());
			}
			if (mag2.asFloat() == 0)
				error("Cannot project onto zero vector", "MathError");
			double scalar = dot.asFloat() / mag2.asFloat();
			std::vector<Value> res;
			res.reserve(v2->elements.size());
			for (const auto &d : v2->elements)
				res.push_back(Value::Float(d.asFloat() * scalar));
			return Value::Vector(res);
		}
		if (m->method == "dot") {
			if (m->args.size() != 1)
				error("dot() takes 1 argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::VECTOR)
				error("Argument must be a vector", "TypeError");
			auto *v2 = static_cast<VectorObject *>(other.ref.get());
			if (v->elements.size() != v2->elements.size())
				error("Dimension mismatch", "ValueError");
			Value dot = Value::Int(0);
			for (size_t i = 0; i < v->elements.size(); i++) {
				Value x = v->elements[i];
				Value y = v2->elements[i];
				Value prod;
				if (x.type == ValueType::INT && y.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(x.iVal, y.iVal, &r);
					if (ovf)
						prod = BigIntObject::mul(Value::BigInt(x.iVal),
							Value::BigInt(y.iVal));
					else
						prod = Value::Int(r);
				} else if (x.type == ValueType::BIGINT ||
							  y.type == ValueType::BIGINT)
					prod = BigIntObject::mul(x, y);
				else
					prod = Value::Float(x.asFloat() * y.asFloat());
				if (dot.type == ValueType::INT && prod.type == ValueType::INT) {
					long long r = wrapAdd(dot.iVal, prod.iVal);
					bool ovf = ((dot.iVal ^ r) & (prod.iVal ^ r)) < 0;
					if (ovf)
						dot = BigIntObject::add(Value::BigInt(dot.iVal),
							Value::BigInt(prod.iVal));
					else
						dot = Value::Int(r);
				} else if (dot.type == ValueType::BIGINT ||
							  prod.type == ValueType::BIGINT)
					dot = BigIntObject::add(dot, prod);
				else
					dot = Value::Float(dot.asFloat() + prod.asFloat());
			}
			return dot;
		}
		if (m->method == "cross") {
			if (m->args.size() != 1)
				error("cross() takes 1 argument", "ArgumentError");
			Value other = eval(m->args[0]);
			if (other.type != ValueType::VECTOR)
				error("Argument must be a vector", "TypeError");
			auto *v2 = static_cast<VectorObject *>(other.ref.get());
			size_t dim = v->elements.size();
			if (dim != v2->elements.size())
				error("Dimension mismatch", "ValueError");
			auto safeMul = [](const Value &a, const Value &b) -> Value {
				if (a.type == ValueType::INT && b.type == ValueType::INT) {
					long long r;
					bool ovf = __builtin_mul_overflow(a.iVal, b.iVal, &r);
					if (ovf)
						return BigIntObject::mul(Value::BigInt(a.iVal),
							Value::BigInt(b.iVal));
					return Value::Int(r);
				}
				if (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)
					return BigIntObject::mul(a, b);
				return Value::Float(a.asFloat() * b.asFloat());
			};
			auto safeSub = [](const Value &a, const Value &b) -> Value {
				if (a.type == ValueType::INT && b.type == ValueType::INT) {
					long long r = wrapSub(a.iVal, b.iVal);
					bool ovf = ((a.iVal ^ b.iVal) & (a.iVal ^ r)) < 0;
					if (ovf)
						return BigIntObject::sub(Value::BigInt(a.iVal),
							Value::BigInt(b.iVal));
					return Value::Int(r);
				}
				if (a.type == ValueType::BIGINT || b.type == ValueType::BIGINT)
					return BigIntObject::sub(a, b);
				return Value::Float(a.asFloat() - b.asFloat());
			};
			if (dim < 2)
				error("The cross product is only defined for 2D and 3D vectors", "ValueError");
			else if (dim == 2) {
				Value term1 = safeMul(v->elements[0], v2->elements[1]);
				Value term2 = safeMul(v->elements[1], v2->elements[0]);
				return Value::Float(safeSub(term1, term2).asFloat()); // 2D cross product is the scalar z component, a float (ruling 11)
			} else if (dim == 3) {
				Value x = safeSub(safeMul(v->elements[1], v2->elements[2]),
					safeMul(v->elements[2], v2->elements[1]));
				Value y = safeSub(safeMul(v->elements[2], v2->elements[0]),
					safeMul(v->elements[0], v2->elements[2]));
				Value z = safeSub(safeMul(v->elements[0], v2->elements[1]),
					safeMul(v->elements[1], v2->elements[0]));
				std::vector<Value> res = {x, y, z};
				return Value::Vector(res);
			} else {
				error("Binary cross product is not defined for dimensions > 3",
					"ValueError");
			}
		}
		noMethod("vector");
	}
	{
		LangError e = AttributeError(string(typeName(target.type)) + "() has no method '" + m->method + "'", m->line, m->col + 1); // m->col is the dot
		for (const string kind : {"string", "list", "dict", "set", "tuple", "range", "vector", "file"})
			for (auto &name : methodNames(kind))
				if (name == m->method) {
					e.help("'" + name + "' is a " + kind + " method; this value is " + (std::strchr("aeiou", typeName(target.type)[0]) ? "an " : "a ") + typeName(target.type) + "()");
					throw e;
				}
		if (target.isNumber()) {
			string guess = closestMatch(m->method, extMethodNames("int"));
			e.help(guess.empty() ? "see the int/float method list in the docs" : "did you mean '" + guess + "'?");
			throw e;
		}
		e.help("values of this type have no methods");
		throw e;
	}
	return Value::None();
}
