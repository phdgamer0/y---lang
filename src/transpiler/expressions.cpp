#include "internal.hpp"
#include "ylang/type_test.hpp"

// D149: `x is in [1, 2, 3]` (a list, set or tuple literal of plain constants) is a temporary nobody can observe: built once into a function-local static
static std::string testTag(VarExpr *v) { return v->isSpec ? v->isSpec->str() : v->name; } // `x is list[int]`: the text of the whole type

static bool constMembership(Expr *e) {
	if (!e || (e->type != ExprType::LIST && e->type != ExprType::SET && e->type != ExprType::TUPLE)) return false;
	const std::vector<Expr *> &els = e->type == ExprType::LIST ? static_cast<ListExpr *>(e)->elements : e->type == ExprType::SET ? static_cast<SetExpr *>(e)->elements : static_cast<TupleExpr *>(e)->elements;
	for (Expr *x : els) {
		if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS && static_cast<BinExpr *>(x)->right) x = static_cast<BinExpr *>(x)->right;
		if (!((x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->fw) || x->type == ExprType::STRING || x->type == ExprType::BOOL)) return false;
	}
	return true;
}

std::string CppTranspiler::transpileExprRaw(Expr *e) {
	g_curTranspiler = this;
	if (!e)
		return "Value::None()";

	switch (e->type) {
	case ExprType::NUMBER: {
		auto num = static_cast<NumberExpr *>(e);
		if (num->isFloat) {
			if (!num->raw.empty())
				return "Value::Float(" + num->raw + ")";
			return "Value::Float(" + to_string(num->val) + ")";
		} else {
			if (!num->raw.empty()) {
				try {
					std::stoll(num->raw);
					return "Value::Int(" + num->raw + "LL)";
				} catch (...) {
					return "Value::BigInt(\"" + num->raw + "\")";
				}
			}
			return "Value::Int(" + to_string((long long)num->val) + "LL)";
		}
	}
	case ExprType::BYTES_LIT:
		unsupportedAt("a bytes literal `b\"...\"` (the old native backend has no packed bytes type; a `#mode=strict` file can use it natively when it only reads it)", e->line, e->col);
		return "Value::None()";
	case ExprType::STRING: {
		auto str = static_cast<StringExpr *>(e);
		return "Value::String(" + cppStr(str->val) + ")";
	}
	case ExprType::BOOL: {
		auto b = static_cast<BoolExpr *>(e);
		return string("Value::Bool(") + (b->value ? "true" : "false") + ")";
	}
	case ExprType::VAR: {
		auto v = static_cast<VarExpr *>(e);
		if (v->name == "self") methodUsesSelf = true;
		if (v->name == "\x01L") return "_sl"; // operand temporaries of a sequenced operator
		if (v->name == "\x01R") return "_sr";
		if (auto *nv = lookupNativeVar(v->name)) {
			const std::string &cpp = nv->cppName.empty() ? v->name : nv->cppName;
			return nv->cppType == "Value" ? "__y_rd(" + cpp + ")" : cpp;
		}
		auto *cs = lookupConst(v->name);
		if (cs) {
			if (cs->type == ConstType::STRING) {
				return "Value::String(" + cs->cppName + ")";
			}
			return cs->cppName;
		}
		if (v->name == "None" && !g_globalNames.count("None") && !g_fnNames.count("None"))
			return "Value::None()"; // the VM's None literal carries no const flag (the global does)
		// Dynamic variable lookup
		return "__y_get_site(__y_site<__COUNTER__>(), current_env, \"" + v->name + "\")";
	}
	case ExprType::CALL: {
		auto call = static_cast<CallExpr *>(e);
		bool hasSpread = false;
		for (Expr *a : call->args)
			hasSpread |= a && a->type == ExprType::SPREAD;
		if (call->name == "super") { // the next class in the MRO of the method's object
			VarExpr selfVar("self"), objVar("obj");
			std::string op = newOp("OP_SUPER", 0, "", "", e->line, e->col);
			const bool wasUsingSelf = methodUsesSelf; // `super()` names self only for the runtime: the VM's compiler does not count it, so `Cls.m()` with super() still runs
			std::string selfText = inMethod() ? "__y_val(" + transpileExpr(&selfVar) + ")" : std::string("Value::None()");
			methodUsesSelf = wasUsingSelf;
			return "__y_super(" + op + ", " + selfText + ", " + (inMethod() ? "__y_val(" + transpileExpr(&objVar) + ")" : std::string("Value::None()")) + ")";
		}
		auto it = (call->callee || hasSpread) ? userFunctions.end() : findUserFn(call->name);
		if (it != userFunctions.end()) { // a default that is not a literal runs in the callee's scope (it may use earlier parameters): the VM's binder does it
				if (genericUserCall(this, call)) it = userFunctions.end();
		}
		if (it != userFunctions.end()) {
			const auto &info = it->second;
			std::string targetFunc = info.cppName;

			// Separate positional and keyword arguments
			std::vector<Expr *> posArgs;
			std::vector<CopyMode> posModes;
			std::vector<std::pair<std::string, Expr *>> kwArgs;
			std::set<const Expr *> unmarked; // arguments that become references only because the parameter is `@x`
			std::vector<int> posSrc, kwSrc; // the index in the call's argument list of every positional / keyword argument (source order)
			for (size_t i = 0; i < call->args.size(); i++) {
				Expr *arg = call->args[i];
				CopyMode mode = (i < call->modes.size()) ? call->modes[i] : CopyMode::SHALLOW;
				// the callee declared this parameter `@x`: bind a reference even though the call site has no `@` (as the VM's compiler does)
				if (mode == CopyMode::SHALLOW && i < info.params.size() && info.params[i].mode == CopyMode::REF && !info.params[i].isVariadic && arg &&
					 (arg->type == ExprType::VAR || arg->type == ExprType::INDEX || arg->type == ExprType::GET)) {
					mode = CopyMode::REF;
					unmarked.insert(arg);
				}
				std::string kwName;
				Expr *kwVal = nullptr;
				if (arg && arg->type == ExprType::BINARY) {
					auto bin = static_cast<BinExpr *>(arg);
					if (bin->op == TokenType::COLON) {
						if (bin->left && bin->left->type == ExprType::STRING) {
							kwName = static_cast<StringExpr *>(bin->left)->val;
							kwVal = bin->right;
						} else if (bin->left && bin->left->type == ExprType::VAR) {
							kwName = static_cast<VarExpr *>(bin->left)->name;
							kwVal = bin->right;
						}
					}
				}
				if (!kwName.empty()) {
					kwArgs.push_back({kwName, kwVal});
					kwSrc.push_back((int)i);
				} else {
					posArgs.push_back(arg);
					posSrc.push_back((int)i);
					posModes.push_back(mode);
				}
			}

			size_t normalParamCount = 0;
			for (const auto &p : info.params) {
				if (!p.isVariadic && !p.isKwargs)
					normalParamCount++;
			}

			std::vector<Expr *> seqExprs(posArgs);
			for (auto &kw : kwArgs)
				seqExprs.push_back(kw.second);
			const bool seqCall = seqNeeded(seqExprs); // the arguments are evaluated in source order, by value
			std::string curParamName;
			CopyMode curParamMode = CopyMode::SHALLOW;
			auto formatArg0 = [&](const std::string &paramType, CopyMode mode, Expr *argExpr) -> std::string {
				// an outer typed store's overflow name (g_ckName) belongs to the outer operator: this argument has its own, the outer one is back after it
				struct CkSave {
					std::string s;
					~CkSave() { g_ckName = s; }
				} ckSave{g_ckName};
				g_ckName.clear();
				// the callee declared the parameter `@x`: a variable / element argument binds a reference even without `@` at the call site
				if (mode == CopyMode::SHALLOW && curParamMode == CopyMode::REF && argExpr &&
					 (argExpr->type == ExprType::VAR || argExpr->type == ExprType::INDEX)) {
					mode = CopyMode::REF;
					unmarked.insert(argExpr);
				}
				// a plain or const parameter binds a copy of a list / dict / set, as in the VM: the function may change the original through another name
				auto byValue = [&]() -> std::string {
					if (!argExpr || argExpr->type == ExprType::LIST || argExpr->type == ExprType::DICT || argExpr->type == ExprType::SET || argExpr->type == ExprType::VECTOR ||
						argExpr->type == ExprType::LAMBDA || argExpr->type == ExprType::NUMBER || argExpr->type == ExprType::BOOL)
						return "__y_val(" + transpileExpr(argExpr) + ")";
					size_t pidx = 0;
					for (size_t k = 0; k < info.params.size(); k++)
						if (info.params[k].name == curParamName)
							pidx = k;
					const std::string isC = pidx < info.params.size() && info.params[pidx].isConst ? ", true" : "";
					bool allSimple = call->args.size() == info.params.size(); // every argument given, each a literal or a variable: evaluating the others cannot run code that writes the list
					for (auto a : call->args)
						allSimple = allSimple && a && (a->type == ExprType::NUMBER || a->type == ExprType::STRING || a->type == ExprType::BOOL || a->type == ExprType::VAR);
					if (allSimple && pidx < info.roParam.size() && info.roParam[pidx]) { // the callee only reads this list: no copy while the built-ins it calls are intact
						std::string names;
						for (auto &n : info.roCalls)
							names += (names.empty() ? "" : ", ") + cppStr(n);
						return "__y_shallow_ro(__y_val(" + transpileExpr(argExpr) + "), {" + names + "}" + isC + ")";
					}
					return "__y_shallow(__y_val(" + transpileExpr(argExpr) + ")" + isC + ")";
				};
				// a typed scalar parameter kept as a Value (the body stores to it): an arithmetic argument is still computed natively, its overflow is the type error naming the parameter
				if (paramType == "Value" && mode == CopyMode::SHALLOW && curParamMode == CopyMode::SHALLOW && argExpr) {
					for (const auto &pp : info.params)
						if (pp.name == curParamName && !pp.isVariadic && !pp.isKwargs && (pp.type == ValueType::INT || pp.type == ValueType::FLOAT || pp.type == ValueType::BOOL)) {
							const std::string nt = getCppType(pp.type, CopyMode::SHALLOW, false, false, false);
							if (exprType(argExpr, true) == nt) {
								if (nt == "long long")
									g_ckName = curParamName;
								std::string nat = emitNative(argExpr, true);
								g_ckName.clear();
								return "__y_val(" + nat + ")";
							}
						}
				}
				// `f(x)` to an @ param passes a copy (only `f(@x)` aliases); bind a temporary that lives for the call
				if (mode != CopyMode::REF && paramType.back() == '&' && paramType.rfind("const ", 0) != 0) {
					if (paramType == "Value&") // a variable that itself is a reference (`for @v`, `let r = @x`) passes that reference on
						if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
							if (auto *nv = lookupNativeVar(v->name)) {
								if (baseCppType(nv->cppType) == "Value" && !nv->cppName.empty())
									return "__y_tmp_lvalue(__y_val(" + nv->cppName + "))";
							} else if (!lookupConst(v->name)) {
								return "__y_tmp_lvalue(__y_arg_val(current_env, \"" + v->name + "\"))";
							}
						}
					std::string conv = paramType == "long long&" ? "__y_arg_int" : paramType == "double&" ? "__y_arg_float" : paramType == "bool&" ? "__y_arg_bool" : paramType == "std::string&" ? "__y_arg_str" : "__y_val";
					return "__y_tmp_lvalue(" + conv + "(" + transpileExpr(argExpr) + (conv == "__y_val" ? "" : ", " + cppStr(curParamName)) + "))";
				}
				if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::INDEX && (paramType == "long long&" || paramType == "double&" || paramType == "bool&")) {
					auto idx = static_cast<IndexExpr *>(argExpr); // @l[i] to a typed `@x: int` parameter: the element itself, type-checked
					return std::string(paramType == "long long&" ? "__y_ref_int" : paramType == "double&" ? "__y_ref_float" : "__y_ref_bool") + "(__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")), " + cppStr(curParamName) + ")";
				}
				if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::GET && (paramType == "long long&" || paramType == "double&" || paramType == "bool&")) {
					auto g = static_cast<GetExpr *>(argExpr); // @obj.f to a typed `@x: int` parameter: the field itself, type-checked
					return std::string(paramType == "long long&" ? "__y_ref_int" : paramType == "double&" ? "__y_ref_float" : "__y_ref_bool") + "(__y_get_prop(" + newOp("OP_REF_PROPERTY", 1, g->name, "", argExpr->line, argExpr->col) + ", __y_val(" + transpileExpr(g->object) + ")), " + cppStr(curParamName) + ")";
				}
				if (paramType == "long long&" || paramType == "const long long&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "long long")
								return transpileExpr(argExpr);
							return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_int_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "double&" || paramType == "const double&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "double")
								return transpileExpr(argExpr);
							return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_float_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "bool&" || paramType == "const bool&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "bool")
								return transpileExpr(argExpr);
							return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_bool_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "const Value&" && mode == CopyMode::SHALLOW && curParamMode == CopyMode::SHALLOW) {
					return byValue();
				} else if (paramType == "Value&" || paramType == "const Value&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (mode == CopyMode::REF && paramType == "Value&" && !(nv->isRef && !nv->isConst))
								return "__y_tmp_lvalue(__y_flagged(__y_val(" + transpileExpr(argExpr) + "), true, false))";
							if (baseCppType(nv->cppType) == "Value")
								return transpileExpr(argExpr);
							return "__y_val(" + transpileExpr(argExpr) + ")";
						} else {
							if (mode != CopyMode::REF && seqCall)
								return "__y_val(__y_env_val_ref(current_env, \"" + v->name + "\"))"; // a later argument may change the variable: the callee gets the value read now
							if (mode == CopyMode::REF)
								if (const SpecInfo *si = findSpec(v->name); si && !si->spec.empty())
									return "__y_tmp_lvalue(" + varRef(v->name) + ")"; // what the callee stores must fit the declared type
							bool noEsc = false; // the callee never lets this reference escape: the raw pointer is safe (see EscWalk)
							if (mode == CopyMode::REF)
								for (size_t k = 0; k < info.params.size() && k < info.refEscapes.size(); k++)
									if (info.params[k].name == curParamName && !info.refEscapes[k])
										noEsc = true;
							return std::string(mode == CopyMode::REF ? (noEsc ? "__y_hooked_ref<true>" : "__y_hooked_ref") : "__y_env_val_ref") + "(current_env, \"" + v->name + "\")"; // `@x` runs __ref__ of an object
						}
					} else if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::INDEX) {
						auto idx = static_cast<IndexExpr *>(argExpr); // @l[i]: the callee aliases the element
						return std::string("__y_tmp_lvalue([&] { return ") + (unmarked.count(argExpr) ? "__y_index_arg" : "__y_index_ref") + "(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")); }())"; // a block of its own: a temporary would hold the list for the whole call, and the reference must die when the callee replaces the list
					} else if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::GET) {
						auto g = static_cast<GetExpr *>(argExpr); // @obj.field: the callee aliases the field
						return "__y_tmp_lvalue([&] { return __y_get_prop(" + newOp("OP_REF_PROPERTY", 1, g->name, "", argExpr->line, argExpr->col) + ", __y_val(" + transpileExpr(g->object) + ")); }())";
					} else {
						return "__y_val(" + transpileExpr(argExpr) + ")";
					}
				} else if (exprType(argExpr, true) == baseCppType(paramType)) {
					// typed param: an overflow is a type error, as in the VM (an int parameter's binding names it: `Type mismatch for 'b': expected int(), got bigint()`)
					if (baseCppType(paramType) == "long long" && !curParamName.empty())
						g_ckName = curParamName;
					std::string nat = emitNative(argExpr, true);
					g_ckName.clear();
					return nat;
				} else if (paramType == "long long" || paramType == "const long long") {
					return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "double" || paramType == "const double") {
					return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "bool" || paramType == "const bool") {
					return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "std::string" || paramType == "const std::string&") {
					return "__y_arg_str(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else {
					if (mode == CopyMode::REF) {
						if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
							return varRef(v->name);
						} else {
							return "__y_val(" + transpileExpr(argExpr) + ")";
						}
					} else if (mode == CopyMode::DEEP) { // a `$p` parameter copies on entry
						return "__y_deep(__y_val(" + transpileExpr(argExpr) + "))";
					} else if (curParamMode == CopyMode::SHALLOW) {
						return byValue();
					} else {
						return "__y_val(" + transpileExpr(argExpr) + ")";
					}
				}
			};

			// a const or type-locked variable passed by value keeps its flags in the callee (the VM's binder does not clear them)
			auto formatArg = [&](const std::string &paramType, CopyMode mode, Expr *argExpr) -> std::string {
				std::string code = formatArg0(paramType, mode, argExpr);
				if (mode == CopyMode::REF || (paramType != "Value" && paramType != "const Value&"))
					return code;
				return flagArg(argExpr, code);
			};
			std::string argsStr;
			std::vector<bool> kwConsumed(kwArgs.size(), false);
			std::vector<std::pair<std::string, int>> pieces; // one C++ argument per parameter, with the source index of the first argument evaluated in it (INT_MAX: only defaults)

			for (size_t i = 0; i < info.params.size(); i++) {
				const auto &p = info.params[i];
				const std::string &paramType = info.paramTypeStrs[i];
				curParamName = p.name;
				curParamMode = p.mode;
				size_t pieceStart = argsStr.size();
				int pieceSrc = INT_MAX;

				if (p.isVariadic) {
					if (posArgs.size() > normalParamCount) pieceSrc = posSrc[normalParamCount];
					if (posArgs.size() > normalParamCount) {
						std::string tupleElems;
						for (size_t j = normalParamCount; j < posArgs.size(); j++) {
							tupleElems += "__y_val(" + transpileExpr(posArgs[j]) + ")";
							if (j < posArgs.size() - 1)
								tupleElems += ", ";
						}
						argsStr += "Value::Tuple({" + tupleElems + "})";
					} else {
						argsStr += "Value::Tuple({})";
					}
				} else if (p.isKwargs) {
					std::string dictElems;
					bool first = true;
					for (size_t j = 0; j < kwArgs.size(); j++) {
						if (!kwConsumed[j]) {
							pieceSrc = std::min(pieceSrc, kwSrc[j]);
							if (!first)
								dictElems += ", ";
							dictElems += "{ Value::String(\"" + kwArgs[j].first + "\"), __y_val(" + transpileExpr(kwArgs[j].second) + ") }";
							first = false;
						}
					}
					argsStr += "Value::Dict({" + dictElems + "})";
				} else {
					if (i < posArgs.size() && !(posArgs[i] && posArgs[i]->type == ExprType::OMIT_MARKER_EXPR)) {
						pieceSrc = posSrc[i];
						argsStr += formatArg(paramType, posModes[i], posArgs[i]);
					} else {
						bool foundKw = false, kwOmit = false;
						for (size_t j = 0; j < kwArgs.size(); j++) {
							if (!kwConsumed[j] && kwArgs[j].first == p.name) {
								kwConsumed[j] = true;
								if (kwArgs[j].second && kwArgs[j].second->type == ExprType::OMIT_MARKER_EXPR) { // `b = omit`: as if not given
									kwOmit = true;
									break;
								}
								pieceSrc = kwSrc[j];
								argsStr += formatArg(paramType, CopyMode::SHALLOW, kwArgs[j].second);
								foundKw = true;
								break;
							}
						}
						if (!foundKw) {
							const bool omitted = kwOmit || (i < posArgs.size() && posArgs[i] && posArgs[i]->type == ExprType::OMIT_MARKER_EXPR); // `omit` for a parameter without a default
							const std::string miss = omitted ? "__y_omitted_arg<" : "__y_missing_arg<";
							if (p.defaultValue) {
								argsStr += formatArg(paramType, CopyMode::SHALLOW, p.defaultValue);
							} else if (paramType == "long long" || paramType == "const long long") {
								argsStr += miss + "long long>(" + cppStr(p.name) + ")";
							} else if (paramType == "double" || paramType == "const double") {
								argsStr += miss + "double>(" + cppStr(p.name) + ")";
							} else if (paramType == "bool" || paramType == "const bool") {
								argsStr += miss + "bool>(" + cppStr(p.name) + ")";
							} else if (paramType == "std::string" || paramType == "const std::string&") {
								argsStr += miss + "std::string>(" + cppStr(p.name) + ")";
							} else {
								argsStr += miss + "Value>(" + cppStr(p.name) + ")";
							}
						}
					}
				}
				pieces.push_back({argsStr.substr(pieceStart), pieceSrc});
				if (i < info.params.size() - 1)
					argsStr += ", ";
			}
			{ // a keyword that fills no parameter (or one already filled by position); with **kwargs only the latter is an error
				for (size_t j = 0; j < kwArgs.size(); j++) {
					if (kwConsumed[j])
						continue;
					bool known = false;
					for (const auto &p : info.params)
						if (p.name == kwArgs[j].first && !p.isVariadic && !p.isKwargs)
							known = true;
					bool dupKw = false; // the same keyword given twice: the VM says so before it binds anything
					for (size_t k = 0; k < j; k++)
						dupKw |= kwArgs[k].first == kwArgs[j].first;
					if (info.kwargsIdx != -1 && !known && !dupKw)
						continue;
					std::string bad = "__y_bad_kw(" + cppStr(call->name) + ", " + cppStr(kwArgs[j].first) + ", " + (dupKw ? "2" : known ? "1" : "0") + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
					return "(" + bad + ", " + targetFunc + "(" + argsStr + "))";
				}
			}
			if (info.variadicIdx == -1 && posArgs.size() > normalParamCount) { // the VM: after the arguments are evaluated
				std::string over = "__y_too_many(" + cppStr(call->name) + ", " + std::to_string(normalParamCount) + ", " + std::to_string(posArgs.size() + kwArgs.size()) + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
				std::string ev;
				for (size_t k = 0; k < posArgs.size(); k++)
					ev += "(void)__y_val(" + transpileExpr(posArgs[k]) + "), ";
				return "(" + ev + over + ", " + targetFunc + "(" + argsStr + "))";
			}
			{ // C++ evaluates the arguments of a call in no fixed order (GCC: last first); the VM goes left to right
				// two typed arguments that can fail (a conversion or an overflow that names its parameter): the first parameter's error is the VM's
				size_t fallible = 0;
				auto isDivLike = [](const std::string &c) { // a division / modulo that can raise "by zero"
					for (const char *m : {"__y_binop(TokenType::MOD", "__y_binop(TokenType::DIV", "__y_binop(TokenType::FLOOR_DIV", "__y_imod(", "__y_ifloordiv(", "__y_fdiv(", "__y_fmod(", "__y_ffloordiv("})
						if (c.find(m) != std::string::npos) return true;
					return false;
				};
				auto keptScalar = [&](size_t k) { // a typed scalar parameter the callee keeps as a Value: it checks on entry, after every argument is evaluated
					return k < info.params.size() && info.paramTypeStrs[k] == "Value" && !info.params[k].isVariadic && !info.params[k].isKwargs && info.params[k].mode == CopyMode::SHALLOW &&
							 (info.params[k].type == ValueType::INT || info.params[k].type == ValueType::FLOAT || info.params[k].type == ValueType::BOOL);
				};
				for (size_t k = 0; k < pieces.size(); k++) {
					const auto &pc = pieces[k];
					if (pc.first.find("__y_arg_") != std::string::npos || pc.first.find("__y_ckn_") != std::string::npos || pc.first.find("__y_wf_") != std::string::npos || pc.first.find("__y_to_int_n(") != std::string::npos || pc.first.find("__y_get_index(") != std::string::npos || isDivLike(pc.first) || (keptScalar(k) && pc.second != INT_MAX))
						fallible++;
				}
				if (seqCall || fallible >= 2) { // (seqCall: a call among them, or two that can raise)
					std::vector<size_t> order(pieces.size()); // evaluate in source order, pass in parameter order
					for (size_t k = 0; k < order.size(); k++) order[k] = k;
					std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return pieces[x].second < pieces[y].second; });
					bool anyDefer = false;
					std::string ord = "[&]() -> decltype(auto) { ", fwd;
					// the VM binds (copies) by-value arguments after all of them are evaluated: a `__y_shallow(x)` / `__y_deep(x)` piece
					// captures x now and copies when the call is made
					std::vector<std::string> wrapFn(pieces.size()), wrapEnd(pieces.size());
					std::vector<bool> byRef(pieces.size());
					for (size_t k : order) {
						std::string code = pieces[k].first;
						for (const char *w : {"__y_shallow(", "__y_deep("}) {
							const size_t n = std::strlen(w);
							if (code.rfind(w, 0) == 0 && code.back() == ')') {
								wrapFn[k] = std::string(w, n - 1);
								code = code.substr(n, code.size() - n - 1);
								static const std::string constMark = ", true"; // the copy for a const parameter
								if (code.size() > constMark.size() && code.compare(code.size() - constMark.size(), constMark.size(), constMark) == 0) {
									code.resize(code.size() - constMark.size());
									wrapEnd[k] = constMark;
								}
								break;
							}
						}
						if (keptScalar(k) && pieces[k].second != INT_MAX && code.find("__y_pre_") == std::string::npos) {
							const ValueType vt = info.params[k].type;
							code = std::string(vt == ValueType::INT ? "__y_pre_int(" : vt == ValueType::FLOAT ? "__y_pre_float(" : "__y_pre_bool(") + "__y_val(" + code + "), " + cppStr(info.params[k].name) + ")";
						}
						// a parameter check that can fail (conversion, overflow naming the parameter) is held back until every argument has been evaluated: the VM binds then
						const std::string &pt = info.paramTypeStrs[k];
						const bool mutableRef = !pt.empty() && pt.back() == '&' && pt.rfind("const ", 0) != 0;
						if (!mutableRef && k < info.params.size() && !info.params[k].isVariadic && !info.params[k].isKwargs && code.rfind("__y_tmp_lvalue(", 0) != 0) {
							// The check must be this argument's own: an error raised while the argument's own calls run is not held back (the VM raises it at once).
							// So the operands of the outermost check (`__y_arg_int(X, "a")`, `__y_ckn_add(L, R, "a")`) are evaluated first into temporaries, in order, outside the
							// guard; only the check itself (conversion or overflow naming the parameter) is held back. (A check nested in an operand is not held back.)
							bool guarded = false;
							std::string wl, wr, c = code;
							while (c.rfind("__y_val(", 0) == 0 && c.back() == ')') {
								wl += "__y_val(";
								wr += ')';
								c = c.substr(8, c.size() - 9);
							}
							bool known = false;
							for (const char *pre : {"__y_arg_", "__y_pre_", "__y_ckn_", "__y_wf_", "__y_to_int_n("})
								known |= c.rfind(pre, 0) == 0;
							const size_t open = c.find('(');
							if (known && open != std::string::npos && c.back() == ')') {
								std::vector<std::string> args; // split at the commas of the outermost parentheses
								int depth = 0;
								char quote = 0;
								std::string cur;
								bool ok = true;
								for (size_t i = open + 1; i + 1 < c.size() && ok; i++) {
									const char ch = c[i];
									if (quote) {
										cur += ch;
										if (ch == '\\' && i + 2 < c.size()) cur += c[++i];
										else if (ch == quote) quote = 0;
										continue;
									}
									if (ch == '"' || ch == '\'') quote = ch;
									else if (ch == '(' || ch == '[' || ch == '{') depth++;
									else if (ch == ')' || ch == ']' || ch == '}') { if (--depth < 0) ok = false; }
									if (ch == ',' && depth == 0 && !quote) {
										args.push_back(cur);
										cur.clear();
										continue;
									}
									cur += ch;
								}
								args.push_back(cur);
								if (ok && depth == 0 && !quote && args.size() >= 2) {
									std::string newArgs;
									for (size_t j = 0; j + 1 < args.size(); j++) {
										const std::string tmp = "_i" + std::to_string(k) + "_" + std::to_string(j);
										// an operand that is itself a check over calls-free operands (`__y_wf_sub(..., "a")` inside `__y_pre_int(...)`) is held back too
										bool inner = false;
										{
											std::string t = args[j];
											const size_t b0 = t.find_first_not_of(' ');
											t = b0 == std::string::npos ? "" : t.substr(b0);
											while (t.rfind("__y_val(", 0) == 0 && t.back() == ')') t = t.substr(8, t.size() - 9);
											for (const char *pre : {"__y_ckn_", "__y_wf_", "__y_to_int_n("})
												inner |= t.rfind(pre, 0) == 0;
											inner = inner && t.find("yf_") == std::string::npos && t.find("__y_call") == std::string::npos && t.find("__y_invoke") == std::string::npos && t.find("__y_pend(") == std::string::npos;
										}
										if (inner) {
											ord += "auto &&" + tmp + " = _df.run(" + std::to_string(k) + ", [&]() -> decltype(auto) { return " + args[j] + "; }); ";
											anyDefer = true;
										} else
											ord += "auto &&" + tmp + " = " + args[j] + "; ";
										newArgs += tmp + ",";
									}
									code = wl + c.substr(0, open + 1) + newArgs + args.back() + ")" + wr;
									guarded = true;
								}
							}
							if (guarded) {
								code = "_df.run(" + std::to_string(k) + ", [&]() -> decltype(auto) { return " + code + "; })";
								anyDefer = true;
							}
						}
						const std::string lv = "__y_tmp_lvalue(";
						if (wrapFn[k].empty() && code.rfind(lv, 0) == 0 && code.back() == ')') { // it names a temporary that must outlive this declaration (`f(@l[0], @l[2])`): hold the temporary, make the lvalue at the call
							byRef[k] = true;
							code = code.substr(lv.size(), code.size() - lv.size() - 1);
						}
						ord += (wrapFn[k].empty() ? "auto &&_o" : "Value _o") + std::to_string(k) + " = " + code + "; ";
					}
					if (anyDefer) ord += "_df.check(); ";
					if (anyDefer) ord.insert(std::string("[&]() -> decltype(auto) { ").size(), "__YDefer _df; ");
					for (size_t k = 0; k < pieces.size(); k++)
						fwd += (k ? ", " : "") + (byRef[k] ? "__y_tmp_lvalue(_o" + std::to_string(k) + ")" : wrapFn[k].empty() ? "std::forward<decltype(_o" + std::to_string(k) + ")>(_o" + std::to_string(k) + ")" : wrapFn[k] + "(std::move(_o" + std::to_string(k) + ")" + wrapEnd[k] + ")");
					if (info.returnTypeStr == "void") ord += targetFunc + "(" + fwd + "); return Value::None(); }()"; // a function without a result gives None
					else ord += "return " + targetFunc + "(" + fwd + "); }()";
					if (programHasDelete)
						return "__y_pend([&]() -> decltype(auto) { return " + ord + "; })";
					return ord;
				}
			}
			if (info.returnTypeStr == "void") { // the value of a call to a function without a result is None
				std::string directCall = targetFunc + "(" + argsStr + ")";
				if (programHasDelete)
					return "__y_pend([&]() -> Value { " + directCall + "; return Value::None(); })";
				return "(" + directCall + ", Value::None())";
			}
			if (programHasDelete) // a local's destructor that failed as the function returned is raised at the call (as OP_RETURN does)
				return "__y_pend([&]() -> decltype(auto) { return " + targetFunc + "(" + argsStr + "); })";
			if (info.ntThrow && e == ntCand) { // the statement is this call, inside a try body: transpileStmt runs it as f<true> and jumps on an error (or puts the plain call back)
				ntCand = nullptr;
				ntNtText = targetFunc + "<true>(" + argsStr + ")";
				ntPlainText = targetFunc + "(" + argsStr + ")";
				return "\x04NTCALL\x05";
			}
			return targetFunc + "(" + argsStr + ")";
		}

		if ((call->name == "isConst" || call->name == "isLocked") && call->args.size() == 1 && call->args[0]->type == ExprType::VAR) {
			auto *nv = lookupNativeVar(static_cast<VarExpr *>(call->args[0])->name);
			if (nv && baseCppType(nv->cppType) != "Value" && !nv->cppType.empty() && !nv->isRef) // a native int / float / bool: both flags are known here
				return std::string("Value::Bool(") + ((call->name == "isConst" ? nv->isConst : nv->isLocked) ? "true" : "false") + ")";
		}
		if ((call->name == "isConst" || call->name == "isLocked") && call->args.size() == 1 && call->args[0]->type == ExprType::VAR &&
			 !lookupNativeVar(static_cast<VarExpr *>(call->args[0])->name)) {
			// the flags live on the variable in the Env (a const variable is also a C++ constant): ask it
			return "__y_var_flag(current_env, " + cppStr(static_cast<VarExpr *>(call->args[0])->name) + ", " + (call->name == "isConst" ? "true" : "false") + ")";
		}
		if (!call->callee && lenBuiltin(this, call))
			return "__y_length_ll(__y_val(" + transpileExpr(call->args[0]) + "))";
		string calleeStr = call->callee ? "__y_val(" + transpileExpr(call->callee) + ")" : "__y_get_site(__y_site<__COUNTER__>(), current_env, \"" + call->name + "\")";
		std::vector<std::string> argCodes;
		for (size_t i = 0; i < call->args.size(); i++) {
			string argsStr;
			CopyMode mode = (i < call->modes.size()) ? call->modes[i] : CopyMode::SHALLOW;
			if (mode == CopyMode::REF) {
				if (auto v = dynamic_cast<VarExpr *>(call->args[i])) {
					argsStr += varRef(v->name);
				} else if (auto idx = dynamic_cast<IndexExpr *>(call->args[i])) {
					argsStr += "[&] { return __y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")); }()";
				} else if (auto g = dynamic_cast<GetExpr *>(call->args[i])) {
					argsStr += "[&] { return __y_get_prop(" + newOp("OP_REF_PROPERTY", 1, g->name, "", e->line, e->col) + ", __y_val(" + transpileExpr(g->object) + ")); }()";
				} else {
					argsStr += "__y_val(" + transpileExpr(call->args[i]) + ")";
				}
			} else if (mode == CopyMode::DEEP) {
				argsStr += "__y_deep(__y_val(" + transpileExpr(call->args[i]) + "))";
			} else if (call->args[i] && call->args[i]->type == ExprType::SPREAD) {
				auto sp = static_cast<SpreadExpr *>(call->args[i]); // `*xs` / `**d`: the elements join the argument list
				argsStr += "__y_spread_marker(" + std::string(sp->isDict ? "2" : "1") + ", __y_val(" + transpileExpr(sp->expr) + "))";
			} else {
				argsStr += flagArg(call->args[i], "__y_val(" + transpileExpr(call->args[i]) + ")");
			}
			argCodes.push_back(argsStr);
		}
		// the VM evaluates the arguments (left to right), then the callee expression. The arguments sit in one braced list (ordered); when the
		// callee is not trivial and an argument can run code, or raise as the callee can, the list is built first, so the callee is read after it
		string argsStr;
		for (size_t i = 0; i < argCodes.size(); i++)
			argsStr += (i ? ", " : "") + argCodes[i];
		std::string seqPre, argList = "{" + argsStr + "}";
		if (call->callee && !trivialOperand(call->callee, false)) {
			if (actsWith(call->callee, call->args)) {
				std::string tmp = getUniqueVar("_qa");
				seqPre = "std::vector<Value> " + tmp + "{" + argsStr + "}; ";
				argList = tmp;
			}
		}
		auto wrapSeq = [&](const std::string &code) { return seqPre.empty() ? code : "[&]() -> Value { " + seqPre + "return " + code + "; }()"; };
		if (hasSpread) { // the VM builds one list of the arguments, then expands it
			std::string spreadOp = inMethod() ? "__y_call_in(" + newOp("OP_CALL", (int)call->args.size() + 1, "", std::to_string(call->args.size()), e->line, e->col) + ", " + calleeStr + ", __y_spread_args(" + argList + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))" : "__y_call(" + calleeStr + ", __y_spread_args(" + argList + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))";
			return wrapSeq(spreadOp);
		}
		// For standard function calls (inside a method a constructor call must see the method's class: private constructors)
		if (inMethod()) {
			std::string op = newOp("OP_CALL", (int)call->args.size() + 1, "", std::to_string(call->args.size()), e->line, e->col);
			return wrapSeq("__y_call_in(" + op + ", " + calleeStr + ", " + argList + ")");
		}
		return wrapSeq("__y_call(" + calleeStr + ", " + argList + ")");
	}
	case ExprType::LAMBDA: {
		auto lambda = static_cast<LambdaExpr *>(e);
		// capture list (ruling 6): the values are taken when the function value is made (held by the C++ lambda), each call binds them as locals
		std::string capInit, capBind;
		if (lambda->hasCaptures) {
			for (const auto &c : lambda->captures)
				if (c.wildcard)
					unsupportedAt("a wildcard capture `<<*>>` / `<<@*>>` / `<<$*>>` (the old native backend does not find the names the body uses; list them, or use a strict-mode file, or run the program with ymm)", e->line, e->col);
			int ci = 0;
			for (const auto &c : lambda->captures) {
				std::string val;
				if (c.mode == CopyMode::REF)
					val = varRef(c.name, "__y_make_ref_keep");
				else {
					VarExpr ve(c.name);
					ve.line = c.line ? c.line : e->line;
					ve.col = c.col ? c.col : e->col;
					std::string rd = "__y_val(" + transpileExpr(&ve) + ")";
					val = c.mode == CopyMode::DEEP ? "__y_deep(" + rd + ")" : "__y_shallow(" + rd + ")";
				}
				capInit += (ci ? ", " : "");
				capInit += val;
				std::string idx = "__cap[" + std::to_string(ci) + "]";
				capBind += c.mode == CopyMode::REF ? "        __y_bind_refparam(current_env, " + cppStr(c.name) + ", " + idx + ", false, " + "__y_ref_const(" + idx + ")" + ");\n"
															  : "        current_env->set(" + cppStr(c.name) + ", " + idx + ", false, false);\n";
				ci++;
			}
		}
		// taken now: a lambda inside a default value or the body must not pick up this definition's name / Env
		const std::string lamName = std::move(pendingLambdaName);
		// a lambda in a top-level function starts in the Env its nested functions share, so it can call them by name (the VM's dynamic scope);
		// \x02 / \x03 are replaced when the function ends: by _nenv / the enclosing lambda's base Env if the function has nested functions, else a fresh Env
		std::string lamEnv = pendingLambdaEnv;
		if (lamEnv.empty())
			lamEnv = !inTopFunc ? "__y_fresh_env()" : funcDepth == 1 ? "\x02" : inSharedLam ? "\x03" : "__y_fresh_env()";
		const bool lamShared = lamEnv == "_nenv" || lamEnv == "\x02" || lamEnv == "\x03";
		const bool oldSharedLam = inSharedLam;
		inSharedLam = lamShared;
		pendingLambdaName.clear();
		pendingLambdaEnv.clear();
		// a FunctionObject (typeof, printing, keyword calls, argument errors as the VM): its binder does defaults, keywords,
		// *args/**kw, copy modes and type checks and hands the bound parameters to the C++ body in order
		string lambdaStr;
		{
			std::string specs;
			for (size_t i = 0; i < lambda->params.size(); i++) {
				const auto &p = lambda->params[i];
				std::string dflt = "nullptr";
				if (p.defaultValue) {
					auto sn = std::move(nativeScopes);
					nativeScopes.clear();
					funcDepth++;
					std::string saved = output;
					dflt = "[__b = current_env](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(lambda->params, i, "__b", 0) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
					output = saved;
					funcDepth--;
					nativeScopes = std::move(sn);
				}
				specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i) + ", " + refMaskStr(lambda->params, 0) + ")";
			}
			lambdaStr = "__y_func(" + cppStr(lamName) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)lambda->returnType) + "), " + (lambda->returnsConst ? "true" : "false") + ", " + (lambda->returnsRef ? "true" : "false") + ", " + "false" /* a cached lambda memoizes below, in its body: the VM's table belongs to the lambda expression, every value made by it shares it */ + std::string(", ") + cppStr(lambda->returnSpec ? lambda->returnSpec->str() : "") + ", [__lam_env = " + lamEnv + (lambda->hasCaptures ? ", __cap = std::vector<Value>{" + capInit + "}" : std::string()) + "](const std::vector<Value>& _a, int, int) mutable -> Value {\n        std::shared_ptr<Env> current_env = __lam_env; // each call opens its Env on the lambda's base Env, not on the Env of the call that is running (a recursion would grow the chain)\n"; // y-- has no closures: a lambda sees its own parameters and the globals
		}
		// a `cached` lambda keeps its results per bound argument list (errors are not kept, a None result is)
		const bool memoLambda = lambda->isCached && !lambda->returnsRef;
		if (memoLambda) {
			lambdaStr += "        static std::unordered_map<std::vector<Value>, Value, VectorHash, VectorEqual> __memo;\n";
			lambdaStr += "        std::vector<Value> _memo_key(_a.begin(), _a.end());\n";
			lambdaStr += "        { auto _hit = __memo.find(_memo_key); if (_hit != __memo.end()) return _hit->second; }\n";
			lambdaStr += "        Value _memo_res = [&]() -> Value {\n";
		}
		lambdaStr += "        __YFrame __y_frame;\n        const size_t __y_env_base = __y_live_envs.size();\n        EnvRestorer env_restorer(current_env);\n"; // a lambda is a call frame of its own in the VM

		constScopes.push_back({});

		for (size_t i = 0; i < lambda->params.size(); i++) {
			const auto &p = lambda->params[i];
			g_fnNames.insert(p.name);
			shadowConst(p.name);
			bool isLocked = (p.type != ValueType::NOTYPE);
			std::string a = "_a[" + std::to_string(i) + "]";
			if (p.isVariadic) {
				lambdaStr += "        current_env->set(\"" + p.name + "\", " + a + ", false, true);\n";
			} else if (p.isKwargs) {
				lambdaStr += "        current_env->set(\"" + p.name + "\", " + a + ", false, " + (p.isConst ? "true" : "false") + ");\n";
			} else if (p.mode == CopyMode::REF) {
				lambdaStr += "        if (" + a + ".type == ValueType::REFERENCE && " + a + ".get_ptr_safe()) {\n";
				lambdaStr += "            __y_bind_refparam(current_env, \"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? std::string("true") : "__y_ref_const(" + a + ")") + ");\n";
				lambdaStr += "        } else {\n";
				lambdaStr += "            current_env->set(\"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				lambdaStr += "        }\n";
			} else {
				lambdaStr += "        __y_bind(current_env, \"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
			}
		}

		lambdaStr += capBind;
		for (const auto &c : lambda->captures) {
			g_fnNames.insert(c.name);
			shadowConst(c.name);
		}
		bool oldReturnsConst = currentFuncReturnsConst;
		bool oldReturnsRef = currentFuncReturnsRef;
		std::string oldNativeReturnType = currentFuncNativeReturnType;
		Expr *oldDefaultRet = currentFuncDefaultRet;
		auto oldNativeScopes = nativeScopes;
		auto oldEnvScopes = envScopeStack; // the lambda has its own Env
		envScopeStack.clear();
		auto oldTries = std::move(tryStack); // a return in the body leaves this function, not the tries around its definition
		tryStack.clear();
		funcDepth++;
		currentFuncReturnsConst = lambda->returnsConst;
		currentFuncReturnsRef = lambda->returnsRef;
		const bool oldTextRet = std::exchange(currentFuncTextRet, false);
		currentFuncNativeReturnType = "Value"; // the generated C++ lambda always returns Value
		currentFuncDefaultRet = lambda->defaultRetArgs.empty() ? nullptr : lambda->defaultRetArgs[0];
		nativeScopes = {{}};
		for (const auto &p : lambda->params)
			bindParam(p);
		for (const auto &c : lambda->captures)
			bindPlain(c.name);

		// Body
		string saved_output = output;
		output = ""; // Temporary redirect

		lambdaBodyDepth++;
		for (auto stmt : lambda->body) {
			transpileStmt(stmt);
		}
		ReturnStmt fallOff(nullptr); // None, or the declared default
		transpileStmt(&fallOff);
		lambdaBodyDepth--;

		string bodyOutput = output;
		output = saved_output; // Restore

		constScopes.pop_back();
		currentFuncReturnsConst = oldReturnsConst;
		currentFuncReturnsRef = oldReturnsRef;
		currentFuncTextRet = oldTextRet;
		currentFuncNativeReturnType = oldNativeReturnType;
		currentFuncDefaultRet = oldDefaultRet;
		nativeScopes = std::move(oldNativeScopes);
		envScopeStack = std::move(oldEnvScopes);
		tryStack = std::move(oldTries);
		funcDepth--;
		inSharedLam = oldSharedLam;

		lambdaStr += bodyOutput;
		if (memoLambda)
			lambdaStr += "        }();\n        __memo[_memo_key] = _memo_res;\n        return _memo_res;\n";
		lambdaStr += "    })";
		return lambdaStr;
	}
	case ExprType::METHOD_CALL: {
		auto mc = static_cast<MethodCallExpr *>(e);
		const bool isStmtCall = stmtCall; // the value of `xs.append(v);` is unused (only the statement's own call, not one in its arguments)
		stmtCall = false;
		string objStr = "__y_val(" + transpileExpr(mc->object) + ")";
		if (mc->object->type == ExprType::VAR) { // a const receiver keeps its flag: a method that may mutate is refused
			const std::string &rn = static_cast<VarExpr *>(mc->object)->name;
			auto *rv = lookupNativeVar(rn);
			if ((rv ? rv->isConst : lookupConst(rn) != nullptr))
				objStr = "__y_const(" + objStr + ")";
		} else if (mc->object->type == ExprType::INDEX || mc->object->type == ExprType::TERNARY) // a piece of a const text
			objStr = constTextCode(mc->object, objStr);
		std::vector<std::string> argCodes;
		bool hasSpread = false;
		for (size_t i = 0; i < mc->args.size(); i++) {
			if (mc->args[i] && mc->args[i]->type == ExprType::SPREAD) { // `o.f(*xs, **d)`: the elements join the argument list
				auto sp = static_cast<SpreadExpr *>(mc->args[i]);
				argCodes.push_back("__y_spread_marker(" + std::string(sp->isDict ? "2" : "1") + ", __y_val(" + transpileExpr(sp->expr) + "))");
				hasSpread = true;
			} else
				argCodes.push_back(flagArg(mc->args[i], "__y_val(" + transpileExpr(mc->args[i]) + ")"));
		}
		// the arguments sit in one braced list (evaluated left to right); the receiver is taken into a temporary before them when an
		// argument can run code, or raise as the receiver can, and the receiver is not trivial
		std::string seqPre;
		if (!trivialOperand(mc->object, false)) {
			if (actsWith(mc->object, mc->args)) {
				std::string tmp = getUniqueVar("_q");
				seqPre = "Value " + tmp + " = " + objStr + "; ";
				objStr = tmp;
			}
		}
		string argsStr;
		for (size_t i = 0; i < argCodes.size(); i++)
			argsStr += (i ? ", " : "") + argCodes[i];
		std::string op = newOp("OP_INVOKE", 1 + (int)mc->args.size(), mc->method, std::to_string(mc->args.size()), e->line, e->col);
		if (mc->method == "append" && mc->args.size() == 1 && !hasSpread && !programHasDelete && mc->object->type == ExprType::VAR && objStr.rfind("__y_val(__y_rd(", 0) == 0 &&
			 objStr.back() == ')' && !hasCall(mc->args[0]) && !hasIncDec(mc->args[0])) { // a list held in a boxed local: no receiver copy, no argument vector
			const std::string recvRef = objStr.substr(8, objStr.size() - 9);
			return std::string(isStmtCall ? "__y_append_stmt(" : "__y_append_val(") + op + ", " + recvRef + ", " + argCodes[0] + ")";
		}
		if (!hasSpread && !programHasDelete && !g_usesPos && mc->args.size() <= 4 && mc->object->type == ExprType::VAR && objStr.rfind("__y_val(__y_rd(", 0) == 0 && objStr.back() == ')' &&
			 [&] { auto *rv = lookupNativeVar(static_cast<VarExpr *>(mc->object)->name); return rv && rv->cppType == "Value" && !rv->isRef && !rv->isConst; }()) {
			// a method called on a local (boxed, so nothing else can rebind it during the call): per-site direct call once the class is known (__y_invoke_d)
			const std::string recvRef = objStr.substr(8, objStr.size() - 9);
			return "__y_invoke_d(" + op + ", __y_dsite<__COUNTER__>(), " + recvRef + ", {" + argsStr + "})";
		}
		const bool tmpRecv = programHasDelete && tempObject(mc->object); // the VM drops a temporary receiver when the call returns
		const std::string recv = tmpRecv ? "_rcv" : objStr;
		std::string inv = hasSpread ? "__y_invoke(" + op + ", " + recv + ", __y_spread_args({" + argsStr + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))" : "__y_invoke(" + op + ", " + recv + ", {" + argsStr + "})";
		if (tmpRecv)
			return "[&]() -> Value { " + seqPre + "Value _rcv = " + objStr + "; Value _r = " + inv + "; _rcv = Value::None(); return _r; }()";
		return seqPre.empty() ? inv : "[&]() -> Value { " + seqPre + "return " + inv + "; }()";
	}
	case ExprType::INDEX: {
		auto idx = static_cast<IndexExpr *>(e);
		string baseStr = "__y_val(" + transpileExpr(idx->base) + ")";
		if (idx->base->type == ExprType::VAR && !mayHaveEffects(idx->index) && baseStr.rfind("__y_val(__y_rd(", 0) == 0)
			baseStr = baseStr.substr(8, baseStr.size() - 9); // a boxed local read in place: nothing can change it before the lookup, so no copy
		string idxStr = operand(idx->index);
		std::vector<std::string> codes{baseStr, idxStr};
		const std::string pre = hoistValues({idx->base, idx->index}, codes); // base, then index
		const std::string get = "__y_get_index(" + codes[0] + ", " + codes[1] + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
		return pre.empty() ? get : "[&]() -> Value { " + pre + "return " + get + "; }()";
	}
	case ExprType::LIST: {
		auto lst = static_cast<ListExpr *>(e);
		string s = "Value::List(std::vector<Value>{";
		for (size_t i = 0; i < lst->elements.size(); i++) {
			s += flagArg(lst->elements[i], "__y_val(" + transpileExpr(lst->elements[i]) + ")"); // a const element stays const (the VM keeps the flag in the list)
			if (i < lst->elements.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::INC_DEC: {
		auto incDec = static_cast<IncDecExpr *>(e);
		if (incDec->expr->type == ExprType::VAR) {
			auto varExpr = static_cast<VarExpr *>(incDec->expr);
			if (auto *nv = lookupNativeVar(varExpr->name)) {
				std::string cpp = nv->cppName.empty() ? varExpr->name : nv->cppName;
				std::string op = incDec->isIncrement ? "++" : "--";
				if (nv->cppType == "Value") {
					std::string helper = incDec->isIncrement ? (stmtIncDec ? "__y_inc_stmt" : "__y_inc") : "__y_dec";
					const std::string asg = nv->isParam ? "__y_assign_param" : "__y_assign_local"; // a parameter keeps the flags of its argument
					if (stmtIncDec && !nv->isParam) // the value is unused: a plain int steps in place
						return std::string(incDec->isIncrement ? "__y_inc_local(" : "__y_dec_local(") + cpp + ")";
					if (incDec->isPrefix || stmtIncDec)
						return "[&]() { Value tmp = " + helper + "(__y_rd(" + cpp + ")); " + asg + "(" + cpp + ", tmp); return tmp; }()";
					return std::string("[&]() { Value old; Value tmp = __y_incdec_post(__y_rd(") + cpp + "), " + (incDec->isIncrement ? "true" : "false") + ", old); " + asg + "(" + cpp + ", tmp); return old; }()";
				}
				if (baseCppType(nv->cppType) == "long long") { // a native int never wraps: the VM's overflow error (it would grow into a BigInt)
					const bool named = nv->cppType == "long long" && nv->si.spec == "int()"; // `let y: int`: the error names y; a reference does not
					const std::string fn = std::string(incDec->isIncrement ? "add" : "sub");
					const std::string step = (named ? "__y_ckn_" : "__y_ck_") + fn + "(" + cpp + ", 1LL" + (named ? ", " + cppStr(varExpr->name) : "") + ")";
					if (incDec->isPrefix || stmtIncDec)
						return "(" + cpp + " = " + step + ")";
					return "[&]() { long long _o = " + cpp + "; " + cpp + " = " + step + "; return _o; }()";
				}
				return incDec->isPrefix ? "(" + op + cpp + ")" : "(" + cpp + op + ")";
			}
			string varName = "\"" + varExpr->name + "\"";
			string helper = incDec->isIncrement ? (stmtIncDec ? "__y_inc_stmt" : "__y_inc") : "__y_dec";
			std::string chk; // `let y: int`: a result that leaves the declared type is the VM's type mismatch
			if (const SpecInfo *si = findSpec(varExpr->name))
				chk = "tmp = __y_typed(tmp, " + specRef(si->spec) + ", " + cppStr(si->owner.empty() ? varExpr->name : si->owner) + "); ";
			if (incDec->isPrefix || stmtIncDec) {
				return "[&]() { Value tmp = " + helper + "(__y_get(current_env, " + varName + ")); " + chk + "__y_assign(current_env, " + varName + ", tmp); return tmp; }()";
			} else {
				return std::string("[&]() { Value old; Value tmp = __y_incdec_post(__y_get(current_env, ") + varName + "), " + (incDec->isIncrement ? "true" : "false") + ", old); " + chk + "__y_assign(current_env, " + varName + ", tmp); return old; }()";
			}
		}
		if (incDec->expr->type == ExprType::GET) {
			auto g = static_cast<GetExpr *>(incDec->expr);
			std::string op = newOp("OP_INC_PROPERTY", 1, g->name, std::string(incDec->isIncrement ? "1" : "0") + ", " + (incDec->isPrefix ? "1" : "0"), e->line, e->col);
			return "__y_get_prop(" + op + ", __y_val(" + transpileExpr(g->object) + "))";
		}
		if (incDec->expr->type == ExprType::INDEX) { // xs[i]++ : the VM's OP_INC_INDEX
			auto ix = static_cast<IndexExpr *>(incDec->expr);
			std::string op = newOp("OP_INC_INDEX", 2, "", std::string(incDec->isIncrement ? "1" : "0") + ", " + (incDec->isPrefix ? "1" : "0"), e->line, e->col);
			std::vector<std::string> codes{"__y_val(" + transpileExpr(ix->base) + ")", "__y_val(" + transpileExpr(ix->index) + ")"};
			const std::string pre = hoistValues({ix->base, ix->index}, codes); // base, then index
			const std::string inc = "__y_op2(" + op + ", " + codes[0] + ", " + codes[1] + ")";
			return pre.empty() ? inc : "[&]() -> Value { " + pre + "return " + inc + "; }()";
		}
		return "Value::None() /* Unsupported IncDec expr */";
	}
	case ExprType::DICT: {
		auto dict = static_cast<DictExpr *>(e);
		string s = "__y_dict_lit({";
		for (size_t i = 0; i < dict->items.size(); i++) {
			s += "{__y_val(" + transpileExpr(dict->items[i].first) + "), __y_val(" + transpileExpr(dict->items[i].second) + ")}";
			if (i < dict->items.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::OWNERSHIP: {
		auto o = static_cast<OwnershipExpr *>(e);
		if (o->mode == CopyMode::REF) {
			if (auto v = dynamic_cast<VarExpr *>(o->expr)) {
				return varRef(v->name);
			} else if (auto idx = dynamic_cast<IndexExpr *>(o->expr)) {
				return "[&] { return __y_ref_index(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")); }()"; // (as in a call by name: no temporary holds the list)
			} else if (auto g = dynamic_cast<GetExpr *>(o->expr)) { // @obj.field
				std::string op = newOp("OP_REF_PROPERTY", 1, g->name, "", e->line, e->col);
				return "__y_get_prop(" + op + ", __y_val(" + transpileExpr(g->object) + "))";
			}
		} else if (o->mode == CopyMode::DEEP) {
			return "__y_deep(__y_val(" + transpileExpr(o->expr) + "))";
		}
		return transpileExpr(o->expr);
	}
	case ExprType::BINARY: {
		auto bin = static_cast<BinExpr *>(e);
		if (needsOrder(bin)) { // both operands call user code: evaluate them in source order, then apply the operator to the two temporaries
			VarExpr phl("\x01L"), phr("\x01R");
			BinExpr tmp(&phl, &phr, bin->op);
			std::string lt = exprType(bin->left, false), rt = exprType(bin->right, false);
			auto orderedBin = [&](Expr *x) { return x && x->type == ExprType::BINARY && needsOrder(static_cast<BinExpr *>(x)); }; // emitted as a lambda that returns a Value
			if ((lt == "long long" || lt == "double") && (rt == "long long" || rt == "double") && !nativeScopes.empty() && !orderedBin(bin->left) && !orderedBin(bin->right)) {
				// both operands are native (calls of typed functions): keep the temporaries unboxed
				auto &top = nativeScopes.back();
				auto oldL = top.find("\x01L"), oldR = top.find("\x01R");
				bool hadL = oldL != top.end(), hadR = oldR != top.end();
				NativeVar sl = hadL ? oldL->second : NativeVar(), sr = hadR ? oldR->second : NativeVar();
				top["\x01L"] = {lt, false, false, "_sl"};
				top["\x01R"] = {rt, false, false, "_sr"};
				std::string nbody = transpileExpr(&tmp);
				if (hadL) top["\x01L"] = sl; else top.erase("\x01L");
				if (hadR) top["\x01R"] = sr; else top.erase("\x01R");
				if (lt == "long long" && rt == "long long" && !g_usesPos && (bin->op == TokenType::PLUS || bin->op == TokenType::MINUS || bin->op == TokenType::STAR)) {
					// native sum / difference / product of two ordered native operands: boxed code (the VM's BigInt, or the typed store's error) only on overflow
					const char *nm = bin->op == TokenType::PLUS ? "add" : bin->op == TokenType::MINUS ? "sub" : "mul";
					return "[&]() -> Value { long long _sl = " + transpileExpr(bin->left) + "; long long _sr = " + transpileExpr(bin->right) + "; long long _r; if (__builtin_expect(!__builtin_" + nm + "_overflow(_sl, _sr, &_r), 1)) return Value::Int(_r); return __y_val(" + nbody + "); }()";
				}
				if (!hasCall(bin)) // ordered only for the errors: the result stays a native value
					return "[&]() { " + lt + " _sl = " + transpileExpr(bin->left) + "; " + rt + " _sr = " + transpileExpr(bin->right) + "; return " + nbody + "; }()";
				return "[&]() -> Value { " + lt + " _sl = " + transpileExpr(bin->left) + "; " + rt + " _sr = " + transpileExpr(bin->right) + "; return __y_val(" + nbody + "); }()";
			}
			std::string body = transpileExpr(&tmp);
			if (programHasDelete) // the operands die left first, right after the operator ran
				return "[&]() -> Value { Value _sl = __y_val(" + transpileExpr(bin->left) + "); Value _sr = __y_val(" + transpileExpr(bin->right) + "); Value _r = __y_val(" + body + "); _sl = Value::None(); _sr = Value::None(); return _r; }()";
			if (!hasCall(bin)) // ordered only for the errors: nothing can change what the operands name, no copies
				return "[&]() -> Value { auto &&_sl = " + operand(bin->left) + "; auto &&_sr = " + operand(bin->right) + "; return __y_val(" + body + "); }()";
			return "[&]() -> Value { Value _sl = __y_val(" + transpileExpr(bin->left) + "); Value _sr = __y_val(" + transpileExpr(bin->right) + "); return __y_val(" + body + "); }()";
		}
		if (isNativeType(exprType(e, false)))
			return emitNative(e, false);
		if (!noOpt && !g_usesPos) { // an int expression over native leaves: native steps, the boxed code when one overflows
			bool ovf = false;
			if (int ops = optOpsTop(e, ovf); ovf && ops >= 2)
				return optLambda(e, "Value");
		}
		if (bin->op == TokenType::MINUS && bin->unary) // an object answers with __negative__
			return "__y_neg(__y_val(" + transpileExpr(bin->right) + "))";
		if (!bin->left && bin->op == TokenType::NOT) {
			return "Value::Bool(!__y_is_truthy(" + transpileExpr(bin->right) + "))";
		}
		if (!bin->left && bin->op == TokenType::BITWISE_NOT) {
			return "__y_bitnot(__y_val(" + transpileExpr(bin->right) + "))";
		}
		string left = operand(bin->left);
		string right = operand(bin->right);
		if ((bin->op == TokenType::IS_IN || bin->op == TokenType::IS_NOT_IN) && constMembership(bin->right))
			right = "([&]() -> const Value & { static const Value c_ = __y_val(" + right + "); return c_; }())";
		{ // a typed string operand is a std::string: the helpers take Values
			auto strNative = [&](Expr *x) {
				if (!x)
					return false;
				if (exprType(x, false) == "std::string")
					return true;
				if (x->type == ExprType::VAR) {
					if (auto *nv = lookupNativeVar(static_cast<VarExpr *>(x)->name))
						return baseCppType(nv->cppType) == "std::string";
				} else if (x->type == ExprType::CALL) {
					auto it = findUserFn(static_cast<CallExpr *>(x)->name);
					return it != userFunctions.end() && !it->second.returnsRef && it->second.returnTypeStr == "std::string";
				}
				return false;
			};
			if (strNative(bin->left))
				left = "__y_val(" + left + ")";
			if (strNative(bin->right))
				right = "__y_val(" + right + ")";
		}
		switch (bin->op) {
		case TokenType::PLUS:
			return "__y_add(" + left + ", " + right + ")";
		case TokenType::MINUS:
			return "__y_sub(" + left + ", " + right + ")";
		case TokenType::STAR:
			return "__y_mul(" + left + ", " + right + ")";
		case TokenType::SLASH:
			return "__y_div(" + left + ", " + right + ")";
		case TokenType::EQ:
			return "__y_veq(" + left + ", " + right + ")";
		case TokenType::NEQ:
			return "__y_vneq(" + left + ", " + right + ")";
		case TokenType::STRICT_EQ:
			return "__y_vseq(" + left + ", " + right + ")";
		case TokenType::STRICT_NEQ:
			return "__y_vsneq(" + left + ", " + right + ")";
		case TokenType::LT:
			return "__y_vlt(" + left + ", " + right + ")";
		case TokenType::LTE:
			return "__y_vlte(" + left + ", " + right + ")";
		case TokenType::GT:
			return "__y_vgt(" + left + ", " + right + ")";
		case TokenType::GTE:
			return "__y_vgte(" + left + ", " + right + ")";
		case TokenType::AND: // `a and b` is a if a is falsy, else b (an operand, not a bool), and b is not evaluated for a falsy a
			if (bin->bar)
				return barOpCode(false, left, right);
			return "([&]() -> Value { Value _l = __y_val(" + left + "); if (!__y_is_truthy(_l)) return _l; return __y_val(" + right + "); })()";
		case TokenType::OR:
			if (bin->bar)
				return barOpCode(true, left, right);
			return "([&]() -> Value { Value _l = __y_val(" + left + "); if (__y_is_truthy(_l)) return _l; return __y_val(" + right + "); })()";
		case TokenType::FLOOR_DIV:
			return "__y_binop(TokenType::FLOOR_DIV, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::MOD:
			return "__y_binop(TokenType::MOD, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::POW:
			return "__y_binop(TokenType::POW, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_AND:
			return "__y_binop(TokenType::BITWISE_AND, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_OR:
			return "__y_binop(TokenType::BITWISE_OR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_XOR:
			return "__y_binop(TokenType::BITWISE_XOR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_SHL:
			return "__y_binop(TokenType::BITWISE_SHL, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_SHR:
			return "__y_binop(TokenType::BITWISE_SHR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS_IN:
			return "Value::Bool(__y_is_in(__y_val(" + left + "), __y_val(" + right + ")))";
		case TokenType::IS_NOT_IN:
			return "Value::Bool(__y_is_not_in(__y_val(" + left + "), __y_val(" + right + ")))";
		case TokenType::IS:
		case TokenType::IS_NOT: {
			bool neg = bin->op == TokenType::IS_NOT;
			if (bin->right && bin->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(bin->right)->name)) // `x is int`: a type test
				return std::string("Value::Bool(ylang_tt::valueIsType(__y_val(") + left + "), \"" + (neg ? "!" : "") + testTag(static_cast<VarExpr *>(bin->right)) + "\"))";
			if (bin->left && bin->right && bin->left->type == ExprType::STRING && bin->right->type == ExprType::STRING && static_cast<StringExpr *>(bin->left)->val == static_cast<StringExpr *>(bin->right)->val)
				return std::string("Value::Bool(") + (neg ? "false" : "true") + ")"; // equal literals are one constant in the VM's chunk
			return std::string("Value::Bool(") + (neg ? "!" : "") + "__y_is(__y_val(" + left + "), __y_val(" + right + ")))";
		}
		case TokenType::XOR: // no short circuit: both sides are evaluated, left first (a braced list is evaluated in order)
			if (bin->bar)
				return "__y_set_xor(std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
			return "__y_logic(0, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NXOR:
			return "__y_logic(1, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NAND:
			return "__y_logic(2, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NOR:
			return "__y_logic(3, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::COLON:
			if (bin->argForm == '%') return "__y_named(__y_val(" + left + "), __y_val(" + right + "))";
			return "Value::Paired({ {__y_val(" + left + "), __y_val(" + right + ")} })";
		default:
			break;
		}
		return "__y_binop(TokenType::PLUS, __y_val(" + left + "), __y_val(" + right + "))";
	}
	case ExprType::TUPLE: {
		auto tup = static_cast<TupleExpr *>(e);
		string s = "__y_tuple_lit(std::vector<Value>{";
		for (size_t i = 0; i < tup->elements.size(); i++) {
			s += "__y_val(" + transpileExpr(tup->elements[i]) + ")";
			if (i < tup->elements.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::VECTOR:
	case ExprType::SET: {
		const auto &els = e->type == ExprType::VECTOR ? static_cast<VectorExpr *>(e)->elements : static_cast<SetExpr *>(e)->elements;
		std::string items;
		for (size_t i = 0; i < els.size(); i++)
			items += (i ? ", " : "") + std::string("__y_val(") + transpileExpr(els[i]) + ")";
		if (e->type == ExprType::VECTOR)
			return "Value::Vector(std::vector<Value>{" + items + "})";
		return "__y_set_lit({" + items + "})";
	}
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		if (isNativeType(exprType(e, false)))
			return "(" + transpileCond(t->condition) + " ? " + emitNative(t->trueBranch, false) + " : " + emitNative(t->falseBranch, false) + ")";
		return "(" + transpileCond(t->condition) + " ? __y_val(" + transpileExpr(t->trueBranch) + ") : __y_val(" + transpileExpr(t->falseBranch) + "))";
	}
	case ExprType::RANGE: {
		auto r = static_cast<RangeExpr *>(e);
		std::vector<std::string> codes{"__y_val(" + transpileExpr(r->start) + ")", "__y_val(" + transpileExpr(r->end) + ")", r->step ? "__y_val(" + transpileExpr(r->step) + ")" : "Value::Int(1LL)"};
		const std::string pre = hoistValues({r->start, r->end, r->step}, codes);
		const std::string rg = "__y_range(" + codes[0] + ", " + codes[1] + ", " + codes[2] + ", " + (r->startInclusive ? "true" : "false") + ", " + (r->endInclusive ? "true" : "false") + ")";
		return pre.empty() ? rg : "[&]() -> Value { " + pre + "return " + rg + "; }()";
	}
	case ExprType::SLICE: {
		auto sl = static_cast<SliceExpr *>(e);
		auto part = [&](Expr *x) { return x ? "__y_val(" + transpileExpr(x) + ")" : std::string("Value::None()"); };
		std::vector<std::string> codes{part(sl->start), part(sl->end), part(sl->step)};
		const std::string pre = hoistValues({sl->start, sl->end, sl->step}, codes);
		const std::string sc = "__y_slice(" + codes[0] + ", " + codes[1] + ", " + codes[2] + ")";
		return pre.empty() ? sc : "[&]() -> Value { " + pre + "return " + sc + "; }()";
	}
	case ExprType::COMPREHENSION: {
		// same as the VM: the clauses (`for` / `if`, in source order) nest; each `for` iterates the stream and binds its
		// variable(s) in a fresh scope, the innermost body collects
		auto c = static_cast<CompExpr *>(e);
		bool isDict = c->typeToken == TokenType::LBRACE && c->valueExpr;
		bool isSet = c->typeToken == TokenType::LBRACE && !isDict;
		std::vector<CompClause> clauses;
		{
			CompClause f;
			f.var = c->varName;
			f.iterable = c->iterable;
			clauses.push_back(f);
			if (c->filter) {
				CompClause g;
				g.cond = c->filter;
				clauses.push_back(g);
			}
			clauses.insert(clauses.end(), c->rest.begin(), c->rest.end());
		}
		const bool simpleComp = c->rest.empty() && c->varName.find(',') == std::string::npos && !compTakesRef(this, c); // one variable, at most one `if`, no `@` of it: the variable is a C++ local
		// `[f(i) for i in range(a, b, c)]`: no range list. Native int bounds: a counted loop on a native int; any other bounds: __YRangeLoop (which looks `range` up
		// and calls it when it is not the built-in or an argument is not an int). The arguments are evaluated once, in order, before the first element, as the call would.
		std::string rngA0, rngA1, rngA2;
		std::vector<std::string> rngArgs;
		bool natRange = false, yrlRange = false;
		if (simpleComp && !programHasDelete && !g_usesPos && c->iterable && c->iterable->type == ExprType::CALL) {
			auto rc = static_cast<CallExpr *>(c->iterable);
			bool ok = !rc->callee && rc->name == "range" && !rc->args.empty() && rc->args.size() <= 3 && simpleCompExpr(c->expression) && simpleCompExpr(c->filter);
			bool allNative = true;
			for (size_t i = 0; ok && i < rc->args.size(); i++) {
				Expr *a = rc->args[i];
				ok = a && a->type != ExprType::SPREAD && !(a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) && (i >= rc->modes.size() || rc->modes[i] == CopyMode::SHALLOW);
				allNative = allNative && ok && exprType(a, false) == "long long";
			}
			if (ok) {
				if (allNative && !userFunctions.count("range") && !g_fnNames.count("range") && !lookupNativeVar("range") && !lookupConst("range")) {
					natRange = true;
					rngA0 = "0LL";
					rngA2 = "1LL";
					if (rc->args.size() == 1) {
						rngA1 = emitNative(rc->args[0], false);
					} else {
						rngA0 = emitNative(rc->args[0], false);
						rngA1 = emitNative(rc->args[1], false);
						if (rc->args.size() == 3)
							rngA2 = emitNative(rc->args[2], false);
					}
				} else {
					yrlRange = true;
					for (Expr *a : rc->args)
						rngArgs.push_back("__y_val(" + transpileExpr(a) + ")");
				}
			}
		}
		beginScope("");
		std::string compVar;
		for (const auto &cl : clauses) {
			if (cl.var.empty())
				continue;
			g_fnNames.insert(cl.var.substr(0, cl.var.find(',')));
			size_t comma = cl.var.find(',');
			if (simpleComp) {
				compVar = getUniqueVar("y_" + cl.var);
				nativeScopes.back()[cl.var] = {natRange ? "long long" : "Value", false, false, compVar}; // no Env per element
			} else if (comma == std::string::npos) {
				nativeScopes.back()[cl.var] = {"", false, false}; // the loop variable lives in current_env
			} else {
				nativeScopes.back()[cl.var.substr(0, comma)] = {"", false, false};
				nativeScopes.back()[cl.var.substr(comma + 1)] = {"", false, false};
			}
		}
		std::string code;
		std::string closes;
		int level = 0;
		for (const auto &cl : clauses) {
			if (!cl.var.empty()) {
				std::string it = "_it" + std::to_string(level++);
				size_t comma = cl.var.find(',');
					// the list is walked live, like the VM's loop (an element appended or removed by the body is seen), not over a snapshot
					const std::string lpv = "_lp" + it, ixv = "_ix" + it;
					if (yrlRange) {
						std::string args;
						for (size_t k = 0; k < rngArgs.size(); k++)
							args += (k ? ", " : "") + rngArgs[k];
						code += "        __YRangeLoop _rl" + it + "(__y_site<__COUNTER__>(), current_env, {" + args + "});\n        long long " + ixv + " = 0;\n        for (;; " + ixv + "++) {\n        Value " + compVar + ";\n        if (!_rl" + it + ".next(" + ixv + ", " + compVar + ")) break;\n";
					} else if (natRange) {
						const std::string rs = "_rs" + it, re = "_re" + it, rt = "_rt" + it, cur = "_cur" + it;
						code += "        long long " + rs + " = " + rngA0 + ", " + re + " = " + rngA1 + ", " + rt + " = " + rngA2 + "; __y_range_check(" + rs + ", " + re + ", " + rt + ");\n";
						code += "        long long " + ixv + " = 0;\n        for (;; " + ixv + "++) {\n        long long " + cur + ";\n        if (!__y_range_at(" + rs + ", " + rt + ", " + ixv + ", " + re + ", " + cur + ")) break;\n";
						code += "        long long " + compVar + " = " + cur + ";\n";
					} else if (simpleComp) {
						code += "        __YLoop " + lpv + "(std::vector<Value>{__y_val(" + transpileExpr(cl.iterable) + ")}, 0u, 0u); " + lpv + ".noCopy = true; long long " + ixv + " = 0;\n        for (; " + lpv + ".next(" + ixv + "); " + ixv + "++) {\n";
						code += "        Value " + compVar + " = " + lpv + ".v[0];\n";
					} else if (comma == std::string::npos) {
						code += "        __YLoop " + lpv + "(std::vector<Value>{__y_val(" + transpileExpr(cl.iterable) + ")}, 0u, 0u); " + lpv + ".noCopy = true; long long " + ixv + " = 0;\n        for (; " + lpv + ".next(" + ixv + "); " + ixv + "++) {\n";
						code += "        EnvRestorer _comp_env" + it + "(current_env);\n";
						code += "        current_env->set(" + cppStr(cl.var) + ", " + lpv + ".v[0], false, " + lpv + ".v[0].isConst);\n";
				} else {
					code += "        for (const auto &" + it + " : __y_pair_items(__y_val(" + transpileExpr(cl.iterable) + "))) {\n";
					code += "        EnvRestorer _comp_env" + it + "(current_env);\n";
					code += "        current_env->set(" + cppStr(cl.var.substr(0, comma)) + ", " + it + ".first, false, " + it + ".first.isConst);\n";
					code += "        current_env->set(" + cppStr(cl.var.substr(comma + 1)) + ", " + it + ".second, false, " + it + ".second.isConst);\n";
				}
				closes += "        }\n";
			} else {
				code += "        if (" + transpileCond(cl.cond) + ") {\n";
				closes += "        }\n";
			}
		}
		if (isDict)
			code += "        { Value _ck = __y_val(" + transpileExpr(c->expression) + "); dictSlot(_out, _ck) = __y_val(" + transpileExpr(c->valueExpr) + "); }\n"; // key first, as in the VM (C++17 runs the right side of `=` first)
		else if (isSet)
			code += "        _out.insert(__y_val(" + transpileExpr(c->expression) + "));\n";
		else
			code += "        _out.push_back(" + flagArg(c->expression, "__y_val(" + transpileExpr(c->expression) + ")") + ");\n";
		endScope(false);
		if (!isDict && !isSet && c->typeToken != TokenType::LPAREN && c->typeToken != TokenType::LT) { // a list: filled in place (no vector copied into the list), reserved when the count is known
			std::string res;
			if (natRange && clauses.size() == 1)
				res = "        _out.reserve((size_t)std::min<long long>(__y_range_count(_rs_it0, _re_it0, _rt_it0), 1LL << 22));\n";
			{
				std::string body = code;
				if (!res.empty()) { // the reservation goes after the range arguments are known: right after their declaration line
					size_t nl = body.find('\n');
					body.insert(nl + 1, res);
				}
				return "([&]() -> Value {\n        Value _res = Value::List(std::vector<Value>{});\n        auto &_out = static_cast<ListObject *>(_res.ref.get())->elements;\n" + body + closes + "        return _res;\n    })()";
			}
		}
		std::string container = isDict ? "ValueMap" : isSet ? "ValueSet" : "std::vector<Value>";
		std::string make = isDict ? "Value::Dict(_out)" : isSet ? "Value::Set(_out)" : c->typeToken == TokenType::LPAREN ? "Value::Tuple(_out)" : c->typeToken == TokenType::LT ? "Value::Vector(_out)" : "Value::List(_out)";
		return "([&]() -> Value {\n        " + container + " _out;\n" + code + closes + "        return " + make + ";\n    })()";
	}
	case ExprType::FSTRING: {
		auto fs = static_cast<FStringExpr *>(e);
		string s = "([&]() -> Value { std::string _res = \"\"; ";
		for (auto part : fs->parts) {
			s += "_res += valueToString(__y_val(" + transpileExpr(part) + ")); ";
		}
		s += "return Value::String(_res); })()";
		return s;
	}
	case ExprType::GET: {
		auto g = static_cast<GetExpr *>(e);
		std::string op = newOp("OP_GET_PROPERTY", 1, g->name, "", e->line, e->col);
		if (g->name == "__super__" && inMethod()) { // lexical in a method (Rulings 6): the VM compares the object with the frame's self, so the site passes its own self
			VarExpr selfVar("self");
			const bool wasUsingSelf = methodUsesSelf; // as for super(): the VM's compiler does not count this use of self
			std::string selfText = "__y_val(" + transpileExpr(&selfVar) + ")";
			methodUsesSelf = wasUsingSelf;
			return "__y_get_super(" + op + ", " + selfText + ", __y_val(" + transpileExpr(g->object) + "))";
		}
		if (programHasDelete && tempObject(g->object)) // the VM drops a temporary receiver as soon as the field is read
			return "[&]() -> Value { Value _t = __y_val(" + transpileExpr(g->object) + "); Value _r = __y_get_prop(" + op + ", _t); _t = Value::None(); return _r; }()";
		return "__y_get_prop(" + op + ", __y_cv(" + transpileExpr(g->object) + "))"; // a local is read in place: the read is done before the call returns
	}
	case ExprType::OMIT_MARKER_EXPR:
		return "Value::Omit()"; // an argument left out: the callee's default applies
	default:
		unsupportedAt("this expression", e->line, e->col);
		return "Value::None() /* Unimplemented Expr */";
	}
}

std::string CppTranspiler::transpileCond(Expr *e) {
	if (!e)
		return "true";

	if (exprType(e, false) == "bool")
		return emitNative(e, false);
	if (e->type == ExprType::BINARY && !programHasDelete && !g_usesPos && needsOrder(static_cast<BinExpr *>(e))) { // the two operands in source order, then the plain bool test
		auto bin = static_cast<BinExpr *>(e);
		VarExpr phl("\x01L"), phr("\x01R");
		BinExpr tmp(&phl, &phr, bin->op);
		if (!hasCall(bin))
			return "[&]() -> bool { auto &&_sl = " + operand(bin->left) + "; auto &&_sr = " + operand(bin->right) + "; return " + transpileCond(&tmp) + "; }()";
		return "[&]() -> bool { Value _sl = __y_val(" + transpileExpr(bin->left) + "); Value _sr = __y_val(" + transpileExpr(bin->right) + "); return " + transpileCond(&tmp) + "; }()";
	}
	if (e->type == ExprType::BINARY && !needsOrder(static_cast<BinExpr *>(e))) { // otherwise an ordered operator goes through transpileExpr below
		auto bin = static_cast<BinExpr *>(e);
		string left = operand(bin->left);
		string right = operand(bin->right);
		if ((bin->op == TokenType::IS_IN || bin->op == TokenType::IS_NOT_IN) && constMembership(bin->right))
			right = "([&]() -> const Value & { static const Value c_ = __y_val(" + right + "); return c_; }())";
		switch (bin->op) {
		case TokenType::LT:
			return "__y_lt(" + left + ", " + right + ")";
		case TokenType::LTE:
			return "__y_lte(" + left + ", " + right + ")";
		case TokenType::GT:
			return "__y_gt(" + left + ", " + right + ")";
		case TokenType::GTE:
			return "__y_gte(" + left + ", " + right + ")";
		case TokenType::EQ:
			return "__y_eq(" + left + ", " + right + ")";
		case TokenType::NEQ:
			return "__y_neq(" + left + ", " + right + ")";
		case TokenType::STRICT_EQ:
			return "__y_strict_eq(" + left + ", " + right + ")";
		case TokenType::STRICT_NEQ:
			return "__y_strict_neq(" + left + ", " + right + ")";
		case TokenType::AND:
			if (bin->bar)
				break; // a set operand: the result is a set, its truth is not the `and` of the operands' truth
			return "(" + transpileCond(bin->left) + " && " + transpileCond(bin->right) + ")";
		case TokenType::OR:
			if (bin->bar)
				break;
			return "(" + transpileCond(bin->left) + " || " + transpileCond(bin->right) + ")";
		case TokenType::IS_IN:
			return "__y_is_in(__y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS_NOT_IN:
			return "__y_is_not_in(__y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS:
		case TokenType::IS_NOT: {
			bool neg = bin->op == TokenType::IS_NOT;
			if (bin->right && bin->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(bin->right)->name)) // `x is int`: a type test
				return std::string("ylang_tt::valueIsType(__y_val(") + left + "), \"" + (neg ? "!" : "") + testTag(static_cast<VarExpr *>(bin->right)) + "\")";
			if (bin->left && bin->right && bin->left->type == ExprType::STRING && bin->right->type == ExprType::STRING && static_cast<StringExpr *>(bin->left)->val == static_cast<StringExpr *>(bin->right)->val)
				return neg ? "false" : "true";
			return std::string(neg ? "!" : "") + "__y_is(__y_val(" + left + "), __y_val(" + right + "))";
		}
		default:
			break;
		}
	}
	if (e->type == ExprType::BOOL) {
		auto b = static_cast<BoolExpr *>(e);
		return b->value ? "true" : "false";
	}
	std::string code = transpileExpr(e);
	if (e->type == ExprType::INDEX && code.rfind("__y_get_index(", 0) == 0 && code.find("[&]") == std::string::npos) // `if xs[i]`: the element is read in place
		return "__y_index_truthy(" + code.substr(14);
	return "__y_is_truthy(" + code + ")";
}

// Source positions of run-time errors. The VM stamps an error with the position of the instruction that raised it; the native helpers
// raise errors at 0:0. A program that reads `.line` / `.col` (g_usesPos, set by the driver from the source text) gets the VM's position:
// each operator, call and assignment is wrapped by __Y_AT / __Y_AT_STMT (defined in the generated file), and the innermost wrapper
// fills in a position that is still 0. Other programs are emitted without wrappers (the text must stay identical for repeated statements).
std::string barOpCode(bool isOr, const std::string &left, const std::string &right) {
	// the VM: a set on the left evaluates the right side too and needs a set there for union / intersection; any other left value short-circuits
	const std::string neg = isOr ? "" : "!";
	return "([&]() -> Value { Value _l = __y_val(" + left + "); if (_l.type != ValueType::SET) { if (" + neg + "__y_is_truthy(_l)) return _l; return __y_val(" + right + "); } Value _r = __y_val(" + right + "); if (_r.type != ValueType::SET) __y_set_bar_fail(\"" + std::string(isOr ? "|" : "&") + "\", _r); return __y_binop(TokenType::" +
		(isOr ? "BITWISE_OR" : "BITWISE_AND") + ", _l, _r); })()";
}
bool wantsPosExpr(Expr *e) {
	if (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL)
		return true;
	if (e->type != ExprType::BINARY)
		return false;
	switch (static_cast<BinExpr *>(e)->op) {
	case TokenType::AND: case TokenType::OR: case TokenType::XOR: case TokenType::NXOR: case TokenType::NAND: case TokenType::NOR: case TokenType::COLON:
		return false;
	default:
		return true;
	}
}
std::string CppTranspiler::emitNative(Expr *e, bool checked) {
	std::string code = emitNativeRaw(e, checked);
	if (!g_usesPos || !wantsPosExpr(e) || e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL)
		return code;
	if (!g_ckName.empty()) { // an overflow of a store into a typed int is the store's error (its position), not the operator's
		TokenType op = static_cast<BinExpr *>(e)->op;
		if (op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR)
			return code;
	}
	return "__Y_AT(" + std::to_string(e->line) + ", " + std::to_string(e->col) + ", " + code + ")";
}
std::string CppTranspiler::transpileExpr(Expr *e) {
	std::string code = transpileExprRaw(e);
	if (!g_usesPos || !e || !wantsPosExpr(e) || code.empty())
		return code;
	return "__Y_AT(" + std::to_string(e->line) + ", " + std::to_string(e->col) + ", " + code + ")";
}
