#include <cstring>
#include "internal.hpp"

// the code of a finally block, in its own scope
// a typed const written as a literal of just that type needs no check; `let const h: float = 3` holds 3.0 and `let const n: int = "a"` raises
bool constFits(const std::shared_ptr<TypeSpec> &spec, Expr *v) {
	if (!spec) return true;
	if (!spec->isPlain()) return false;
	if (v->type == ExprType::NUMBER) {
		auto *n = static_cast<NumberExpr *>(v);
		return n->isFloat ? spec->base == ValueType::FLOAT : spec->base == ValueType::INT && n->raw.size() < 19;
	}
	return (v->type == ExprType::BOOL && spec->base == ValueType::BOOL) || (v->type == ExprType::STRING && spec->base == ValueType::STRING);
}
static std::string constChecked(const std::shared_ptr<TypeSpec> &spec, const std::string &val, const std::string &name, int line, int col) {
	if (!spec) return "__y_const(__y_val(" + val + "))";
	return "[&]() { Value _tv = __y_val(" + val + "); enforceType(_tv, " + specRef(spec->str()) + ", " + cppStr("'" + name + "'") + ", " + std::to_string(line) + ", " + std::to_string(col) + "); return __y_const(_tv); }()";
}
void CppTranspiler::emitFinallyBlock(const std::vector<Stmt *> &body) {
	output += "    {\n";
	output += beginScope("env_restorer");
	for (auto stmt : body)
		transpileStmt(stmt);
	endScope(true);
	output += "    }\n";
}

// The finally code of the open tries (innermost first) while `go(ctx, a, b)` holds, as C++ text: each is marked as run before its
// code (an error from it must not run it a second time). The finally code is transpiled with only the tries outside its own open.
std::string CppTranspiler::unwindTries(size_t, bool (*go)(const TryCtx &, size_t, size_t), size_t a, size_t b) {
	std::string code, saved = output;
	auto savedTries = tryStack;
	output = "";
	for (size_t k = tryStack.size(); k-- > 0 && go(savedTries[k], a, b);) {
		output += "    " + savedTries[k].flag + " = true;\n";
		tryStack.resize(k);
		ntTryStack.push_back(NtTry{"", "", "", funcDepth, true, 0}); // an error from the finally code must not jump to a handler of an open try
		emitFinallyBlock(*savedTries[k].finallyBody);
		ntTryStack.pop_back();
	}
	code = output;
	output = saved;
	tryStack = std::move(savedTries);
	return code;
}

// `return` inside a try with finally: the value is computed first, then the finally code of every open try runs, then it returns
void CppTranspiler::wrapReturn(size_t start) {
	std::string text = output.substr(start);
	output.resize(start);
	std::string unwind = unwindTries(0, [](const TryCtx &, size_t, size_t) { return true; }, 0, 0);
	size_t p;
	// the shape of the return just emitted was recorded by the emitter (lastRetKind): the text holds user strings, so it is never searched for markers
	if (lastRetKind == 'T') {
		output += text;
	} else if (lastRetKind == 'V' || currentFuncNativeReturnType == "void") {
		p = text.rfind("return;"); // the statement ends with it
		output += p == std::string::npos ? text : text.substr(0, p) + unwind + text.substr(p);
	} else if (lastRetKind == 'C') {
		p = text.rfind("return _retVal;"); // the last one in the text is the emitted one
		output += text.substr(0, p) + unwind + text.substr(p);
	} else if ((p = text.find("return ")) == text.find_first_not_of(' ')) { // `    return EXPR;`: the emitted keyword leads the text
		std::string expr = text.substr(p + 7, text.rfind(';') - p - 7), rv = getUniqueVar("_retv");
		if (currentFuncNativeReturnType.find('&') != std::string::npos) // a reference result is read after the finally code
			output += unwind + text;
		else
			output += "    { " + currentFuncNativeReturnType + " " + rv + " = " + expr + ";\n" + unwind + "    return " + rv + "; }\n";
	} else {
		output += text;
	}
}

// the call of an `ntThrow` function that a statement is nothing but (see NtTry), or null
static Expr *ntCandidate(Stmt *s) {
	Expr *v = nullptr;
	switch (s->type) {
	case StmtType::EXPR: v = static_cast<ExprStmt *>(s)->expr; break;
	case StmtType::RETURN: v = static_cast<ReturnStmt *>(s)->value; break;
	case StmtType::LET: {
		auto *l = static_cast<LetStmt *>(s);
		if (l->name.find('.') == std::string::npos) v = l->value;
		break;
	}
	case StmtType::ASSIGN: {
		auto *a = static_cast<AssignStmt *>(s);
		if (a->target && a->target->type == ExprType::VAR) v = a->value;
		break;
	}
	default: break;
	}
	return v && v->type == ExprType::CALL ? v : nullptr;
}
static const char *const NT_MARK = "\x04NTCALL\x05";

void CppTranspiler::transpileStmt(Stmt *s) {
	if (!s || ntBusy || ntTryStack.empty() || ntTryStack.back().blocked || ntTryStack.back().funcDepth != funcDepth || noNt > 0) {
		transpileStmtAt(s);
		return;
	}
	Expr *cand = ntCandidate(s);
	if (!cand) {
		transpileStmtAt(s);
		return;
	}
	ntCand = cand;
	ntNtText.clear();
	ntPlainText.clear();
	ntBusy = true;
	size_t mark = output.size();
	transpileStmtAt(s);
	ntBusy = false;
	ntCand = nullptr;
	if (ntNtText.empty())
		return;
	std::string text = output.substr(mark);
	size_t count = 0;
	for (size_t at = text.find(NT_MARK); at != std::string::npos; at = text.find(NT_MARK, at + 1))
		count++;
	std::string tmp = getUniqueVar("_ntv"), hoist;
	std::string repl = count == 1 ? "std::move(" + tmp + ")" : ntPlainText;
	for (size_t at = text.find(NT_MARK); at != std::string::npos; at = text.find(NT_MARK, at + repl.size()))
		text.replace(at, std::strlen(NT_MARK), repl);
	if (count == 1) {
		NtTry &t = ntTryStack.back();
		t.sites++;
		hoist = "    Value " + tmp + " = " + ntNtText + ";\n    if (__builtin_expect(__y_nt_slot.has_value(), 0)) { " + t.pe + " = std::move(__y_nt_slot); __y_nt_slot.reset(); goto " + t.label + "; }\n";
	}
	output.resize(mark);
	output += hoist + text;
}

void CppTranspiler::transpileStmtAt(Stmt *s) {
	if (!g_usesPos || !s || (s->type != StmtType::ASSIGN && s->type != StmtType::DELETE)) {
		transpileStmtRaw(s);
		return;
	}
	size_t mark = output.size();
	transpileStmtRaw(s);
	std::string text = output.substr(mark);
	output.resize(mark);
	output += "    __Y_AT_STMT(" + std::to_string(s->line) + ", " + std::to_string(s->col) + ", {\n" + text + "    })\n";
}

