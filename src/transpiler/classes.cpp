#include "internal.hpp"

// ---------------------------------------------------------------------------
// Classes and objects. A class is built at run time as the VM's own ClassObject (see "Classes and objects" in
// transpiler_runtime.hpp); its methods are C++ functions registered on it, every operation on an object is a
// __YOp bound to the class whose method contains it.
// ---------------------------------------------------------------------------

// a static __YOp for one VM instruction at this site; returns its C++ name
std::string CppTranspiler::newOp(const char *opcode, int nargs, const std::string &name, const std::string &imm, int line, int col, const std::string &spec) {
	std::string id = "__op" + std::to_string(opCounter++);
	globalDecls += "static __YOp " + id + "(OpCode::" + opcode + ", " + std::to_string(nargs) + ", " + (name.empty() ? "nullptr" : cppStr(name)) + ", std::vector<uint8_t>{" + imm + "}, " + std::to_string(line) + ", " + std::to_string(col) + ", " + (inMethod() ? classOwner : "nullptr") + ", " + cppStr(spec) + ");\n";
	return id;
}

// `let self.x = v` / `let obj.x = v` in a method: declares the field (access, const, locked) and stores the value
void CppTranspiler::transpileFieldLet(LetStmt *let) {
	bool isSelf = let->name.rfind("self.", 0) == 0;
	std::string prop = let->name.substr(isSelf ? 5 : 4);
	int declAccess = (int)(let->accessExplicit ? let->access : sectionAccess);
	int flags = declAccess | (let->isConst ? 4 : 0) | ((let->isLocked || (let->spec && let->spec->alts.empty())) ? 8 : 0) | 16;
	std::string op = newOp("OP_SET_PROPERTY", 2, prop, std::to_string(flags), let->line, let->col, let->spec && let->value ? let->spec->str() : ""); // (`let self.n: int`: nothing to check yet)
	VarExpr holder(isSelf ? "self" : "obj");
	std::string val = let->value ? transpileExpr(let->value) : "Value::NoType()"; // the VM stores the value as it is: no OP_SHALLOW_COPY for `let self.x = v` (a shared list stays shared, __copy__ does not run)
	output += "    __y_set_prop(" + op + ", __y_val(" + transpileExpr(&holder) + "), __y_val(" + val + "));\n";
}

