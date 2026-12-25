// Built-in classes visible to programs: Error and its whole hierarchy, and Enum.
// They are ordinary classes, so programs inherit from them with the usual `inherits` syntax.
#include "ylang/vm.hpp"
#include <unordered_map>

namespace {
ClassObject *asClass(const Value &v) {
	return v.type == ValueType::CLASS ? static_cast<ClassObject *>(v.ref.get()) : nullptr;
}
InstanceObject *asInstance(const Value &v) {
	return v.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(v.ref.get()) : nullptr;
}
void addNative(ClassObject *cls, const string &name, NativeFunc f) {
	cls->methods[name] = {Value::Native(std::move(f)), AccessLevel::PUBLIC};
	g_classEpoch++;
}
// the code of the nearest built-in error class in the instance's ancestry
long long defaultCode(ClassObject *cls) {
	for (auto *c : cls->mro)
		if (const ErrorTypeInfo *info = findErrorType(c->name))
			return info->code;
	return -1000000;
}
string fieldText(InstanceObject *inst, const string &name) {
	auto it = inst->fields.find(name);
	if (it == inst->fields.end() || it->second.type == ValueType::NOTYPE)
		return "";
	return it->second.type == ValueType::STRING ? it->second.asString() : valueToString(it->second);
}

void setupError(ClassObject *err) {
	// Error(message = "", code = <the built-in code>): also reachable through super().__construct__
	addNative(err, "__construct__", [](const std::vector<Value> &argsIn, int l, int c) -> Value {
		InstanceObject *self = argsIn.empty() ? nullptr : asInstance(argsIn[0]);
		if (!self)
			throw TypeError("Error.__construct__ needs an instance", l, c);
		// keyword arguments arrive as a trailing pack: message= and code= fill the positions
		std::vector<Value> args = argsIn;
		std::vector<std::pair<Value, Value>> pairs;
		while (args.size() > 2 && args.back().type == ValueType::PAIRED && !static_cast<PairedObject *>(args.back().ref.get())->plain) {
			auto &more = static_cast<PairedObject *>(args.back().ref.get())->pairs;
			pairs.insert(pairs.begin(), more.begin(), more.end());
			args.pop_back();
		}
		if (!pairs.empty()) {
			Value kwMsg, kwCode;
			bool hasMsg = false, hasCode = false;
			for (auto &kv : pairs) {
				string k = kv.first.type == ValueType::STRING ? kv.first.asString() : "";
				if (k == "message" && args.size() < 3 && !hasMsg)
					kwMsg = kv.second, hasMsg = true;
				else if (k == "code" && args.size() < 4 && !hasCode)
					kwCode = kv.second, hasCode = true;
				else if (k == "message" || k == "code")
					throw TooManyArgumentsError("Error() got '" + k + "' twice", l, c);
				else
					throw UnknownArgumentError("Unknown keyword argument '" + k + "' for Error (use message= or code=)", l, c);
			}
			if (hasMsg)
				args.push_back(kwMsg);
			if (hasCode) {
				if (args.size() < 3)
					args.push_back(Value::String(""));
				args.push_back(kwCode);
			}
		}
		if (args.size() > 4)
			throw TooManyArgumentsError("Error(message, code) takes at most 2 arguments, got " + std::to_string(args.size() - 2), l, c);
		// a field the class declared with a default (`let self.code: int = 7`) already holds it: only an argument replaces it
		auto has = [&](const char *f) { return self->fields.count(f) != 0; };
		if (args.size() > 2 || !has("message")) {
			Value msg = args.size() > 2 ? args[2] : Value::String("");
			if (msg.type != ValueType::STRING)
				msg = Value::String(valueToString(msg));
			self->fields["message"] = ownString(msg); // never the program's literal: `e.message.upper()` changes the field
		}
		if (!has("line")) // set when the error is thrown
			self->fields["line"] = Value::Int(0);
		if (!has("col"))
			self->fields["col"] = Value::Int(0);
		if (args.size() > 3) {
			if (args[3].type != ValueType::INT)
				throw TypeError("an error code must be an int, got " + valueToString(args[3]), l, c);
			self->fields["code"] = args[3];
		} else if (!has("code"))
			self->fields["code"] = Value::Int(defaultCode(self->klass));
		return args[0];
	});
	auto display = [](const std::vector<Value> &args, int, int) -> Value {
		InstanceObject *self = args.empty() ? nullptr : asInstance(args[0]);
		if (!self)
			return Value::String("<class 'Error'>");
		string msg = fieldText(self, "message");
		return Value::String(msg.empty() ? self->klass->name : self->klass->name + ": " + msg);
	};
	addNative(err, "__display__", display);
	addNative(err, "__inspect__", display);
}

// enum members: the public static fields of the class and its enum parents, in declaration order
std::vector<std::pair<string, Value>> enumMembers(ClassObject *cls) {
	std::vector<std::pair<string, Value>> out;
	for (auto it = cls->mro.rbegin(); it != cls->mro.rend(); ++it) {
		for (const auto &name : (*it)->staticOrder) {
			auto acc = (*it)->fieldAccess.find(name);
			auto val = (*it)->staticFields.find(name);
			if (val == (*it)->staticFields.end() || (acc != (*it)->fieldAccess.end() && acc->second != AccessLevel::PUBLIC))
				continue;
			if (val->second.type == ValueType::FUNCTION || val->second.type == ValueType::NATIVE_FUNCTION)
				continue;
			out.emplace_back(name, val->second);
		}
	}
	return out;
}
ClassObject *enumReceiver(const std::vector<Value> &args, const char *method, int l, int c) {
	ClassObject *cls = args.size() > 1 ? asClass(args[1]) : nullptr;
	if (!cls)
		throw TypeError(string("Enum.") + method + "() is called on an enum class, like Color." + method + "()", l, c);
	return cls;
}
void expectArgs(const std::vector<Value> &args, size_t n, const char *method, int l, int c) {
	if (args.size() - 2 < n)
		throw MissingArgumentError(string("Enum.") + method + "() needs " + std::to_string(n) + " argument" + (n == 1 ? "" : "s"), l, c);
	if (args.size() - 2 > n)
		throw TooManyArgumentsError(string("Enum.") + method + "() takes " + std::to_string(n) + " argument" + (n == 1 ? "" : "s"), l, c);
}

void setupEnum(ClassObject *en) {
	addNative(en, "names", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 0, "names", l, c);
		std::vector<Value> out;
		for (auto &m : enumMembers(enumReceiver(args, "names", l, c)))
			out.push_back(Value::String(m.first));
		return Value::List(out);
	});
	addNative(en, "values", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 0, "values", l, c);
		std::vector<Value> out;
		for (auto &m : enumMembers(enumReceiver(args, "values", l, c)))
			out.push_back(m.second);
		return Value::List(out);
	});
	addNative(en, "items", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 0, "items", l, c);
		std::vector<Value> out;
		for (auto &m : enumMembers(enumReceiver(args, "items", l, c)))
			out.push_back(Value::Tuple({Value::String(m.first), m.second}));
		return Value::List(out);
	});
	addNative(en, "count", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 0, "count", l, c);
		return Value::Int((long long)enumMembers(enumReceiver(args, "count", l, c)).size());
	});
	addNative(en, "name", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 1, "name", l, c);
		ClassObject *cls = enumReceiver(args, "name", l, c);
		for (auto &m : enumMembers(cls))
			if (m.second.strictEquals(args[2]))
				return Value::String(m.first);
		throw KeyError(cls->name + " has no member with value " + valueToString(args[2]), l, c);
	});
	addNative(en, "value", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 1, "value", l, c);
		ClassObject *cls = enumReceiver(args, "value", l, c);
		string want = valueToString(args[2]);
		for (auto &m : enumMembers(cls))
			if (m.first == want)
				return m.second;
		throw KeyError(cls->name + " has no member named '" + want + "'", l, c);
	});
	addNative(en, "has", [](const std::vector<Value> &args, int l, int c) -> Value {
		expectArgs(args, 1, "has", l, c);
		for (auto &m : enumMembers(enumReceiver(args, "has", l, c)))
			if (m.second.strictEquals(args[2]))
				return Value::Bool(true);
		return Value::Bool(false);
	});
}

