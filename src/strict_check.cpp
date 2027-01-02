#include "ylang/strict_check.hpp"
#include "ylang/strict_sigs.hpp"
#include "strict_walk.hpp"
#include <algorithm>
#include <functional>
#include <map>
#include <set>

const std::vector<LintInfo> &strictTable() {
	// append only: the position of an entry is its S code
	static const std::vector<LintInfo> table = {
		{"untyped-declaration", "a `let` that neither fixes its type with `:=` nor writes one"},
		{"untyped-field", "a class field declared without a type"},
		{"untyped-global", "a top-level `let` without a type"},
		{"untyped-parameter", "a function, method or lambda parameter without a written type"},
		{"missing-return-type", "a function, method or lambda without `-> T`"},
		{"notype-written", "`NoType` written as a type: it means any value"},
		{"bare-collection-type", "`list`, `dict`, `set`, `tuple` or `vector` without element types"},
		{"field-outside-constructor", "`let self.x` in a method that is not the constructor"},
		{"undeclared-field-assignment", "an assignment that would add a field the class does not declare"},
		{"method-assignment", "an assignment that would replace a method of a class"},
		{"delete-variable", "`delete x` on a plain variable"},
		{"delete-field", "`delete obj.field`"},
		{"cpp-compile", "`cppCompile`: its result has no static type"},
		{"unknown-mode", "`#mode=` followed by a mode that does not exist"},
		{"duplicate-mode-pragma", "`#mode` written twice"},
		{"misplaced-mode-pragma", "`#mode` after code"},
		{"type-mismatch", "a value whose static type does not fit where it is stored, passed or returned"},
		{"unknown-name", "a name that is not a variable, function, class, import or built-in"},
		{"bad-call", "a call with the wrong number of arguments, an unknown or repeated parameter name, or a bad `*`/`**`"},
		{"no-such-member", "a field or method the static class (or built-in type) does not have"},
		{"access-violation", "a use of a #private or #protected member from where it is not allowed"},
		{"operator-type", "an operator applied to operand types that cannot work"},
		{"cannot-infer-type", "a value whose type cannot be fixed from the code"},
		{"possibly-none", "a use of `T | None` where a `T` is needed"},
		{"missing-return-value", "a return that does not match the declared result, or a path with no return"},
		{"const-write", "a write to a const name, field or parameter"},
		{"no-signature", "a built-in or library function that strict mode cannot type yet"},
		{"overload-resolution", "a call that matches no overload, or several equally well"},
		{"bad-throw", "a throw of something that is not an error"},
		{"interop-import", "an import from a file that is not a strict module"},
		{"unsupported-in-strict", "a language feature strict files do not have"},
		{"bad-subscript", "an index, slice, unpack or loop over a type that does not allow it"},
		{"not-callable", "a call of a value that is not a function"},
		{"duplicate-overload", "two definitions with the same name and the same parameter types"},
		{"unsafe-narrowing", "a type test narrows a name that something else can change (a global, a reference parameter, a name with `@x` taken)"},
		{"narrow-alias", "an `as @n` reference into a union that something could change to another alternative"},
		{"capture-unknown", "a closure capture list (`function<<a, b>>`) that names a variable which is not visible where the function is made"},
		{"capture-name", "a closure capture list that names a parameter of the same function"},
		{"instance-method-on-class", "an instance method (its body uses `self`) called on the class itself, with no object"},
		{"override-result", "a method that overrides another with a different result type (no covariance)"},
		{"unnarrowed-object", "a field or method of an `object()` value that was not narrowed to a class first"},
		{"generic-arity", "a generic function or class written with the wrong number of type arguments, or a generic class named without any"},
		{"generic-operation", "an operation on a value of a type parameter `T` (`+`, `<`, a method, an index, a call): version 1 has no constraints"},
		{"generic-conflict", "the arguments of a call to a generic function give different types to one type parameter"},
		{"generic-narrow", "a type test on a value whose type is a type parameter that generics cannot narrow (a collection, a fixed-width type, a downcast to a subclass)"},
		{"generic-unsupported", "a generic form generics do not have (an overload of a generic that the VM could not tell apart, a generic class defined twice, a nested generic function, a generic imported from a module that needs a name its importer lacks, a generic function used as a value without type arguments)"},
		{"generic-bound", "a type argument that breaks the constraint of a type parameter (`[T: int | float]`, `[T: Shape]`)"},
		{"transfer-reference", "an `@x` (or `@const x` of a variable that is not const) given to a task or channel where x is not a Mutex, RwLock, Atomic, Channel or Task: a value cannot cross a task as a reference"},
		{"transfer-file", "a FileStream (or a collection of them) given to a task or sent through a channel: a file belongs to the task that opened it"},
		{"transfer-closure", "a lambda with an `@` capture of a value that is not a Mutex, RwLock, Atomic, Channel or Task given to a task or channel"},
		{"ffi-type", "a type in an `extern` signature that cannot cross the C boundary (dict, set, a class, a union other than `T | None`, a list of non-scalars)"},
		{"ffi-plain-number", "a plain `int` or `float` in an `extern` signature: C `int` is 32 bits and y-- `int` is 64 bits"},
		{"ffi-callback", "a callback type or argument that the FFI cannot call through (a result C cannot own, a bare function for a `retained` callback, a signature that does not match)"},
		{"ffi-struct", "an `extern struct` that C layout cannot express (a union, a bit-field, a field of a type C does not have)"},
		{"ffi-unavailable-platform", "an `extern` block in a program built for a target without dynamic libraries (WASM)"},
		{"ffi-call", "a call of an extern function that breaks its declaration (a variadic argument without a fixed-width type, an out-parameter that is not a variable)"},
		{"read-guard-write", "a write through the guard of `RwLock.read()`: a read guard is a const view of the value (use write() to change it)"},
		{"generic-variance", "an instance of a generic class used where another instance of the same class is wanted (`Box[Circle]` for `Box[Shape]`): generic classes are invariant"},
		{"module-pragma", "a `#module` line that is malformed (only an optional name may follow) or written twice"},
		{"module-main", "a `main()` in a `#module` file: a module is imported, a program has the main"},
		{"module-name", "`#module name` where the name is not the file name"},
		{"private-name", "a name under `#private:` of a module used by a file that imports it"},
		{"native-size", "the size of a stack_array or bitset that is not a constant integer >= 1"},
		{"native-element", "an element, key or value type a native container (stack_array, span, ordered_map) does not hold"},
		{"native-index", "a constant index outside a stack_array or bitset"},
		{"native-operation", "an operation a native container does not have (a resize, a slice, a concatenation, a comparison, a method outside its set)"},
		{"native-too-big", "a stack_array or bitset bigger than the limit (16 MiB; 64 KiB for a local variable)"},
		{"native-key", "an ordered_map key type that is not int, float or str (a tuple compares by its first element only; a list or an object has no order)"},
		{"native-collection", "a stack_array, bitset or ordered_map put in a list, set, dict or tuple (version 1 keeps them out of collections)"},
		{"native-size-mismatch", "a literal whose length is not the size of the stack_array it initialises, or an operator between two bitsets of different sizes"},
		{"span-position", "a span[T] anywhere but a parameter type"},
		{"span-resize", "a function with a span parameter that resizes a list it did not create (directly or through calls)"},
		{"weak-field", "a `weak` field whose type is not one class and None, or that is not an instance field"},
	};
	return table;
}