// the C++ function of one method, and the expression that makes its FunctionObject
std::string CppTranspiler::transpileMethod(const std::string &className, FuncStmt *f, int access, const std::vector<Stmt *> &fieldInits) {
	(void)access;
	std::vector<ParamSpec> params;
	params.push_back({"self", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
	params.push_back({"obj", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
	for (const auto &p : f->params)
		params.push_back(p);
	std::vector<Stmt *> body = fieldInits;
	body.insert(body.end(), f->body.begin(), f->body.end());
	std::string safe = f->name;
	for (char &ch : safe)
		if (!isalnum((unsigned char)ch))
			ch = '_';
	std::string cppName = "m_" + className + "_" + safe + "_" + std::to_string(opCounter++);
	std::string key = className + "::" + f->name + "#" + cppName;
	FuncStmt syn(key, params, f->defaultRetArgs, body, f->returnType, f->returnsConst, f->isCached, f->returnsRef);
	UserFunctionInfo info;
	info.name = key;
	info.cppName = cppName;
	info.returnTypeStr = "Value"; // the VM checks and converts the result (OP_RETURN of the method's FunctionObject)
	info.returnType = f->returnType;
	info.returnsRef = false;
	info.returnsConst = false;
	info.params = params;
	for (size_t i = 0; i < params.size(); i++) {
		const auto &p = params[i];
		if (p.isVariadic)
			info.variadicIdx = (int)i;
		if (p.isKwargs)
			info.kwargsIdx = (int)i;
		info.paramTypeStrs.push_back((p.isVariadic || p.isKwargs) ? "Value" : getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF));
	}
	userFunctions[key] = info;
	demoteWrittenParams(&syn, userFunctions[key], 2);
	info = userFunctions[key];

	// C++ names of the parameters: a user name may be a C++ keyword (`short`, `new`)
	auto cp = [](const ParamSpec &p) { return cppParam(p); };
	std::string paramsStr;
	for (size_t i = 0; i < params.size(); i++)
		paramsStr += (i ? ", " : "") + (i < 2 ? std::string("const Value &") : info.paramTypeStrs[i]) + " " + cp(params[i]); // self and obj are only read: no copy per call
	userFunctionDecls += "inline auto " + cppName + "(" + paramsStr + ") -> Value;\n";

	// the enclosing code (a class defined inside a function) keeps its analysis and scopes
	auto savedDecls = decls;
	auto savedFnNames = g_fnNames;
	auto savedLetDecl = letDecl;
	auto savedVarDecl = varDecl;
	auto savedParamDecl = paramDecl;
	auto savedNativeScopes = std::move(nativeScopes);
	auto savedConstScopes = std::move(constScopes);
	auto savedEnvScopes = std::move(envScopeStack);
	auto savedTries = std::move(tryStack);
	auto savedLoops = std::move(loopStack);
	auto savedSwitchLoops = std::move(switchLoops);
	nativeScopes.clear();
	constScopes.clear();
	constScopes.push_back({});
	envScopeStack.clear();
	tryStack.clear();
	loopStack.clear();
	switchLoops.clear();
	bool oldReturnsConst = currentFuncReturnsConst, oldReturnsRef = currentFuncReturnsRef;
	std::string oldNativeReturnType = currentFuncNativeReturnType;
	Expr *oldDefaultRet = currentFuncDefaultRet;
	int oldMethodDepth = methodDepth;
	std::string oldOwner = classOwner;
	AccessLevel oldSection = sectionAccess;
	std::string oldRetSpec = currentFuncRetSpec;
	ValueType oldRetVT = currentFuncRetVT;
	currentFuncRetVT = ValueType::NOTYPE;
	currentFuncRetSpec = ""; // a method's return type is checked by its FunctionObject (OP_RETURN)

	analyzeFunction(&syn);
	funcDepth++;
	methodDepth = funcDepth;
	classOwner = "&__cls_" + className;
	const bool oldInTop = inTopFunc, oldNestedUsed = nestedEnvUsed, oldSharedLam = inSharedLam;
	inTopFunc = true; // nested functions of a method share one Env, like those of a function
	nestedEnvUsed = false;
	inSharedLam = false;
	nativeScopes.push_back({});
	constScopes.push_back({});

	std::string funcDef = "inline auto " + cppName + "(" + paramsStr + ") -> Value {\n";
	funcDef += "    __YFrame __y_frame;\n";
	for (size_t i = 0; i < params.size(); i++) { // a const argument is not const in the callee unless the parameter says `const`; `self` stays const
		const auto &p = params[i];
		if (!p.isConst && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && p.name != "self" && info.paramTypeStrs[i] == "Value")
			funcDef += "    if (" + cppParam(p) + ".type != ValueType::REFERENCE && " + cppParam(p) + ".type != ValueType::INSTANCE) const_cast<Value &>(" + cppParam(p) + ").isConst = false;\n";
	}
	funcDef += "    auto current_env = std::make_shared<Env>();\n";
	funcDef += "    current_env->parent = y_transpile_globals;\n";
	if (programHasDelete)
		funcDef += "    __YEnvReg _envreg(current_env);\n";
	for (size_t i = 0; i < params.size(); i++) {
		const auto &p = params[i];
		const std::string &pType = info.paramTypeStrs[i];
		shadowConst(p.name);
		bindParam(p);
		if (p.isVariadic) {
			funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, true);\n";
		} else if (p.isKwargs) {
			funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, " + (p.isConst ? "true" : "false") + ");\n";
		} else if (isNativeType(baseCppType(pType)) || baseCppType(pType) == "std::string") {
			nativeScopes.back()[p.name] = {pType, (p.mode == CopyMode::REF), p.isConst, cppParam(p), p.type != ValueType::NOTYPE && p.mode != CopyMode::REF};
			if (pType == "double") bindParam(p);
		} else if (decls[paramDecl[i]].kind == LocalDecl::VALUE) {
			nativeScopes.back()[p.name] = {"Value", false, false, cppParam(p)};
			bindParam(p);
			nativeScopes.back()[p.name].isParam = true;
		} else {
			bool isLocked = (p.type != ValueType::NOTYPE);
			if (p.mode == CopyMode::REF) {
				funcDef += "    if (" + cppParam(p) + ".type == ValueType::REFERENCE && " + cppParam(p) + ".get_ptr_safe()) {\n";
				funcDef += "        __y_bind_refparam(current_env, \"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? std::string("true") : "__y_ref_const(" + cppParam(p) + ")") + ");\n";
				funcDef += "    } else {\n";
				funcDef += "        __y_bind_alias(current_env, \"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? std::string("true") : "__y_ref_const(" + cppParam(p) + ")") + ");\n";
				funcDef += "    }\n";
			} else {
				funcDef += "    __y_bind(current_env, \"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				if (programHasDelete && i >= 2 && pType == "Value") funcDef += "    " + cppParam(p) + " = Value();\n"; // the Env holds it alone: it dies with the locals, last first, or when the body assigns the name
			}
		}
	}
	currentFuncReturnsConst = f->returnsConst;
	currentFuncReturnsRef = f->returnsRef;
	const bool oldTextRet = std::exchange(currentFuncTextRet, false);
	currentFuncNativeReturnType = "Value";
	currentFuncDefaultRet = f->defaultRetArgs.empty() ? nullptr : f->defaultRetArgs[0];
	std::string savedOutput = output;
	output = "";
	const bool oldUsesSelf = methodUsesSelf;
	methodUsesSelf = false;
	sectionAccess = AccessLevel::PUBLIC; // body-level fields of the class already carry their section's access
	for (auto *st : fieldInits)
		transpileStmt(st);
	sectionAccess = (AccessLevel)access;
	for (auto *st : f->body)
		transpileStmt(st);
	if (currentFuncDefaultRet) {
		ReturnStmt fallOff(nullptr);
		transpileStmt(&fallOff);
	} else {
		output += "    return Value::NoType();\n";
	}
	for (auto [mark, shared] : {std::pair<char, const char *>{'\x02', "_nenv"}, {'\x03', "__lam_env"}}) {
		const std::string repl = nestedEnvUsed ? shared : "__y_fresh_env()";
		for (size_t at = output.find(mark); at != std::string::npos; at = output.find(mark, at + repl.size()))
			output.replace(at, 1, repl);
	}
	if (nestedEnvUsed)
		output = "    auto _nenv = __y_fresh_env();\n    auto _topenv = current_env;\n" + output;
	nestedEnvUsed = oldNestedUsed;
	inTopFunc = oldInTop;
	inSharedLam = oldSharedLam;
	std::string bodyText;
	for (size_t pos = 0; pos < output.size();) {
		size_t end = output.find('\n', pos);
		end = (end == std::string::npos) ? output.size() : end + 1;
		std::string_view line(output.data() + pos, end - pos);
		if (line.empty() || line[0] != '\x01')
			bodyText += line;
		pos = end;
	}
	if ((funcDef.find("current_env->set") == std::string::npos && funcDef.find("__y_bind") == std::string::npos) && bodyText.find("current_env") == std::string::npos) {
		funcDef.erase(funcDef.find("    auto current_env"));
		funcDef += bodyText;
	} else {
		funcDef += output;
	}
	funcDef += "}\n\n";
	userFunctionDefs += funcDef;

	output = savedOutput;
	funcDepth--;
	methodDepth = oldMethodDepth;
	classOwner = oldOwner;
	sectionAccess = oldSection;
	currentFuncRetSpec = oldRetSpec;
	currentFuncRetVT = oldRetVT;
	nativeScopes = std::move(savedNativeScopes);
	constScopes = std::move(savedConstScopes);
	envScopeStack = std::move(savedEnvScopes);
	tryStack = std::move(savedTries);
	loopStack = std::move(savedLoops);
	switchLoops = std::move(savedSwitchLoops);
	decls = std::move(savedDecls);
	g_fnNames = std::move(savedFnNames);
	letDecl = std::move(savedLetDecl);
	varDecl = std::move(savedVarDecl);
	paramDecl = std::move(savedParamDecl);
	currentFuncReturnsConst = oldReturnsConst;
	currentFuncReturnsRef = oldReturnsRef;
	currentFuncTextRet = oldTextRet;
	currentFuncNativeReturnType = oldNativeReturnType;
	currentFuncDefaultRet = oldDefaultRet;

	const bool usesSelf = methodUsesSelf;
	methodUsesSelf = oldUsesSelf;
	// the FunctionObject: parameters as the VM binds them, and a lambda that calls the C++ body with them
	std::string specs;
	std::string call;
	for (size_t i = 0; i < f->params.size(); i++) {
		const auto &p = f->params[i];
		std::string dflt = "nullptr";
		if (p.defaultValue) { // evaluated by the VM at each call that omits the argument
			auto sn = std::move(nativeScopes);
			nativeScopes.clear();
			funcDepth++;
			std::string saved = output;
			dflt = "[](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(f->params, i, "y_transpile_globals", 2) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
			output = saved;
			funcDepth--;
			nativeScopes = std::move(sn);
		}
		specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i + 2) + ", " + refMaskStr(f->params, 2) + ")";
	}
	for (size_t i = 0; i < params.size(); i++) {
		const auto &pType = info.paramTypeStrs[i];
		std::string a = "_a[" + std::to_string(i) + "]";
		std::string conv;
		if (pType == "long long" || pType == "const long long")
			conv = a + ".asInt()";
		else if (pType == "double" || pType == "const double")
			conv = a + ".asFloat()";
		else if (pType == "bool" || pType == "const bool")
			conv = a + ".isTruthy()";
		else if (pType == "std::string" || pType == "const std::string&")
			conv = a + ".asString()";
		else if (pType == "long long&" || pType == "const long long&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->iVal : const_cast<Value&>(" + a + ").iVal)";
		else if (pType == "double&" || pType == "const double&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->fVal : const_cast<Value&>(" + a + ").fVal)";
		else if (pType == "bool&" || pType == "const bool&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->bVal : const_cast<Value&>(" + a + ").bVal)";
		else if (pType == "std::string&")
			conv = "const_cast<Value&>(" + a + ").asString()";
		else if (pType == "Value&" || pType == "const Value&")
			conv = "__y_ref_place(" + a + ")";
		else
			conv = a;
		call += (i ? ", " : "") + conv;
	}
	// a method whose parameters are all plain (untyped, by value, no rest / keyword parameter) and whose result is not checked: its C++ function can be
	// called directly by a call site that knows the class (__y_invoke_d)
	bool plainMethod = !f->isCached && !f->returnsConst && !f->returnsRef && f->returnType == ValueType::NOTYPE && !f->returnSpec && f->params.size() <= 4;
	for (size_t i = 2; plainMethod && i < params.size(); i++)
		plainMethod = !params[i].isVariadic && !params[i].isKwargs && !params[i].spec && !params[i].written && !params[i].isConst && params[i].mode == CopyMode::SHALLOW && params[i].type == ValueType::NOTYPE && info.paramTypeStrs[i] == "Value";
	return "__y_method(" + cppStr(f->name) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)f->returnType) + "), " + (f->returnsConst ? "true" : "false") + ", " + (f->returnsRef ? "true" : "false") + ", " + (f->isCached ? "true" : "false") + ", " + cppStr(f->returnSpec ? f->returnSpec->str() : "") + ", [](const std::vector<Value> &_a, int, int) -> Value { return " + cppName + "(" + call + "); }" + (plainMethod ? ", (void *)&" + cppName : std::string(usesSelf ? ", nullptr" : "")) + (usesSelf ? ", true" : "") + ")";
}