struct Registry {
	std::unordered_map<string, Value> classes;
	std::vector<string> order;
	Registry() {
		for (const auto &info : builtinErrorTypes()) {
			Value cls = Value::Class(info.name);
			ClassObject *obj = asClass(cls);
			if (*info.parent) {
				obj->parents.push_back(classes.at(info.parent));
				obj->computeMRO();
			} else
				setupError(obj);
			obj->isErrorClass = true;
			obj->staticFields["code"] = Value::Int(info.code, false, true);
			obj->staticOrder.push_back("code");
			g_classEpoch++;
			classes[info.name] = cls;
			order.push_back(info.name);
		}
		Value en = Value::Class("Enum");
		setupEnum(asClass(en));
		classes["Enum"] = en;
		order.push_back("Enum");
	}
};
Registry &registry() {
	static Registry r;
	return r;
}
} // namespace

// a fresh error object has an empty message and its class's code even if its constructor never calls super().__construct__
void initErrorFields(InstanceObject *inst) {
	inst->fields["message"] = Value::String("");
	inst->fields["code"] = Value::Int(defaultCode(inst->klass));
	inst->fields["line"] = Value::Int(0); // set when thrown; 0 before, like a built-in unthrown error
	inst->fields["col"] = Value::Int(0);
}

ClassObject *builtinClass(const string &name) {
	auto &r = registry();
	auto it = r.classes.find(name);
	return it == r.classes.end() ? nullptr : asClass(it->second);
}

void registerBuiltinClasses(Env &env) {
	auto &r = registry();
	for (const auto &name : r.order)
		if (!env.exists(name))
			env.set(name, r.classes[name], true);
}

void markBuiltinClasses(VM &vm) {
	for (auto &kv : registry().classes)
		vm.markValue(kv.second);
}