namespace {

struct ClassInfo {
	std::vector<string> parents;
	std::set<string> members; // fields and class-level names
	std::set<string> methods;
};

struct Ctx {
	bool topLevel = false;
	bool classBody = false;				// a direct statement of a class section
	const ClassStmt *cls = nullptr; // inside a class (method bodies too)
	bool inCtor = false;
	bool enumClass = false; // a class that inherits Enum: its members are `let RED` / `let BLUE = 10`
	string funcName;
	std::set<string> noneVars;				// names declared `T | None`: `delete x` is allowed for them
	std::map<string, string> varClass; // local variable -> class, when its declaration says so
};

struct Checker {
	std::vector<Diagnostic> out;
	std::map<string, ClassInfo> classes;

	Diagnostic &add(const char *kind, const string &title, int line, int col, const string &focus = "", const string &label = "") {
		Diagnostic d;
		d.kind = kind;
		d.title = title;
		d.line = line;
		d.col = col;
		d.focus = focus;
		d.label = label;
		out.push_back(d);
		return out.back();
	}

	// ---- classes ----
	static string fieldName(const string &n) {
		return (n.rfind("self.", 0) == 0 || n.rfind("obj.", 0) == 0) ? n.substr(n.find('.') + 1) : n;
	}
	static bool isSelfField(const string &n) { return n.rfind("self.", 0) == 0 || n.rfind("obj.", 0) == 0; }