// an int the compiler (and so the VM's `switch` table) is certain of: an int literal, `-literal`, a public int member of an enum defined earlier at top level
static bool intConst(Expr *e, long long &out) {
	if (!e)
		return false;
	if (e->type == ExprType::NUMBER) {
		auto n = static_cast<NumberExpr *>(e);
		if (n->isFloat || !intLiteral(n))
			return false;
		out = n->raw.empty() ? (long long)n->val : std::stoll(n->raw);
		return true;
	}
	if (e->type == ExprType::BINARY) {
		auto b = static_cast<BinExpr *>(e);
		if (b->op == TokenType::MINUS && b->unary && (!b->left || (b->left->type == ExprType::NUMBER && static_cast<NumberExpr *>(b->left)->val == 0)) && b->right && b->right->type == ExprType::NUMBER) {
			long long v;
			if (!intConst(b->right, v) || v == LLONG_MIN)
				return false;
			out = -v;
			return true;
		}
	}
	return false;
}
void CppTranspiler::noteEnumT(ClassStmt *c) {
	EnumT info;
	bool isEnum = false, ok = true;
	for (const auto &p : c->parents) {
		auto it = foldEnums.find(p);
		const bool known = it != foldEnums.end();
		if (p == "Enum" || known) {
			isEnum = true;
			if (c->parents.size() == 1 && known && it->second.foldable)
				info = it->second;
			else if (c->parents.size() != 1 || known)
				ok = false;
		}
	}
	if (!isEnum)
		return;
	std::set<std::string> names, methods;
	struct Sect { const std::vector<Stmt *> *body; AccessLevel acc; } sects[] = {{&c->publicBody, AccessLevel::PUBLIC}, {&c->privateBody, AccessLevel::PRIVATE}, {&c->protectedBody, AccessLevel::PROTECTED}};
	for (auto &sec : sects)
		for (Stmt *st : *sec.body) {
			if (!ok)
				break;
			if (st->type == StmtType::FUNC)
				methods.insert(static_cast<FuncStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET)
				ok = false;
			else if (st->type == StmtType::LET) {
				auto let = static_cast<LetStmt *>(st);
				std::string n = let->name;
				if (n.rfind("self.", 0) == 0)
					continue;
				if (n.rfind("obj.", 0) == 0)
					n = n.substr(4);
				if (!names.insert(n).second) {
					ok = false;
					break;
				}
				AccessLevel acc = let->accessExplicit ? let->access : sec.acc;
				long long v = 0;
				bool isInt = false;
				if (!let->value) { // no value: the last int member + 1, from 0
					v = info.hasLast ? (long long)((unsigned long long)info.last + 1ULL) : 0;
					isInt = true;
				} else if (intConst(let->value, v)) {
					isInt = true;
				} else if (let->value->type == ExprType::STRING || let->value->type == ExprType::BOOL || (let->value->type == ExprType::NUMBER && static_cast<NumberExpr *>(let->value)->isFloat)) {
					isInt = false; // a string / float / bool member: no key
				} else {
					ok = false; // anything else the compiler could not fold: the whole enum is not foldable
					break;
				}
				if (isInt) {
					info.last = v;
					info.hasLast = true;
					if (acc == AccessLevel::PUBLIC)
						info.members[n] = v;
					else
						info.members.erase(n);
				} else
					info.members.erase(n);
			}
		}
	for (const auto &m : methods)
		if (names.count(m))
			ok = false;
	info.foldable = ok;
	foldEnums[c->name] = info;
}
bool CppTranspiler::switchKeyT(Expr *e, long long &out) {
	if (e && e->type == ExprType::GET) {
		auto g = static_cast<GetExpr *>(e);
		if (!g->object || g->object->type != ExprType::VAR)
			return false;
		const std::string &n = static_cast<VarExpr *>(g->object)->name;
		if (g_fnNames.count(n) || lookupNativeVar(n) || lookupConst(n))
			return false; // a local or parameter of that name hides the class
		auto en = foldEnums.find(n);
		if (en == foldEnums.end() || !en->second.foldable)
			return false;
		auto m = en->second.members.find(g->name);
		if (m == en->second.members.end())
			return false;
		out = m->second;
		return true;
	}
	return intConst(e, out);
}