bool classIsA(ClassObject *cls, const string &ancestor) {
	if (!cls)
		return false;
	for (auto *c : cls->mro)
		if (c->name == ancestor)
			return true;
	return false;
}

// `x: Color` (an enum name used as a type): is v the value of one of Color's public members (inherited ones included)?
// O(1): members are indexed per class and the index is rebuilt only when some class has changed (g_classEpoch).
bool enumFitsValue(ClassObject *cls, const Value &v) {
	if (!cls || cls->mro.size() < 2 || !classIsA(cls, "Enum"))
		return false;
	struct Index {
		uint64_t epoch = 0;
		std::unordered_set<long long> ints;
		std::unordered_set<string> strs;
		std::vector<Value> others; // floats, bools, None, lists...: compared with ===
	};
	static std::unordered_map<const ClassObject *, Index> indexes;
	Index &ix = indexes[cls];
	if (ix.epoch != g_classEpoch) {
		ix = Index();
		ix.epoch = g_classEpoch;
		for (auto &m : enumMembers(cls)) {
			if (m.second.type == ValueType::INT)
				ix.ints.insert(m.second.iVal);
			else if (m.second.type == ValueType::STRING)
				ix.strs.insert(m.second.asString());
			else
				ix.others.push_back(m.second);
		}
	}
	if (v.type == ValueType::INT)
		return ix.ints.count(v.iVal) != 0;
	if (v.type == ValueType::STRING)
		return ix.strs.count(v.asString()) != 0;
	for (auto &o : ix.others)
		if (o.strictEquals(v))
			return true;
	return false;
}

Value errorInstance(const LangError &e) {
	if (e.payload && e.payload->type == ValueType::INSTANCE)
		return Value::FromExisting(e.payload, ValueType::INSTANCE);
	ClassObject *cls = builtinClass(e.type);
	if (!cls || !classIsA(cls, "Error"))
		cls = builtinClass("Error");
	Value inst;
	inst.type = ValueType::INSTANCE;
	auto obj = std::make_shared<InstanceObject>(cls);
	obj->fields["message"] = Value::String(e.message);
	obj->fields["code"] = Value::Int(e.code);
	obj->fields["line"] = Value::Int(e.line);
	obj->fields["col"] = Value::Int(e.col);
	inst.ref = obj;
	return inst;
}

bool errorValueMatches(const Value &err, const string &catchType) {
	if (catchType == "Error")
		return !(err.type == ValueType::ERROR && errorTypeMatches(static_cast<ErrorObject *>(err.ref.get())->errType, "CancelledError")) && !(asInstance(err) && classIsA(asInstance(err)->klass, "CancelledError"));
	if (InstanceObject *inst = asInstance(err))
		return classIsA(inst->klass, catchType);
	if (err.type == ValueType::ERROR)
		return errorTypeMatches(static_cast<ErrorObject *>(err.ref.get())->errType, catchType);
	return false;
}

// the error `throw v` raises, built without throwing (v is an error value: the caller checked); the VM hands it to its handler directly
bool isThrowableValue(const Value &v) {
	if (v.type == ValueType::ERROR)
		return true;
	InstanceObject *inst = asInstance(v);
	return inst && classIsA(inst->klass, "Error");
}
std::optional<LangError> buildThrownError(const Value &v, int line, int col, bool passThrough) {
	if (v.type == ValueType::ERROR) {
		auto *e = static_cast<ErrorObject *>(v.ref.get());
		return LangError(e->errType, e->message, e->code, e->line, e->col);
	}
	InstanceObject *inst = asInstance(v);
	// a rethrown error keeps where it first happened
	bool rethrown = false;
	auto pos = [&](const char *f, int fallback) {
		auto it = inst->fields.find(f);
		if (it != inst->fields.end() && it->second.type == ValueType::INT && it->second.iVal > 0) {
			rethrown = true;
			return (int)it->second.iVal;
		}
		inst->fields[f] = Value::Int(fallback);
		return fallback;
	};
	int l = pos("line", line), c = pos("col", col);
	auto codeIt = inst->fields.find("code");
	long long code = codeIt != inst->fields.end() && codeIt->second.type == ValueType::INT ? codeIt->second.iVal : defaultCode(inst->klass);
	LangError err(inst->klass->name, fieldText(inst, "message"), code, l, c);
	err.payload = v.ref;
	err.rethrown = rethrown && !passThrough;
	for (auto *c2 : inst->klass->mro)
		err.lineage.push_back(c2->name);
	return err;
}

void throwErrorValue(const Value &v, int line, int col, bool passThrough) {
	{
		if (!isThrowableValue(v)) {
			string what = v.type == ValueType::CLASS ? "the class " + static_cast<ClassObject *>(v.ref.get())->name : valueToString(v);
			throw TypeError("only errors can be thrown, got " + what, line, col)
				.help("throw an instance of a class that inherits Error, e.g. `throw ValueError(\"bad input\")` or `throw ValueError, \"bad input\"`");
		}
	}
	throw *buildThrownError(v, line, col, passThrough);
}