	static void eachStmt(const std::vector<Stmt *> &body, const std::function<void(Stmt *)> &fn) {
		for (Stmt *s : body) {
			if (!s)
				continue;
			fn(s);
			switch (s->type) {
			case StmtType::IF: {
				auto *i = static_cast<IfStmt *>(s);
				eachStmt(i->body, fn);
				for (auto &e : i->elifs)
					eachStmt(e.second, fn);
				eachStmt(i->elseBody, fn);
				break;
			}
			case StmtType::WHILE:
				eachStmt(static_cast<WhileStmt *>(s)->body, fn);
				break;
			case StmtType::DO_WHILE:
				eachStmt(static_cast<DoWhileStmt *>(s)->body, fn);
				break;
			case StmtType::FOR:
				eachStmt(static_cast<ForStmt *>(s)->body, fn);
				break;
			case StmtType::FOR_EACH:
				eachStmt(static_cast<ForEachStmt *>(s)->body, fn);
				break;
			case StmtType::SWITCH: {
				auto *sw = static_cast<SwitchStmt *>(s);
				for (auto &c : sw->cases)
					eachStmt(c.body, fn);
				eachStmt(sw->defaultBody, fn);
				break;
			}
			case StmtType::TRY: {
				auto *t = static_cast<TryStmt *>(s);
				eachStmt(t->tryBlock, fn);
				for (auto &c : t->catches)
					eachStmt(c.body, fn);
				eachStmt(t->elseBlock, fn);
				eachStmt(t->finallyBlock, fn);
				break;
			}
			case StmtType::FUNC:
				eachStmt(static_cast<FuncStmt *>(s)->body, fn);
				break;
			default:
				break;
			}
		}
	}

	void collectClasses(const std::vector<Stmt *> &program) {
		for (Stmt *s : program) {
			if (!s || s->type != StmtType::CLASS)
				continue;
			auto *c = static_cast<ClassStmt *>(s);
			ClassInfo &info = classes[c->name];
			info.parents = c->parents;
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) {
				for (Stmt *m : *body) {
					if (!m)
						continue;
					if (m->type == StmtType::FUNC)
						info.methods.insert(static_cast<FuncStmt *>(m)->name);
				}
				eachStmt(*body, [&](Stmt *m) {
					if (m->type == StmtType::LET)
						info.members.insert(fieldName(static_cast<LetStmt *>(m)->name));
					else if (m->type == StmtType::MULTI_LET)
						for (auto &n : static_cast<MultiLetStmt *>(m)->names)
							info.members.insert(fieldName(n));
				});
			}
		}
	}
	// members and methods of a class and its ancestors; false when an ancestor is not defined in this file
	bool upMembers(const string &name, std::set<string> &names, int depth = 0) {
		auto it = classes.find(name);
		if (it == classes.end() || depth > 50)
			return false;
		names.insert(it->second.members.begin(), it->second.members.end());
		names.insert(it->second.methods.begin(), it->second.methods.end());
		for (auto &p : it->second.parents)
			if (!upMembers(p, names, depth + 1))
				return false;
		return true;
	}
	bool isMethod(const string &cls, const string &name, int depth = 0) {
		auto it = classes.find(cls);
		if (it == classes.end() || depth > 50)
			return false;
		if (it->second.methods.count(name))
			return true;
		for (auto &p : it->second.parents)
			if (isMethod(p, name, depth + 1))
				return true;
		return false;
	}
	bool isEnumClass(const string &name, int depth = 0) {
		auto it = classes.find(name);
		if (it == classes.end() || depth > 50)
			return false;
		for (auto &p : it->second.parents)
			if (p == "Enum" || isEnumClass(p, depth + 1))
				return true;
		return false;
	}
	bool descends(const string &cls, const string &ancestor, int depth = 0) {
		if (cls == ancestor)
			return true;
		auto it = classes.find(cls);
		if (it == classes.end() || depth > 50)
			return false;
		for (auto &p : it->second.parents)
			if (descends(p, ancestor, depth + 1))
				return true;
		return false;
	}
	// does some class (the class itself, an ancestor or a subclass) declare `name`? sure: false only when the answer is certainly no
	enum class Known { Yes, No, Unsure };
	Known declared(const string &cls, const string &name) {
		std::set<string> names;
		if (!upMembers(cls, names))
			return Known::Unsure;
		if (names.count(name))
			return Known::Yes;
		for (auto &kv : classes)
			if (kv.first != cls && descends(kv.first, cls) && (kv.second.members.count(name) || kv.second.methods.count(name)))
				return Known::Yes; // a subclass declares it
		return Known::No;
	}