void CppTranspiler::transpileClass(ClassStmt *c) {
	if (funcDepth == 0)
		noteEnumT(c);
	const std::string &cn = c->name;
	std::string var = "__cls_" + cn;
	if (globalDecls.find("ClassObject *" + var + " ") == std::string::npos)
		globalDecls += "static ClassObject *" + var + " = nullptr;\n";
	std::string line = std::to_string(c->line), col = "0";
	output += "    { // class " + cn + "\n";
	std::string parents;
	for (const auto &p : c->parents)
		parents += (parents.empty() ? "" : ", ") + std::string("__y_get(current_env, ") + cppStr(p) + ")";
	output += "    Value __k = __y_class_new(" + cppStr(cn) + ", {" + parents + "}, " + line + ", " + col + ");\n";

	// instance fields (`let self.x` in the class body): declared at class level, initialised by the constructor
	std::vector<Stmt *> instanceFields;
	auto collect = [&](const std::vector<Stmt *> &body, AccessLevel access) {
		for (auto *st : body)
			if (st->type == StmtType::LET) {
				auto let = static_cast<LetStmt *>(st);
				if (let->name.rfind("self.", 0) == 0) {
					if (!let->accessExplicit) {
						let->access = access;
						let->accessExplicit = true;
					}
					instanceFields.push_back(let);
				}
			}
	};
	collect(c->publicBody, AccessLevel::PUBLIC);
	collect(c->privateBody, AccessLevel::PRIVATE);
	collect(c->protectedBody, AccessLevel::PROTECTED);

	auto emitField = [&](const std::string &rawName, Expr *value, int flags, const std::shared_ptr<TypeSpec> &spec, int ln) {
		std::string prop = rawName;
		bool isInstance = false;
		if (prop.rfind("self.", 0) == 0) {
			prop = prop.substr(5);
			isInstance = true;
		} else if (prop.rfind("obj.", 0) == 0)
			prop = prop.substr(4);
		std::string val = (isInstance || !value) ? "Value::NoType()" : transpileExpr(value);
		std::string sp = (!isInstance && value && spec) ? spec->str() : "";
		output += "    __y_class_field(__k, __y_val(" + val + "), " + std::to_string(flags) + ", " + cppStr(prop) + ", " + cppStr(sp) + ", " + std::to_string(ln) + ", 0);\n";
	};
	auto body = [&](const std::vector<Stmt *> &stmts, AccessLevel access) {
		for (auto *st : stmts) {
			if (st->type == StmtType::FUNC) {
				auto *fn = static_cast<FuncStmt *>(st);
				std::vector<Stmt *> inits;
				if (fn->name == "__construct__")
					inits = instanceFields;
				sectionAccess = access;
				std::string expr = transpileMethod(cn, fn, (int)access, inits);
				sectionAccess = AccessLevel::PUBLIC;
				output += "    __y_class_method(__k, " + expr + ", " + std::to_string((int)access) + ", " + std::to_string(st->line) + ", 0);\n";
			} else if (st->type == StmtType::LET) {
				auto let = static_cast<LetStmt *>(st);
				int flags = (int)(let->accessExplicit ? let->access : access) | (let->isConst ? 4 : 0) | ((let->isLocked || (let->spec && let->spec->alts.empty())) ? 8 : 0);
				emitField(let->name, let->value, flags, let->spec, let->line);
			} else if (st->type == StmtType::MULTI_LET) {
				auto ml = static_cast<MultiLetStmt *>(st);
				for (size_t i = 0; i < ml->names.size(); i++) {
					int flags = (int)(ml->accesses[i] != AccessLevel::PUBLIC ? ml->accesses[i] : access) | (ml->isConsts[i] ? 4 : 0) | (ml->isLocked ? 8 : 0);
					emitField(ml->names[i], i < ml->values.size() ? ml->values[i] : nullptr, flags, nullptr, ml->line);
				}
			}
		}
	};
	body(c->publicBody, AccessLevel::PUBLIC);
	body(c->privateBody, AccessLevel::PRIVATE);
	body(c->protectedBody, AccessLevel::PROTECTED);
	bool ownCtor = false;
	for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody})
		for (auto *st : *b)
			if (st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == "__construct__")
				ownCtor = true;
	if (!ownCtor && !instanceFields.empty()) { // no constructor to carry the field declarations: a hidden initialiser runs them
		FuncStmt init("__fields__", {}, {}, {}, ValueType::NOTYPE, false, false);
		init.line = c->line;
		std::string expr = transpileMethod(cn, &init, (int)AccessLevel::PRIVATE, instanceFields);
		output += "    __y_class_method(__k, " + expr + ", " + std::to_string((int)AccessLevel::PRIVATE) + ", " + line + ", 0);\n";
	}
	output += "    " + var + " = static_cast<ClassObject *>(__k.ref.get());\n";
	output += "    __y_define_class(current_env, " + cppStr(cn) + ", __k, " + line + ", " + col + ");\n";
	output += "    }\n";
	shadowWithEnv(cn);
}
