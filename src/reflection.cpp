// Read-only views of a class or instance: __function_names__, __variable_names__, __variable_pairs__, __parents__.
// Everything is built on demand (so it is current when read) and marked const; `$` makes a mutable copy.
#include "ylang/vm.hpp"
#include <algorithm>

namespace {
const char *accessKey(AccessLevel a) {
	return a == AccessLevel::PRIVATE ? "private" : a == AccessLevel::PROTECTED ? "protected" : "public";
}
// the access a field was declared with: the nearest class in the MRO that declares it, default public
AccessLevel fieldAccess(ClassObject *cls, const string &name) {
	for (auto *c : cls->mro) {
		auto it = c->fieldAccess.find(name);
		if (it != c->fieldAccess.end())
			return it->second;
	}
	return AccessLevel::PUBLIC;
}
Value constant(Value v) {
	v.isConst = true;
	return v;
}
Value nameList(std::vector<string> names) {
	std::sort(names.begin(), names.end());
	std::vector<Value> out;
	out.reserve(names.size());
	for (auto &n : names)
		out.push_back(Value::String(n, false, true));
	return constant(Value::List(out, false, true));
}
Value constDict(ValueMap m) { return constant(Value::Dict(m)); }
Value byAccess(const std::vector<string> (&groups)[3], Value (*make)(std::vector<string>)) {
	ValueMap m;
	for (int a = 0; a < 3; a++)
		m[Value::String(accessKey((AccessLevel)a))] = make(groups[a]);
	return constDict(m);
}
} // namespace

bool isReflectionName(const string &name) {
	static const std::unordered_set<string> names = {"__function_names__", "__variable_names__", "__variable_pairs__", "__parents__", "__class_name__", "__mro__", "__var_count__", "__var_names__", "__ordered_var_names__", "__ordered_var_pairs__",
		"__var_values__", "__var_pairs__", "__var_reverse_pairs__", "__function_count__", "__all_count__", "__all_names__"};
	return names.count(name) > 0;
}

bool reflectProperty(const Value &target, const string &name, Value &out) {
	if (name != "__function_names__" && name != "__variable_names__" && name != "__variable_pairs__" && name != "__parents__" && name != "__class_name__")
		return false;
	Value obj = target;
	while (obj.type == ValueType::REFERENCE && obj.get_ptr_safe())
		obj = *obj.get_ptr_safe();
	InstanceObject *inst = obj.type == ValueType::INSTANCE ? static_cast<InstanceObject *>(obj.ref.get()) : nullptr;
	ClassObject *cls = inst ? inst->klass : obj.type == ValueType::CLASS ? static_cast<ClassObject *>(obj.ref.get()) : nullptr;
	if (!cls)
		return false;

	if (name == "__class_name__") {
		out = Value::String(cls->name, false, true);
		return true;
	}
	if (name == "__parents__") {
		std::vector<Value> parents;
		parents.reserve(cls->parents.size());
		for (auto &p : cls->parents)
			parents.push_back(Value::String(static_cast<ClassObject *>(p.ref.get())->name, false, true));
		out = constant(Value::Tuple(parents));
		return true;
	}
	if (name == "__function_names__") { // methods along the MRO; an override hides the inherited one
		std::vector<string> groups[3];
		std::unordered_set<string> seen;
		for (auto *c : cls->mro)
			for (auto &kv : c->methods)
				if (kv.first != "__fields__" && seen.insert(kv.first).second)
					groups[(int)kv.second.access].push_back(kv.first);
		out = byAccess(groups, nameList);
		return true;
	}

	// variables: {access: {"instance": ..., "class": ...}}; pairs hold const references, so values stay current
	bool pairs = name == "__variable_pairs__";
	ValueMap perAccess[3][2]; // [access][0 instance, 1 class]
	std::vector<string> names[3][2];
	auto add = [&](int which, const string &n, Value ref) {
		int a = (int)fieldAccess(cls, n);
		if (pairs)
			perAccess[a][which][Value::String(n)] = constant(ref);
		else
			names[a][which].push_back(n);
	};
	if (inst) {
		auto owner = std::static_pointer_cast<InstanceObject>(obj.ref);
		for (auto &kv : orderedFields(inst))
			if (kv.second.type != ValueType::NOTYPE) // a deleted field reads as NoType and is gone
				add(0, kv.first, pairs ? Value::FromExisting(std::make_shared<PropRefObject>(owner, kv.first), ValueType::REFERENCE) : Value());
	}
	std::unordered_set<string> seen;
	for (auto *c : cls->mro)
		for (auto &kv : c->staticFields)
			if (kv.second.type != ValueType::NOTYPE && seen.insert(kv.first).second) {
				Value ref;
				if (pairs) // the class owns the field; a non-owning handle is safe because cls keeps its MRO alive
					ref = Value::Reference(&kv.second, c == cls && obj.type == ValueType::CLASS ? obj.ref : std::shared_ptr<HeapObject>(c, [](HeapObject *) {}));
				add(1, kv.first, ref);
			}
	ValueMap result;
	for (int a = 0; a < 3; a++) {
		ValueMap split;
		for (int w = 0; w < 2; w++)
			split[Value::String(w ? "class" : "instance")] = pairs ? constDict(perAccess[a][w]) : nameList(names[a][w]);
		result[Value::String(accessKey((AccessLevel)a))] = constDict(split);
	}
	out = constDict(result);
	return true;
}

std::vector<std::pair<string, Value>> orderedFields(const InstanceObject *inst) {
	std::unordered_map<string, size_t> rank;
	for (auto it = inst->klass->mro.rbegin(); it != inst->klass->mro.rend(); ++it)
		for (const string &n : (*it)->fieldOrder)
			rank.emplace(n, rank.size());
	std::vector<std::pair<string, Value>> r(inst->fields.begin(), inst->fields.end());
	for (auto &kv : r) kv.second = weakResolve(kv.second); // a weak field reads as its object, or None once that is gone
	auto key = [&](const string &n) { auto f = rank.find(n); return f == rank.end() ? rank.size() : f->second; };
	std::sort(r.begin(), r.end(), [&](const auto &a, const auto &b) { size_t x = key(a.first), y = key(b.first); return x != y ? x < y : a.first < b.first; });
	return r;
}