	// ---- types ----
	static bool isCollection(ValueType t) {
		return t == ValueType::LIST || t == ValueType::SET || t == ValueType::DICT || t == ValueType::TUPLE || t == ValueType::VECTOR;
	}
	static const char *collectionExample(ValueType t) {
		switch (t) {
		case ValueType::LIST: return "list[int]";
		case ValueType::SET: return "set[int]";
		case ValueType::DICT: return "dict[str, int]";
		case ValueType::TUPLE: return "tuple[int, str]";
		default: return "vector[float]";
		}
	}
	static const char *collectionName(ValueType t) {
		switch (t) {
		case ValueType::LIST: return "list";
		case ValueType::SET: return "set";
		case ValueType::DICT: return "dict";
		case ValueType::TUPLE: return "tuple";
		default: return "vector";
		}
	}
	// one written type: NoType (any) and a collection without element types are not accepted (recursively); `what` names the owner
	void checkType(const TypeSpec *spec, ValueType plainBase, bool havePlain, const string &what, int line, int col, const string &focus) {
		if (!spec) {
			if (!havePlain)
				return;
			if (plainBase == ValueType::NOTYPE)
				notype(what, line, col, focus);
			else if (isCollection(plainBase))
				bare(plainBase, what, line, col, focus);
			return;
		}
		if (spec->isJson || !spec->tvar.empty())
			return; // `json`: its members are fixed
		if (!spec->alts.empty()) {
			for (auto &a : spec->alts)
				checkType(a.get(), ValueType::NOTYPE, false, what, line, col, focus);
			return;
		}
		if (spec->base == ValueType::NOTYPE)
			notype(what, line, col, focus);
		else if (isCollection(spec->base) && spec->args.empty())
			bare(spec->base, what, line, col, focus);
		for (auto &a : spec->args)
			checkType(a.get(), ValueType::NOTYPE, false, what, line, col, focus);
	}
	void notype(const string &what, int line, int col, const string &focus) {
		add("notype-written", "the type of " + what + " is written as NoType, which means any value", line, col, focus, "NoType")
			.helps.push_back("strict files have no `any`: write the real type (`int`, `str`, a class name, `int | None`, ...)");
	}
	void bare(ValueType t, const string &what, int line, int col, const string &focus) {
		add("bare-collection-type", "the type of " + what + " is a bare '" + collectionName(t) + "': it has no element types", line, col, focus, collectionName(t))
			.helps.push_back(string("write the element types, for example `") + collectionExample(t) + "`");
	}
	static bool hasNoneAlt(const TypeSpec *spec) {
		if (!spec || spec->isJson)
			return false;
		for (auto &a : spec->alts)
			if (a->base == ValueType::NONE)
				return true;
		return false;
	}

	// ---- declarations ----
	void untypedLet(const char *kind, const string &what, const string &name, int line, int col, bool hasValue, int eqLine, int eqCol, bool fixHere) {
		Diagnostic &d = add(kind, what + " '" + name + "' has no type", line, col, name, "no type");
		if (hasValue) {
			d.helps.push_back("a strict file fixes the type of every variable: write `" + string("let ") + name + " := value` (the type of the value) or `let " + name + ": T = value`");
			if (fixHere && eqLine > 0) {
				Fix f;
				f.line = eqLine;
				f.col = eqCol;
				f.oldText = "=";
				f.newText = ":=";
				f.what = "fix the type from the value: `let " + name + " := ...`";
				d.fixes.push_back(f);
			}
		} else
			d.helps.push_back("a variable with no value needs a written type: `let " + name + ": int = 0`, or `let " + name + ": int | None = None`");
	}

	void checkLet(LetStmt *l, Ctx &c, bool inForInit) {
		if (inForInit)
			return; // loop variables have no place for a type
		bool typed = l->spec != nullptr || (l->isLocked && l->value) || l->asNarrow; // `as n`: the type comes from the test
		bool field = isSelfField(l->name);
		if (!typed && !(c.enumClass && c.classBody)) {
			bool classLevel = c.classBody;
			const char *kind = (field || classLevel) ? "untyped-field" : (c.topLevel ? "untyped-global" : "untyped-declaration");
			string what = (field || classLevel) ? "field" : (c.topLevel ? "global" : "variable");
			untypedLet(kind, what, l->name, l->line, l->col, l->value != nullptr, l->eqLine, l->eqCol, l->eqLine > 0);
		}
		if (l->spec)
			checkType(l->spec.get(), ValueType::NOTYPE, false, "'" + l->name + "'", l->line, l->col, fieldName(l->name));
		if (hasNoneAlt(l->spec.get()))
			c.noneVars.insert(l->name);
		if (field && c.cls && !c.classBody && !c.inCtor)
			fieldOutside(l->name, l->line, l->col);
		// remember what class a local holds, for `p.extra = 1`
		string cls;
		if (l->spec && l->spec->alts.empty() && l->spec->base == ValueType::INSTANCE)
			cls = l->spec->className;
		else if (!l->spec && l->value && l->value->type == ExprType::CALL) {
			auto *call = static_cast<CallExpr *>(l->value);
			if (!call->callee && classes.count(call->name))
				cls = call->name;
		}
		if (!field)
			c.varClass[l->name] = cls;
	}
	void fieldOutside(const string &name, int line, int col) {
		add("field-outside-constructor", "'let " + name + "' adds a field outside the class body and the constructor", line, col, fieldName(name))
			.helps.push_back("declare the field in the class body (`let " + name + ": T = value` under #public:, #private: or #protected:) or in `__construct__`; assign it here with `" + name + " = value`");
	}
	void checkMultiLet(MultiLetStmt *m, Ctx &c, bool inForInit) {
		bool first = true;
		for (size_t k = 0; k < m->names.size(); k++) {
			const string &name = m->names[k];
			bool field = isSelfField(name);
			bool typed = k < m->specs.size() && m->specs[k];
			if (typed) {
				checkType(m->specs[k].get(), ValueType::NOTYPE, false, "'" + name + "'", m->line, m->col, fieldName(name));
				if (hasNoneAlt(m->specs[k].get()))
					c.noneVars.insert(name);
			}
			if (!inForInit && !typed && !m->unpack) { // `let a, b = pair` unpacks: the types come from the pair, there is no place to write them
				bool hasValue = k < m->values.size() && m->values[k];
				bool locked = m->isLocked && hasValue;
				if (!locked) {
					const char *kind = (field || c.classBody) ? "untyped-field" : (c.topLevel ? "untyped-global" : "untyped-declaration");
					string what = (field || c.classBody) ? "field" : (c.topLevel ? "global" : "variable");
					untypedLet(kind, what, name, m->line, m->col, hasValue, m->eqLine, m->eqCol, first && m->eqLine > 0);
					first = false;
				}
			}
			if (!inForInit && field && c.cls && !c.classBody && !c.inCtor)
				fieldOutside(name, m->line, m->col);
			if (!field)
				c.varClass[name] = "";
		}
	}