void CppTranspiler::transpileStmtRaw(Stmt *s) {
	g_curTranspiler = this;
	if (!s)
		return;
	struct TopGuard {
		int &n;
		bool on;
		TopGuard(int &c, bool o) : n(c), on(o) { if (on) n++; }
		~TopGuard() { if (on) n--; }
	} topGuard(topCode, funcDepth == 0 && s->type != StmtType::FUNC && s->type != StmtType::CLASS);
	if (s->type == StmtType::RETURN && !tryStack.empty() && !wrappingReturn) {
		size_t start = output.size();
		wrappingReturn = true;
		transpileStmt(s);
		wrappingReturn = false;
		wrapReturn(start);
		return;
	}


	switch (s->type) {
	case StmtType::LET: {
		if (static_cast<LetStmt *>(s)->isWeak) // this backend would keep the object alive: the field never read None
			unsupportedAt("a `weak` field (only the strict native backend has them: write `#mode=strict` on the first line)", s->line, s->col);
		auto let = static_cast<LetStmt *>(s);
		if (let->name.rfind("self.", 0) == 0 || let->name.rfind("obj.", 0) == 0) {
			transpileFieldLet(let);
			break;
		}
		auto declIt = letDecl.find(s);
		if (!let->isConst && declIt != letDecl.end() && !nativeScopes.empty() && (!let->spec || decls[declIt->second].kind == LocalDecl::NATIVE) &&
			 (decls[declIt->second].kind == LocalDecl::NATIVE || decls[declIt->second].kind == LocalDecl::VALUE)) {
			const LocalDecl &d = decls[declIt->second];
			std::string cpp = getUniqueVar("y_" + let->name); // a fresh name per `let`: a redeclaration may change type
			if (d.kind == LocalDecl::NATIVE) {
				std::string conv = d.type == "long long" ? "__y_to_int" : d.type == "double" ? "__y_to_float" : "__y_to_bool";
				std::string val = exprType(let->value, false) == d.type ? emitNative(let->value, false) : conv + "(" + transpileExpr(let->value) + ")";
				output += "    " + d.type + " " + cpp + " = " + val + ";\n";
			} else {
				std::string val = let->value ? letValue(let->value, transpileExpr(let->value)) : "Value::NoType()";
				output += "    Value " + cpp + " = __y_val(" + val + ");\n";
			}
			nativeScopes.back()[let->name] = {d.kind == LocalDecl::NATIVE ? d.type : "Value", false, false, cpp, d.kind == LocalDecl::NATIVE && let->isLocked};
			shadowConst(let->name);
			if (let->spec)
				setSpec(let->name, SpecInfo{let->spec->str(), "", let->isLocked}); // stores that overflow name the variable like the Env path does
			else
				bindPlain(let->name);
			inheritRefSpec(this, let);
			break;
		}
		if (let->isConst && let->value) {
			shadowWithEnv(let->name);
			std::string cppVar = getUniqueVar("c_" + let->name);
			const bool fits = constFits(let->spec, let->value);
			if (fits && let->value->type == ExprType::NUMBER) {
				auto num = static_cast<NumberExpr *>(let->value);
				if (num->isFloat) {
					declConst("double", cppVar, emitNative(num, false));
					output += "    current_env->declare(\"" + let->name + "\", Value::Float(" + cppVar + "), true, true);\n";
					constScopes.back()[let->name] = {cppVar, ConstType::FLOAT, true};
				} else {
					std::string rawVal = !num->raw.empty() ? num->raw : to_string((long long)num->val);
					bool isBig = false;
					try {
						stoll(rawVal);
					} catch (...) {
						isBig = true;
					}
					if (!isBig) {
						declConst("long long", cppVar, rawVal + "LL");
						output += "    current_env->declare(\"" + let->name + "\", Value::Int(" + cppVar + "), true, true);\n";
						constScopes.back()[let->name] = {cppVar, ConstType::INT, true};
					} else {
						declConst("Value", cppVar, "Value::BigInt(\"" + rawVal + "\")");
						output += "    current_env->declare(\"" + let->name + "\", " + cppVar + ", true, true);\n";
						constScopes.back()[let->name] = {cppVar, ConstType::VALUE, false};
					}
				}
			} else if (fits && let->value->type == ExprType::BOOL) {
				auto b = static_cast<BoolExpr *>(let->value);
				std::string bStr = b->value ? "true" : "false";
				declConst("bool", cppVar, bStr);
				output += "    current_env->declare(\"" + let->name + "\", Value::Bool(" + cppVar + "), true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::BOOL, true};
			} else if (fits && let->value->type == ExprType::STRING) {
				auto str = static_cast<StringExpr *>(let->value);
				declConst("std::string", cppVar, cppStr(str->val));
				output += "    current_env->declare(\"" + let->name + "\", Value::String(" + cppVar + "), true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::STRING, false};
			} else {
				std::string valStr = letValue(let->value, transpileExpr(let->value));
				declConst("Value", cppVar, constChecked(let->spec, valStr, let->name, let->line, let->col));
				output += "    current_env->declare(\"" + let->name + "\", " + cppVar + ", true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::VALUE, false};
			}
		} else {
			if (let->spec) { // `let x: int(5)`: declared default, the value must fit the type, a plain type locks the variable
				const TypeSpec *first = let->spec->alts.empty() ? let->spec.get() : nullptr;
				for (auto &alt : let->spec->alts)
					if (!first && !alt->defaults.empty())
						first = alt.get();
				std::string val;
				bool have = let->value != nullptr;
				if (have) {
					val = letValue(let->value, transpileExpr(let->value));
				} else if (first && !first->defaults.empty() && first->base != ValueType::DICT) {
					have = true;
					std::string items;
					for (Expr *d : first->defaults)
						items += (items.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(d) + ")";
					switch (first->base) {
					case ValueType::LIST: val = "Value::List(std::vector<Value>{" + items + "})"; break;
					case ValueType::SET: val = "__y_set_lit({" + items + "})"; break;
					case ValueType::TUPLE: val = "Value::Tuple(std::vector<Value>{" + items + "})"; break;
					case ValueType::VECTOR: val = "Value::Vector(std::vector<Value>{" + items + "})"; break;
					default: val = transpileExpr(first->defaults[0]); break;
					}
				}
				bool lock = have && let->isLocked; // the VM locks only `:=`; a typed `let` is checked at its assignments (CHECK_TYPE)
				output += "    { Value _tv = " + (have ? "__y_val(" + val + ")" : std::string("Value::NoType()")) + "; ";
				if (have)
					output += "enforceType(_tv, " + specRef(let->spec->str()) + ", " + cppStr("'" + let->name + "'") + ", " + std::to_string(let->line) + ", " + std::to_string(let->col) + "); ";
				output += "current_env->declare(" + cppStr(let->name) + ", _tv, " + (lock ? "true" : "false") + ", _tv.type == ValueType::REFERENCE && _tv.isConst); }\n";
				shadowWithEnv(let->name);
				setSpec(let->name, SpecInfo{let->spec->str(), "", let->isLocked});
				break;
			}
			string valStr = let->value ? letValue(let->value, transpileExpr(let->value)) : "Value::NoType()";
			output += "    __y_let(current_env, \"" + let->name + "\", __y_val(" + valStr + "), " +
						 (let->isLocked ? "true" : "false") + ", " +
						 (let->isConst ? "true" : "false") + ");\n";
			shadowWithEnv(let->name);
			bindPlain(let->name);
			inheritRefSpec(this, let);
		}
		break;
	}
	case StmtType::MULTI_LET: {
		auto ml = static_cast<MultiLetStmt *>(s);
		if (ml->unpack && !ml->values.empty() && ml->values[0]) { // one value unpacked into every name
			for (auto &n : ml->names) { shadowWithEnv(n); bindPlain(n); }
			output += "    { auto _un = __y_unpack(__y_val(" + transpileExpr(ml->values[0]) + "), " + std::to_string(ml->names.size()) + ", " + std::to_string(ml->line) + ", " + std::to_string(ml->col) + ");\n";
			for (size_t i = 0; i < ml->names.size(); i++)
				output += "    current_env->declare(" + cppStr(ml->names[i]) + ", _un[" + std::to_string(i) + "], " + (ml->isLocked ? "true" : "false") + (ml->isConsts[i] ? ", true" : ", false") + ");\n";
			output += "    }\n";
			break;
		}
		for (size_t i = 0; i < ml->names.size(); i++) {
			std::string name = ml->names[i];
			shadowWithEnv(name);
			Expr *val = (i < ml->values.size()) ? ml->values[i] : nullptr;
			bool isConst = (i < ml->isConsts.size()) ? ml->isConsts[i] : false;
			bool isLocked = ml->isLocked;
			if (isConst && val) {
				std::string cppVar = getUniqueVar("c_" + name);
				const std::shared_ptr<TypeSpec> csp = i < ml->specs.size() && !ml->unpack ? ml->specs[i] : nullptr;
				const bool fits = constFits(csp, val);
				if (fits && val->type == ExprType::NUMBER) {
					auto num = static_cast<NumberExpr *>(val);
					if (num->isFloat) {
						declConst("double", cppVar, emitNative(num, false));
						output += "    current_env->declare(\"" + name + "\", Value::Float(" + cppVar + "), true, true);\n";
						constScopes.back()[name] = {cppVar, ConstType::FLOAT, true};
					} else {
						std::string rawVal = !num->raw.empty() ? num->raw : to_string((long long)num->val);
						bool isBig = false;
						try {
							stoll(rawVal);
						} catch (...) {
							isBig = true;
						}
						if (!isBig) {
							declConst("long long", cppVar, rawVal + "LL");
							output += "    current_env->declare(\"" + name + "\", Value::Int(" + cppVar + "), true, true);\n";
							constScopes.back()[name] = {cppVar, ConstType::INT, true};
						} else {
							declConst("Value", cppVar, "Value::BigInt(\"" + rawVal + "\")");
							output += "    current_env->declare(\"" + name + "\", " + cppVar + ", true, true);\n";
							constScopes.back()[name] = {cppVar, ConstType::VALUE, false};
						}
					}
				} else if (fits && val->type == ExprType::BOOL) {
					auto b = static_cast<BoolExpr *>(val);
					std::string bStr = b->value ? "true" : "false";
					declConst("bool", cppVar, bStr);
					output += "    current_env->declare(\"" + name + "\", Value::Bool(" + cppVar + "), true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::BOOL, true};
				} else if (fits && val->type == ExprType::STRING) {
					auto str = static_cast<StringExpr *>(val);
					declConst("std::string", cppVar, cppStr(str->val));
					output += "    current_env->declare(\"" + name + "\", Value::String(" + cppVar + "), true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::STRING, false};
				} else {
					std::string valStr = transpileExpr(val);
					declConst("Value", cppVar, constChecked(csp, valStr, name, ml->line, ml->col));
					output += "    current_env->declare(\"" + name + "\", " + cppVar + ", true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::VALUE, false};
				}
			} else if (i < ml->specs.size() && ml->specs[i] && !ml->unpack) { // `let a, b: int = 1, 2`: each typed name is checked like a single typed let
				const auto &sp = ml->specs[i];
				bool have = val != nullptr;
				std::string valCode = have ? letValue(val, transpileExpr(val)) : "";
				if (!have) { // `let a: int(7), b: str("s")`: the declared default is the value
					const TypeSpec *first = sp->alts.empty() ? sp.get() : nullptr;
					for (auto &alt : sp->alts)
						if (!first && !alt->defaults.empty())
							first = alt.get();
					if (first && !first->defaults.empty() && first->base != ValueType::DICT) {
						have = true;
						std::string items;
						for (Expr *d : first->defaults)
							items += (items.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(d) + ")";
						switch (first->base) {
						case ValueType::LIST: valCode = "Value::List(std::vector<Value>{" + items + "})"; break;
						case ValueType::SET: valCode = "__y_set_lit({" + items + "})"; break;
						case ValueType::TUPLE: valCode = "Value::Tuple(std::vector<Value>{" + items + "})"; break;
						case ValueType::VECTOR: valCode = "Value::Vector(std::vector<Value>{" + items + "})"; break;
						default: valCode = transpileExpr(first->defaults[0]); break;
						}
					}
				}
				bool lock = have && isLocked;
				output += "    { Value _tv = " + (have ? "__y_val(" + valCode + ")" : std::string("Value::NoType()")) + "; ";
				if (have)
					output += "enforceType(_tv, " + specRef(sp->str()) + ", " + cppStr("'" + name + "'") + ", " + std::to_string(ml->line) + ", " + std::to_string(ml->col) + "); ";
				output += "current_env->declare(" + cppStr(name) + ", _tv, " + (lock ? "true" : "false") + ", _tv.type == ValueType::REFERENCE && _tv.isConst); }\n";
				bindPlain(name);
				setSpec(name, SpecInfo{sp->str(), "", false});
			} else {
				bindPlain(name);
				std::string valStr = val ? "__y_val(" + letValue(val, transpileExpr(val)) + ")" : "Value::NoType()";
				output += "    current_env->declare(\"" + name + "\", " + valStr + ", " +
							 (isLocked ? "true" : "false") + ", " +
							 (isConst ? "true" : "false") + ");\n";
			}
		}
		break;
	}
	case StmtType::ASSIGN: {
		auto assign = static_cast<AssignStmt *>(s);
		if (assign->op == TokenType::AND_EQ || assign->op == TokenType::OR_EQ || assign->op == TokenType::XOR_EQ) {
			// `x &= v` / `|=` / `^=` are logical (`x = x and v`, the operand semantics of and / or, a bool for xor)
			BinExpr logical(assign->target, assign->value, assign->op == TokenType::AND_EQ ? TokenType::AND : assign->op == TokenType::OR_EQ ? TokenType::OR : TokenType::XOR);
			AssignStmt plain(assign->target, TokenType::ASSIGN, &logical);
			logical.bar = true;
			plain.line = assign->line;
			plain.col = assign->col;
			transpileStmt(&plain);
			break;
		}
		if (assign->target->type == ExprType::VAR) {
			auto v = static_cast<VarExpr *>(assign->target);
			if (assign->op == TokenType::ASSIGN && assign->value && assign->value->type == ExprType::OWNERSHIP &&
				 static_cast<OwnershipExpr *>(assign->value)->mode == CopyMode::REF && !lookupConst(v->name)) {
				// `r = @y` rebinds the reference variable (a plain `r = 9` writes through it)
				auto *nv = lookupNativeVar(v->name);
				if (nv && nv->cppType == "Value" && !nv->isConst)
					output += "    __y_rebind(" + (nv->cppName.empty() ? v->name : nv->cppName) + ", __y_val(" + transpileExpr(assign->value) + "));\n";
				else if (!nv)
					output += "    __y_rebind_env(current_env, \"" + v->name + "\", __y_val(" + transpileExpr(assign->value) + "));\n";
				if (!nv || (nv->cppType == "Value" && !nv->isConst))
					break;
			}
			if (lookupConst(v->name)) {
				bool global = false; // a global const names itself in the error, a local one does not
				for (auto it = constScopes.rbegin(); it != constScopes.rend(); ++it)
					if (it->count(v->name)) {
						global = (std::next(it) == constScopes.rend());
						break;
					}
				output += "    throw ConstError(__y_const_msg(current_env, " + cppStr(v->name) + ", " + cppStr(global ? "Cannot assign to const variable '" + v->name + "'" : "Cannot assign to const variable") + "), 0, 0);\n";
				break;
			}
			if (auto *numOne = dynamic_cast<NumberExpr *>(assign->value)) { // `x += 1` / `x -= 1` act like `x++` / `x--` (the VM's OP_INCDEC): an object answers with __increment__
				auto *nv0 = lookupNativeVar(v->name);
				if ((assign->op == TokenType::PLUS_EQ || assign->op == TokenType::MINUS_EQ) && numOne->val == 1 && !numOne->isFloat && (!nv0 || nv0->cppType == "Value") && !(nv0 && nv0->isConst)) {
					IncDecExpr incDec(assign->target, assign->op == TokenType::PLUS_EQ, true);
					stmtIncDec = true;
					std::string code = transpileExpr(&incDec);
					stmtIncDec = false;
					output += "    " + code + ";\n";
					break;
				}
			}
			if (auto *nv = lookupNativeVar(v->name)) {
				if (nv->isConst) {
					output += std::string("    throw ConstError(\"Cannot assign to const ") + (nv->isRef ? "reference" : "variable") + "\", 0, 0);\n";
					break;
				}
				std::string cpp = nv->cppName.empty() ? v->name : nv->cppName;
				if (nv->cppType == "Value") {
					std::string val = "__y_val(" + (assign->op == TokenType::ASSIGN ? letValue(assign->value, transpileExpr(assign->value)) : transpileExpr(assign->value)) + ")"; // `b = a` copies like `let b = a`
					if (assign->op == TokenType::PLUS_EQ && nv->si.spec.empty() && !nv->isParam) { // `s += x` appends in place when nothing else holds the string
						const std::string rhsCode = val.substr(8, val.size() - 9); // val is "__y_val(<code>)"
						if (assign->value->type == ExprType::VAR && rhsCode.rfind("__y_rd(", 0) == 0 && rhsCode != "__y_rd(" + cpp + ")") // another boxed local, read in place
							val = rhsCode;
						else if (assign->value->type == ExprType::INDEX && rhsCode.rfind("__y_get_index(", 0) == 0 && rhsCode.back() == ')' && rhsCode.find("[&]") == std::string::npos) { // an element, read in place
							output += "    __y_iadd_to_ix(" + cpp + ", " + rhsCode.substr(14) + ";\n";
							break;
						}
						output += "    __y_iadd_to(" + cpp + ", " + val + ");\n";
						break;
					}
					if (assign->op == TokenType::ASSIGN && !nv->si.spec.empty()) // a reference to a typed variable
						val = "__y_typed(" + val + ", " + specRef(nv->si.spec) + ", " + cppStr(nv->si.owner.empty() ? v->name : nv->si.owner) + ")";
					const char *helper = assign->op == TokenType::PLUS_EQ ? "__y_iadd" : assign->op == TokenType::MINUS_EQ ? "__y_isub" : assign->op == TokenType::STAR_EQ ? "__y_imul" : assign->op == TokenType::DIV_EQ ? "__y_idiv" : nullptr;
					if (helper)
						val = std::string(helper) + "(__y_rd(" + cpp + "), " + val + ")";
					else if (!compoundCall(assign->op, "x", "y").empty())
						val = compoundCall(assign->op, "__y_rd(" + cpp + ")", val);
					if (assign->op != TokenType::ASSIGN && !nv->si.spec.empty()) // a compound result must fit the declared type too
						val = "__y_typed(" + val + ", " + specRef(nv->si.spec) + ", " + cppStr(nv->si.owner.empty() ? v->name : nv->si.owner) + ")";
					output += std::string(nv->isParam ? "    __y_assign_param(" : "    __y_assign_local(") + cpp + ", " + val + ");\n";
					break;
				}
				std::string bt = baseCppType(nv->cppType);
				if (isNativeType(bt) && (assign->op == TokenType::ASSIGN || compoundOp(assign->op) != TokenType::ASSIGN)) {
					BinExpr bin(assign->target, assign->value, compoundOp(assign->op));
					Expr *rhs = assign->op == TokenType::ASSIGN ? assign->value : &bin;
					if (exprType(rhs, true) == bt) { // stores into typed ints are overflow-checked, like the VM's type lock
						g_ckName = (nv->si.spec == "int()" && !(assign->op != TokenType::ASSIGN && nv->si.locked)) ? v->name : "";
						output += "    " + cpp + " = " + emitNative(rhs, true) + ";\n";
						g_ckName.clear();
						break;
					}
				}
					if (!nv->si.spec.empty() && !nv->isParam && !nv->isRef && (nv->cppType == "long long" || nv->cppType == "double" || nv->cppType == "bool") && (assign->op == TokenType::ASSIGN || !compoundCall(assign->op, "x", "y").empty())) {
						// a typed local (`let s: int`) kept native; this right side is not statically typed: the Env path's checks at run time
						const std::string kind = nv->cppType == "long long" ? "int" : nv->cppType == "double" ? "float" : "bool";
						const std::string nm = cppStr(nv->si.owner.empty() ? v->name : nv->si.owner);
						std::string rv = "__y_val(" + transpileExpr(assign->value) + ")";
						if (assign->op == TokenType::ASSIGN) {
							output += "    " + cpp + " = __y_st_" + kind + "(" + rv + ", " + nm + ");\n";
						} else if (kind != "bool" && (assign->op == TokenType::PLUS_EQ || assign->op == TokenType::MINUS_EQ || assign->op == TokenType::STAR_EQ)) {
							const char *o = assign->op == TokenType::PLUS_EQ ? "add" : assign->op == TokenType::MINUS_EQ ? "sub" : "mul";
							output += "    " + cpp + " = __y_st_" + kind + "_" + o + "(" + cpp + ", " + rv + ", " + nm + ");\n";
						} else {
							const std::string cur = kind == "int" ? "Value::Int(" + cpp + ")" : kind == "float" ? "Value::Float(" + cpp + ")" : "Value::Bool(" + cpp + ")";
							output += "    " + cpp + " = __y_st_" + kind + "(" + compoundCall(assign->op, cur, rv) + ", " + nm + ");\n";
						}
						break;
					}
					if (assign->op != TokenType::ASSIGN && (nv->cppType == "long long" || nv->cppType == "long long&") && !compoundCall(assign->op, "x", "y").empty()) {
						// a right side that is not statically an int: the VM's arithmetic (BigInt, float), then the type lock decides (a raw C++ operator would wrap)
						output += "    " + cpp + " = " + (nv->cppType == "long long&" ? "__y_to_int_ref(" : "__y_to_int(") + compoundCall(assign->op, "__y_val(" + cpp + ")", "__y_val(" + transpileExpr(assign->value) + ")") + ");\n";
						break;
					}
					const std::string rhsType = nv->cppType == "double&" || nv->cppType == "bool&" ? exprType(assign->value, false) : "";
					if (assign->op != TokenType::ASSIGN && (nv->cppType == "bool&" || (nv->cppType == "double&" && rhsType != "double" && rhsType != "long long")) && !compoundCall(assign->op, "x", "y").empty()) { // `p += v` through `@p: float`: likewise
						output += "    " + cpp + (nv->cppType == "bool&" ? " = __y_to_bool_ref(" : " = __y_to_float_ref(") + compoundCall(assign->op, "__y_val(" + cpp + ")", "__y_val(" + transpileExpr(assign->value) + ")") + ");\n";
						break;
					}
					string valStr = transpileExpr(assign->value);
					// a typed parameter, `:=` or typed local: a value of another type is the lock's error, never converted (`b = 2.5` into an int)
					const bool strictLock = assign->op == TokenType::ASSIGN && (nv->isLocked || !nv->si.spec.empty()) && !nv->isRef && exprType(assign->value, false) != baseCppType(nv->cppType);
					if (strictLock && nv->cppType == "long long") {
						valStr = "__y_to_int(__y_val(" + valStr + "))";
					} else if (strictLock && nv->cppType == "double") {
						valStr = "__y_lock_float(__y_val(" + valStr + "))";
					} else if (strictLock && nv->cppType == "bool") {
						valStr = "__y_lock_bool(__y_val(" + valStr + "))";
					} else if (strictLock && nv->cppType == "std::string") {
						valStr = "__y_lock_str(__y_val(" + valStr + "))";
					} else if (nv->cppType == "long long" || nv->cppType == "long long&") {
						valStr = std::string(nv->cppType == "long long&" ? "__y_to_int_ref(" : "__y_to_int(") + valStr + ")";
					} else if (nv->cppType == "double" || nv->cppType == "double&") {
						valStr = (nv->cppType == "double&" ? "__y_to_float_ref(" : "__y_to_float(") + valStr + ")";
					} else if (nv->cppType == "bool" || nv->cppType == "bool&") {
						valStr = (nv->cppType == "bool&" ? "__y_to_bool_ref(" : "__y_to_bool(") + valStr + ")";
				} else if (nv->cppType == "std::string" || nv->cppType == "std::string&") {
					valStr = "__y_to_str(" + valStr + ")";
				}
				if (assign->op == TokenType::ASSIGN) {
					output += "    " + cpp + " = " + valStr + ";\n";
				} else if (assign->op == TokenType::PLUS_EQ) {
					output += "    " + cpp + " += " + valStr + ";\n";
				} else if (assign->op == TokenType::MINUS_EQ) {
					output += "    " + cpp + " -= " + valStr + ";\n";
				} else if (assign->op == TokenType::STAR_EQ) {
					output += "    " + cpp + " *= " + valStr + ";\n";
				} else if (assign->op == TokenType::DIV_EQ) {
					output += "    " + cpp + " /= " + valStr + ";\n";
				} else if (!compoundCall(assign->op, "x", "y").empty() && (nv->cppType == "long long" || nv->cppType == "double" || nv->cppType == "bool")) {
					output += "    " + cpp + " = " + (nv->cppType == "long long" ? "__y_to_int" : nv->cppType == "double" ? "__y_to_float" : "__y_to_bool") + "(" +
								 compoundCall(assign->op, "__y_val(" + cpp + ")", "__y_val(" + transpileExpr(assign->value) + ")") + ");\n";
				} else {
					output += "    " + cpp + " = " + valStr + ";\n";
				}
				break;
			}
			string valStr = transpileExpr(assign->value);
			string varName = "\"" + v->name + "\"";
			if (const SpecInfo *si = assign->op == TokenType::ASSIGN ? findSpec(v->name) : nullptr) {
				output += "    __y_assign(current_env, " + varName + ", __y_typed(__y_val(" + letValue(assign->value, valStr) + "), " + specRef(si->spec) + ", " + cppStr(si->owner.empty() ? v->name : si->owner) + "));\n";
			} else if (assign->op == TokenType::ASSIGN) {
				output += "    __y_assign(current_env, " + varName + ", __y_val(" + letValue(assign->value, valStr) + "));\n";
			} else {
				// a compound assignment on a typed variable keeps the type lock, like `=` and `++`
					std::string cur = "__y_get(current_env, " + varName + ")", nval, pre;
					if (hasCall(assign->value)) { // the VM reads the variable first, then runs the right side: take the value now
						pre = "Value _cu = " + cur + "; Value _rv = __y_val(" + valStr + "); ";
						cur = "_cu";
						valStr = "_rv";
					}
				if (assign->op == TokenType::PLUS_EQ) nval = "__y_iadd(" + cur + ", __y_val(" + valStr + "))";
				else if (assign->op == TokenType::MINUS_EQ) nval = "__y_isub(" + cur + ", __y_val(" + valStr + "))";
				else if (assign->op == TokenType::STAR_EQ) nval = "__y_imul(" + cur + ", __y_val(" + valStr + "))";
				else if (assign->op == TokenType::DIV_EQ) nval = "__y_idiv(" + cur + ", __y_val(" + valStr + "))";
				else if (!compoundCall(assign->op, "x", "y").empty()) nval = compoundCall(assign->op, cur, "__y_val(" + valStr + ")");
				else nval = "__y_val(" + valStr + ")";
				if (const SpecInfo *vs = findSpec(v->name))
					nval = "__y_typed(" + nval + ", " + specRef(vs->spec) + ", " + cppStr(vs->owner.empty() ? v->name : vs->owner) + ")";
				output += pre.empty() ? "    __y_assign(current_env, " + varName + ", " + nval + ");\n" : "    { " + pre + "__y_assign(current_env, " + varName + ", " + nval + "); }\n";
				}
			} else if (assign->target->type == ExprType::INDEX) {
			auto idx = static_cast<IndexExpr *>(assign->target);
			string baseStr = transpileExpr(idx->base);
			if (auto bv = dynamic_cast<VarExpr *>(idx->base))
				if (lookupConst(bv->name)) baseStr = "__y_const(__y_val(" + baseStr + "))"; // a const string / number keeps its flag here
			string idxStr = operand(idx->index);
				string valStr = "__y_val(" + transpileExpr(assign->value) + ")";
				// base, index, (for `op=`: the element, read once), then the value: each evaluated once, in that order
				std::string cur;
				if (assign->op != TokenType::ASSIGN && !compoundCall(assign->op, "x", "y").empty()) {
					if (hasCall(idx->base) || hasCall(idx->index) || hasCall(assign->value)) {
						cur = "Value _sc = __y_get_index(_sb, _si, " + std::to_string(s->line) + ", " + std::to_string(s->col) + "); ";
						valStr = compoundCall(assign->op, "_sc", valStr);
					} else
						valStr = compoundCall(assign->op, "__y_get_index(" + baseStr + ", " + idxStr + ")", valStr);
				}
				output += "    { auto &&_sb = " + baseStr + "; auto &&_si = " + idxStr + "; " + cur + "auto &&_sv = " + valStr + "; __y_set_index(_sb, _si, _sv); }\n";
		} else if (assign->target->type == ExprType::GET) {
			auto g = static_cast<GetExpr *>(assign->target);
			std::string setOp = newOp("OP_SET_PROPERTY", 2, g->name, std::to_string(assign->lockType ? 8 : 0), s->line, s->col);
			std::string tmp = getUniqueVar("_o");
				std::string val = "__y_val(" + transpileExpr(assign->value) + ")";
				std::string cur, fastAdd;
				if (assign->op != TokenType::ASSIGN) {
					// `o.f op= v` reads the field, applies the in-place operator (objects: __plus_eq__, ...) and stores
					std::string getOp = newOp("OP_GET_PROPERTY", 1, g->name, "", s->line, s->col);
					if (assign->op == TokenType::PLUS_EQ && !hasCall(assign->value) && !g_usesPos) // an int field grows in place when the sites' caches allow it
						fastAdd = "__y_field_iadd(" + setOp + ", " + getOp + ", " + tmp + ", " + val + ")";
					if (hasCall(assign->value)) { // the field is read before the right side runs
						cur = "Value _cf = __y_get_prop(" + getOp + ", " + tmp + "); ";
						val = compoundCall(assign->op, "_cf", val);
					} else
						val = compoundCall(assign->op, "__y_get_prop(" + getOp + ", " + tmp + ")", val);
				}
				std::string objText = transpileExpr(g->object);
				bool inPlace = objText == "__y_rd(self)" || objText == "__y_rd(obj)"; // a method's own receiver is a const reference parameter: nothing can rebind it
				output += "    { " + std::string(inPlace ? "const Value &" : "Value ") + tmp + " = " + (inPlace ? "__y_cv(" : "__y_val(") + objText + "); " + cur + (fastAdd.empty() ? "__y_set_prop(" + setOp + ", " + tmp + ", " + val + ")" : fastAdd) + "; }\n";
		}
		break;
	}
	case StmtType::MULTI_ASSIGN: {
		// `a, b = b, a`: evaluate every value first, then assign each target (as the VM does)
		auto ma = static_cast<MultiAssignStmt *>(s);
		output += "    {\n";
		beginScope("");
		std::vector<std::string> temps;
		bool unpackOne = ma->unpack && ma->values.size() == 1;
		if (unpackOne) {
			output += "    auto _mu = __y_unpack(__y_val(" + transpileExpr(ma->values[0]) + "), " + std::to_string(ma->targets.size()) + ", " + std::to_string(ma->line) + ", " + std::to_string(ma->col) + ");\n";
			for (size_t i = 0; i < ma->targets.size(); i++) {
				std::string tmp = getUniqueVar("_ma");
				output += "    Value " + tmp + " = _mu[" + std::to_string(i) + "];\n";
				temps.push_back(tmp);
			}
		}
		for (size_t i = 0; i < ma->values.size() && !unpackOne; i++) {
			std::string tmp = getUniqueVar("_ma");
			output += "    Value " + tmp + " = __y_val(" + transpileExpr(ma->values[i]) + ");\n";
			temps.push_back(tmp);
		}
		for (size_t k = std::min(ma->targets.size(), temps.size()); k-- > 0;) { // last target first, as the VM pops its values (matters for the type-lock error and destructors)
			size_t i = k;
			std::string name = "__ma_value_" + std::to_string(i);
			nativeScopes.back()[name] = {"Value", false, false, temps[i]};
			VarExpr tmpVar(name);
			AssignStmt as(ma->targets[i], TokenType::ASSIGN, &tmpVar);
			tmpVar.line = as.line = ma->line; // the place of a type error
			tmpVar.col = as.col = ma->col;
			transpileStmt(&as);
		}
		endScope(false);
		output += "    }\n";
		break;
	}
	case StmtType::IF: {
		auto ifStmt = static_cast<IfStmt *>(s);
		IfChain chain(ifStmt->elifs.size() + 1, ifStmt->elifs.size() >= 50 ? "__chain_" + std::to_string(g_switchCounter++) : "");
		output += chain.begin("    ") + "    if (" + transpileCond(ifStmt->condition) + ") {\n";
		output += beginScope("env_restorer");
		for (auto stmt : ifStmt->body)
			transpileStmt(stmt);
		endScope(true);
		output += "    }\n";
		for (const auto &elif : ifStmt->elifs) {
			output += "    " + chain.next("    ") + "if (" + transpileCond(elif.first) + ") {\n";
			output += beginScope("env_restorer");
			for (auto stmt : elif.second)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		if (!ifStmt->elseBody.empty()) {
			output += "    else {\n";
			output += beginScope("env_restorer");
			for (auto stmt : ifStmt->elseBody)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		output += chain.end("    ");
		break;
	}
	case StmtType::WHILE: {
		auto wStmt = static_cast<WhileStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_loop");
		output += "        while (" + transpileCond(wStmt->condition) + ") {\n";
		const bool _bs = programHasDelete || bodyNeedsScope(this, wStmt->body); // a locked or const `let` of the body must not survive into the next iteration
		output += beginScope(_bs ? "env_restorer_body" : "");
		for (auto stmt : wStmt->body)
			transpileStmt(stmt);
		endScope(_bs);
		endScope(true);
		output += "        }\n";
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::DO_WHILE: {
		auto dw = static_cast<DoWhileStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_loop");
		output += "        do {\n";
		const bool _bs = programHasDelete || bodyNeedsScope(this, dw->body); // a locked or const `let` of the body must not survive into the next iteration
		output += beginScope(_bs ? "env_restorer_body" : "");
		for (auto stmt : dw->body)
			transpileStmt(stmt);
		endScope(_bs);
		output += "        } while (" + transpileCond(dw->condition) + ");\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::FOR: {
		auto fStmt = static_cast<ForStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_outer");
		for (auto stmt : fStmt->inits)
			transpileStmt(stmt);
		output += "        for (; " + transpileCond(fStmt->condition) + "; ";
		if (!fStmt->steps.empty()) {
			output += "[&]() {\n";
			noNt++;
			for (auto stmt : fStmt->steps)
				transpileStmt(stmt);
			noNt--;
			output += "        }()";
		}
		output += ") {\n";
		const bool _bs = programHasDelete || bodyNeedsScope(this, fStmt->body); // a locked or const `let` of the body must not survive into the next iteration
		output += beginScope(_bs ? "env_restorer_body" : "");
		for (auto stmt : fStmt->body)
			transpileStmt(stmt);
		endScope(_bs);
		output += "        }\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::FOR_EACH: {
		auto fe = static_cast<ForEachStmt *>(s);
		struct RefVars { // `for @x in xs`: x is a name for the element itself
			std::multiset<std::string> &all;
			std::vector<std::string> own;
			~RefVars() { for (auto &n : own) all.erase(all.find(n)); }
		} refVars{refLoopVars, {}};
		for (size_t i = 0; i < fe->loopVars.size() && i < fe->isRef.size(); i++)
			if (fe->isRef[i])
				refLoopVars.insert(fe->loopVars[i]), refVars.own.push_back(fe->loopVars[i]);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, true});
		auto rl = letDecl.find(s);
		bool nativeBounds = true;
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit)
			for (auto a : static_cast<CallExpr *>(fe->collections[0])->args)
				if (exprType(a, false) != "long long") nativeBounds = false;
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit && decls[rl->second].kind == LocalDecl::VALUE && !nativeBounds) {
			// `for i in range(..)` with bounds of any type: the loop variable is a boxed local, the bounds are evaluated once (__YRangeLoop)
			auto call = static_cast<CallExpr *>(fe->collections[0]);
			std::string id = std::to_string(loopId), idx = "_iter_idx_" + id, args;
			for (size_t i = 0; i < call->args.size(); i++)
				args += (i ? ", " : "") + std::string("__y_val(") + transpileExpr(call->args[i]) + ")";
			std::string cpp = getUniqueVar("y_" + fe->loopVars[0]);
			output += "    {\n";
			output += beginScope("env_restorer_outer");
			output += "        __YRangeLoop _rl_" + id + "(__y_site<__COUNTER__>(), current_env, {" + args + "});\n";
			output += "        long long " + idx + " = 0;\n";
			output += "        for (;; " + idx + "++) {\n";
			output += "            Value " + cpp + ";\n";
			output += "            if (!_rl_" + id + ".next(" + idx + ", " + cpp + ")) break;\n";
			const bool _bs = programHasDelete || bodyNeedsScope(this, fe->body, fe->loopVars); // a locked or const `let` of the body must not survive into the next iteration
			output += beginScope(_bs ? "env_restorer_body" : "");
			nativeScopes.back()[fe->loopVars[0]] = {"Value", false, false, cpp};
			shadowConst(fe->loopVars[0]);
			for (auto stmt : fe->body)
				transpileStmt(stmt);
			endScope(_bs);
			output += "        }\n";
			endScope(true);
			output += "    }\n";
			loopStack.pop_back();
			break;
		}
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit && (decls[rl->second].kind == LocalDecl::NATIVE || decls[rl->second].kind == LocalDecl::VALUE)) {
			// `for i in range(..)` with a variable nothing reaches by name: a C++ loop on long long (range arguments and counter as the VM's range does)
			const LocalDecl &d = decls[rl->second];
			auto call = static_cast<CallExpr *>(fe->collections[0]);
			std::string idx = "_iter_idx_" + std::to_string(loopId), id = std::to_string(loopId);
			std::string a0 = "0LL", a1, a2 = "1LL";
			if (call->args.size() == 1) {
				a1 = emitNative(call->args[0], false);
			} else {
				a0 = emitNative(call->args[0], false);
				a1 = emitNative(call->args[1], false);
				if (call->args.size() == 3)
					a2 = emitNative(call->args[2], false);
			}
			std::string cpp = getUniqueVar("y_" + fe->loopVars[0]);
			output += "    {\n";
			output += beginScope("env_restorer_outer");
			output += "        long long _rs_" + id + " = " + a0 + ", _re_" + id + " = " + a1 + ", _rt_" + id + " = " + a2 + ";\n";
			output += "        __y_range_check(_rs_" + id + ", _re_" + id + ", _rt_" + id + ");\n";
			output += "        long long " + idx + " = 0;\n";
			output += "        for (;; " + idx + "++) {\n";
			output += "            if (" + idx + " < 0) " + idx + " = 0; // `skip -n` past the start begins again\n";
			output += "            long long _cur_" + id + ";\n";
			output += "            if (!__y_range_at(_rs_" + id + ", _rt_" + id + ", " + idx + ", _re_" + id + ", _cur_" + id + ")) break;\n";
			output += std::string("            ") + (d.kind == LocalDecl::NATIVE ? "long long " + cpp + " = _cur_" + id : "Value " + cpp + " = Value::Int(_cur_" + id + ")") + ";\n";
			const bool _bs = programHasDelete || bodyNeedsScope(this, fe->body, fe->loopVars); // a locked or const `let` of the body must not survive into the next iteration
			output += beginScope(_bs ? "env_restorer_body" : "");
			nativeScopes.back()[fe->loopVars[0]] = {d.kind == LocalDecl::NATIVE ? d.type : "Value", false, false, cpp};
			shadowConst(fe->loopVars[0]);
			for (auto stmt : fe->body)
				transpileStmt(stmt);
			endScope(_bs);
			output += "        }\n";
			endScope(true);
			output += "    }\n";
			loopStack.pop_back();
			break;
		}
		output += "    {\n";
		output += beginScope("env_restorer_outer");
 		auto vl = letDecl.find(s);
		bool valueVar = vl != letDecl.end() && decls[vl->second].kind == LocalDecl::VALUE;
		std::string valueCpp = valueVar ? getUniqueVar("y_" + fe->loopVars[0]) : "";
		const bool _bs = programHasDelete || bodyNeedsScope(this, fe->body, fe->loopVars); // a locked or const `let` of the body must not survive into the next iteration
		if (!valueVar && !_bs)
			for (const auto &lv : fe->loopVars)
				shadowWithEnv(lv);
		output += "        long long _iter_idx_" + std::to_string(loopId) + " = 0;\n";
		bool isDictUnpack = (fe->collections.size() == 1 && fe->loopVars.size() == 2);
		std::string idxVar = "_iter_idx_" + std::to_string(loopId), lp = "_lp_" + std::to_string(loopId);
		unsigned refMask = 0, constMask = 0;
		for (size_t i = 0; i < fe->loopVars.size() && i < fe->isRef.size(); i++)
			if (fe->isRef[i])
				refMask |= 1u << i;
		for (size_t i = 0; i < fe->loopVars.size() && i < fe->isConst.size(); i++)
			if (fe->isConst[i])
				constMask |= 1u << i;
		if (isDictUnpack) {
			output += "        __YLoop " + lp + "(" + transpileExpr(fe->collections[0]) + ", " + std::to_string(refMask) + "u, true, " + std::to_string(constMask) + "u);\n";
		} else if (fe->collections.size() == 1 && fe->loopVars.size() > 2) {
			output += "        __YLoop " + lp + "(" + transpileExpr(fe->collections[0]) + ", (size_t)" + std::to_string(fe->loopVars.size()) + ", " + std::to_string(constMask) + "u, nullptr);\n";
		} else {
			std::string cols;
			for (auto col : fe->collections)
				cols += (cols.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(col) + ")";
			output += "        __YLoop " + lp + "(std::vector<Value>{" + cols + "}, " + std::to_string(refMask) + "u, " + std::to_string(constMask) + "u);\n";
		}
		output += "        for (; " + lp + ".next(" + idxVar + "); " + idxVar + "++) {\n";
		output += beginScope(_bs ? "env_restorer_body" : "");
		if (!valueVar && _bs)
			for (const auto &lv : fe->loopVars)
				shadowWithEnv(lv); // the variables of the loop live in the scope of the round
		if (valueVar) {
			output += "            Value " + valueCpp + " = " + lp + ".v[0];\n";
			nativeScopes.back()[fe->loopVars[0]] = {"Value", false, false, valueCpp};
			shadowConst(fe->loopVars[0]);
		} else
			for (size_t i = 0; i < fe->loopVars.size(); i++)
				output += "            __y_bind_loop(current_env, \"" + fe->loopVars[i] + "\", " + lp + ".v[" + std::to_string(i) + "]);\n";
		for (auto stmt : fe->body)
			transpileStmt(stmt);
		endScope(_bs);
		output += "        }\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::SKIP: {
		auto sk = static_cast<SkipStmt *>(s);
		if (!loopStack.empty() && !loopStack.back().second && sk->count && sk->count->type == ExprType::NUMBER && !static_cast<NumberExpr *>(sk->count)->isFloat && static_cast<NumberExpr *>(sk->count)->val == 1) {
			ContinueStmt cont; // D172: a plain `skip` in a while / do-while / for loop is `continue`
			cont.line = s->line;
			cont.col = s->col;
			transpileStmt(&cont);
			break;
		}
		if (loopStack.empty() || !loopStack.back().second) {
			output += "    /* ERROR: skip statement outside of for-each loop */\n";
			break;
		}
		int loopId = loopStack.back().first;
		output += "    __y_skip(_iter_idx_" + std::to_string(loopId) + ", __y_val(" + transpileExpr(sk->count) + "));\n";
		{
			ContinueStmt cont; // ruling 8: `skip n` ends the round like `continue`
			cont.line = s->line;
			cont.col = s->col;
			transpileStmt(&cont);
		}
		break;
	}

	case StmtType::BREAK: {
		// a break leaves the innermost switch or loop; only the tries opened inside it are left
		bool inSwitch = !switchLoops.empty() && switchLoops.back() == loopStack.size();
		output += unwindTries(0, [](const TryCtx &t, size_t sd, size_t ld) { return sd != (size_t)-1 ? t.switchDepth >= sd : t.loopDepth >= ld; },
			inSwitch ? switchLoops.size() : (size_t)-1, loopStack.size());
		output += "    break;\n";
		break;
	}
	case StmtType::CONTINUE: {
		output += unwindTries(0, [](const TryCtx &t, size_t, size_t ld) { return t.loopDepth >= ld; }, (size_t)-1, loopStack.size());
		if (!switchLoops.empty() && switchLoops.back() == loopStack.size() && !g_openSwitches.empty()) { // `continue` in a switch continues the loop around it
			g_openSwitches.back().second = true;
			output += "    { __swc_" + std::to_string(g_openSwitches.back().first) + " = true; break; }\n";
		} else {
			output += "    continue;\n";
		}
		break;
	}
	case StmtType::RETURN: {
		auto ret = static_cast<ReturnStmt *>(s);
		if (currentFuncNativeReturnType == "void") {
			if (ret->value) {
				output += "    " + transpileExpr(ret->value) + "; return;\n";
			} else {
				output += "    return;\n";
			}
			lastRetKind = 'V';
			break;
		}

		Expr *retExpr = ret->value ? ret->value : currentFuncDefaultRet;
		// returning a reference to this call's own local: the VM raises OwnershipError
		Expr *refTarget = (currentFuncReturnsRef && ret->value) ? ret->value : nullptr;
		if (ret->value && ret->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(ret->value)->mode == CopyMode::REF)
			refTarget = static_cast<OwnershipExpr *>(ret->value)->expr;
		if (refTarget && refTarget->type == ExprType::VAR) {
			auto it = varDecl.find(refTarget);
			if (it != varDecl.end() && !decls[it->second].refParam && funcDepth > 0) {
				output += "    throw OwnershipError(\"Cannot return a reference to a local variable\", 0, 0);\n";
				lastRetKind = 'T';
				break;
			}
			if (it == varDecl.end() && lambdaBodyDepth > 0) // a nested function / lambda is not analysed: the run decides whether the name lives in this call's own scopes
				output += "    __y_ret_local(current_env, " + cppStr(static_cast<VarExpr *>(refTarget)->name) + ", __y_env_base);\n";
		}
		string valStr;
		if (currentFuncReturnsRef && ret->value) {
			if (auto v = dynamic_cast<VarExpr *>(ret->value)) {
				std::string rt = baseCppType(currentFuncNativeReturnType);
				if (auto *nv = lookupNativeVar(v->name)) {
					const std::string &cpp = nv->cppName.empty() ? v->name : nv->cppName;
					valStr = baseCppType(nv->cppType) == "Value" && nv->cppType.back() != '&' ? "__y_ref_of(" + cpp + ")" : nv->cppType == "Value&" ? "__y_ref_of(" + cpp + ")" : "__y_val(" + cpp + ")";
				} else if (currentFuncNativeReturnType.back() == '&') { // bind the caller's variable itself
					valStr = std::string(rt == "long long" ? "__y_env_int_ref" : rt == "double" ? "__y_env_float_ref" : rt == "bool" ? "__y_env_bool_ref" : "__y_env_val_ref") + "(current_env, \"" + v->name + "\")";
				} else {
					valStr = varRef(v->name);
				}
			} else if (auto idx = dynamic_cast<IndexExpr *>(ret->value)) {
				valStr = "__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + "))";
			} else {
				valStr = transpileExpr(ret->value);
			}
		} else if (!currentFuncTextRet) {
			valStr = retExpr ? transpileExpr(retExpr) : "Value::None()";
		}

		const std::string retMark = "^" + g_curFuncName + "@" + std::to_string(ret->line) + ":" + std::to_string(ret->col); // a mismatch is reported at the `return`
		lastRetKind = 'P'; // set after the value: a lambda inside it has returns of its own
		if (retExpr && !(currentFuncReturnsRef && ret->value) && isNativeType(currentFuncNativeReturnType) &&
			 exprType(retExpr, true) == currentFuncNativeReturnType) {
			if (currentFuncNativeReturnType == "long long")
				g_ckName = retMark; // an overflow is the return type mismatch
			output += "    return " + emitNative(retExpr, true) + ";\n";
			g_ckName.clear();
		} else if (currentFuncNativeReturnType == "long long") {
			output += "    return __y_arg_int(" + valStr + ", " + cppStr(retMark) + ");\n";
		} else if (currentFuncNativeReturnType == "double") {
			output += "    return __y_arg_float(" + valStr + ", " + cppStr(retMark) + ");\n";
		} else if (currentFuncNativeReturnType == "bool") {
			output += "    return __y_arg_bool(" + valStr + ", " + cppStr(retMark) + ");\n";
		} else if (currentFuncNativeReturnType == "std::string") {
			output += "    return __y_arg_str(" + valStr + ", " + cppStr(retMark) + ");\n";
		} else if (currentFuncNativeReturnType == "long long&" ||
					  currentFuncNativeReturnType == "const long long&" ||
					  currentFuncNativeReturnType == "double&" ||
					  currentFuncNativeReturnType == "const double&" ||
					  currentFuncNativeReturnType == "bool&" ||
					  currentFuncNativeReturnType == "const bool&" ||
					  currentFuncNativeReturnType == "std::string&" ||
					  currentFuncNativeReturnType == "const std::string&" ||
					  currentFuncNativeReturnType == "Value&" ||
					  currentFuncNativeReturnType == "const Value&") {
			output += "    return " + valStr + ";\n";
		} else {
			std::string retVal = "__y_val(" + valStr + ")";
			if (currentFuncTextRet)
				retVal = textResult(retExpr, cppStr(retMark));
			else if (!currentFuncReturnsRef)
				retVal = constTextCode(retExpr, retVal);
			if (programHasDelete) // a read of a deleted variable is NoType; the VM's OP_RETURN hands the caller None
				retVal = "__y_nt(" + retVal + ")";
			if (!currentFuncRetSpec.empty() && funcDepth == retSpecDepth) // `-> Point`: the value must fit
				retVal = "__y_ret_spec(" + retVal + ", " + cppStr(currentFuncRetSpec) + ", " + cppStr(currentFuncNameForSpec) + ", " + std::to_string(ret->line) + ", " + std::to_string(ret->col) + ")";
			// the VM converts a result of another type, but `return`, `return None` (the literal) and falling off the end stay None
			if (funcDepth == retSpecDepth && currentFuncRetSpec.empty() && !currentFuncReturnsRef && (currentFuncRetVT == ValueType::LIST || currentFuncRetVT == ValueType::SET || currentFuncRetVT == ValueType::DICT || currentFuncRetVT == ValueType::TUPLE || currentFuncRetVT == ValueType::VECTOR || currentFuncRetVT == ValueType::RANGE || currentFuncRetVT == ValueType::BIGINT))
				retVal = "__y_ret_vt(" + retVal + ", " + std::to_string((int)currentFuncRetVT) + ", " + cppStr(currentFuncNameForSpec) + ")";
			const bool plainRet = !currentFuncReturnsConst && retExpr && (retExpr->type == ExprType::VAR || retExpr->type == ExprType::INDEX || retExpr->type == ExprType::GET || retExpr->type == ExprType::TERNARY || retExpr->type == ExprType::CALL);
			if (retExpr && !currentFuncReturnsRef && mayBeField(retExpr))
				retVal = "__y_own_str(" + retVal + ")"; // OP_SET_FLAGS 8: a returned string field is a copy
			if (plainRet)
				retVal = "__y_plain_r(" + retVal + ")"; // the VM's OP_RETURN hands out a plain number: const / lock belong to the local
			if (currentFuncReturnsConst) {
				output += "    { Value _retVal = " + retVal + "; _retVal.isConst = true; return _retVal; }\n";
				lastRetKind = 'C';
			} else {
				output += "    return " + retVal + ";\n";
			}
		}
		break;
	}
	case StmtType::SWITCH: {
		auto sw = static_cast<SwitchStmt *>(s);
		string targetStr = transpileExpr(sw->target);
		switchLoops.push_back(loopStack.size());
		int swId = g_switchCounter++;
		g_openSwitches.push_back({swId, false});
		output += "    { bool __swc_" + std::to_string(swId) + " = false;\n";
		output += "    for (;;) {\n";
		output += "        Value __switch_target = __y_val(" + targetStr + ");\n";
		// every case value an int the compiler is certain of (a literal, a member of an enum defined earlier): the compare is native for an int target, the
		// `===` chain (objects with __identical__, floats, references, BigInts) for any other
		std::vector<long long> swKeys;
		bool swFold = !sw->cases.empty();
		for (const auto &c : sw->cases) {
			long long k = 0;
			if (!swFold || !switchKeyT(c.value, k)) {
				swFold = false;
				break;
			}
			swKeys.push_back(k);
		}
		if (swFold && (unsigned long long)*std::max_element(swKeys.begin(), swKeys.end()) - (unsigned long long)*std::min_element(swKeys.begin(), swKeys.end()) > 254)
			swFold = false;
		if (swFold)
			output += "        const bool __swi = __switch_target.type == ValueType::INT; const long long __swv = __swi ? __switch_target.iVal : 0;\n";
		bool firstCase = true;
		size_t swIdx = 0;
		IfChain chain(sw->cases.size(), "__chain_" + std::to_string(swId));
		output += chain.begin("        ");
		for (const auto &c : sw->cases) {
			string caseValStr = transpileExpr(c.value);
			std::string eqCode = "__y_strict_eq(__switch_target, " + caseValStr + ")";
			if (swFold) {
				const std::string k = std::to_string(swKeys[swIdx]) + "LL";
				eqCode = "(__swi ? __swv == " + k + " : __y_strict_eq(__switch_target, Value::Int(" + k + ")))";
			}
			swIdx++;
			if (firstCase) {
				output += "        if (" + eqCode + ") {\n";
				firstCase = false;
			} else {
				output += "        " + chain.next("        ") + "if (" + eqCode + ") {\n";
			}
			output += beginScope("env_restorer");
			for (auto stmt : c.body)
				transpileStmt(stmt);
			endScope(true);
			output += "        }\n";
		}
		if (!sw->defaultBody.empty()) {
			if (firstCase) {
				output += "        {\n";
			} else {
				output += "        else {\n";
			}
			output += beginScope("env_restorer");
			for (auto stmt : sw->defaultBody)
				transpileStmt(stmt);
			endScope(true);
			output += "        }\n";
		}
		output += chain.end("        ");
		output += "    }\n"; // end of for (;;)
		if (g_openSwitches.back().second)
			output += "    if (__swc_" + std::to_string(swId) + ") continue;\n";
		output += "    }\n";
		g_openSwitches.pop_back();
		switchLoops.pop_back();
		break;
	}
	case StmtType::ASSERT: {
		auto astmt = static_cast<AssertStmt *>(s);
		output += "    if (!" + transpileCond(astmt->condition) + ") {\n";
		if (astmt->message) {
			output += "        throw AssertionError(__y_val(" + transpileExpr(astmt->message) + ").asString(), " + std::to_string(astmt->line) + ", 0);\n";
		} else {
			output += "        throw AssertionError(\"Assertion failed on line " + std::to_string(astmt->line) + "\", " + std::to_string(astmt->line) + ", 0);\n"; // the VM's default message
		}
		output += "    }\n";
		break;
	}
	case StmtType::THROW: {
		auto tstmt = static_cast<ThrowStmt *>(s);
		std::string pos = std::to_string(tstmt->line) + ", " + std::to_string(tstmt->col);
		if (tstmt->errorType.empty())
			output += "    __y_throw_value(__y_val(" + transpileExpr(tstmt->message) + "), " + pos + ");\n";
		else if (curFuncNt && tryNest == 0 && funcDepth == 1) { // no try of this function catches it: the NT instance hands it to the caller's handler without unwinding
			std::string args = cppStr(tstmt->errorType) + ", __y_val(" + transpileExpr(tstmt->message) + "), " + pos;
			output += "    if constexpr (NT) { if (__y_throw_nt(" + args + ")) return Value::None(); } else __y_throw_typed(" + args + ");\n";
		} else
			output += "    __y_throw_typed(" + cppStr(tstmt->errorType) + ", __y_val(" + transpileExpr(tstmt->message) + "), " + pos + ");\n";
		break;
	}
	case StmtType::TRY: {
		auto tstmt = static_cast<TryStmt *>(s);
		bool hasFinally = !tstmt->finallyBlock.empty(), hasElse = !tstmt->elseBlock.empty();
		if (hasFinally && programHasDelete) { // 27 Dec 2026: the VM destroys the try block's locals before a finally that a return / break / continue runs; here the finally code runs inside the body, before they die
			// only a local can die early: a `let` anywhere in the try or catch blocks (nested blocks counted)
			std::function<bool(const std::vector<Stmt *> &)> hasLet = [&](const std::vector<Stmt *> &b) {
				for (Stmt *x : b) {
					if (!x) continue;
					switch (x->type) {
					case StmtType::LET: case StmtType::MULTI_LET: case StmtType::FOR_EACH: return true; // a loop's own variables die too
					case StmtType::IF: { auto i = static_cast<IfStmt *>(x); if (hasLet(i->body) || hasLet(i->elseBody)) return true; for (auto &el : i->elifs) if (hasLet(el.second)) return true; break; }
					case StmtType::WHILE: if (hasLet(static_cast<WhileStmt *>(x)->body)) return true; break;
					case StmtType::DO_WHILE: if (hasLet(static_cast<DoWhileStmt *>(x)->body)) return true; break;
					case StmtType::FOR: return true;
					case StmtType::TRY: { auto t = static_cast<TryStmt *>(x); if (hasLet(t->tryBlock) || hasLet(t->elseBlock) || hasLet(t->finallyBlock)) return true; for (auto &c : t->catches) if (hasLet(c.body)) return true; break; }
					default: break;
					}
				}
				return false;
			};
			bool held = hasLet(tstmt->tryBlock);
			for (const auto &c : tstmt->catches) held = held || hasLet(c.body);
			bool jumps = held && (!loopStack.empty() || containsReturn(tstmt->tryBlock));
			for (const auto &c : tstmt->catches) jumps = jumps || (held && containsReturn(c.body));
			if (jumps) unsupportedAt("a try with finally that a return / break / continue leaves, in a program with destructors (the VM destroys the try block's objects before the finally block; the old native backend does not yet)", s->line, s->col);
		}
		std::string okVar = getUniqueVar("_try_ok");
		// finally also runs when an error escapes the try, a catch or the else block: wrap everything, run it, rethrow
		std::string finFlag = getUniqueVar("_fin_done");
		tryNest++;
		NtTry nt{getUniqueVar("_nth"), getUniqueVar("_pe"), getUniqueVar("_ep"), funcDepth, tstmt->catches.empty() || programHasDelete || g_usesPos, 0};
		if (hasFinally) {
			output += "    bool " + finFlag + " = false;\n    try {\n";
			if (programHasDelete) // the VM's finally handler: it catches nothing, and stays while the catch and else blocks run (see __YHideTry)
				output += "    __YTryReg _trf_" + std::to_string(opCounter++) + "(nullptr);\n";
			tryStack.push_back({&tstmt->finallyBlock, finFlag, loopStack.size(), switchLoops.size()});
		}
		if (hasElse)
			output += "    bool " + okVar + " = true;\n";
		const size_t tryAt = output.size();
		output += "    try {\n";
		if (programHasDelete)
			output += "    __YTryDepth _td_" + std::to_string(opCounter++) + ";\n";
		if (!tstmt->catches.empty()) { // let a Warning (and a failing destructor) see this try's catch types
			std::string types;
			for (const auto &cb : tstmt->catches)
				for (const auto &t : cb.types)
					types += (types.empty() ? "" : ", ") + cppStr(t);
			if (!types.empty()) {
				std::string id = std::to_string(opCounter++);
				output += "    static Chunk *_tc_" + id + " = __y_try_chunk({" + types + "});\n    __YTryReg _tr_" + id + "(_tc_" + id + ");\n";
			} else if (programHasDelete)
				output += "    __YTryReg _tr_" + std::to_string(opCounter++) + "(nullptr);\n";
		}
		if (programHasDelete)
			output += "    {\n"; // the block's locals die before the pending destructor failure is raised, which still sees this try's catch types
		output += beginScope("env_restorer");
		ntTryStack.push_back(nt);
		for (auto stmt : tstmt->tryBlock)
			transpileStmt(stmt);
		nt = ntTryStack.back();
		ntTryStack.pop_back();
		endScope(true);
		if (programHasDelete)
			output += "    }\n    __y_pending();\n"; // a destructor that failed inside this try is raised while its catch is still active
		output += "    }\n";
		const bool viaJump = nt.sites > 0; // a call in the body hands its error over by a jump: the handler then follows the try, outside the C++ catch clause
		if (hasFinally) // the catch and else blocks sit inside this try's finally: a jump to an outer handler from there would skip it, so calls there unwind normally
			ntTryStack.push_back(NtTry{"", "", "", funcDepth, true, 0});
		if (viaJump)
			output.insert(tryAt, "    std::optional<LangError> " + nt.pe + ";\n    std::exception_ptr " + nt.ep + ";\n");
		// the finally code of a return / break / continue in the body runs inside the body: its error leaves this try, the catches do not see it
		// (also the finally code of an enclosing try, run here by a return / break / continue that leaves it: its error is not for this try's catches)
		std::string openFlags;
		for (const auto &tc : tryStack)
			openFlags += (openFlags.empty() ? "" : " || ") + tc.flag;
		const std::string finGuard = std::string(openFlags.empty() ? "" : "        if (" + openFlags + ") throw;\n") + "        if (g_retChkDepth == __y_depth) throw; // the return check of this function: no catch of it sees it\n        g_retChkDepth = -1;\n";
		if (!tstmt->catches.empty()) {
			if (viaJump) {
				output += "    catch (...) {\n" + finGuard + "        " + nt.ep + " = std::current_exception();\n        " + nt.pe + ".emplace(__y_current_error());\n    }\n";
				output += "    " + nt.label + ": ;\n    if (" + nt.pe + ") {\n";
				if (hasElse)
					output += "        " + okVar + " = false;\n";
				output += "        LangError _err = *" + nt.pe + ";\n";
			} else {
				output += "    catch (...) {\n" + finGuard;
				if (hasElse)
					output += "        " + okVar + " = false;\n";
				output += "        LangError _err = __y_current_error();\n";
			}
			output += "        Value _errv = errorInstance(_err);\n";
			bool first = true;
			for (const auto &catchBlock : tstmt->catches) {
				std::string cond;
				for (const auto &t : catchBlock.types)
					cond += (cond.empty() ? "" : " || ") + std::string("errorValueMatches(_errv, ") + cppStr(t) + ")";
				output += std::string(first ? "        if (" : "        else if (") + (cond.empty() ? "true" : cond) + ") {\n";
				first = false;
				output += beginScope("env_restorer");
				if (!catchBlock.binding.empty()) {
					shadowWithEnv(catchBlock.binding);
					output += "        current_env->set(" + cppStr(catchBlock.binding) + ", _errv, false, false);\n";
				}
				for (auto stmt : catchBlock.body)
					transpileStmt(stmt);
				endScope(true);
				output += "        }\n";
			}
			output += viaJump ? "        else __y_rethrow(" + nt.ep + ", _err);\n" : "        else throw;\n";
			output += "    }\n";
		} else {
			output += "    catch (...) { throw; }\n"; // C++ needs a handler; finally-only try
		}
		if (hasElse) {
			output += "    if (" + okVar + ") {\n";
			output += beginScope("env_restorer");
			for (auto stmt : tstmt->elseBlock)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		if (hasFinally) {
			ntTryStack.pop_back();
			tryStack.pop_back(); // the finally code is outside its own try
			output += "    } catch (...) {\n    if (!" + finFlag + ") {\n    " + finFlag + " = true;\n";
			emitFinallyBlock(tstmt->finallyBlock);
			output += "    }\n    throw;\n    }\n";
			emitFinallyBlock(tstmt->finallyBlock);
		}
		tryNest--;
		break;
	}
	case StmtType::EXPR: {
		auto exprStmt = reinterpret_cast<struct ExprStmt *>(s);
		stmtIncDec = exprStmt->expr->type == ExprType::INC_DEC; // the value of `x++;` is unused
		stmtCall = exprStmt->expr->type == ExprType::METHOD_CALL;
		std::string code = transpileExpr(exprStmt->expr);
		stmtIncDec = false;
		stmtCall = false;
		output += "    " + code + ";\n";
		break;
	}
	case StmtType::FUNC: {
		auto func = reinterpret_cast<struct FuncStmt *>(s);
		if (func->hasCaptures && funcDepth == 0)
			unsupportedAt("a capture list on a top-level function (only nested functions and lambdas take one natively; run the program with ymm)", s->line, s->col);
		if (funcDepth > 0) {
			LambdaExpr lam(func->params, func->returnType, func->defaultRetArgs, func->returnsConst, func->body, func->isCached, func->returnsRef);
			lam.captures = func->captures;
			lam.hasCaptures = func->hasCaptures;
			lam.line = func->line;
			lam.col = func->col;
			lam.returnSpec = func->returnSpec;
			pendingLambdaName = func->name;
			pendingLambdaEnv = "";
			const bool shared = inTopFunc && funcDepth == 1; // siblings see each other (also those defined later), nothing else of the enclosing function
			std::string fenv = shared ? "_nenv" : getUniqueVar("_fenv");
			pendingLambdaEnv = fenv;
			std::string code = transpileExpr(&lam);
			if (shared) nestedEnvUsed = true;
			else {
				output += "    auto " + fenv + " = std::make_shared<Env>();\n";
				output += "    " + fenv + "->parent = " + (funcDepth > 1 ? "__lam_env" : "y_transpile_globals") + ";\n"; // the enclosing function's nested functions stay visible (VM: the whole chain)
			}
			// a function defined inside a block outlives the block: the VM binds it in the enclosing function's own scope
			output += "    { Value _fv = " + code + "; " + (shared ? "static const char __ds = 0; __y_nested_dup(*" + fenv + ", " + cppStr(func->name) + ", _fv, &__ds); " : std::string()) + fenv + "->set(" + cppStr(func->name) + ", _fv, false, false); current_env->set(" + cppStr(func->name) + ", _fv, false, false);" + (shared ? " _topenv->set(" + cppStr(func->name) + ", _fv, false, false);" : "") + " }\n";
			shadowWithEnv(func->name);
			break;
		}
		auto it = userFunctions.find(funcKeyOf(func));
		if (it == userFunctions.end())
			break;
		const auto &info = it->second;

		std::string funcDef;
		std::string paramsStr;
		for (size_t i = 0; i < info.params.size(); i++) {
			paramsStr += info.paramTypeStrs[i] + " " + cppParam(info.params[i]);
			if (i < info.params.size() - 1)
				paramsStr += ", ";
		}

		// a `cached` function: the definition becomes <name>__impl, <name> is a memo wrapper (results are kept per argument list, errors are not)
		const bool memoized = func->isCached && info.returnTypeStr.find('&') == std::string::npos;
		funcDef += std::string(info.ntThrow ? "template <bool NT> " : "") + "inline auto " + info.cppName + (memoized ? "__impl" : "") + "(" + paramsStr + ") -> " + info.returnTypeStr + " {\n";
		funcDef += "    __YFrame __y_frame;\n";
		for (size_t pi = 0; pi < info.params.size(); pi++) { // object(), list(), string(), ...: a type the C++ signature does not carry
			const auto &p = info.params[pi];
			if (!p.spec && p.type != ValueType::NOTYPE && !p.isVariadic && !p.isKwargs && baseCppType(info.paramTypeStrs[pi]) == "Value")
				funcDef += "    __y_check_param(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.name) + ");\n";
		}
		for (size_t pi = 0; pi < info.params.size(); pi++) { // a const argument is not const in the callee unless the parameter says `const`; the receiver of a method stays const
			const auto &p = info.params[pi];
			if (!p.isConst && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && p.name != "self" && info.paramTypeStrs[pi] == "Value")
				funcDef += "    if (" + cppParam(p) + ".type != ValueType::REFERENCE && " + cppParam(p) + ".type != ValueType::INSTANCE) const_cast<Value &>(" + cppParam(p) + ").isConst = false;\n";
		}
		for (size_t pi = 0; pi < info.params.size(); pi++) { // `$p`: the callee works on its own deep copy (an object's __clone__ runs)
			const auto &p = info.params[pi];
			if (p.mode == CopyMode::DEEP && !p.isVariadic && !p.isKwargs && info.paramTypeStrs[pi] == "Value")
				funcDef += "    " + cppParam(p) + " = __y_deep(" + cppParam(p) + ");\n";
		}
		for (const auto &p : info.params) // a declared collection / union / class type: checked on entry, as the VM binder does
			if (p.spec && (p.spec->base != ValueType::NOTYPE || !p.spec->isPlain()) && !p.isVariadic && !p.isKwargs && baseCppType(getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF)) == "Value")
				funcDef += std::string(p.type != ValueType::NOTYPE && p.spec->className.empty() ? "    __y_check_param(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.name) + ");\n" : "") + "    { static auto _sp = parseTypeSpecText(" + cppStr(p.spec->str()) + "); " + (info.paramTypeStrs[&p - &info.params[0]] == "Value" && p.mode != CopyMode::REF ? "Value &_c = " + cppParam(p) : "Value _c = " + cppParam(p)) + "; enforceType(_c, _sp, " + cppStr("'" + p.name + "'") + ", 0, 0); }\n";
		for (const auto &p : info.params) // typed `*args` / `**kwargs`: every element is checked
			if ((p.isVariadic || p.isKwargs) && (p.type != ValueType::NOTYPE || p.spec))
				funcDef += "    __y_check_pack(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.spec ? p.spec->str() : "") + ", " + cppStr(p.name) + ");\n";
		funcDef += "    auto current_env = std::make_shared<Env>();\n";
		funcDef += "    current_env->parent = y_transpile_globals;\n";
		if (programHasDelete)
			funcDef += "    __YEnvReg _envreg(current_env);\n";

		analyzeFunction(func);
		funcDepth++;
		nativeScopes.push_back({});
		constScopes.push_back({});

		for (size_t i = 0; i < info.params.size(); i++) {
			const auto &p = info.params[i];
			const std::string &pType = info.paramTypeStrs[i];
			shadowConst(p.name); // a param hides a global const of the same name
			bindParam(p);

			if (p.isVariadic) {
				funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, true);\n";
			} else if (p.isKwargs) {
				funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, " + (p.isConst ? "true" : "false") + ");\n";
			} else if (pType == "long long" || pType == "const long long" ||
						  pType == "long long&" || pType == "const long long&" ||
						  pType == "double" || pType == "const double" ||
						  pType == "double&" || pType == "const double&" ||
						  pType == "bool" || pType == "const bool" ||
						  pType == "bool&" || pType == "const bool&" ||
						  pType == "std::string" || pType == "const std::string&" ||
						  pType == "std::string&") {
				nativeScopes.back()[p.name] = {pType, (p.mode == CopyMode::REF), p.isConst, cppParam(p), p.type != ValueType::NOTYPE && p.mode != CopyMode::REF};
				if (pType == "double") bindParam(p);
			} else if (decls[paramDecl[i]].kind == LocalDecl::VALUE) {
				nativeScopes.back()[p.name] = {"Value", false, false, cppParam(p)}; // the C++ param itself, no Env slot
				nativeScopes.back()[p.name].isParam = true;
				bindParam(p);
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
					if (programHasDelete && pType == "Value") funcDef += "    " + cppParam(p) + " = Value();\n"; // the Env holds it alone: it dies with the locals, last first, or when the body assigns the name
				}
			}
		}

		bool oldReturnsConst = currentFuncReturnsConst;
		bool oldReturnsRef = currentFuncReturnsRef;
		std::string oldNativeReturnType = currentFuncNativeReturnType;
		Expr *oldDefaultRet = currentFuncDefaultRet;
		currentFuncReturnsConst = func->returnsConst;
		currentFuncReturnsRef = func->returnsRef;
		currentFuncNativeReturnType = info.returnTypeStr;
		const bool oldTextRet = currentFuncTextRet;
		currentFuncTextRet = func->returnType == ValueType::STRING && !func->returnsRef && info.returnTypeStr == "Value";
		g_curFuncName = func->name;
		auto oldTries = std::move(tryStack);
		tryStack.clear();
		const bool oldCurNt = curFuncNt;
		const int oldTryNest = tryNest, oldNoNt = noNt;
		auto oldNtTries = std::move(ntTryStack);
		ntTryStack.clear();
		curFuncNt = info.ntThrow;
		tryNest = 0;
		noNt = 0;
		currentFuncDefaultRet = func->defaultRetArgs.empty() ? nullptr : func->defaultRetArgs[0];
		std::string oldRetSpec = currentFuncRetSpec, oldRetName = currentFuncNameForSpec;
		int oldRetDepth = retSpecDepth;
		ValueType oldRetVT = currentFuncRetVT;
		currentFuncRetVT = func->returnType;
		currentFuncRetSpec = func->returnSpec ? func->returnSpec->str() : "";
		currentFuncNameForSpec = func->name;
		retSpecDepth = funcDepth;

		std::string saved_output = output;
		output = "";
		const bool oldInTop = inTopFunc, oldNestedUsed = nestedEnvUsed;
		inTopFunc = true;
		nestedEnvUsed = false;
		// runs of 200 plain expression statements go into lambdas: GCC's time is quadratic in the size of one function
		// (30,000 `println(1)` took 20 minutes in one function). They declare nothing and cannot return or break.
		for (size_t i = 0; i < func->body.size();) {
			size_t run = 0;
			while (i + run < func->body.size() && func->body[i + run]->type == StmtType::EXPR && run < 200)
				run++;
			bool chunk = run == 200;
			if (chunk)
				output += "    [&]() {\n";
			// identical statements in a row (the same C++ text: nothing in it depends on its place in the source) become a counted loop:
			// a table-driven form that GCC compiles in time linear in the number of DISTINCT statements
			std::string lastText;
			size_t lastStart = 0, repeat = 0;
			auto flushRepeat = [&]() {
				if (repeat >= 4) {
					output.resize(lastStart);
					output += "    for (int _rep = 0; _rep < " + std::to_string(repeat) + "; _rep++) {\n" + lastText + "    }\n";
				} else if (repeat > 1) {
					output.resize(lastStart);
					for (size_t r = 0; r < repeat; r++) output += lastText;
				}
				repeat = 0;
			};
			for (size_t k = 0; k < (chunk ? run : 1); k++) {
				size_t mark = output.size();
				transpileStmt(func->body[i + k]);
				if (!chunk) continue;
				std::string text = output.substr(mark);
				if (repeat > 0 && text == lastText) {
					output.resize(mark);
					repeat++;
				} else {
					output.resize(mark); // flush the run before this statement, then put the statement back
					flushRepeat();
					lastText = text;
					lastStart = output.size();
					output += text;
					repeat = 1;
				}
			}
			if (chunk) flushRepeat();
			if (chunk)
				output += "    }();\n";
			i += chunk ? run : 1;
		}
		if (currentFuncDefaultRet && info.returnTypeStr != "void") {
			ReturnStmt fallOff(nullptr); // emits the declared default
			transpileStmt(&fallOff);
		} else if (info.returnTypeStr == "void") {
			output += "    return;\n";
		} else if (info.returnTypeStr == "Value") {
			// falling off the end of `-> list()` ...: the VM's OP_RETURN turns the None into the type's default ([], {:}, ...), like any other result
			const bool typed = funcDepth == retSpecDepth && currentFuncRetSpec.empty() && !currentFuncReturnsRef &&
				(currentFuncRetVT == ValueType::LIST || currentFuncRetVT == ValueType::SET || currentFuncRetVT == ValueType::DICT || currentFuncRetVT == ValueType::TUPLE ||
				 currentFuncRetVT == ValueType::VECTOR || currentFuncRetVT == ValueType::RANGE || currentFuncRetVT == ValueType::BIGINT);
			if (currentFuncTextRet)
				output += "    return Value::String(\"\");\n";
			else if (typed)
				output += "    return __y_ret_vt(Value::None(), " + std::to_string((int)currentFuncRetVT) + ", " + cppStr(currentFuncNameForSpec) + ");\n";
			else
				output += "    return Value::None();\n";
		} else if (info.returnTypeStr == "long long") {
			output += "    return 0LL;\n";
		} else if (info.returnTypeStr == "double") {
			output += "    return 0.0;\n";
		} else if (info.returnTypeStr == "bool") {
			output += "    return false;\n";
		} else if (info.returnTypeStr == "std::string") {
			output += "    return \"\";\n";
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
		// a body that never touches current_env (all locals native) needs no Env: skip the per-call and per-block allocations
		std::string body;
		for (size_t pos = 0; pos < output.size();) {
			size_t end = output.find('\n', pos);
			end = (end == std::string::npos) ? output.size() : end + 1;
			std::string_view line(output.data() + pos, end - pos);
			if (line.empty() || line[0] != '\x01')
				body += line;
			pos = end;
		}
		if ((funcDef.find("current_env->set") == std::string::npos && funcDef.find("__y_bind") == std::string::npos)) {
			// the only use of the Env is to start name lookups (built-in callees, globals) in an Env that stays empty: start them in the globals
			static const std::string siteStart = "__y_get_site(__y_site<__COUNTER__>(), current_env, ";
			for (size_t at = body.find(siteStart); at != std::string::npos; at = body.find(siteStart, at))
				body.replace(at, siteStart.size(), "__y_get_site(__y_site<__COUNTER__>(), y_transpile_globals, "), at += 1;
		}
		if ((funcDef.find("current_env->set") == std::string::npos && funcDef.find("__y_bind") == std::string::npos) && body.find("current_env") == std::string::npos) {
			funcDef.erase(funcDef.find("    auto current_env"));
			funcDef += body;
		} else {
			funcDef += output;
		}
		funcDef += "}\n\n";
		if (memoized) {
			std::string keys, names;
			for (size_t i = 0; i < info.params.size(); i++) {
				keys += (i ? ", " : "") + std::string("__y_val(") + cppParam(info.params[i]) + ")";
				names += (i ? ", " : "") + cppParam(info.params[i]);
			}
			funcDef += "inline auto " + info.cppName + "(" + paramsStr + ") -> " + info.returnTypeStr + " {\n";
			funcDef += "    static std::unordered_map<std::vector<Value>, Value, VectorHash, VectorEqual> memo;\n";
			funcDef += "    std::vector<Value> key{" + keys + "};\n";
			funcDef += "    auto hit = memo.find(key);\n";
			if (info.returnTypeStr == "void") { // a None result is kept too: the body runs once per argument list
				funcDef += "    if (hit != memo.end()) return;\n    " + info.cppName + "__impl(" + names + ");\n    memo[key] = Value::None();\n}\n\n";
			} else {
				funcDef += "    if (hit != memo.end()) return __y_as<" + info.returnTypeStr + ">(hit->second);\n";
				funcDef += "    " + info.returnTypeStr + " r = " + info.cppName + "__impl(" + names + ");\n";
				funcDef += "    memo[key] = __y_val(r);\n";
				funcDef += "    return r;\n}\n\n";
			}
		}

		userFunctionDefs += funcDef;

		output = saved_output;
		funcDepth--;
		nativeScopes.pop_back();
		constScopes.pop_back();
		currentFuncRetSpec = oldRetSpec;
		currentFuncNameForSpec = oldRetName;
		retSpecDepth = oldRetDepth;
		currentFuncRetVT = oldRetVT;
		currentFuncReturnsConst = oldReturnsConst;
		currentFuncReturnsRef = oldReturnsRef;
		tryStack = std::move(oldTries);
		curFuncNt = oldCurNt;
		tryNest = oldTryNest;
		noNt = oldNoNt;
		ntTryStack = std::move(oldNtTries);
		currentFuncTextRet = oldTextRet;
		currentFuncNativeReturnType = oldNativeReturnType;
		currentFuncDefaultRet = oldDefaultRet;

		// Generate reflection wrapper for globals in main()
		{ // `main` too (println(main), main(args): the binder checks what the VM checks)
			// the function value is a FunctionObject: the VM's own binder does defaults, keywords, *args/**kw, copy modes
			// and the type checks, then calls the C++ body with the bound parameters
			std::string specs, call;
			for (size_t i = 0; i < func->params.size(); i++) {
				const auto &p = func->params[i];
				std::string dflt = "nullptr";
				if (p.defaultValue) { // evaluated at each call that omits the argument
					auto sn = std::move(nativeScopes);
					nativeScopes.clear();
					funcDepth++;
					std::string saved = output;
					dflt = "[](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(func->params, i, "y_transpile_globals", 0) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
					output = saved;
					funcDepth--;
					nativeScopes = std::move(sn);
				}
				specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i) + ", " + refMaskStr(func->params, 0) + ")";
			}
			for (size_t i = 0; i < info.params.size(); i++) {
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
			std::string invoke = info.returnTypeStr == "void" ? "{ " + info.cppName + "(" + call + "); return Value::None(); }" : "{ return __y_val(" + info.cppName + "(" + call + ")); }";
			std::string wrapper = "    __y_define_function(" + cppStr(func->name) + ", __y_func(" + cppStr(func->name) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)func->returnType) + "), " + (func->returnsConst ? "true" : "false") + ", " + (func->returnsRef ? "true" : "false") + ", " + (func->isCached ? "true" : "false") + ", " + cppStr(func->returnSpec ? func->returnSpec->str() : "") + ", [](const std::vector<Value> &_a, int, int) -> Value " + invoke + "));\n";
			output += wrapper; // registered where the definition stands, as the VM defines it
			topDefined.insert(func->name);
		}

		break;
	}
	case StmtType::CLASS:
		transpileClass(static_cast<ClassStmt *>(s));
		break;
	case StmtType::IMPORT: {
		// built-in modules (Math, ...) resolve by name at run time; anything else needs the VM's loader
		auto imp = static_cast<ImportStmt *>(s);
		if (funcDepth > 0 && !(imp->symbols.size() == 1 && imp->symbols[0] == "*")) { // inside a function or block: locals, as in the VM
			output += emitVMImport(imp, true);
			break;
		}
		if (!isBuiltinModule || !isBuiltinModule(imp->libName)) {
			output += emitVMImport(imp);
			break;
		}
		output += "    // import " + imp->libName + ": built-in module\n";
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // a name that is already bound would hide that the module has no such symbol (the VM loads a scratch scope to check)
			output += "    __y_import_scratch(" + cppStr(imp->libName) + ", {";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "}, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		output += (imp->symbols.empty() ? "    y_transpile_interp->resolveImport(" : "    importNames(transpiled_vm.importResolver, ") + cppStr(imp->libName) + ", {";
		for (size_t i = 0; i < imp->symbols.size(); i++)
			output += (i ? ", " : "") + cppStr(imp->symbols[i]);
		output += "}, y_transpile_globals);\n";
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // the VM raises InvalidImportError for a name the module does not define
			output += "    __y_check_imports(" + cppStr(imp->libName) + ", {";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "}, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // a named import of a function or a class is const
			output += "    __y_const_imports({";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "});\n";
		}
		break;
	}
	case StmtType::DELETE: { // `delete x` / `delete xs[i]` / `delete obj.f`: the VM's own instructions
		auto d = static_cast<DeleteStmt *>(s);
		std::string del = newOp("OP_DELETE", 1, "", "", s->line, s->col);
		if (auto v = dynamic_cast<VarExpr *>(d->target)) {
			output += "    __y_delete(" + del + ", __y_make_ref(current_env, " + cppStr(v->name) + "));\n";
			output += "    __y_kill_var(current_env, " + cppStr(v->name) + ");\n";
		} else if (auto ix = dynamic_cast<IndexExpr *>(d->target)) { // the same as pop(i) / pop(k)
			std::string op = newOp("OP_INVOKE", 2, "__delete__", "1", s->line, s->col);
			std::vector<std::string> codes{"__y_val(" + transpileExpr(ix->base) + ")", "__y_val(" + transpileExpr(ix->index) + ")"};
			const std::string pre = hoistValues({ix->base, ix->index}, codes); // base, then index
			output += "    " + (pre.empty() ? "" : "{ " + pre) + "__y_invoke(" + op + ", " + codes[0] + ", {" + codes[1] + "});" + (pre.empty() ? "" : " }") + "\n";
		} else if (auto g = dynamic_cast<GetExpr *>(d->target)) { // the field must exist (the \x01 mark)
			std::string ref = newOp("OP_REF_PROPERTY", 1, "\x01" + g->name, "", s->line, s->col);
			output += "    __y_delete(" + del + ", __y_get_prop(" + ref + ", __y_val(" + transpileExpr(g->object) + ")));\n";
		} else {
			output += "    throw SyntaxError(\"Can only delete variables or indices\", " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		break;
	}
	default:
		unsupportedAt("this statement", s->line, s->col);
		output += "    // Unimplemented Stmt type: " + to_string((int)s->type) + "\n";
		break;
	}
}