	void checkParams(const std::vector<ParamSpec> &params, const string &owner, Ctx &c) {
		for (auto &p : params) {
			string what = "parameter '" + p.name + "' of '" + owner + "'";
			if (!p.written) {
				add("untyped-parameter", what + " has no type", p.line, p.col, p.name, "no type")
					.helps.push_back("write the type after the name: `" + p.name + ": int`; `*rest: int` and `**opts: str` also take one");
			} else
				checkType(p.spec.get(), p.type, true, what, p.line, p.col, p.name);
			if (p.written && hasNoneAlt(p.spec.get()))
				c.noneVars.insert(p.name);
			if (p.written && p.spec && p.spec->alts.empty() && p.spec->base == ValueType::INSTANCE)
				c.varClass[p.name] = p.spec->className;
			else
				c.varClass[p.name] = "";
		}
	}
	void checkReturn(bool written, const std::shared_ptr<TypeSpec> &spec, ValueType type, const string &owner, bool ctor, int line, int col, const string &focus) {
		if (!written && ctor)
			return; // a constructor returns the new object and a destructor nothing: no written type needed
		if (!written) {
			Diagnostic &d = add("missing-return-type", "'" + owner + "' has no return type", line, col, focus, "no return type");
			if (ctor)
				d.helps.push_back("a constructor is written `-> object` (or `-> ClassName`); `-> None` is refused by the VM for a constructor");
			else
				d.helps.push_back("write `-> T` after the parameters; a function that returns nothing is written `-> None`");
			return;
		}
		checkType(spec.get(), type, true, "the result of '" + owner + "'", line, col, focus);
	}

	// ---- walking ----
	void expr(Expr *e, Ctx &c) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::VAR:
			if (static_cast<VarExpr *>(e)->name == "cppCompile")
				cppCompile(e);
			break;
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			expr(b->left, c);
			expr(b->right, c);
			break;
		}
		case ExprType::INC_DEC:
			expr(static_cast<IncDecExpr *>(e)->expr, c);
			break;
		case ExprType::SPREAD:
			expr(static_cast<SpreadExpr *>(e)->expr, c);
			break;
		case ExprType::CALL: {
			auto *call = static_cast<CallExpr *>(e);
			if (!call->callee && call->name == "cppCompile")
				cppCompile(e);
			expr(call->callee, c);
			for (auto *a : call->args)
				expr(a, c);
			break;
		}
		case ExprType::OWNERSHIP:
			expr(static_cast<OwnershipExpr *>(e)->expr, c);
			break;
		case ExprType::TERNARY: {
			auto *t = static_cast<TernaryExpr *>(e);
			expr(t->condition, c);
			expr(t->trueBranch, c);
			expr(t->falseBranch, c);
			break;
		}
		case ExprType::FSTRING:
			for (auto *p : static_cast<FStringExpr *>(e)->parts)
				expr(p, c);
			break;
		case ExprType::COMPREHENSION: {
			auto *ce = static_cast<CompExpr *>(e);
			expr(ce->expression, c);
			expr(ce->valueExpr, c);
			expr(ce->iterable, c);
			expr(ce->filter, c);
			for (auto &cl : ce->rest) {
				expr(cl.iterable, c);
				expr(cl.cond, c);
			}
			break;
		}
		case ExprType::LIST:
			for (auto *x : static_cast<ListExpr *>(e)->elements)
				expr(x, c);
			break;
		case ExprType::INDEX: {
			auto *i = static_cast<IndexExpr *>(e);
			expr(i->base, c);
			expr(i->index, c);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(e);
			expr(m->object, c);
			for (auto *a : m->args)
				expr(a, c);
			break;
		}
		case ExprType::VECTOR:
			for (auto *x : static_cast<VectorExpr *>(e)->elements)
				expr(x, c);
			break;
		case ExprType::LAMBDA: {
			auto *l = static_cast<LambdaExpr *>(e);
			Ctx inner;
			inner.cls = c.cls;
			inner.funcName = "lambda";
			checkParams(l->params, "lambda", inner);
			if (!(l->spawnBody && !l->retWritten))
				checkReturn(l->retWritten, l->returnSpec, l->returnType, "lambda", false, l->line, l->col, "");
			for (auto &p : l->params)
				expr(p.defaultValue, inner);
			block(l->body, inner);
			break;
		}
		case ExprType::RANGE: {
			auto *r = static_cast<RangeExpr *>(e);
			expr(r->start, c);
			expr(r->end, c);
			expr(r->step, c);
			break;
		}
		case ExprType::SET:
			for (auto *x : static_cast<SetExpr *>(e)->elements)
				expr(x, c);
			break;
		case ExprType::TUPLE:
			for (auto *x : static_cast<TupleExpr *>(e)->elements)
				expr(x, c);
			break;
		case ExprType::DICT:
			for (auto &kv : static_cast<DictExpr *>(e)->items) {
				expr(kv.first, c);
				expr(kv.second, c);
			}
			break;
		case ExprType::SLICE: {
			auto *s = static_cast<SliceExpr *>(e);
			expr(s->start, c);
			expr(s->end, c);
			expr(s->step, c);
			break;
		}
		case ExprType::GET:
			expr(static_cast<GetExpr *>(e)->object, c);
			break;
		default:
			break;
		}
	}
	void cppCompile(Expr *e) {
		add("cpp-compile", "'cppCompile' is not available in strict files", e->line, e->col, "cppCompile")
			.helps.push_back("its result has no static type; move the call to a file without `#mode=strict` and import it, once typed foreign functions exist they will replace it");
	}

	void assignTarget(Expr *target, Ctx &c) {
		if (!target || target->type != ExprType::GET)
			return;
		auto *g = static_cast<GetExpr *>(target);
		if (g->object->type != ExprType::VAR)
			return;
		const string &recv = static_cast<VarExpr *>(g->object)->name;
		string cls;
		if ((recv == "self" || recv == "obj") && c.cls)
			cls = c.cls->name;
		else {
			auto it = c.varClass.find(recv);
			if (it != c.varClass.end())
				cls = it->second;
		}
		if (cls.empty() || !classes.count(cls))
			return;
		if (isMethod(cls, g->name)) {
			add("method-assignment", "'" + g->name + "' is a method of '" + cls + "': assigning it replaces the method on this object", target->line, target->col, g->name)
				.helps.push_back("methods cannot be replaced in a strict file; call it, or keep the function in a field declared with a function type");
			return;
		}
		if (declared(cls, g->name) == Known::No)
			add("undeclared-field-assignment", "class '" + cls + "' does not declare a field '" + g->name + "': this assignment would add one", target->line, target->col, g->name)
				.helps.push_back("declare it in the class body (`let self." + g->name + ": T = value`) or in the constructor");
	}

	void block(const std::vector<Stmt *> &body, Ctx &c, bool direct = false) {
		(void)direct;
		for (Stmt *s : body)
			stmt(s, c);
	}

	void func(FuncStmt *f, Ctx &outer) {
		Ctx c;
		c.cls = outer.cls;
		c.funcName = f->name;
		c.inCtor = outer.cls && f->name == "__construct__";
		string owner = f->name;
		checkParams(f->params, owner, c);
		checkReturn(f->retWritten, f->returnSpec, f->returnType, owner, outer.cls && (f->name == "__construct__" || f->name == "__destruct__"), f->nameLine ? f->nameLine : f->line, f->nameLine ? f->nameCol : f->col, f->name);
		for (auto &p : f->params)
			expr(p.defaultValue, c);
		block(f->body, c);
	}

	void stmt(Stmt *s, Ctx &c, bool forInit = false) {
		if (!s)
			return;
		bool wasClassBody = c.classBody, wasTop = c.topLevel;
		if (s->type != StmtType::LET && s->type != StmtType::MULTI_LET && s->type != StmtType::FUNC && s->type != StmtType::CLASS)
			c.classBody = c.topLevel = false;
		switch (s->type) {
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			checkLet(l, c, forInit);
			expr(l->value, c);
			break;
		}
		case StmtType::MULTI_LET: {
			auto *m = static_cast<MultiLetStmt *>(s);
			checkMultiLet(m, c, forInit);
			for (auto *v : m->values)
				expr(v, c);
			break;
		}
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			assignTarget(a->target, c);
			if (a->target && a->target->type == ExprType::VAR) // rebinding: the class held before is no longer known
				c.varClass[static_cast<VarExpr *>(a->target)->name] = "";
			expr(a->target, c);
			expr(a->value, c);
			break;
		}
		case StmtType::MULTI_ASSIGN: {
			auto *m = static_cast<MultiAssignStmt *>(s);
			for (auto *t : m->targets) {
				assignTarget(t, c);
				if (t && t->type == ExprType::VAR)
					c.varClass[static_cast<VarExpr *>(t)->name] = "";
				expr(t, c);
			}
			for (auto *v : m->values)
				expr(v, c);
			break;
		}
		case StmtType::FUNC: {
			Ctx inner = c;
			inner.classBody = inner.topLevel = false;
			func(static_cast<FuncStmt *>(s), inner);
			break;
		}
		case StmtType::CLASS: {
			auto *cl = static_cast<ClassStmt *>(s);
			Ctx inner;
			inner.cls = cl;
			inner.classBody = true;
			inner.enumClass = isEnumClass(cl->name);
			for (auto *body : {&cl->publicBody, &cl->privateBody, &cl->protectedBody})
				for (Stmt *m : *body)
					stmt(m, inner);
			break;
		}
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			expr(i->condition, c);
			block(i->body, c);
			for (auto &e : i->elifs) {
				expr(e.first, c);
				block(e.second, c);
			}
			block(i->elseBody, c);
			break;
		}
		case StmtType::WHILE: {
			auto *w = static_cast<WhileStmt *>(s);
			expr(w->condition, c);
			block(w->body, c);
			break;
		}
		case StmtType::DO_WHILE: {
			auto *w = static_cast<DoWhileStmt *>(s);
			block(w->body, c);
			expr(w->condition, c);
			break;
		}
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			for (Stmt *i : f->inits)
				stmt(i, c, true);
			expr(f->condition, c);
			for (Stmt *st : f->steps)
				stmt(st, c, true);
			block(f->body, c);
			break;
		}
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(s);
			for (auto *col : f->collections)
				expr(col, c);
			block(f->body, c);
			break;
		}
		case StmtType::SWITCH: {
			auto *sw = static_cast<SwitchStmt *>(s);
			expr(sw->target, c);
			for (auto &cs : sw->cases) {
				expr(cs.value, c);
				block(cs.body, c);
			}
			block(sw->defaultBody, c);
			break;
		}
		case StmtType::EXPR:
			expr(static_cast<ExprStmt *>(s)->expr, c);
			break;
		case StmtType::ASSERT: {
			auto *a = static_cast<AssertStmt *>(s);
			expr(a->condition, c);
			expr(a->message, c);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			block(t->tryBlock, c);
			for (auto &cb : t->catches)
				block(cb.body, c);
			block(t->elseBlock, c);
			block(t->finallyBlock, c);
			break;
		}
		case StmtType::THROW:
			expr(static_cast<ThrowStmt *>(s)->message, c);
			break;
		case StmtType::RETURN:
			expr(static_cast<ReturnStmt *>(s)->value, c);
			break;
		case StmtType::SKIP:
			expr(static_cast<SkipStmt *>(s)->count, c);
			break;
		case StmtType::DELETE: {
			auto *d = static_cast<DeleteStmt *>(s);
			if (d->target && d->target->type == ExprType::VAR) {
				const string &name = static_cast<VarExpr *>(d->target)->name;
				if (!c.noneVars.count(name))
					add("delete-variable", "'delete " + name + "' leaves the name with no value: a strict variable always has its type", s->line, s->col, name)
						.helps.push_back("declare it `" + name + ": T | None` and assign None to drop its value; `delete xs[i]` and `delete d[k]` stay allowed");
			} else if (d->target && d->target->type == ExprType::GET) {
				auto *g = static_cast<GetExpr *>(d->target);
				add("delete-field", "'delete ." + g->name + "' removes a field: the fields of a strict class are fixed", s->line, s->col, g->name)
					.helps.push_back("assign a neutral value instead, or declare the field `T | None` and assign None");
			}
			expr(d->target, c);
			break;
		}
		default:
			break;
		}
		c.classBody = wasClassBody;
		c.topLevel = wasTop;
	}
};

} // namespace

std::vector<Diagnostic> strictCheck(const std::vector<Stmt *> &program) {
	Checker ck;
	ck.collectClasses(program);
	Ctx top;
	top.topLevel = true;
	for (Stmt *s : program)
		ck.stmt(s, top);
	std::stable_sort(ck.out.begin(), ck.out.end(), [](const Diagnostic &a, const Diagnostic &b) {
		return a.line != b.line ? a.line < b.line : a.col < b.col;
	});
	return ck.out;
}

// Marks what starts a task that has a result type: `spawn f(x)`, `spawn<<>>: {...}`, `Thread.start(f)`. In the body of a generic function no expression has a type (only its
// instances are checked): there every start is marked, and `__task_result` (src/conc.cpp) looks at the function that was started.
static void markTasks(const std::vector<Stmt *> &body) {
	sw::visitStmts(body, [](Stmt *s) {
		if (s->type == StmtType::FUNC) markTasks(static_cast<FuncStmt *>(s)->body);
		if (s->type == StmtType::CLASS) for (auto *b : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->privateBody, &static_cast<ClassStmt *>(s)->protectedBody}) markTasks(*b);
	}, [](Expr *e) {
		if (e->type == ExprType::LAMBDA) markTasks(static_cast<LambdaExpr *>(e)->body);
		bool starts = false;
		if (e->type == ExprType::CALL) {
			const std::string &n = static_cast<CallExpr *>(e)->name;
			starts = (n.compare(0, 7, "__spawn") == 0 && n.find("detached") == std::string::npos) || n == "__thread_block";
		} else if (e->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(e);
			starts = m->method == "start" && m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name == "Thread";
		}
		e->startsTask = starts && (!e->sty || (e->sty->k == TK::Class && (e->sty->name == "task" || e->sty->name == "thread") && !e->sty->args.empty() && e->sty->args[0]->k != TK::None));
	});
}

std::vector<Diagnostic> strictCheckAll(const std::vector<Stmt *> &program, const StrictOptions &opts) {
	std::vector<Diagnostic> all = strictCheck(program);
	size_t n1 = all.size();
	for (auto &d : strictTypeCheck(program, opts)) {
		bool dup = false; // S1 and S2 both see a store to an undeclared field or a method on some receivers: report it once
		for (size_t i = 0; i < n1; i++)
			dup = dup || (all[i].kind == d.kind && all[i].line == d.line && all[i].col == d.col);
		if (!dup)
			all.push_back(std::move(d));
	}
	std::stable_sort(all.begin(), all.end(), [](const Diagnostic &a, const Diagnostic &b) {
		return a.line != b.line ? a.line < b.line : a.col < b.col;
	});
	if (all.empty()) markTasks(program);
	return all;
}

std::vector<Diagnostic> pragmaDiagnostics(const std::vector<LangError> &errors) {
	std::vector<Diagnostic> r;
	r.reserve(errors.size());
	for (const auto &e : errors)
		r.push_back(toDiagnostic(e, false));
	return r;
}

std::vector<Diagnostic> moduleDiagnostics(const PragmaInfo &pragma, const std::vector<Stmt *> &program, const std::string &file) {
	std::vector<Diagnostic> r;
	if (!pragma.module)
		return r;
	auto add = [&](const char *kind, const std::string &title, int line, int col, const std::string &help) {
		Diagnostic d;
		d.kind = kind;
		d.title = title;
		d.line = line;
		d.col = col;
		d.helps.push_back(help);
		r.push_back(d);
	};
	for (Stmt *s : program)
		if (s && s->type == StmtType::FUNC && static_cast<FuncStmt *>(s)->name == "main")
			add("module-main", "a module has no main()", s->line, s->col, "main() belongs to the program that imports this module; rename it, or remove `#module` if this file is a program");
	if (!pragma.moduleName.empty()) {
		std::string stem = file;
		size_t slash = stem.find_last_of("/\\");
		if (slash != std::string::npos)
			stem = stem.substr(slash + 1);
		if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".ymm") == 0)
			stem.resize(stem.size() - 4);
		if (stem != pragma.moduleName)
			add("module-name", "the module is named '" + pragma.moduleName + "' but the file is '" + stem + ".ymm'", pragma.moduleLine, pragma.moduleCol,
				"importers use the file name: write `#module " + stem + "` or just `#module`");
	}
	return r;
}

LangError strictToError(const std::vector<Diagnostic> &diags) {
	const Diagnostic &d = diags.front();
	LangError e(d.kind, d.title, 0, d.line, d.col);
	e.label = d.label;
	e.helps = d.helps;
	e.notes = d.notes;
	e.fixes = d.fixes;
	if (diags.size() > 1)
		e.notes.push_back("this module has " + std::to_string(diags.size() - 1) + " more strict-mode error" + (diags.size() == 2 ? "" : "s") + " (run it as the main file to see them all)");
	return e;
}
