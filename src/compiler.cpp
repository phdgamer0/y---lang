#include "ylang/features.hpp"
#include "installed_ymm.hpp"
#include "readonly_param.hpp"
#include <cstdlib>
#include "ylang/int128.hpp"
#include <cstdlib>
#include <functional>
#include "ylang/compiler.hpp"
#include "ylang/serialization.hpp"
#include "capture_check.hpp"
#include "ylang/vm.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/type_test.hpp"
#include "ylang/fixed.hpp"
#include "ylang/lexer.hpp"
#include "ylang/strict_sigs.hpp"
#include "ylang/strict_types.hpp"
#include "ylang/parser.hpp"
#include <filesystem>
#include <fstream>
#include <sstream>

static bool isNegatedLiteral(Expr *e);
// an operand count is one byte in the bytecode; refuse instead of wrapping modulo 256
static uint8_t countByte(size_t n, int line, int col) {
	if (n > 255)
		throw RangeError("Too many elements or arguments in one expression (limit 255)", line, col);
	return (uint8_t)n;
}

// what a const declared with this type holds after its check, when that is known: `let const h: float = 3` holds 3.0, so inlining the written 3 would make `h + 1` an int
// (a fixed-width const or a union keeps its kind at run time: not inlined)
static bool constAfterCheck(const std::shared_ptr<TypeSpec> &s, Value &v) {
	if (!s) return true;
	if (!s->isPlain()) return false;
	if (s->base == ValueType::FLOAT && v.type == ValueType::INT) v = Value::Float((double)v.asInt());
	return s->base == v.type;
}
static std::shared_ptr<TypeSpec> paramSpec(const ParamSpec &p);

// strict files: `let h := [1, 2]` holds ints only, as `let h: list[int]` does, so its elements must not grow into a bigint (ruling of 30 Dec 2026)
static std::shared_ptr<TypeSpec> inferredIntSpec(const SType *t) {
	bool ints = false;
	std::function<bool(const SType *)> plain = [&](const SType *x) {
		if (!x || x->k == TK::Int || x->k == TK::Float || x->k == TK::Str || x->k == TK::Bool) {
			ints = ints || (x && x->k == TK::Int);
			return x != nullptr;
		}
		return x->name.empty() && (x->k == TK::List || x->k == TK::Set || x->k == TK::Dict || (x->k == TK::Tuple && !x->flex)) && !x->args.empty() && std::all_of(x->args.begin(), x->args.end(), plain);
	};
	return t && (t->k == TK::List || t->k == TK::Set || t->k == TK::Dict) && plain(t) && ints ? parseTypeSpecText(t->str()) : nullptr;
}

void ByteCodeCompiler::compileStmt(Stmt *s) {
	if (!s)
		return;
	// a compile-time loop is only evaluated for its own locals: a `return` (its value would be taken for the result), a
	// definition or an import inside it makes it unfit
	if (isCTLE && (s->type == StmtType::RETURN || s->type == StmtType::CLASS || s->type == StmtType::FUNC || s->type == StmtType::IMPORT))
		throw CTLEAbort();
	switch (s->type) {
	case StmtType::CLASS: {
		auto c = static_cast<ClassStmt *>(s);
		for (const auto &p : c->parents) {
			int arg = resolveLocal(p);
			if (arg != -1) {
				emitByte(OpCode::OP_GET_LOCAL, c->line, 0);
				chunk->write((uint8_t)arg, c->line, 0);
			} else
				emitIdentifier(OpCode::OP_GET_VAR, p, c->line, 0);
		}
		emitConstant(Value::String(c->name), c->line, 0);
		emitByte(OpCode::OP_CLASS, c->line, 0);
		chunk->write((uint8_t)c->parents.size(), c->line, 0);
		pushTemp(); // the class sits on the stack while the values of its fields are compiled
		vector<Stmt *> instanceFields;
		auto collectFields = [&](const vector<Stmt *> &body, AccessLevel access) {
			for (auto *stmt : body) {
				if (stmt->type == StmtType::LET) {
					auto let = static_cast<LetStmt *>(stmt);
					if (let->name.rfind("self.", 0) == 0) {
						if (!let->accessExplicit) {
							let->access = access;
							let->accessExplicit = true;
						} // a field declared in a section takes that section's access
						instanceFields.push_back(let);
					}
				}
			}
		};
		collectFields(c->publicBody, AccessLevel::PUBLIC);
		collectFields(c->privateBody, AccessLevel::PRIVATE);
		collectFields(c->protectedBody, AccessLevel::PROTECTED);
		auto compileClassBody = [&](const vector<Stmt *> &body,
											AccessLevel access) {
			for (auto *stmt : body) {
				if (stmt->type == StmtType::FUNC) {
					auto *func = static_cast<FuncStmt *>(stmt);
					sectionAccess = access;
					if (func->name == "__construct__")
						emitFunction(func, true, instanceFields);
					else
						emitFunction(func, true);
					sectionAccess = AccessLevel::PUBLIC;
					emitByte(OpCode::OP_METHOD, c->line, 0);
					chunk->write((uint8_t)access, c->line, 0);
				} else if (stmt->type == StmtType::LET) {
					auto let = static_cast<LetStmt *>(stmt);
					string propName = let->name;
					bool isInstance = false;
					if (propName.rfind("self.", 0) == 0) {
						propName = propName.substr(5);
						isInstance = true;
					} else if (propName.rfind("obj.", 0) == 0)
						propName = propName.substr(4);
					if (isInstance)
						emitByte(OpCode::OP_NOTYPE, let->line, let->col);
					else if (let->value) {
						compile(let->value);
						if (let->spec)
							emitTypeCheck(let->spec, propName, let->line, let->col);
					} else
						emitByte(OpCode::OP_NOTYPE, let->line, let->col);
					int nameIdx = chunk->addConstant(Value::String(propName));
					emitWidePrefix(nameIdx, let->line, let->col);
					emitByte(OpCode::OP_CLASS_FIELD, let->line, let->col);
					chunk->write((uint8_t)((uint8_t)(let->accessExplicit ? let->access : access) | (let->isConst ? 4 : 0) | ((let->isLocked || (let->spec && let->spec->alts.empty() && !let->spec->strictTvar)) ? 8 : 0)), let->line, let->col);
					chunk->write((uint8_t)(nameIdx & 0xff), let->line, let->col);
				}
			}
		};
		compileClassBody(c->publicBody, AccessLevel::PUBLIC);
		compileClassBody(c->privateBody, AccessLevel::PRIVATE);
		compileClassBody(c->protectedBody, AccessLevel::PROTECTED);
		bool ownCtor = false;
		for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
			for (auto *stmt : *body)
				if (stmt->type == StmtType::FUNC && static_cast<FuncStmt *>(stmt)->name == "__construct__")
					ownCtor = true;
		if (!ownCtor && !instanceFields.empty()) { // no constructor to carry the field declarations: a hidden initialiser runs them
			auto *init = new FuncStmt("__fields__", {}, {}, {}, ValueType::NOTYPE, false, false);
			emitFunction(init, true, instanceFields);
			emitByte(OpCode::OP_METHOD, c->line, 0);
			chunk->write((uint8_t)AccessLevel::PRIVATE, c->line, 0);
		}
		popTemps(1);
		if (scopeDepth > 0) {
			addLocal(c->name);
			emitByte(OpCode::OP_SET_LOCAL, c->line, 0);
			chunk->write((uint8_t)(locals.size() - 1), c->line, 0);
		} else {
			emitIdentifier(OpCode::OP_DEFINE_VAR, c->name, c->line, 0);
			chunk->write((uint8_t)0, c->line, 0);
			if (isCompileOnly && interp) {
				interp->env->set(c->name, Value::NoType(), false);
			}
			if (!inFunction)
				noteEnum(c);
		}
		break;
	}
	case StmtType::DELETE: {
		auto delStmt = static_cast<DeleteStmt *>(s);
		if (auto v = dynamic_cast<VarExpr *>(delStmt->target)) {
			emitVarRef(v->name, delStmt->line, delStmt->col);
		} else if (auto idx = dynamic_cast<IndexExpr *>(delStmt->target)) {
			// delete xs[i] / delete d[k] is pop(i) / pop(k): the element or key is removed
			compile(idx->base);
			compile(idx->index);
			int delName = chunk->addConstant(Value::String("__delete__"));
			emitWidePrefix(delName, delStmt->line, delStmt->col);
			emitByte(OpCode::OP_INVOKE, delStmt->line, delStmt->col);
			chunk->write((uint8_t)(delName & 0xff), delStmt->line, delStmt->col);
			chunk->write((uint8_t)1, delStmt->line, delStmt->col);
			emitByte(OpCode::OP_POP, delStmt->line, delStmt->col);
			break;
		} else if (auto get = dynamic_cast<GetExpr *>(delStmt->target)) {
			compile(get->object);
			emitIdentifier(OpCode::OP_REF_PROPERTY, "\x01" + get->name, delStmt->line, delStmt->col); // \x01: the field must exist
		}
		/*else if (auto own = dynamic_cast<OwnershipExpr*>(delStmt->target))
		{ compile(own->expr); emitByte(OpCode::OP_)
		}*/
		else
			throw SyntaxError("Can only delete variables or indices",
				delStmt->line, delStmt->col);
		emitByte(OpCode::OP_DELETE, delStmt->line, delStmt->col);
		emitByte(OpCode::OP_POP, delStmt->line, delStmt->col);
		break;
	}
	case StmtType::EXPR: {
		auto es = static_cast<ExprStmt *>(s);
		if (es->expr->type == ExprType::INC_DEC && !(isReplMode && scopeDepth == 0)) { // `i++;` as a statement: the value is unused
			auto id = static_cast<IncDecExpr *>(es->expr);
			if (id->isIncrement && id->expr->type == ExprType::VAR) {
				const string &name = static_cast<VarExpr *>(id->expr)->name;
				int slot = resolveLocal(name);
				if (slot != -1 && !specOf(name)) {
					emitIncLocal(slot, es->line, es->col);
					break;
				}
			}
		}
		compile(es->expr);
		if (isReplMode && scopeDepth == 0) {
			emitByte(OpCode::OP_REPL_PRINT, es->line, es->col);
		} else {
			// `spawn f(x)` alone, or a function that returns a task: the handle dies here, and the error of a task that failed is raised
			emitByte(programSpawns && es->expr->type == ExprType::CALL ? OpCode::OP_POP_CHECK : OpCode::OP_POP, es->line, es->col);
		}
		break;
	}
	case StmtType::ASSERT: {
		auto as = static_cast<AssertStmt *>(s);
		compile(as->condition);
		int failJump = emitJump(OpCode::OP_JUMP_IF_FALSE, as->line, 0);
		emitByte(OpCode::OP_POP, as->line, 0);
		int successJump = emitJump(OpCode::OP_JUMP, as->line, 0);
		patchJump(failJump);
		emitByte(OpCode::OP_POP, as->line, 0);
		if (as->message)
			compile(as->message);
		else {
			std::string msg =
				"Assertion failed on line " + std::to_string(as->line);
			emitConstant(Value::String(msg), as->line, 0);
		}
		emitConstant(Value::String("AssertionError"), as->line, 0);
		emitByte(OpCode::OP_THROW, as->line, as->col);
		patchJump(successJump);
		break;
	}
	case StmtType::THROW: {
		auto ts = static_cast<ThrowStmt *>(s);
		compile(ts->message);
		emitConstant(Value::String(ts->errorType), ts->line, 0);
		emitByte(OpCode::OP_THROW, ts->line, ts->col);
		break;
	}
	case StmtType::TRY:
		compileTry(static_cast<TryStmt *>(s));
		break;
	case StmtType::IMPORT: {
		auto imp = static_cast<ImportStmt *>(s);
		if (std::string out = ylang::leftOutModule(imp->libName); !out.empty()) throw ModuleNotFoundError(out, imp->line, imp->col);
		emitConstant(Value::String(imp->libName), imp->line, 0);
		for (const auto &sym : imp->symbols)
			emitConstant(Value::String(sym), imp->line, 0);
		emitByte(OpCode::OP_IMPORT, imp->line, 0);
		// an import inside a scope binds locals: bit 7 of the count tells the VM to leave the globals alone
		const bool localImport = scopeDepth > 0 && !(imp->symbols.size() == 1 && imp->symbols[0] == "*");
		if (localImport && imp->symbols.size() > 127)
			throw RangeError("Too many names in one import (limit 127)", imp->line, 0);
		chunk->write((uint8_t)(countByte(imp->symbols.size(), imp->line, 0) | (localImport ? 0x80 : 0)), imp->line, 0);
		if (imp->symbols.empty()) {
			auto getModuleName = [](const std::string &path) {
				size_t slash = path.find_last_of("/\\");
				std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
				if (name.length() > 4 && name.substr(name.length() - 4) == ".ymm") {
					name = name.substr(0, name.length() - 4);
				}
				return name;
			};
			std::string modName = getModuleName(imp->libName);
			if (scopeDepth > 0) {
				addLocal(modName);
			} else {
				emitIdentifier(OpCode::OP_DEFINE_VAR, modName, imp->line, 0);
				chunk->write(1, imp->line, 0); // the module name is a constant
			}
			if (isCompileOnly && interp) {
				if (interp->env->existsLocal(modName) && interp->env->vars.at(modName).isConst) {
					// the same module imported again: already registered
				} else if (interp->builtinModule(imp->libName)) {
					interp->modules[imp->libName](interp->env, {});
				} else if (interp->builtinModule(modName)) {
					interp->modules[modName](interp->env, {});
				} else {
					// To avoid throwing false positives if it's a valid local .ymm file import, we just define it as a dummy NoType.
					interp->env->set(modName, Value::NoType(), false);
				}
			}
		} else {
			if (scopeDepth > 0) {
				for (const auto &sym : imp->symbols) {
					addLocal(sym);
				}
			} else {
				for (int i = (int)imp->symbols.size() - 1; i >= 0; i--) {
					emitIdentifier(OpCode::OP_DEFINE_VAR, imp->symbols[i], imp->line, 0);
					chunk->write(0x20, imp->line, 0); // const when the name holds a function or a class
				}
			}
			if (isCompileOnly && interp) {
				if (interp->builtinModule(imp->libName)) {
					importNames([&](const std::string &lib, const std::vector<std::string> &names, const std::shared_ptr<Env> &env) { interp->modules[lib](env, names); }, imp->libName, imp->symbols, interp->env);
				} else {
					// If we can't statically find the module, just register the symbols so they don't throw NameError.
					for (const auto &sym : imp->symbols) {
						interp->env->set(sym, Value::NoType(), false);
					}
					// `import * from "file.ymm"`: the top-level names of that file (read once, only for -c)
					if (imp->symbols.size() == 1 && imp->symbols[0] == "*" && imp->libName.size() > 4 && imp->libName.compare(imp->libName.size() - 4, 4, ".ymm") == 0) {
						namespace fs = std::filesystem;
						fs::path fp(imp->libName);
						std::error_code ec;
						if (!fs::exists(fp, ec) && fp.is_relative() && !lexSourcePath.empty())
							fp = fs::path(lexSourcePath).parent_path() / fp;
						if (!fs::exists(fp, ec)) { std::string inst = installedYmmPath(imp->libName); if (!inst.empty()) fp = inst; }
						std::ifstream in(fp, std::ios::binary);
						if (in) {
							std::stringstream ss;
							ss << in.rdbuf();
							auto savedErrors = lexErrors;
							try {
								PragmaInfo pragma = scanPragma(ss.str());
								auto tokens = tokenize(pragma.cleaned);
								Parser parser(tokens);
								while (!parser.isAtEnd())
									if (Stmt *st = parser.parseStmtRecovering()) {
										auto pub = [&](const std::string &nm) { return !parser.privateNames.count(nm); }; // `import *` leaves out the `#private:` names
										if (st->type == StmtType::FUNC && pub(static_cast<FuncStmt *>(st)->name))
											interp->env->set(static_cast<FuncStmt *>(st)->name, Value::NoType(), false);
										else if (st->type == StmtType::CLASS && pub(static_cast<ClassStmt *>(st)->name))
											interp->env->set(static_cast<ClassStmt *>(st)->name, Value::NoType(), false);
										else if (st->type == StmtType::LET && pub(static_cast<LetStmt *>(st)->name))
											interp->env->set(static_cast<LetStmt *>(st)->name, Value::NoType(), false);
									}
							} catch (...) {
							}
							lexErrors = std::move(savedErrors);
						}
					}
				}
			}
		}
		break;
	}
	case StmtType::LET: {
		auto let = static_cast<LetStmt *>(s);
		const std::shared_ptr<TypeSpec> spec = let->spec ? let->spec : let->strict && let->value && let->value->type != ExprType::OWNERSHIP ? inferredIntSpec(let->sty) : nullptr;
		bool isSelf = (let->name.rfind("self.", 0) == 0);
		bool isObj = (let->name.rfind("obj.", 0) == 0);
		if (let->name == "None")
			throw SyntaxError("'None' is a built-in value and cannot be redefined", let->line, let->col);
		if (!isSelf && !isObj && let->name.find('.') != string::npos)
			throw SyntaxError("Cannot declare a property with 'let' outside a class", let->line, let->col)
				.help("assign it instead: " + let->name + " = ...");
		if (isSelf || isObj) {
			string propName = let->name.substr(isSelf ? 5 : 4);
			int objSlot = resolveLocal(isSelf ? "self" : "obj");
			if (objSlot == -1)
				throw NameError("Cannot use '" + string(isSelf ? "self" : "obj") + "' outside of a method.", let->line, let->col);
			emitByte(OpCode::OP_GET_LOCAL, let->line, let->col);
			chunk->write((uint8_t)objSlot, let->line, let->col);
			if (let->value) {
				pushTemp(); // the object sits on the stack while the value is compiled
				compile(let->value);
				popTemps(1);
				if (spec)
					emitTypeCheck(spec, propName, let->line, let->col);
			} else
				emitByte(OpCode::OP_NOTYPE, let->line, let->col);
			emitIdentifier(OpCode::OP_SET_PROPERTY, propName, let->line, let->col);
			// access of the section the declaration sits in unless tagged; 4 const, 8 locked, 16 = declaration
			AccessLevel declAccess = let->accessExplicit ? let->access : sectionAccess;
			chunk->write((uint8_t)((uint8_t)declAccess | (let->isConst ? 4 : 0) | ((let->isLocked || (spec && spec->alts.empty() && !spec->strictTvar)) ? 8 : 0) | (let->isWeak ? 32 : 0) | 16), let->line, let->col);
			emitByte(OpCode::OP_POP, let->line, let->col);
			break;
		}
		if (scopeDepth == 0 && let->value &&
			 let->value->type == ExprType::OWNERSHIP) {
			auto o = static_cast<OwnershipExpr *>(let->value);
			if (o->mode == CopyMode::REF && !let->isConst && (dynamic_cast<IndexExpr *>(o->expr) || dynamic_cast<VarExpr *>(o->expr))) { // (DEFINE_REF has no const flag: `let const g = @x` is a plain definition)
				auto idx = dynamic_cast<IndexExpr *>(o->expr);
				if (idx) { // DEFINE_REF pops the base and the index, so they go first
					compile(idx->base);
					compile(idx->index);
				}
				emitIdentifier(OpCode::OP_DEFINE_REF, let->name, let->line,
					let->col);
				if (auto v = dynamic_cast<VarExpr *>(o->expr)) {
					emitIdentifier(OpCode::OP_REF_VAR, v->name, let->line,
						let->col);
					if (auto sp = specOf(v->name))
						globalSpecs[let->name] = sp; // the reference keeps the owner's declared type
				}
				else if (idx)
					emitByte(OpCode::OP_REF_INDEX, let->line, let->col);
				break;
			}
		}
		bool hasDefault = false;
		string refOwner;
		std::shared_ptr<TypeSpec> refSpec; // `let r = @m`: r writes through to m, so it keeps m's declared type
		if (!spec && let->value && let->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(let->value)->mode == CopyMode::REF)
			if (auto rv = dynamic_cast<VarExpr *>(static_cast<OwnershipExpr *>(let->value)->expr))
			{
				refSpec = specOf(rv->name);
				refOwner = rv->name;
			}
		if (let->value) {
			compile(let->value);
			if (let->value->type != ExprType::OWNERSHIP &&
				 let->value->type != ExprType::LIST &&
				 let->value->type != ExprType::DICT &&
				 let->value->type != ExprType::SET &&
				 let->value->type != ExprType::TUPLE &&
				 let->value->type != ExprType::VECTOR &&
				 let->value->type != ExprType::LAMBDA &&
				 let->value->type != ExprType::NUMBER &&
				 let->value->type != ExprType::BOOL) {
				// `let v2 := v1`: a vector is shared like any other object (ruling 11, 2026-12-14); the other types copy as for `=`
				emitByte(let->isLocked && !spec ? OpCode::OP_BIND_ALIAS : OpCode::OP_SHALLOW_COPY, let->line, let->col);
			}
		} else if (spec && compileSpecDefault(spec.get(), let->line, let->col))
			hasDefault = true; // `let b: int(5)`: the declared default is the value
		else
			emitByte(OpCode::OP_NOTYPE, let->line, let->col);
		if (spec && (let->value || hasDefault)) {
			std::shared_ptr<TypeSpec> checkSpec = spec;
			// ruling 14: `let x: uint8 = n` with n a plain int variable warns at run time (strict mode refuses it)
			bool fixedTarget = checkSpec->base == ValueType::FIXED;
			for (auto &alt : checkSpec->alts)
				fixedTarget = fixedTarget || alt->base == ValueType::FIXED;
			if (fixedTarget && let->value && !hasDefault && let->value->type != ExprType::NUMBER &&
				 !(let->value->type == ExprType::BINARY && static_cast<BinExpr *>(let->value)->unary && static_cast<BinExpr *>(let->value)->right->type == ExprType::NUMBER)) {
				Value folded;
				if (!tryExtractConstant(let->value, folded)) {
					checkSpec = std::make_shared<TypeSpec>(*spec);
					checkSpec->warnPlain = true;
				}
			}
			emitTypeCheck(checkSpec, let->name, let->line, let->col);
		}
		// `let a: int()` without a value: the declared type is enforced on assignment, so the first assignment may set it
		const bool lockNow = let->isLocked && (let->value || hasDefault || !spec);
		if (scopeDepth > 0) {
			if (let->isConst || lockNow) {
				emitByte(OpCode::OP_SET_FLAGS, let->line, let->col);
				uint8_t flags = 0;
				if (let->isConst)
					flags |= 0x01;
				if (lockNow)
					flags |= 0x02;
				chunk->write(flags, let->line, let->col);
			}
			addLocal(let->name);
			locals.back().spec = spec ? spec : refSpec;
			if (!spec && refSpec)
				locals.back().specOwner = refOwner;
			if (spec && spec->isPlain() && let->isLocked && let->value &&
				 (spec->base == ValueType::INT || spec->base == ValueType::FLOAT)) {
				locals.back().hasKnownType = true; // `let x: int() = ...`: checked, then locked
				locals.back().knownType = spec->base;
			}
			if (let->value) {
				// We no longer set hasKnownValue for non-const locals here!
				// Because otherwise variables like loop counters (j=0) will be wrongly folded as constants
			}
			if (let->isLocked && let->value) {
				ValueType vt = tryExtractType(let->value);
				if (vt != ValueType::NOTYPE && (!spec || (spec->isPlain() && spec->base == vt))) { // `let x: float := 3` holds a float
					locals.back().hasKnownType = true;
					locals.back().knownType = vt;
				}
			}
			if (let->isConst && let->value) {
				Value constVal;
				if (tryExtractConstant(let->value, constVal) && constAfterCheck(spec, constVal)) {
					locals.back().isConst = true;
					locals.back().hasKnownValue = true;
					locals.back().knownValue = std::move(constVal);
				}
			}
			if (let->isConst && let->value && !let->spec) { // D154: a const local bound to a literal of constants (nobody can change it)
				Value coll;
				if (constMembershipLiteral(let->value, coll)) {
					locals.back().hasConstColl = true;
					locals.back().constColl = std::move(coll);
				}
			}
			if (DEBUGGER_MODE_IS_ENABLED)
				emitIdentifier(OpCode::OP_DEBUG_NAME, let->name, let->line,
					let->col);
		} else {
			emitIdentifier(OpCode::OP_DEFINE_VAR, let->name, let->line,
				let->col);
			globalLets.insert(let->name);
			if (spec)
				globalSpecs[let->name] = spec;
			else
				globalSpecs.erase(let->name);
			uint8_t flags = 0;
			if (let->isConst)
				flags |= 0x01;
			if (lockNow)
				flags |= 0x02;
			chunk->write(flags, let->line, let->col);
			if (let->isConst && let->value) {
				Value constVal;
				if (tryExtractConstant(let->value, constVal) && constAfterCheck(spec, constVal)) {
					setKnownGlobal(let->name, constVal);
				}
			}
			if (isCompileOnly && interp) {
				interp->env->set(let->name, Value::NoType(), false);
			}
		}
		break;
	}
	case StmtType::ASSIGN: {
		auto as = static_cast<AssignStmt *>(s);
		const bool logicalEq = as->op == TokenType::AND_EQ || as->op == TokenType::OR_EQ || as->op == TokenType::XOR_EQ;
		if (auto get = dynamic_cast<GetExpr *>(as->target)) {
			compile(get->object);
			pushTemp();
			if (as->op != TokenType::ASSIGN) {
				emitByte(OpCode::OP_DUP, as->line, as->col);
				emitIdentifier(OpCode::OP_GET_PROPERTY, get->name, as->line,
					as->col);
				if (logicalEq)
					compileCompoundLogical(as->op, as->value, as->line, as->col);
				else {
					pushTemp();
					if (as->op != TokenType::ASSIGN && as->op != TokenType::COLON_EQ) markLiteralOperand(as->value); // a compound operand: `x[i] += 5`
					compile(as->value);
					popTemps(1);
				}
				switch (as->op) {
				case TokenType::PLUS_EQ:
					emitByte(OpCode::OP_IADD, as->line, as->col);
					break;
				case TokenType::MINUS_EQ:
					emitByte(OpCode::OP_ISUB, as->line, as->col);
					break;
				case TokenType::STAR_EQ:
					emitByte(OpCode::OP_IMUL, as->line, as->col);
					break;
				case TokenType::DIV_EQ:
					emitByte(OpCode::OP_IDIV, as->line, as->col);
					break;
				case TokenType::FLOOR_DIV_EQ:
					emitByte(OpCode::OP_IFLOOR_DIV, as->line, as->col);
					break;
				case TokenType::MOD_EQ:
					emitByte(OpCode::OP_IMOD, as->line, as->col);
					break;
				case TokenType::POW_EQ:
					emitByte(OpCode::OP_IPOW, as->line, as->col);
					break;
				case TokenType::BITWISE_AND_EQ:
					emitByte(OpCode::OP_BITWISE_AND, as->line, as->col);
					break;
				case TokenType::BITWISE_OR_EQ:
					emitByte(OpCode::OP_BITWISE_OR, as->line, as->col);
					break;
				case TokenType::BITWISE_XOR_EQ:
					emitByte(OpCode::OP_BITWISE_XOR, as->line, as->col);
					break;
				case TokenType::BITWISE_SHL_EQ:
					emitByte(OpCode::OP_BITWISE_SHL, as->line, as->col);
					break;
				case TokenType::BITWISE_SHR_EQ:
					emitByte(OpCode::OP_BITWISE_SHR, as->line, as->col);
					break;

				case TokenType::AND_EQ:
				case TokenType::OR_EQ:
				case TokenType::XOR_EQ:
					break; // done above
				default:
					throw SyntaxError(
						"Unknown/Unsupported augmented assignment operator",
						as->line, as->col);
				}
			} else {
				if (as->op != TokenType::ASSIGN && as->op != TokenType::COLON_EQ) markLiteralOperand(as->value); // a compound operand: `x[i] += 5`
				compile(as->value); // Stack: [obj, val]
			}
			popTemps(1);
			emitIdentifier(OpCode::OP_SET_PROPERTY, get->name, as->line, as->col);
			chunk->write((uint8_t)((int)AccessLevel::PUBLIC | (as->lockType ? 8 : 0)), as->line, as->col); // `:=` locks the type
			emitByte(OpCode::OP_POP, as->line, as->col);
			break;
		}
		if (auto idx = dynamic_cast<IndexExpr *>(as->target)) {
			if (as->op != TokenType::ASSIGN) {
				compile(idx->base);
				pushTemp();
				compile(idx->index);
				pushTemp();
				emitByte(OpCode::OP_DUP_2, as->line, as->col);
				emitByte(OpCode::OP_GET_INDEX, as->line, as->col);
				if (logicalEq)
					compileCompoundLogical(as->op, as->value, as->line, as->col);
				else {
					pushTemp();
					if (as->op != TokenType::ASSIGN && as->op != TokenType::COLON_EQ) markLiteralOperand(as->value); // a compound operand: `x[i] += 5`
					compile(as->value);
					popTemps(1);
				}
				popTemps(2);
				switch (as->op) {
				case TokenType::PLUS_EQ:
					emitByte(OpCode::OP_IADD, as->line, as->col);
					break;
				case TokenType::MINUS_EQ:
					emitByte(OpCode::OP_ISUB, as->line, as->col);
					break;
				case TokenType::STAR_EQ:
					emitByte(OpCode::OP_IMUL, as->line, as->col);
					break;
				case TokenType::DIV_EQ:
					emitByte(OpCode::OP_IDIV, as->line, as->col);
					break;
				case TokenType::FLOOR_DIV_EQ:
					emitByte(OpCode::OP_IFLOOR_DIV, as->line, as->col);
					break;
				case TokenType::MOD_EQ:
					emitByte(OpCode::OP_IMOD, as->line, as->col);
					break;
				case TokenType::POW_EQ:
					emitByte(OpCode::OP_IPOW, as->line, as->col);
					break;
				case TokenType::BITWISE_AND_EQ:
					emitByte(OpCode::OP_BITWISE_AND, as->line, as->col);
					break;
				case TokenType::BITWISE_OR_EQ:
					emitByte(OpCode::OP_BITWISE_OR, as->line, as->col);
					break;
				case TokenType::BITWISE_XOR_EQ:
					emitByte(OpCode::OP_BITWISE_XOR, as->line, as->col);
					break;
				case TokenType::BITWISE_SHL_EQ:
					emitByte(OpCode::OP_BITWISE_SHL, as->line, as->col);
					break;
				case TokenType::BITWISE_SHR_EQ:
					emitByte(OpCode::OP_BITWISE_SHR, as->line, as->col);
					break;
				case TokenType::AND_EQ:
				case TokenType::OR_EQ:
				case TokenType::XOR_EQ:
					break; // done above
				default:
					throw SyntaxError("Unknown augmented assignment",
						as->line, as->col);
				}
				emitByte(OpCode::OP_SET_INDEX, as->line, as->col);
				emitByte(OpCode::OP_POP, as->line, as->col);
				break;
			}
			compile(idx->base);
			pushTemp();
			compile(idx->index);
			pushTemp();
			if (as->op != TokenType::ASSIGN && as->op != TokenType::COLON_EQ) markLiteralOperand(as->value); // a compound operand: `x[i] += 5`
			compile(as->value);
			popTemps(2);
			emitByte(OpCode::OP_SET_INDEX, as->line, as->col);
			emitByte(OpCode::OP_POP, as->line, as->col);
			break;
		}
		if (as->target->type != ExprType::VAR)
			throw SyntaxError("Cannot assign to this expression", as->line, as->col).help("only variables, properties (a.b) and indexes (a[i]) can be assigned to");
		auto v = static_cast<VarExpr *>(as->target);
		if (auto o = dynamic_cast<OwnershipExpr *>(as->value)) {
			if (scopeDepth == 0 && o->mode == CopyMode::REF) {
				emitIdentifier(OpCode::OP_SET_REF, v->name, as->line,
					as->col);
				if (auto targetVar = dynamic_cast<VarExpr *>(o->expr)) {
					emitIdentifier(OpCode::OP_REF_VAR, targetVar->name,
						as->line, as->col);
				} else if (auto idx = dynamic_cast<IndexExpr *>(o->expr)) {
					compile(idx->base);
					compile(idx->index);
					emitByte(OpCode::OP_REF_INDEX, as->line, as->col);
				}
				break;
			}
		}
		int arg = resolveLocal(v->name);
		if (arg == -1) { // a global function (or constant) that is assigned to is no longer a compile-time constant
			unbuilt.erase(v->name);
			if (knownGlobals->vars.count(v->name)) {
				ownGlobals().vars.erase(v->name);
				knownGlobals->env.reset();
			}
			noFold.insert(v->name);
		}
		std::shared_ptr<TypeSpec> targetSpec = specOf(v->name);
		if (arg != -1 && !targetSpec) {
			bool isInc = (as->op == TokenType::PLUS_EQ);
			if (isInc) {
				if (auto num = dynamic_cast<NumberExpr *>(as->value)) {
					if (num->val == 1 && !num->isFloat && !num->fw) {
						emitIncLocal(arg, as->line, as->col);
						break;
					}
				}
			}
		}
		if (arg != -1 && (as->op == TokenType::PLUS_EQ || as->op == TokenType::MINUS_EQ || as->op == TokenType::STAR_EQ) &&
			 locals[arg].hasKnownType && (locals[arg].knownType == ValueType::INT || locals[arg].knownType == ValueType::FLOAT) &&
			 (!targetSpec || targetSpec->isPlain()) && isStaticNumeric(as->value)) {
			markLiteralOperand(as->value);
			compile(as->value);
			emitByte(OpCode::OP_ARITH_LOCAL, as->line, as->col);
			chunk->write((uint8_t)arg, as->line, as->col);
			chunk->write(as->op == TokenType::PLUS_EQ ? 0 : as->op == TokenType::MINUS_EQ ? 1 : 2, as->line, as->col);
			break;
		}
		if (as->op == TokenType::ASSIGN)
			compileWithMode(as->value, as->line, as->col);
		else {
			if (arg != -1) {
				emitByte(OpCode::OP_GET_LOCAL, as->line, as->col);
				chunk->write((uint8_t)arg, as->line, as->col);
			} else
				emitIdentifier(OpCode::OP_GET_VAR, v->name, as->line,
					as->col);
			auto oneLit = dynamic_cast<NumberExpr *>(as->value); // `x += 1` / `x -= 1` act like `x++` / `x--`
			const bool incDec = (as->op == TokenType::PLUS_EQ || as->op == TokenType::MINUS_EQ) && oneLit && oneLit->val == 1 && !oneLit->isFloat && !oneLit->fw;
			if (incDec) {
				emitByte(OpCode::OP_INCDEC, as->line, as->col);
				chunk->write(as->op == TokenType::PLUS_EQ ? 1 : 0, as->line, as->col);
			} else if (logicalEq)
				compileCompoundLogical(as->op, as->value, as->line, as->col);
			else {
				pushTemp();
				markLiteralOperand(as->value);
				compile(as->value);
				popTemps(1);
			}
			switch (incDec ? TokenType::ASSIGN : as->op) {
			case TokenType::AND_EQ:
			case TokenType::OR_EQ:
			case TokenType::XOR_EQ:
				break; // done above
			case TokenType::PLUS_EQ:
				emitByte(OpCode::OP_IADD, as->line, as->col);
				break;
			case TokenType::MINUS_EQ:
				emitByte(OpCode::OP_ISUB, as->line, as->col);
				break;
			case TokenType::STAR_EQ:
				emitByte(OpCode::OP_IMUL, as->line, as->col);
				break;
			case TokenType::DIV_EQ:
				emitByte(OpCode::OP_IDIV, as->line, as->col);
				break;
			case TokenType::FLOOR_DIV_EQ:
				emitByte(OpCode::OP_IFLOOR_DIV, as->line, as->col);
				break;
			case TokenType::POW_EQ:
				emitByte(OpCode::OP_IPOW, as->line, as->col);
				break;
			case TokenType::MOD_EQ:
				emitByte(OpCode::OP_IMOD, as->line, as->col);
				break;
			case TokenType::BITWISE_AND_EQ:
				emitByte(OpCode::OP_BITWISE_AND, as->line, as->col);
				break;
			case TokenType::BITWISE_OR_EQ:
				emitByte(OpCode::OP_BITWISE_OR, as->line, as->col);
				break;
			case TokenType::BITWISE_XOR_EQ:
				emitByte(OpCode::OP_BITWISE_XOR, as->line, as->col);
				break;
			case TokenType::BITWISE_SHL_EQ:
				emitByte(OpCode::OP_BITWISE_SHL, as->line, as->col);
				break;
			case TokenType::BITWISE_SHR_EQ:
				emitByte(OpCode::OP_BITWISE_SHR, as->line, as->col);
				break;
			default:
				break;
			}
		}
		if (targetSpec) {
			int sl = resolveLocal(v->name);
			emitTypeCheck(targetSpec, sl != -1 && !locals[sl].specOwner.empty() ? locals[sl].specOwner : v->name, as->line, as->col);
		}
		if (arg != -1) {
			emitByte(OpCode::OP_SET_LOCAL_POP, as->line, as->col);
			chunk->write((uint8_t)arg, as->line, as->col);
		} else {
			emitIdentifier(OpCode::OP_SET_VAR, v->name, v->line ? v->line : as->line, v->line ? v->col : as->col);
			emitByte(OpCode::OP_POP, as->line, as->col);
		}
		break;
	}
	case StmtType::IF: {
		auto ifs = static_cast<IfStmt *>(s);
		vector<int> exitJumps;
		compile(ifs->condition);
		int jumpToNext =
			emitJump(OpCode::OP_POP_JUMP_IF_FALSE, ifs->line, ifs->col);
		beginScope();
		for (auto stmt : ifs->body)
			compileStmt(stmt);
		endScope(ifs->line, ifs->col);
		exitJumps.push_back(emitJump(OpCode::OP_JUMP, ifs->line, ifs->col));
		patchJump(jumpToNext);
		for (const auto &elif : ifs->elifs) {
			compile(elif.first);
			jumpToNext =
				emitJump(OpCode::OP_POP_JUMP_IF_FALSE, ifs->line, ifs->col);
			beginScope();
			for (auto stmt : elif.second)
				compileStmt(stmt);
			endScope(ifs->line, ifs->col);
			exitJumps.push_back(
				emitJump(OpCode::OP_JUMP, ifs->line, ifs->col));
			patchJump(jumpToNext);
		}
		if (!ifs->elseBody.empty()) {
			beginScope();
			for (auto stmt : ifs->elseBody)
				compileStmt(stmt);
			endScope(ifs->line, ifs->col);
		}
		for (int offset : exitJumps) {
			patchJump(offset);
		}
		break;
	}
	case StmtType::SWITCH: {
		auto sw = static_cast<SwitchStmt *>(s);
		int startAddr = (int)chunk->code.size();
		beginScope();
		compile(sw->target);
		addLocal("");
		LoopContext switchLoop = {startAddr, -1, {}, {}, false, (int)locals.size(), -1};
		switchLoop.isSwitch = true;
		loopStack.push_back(switchLoop);
		// every case value must be an int the compiler is certain of: a literal, an enum member, a `let const` with a
		// literal value, a folded constant expression. Anything else (a variable, a call, a float, a string) takes the compare chain.
		bool useTable = !sw->cases.empty();
		vector<long long> tableKeys;
		for (const auto &c : sw->cases) {
			long long k;
			if (!switchKey(c.value, k)) {
				useTable = false;
				break;
			}
			tableKeys.push_back(k);
		}
		long long minVal = 0, maxVal = 0;
		if (useTable) {
			minVal = *std::min_element(tableKeys.begin(), tableKeys.end());
			maxVal = *std::max_element(tableKeys.begin(), tableKeys.end());
			// the entry count is one byte (<= 255), the minimum is a constant index (one byte)
			if ((unsigned long long)maxVal - (unsigned long long)minVal > 254 || chunk->constants.size() >= 255)
				useTable = false;
		}
		// JUMP TABLE (Fast)
		if (useTable) {
			long long count = maxVal - minVal + 1;
			emitByte(OpCode::OP_SWITCH_TABLE, sw->line, sw->col);
			int minIdx = chunk->addConstant(Value::Int(minVal));
			chunk->write((uint8_t)minIdx, sw->line, sw->col);
			chunk->write((uint8_t)count, sw->line, sw->col);
			int tableStart = (int)chunk->code.size();
			for (int i = 0; i < count; i++) {
				chunk->write(0xff, sw->line, sw->col);
				chunk->write(0xff, sw->line, sw->col);
			}
			// The table only answers for an int target (a miss, or a target of another type, lands here). An object
			// target goes through the compare chain below: `===` may call its __identical__, as in the linear scan.
			int notObject = emitJump(OpCode::OP_JUMP_IF_NOT_OBJECT, sw->line, sw->col);
			auto compileBodyWithLoop = [&](const vector<Stmt *> &stmts) {
				beginScope();
				for (auto stmt : stmts)
					compileStmt(stmt);
				endScope(sw->line, sw->col);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
				emitLoop(startAddr, sw->line, sw->col);
			};
			// object target: the compare chain, then the default body
			vector<int> bodyJumps;
			for (const auto &c : sw->cases) {
				emitByte(OpCode::OP_GET_LOCAL, sw->line, sw->col);
				chunk->write((uint8_t)(locals.size() - 1), sw->line, sw->col);
				pushTemp();
				compile(c.value);
				popTemps(1);
				emitByte(OpCode::OP_STRICT_EQ, sw->line, sw->col);
				int nextJump = emitJump(OpCode::OP_JUMP_IF_FALSE, sw->line, sw->col);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
				bodyJumps.push_back(emitJump(OpCode::OP_JUMP, sw->line, sw->col));
				patchJump(nextJump);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
			}
			patchJump(notObject); // a target that is not an object, and the end of the chain: the default body
			compileBodyWithLoop(sw->defaultBody);
			auto patchTo = [&](int at, int target) {
				int jump = target - at - 2;
				if (jump < 0 || jump > 65535)
					throw RangeError("Too much code to jump over!", sw->line, sw->col);
				chunk->code[at] = (uint8_t)((jump >> 8) & 0xff);
				chunk->code[at + 1] = (uint8_t)(jump & 0xff);
			};
			std::map<long long, int> caseAddresses;
			for (size_t i = 0; i < sw->cases.size(); i++) {
				int addr = (int)chunk->code.size();
				caseAddresses.emplace(tableKeys[i], addr); // first duplicate wins, as in the linear scan
				patchTo(bodyJumps[i], addr);
				compileBodyWithLoop(sw->cases[i].body);
			}
			int currentPos = tableStart;
			for (long long i = 0; i < count; i++) {
				long long val = minVal + i;
				// a gap in the table: the guard right after it sends an int on to the default body
				int target = caseAddresses.count(val) ? caseAddresses[val] : tableStart + (int)count * 2;
				int offset = target - currentPos - 2;
				if (offset > 65535)
					throw RangeError("Too much code to jump over!", sw->line, sw->col);
				chunk->code[currentPos] = (uint8_t)((offset >> 8) & 0xff);
				chunk->code[currentPos + 1] = (uint8_t)(offset & 0xff);
				currentPos += 2;
			}
		}
		// LINEAR SCAN (Compatible)
		else {
			vector<int> nextCaseJumps;
			for (const auto &c : sw->cases) {
				emitByte(OpCode::OP_GET_LOCAL, sw->line, sw->col);
				chunk->write((uint8_t)(locals.size() - 1), sw->line, sw->col);
				pushTemp();
				compile(c.value);
				popTemps(1);
				emitByte(OpCode::OP_STRICT_EQ, sw->line, sw->col);
				int nextJump =
					emitJump(OpCode::OP_JUMP_IF_FALSE, sw->line, sw->col);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
				beginScope();
				for (auto stmt : c.body)
					compileStmt(stmt);
				endScope(sw->line, sw->col);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
				emitLoop(startAddr, sw->line, sw->col);
				patchJump(nextJump);
				emitByte(OpCode::OP_POP, sw->line, sw->col);
			}
			beginScope();
			for (auto stmt : sw->defaultBody)
				compileStmt(stmt);
			endScope(sw->line, sw->col);
			emitByte(OpCode::OP_POP, sw->line, sw->col);
			emitLoop(startAddr, sw->line, sw->col);
		}
		for (int b : loopStack.back().breakJumps)
			patchJump(b);
		loopStack.pop_back();
		endScope(sw->line, sw->col);
		break;
	}
	/*
	case StmtType::FUNC: {
			  auto f = static_cast<FuncStmt*>(s);
			  Chunk* funcChunk = new Chunk();
			  ByteCodeCompiler subCompiler(funcChunk);
			  subCompiler.beginScope();
			  for (const auto& param : f->params)
	subCompiler.addLocal(param.name); for (auto bodyStmt : f->body)
	subCompiler.compileStmt(bodyStmt);
	subCompiler.emitByte(OpCode::OP_NOTYPE, f->line, f->col);
	subCompiler.emitByte(OpCode::OP_RETURN, f->line, f->col); auto* funcObj
	= new FunctionObject(f->params, f->returnType, f->defaultRetArgs,
	f->returnsConst, f->body, nullptr, f->isCached, funcChunk);
	funcObj->name= f->name; Value funcVal; funcVal.type =
	ValueType::FUNCTION; if (DEBUGGER_MODE_IS_ENABLED)
	funcVal.__DEBUGGING__NAME__=funcObj->name; funcVal.ref =
	std::shared_ptr<HeapObject>(funcObj); emitConstant(funcVal, f->line,
	f->col); emitIdentifier(OpCode::OP_DEFINE_VAR, f->name, f->line,
	f->col); chunk->write((uint8_t)0, f->line, f->col); break;
	}
	*/
	case StmtType::FUNC: {
		auto f = static_cast<FuncStmt *>(s);
		lastCaptures.clear();
		emitFunction(f);
		if (!lastCaptures.empty()) {
			auto bound = lastCaptures;
			emitClosureBind(bound, f->line, f->col);
		}
		if (inFunction && scopeDepth > 0 && nestedAlias.count(f->name)) { // a nested function is local: stored under its hidden key, seen by name only inside the function that defines it
			emitIdentifier(OpCode::OP_DEFINE_VAR, nestedAlias[f->name], f->line, f->col);
			chunk->write((uint8_t)0, f->line, f->col);
			break;
		}
		if (isCompileOnly) {
			setKnownGlobal(f->name, Value::NoType());
		}
		emitIdentifier(OpCode::OP_DEFINE_VAR, f->name, f->line, f->col);
		chunk->write((uint8_t)0, f->line, f->col);
		break;
	}
	case StmtType::RETURN: {
		auto r = static_cast<ReturnStmt *>(s);
		if (r->value) {
			if (returnsRef) {
				if (auto v = dynamic_cast<VarExpr *>(r->value)) {
					emitVarRef(v->name, r->line, r->col);
				} else if (auto idx = dynamic_cast<IndexExpr *>(r->value)) {
					compile(idx->base);
					compile(idx->index);
					emitByte(OpCode::OP_REF_INDEX, r->line, r->col);
				} else {
					compile(r->value);
				}
			} else {
				compile(r->value);
				if (mayBeField(r->value)) {
					emitByte(OpCode::OP_SET_FLAGS, r->line, r->col);
					chunk->write((uint8_t)0x08, r->line, r->col);
				}
			}
		} else {
			emitByte(OpCode::OP_NOTYPE, r->line, r->col);
		}
		if (!tryStack.empty()) { // the value waits on the stack while finally blocks run
			pushTemp();
			emitTryUnwind(0, r->line, r->col, true);
			popTemps(1);
		}
		if (programSpawns)
			emitByte(OpCode::OP_SKIP, r->line, r->col); // the frame's locals die by an early exit (see BREAK); the VM clears the mark where it checks pending warnings
		emitByte(OpCode::OP_RETURN, r->line, r->col);
		break;
	}
	case StmtType::MULTI_LET: {
		auto m = static_cast<MultiLetStmt *>(s);
		auto specAt = [&](size_t i) { return i < m->specs.size() && m->specs[i] ? m->specs[i] : m->strict && i < m->stys.size() && (m->unpack || (m->values[i] && m->values[i]->type != ExprType::OWNERSHIP)) ? inferredIntSpec(m->stys[i]) : nullptr; };
		vector<char> hasDef(m->values.size(), 0); // `let x: int(7), y: str("s")`: the declared default is the value
		auto lockAt = [&](size_t i) { return m->isLocked && (m->values[i] || hasDef[i] || !specAt(i)); }; // a typed name without a value is not locked yet
		if (m->unpack) { // one value, unpacked at run time into every name
			compileWithMode(m->values[0], m->line, m->col);
			emitByte(OpCode::OP_UNPACK_N, m->line, m->col);
			if (m->names.size() > 127)
				throw SyntaxError("Too many names in one unpacking `let` (at most 127)", m->line, m->col);
			chunk->write((uint8_t)(m->names.size() | (scopeDepth > 0 && m->isConsts[0] ? 0x80 : 0)), m->line, m->col); // 0x80: the new locals are const (globals get it from DEFINE_VAR)
		}
		for (size_t i = 0; i < m->values.size() && !m->unpack; i++) {
			Expr *val = m->values[i];
			if (val)
				compileWithMode(val, val->line, val->col);
			else if (specAt(i) && compileSpecDefault(specAt(i).get(), m->line, m->col))
				hasDef[i] = 1;
			else
				emitByte(OpCode::OP_NOTYPE, m->line, m->col);
			if ((val || hasDef[i]) && specAt(i))
				emitTypeCheck(specAt(i), m->names[i], m->line, m->col);
			if (scopeDepth > 0 && (m->isConsts[i] || lockAt(i))) { // a local's flags are set on its value, right after it is computed
				emitByte(OpCode::OP_SET_FLAGS, m->line, m->col);
				chunk->write((uint8_t)((m->isConsts[i] ? 0x01 : 0) | (lockAt(i) ? 0x02 : 0)), m->line, m->col);
			}
			pushTemp();
		}
		popTemps(m->unpack ? 0 : (int)m->values.size());
		if (scopeDepth > 0) {
			for (size_t i = 0; i < m->names.size(); i++) {
				addLocal(m->names[i]);
				locals.back().spec = specAt(i);
			}
			for (size_t i = 0; i < m->names.size() && m->unpack; i++) { // the names are copies of the elements, and a copy forgets its element type
				if (!specAt(i) || specAt(i)->args.empty())
					continue;
				emitByte(OpCode::OP_GET_LOCAL, m->line, m->col);
				chunk->write((uint8_t)resolveLocal(m->names[i]), m->line, m->col);
				emitTypeCheck(specAt(i), m->names[i], m->line, m->col);
				emitByte(OpCode::OP_POP, m->line, m->col);
			}
		} else {
			for (size_t i = 0; i < m->names.size(); i++) {
				globalLets.insert(m->names[i]);
				if (specAt(i))
					globalSpecs[m->names[i]] = specAt(i);
			}
		}
		if (scopeDepth > 0) {
		} else {
			for (int i = (int)m->names.size() - 1; i >= 0; i--) {
				Expr *valExpr = m->values[i];
				if (valExpr && !m->isConsts[i] && valExpr->type == ExprType::OWNERSHIP &&
					 static_cast<OwnershipExpr *>(valExpr)->mode ==
						 CopyMode::REF &&
					 (dynamic_cast<IndexExpr *>(static_cast<OwnershipExpr *>(valExpr)->expr) || dynamic_cast<VarExpr *>(static_cast<OwnershipExpr *>(valExpr)->expr))) {
					auto o = static_cast<OwnershipExpr *>(valExpr);
					auto idx = dynamic_cast<IndexExpr *>(o->expr);
					emitByte(OpCode::OP_POP, m->line, m->col); // the value pushed above; the reference is made from the name itself
					if (idx) { // DEFINE_REF pops the base and the index, so they go first
						compile(idx->base);
						compile(idx->index);
					}
					emitIdentifier(OpCode::OP_DEFINE_REF, m->names[i], m->line,
						m->col);
					if (auto v = dynamic_cast<VarExpr *>(o->expr))
						emitIdentifier(OpCode::OP_REF_VAR, v->name, m->line,
							m->col);
					else if (idx)
						emitByte(OpCode::OP_REF_INDEX, m->line, m->col);
				} else {
					if (m->unpack && specAt(i) && !specAt(i)->args.empty())
						emitTypeCheck(specAt(i), m->names[i], m->line, m->col);
					emitIdentifier(OpCode::OP_DEFINE_VAR, m->names[i], m->line,
						m->col);
					uint8_t flags = 0;
					if (m->isConsts[i])
						flags |= 0x01;
					if (lockAt(i))
						flags |= 0x02;
					chunk->write(flags, m->line, m->col);
					if (isCompileOnly && interp) {
						interp->env->set(m->names[i], Value::NoType(), false);
					}
				}
			}
		}
		break;
	}
	case StmtType::MULTI_ASSIGN: {
		auto ma = static_cast<MultiAssignStmt *>(s);
		for (auto val : ma->values) {
			compileWithMode(val, val->line, val->col);
			pushTemp();
		}
		popTemps((int)ma->values.size());
		if (ma->unpack) {
			emitByte(OpCode::OP_UNPACK_N, ma->line, ma->col);
			chunk->write((uint8_t)ma->targets.size(), ma->line, ma->col);
		}
		for (int i = (int)ma->targets.size() - 1; i >= 0; i--) {
			if (ma->targets[i]->type != ExprType::VAR)
				throw SyntaxError("Cannot assign to this expression", ma->line, ma->col).help("only variables can be assigned in a multiple assignment");
			auto v = static_cast<VarExpr *>(ma->targets[i]);
			int arg = resolveLocal(v->name);
			if (std::shared_ptr<TypeSpec> spec = specOf(v->name))
				emitTypeCheck(spec, v->name, ma->line, ma->col);
			if (arg != -1) {
				emitByte(OpCode::OP_SET_LOCAL_POP, ma->line, ma->col);
				chunk->write((uint8_t)arg, ma->line, ma->col);
			} else {
				emitIdentifier(OpCode::OP_SET_VAR, v->name, ma->line,
					ma->col);
				emitByte(OpCode::OP_POP, ma->line, ma->col);
			}
		}
		break;
	}
	case StmtType::WHILE: {
		if (!isCTLE && tryEvaluateCompileTimeLoop(s)) {
			break;
		}
		beginScope();
		auto w = static_cast<WhileStmt *>(s);
		int startAddr = (int)chunk->code.size();
		LoopContext loop = {startAddr, startAddr, {}, {}, false, (int)locals.size(), -1};
		loopStack.push_back(loop);
		bool optimized = false;
		int exitJump = -1;
		if (w->condition->type == ExprType::BINARY) {
			auto bin = static_cast<BinExpr *>(w->condition);
			if (bin->op == TokenType::LT) {
				if (bin->left->type == ExprType::VAR) {
					auto var = static_cast<VarExpr *>(bin->left);
					int localSlot = resolveLocal(var->name);
					if (localSlot != -1 && chunk->constants.size() < 255 && // the fused compare has a one-byte constant operand
						 bin->right->type == ExprType::NUMBER &&
						 numberLiteralValue(static_cast<NumberExpr *>(bin->right)).type == ValueType::INT) {
						auto num = static_cast<NumberExpr *>(bin->right);
						optimized = true;
						emitByte(OpCode::OP_JUMP_IF_NOT_LT, w->line, w->col);
						chunk->write((uint8_t)localSlot, w->line, w->col);
						int constIdx =
							chunk->addConstant(numberLiteralValue(num));
						chunk->write((uint8_t)constIdx, w->line, w->col);
						exitJump = (int)chunk->code.size();
						chunk->write(0xff, w->line, w->col);
						chunk->write(0xff, w->line, w->col);
					}
				}
			}
		}
		if (!optimized) {
			compile(w->condition);
			exitJump = emitJump(OpCode::OP_POP_JUMP_IF_FALSE, w->line, w->col);
		}
		beginScope();
		if (isCTLE)
			emitByte(OpCode::OP_CTLE_TICK, w->line, w->col);
		for (auto stmt : w->body)
			compileStmt(stmt);
		endScope(w->line, w->col);
		emitLoop(startAddr, w->line, w->col);
		patchJump(exitJump);
		giveUpOnEndlessLoop(w->condition);
		for (int b : loopStack.back().breakJumps)
			patchJump(b);
		loopStack.pop_back();
		endScope(w->line, w->col);
		break;
	}
	case StmtType::DO_WHILE: {
		if (!isCTLE && tryEvaluateCompileTimeLoop(s)) {
			break;
		}
		auto dw = static_cast<DoWhileStmt *>(s);
		int startAddr = (int)chunk->code.size();
		if (isCTLE)
			emitByte(OpCode::OP_CTLE_TICK, dw->line, dw->col);
		beginScope();
		LoopContext loop = {startAddr, -1, {}, {}, false, (int)locals.size(), -1};
		loopStack.push_back(loop);
		beginScope();
		for (auto stmt : dw->body)
			compileStmt(stmt);
		endScope(dw->line, dw->col);
		for (int jump : loopStack.back().continueJumps)
			patchJump(jump);
		compile(dw->condition);
		int exitJump =
			emitJump(OpCode::OP_JUMP_IF_FALSE, dw->line, dw->col);
		emitByte(OpCode::OP_POP, dw->line, dw->col);
		emitLoop(startAddr, dw->line, dw->col);
		patchJump(exitJump);
		emitByte(OpCode::OP_POP, dw->line, dw->col);
		giveUpOnEndlessLoop(dw->condition);
		for (int b : loopStack.back().breakJumps)
			patchJump(b);
		loopStack.pop_back();
		endScope(dw->line, dw->col);
		break;
	}
	case StmtType::FOR: {
		if (!isCTLE && tryEvaluateCompileTimeLoop(s)) {
			break;
		}
		beginScope();
		auto f = static_cast<ForStmt *>(s);
		for (auto init : f->inits) {
			// strict files: the variable of `for let i = 0 ...` is an int that never grows into a bigint, as with `:=` (31 Dec 2026)
			if (init && init->type == StmtType::LET) {
				auto l = static_cast<LetStmt *>(init);
				if (l->strict && l->value && l->sty && l->sty->k == TK::Int)
					l->isLocked = true;
			} else if (init && init->type == StmtType::MULTI_LET) {
				auto m = static_cast<MultiLetStmt *>(init);
				if (m->strict && !m->unpack && std::find(m->values.begin(), m->values.end(), nullptr) == m->values.end())
					m->isLocked = true;
			}
			compileStmt(init);
		}
		int condAddr = (int)chunk->code.size();
		int exitJump = -1;
		bool fusedCond = false; // `i < 100` on a local: one instruction, nothing left on the stack
		if (f->condition && f->condition->type == ExprType::BINARY) {
			auto bin = static_cast<BinExpr *>(f->condition);
			if (bin->op == TokenType::LT && bin->left && bin->left->type == ExprType::VAR && bin->right->type == ExprType::NUMBER &&
				 numberLiteralValue(static_cast<NumberExpr *>(bin->right)).type == ValueType::INT) {
				int slot = resolveLocal(static_cast<VarExpr *>(bin->left)->name);
				if (slot != -1 && chunk->constants.size() < 255) { // one-byte constant operand
					emitByte(OpCode::OP_JUMP_IF_NOT_LT, f->line, f->col);
					chunk->write((uint8_t)slot, f->line, f->col);
					chunk->write((uint8_t)chunk->addConstant(numberLiteralValue(static_cast<NumberExpr *>(bin->right))), f->line, f->col);
					exitJump = (int)chunk->code.size();
					chunk->write(0xff, f->line, f->col);
					chunk->write(0xff, f->line, f->col);
					fusedCond = true;
				}
			}
		}
		if (f->condition && !fusedCond) {
			compile(f->condition);
			exitJump = emitJump(OpCode::OP_POP_JUMP_IF_FALSE, f->line, f->col);
		}
		LoopContext loop = {condAddr, -1, {}, {}, false, (int)locals.size(), -1};
		loopStack.push_back(loop);
		beginScope();
		if (isCTLE)
			emitByte(OpCode::OP_CTLE_TICK, f->line, f->col);
		for (auto stmt : f->body)
			compileStmt(stmt);
		endScope(f->line, f->col);
		int stepStart = (int)chunk->code.size();
		for (int jump : loopStack.back().continueJumps) {
			patchJump(jump);
		}
		loopStack.back().stepAddress = stepStart;
		for (auto step : f->steps)
			compileStmt(step);
		emitLoop(condAddr, f->line, f->col);
		if (exitJump != -1)
			patchJump(exitJump);
		for (int b : loopStack.back().breakJumps)
			patchJump(b);
		loopStack.pop_back();
		endScope(f->line, f->col);
		break;
	}
	case StmtType::FOR_EACH: {
		auto fe = static_cast<ForEachStmt *>(s);
		beginScope();
		size_t colCount = fe->collections.size();
		size_t varCount = fe->loopVars.size();
		bool isDictUnpack = (colCount == 1 && varCount == 2);
		bool isTupleUnpack = (colCount == 1 && varCount > 2); // `for a, b, c in triples`
		if (!isDictUnpack && !isTupleUnpack && colCount != varCount)
			throw ValueError("Mismatch between loop variables and collections.", fe->line, fe->col)
				.help("write one collection per variable (`for a, b in xs, ys`), or one list of tuples for all of them (`for a, b, c in rows`)");
		if (isTupleUnpack && std::find(fe->isRef.begin(), fe->isRef.end(), true) != fe->isRef.end())
			throw OwnershipError("Cannot loop by reference over the parts of tuples", fe->line, fe->col)
				.help("the parts of a tuple cannot be changed in place; loop over the rows (`for row in rows`)");
		int streamCount = isDictUnpack ? 2 : (int)varCount;
		bool dictRefValues = isDictUnpack && fe->isRef.size() > 1 && fe->isRef[1]; // `for k, @v in d`: v refers to the entry
		if (isDictUnpack && !fe->isRef.empty() && fe->isRef[0])
			throw OwnershipError("Cannot loop over the keys of a dictionary by reference", fe->line, fe->col)
				.help("keys cannot be changed in place; write `for k, @v in d` to change the values");
		if (isDictUnpack) {
			compile(fe->collections[0]);
			emitByte(dictRefValues ? OpCode::OP_UNPACK_DICT_REF : OpCode::OP_UNPACK_DICT, fe->line, fe->col);
		} else if (isTupleUnpack) {
			compile(fe->collections[0]);
			emitByte(OpCode::OP_UNPACK_STREAMS, fe->line, fe->col);
			chunk->write((uint8_t)varCount, fe->line, fe->col);
		} else {
			for (size_t ci = 0; ci < fe->collections.size(); ci++) {
				auto col = fe->collections[ci];
				compile(col);
				if (ci < fe->isRef.size() && fe->isRef[ci]) { // `for @v in d` is refused at run time when the collection is a dict
					emitIdentifier(OpCode::OP_GET_VAR, "__forref_check", fe->line, fe->col);
					emitByte(OpCode::OP_CALL, fe->line, fe->col);
					chunk->write((uint8_t)1, fe->line, fe->col);
				}
				emitByte(OpCode::OP_TO_STREAM, fe->line, fe->col);
				pushTemp();
			}
			popTemps((int)fe->collections.size());
		}
		for (int i = 0; i < streamCount; i++)
			addLocal("");
		emitConstant(Value::Int(0), fe->line, fe->col);
		addLocal("");
		int startAddr = (int)chunk->code.size();
		emitByte(OpCode::OP_FOR_ITER, fe->line, fe->col);
		int exitJump = (int)chunk->code.size();
		chunk->write(0xff, fe->line, fe->col);
		chunk->write(0xff, fe->line, fe->col);
		chunk->write((uint8_t)streamCount, fe->line, fe->col);
		uint8_t refMask = 0, constMask = 0; // bit i: loop variable i is a reference / const
		for (size_t i = 0; i < fe->loopVars.size(); i++) {
			if (i < fe->isRef.size() && fe->isRef[i] && !(dictRefValues && i == 1)) // the dict's values stream already holds references
				refMask |= (uint8_t)(1u << i);
			if (i < fe->isConst.size() && fe->isConst[i])
				constMask |= (uint8_t)(1u << i);
		}
		chunk->write(refMask, fe->line, fe->col);
		chunk->write(constMask, fe->line, fe->col);
		beginScope();
		int iterSlot = (int)locals.size() - 1;
		if (scopeDepth > 0) {
			for (size_t i = 0; i < fe->loopVars.size(); i++)
				addLocal(fe->loopVars[i]);
		} else {
			for (int i = (int)fe->loopVars.size() - 1; i >= 0; i--) {
				emitIdentifier(OpCode::OP_DEFINE_VAR, fe->loopVars[i],
					fe->line, fe->col);
				chunk->write(0, fe->line, fe->col);
			}
		}
		loopStack.push_back({startAddr,
			startAddr,
			{},
			{},
			true,
			(int)locals.size() - streamCount,
			iterSlot});
		beginScope();
		for (auto stmt : fe->body)
			compileStmt(stmt);
		endScope(fe->line, fe->col);
		for (int i = 0; i < streamCount; i++) {
			emitByte(OpCode::OP_POP, fe->line, fe->col);
		}
		for (int jump : loopStack.back().continueJumps)
			patchJump(jump);
		emitLoop(startAddr, fe->line, fe->col);
		patchJump(exitJump);
		// a break has already popped the loop variables and body locals: it lands here with the counter and streams left
		for (int b : loopStack.back().breakJumps)
			patchJump(b);
		scopeDepth--;
		while (!locals.empty() && locals.back().depth > scopeDepth)
			locals.pop_back();
		emitByte(OpCode::OP_POP, fe->line, fe->col);
		if (!locals.empty())
			locals.pop_back();
		for (int i = 0; i < streamCount; i++) {
			emitByte(OpCode::OP_POP, fe->line, fe->col);
			if (!locals.empty())
				locals.pop_back();
		}
		loopStack.pop_back();
		scopeDepth--;
		break;
	}
	case StmtType::BREAK: {
		if (loopStack.empty())
			throw ControlFlowError("break outside of loop", s->line, s->col);
		size_t target = loopStack.size() - 1;
		int gone = emitTryUnwind((int)target + 1, s->line, s->col);
		int localsToPop =
			(int)locals.size() - loopStack[target].startLocalCount - gone;
		if (programSpawns && localsToPop > 0)
			emitByte(OpCode::OP_BREAK, s->line, s->col); // the locals die by an early exit: task handles among them cancel their tasks
		for (int i = 0; i < localsToPop; i++)
			emitByte(OpCode::OP_POP, s->line, s->col);
		if (programSpawns && localsToPop > 0)
			emitByte(OpCode::OP_CONTINUE, s->line, s->col);
		loopStack[target].breakJumps.push_back(
			emitJump(OpCode::OP_JUMP, s->line, s->col));
		break;
	}
	case StmtType::CONTINUE: {
		// a switch is not a loop: `continue` inside one continues the loop around it
		size_t target = loopStack.size();
		while (target > 0 && loopStack[target - 1].isSwitch)
			target--;
		if (target == 0)
			throw ControlFlowError("continue outside of loop", s->line,
				s->col);
		target--;
		int gone = emitTryUnwind((int)target + 1, s->line, s->col);
		int localsToPop =
			(int)locals.size() - loopStack[target].startLocalCount - gone;
		if (programSpawns && localsToPop > 0)
			emitByte(OpCode::OP_BREAK, s->line, s->col);
		for (int i = 0; i < localsToPop; i++)
			emitByte(OpCode::OP_POP, s->line, s->col);
		if (programSpawns && localsToPop > 0)
			emitByte(OpCode::OP_CONTINUE, s->line, s->col);
		int stepAddr = loopStack[target].stepAddress;
		if (stepAddr == -1) {
			int jump = emitJump(OpCode::OP_JUMP, s->line, s->col);
			loopStack[target].continueJumps.push_back(jump);
		} else
			emitLoop(stepAddr, s->line, s->col);
		break;
	}
	case StmtType::SKIP: {
		auto sk = static_cast<SkipStmt *>(s);
		if (loopStack.empty())
			throw ControlFlowError("skip statement outside of loop", s->line,
				s->col);
		if (!loopStack.back().isForEach) {
			// D172: in a while / do-while / for loop a plain `skip` (or `skip 1`) is `continue`; a bigger count needs an iterator to move
			auto *n = sk->count && sk->count->type == ExprType::NUMBER ? static_cast<NumberExpr *>(sk->count) : nullptr;
			if (!n || n->isFloat || n->val != 1)
				throw ControlFlowError("skip with a count is only valid in for-each loops.", s->line, s->col)
					.help("in this loop a plain `skip` ends the round like `continue`");
			ContinueStmt cont;
			cont.line = s->line;
			cont.col = s->col;
			compileStmt(&cont);
			break;
		}
		if (sk->count && sk->count->type == ExprType::NUMBER && !static_cast<NumberExpr *>(sk->count)->isFloat && static_cast<NumberExpr *>(sk->count)->val == 0)
			throw ValueError("skip amount must not be 0", sk->count->line, sk->count->col);
		compile(sk->count);
		emitByte(OpCode::OP_SKIP_ITER, s->line, s->col);
		int slot = loopStack.back().iteratorSlot;
		chunk->write((uint8_t)slot, s->line, s->col);
		{ // ruling 8: the round ends like `continue`; OP_SKIP_ITER moved the counter by n - 1
			ContinueStmt cont;
			cont.line = s->line;
			cont.col = s->col;
			compileStmt(&cont);
		}
		break;
	}
	default:
		break;
	}
}

// leaving try statements early (break/continue/return): pop their handlers and run their finally blocks, innermost first
// Returns how many locals it popped (the break / continue code pops the rest).
// 2026-12-27 ruling: the locals of the try body die before the finally code runs, like on every other scope exit (a `return` keeps its value on the stack).
int ByteCodeCompiler::emitTryUnwind(int minLoopDepth, int line, int col, bool valueOnTop) {
	vector<TryCtx> saved = tryStack;
	vector<ShieldCtx> savedShields = shields;
	const size_t fullSize = locals.size();
	const size_t keep = valueOnTop ? 1 : 0; // the return value (a temp local) stays on top
	size_t live = fullSize; // locals still on the stack at run time
	auto leaveCleanup = [&](int tries) { // the finally blocks and `catch CancelledError` bodies that are left inside try statement number `tries`
		int outer = -1;
		while (!shields.empty() && shields.back().loopDepth >= minLoopDepth && shields.back().tries > tries) {
			outer = shields.back().slot;
			shields.pop_back();
		}
		if (outer >= 0)
			emitShieldEnd(outer, line);
	};
	auto dropLocals = [&](size_t entry) {
		if (live - keep <= entry)
			return;
		const size_t n = live - keep - entry;
		if (programSpawns)
			emitByte(OpCode::OP_BREAK, line, col); // the locals die by an early exit: task handles among them cancel their tasks
		if (valueOnTop) {
			for (size_t left = n; left > 0;) {
				size_t k = std::min(left, (size_t)255);
				emitByte(OpCode::OP_POP_UNDER, line, col);
				chunk->write((uint8_t)k, line, col);
				left -= k;
			}
		} else
			for (size_t k = 0; k < n; k++)
				emitByte(OpCode::OP_POP, line, col);
		if (programSpawns)
			emitByte(OpCode::OP_CONTINUE, line, col);
		live = entry + keep;
	};
	for (size_t i = saved.size(); i-- > 0 && saved[i].loopDepth >= minLoopDepth;) {
		TryCtx ctx = saved[i];
		const size_t entry = std::min((size_t)ctx.localsAtEntry, live - keep);
		leaveCleanup((int)i);
		if (programSpawns)
			dropLocals(entry); // while the catches of this try still take the error of a task of its body that failed
		for (int h = 0; h < ctx.handlers; h++)
			emitByte(OpCode::OP_TRY_EXIT, line, col);
		if (!ctx.finallyBody)
			continue;
		tryStack.resize(i); // the finally block is outside its own try statement
		dropLocals(entry); // it sees what the try statement saw: the locals of the try body are gone
		vector<Local> allLocals = locals;
		if (live < locals.size()) { // the compiler's list follows the stack: [locals before the try, the temp]
			Local temp = locals.back();
			locals.resize(entry);
			if (keep)
				locals.push_back(temp);
		}
		vector<LoopContext> deeper(loopStack.begin() + ctx.loopDepth, loopStack.end());
		loopStack.resize(ctx.loopDepth); // a break inside it means the loop around the try statement
		beginScope();
		const bool begun = shieldBegin(line);
		for (auto st : *ctx.finallyBody)
			compileStmt(st);
		if (begun)
			shieldEnd(line, true);
		endScope(line, col);
		loopStack.insert(loopStack.end(), deeper.begin(), deeper.end());
		locals = allLocals;
	}
	leaveCleanup(-1);
	tryStack = std::move(saved);
	shields = std::move(savedShields);
	return valueOnTop ? 0 : (int)(fullSize - live);
}

// Cleanup of a cancelled task may wait (src/conc.cpp). In a program that spawns a finally block or a `catch CancelledError` body starts with OP_SHIELD_BEGIN, which fills a hidden
// local, and OP_SHIELD_END stands behind it and in front of every jump out of it. Without `spawn` it only ends with `__shield_end()`: its functions may still run in a task (Task.map).
bool ByteCodeCompiler::shieldBegin(int ln) {
	if (!programSpawns)
		return false;
	emitByte(OpCode::OP_SHIELD_BEGIN, ln, 0);
	addLocal("");
	shields.push_back({(int)locals.size() - 1, (int)tryStack.size(), (int)loopStack.size()});
	return true;
}
void ByteCodeCompiler::emitShieldEnd(int slot, int ln) {
	emitByte(OpCode::OP_SHIELD_END, ln, 0);
	chunk->write((uint8_t)slot, ln, 0);
}
void ByteCodeCompiler::shieldEnd(int ln, bool begun) {
	if (begun) {
		emitShieldEnd(shields.back().slot, ln);
		shields.pop_back();
		return;
	}
	vector<CopyMode> modes;
	auto *call = new CallExpr("__shield_end", {}, modes);
	call->line = ln;
	auto *st = new ExprStmt(call);
	st->line = ln;
	compileStmt(st);
}

// try: body  [catch ... do: ...]  [else do: ...]  [finally do: ...]
//   * with a finally block an outer handler guards body, catches and else; the finally code is emitted for the normal exit and,
//     after the handler, once more for an error on its way out (then the error is thrown again)
//   * break/continue/return compile the finally code inline (emitTryUnwind), so it runs exactly once on every path
void ByteCodeCompiler::compileTry(TryStmt *t) {
	const bool hasFinally = !t->finallyBlock.empty(), hasCatch = !t->catches.empty();
	const int ln = t->line;
	auto enter = [&]() {
		emitByte(OpCode::OP_TRY_ENTER, ln, 0);
		int at = (int)chunk->code.size();
		for (int i = 0; i < 4; i++)
			chunk->write(0xff, ln, 0);
		return at;
	};
	auto handlerHere = [&](int at) { // the handler starts at the current address; operand 2 (finally address) stays unused
		int off = (int)chunk->code.size() - at;
		if (off > 65535)
			throw RangeError("try block too large", ln, 0);
		chunk->code[at] = (uint8_t)((off >> 8) & 0xff);
		chunk->code[at + 1] = (uint8_t)(off & 0xff);
		chunk->code[at + 2] = 0;
		chunk->code[at + 3] = 0;
	};
	TryCtx ctx{hasFinally ? &t->finallyBlock : nullptr, 0, (int)loopStack.size(), (int)locals.size()};
	int outerAt = -1, innerAt = -1;
	if (hasFinally) {
		outerAt = enter();
		ctx.handlers++;
	}
	if (hasCatch) {
		innerAt = enter();
		ctx.handlers++;
	}
	tryStack.push_back(ctx);
	// own scope: a throw before a `let` is pushed must not leave the compiler's locals ahead of the stack
	beginScope();
	for (auto st : t->tryBlock)
		compileStmt(st);
	endScope(ln, 0);
	if (hasCatch) {
		emitByte(OpCode::OP_TRY_EXIT, ln, 0);
		tryStack.back().handlers--;
	}
	if (!t->elseBlock.empty()) { // runs when the body finished without an error; its errors are not caught by this try's catches
		beginScope();
		for (auto st : t->elseBlock)
			compileStmt(st);
		endScope(ln, 0);
	}
	vector<int> done;
	if (hasCatch) {
		done.push_back(emitJump(OpCode::OP_JUMP, ln, 0));
		handlerHere(innerAt);
		for (auto &catchBlock : t->catches) {
			vector<int> typeIdx;
			typeIdx.reserve(catchBlock.types.size());
			for (const auto &typeName : catchBlock.types)
				typeIdx.push_back(chunk->addConstant(Value::String(typeName)));
			auto oneHighByte = [&] { return std::all_of(typeIdx.begin(), typeIdx.end(), [&](int x) { return x >> 8 == typeIdx[0] >> 8; }); };
			while (!oneHighByte()) // past 255 constants one OP_WIDE prefix serves all the names of the clause: add them again side by side
				for (size_t i = 0; i < typeIdx.size(); i++) {
					typeIdx[i] = (int)chunk->constants.size();
					chunk->constants.push_back(Value::String(catchBlock.types[i]));
				}
			emitWidePrefix(typeIdx[0], ln, 0);
			emitByte(OpCode::OP_CATCH, ln, 0);
			chunk->write((uint8_t)typeIdx.size(), ln, 0);
			for (int x : typeIdx)
				chunk->write((uint8_t)(x & 0xff), ln, 0);
			int nextCatchJump = emitJump(OpCode::OP_JUMP_IF_FALSE, ln, 0);
			emitByte(OpCode::OP_POP, ln, 0);
			beginScope();
			if (catchBlock.binding.empty())
				emitByte(OpCode::OP_POP, ln, 0);
			else
				addLocal(catchBlock.binding); // the caught error already sits in this slot
			const bool cancels = std::any_of(catchBlock.types.begin(), catchBlock.types.end(), [](const string &n) { return n == "CancelledError" || n == "DeadlineError"; });
			const bool begun = cancels && shieldBegin(ln);
			for (auto st : catchBlock.body)
				compileStmt(st);
			if (cancels)
				shieldEnd(ln, begun); // the handler of a cancellation is done: cancellation is on again (src/conc.cpp)
			endScope(ln, 0);
			done.push_back(emitJump(OpCode::OP_JUMP, ln, 0));
			patchJump(nextCatchJump);
			emitByte(OpCode::OP_POP, ln, 0);
		}
		emitByte(OpCode::OP_RETHROW, ln, 0); // no catch matched
	}
	for (int j : done)
		patchJump(j);
	tryStack.pop_back();
	if (!hasFinally)
		return;
	auto finallyCode = [&]() {
		beginScope();
		const bool begun = shieldBegin(ln); // cleanup of a cancelled task is shielded
		for (auto st : t->finallyBlock)
			compileStmt(st);
		shieldEnd(ln, begun);
		endScope(ln, 0);
	};
	emitByte(OpCode::OP_TRY_EXIT, ln, 0);
	finallyCode();
	int endJump = emitJump(OpCode::OP_JUMP, ln, 0);
	handlerHere(outerAt); // an error is leaving the statement: it sits on the stack while the finally code runs
	addLocal("");
	int errSlot = (int)locals.size() - 1;
	finallyCode();
	emitByte(OpCode::OP_GET_LOCAL, ln, 0);
	chunk->write((uint8_t)errSlot, ln, 0);
	emitByte(OpCode::OP_RETHROW, ln, 0);
	locals.pop_back();
	patchJump(endJump);
}

// builds the argument list of a call that has `*xs` / `**d` arguments (left on the stack as one temp)
void ByteCodeCompiler::compileSpreadArgs(const vector<Expr *> &args, int line, int col) {
	emitByte(OpCode::OP_BUILD_LIST, line, col);
	chunk->write(0, line, col);
	pushTemp();
	for (auto *a : args) {
		auto sp = a->type == ExprType::SPREAD ? static_cast<SpreadExpr *>(a) : nullptr;
		compile(sp ? sp->expr : a);
		emitByte(OpCode::OP_SPREAD_ARG, line, col);
		chunk->write(sp ? (sp->isDict ? 2 : 1) : 0, line, col);
	}
}

// `x += 1` / `x++` on a local. The VM's INC_LOCAL does numbers in place and then skips the SET_LOCAL_POP that follows;
// any other value (an object with __plus_eq__, a string, ...) takes the general `x + 1` path and SET_LOCAL_POP stores the result
void ByteCodeCompiler::emitIncLocal(int slot, int line, int col) {
	emitByte(OpCode::OP_INC_LOCAL, line, col);
	chunk->write((uint8_t)slot, line, col);
	emitByte(OpCode::OP_SET_LOCAL_POP, line, col);
	chunk->write((uint8_t)slot, line, col);
}

// `a &= v`, `a |= v`, `a ^= v`: the logical operators (`&=` / `|=` short-circuit like `a & v` / `a | v`: sets give intersection / union, any other value `and` / `or`)
void ByteCodeCompiler::compileCompoundLogical(TokenType op, Expr *value, int line, int col) {
	if (op == TokenType::AND_EQ || op == TokenType::OR_EQ) { // `a &= v` / `a |= v`: the same as `a & v` / `a | v` (intersection / union for sets)
		const bool isOr = op == TokenType::OR_EQ;
		int endJump = emitJump(isOr ? OpCode::OP_JUMP_SET_OR : OpCode::OP_JUMP_SET_AND, line, col);
		pushTemp();
		compile(value);
		popTemps(1);
		emitByte(isOr ? OpCode::OP_SET_OR : OpCode::OP_SET_AND, line, col);
		patchJump(endJump);
	} else {
		pushTemp();
		compile(value);
		popTemps(1);
		emitByte(OpCode::OP_SET_XOR, line, col);
	}
}

// remember every plain name that is assigned to anywhere in the statements (functions and class methods included)
void ByteCodeCompiler::scanAssignments(const vector<Stmt *> &stmts) {
	for (Stmt *s : stmts) {
		if (!s)
			continue;
		switch (s->type) {
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(s);
			if (a->target && a->target->type == ExprType::VAR)
				noFold.insert(static_cast<VarExpr *>(a->target)->name);
			break;
		}
		case StmtType::MULTI_ASSIGN:
			for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets)
				if (t && t->type == ExprType::VAR)
					noFold.insert(static_cast<VarExpr *>(t)->name);
			break;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(s);
			scanAssignments(i->body);
			for (auto &e : i->elifs)
				scanAssignments(e.second);
			scanAssignments(i->elseBody);
			break;
		}
		case StmtType::WHILE:
			scanAssignments(static_cast<WhileStmt *>(s)->body);
			break;
		case StmtType::DO_WHILE:
			scanAssignments(static_cast<DoWhileStmt *>(s)->body);
			break;
		case StmtType::FOR: {
			auto f = static_cast<ForStmt *>(s);
			scanAssignments(f->inits);
			scanAssignments(f->steps);
			scanAssignments(f->body);
			break;
		}
		case StmtType::FOR_EACH:
			scanAssignments(static_cast<ForEachStmt *>(s)->body);
			break;
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(s);
			for (auto &c : sw->cases)
				scanAssignments(c.body);
			scanAssignments(sw->defaultBody);
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(s);
			scanAssignments(t->tryBlock);
			for (auto &c : t->catches)
				scanAssignments(c.body);
			scanAssignments(t->elseBlock);
			scanAssignments(t->finallyBlock);
			break;
		}
		case StmtType::FUNC:
			scanAssignments(static_cast<FuncStmt *>(s)->body);
			break;
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(s);
			scanAssignments(c->publicBody);
			scanAssignments(c->privateBody);
			scanAssignments(c->protectedBody);
			break;
		}
		default:
			break;
		}
	}
}

// `let b: int(5)` / `let l: list(1, 2, 3)`: push the default a type spec carries (a union takes the first alternative that has one)
bool ByteCodeCompiler::compileSpecDefault(const TypeSpec *spec, int line, int col) {
	const TypeSpec *first = spec->alts.empty() ? spec : nullptr;
	for (auto &alt : spec->alts)
		if (!first && !alt->defaults.empty())
			first = alt.get();
	if (!first || first->defaults.empty())
		return false;
	OpCode build;
	switch (first->base) {
	case ValueType::LIST:
		build = OpCode::OP_BUILD_LIST;
		break;
	case ValueType::SET:
		build = OpCode::OP_BUILD_SET;
		break;
	case ValueType::TUPLE:
		build = OpCode::OP_BUILD_TUPLE;
		break;
	case ValueType::VECTOR:
		build = OpCode::OP_BUILD_VECTOR;
		break;
	case ValueType::DICT:
		return false;
	default: // a scalar type: its one default value
		compile(first->defaults[0]);
		return true;
	}
	if (first->defaults.size() > 255)
		throw RangeError("Too many default values", line, col);
	for (Expr *d : first->defaults) {
		compile(d);
		pushTemp();
	}
	popTemps((int)first->defaults.size());
	emitByte(build, line, col);
	chunk->write((uint8_t)first->defaults.size(), line, col);
	return true;
}

// a reference, an object of the throw-away VM, or an unordered container (a dict or set rebuilt from a constant iterates in another
// order than the one the program builds) anywhere inside a value: a folded call must not give that out
static bool holdsReference(const Value &v, int depth = 0) {
	if (depth > 40)
		return true; // too deep or cyclic: do not trust it
	switch (v.type) {
	case ValueType::REFERENCE:
		return true;
	case ValueType::LIST:
		for (const Value &e : static_cast<ListObject *>(v.ref.get())->elements)
			if (holdsReference(e, depth + 1))
				return true;
		return false;
	case ValueType::TUPLE:
		for (const Value &e : static_cast<TupleObject *>(v.ref.get())->elements)
			if (holdsReference(e, depth + 1))
				return true;
		return false;
	case ValueType::VECTOR:
		for (const Value &e : static_cast<VectorObject *>(v.ref.get())->elements)
			if (holdsReference(e, depth + 1))
				return true;
		return false;
	case ValueType::SET:
	case ValueType::DICT:
		return true;
	case ValueType::INSTANCE:
	case ValueType::FUNCTION:
	case ValueType::CLASS:
		return true; // an object of the throw-away VM
	default:
		return false;
	}
}

static void collectNestedFuncs(const vector<Stmt *> &stmts, vector<string> &out);
static void collectNestedFuncs(Stmt *s, vector<string> &out) {
	if (!s)
		return;
	switch (s->type) {
	case StmtType::FUNC:
		out.push_back(static_cast<FuncStmt *>(s)->name);
		break;
	case StmtType::IF: {
		auto i = static_cast<IfStmt *>(s);
		collectNestedFuncs(i->body, out);
		collectNestedFuncs(i->elseBody, out);
		for (auto &e : i->elifs)
			collectNestedFuncs(e.second, out);
		break;
	}
	case StmtType::WHILE: collectNestedFuncs(static_cast<WhileStmt *>(s)->body, out); break;
	case StmtType::DO_WHILE: collectNestedFuncs(static_cast<DoWhileStmt *>(s)->body, out); break;
	case StmtType::FOR: collectNestedFuncs(static_cast<ForStmt *>(s)->body, out); break;
	case StmtType::FOR_EACH: collectNestedFuncs(static_cast<ForEachStmt *>(s)->body, out); break;
	case StmtType::SWITCH: {
		auto sw = static_cast<SwitchStmt *>(s);
		collectNestedFuncs(sw->defaultBody, out);
		for (auto &c : sw->cases)
			collectNestedFuncs(c.body, out);
		break;
	}
	case StmtType::TRY: {
		auto t = static_cast<TryStmt *>(s);
		collectNestedFuncs(t->tryBlock, out);
		collectNestedFuncs(t->elseBlock, out);
		collectNestedFuncs(t->finallyBlock, out);
		for (auto &c : t->catches)
			collectNestedFuncs(c.body, out);
		break;
	}
	default:
		break;
	}
}
static void collectNestedFuncs(const vector<Stmt *> &stmts, vector<string> &out) {
	for (Stmt *s : stmts)
		collectNestedFuncs(s, out);
}

// a function or class defined somewhere in these statements (inside blocks, not inside a nested function)
static bool definesNested(const vector<Stmt *> &stmts) {
	for (Stmt *s : stmts) {
		if (!s)
			continue;
		switch (s->type) {
		case StmtType::FUNC:
		case StmtType::CLASS:
			return true;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(s);
			if (definesNested(i->body) || definesNested(i->elseBody))
				return true;
			for (auto &e : i->elifs)
				if (definesNested(e.second))
					return true;
			break;
		}
		case StmtType::WHILE:
			if (definesNested(static_cast<WhileStmt *>(s)->body))
				return true;
			break;
		case StmtType::DO_WHILE:
			if (definesNested(static_cast<DoWhileStmt *>(s)->body))
				return true;
			break;
		case StmtType::FOR:
			if (definesNested(static_cast<ForStmt *>(s)->body))
				return true;
			break;
		case StmtType::FOR_EACH:
			if (definesNested(static_cast<ForEachStmt *>(s)->body))
				return true;
			break;
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(s);
			if (definesNested(sw->defaultBody))
				return true;
			for (auto &c : sw->cases)
				if (definesNested(c.body))
					return true;
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(s);
			if (definesNested(t->tryBlock) || definesNested(t->elseBlock) || definesNested(t->finallyBlock))
				return true;
			for (auto &c : t->catches)
				if (definesNested(c.body))
					return true;
			break;
		}
		default:
			break;
		}
	}
	return false;
}

// YMM_NO_FOLD=1 turns off all compile-time evaluation (constants, compile-time loops, compile-time calls, enum case keys):
// a program must print the same with it on and off (scripts/fold_check.py)
static bool foldingOff() {
	static const bool off = [] { const char *e = std::getenv("YMM_NO_FOLD"); return e && *e && std::string(e) != "0"; }();
	return off;
}

// a compile-time `while true` without a break of its own would only stop at the tick limit (50 million turns, about 9 seconds)
void ByteCodeCompiler::giveUpOnEndlessLoop(Expr *cond) {
	if (isCTLE && loopStack.size() == 1 && loopStack.back().breakJumps.empty() && cond && cond->type == ExprType::BOOL && static_cast<BoolExpr *>(cond)->value)
		throw CTLEAbort();
}

bool ByteCodeCompiler::tryEvaluateCompileTimeLoop(Stmt *s) {
	if (foldingOff())
		return false;
	try {
		Chunk tempChunk;
		ByteCodeCompiler tempComp(&tempChunk);
		tempComp.isCTLE = true;
		tempComp.isCompileOnly = this->isCompileOnly;
		tempComp.interp = this->interp;
		tempComp.locals = this->locals; // pass current locals state
		tempComp.knownGlobals = this->knownGlobals;
		tempComp.unbuilt = this->unbuilt;
		tempComp.scopeDepth = this->scopeDepth; // the copied locals carry their depths: a sandbox at depth 0 would pop them all at the loop's endScope
		tempComp.inFunction = this->inFunction;
		tempComp.knownEnums = this->knownEnums;
		tempComp.noFold = this->noFold;
		tempComp.globalSpecs = this->globalSpecs;
		tempComp.nestedAlias = this->nestedAlias;

		// 1. Prepend stack allocation (OP_NONE x locals.size)
		for (size_t i = 0; i < this->locals.size(); i++) {
			tempChunk.write(OpCode::OP_NONE, 0, 0);
		}

		// 2. Initialize the local variables
		for (size_t i = 0; i < this->locals.size(); i++) {
			if (this->locals[i].hasKnownValue) {
				int constIdx = tempChunk.addConstant(this->locals[i].knownValue);
				tempChunk.write(OpCode::OP_CONSTANT, 0, 0);
				tempChunk.write((uint8_t)constIdx, 0, 0);
			} else {
				tempChunk.write(OpCode::OP_NOTYPE, 0, 0);
			}
			tempChunk.write(OpCode::OP_SET_LOCAL, 0, 0);
			tempChunk.write((uint8_t)i, 0, 0);
			tempChunk.write(OpCode::OP_POP, 0, 0);
		}

		// 3. Compile the loop body (and inject OP_CTLE_TICK at the start of loop)
		tempComp.compileStmt(s);

		// 4. Prepend the extractor (returns a List containing all modified locals)
		for (size_t i = 0; i < this->locals.size(); i++) {
			tempChunk.write(OpCode::OP_GET_LOCAL, 0, 0);
			tempChunk.write((uint8_t)i, 0, 0);
		}
		tempChunk.write(OpCode::OP_BUILD_LIST, 0, 0);
		tempChunk.write((uint8_t)this->locals.size(), 0, 0);
		tempChunk.write(OpCode::OP_RETURN, 0, 0);

		// 5. Run sandbox
		VM tempVM;
		tempVM.isCTLE = true;
		try {
			tempVM.run(tempChunk);
			if (tempVM.stack.empty()) {
				return false;
			}
			Value res = tempVM.stack.back();
			if (res.type != ValueType::LIST) {
				return false;
			}

			auto *resList = static_cast<ListObject *>(res.ref.get());
			if (!resList) {
				return false;
			}

			// The loop finished. Only locals of known value exist outside it (any other one aborted the run), and the loop
			// has no effect but on them: it may only have left them as they were. A write to a `let const` (the sandbox does
			// not know the flag) means the real run raises ConstError at that point: do not fold, let it.
			if (resList->elements.size() != this->locals.size())
				return false;
			for (size_t i = 0; i < resList->elements.size(); i++) {
				const Local &l = this->locals[i];
				if (!l.hasKnownValue || resList->elements[i].type != l.knownValue.type || !resList->elements[i].strictEquals(l.knownValue))
					return false;
			}
			if (getenv("YMM_FOLD_TRACE")) fprintf(stderr, "CTLE loop folded at %d:%d\n", s->line, s->col);
			return true; // We successfully evaluated and erased the loop!
		} catch (CTLEAbort &) {
			if (getenv("YMM_FOLD_TRACE")) fprintf(stderr, "CTLE abort at %d:%d\n", s->line, s->col);
			return false;
		} catch (const std::exception &e) {
			if (getenv("YMM_FOLD_TRACE")) fprintf(stderr, "CTLE exc %s at %d:%d\n", e.what(), s->line, s->col);
			return false;
		}
	} catch (CTLEAbort &) {
		// Unknown variables or restricted ops
		return false;
	}
}

bool ByteCodeCompiler::tryExtractConstant(Expr *e, Value &outVal) {
	if (foldingOff())
		return false;
	auto foldBinary = [](TokenType op, const Value &l, const Value &r) {
		if (l.type == ValueType::FIXED || r.type == ValueType::FIXED)
			throw std::runtime_error("Not a constant"); // see unary minus below
		return EvaluateConstBinary(op, l, r);
	};
	try {
		std::function<Value(Expr *)> extract = [&](Expr *expr) -> Value {
			if (expr->type == ExprType::NUMBER) {
				return numberLiteralValue(static_cast<NumberExpr *>(expr));
			}
			if (expr->type == ExprType::STRING)
				return Value::String(static_cast<StringExpr *>(expr)->val);
			if (expr->type == ExprType::BOOL)
				return Value::Bool(static_cast<BoolExpr *>(expr)->value);
			if (expr->type == ExprType::VECTOR) {
				auto ve = static_cast<VectorExpr *>(expr);
				std::vector<Value> elems;
				elems.reserve(ve->elements.size());
				for (auto *el : ve->elements)
					elems.push_back(extract(el));
				return Value::Vector(elems);
			}
			if (expr->type == ExprType::TUPLE) {
				auto te = static_cast<TupleExpr *>(expr);
				std::vector<Value> elems;
				elems.reserve(te->elements.size());
				for (auto *el : te->elements)
					elems.push_back(extract(el));
				return Value::Tuple(elems);
			}
			if (expr->type == ExprType::LIST) {
				auto le = static_cast<ListExpr *>(expr);
				std::vector<Value> elems;
				elems.reserve(le->elements.size());
				for (auto *el : le->elements)
					elems.push_back(extract(el));
				return Value::List(elems);
			}
			if (expr->type == ExprType::BINARY) {
				auto bin = static_cast<BinExpr *>(expr);
				if (!bin->left) { // unary `not x` / `!!x`: the operand is the right side
					Value v = extract(bin->right);
					if (bin->op == TokenType::NOT)
						return Value::Bool(!v.isTruthy());
					if (bin->op == TokenType::BITWISE_NOT && v.type == ValueType::INT)
						return Value::Int(~v.iVal);
					throw std::runtime_error("Not a constant");
				}
				switch (bin->op) { // only operators EvaluateConstBinary evaluates exactly as the VM does
				case TokenType::AND: {
					Value l = extract(bin->left);
					if (bin->bar && l.type == ValueType::SET)
						throw std::runtime_error("Not a constant");
					return l.isTruthy() ? extract(bin->right) : l; // `and` / `or` yield one of their operands
				}
				case TokenType::OR: {
					Value l = extract(bin->left);
					if (bin->bar && l.type == ValueType::SET)
						throw std::runtime_error("Not a constant");
					return l.isTruthy() ? l : extract(bin->right);
				}
				case TokenType::MINUS:
					if (bin->unary) { // `-x` is IEEE negation: -(0.0) is -0.0, as OP_NEGATE computes it
						Value v = extract(bin->right);
						if (v.type == ValueType::FIXED)
							throw std::runtime_error("Not a constant"); // fixed-width values are never folded: OverflowError and the mixed-type warning belong to run time
						if (v.type == ValueType::FLOAT)
							return Value::Float(-v.fVal);
					}
					return foldBinary(bin->op, extract(bin->left), extract(bin->right));
				case TokenType::PLUS:
				case TokenType::STAR:
				case TokenType::SLASH:
				case TokenType::FLOOR_DIV:
				case TokenType::MOD:
				case TokenType::POW:
				case TokenType::BITWISE_AND:
				case TokenType::BITWISE_OR:
				case TokenType::BITWISE_XOR:
				case TokenType::BITWISE_SHL:
				case TokenType::BITWISE_SHR:
				case TokenType::LT:
				case TokenType::LTE:
				case TokenType::GT:
				case TokenType::GTE:
				case TokenType::EQ:
				case TokenType::NEQ:
				case TokenType::STRICT_EQ:
				case TokenType::STRICT_NEQ:
					return foldBinary(bin->op, extract(bin->left), extract(bin->right));
				default:
					throw std::runtime_error("Not a constant");
				}
			}
			if (expr->type == ExprType::VAR) {
				auto v = static_cast<VarExpr *>(expr);
				int arg = resolveLocal(v->name);
				if (arg != -1 && locals[arg].hasKnownValue) {
					return locals[arg].knownValue; // INJECT THE VALUE!
				} else if (arg != -1) {
					throw std::runtime_error("Not a constant"); // a parameter or variable of this name hides the global const
				} else if (const Value *kg = knownGlobal(v->name); kg && kg->type != ValueType::NOTYPE)
					return *kg; // a NoType entry is only a placeholder for a not-yet-built function/class
			}
			if (expr->type == ExprType::CALL) {
				auto c = static_cast<CallExpr *>(expr);
				const Value *callee = knownGlobal(c->name);
				if (callee && callee->type == ValueType::FUNCTION && resolveLocal(c->name) == -1 && !c->callee && !nestedAlias.count(c->name)) {
					std::vector<Value> argVals;
					argVals.reserve(c->args.size());
					for (auto arg : c->args) {
						argVals.push_back(extract(arg));
					}

					Chunk tempChunk;
					int funcIdx = tempChunk.addConstant(*callee);
					tempChunk.write(OpCode::OP_CONSTANT, c->line, c->col);
					tempChunk.write((uint8_t)funcIdx, c->line, c->col);

					for (const auto &v : argVals) {
						int argIdx = tempChunk.addConstant(v);
						tempChunk.write(OpCode::OP_CONSTANT, c->line, c->col);
						tempChunk.write((uint8_t)argIdx, c->line, c->col);
					}

					tempChunk.write(OpCode::OP_CALL, c->line, c->col);
					tempChunk.write((uint8_t)argVals.size(), c->line, c->col);
					tempChunk.write(OpCode::OP_RETURN, c->line, c->col);

					VM tempVM;
					tempVM.isCTLE = true;
					tempVM.globals = std::make_shared<Env>();
					if (!knownGlobals->env) {
						knownGlobals->env = std::make_shared<Env>();
						for (auto &pair : knownGlobals->vars)
							knownGlobals->env->set(pair.first, pair.second, false, true);
					}
					tempVM.globals->parent = knownGlobals->env; // all of it is const: nothing the call does can change it
					for (auto &name : unbuilt)
						tempVM.globals->set(name, Value::NoType(), false, true);
					tempVM.run(tempChunk);
					if (!tempVM.stack.empty()) {
						// a typed function that ends without a value returns its type's default in the real run (`-> list()` gives [])
						// and the throw-away VM gives None: that call is left to the real run
						auto *fo = static_cast<FunctionObject *>(callee->ref.get());
						if (fo && (fo->returnSpec || fo->returnType != ValueType::NOTYPE) &&
							 (tempVM.stack.back().type == ValueType::NONE || tempVM.stack.back().type == ValueType::NOTYPE))
							throw std::runtime_error("Not a constant");
						if (holdsReference(tempVM.stack.back()))
							throw std::runtime_error("Not a constant");
						return tempVM.stack.back();
					}
				}
			}
			throw std::runtime_error("Not a constant");
		};
		outVal = extract(e);
		return true;
	} catch (...) {
		return false;
	}
}

// An enum class just compiled at the top level: remember the values of its public int members (see EnumInfo).
void ByteCodeCompiler::noteEnum(ClassStmt *c) {
	EnumInfo info;
	bool isEnum = false, ok = true;
	for (const auto &p : c->parents) {
		auto it = knownEnums ? knownEnums->find(p) : std::map<string, EnumInfo>::iterator();
		const bool known = knownEnums && it != knownEnums->end();
		if (p == "Enum" || known) {
			isEnum = true;
			if (c->parents.size() == 1 && known && it->second.foldable)
				info = it->second; // the parent's members, and where its numbering stopped
			else if (c->parents.size() != 1 || known)
				ok = false;
		}
	}
	if (!isEnum)
		return;
	std::set<string> names, methods;
	struct Sect {
		const vector<Stmt *> *body;
		AccessLevel acc;
	} sects[] = {{&c->publicBody, AccessLevel::PUBLIC}, {&c->privateBody, AccessLevel::PRIVATE}, {&c->protectedBody, AccessLevel::PROTECTED}};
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
				string n = let->name;
				if (n.rfind("self.", 0) == 0)
					continue; // an instance field, not a member
				if (n.rfind("obj.", 0) == 0)
					n = n.substr(4);
				if (!names.insert(n).second) {
					ok = false; // declared twice: the VM refuses it
					break;
				}
				AccessLevel acc = let->accessExplicit ? let->access : sec.acc;
				long long v = 0;
				bool isInt = false;
				if (!let->value) { // no value: the last int member + 1, from 0
					v = info.hasLast ? wrapAdd(info.last, 1) : 0;
					isInt = true;
				} else {
					Value cv;
					if (!tryExtractConstant(let->value, cv)) {
						ok = false;
						break;
					}
					if (cv.type == ValueType::INT) {
						v = cv.iVal;
						isInt = true;
					}
				}
				if (isInt) {
					info.last = v;
					info.hasLast = true;
					if (acc == AccessLevel::PUBLIC)
						info.members[n] = v;
					else
						info.members.erase(n);
				} else
					info.members.erase(n); // a string / float member: the table has no key for it
			}
		}
	for (const auto &m : methods)
		if (names.count(m))
			ok = false;
	info.foldable = ok;
	knownEnums = knownEnums ? std::make_shared<std::map<string, EnumInfo>>(*knownEnums) : std::make_shared<std::map<string, EnumInfo>>();
	(*knownEnums)[c->name] = info;
}

// the int a `case` value is, when the compiler is certain: an int literal, a folded constant (a `let const` global whose value
// is known, a constant expression), or `Enum.MEMBER` of an enum class defined earlier in this file. A local, parameter or
// import of the same name hides the class and then the compiler is not certain.
bool ByteCodeCompiler::switchKey(Expr *e, long long &out) {
	if (auto g = dynamic_cast<GetExpr *>(e)) {
		auto v = dynamic_cast<VarExpr *>(g->object);
		if (!v || resolveLocal(v->name) != -1)
			return false;
		if (!knownEnums || foldingOff())
			return false;
		auto en = knownEnums->find(v->name);
		if (en == knownEnums->end() || !en->second.foldable)
			return false;
		auto m = en->second.members.find(g->name);
		if (m == en->second.members.end())
			return false;
		out = m->second;
		return true;
	}
	Value cv;
	if (!tryExtractConstant(e, cv) || cv.type != ValueType::INT)
		return false;
	out = cv.iVal;
	return true;
}

Value ByteCodeCompiler::numberLiteralValue(NumberExpr *n) {
		if (n->fw) { // `255u8`: the parser already checked the range
			if (fwIsFloat(n->fw))
				return Value::FixedFloat(n->fw, n->val);
			y_i128 v = 0; // raw holds the checked digits (a double would lose bits past 2**53)
			for (size_t i = n->raw[0] == '-'; i < n->raw.size(); i++)
				v = v * 10 + (n->raw[i] - '0');
			return fixedFromInt128(n->fw, n->raw[0] == '-' ? -v : v);
		}
		if (n->isFloat)
			return Value::Float(n->val);
		if (n->raw.empty())
			return Value::Int((long long)n->val);
		try { // a literal that fits 64 bits is a plain int; only one that does not fit (stoll throws) is a BigInt

			return Value::Int(std::stoll(n->raw));
		} catch (...) {
			return Value::BigInt(n->raw);
		}
	}

ValueType ByteCodeCompiler::tryExtractType(Expr *e) {
		if (!e)
			return ValueType::NOTYPE;
		if (e->type == ExprType::NUMBER) // literals above 2^53 are BigInt constants
			return static_cast<NumberExpr *>(e)->isFloat ? ValueType::FLOAT : numberLiteralValue(static_cast<NumberExpr *>(e)).type;
		if (e->type == ExprType::STRING)
			return ValueType::STRING;
		if (e->type == ExprType::BOOL)
			return ValueType::BOOL;
		if (e->type == ExprType::VAR) {
			auto v = static_cast<VarExpr *>(e);
			int arg = resolveLocal(v->name);
			if (arg != -1) // a parameter or local of this name hides a global constant of the same name
				return locals[arg].hasKnownType ? locals[arg].knownType : ValueType::NOTYPE;
			if (const Value *kg = knownGlobal(v->name))
				return kg->type;
		}
		return ValueType::NOTYPE;
	}

ByteCodeCompiler::ByteCodeCompiler(Chunk *c) : chunk(c) {}

int ByteCodeCompiler::resolveLocal(string name) {
		if (name == "self")
			usedSelf = true;
		for (int i = (int)locals.size() - 1; i >= 0; i--)
			if (locals[i].name == name)
				return i;
		return -1;
	}

void ByteCodeCompiler::addLocal(string name) {
	if (locals.size() >= 256) { // a local slot is one byte (temporaries take slots too): refuse instead of wrapping onto another variable
		int ln = chunk->lines.empty() ? 0 : chunk->lines.back(), cl = chunk->columns.empty() ? 0 : chunk->columns.back();
		throw RangeError("Too many local variables in one function (limit 256 at the same time, temporaries count too; '" + name + "' is the first one over it)", ln, cl);
	}
	locals.push_back({name, scopeDepth});
}

void ByteCodeCompiler::beginScope() { scopeDepth++; }

void ByteCodeCompiler::endScope(int line, int col) {
		scopeDepth--;
		while (!locals.empty() && locals.back().depth > scopeDepth) {
			const bool last = locals.size() == 1 || locals[locals.size() - 2].depth <= scopeDepth;
			emitByte(programSpawns && last ? OpCode::OP_POP_CHECK : OpCode::OP_POP, line, col);
			locals.pop_back();
		}
	}

bool ByteCodeCompiler::markTaskResult(Expr *e) { // compiles `e` as `__task_result(e)`: cancelled, this task has no result to give, so its join() raises (ruling of 2 Jan 2027)
	if (e == markedTask || !e->startsTask) return false;
	markedTask = e;
	vector<CopyMode> modes(1, CopyMode::SHALLOW);
	auto *call = new CallExpr("__task_result", {e}, modes);
	call->line = e->line;
	call->col = e->col;
	compile(call);
	return true;
}

void ByteCodeCompiler::compile(Expr *e) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::GET: {
			auto g = static_cast<GetExpr *>(e);
			compile(g->object);
			emitIdentifier(OpCode::OP_GET_PROPERTY, g->name, g->line, g->col);
			break;
		}
		case ExprType::COMPREHENSION: {
			auto comp = static_cast<CompExpr *>(e);
			beginScope();
			bool isDict = (comp->typeToken == TokenType::LBRACE &&
								comp->valueExpr != nullptr);
			bool isSet = (comp->typeToken == TokenType::LBRACE && !isDict);
			bool isTuple = (comp->typeToken == TokenType::LPAREN);
			bool isVector = (comp->typeToken == TokenType::LT);
			if (isDict) {
				emitByte(OpCode::OP_BUILD_DICT, comp->line, comp->col);
				chunk->write(0, comp->line, comp->col);
			} else if (isSet) {
				emitByte(OpCode::OP_BUILD_SET, comp->line, comp->col);
				chunk->write(0, comp->line, comp->col);
			} else {
				emitByte(OpCode::OP_BUILD_LIST, comp->line, comp->col);
				chunk->write(0, comp->line, comp->col);
			}
			int containerSlot = (int)locals.size();
			addLocal("");
			vector<CompClause> clauses; // for, [if], then the rest, in source order
			{
				CompClause f;
				f.var = comp->varName;
				f.iterable = comp->iterable;
				clauses.push_back(f);
				if (comp->filter) {
					CompClause c;
					c.cond = comp->filter;
					clauses.push_back(c);
				}
				clauses.insert(clauses.end(), comp->rest.begin(), comp->rest.end());
			}
			std::function<void(size_t)> emitClause = [&](size_t ci) {
				if (ci == clauses.size()) {
					if (isDict) {
						compile(comp->expression);
						pushTemp(); // the key sits on the stack while the value is compiled
						compile(comp->valueExpr);
						popTemps(1);
						emitByte(OpCode::OP_DICT_SET, comp->line, comp->col);
					} else if (isSet) {
						compile(comp->expression);
						emitByte(OpCode::OP_SET_ADD, comp->line, comp->col);
					} else {
						compile(comp->expression);
						emitByte(OpCode::OP_LIST_APPEND, comp->line, comp->col);
					}
					if (locals.size() - containerSlot > 255)
						throw SyntaxError("Comprehension is nested too deeply", comp->line, comp->col);
					chunk->write((uint8_t)(locals.size() - containerSlot), comp->line, comp->col); // the VM finds the container this far below the top
					return;
				}
				const CompClause &cl = clauses[ci];
				if (!cl.var.empty()) {
					size_t comma = cl.var.find(','); // `for k, v in d`: the dictionary's entries, as in the loop statement
					bool two = comma != string::npos;
					compile(cl.iterable);
					emitByte(two ? OpCode::OP_UNPACK_DICT : OpCode::OP_TO_STREAM, comp->line, comp->col);
					addLocal("");
					if (two)
						addLocal("");
					emitConstant(Value::Int(0), comp->line, comp->col);
					addLocal("");
					int startAddr = (int)chunk->code.size();
					emitByte(OpCode::OP_FOR_ITER, comp->line, comp->col);
					int exitJump = (int)chunk->code.size();
					chunk->write(0xff, comp->line, comp->col);
					chunk->write(0xff, comp->line, comp->col);
					chunk->write(two ? 2 : 1, comp->line, comp->col);
					const bool valueOnly = two && !isDict && comp->expression->type == ExprType::VAR && static_cast<VarExpr *>(comp->expression)->name == cl.var.substr(comma + 1);
					chunk->write(valueOnly ? 0x80 : 0xC0, comp->line, comp->col); // 0x80: share the element, the expression only reads it; 0x40: the result may hold a dict's key
					chunk->write(0, comp->line, comp->col);
					beginScope();
					if (two) {
						addLocal(cl.var.substr(0, comma));
						addLocal(cl.var.substr(comma + 1));
					} else
						addLocal(cl.var);
					emitClause(ci + 1);
					endScope(comp->line, comp->col);
					emitLoop(startAddr, comp->line, comp->col);
					patchJump(exitJump);
					for (int k = 0; k < (two ? 3 : 2); k++) {
						emitByte(OpCode::OP_POP, comp->line, comp->col);
						locals.pop_back();
					}
				} else {
					compile(cl.cond);
					int filterJump = emitJump(OpCode::OP_JUMP_IF_FALSE, comp->line, comp->col);
					emitByte(OpCode::OP_POP, comp->line, comp->col);
					emitClause(ci + 1);
					int skipAppend = emitJump(OpCode::OP_JUMP, comp->line, comp->col);
					patchJump(filterJump);
					emitByte(OpCode::OP_POP, comp->line, comp->col);
					patchJump(skipAppend);
				}
			};
			emitClause(0);
			// emitByte(OpCode::OP_GET_LOCAL, comp->line, comp->col);
			// chunk->write((uint8_t)containerSlot, comp->line, comp->col);
			if (isTuple)
				emitByte(OpCode::OP_LIST_TO_TUPLE, comp->line, comp->col);
			else if (isVector)
				emitByte(OpCode::OP_LIST_TO_VECTOR, comp->line, comp->col);
			locals.pop_back();
			scopeDepth--;
			break;
		}
		case ExprType::OMIT_MARKER_EXPR: {
			auto o = static_cast<OmitExpr *>(e);
			Value val = Value::Omit();
			emitConstant(val, o->line, o->col);
			break;
		}
		case ExprType::LAMBDA: {
			auto lam = static_cast<LambdaExpr *>(e);
			Chunk *funcChunk = new Chunk();
			ByteCodeCompiler subCompiler(funcChunk);
			subCompiler.isCompileOnly = this->isCompileOnly;
			subCompiler.interp = this->interp;
			subCompiler.nestedAlias = this->nestedAlias;
			subCompiler.globalLets = this->globalLets;
			subCompiler.freeNames = this->freeNames;
			vector<CaptureSpec> caps;
			if (lam->hasCaptures) {
				caps = resolveCaptures(lam->captures, lam->params, lam->body, lam->line, lam->col);
				if (!freeNames) lam->captures = caps; // `*` becomes the names it stands for: the native backends read the list the VM resolved (a probe compile has only part of the scope)
			}
			subCompiler.beginScope();
			for (size_t pi = 0; pi < lam->params.size(); pi++) {
				auto &param = lam->params[pi];
				if (param.defaultValue != nullptr) {
					param.defaultChunk = new Chunk();
					ByteCodeCompiler defCompiler(param.defaultChunk);
					defCompiler.isCompileOnly = this->isCompileOnly;
					defCompiler.interp = this->interp;
					for (size_t j = 0; j < pi; j++) // earlier parameters are visible to a default value
						defCompiler.addLocal(lam->params[j].name);
					defCompiler.compile(param.defaultValue);
					defCompiler.emitByte(OpCode::OP_RETURN, lam->line, 0);
				}
			}
			subCompiler.returnsRef = lam->returnsRef;
			subCompiler.returnsConst = lam->returnsConst;
			subCompiler.globalSpecs = this->globalSpecs;
			for (const auto &param : lam->params) {
				subCompiler.addLocal(param.name);
				subCompiler.locals.back().spec = paramSpec(param);
			}
			for (const auto &c : caps) // captured values sit in the slots after the parameters (the call pushes them)
				subCompiler.addLocal(c.name);
			for (auto *stmt : lam->body)
				subCompiler.compileStmt(stmt);
			subCompiler.emitByte(OpCode::OP_NOTYPE, lam->line, 0);
			subCompiler.emitByte(OpCode::OP_RETURN, lam->line, 0);
			auto *funcObj = new FunctionObject(
				lam->params, lam->returnType, lam->defaultRetArgs,
				lam->returnsConst, lam->body, nullptr, lam->isCached,
				funcChunk, lam->returnsRef);
			funcObj->returnSpec = lam->returnSpec;
			funcObj->captureSlots = (int)caps.size();
			for (const auto &c : caps) // names for the TransferError text of a task boundary (src/conc.cpp)
				funcChunk->captureNames.push_back(c.name);
			if (!caps.empty())
				g_ymcNeedsCaps = true; // a .ymc / .yb of this program carries them (format version 3 / 4)
			for (auto *retArg : lam->defaultRetArgs) {
				Chunk *retChunk = new Chunk();
				ByteCodeCompiler retCompiler(retChunk);
				retCompiler.isCompileOnly = this->isCompileOnly;
				retCompiler.interp = this->interp;
				retCompiler.compile(retArg);
				retCompiler.emitByte(OpCode::OP_RETURN, lam->line, 0);
				funcObj->defaultRetChunks.push_back(retChunk);
			}
			Value funcVal;
			funcVal.type = ValueType::FUNCTION;
			funcVal.ref = std::shared_ptr<HeapObject>(funcObj);
			emitConstant(funcVal, lam->line, 0);
			if (!caps.empty())
				emitClosureBind(caps, lam->line, lam->col);
			break;
		}
		case ExprType::NUMBER: {
			auto n = static_cast<NumberExpr *>(e);
			Value cv = numberLiteralValue(n);
			if (n->lit && !n->fw && (cv.type == ValueType::INT || cv.type == ValueType::FLOAT))
				cv.fw = FW_LITERAL;
			emitConstant(cv, n->line, n->col);
			break;
		}
		case ExprType::BOOL: {
			auto b = static_cast<BoolExpr *>(e);
			emitByte(b->value ? OpCode::OP_TRUE : OpCode::OP_FALSE, b->line,
				b->col);
			break;
		}
		case ExprType::STRING: {
			auto s = static_cast<StringExpr *>(e);
			emitConstant(Value::String(s->val), s->line, s->col);
			break;
		}
		case ExprType::BYTES_LIT: {
			auto b = static_cast<BytesExpr *>(e);
			emitConstant(Value::Bytes(std::vector<uint8_t>(b->val.begin(), b->val.end())), b->line, b->col);
			break;
		}
		case ExprType::FSTRING: {
			auto fs = static_cast<FStringExpr *>(e);
			if (fs->parts.size() > 255)
				throw SyntaxError("F-String has too many parts (limit 255)",
					fs->line, fs->col);
			for (auto *part : fs->parts) {
				compile(part);
				pushTemp();
			}
			popTemps((int)fs->parts.size());
			emitByte(OpCode::OP_BUILD_FSTRING, fs->line, fs->col);
			chunk->write(countByte(fs->parts.size(), fs->line, fs->col), fs->line, fs->col);
			break;
		}
		case ExprType::BINARY: {
			auto b = static_cast<BinExpr *>(e);
			if (b->op == TokenType::AND || b->op == TokenType::OR || b->op == TokenType::NAND || b->op == TokenType::NOR)
				compileLogical(b);
			else
				compileBinary(b);
			break;
		}
		case ExprType::VAR: {
			auto v = static_cast<VarExpr *>(e);
			if (v->name == "None") {
				emitByte(OpCode::OP_NONE, v->line, v->col);
				break;
			}
			int arg = resolveLocal(v->name);
			if (arg != -1) {

				emitByte(OpCode::OP_GET_LOCAL, v->line, v->col);
				chunk->write((uint8_t)arg, v->line, v->col);
			} else {
				if (isCompileOnly && interp) {
					if (!nestedAlias.count(v->name) && !interp->env->exists(v->name) && !knownGlobal(v->name)) {
						std::vector<string> names;
						for (auto &kv : knownGlobals->vars)
							names.push_back(kv.first);
						names.insert(names.end(), unbuilt.begin(), unbuilt.end());
						for (auto &kv : interp->env->vars)
							names.push_back(kv.first);
						for (auto &l : locals)
							names.push_back(l.name);
						LangError err = NameError("Undefined variable '" + v->name + "'", v->line, v->col);
						string guess = closestMatch(v->name, names);
						err.help(guess.empty() ? "declare it first: let " + v->name + " = ..." : "did you mean '" + guess + "'?");
						throw err;
					}
				}
				emitIdentifier(OpCode::OP_GET_VAR, v->name, v->line, v->col);
			}
			break;
		}
		case ExprType::OWNERSHIP: {
			auto o = static_cast<OwnershipExpr *>(e);
			if (o->mode == CopyMode::DEEP) {
				compile(o->expr);
				emitByte(OpCode::OP_DEEP_COPY, o->line, o->col);
			} else if (o->mode == CopyMode::REF) {
				if (auto v = dynamic_cast<VarExpr *>(o->expr)) {
					emitVarRef(v->name, o->line, o->col);
				} else if (auto idx = dynamic_cast<IndexExpr *>(o->expr)) {
					compile(idx->base);
					compile(idx->index);
					emitByte(OpCode::OP_REF_INDEX, o->line, o->col);
				} else if (auto get = dynamic_cast<GetExpr *>(o->expr)) {
					compile(get->object);
					emitIdentifier(OpCode::OP_REF_PROPERTY, get->name, o->line,
						o->col);
				} else {
					throw OwnershipError(
						"Cannot take reference of this expression", o->line,
						o->col);
				}
			}
			break;
		}
		case ExprType::INDEX: {
			auto idx = static_cast<IndexExpr *>(e);
			compile(idx->base);
			pushTemp();
			compile(idx->index);
			popTemps(1);
			emitByte(OpCode::OP_GET_INDEX, idx->line, idx->col);
			break;
		}
		case ExprType::SLICE: {
			auto s = static_cast<SliceExpr *>(e);
			for (Expr *part : {s->start, s->end, s->step}) {
				if (part)
					compile(part);
				else
					emitByte(OpCode::OP_NONE, s->line, s->col);
				pushTemp();
			}
			popTemps(3);
			emitByte(OpCode::OP_BUILD_SLICE, s->line, s->col);
			break;
		}
		case ExprType::CALL: {
			Value foldedResult;
			if (tryExtractConstant(e, foldedResult)) {
				emitConstant(foldedResult, e->line, e->col);
				break;
			}
			auto c = static_cast<CallExpr *>(e);
			if (isCTLE)
				throw CTLEAbort(); // No function calls allowed in compile-time loops yet!
			if (markTaskResult(e)) break;
			if (c->nativeSpec && c->name == "stack_array" && c->args.size() == 1) { // D191: `stack_array[T, N](xs)` is `__sa_from(xs, N, "stack_array[T, N]")` (N is the written size expression)
				vector<CopyMode> m(3, CopyMode::SHALLOW);
				auto *call = new CallExpr("__sa_from", {c->args[0], c->nativeSpec->sizeExpr, new StringExpr(c->nativeTag)}, m);
				call->line = c->line;
				call->col = c->col;
				call->args[2]->line = c->line;
				call->args[2]->col = c->col;
				compile(call);
				break;
			}
			if (!c->nativeTag.empty() && !c->callee && c->name == "typeof" && c->args.size() == 1) { // D191: the strict checker named a native container: `__nativetypeof("span", x)` evaluates x and answers the name
				vector<CopyMode> m(2, CopyMode::SHALLOW);
				auto *call = new CallExpr("__nativetypeof", {new StringExpr(c->nativeTag), c->args[0]}, m);
				call->line = c->line;
				call->col = c->col;
				call->args[0]->line = c->line;
				call->args[0]->col = c->col;
				compile(call);
				break;
			}
			if (c->name == "super") {
				if (!c->args.empty())
					throw ArgumentError("super() takes no arguments", c->line,
						c->col);
				emitByte(OpCode::OP_SUPER, c->line, c->col);
				break;
			}
			if (!c->callee && !gUserDeclared.count(c->name) && resolveLocal(c->name) == -1) {
				string fk, fm;
				rewriteNamedBuiltin(c->args, &c->modes, "", c->name, c->line, c->col, &fk, &fm);
				if (!fk.empty()) {
					vector<CopyMode> m(2, CopyMode::SHALLOW);
					auto *call = new CallExpr("__named_fail", {new StringExpr(fk), new StringExpr(fm)}, m);
					call->line = c->line;
					call->col = c->col;
					call->args[0]->line = call->args[1]->line = c->line;
					call->args[0]->col = call->args[1]->col = c->col;
					compile(call);
					break;
				}
			}
			// for (auto arg : c->args) compile(arg);
			bool spread = false;
			for (auto *a : c->args)
				spread |= a->type == ExprType::SPREAD;
			if (spread) { // f(1, *xs, k=2, **d): the arguments are collected into a list and expanded at run time
				compileSpreadArgs(c->args, c->line, c->col);
				if (c->callee)
					compile(c->callee);
				else if (int slot = resolveLocal(c->name); slot != -1) {
					emitByte(OpCode::OP_GET_LOCAL, c->line, c->col);
					chunk->write((uint8_t)slot, c->line, c->col);
				} else
					emitIdentifier(OpCode::OP_GET_VAR, c->name, c->line, c->col);
				popTemps(1);
				emitByte(OpCode::OP_SPREAD_EXPAND, c->line, c->col);
				chunk->write(0, c->line, c->col);
				emitByte(OpCode::OP_CALL, c->line, c->col);
				chunk->write(0, c->line, c->col);
				break;
			}
			countByte(c->args.size(), c->line, c->col);
			for (size_t i = 0; i < c->args.size(); i++) {
				Expr *arg = c->args[i];
				CopyMode mode =
					(i < c->modes.size()) ? c->modes[i] : CopyMode::SHALLOW;
				const bool written = mode == CopyMode::REF; // `f(@x)`
				if (mode == CopyMode::SHALLOW && (arg->type == ExprType::VAR || arg->type == ExprType::INDEX || arg->type == ExprType::GET) && resolveLocal(c->name) == -1) {
					// the callee declared this parameter `@x`: bind a reference even though the call site has no `@`
					auto declared = gRefParams.find(c->name);
					if (declared != gRefParams.end() && i < declared->second.size() && declared->second[i])
						mode = CopyMode::REF;
				}

				struct ArgTemp { // the argument ends up on the stack whichever way it is compiled
					ByteCodeCompiler *self;
					int unwinding = std::uncaught_exceptions();
					~ArgTemp() noexcept(false) { if (std::uncaught_exceptions() == unwinding) self->pushTemp(); } // pushTemp throws at the 256 slot limit
				} argTemp{this};
				if (mode == CopyMode::DEEP) {
					compile(arg);
					emitByte(OpCode::OP_DEEP_COPY, c->line, c->col);
				} else if (mode == CopyMode::REF) {
					if (auto v = dynamic_cast<VarExpr *>(arg)) {
						emitVarRef(v->name, c->line, c->col);
					} else if (auto idx = dynamic_cast<IndexExpr *>(arg)) {
						compile(idx->base);
						compile(idx->index);
						emitByte(written ? OpCode::OP_REF_INDEX : OpCode::OP_REF_INDEX_ARG, c->line, c->col);
					} else if (auto get = dynamic_cast<GetExpr *>(arg)) {
						compile(get->object);
						emitIdentifier(OpCode::OP_REF_PROPERTY, get->name, c->line,
							c->col);
					} else {
						throw OwnershipError(
							"Cannot take reference of non-lvalue (only variables, list/dict elements and properties can be referenced)",
							arg->line ? arg->line : c->line, arg->line ? arg->col : c->col);
					}
				} else {
					compile(arg);
				}
			}
			if (c->callee) { // a call on any expression: fns[0](x), (lambda)(x), f(x)(y)
				compile(c->callee);
				popTemps((int)c->args.size());
				emitByte(OpCode::OP_CALL, c->line, c->col);
				chunk->write(countByte(c->args.size(), c->line, c->col), c->line, c->col);
				break;
			}
			popTemps((int)c->args.size());
			int arg = resolveLocal(c->name);
			if (arg != -1) {
				emitByte(OpCode::OP_GET_LOCAL, c->line, c->col);
				chunk->write((uint8_t)arg, c->line, c->col);
			} else
				emitIdentifier(OpCode::OP_GET_VAR, c->name, c->line, c->col);
			emitByte(OpCode::OP_CALL, c->line, c->col);
			chunk->write(countByte(c->args.size(), c->line, c->col), c->line, c->col);
			break;
		}
		case ExprType::TERNARY: {
			auto t = static_cast<TernaryExpr *>(e);
			compile(t->condition);
			int elseJump = emitJump(OpCode::OP_JUMP_IF_FALSE, t->line, t->col);
			emitByte(OpCode::OP_POP, t->line, t->col);
			compile(t->trueBranch);
			int endJump = emitJump(OpCode::OP_JUMP, t->line, t->col);
			patchJump(elseJump);
			emitByte(OpCode::OP_POP, t->line, t->col);
			compile(t->falseBranch);
			patchJump(endJump);
			break;
		}
		case ExprType::LIST: {
			auto l = static_cast<ListExpr *>(e);
			Value tmpl;
			if (l->elements.size() >= 2 && constMembershipLiteral(l, tmpl) && tmpl.type == ValueType::LIST) { // a literal of plain numbers / bools: built from a constant of the chunk
				bool plain = true;
				for (Expr *el : l->elements)
					plain = plain && !(el->type == ExprType::NUMBER && static_cast<NumberExpr *>(el)->lit); // a marked literal carries FW_LITERAL when compiled
				for (const Value &v : static_cast<ListObject *>(tmpl.ref.get())->elements)
					plain = plain && (v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BOOL);
				if (plain) {
					chunk->constants.push_back(tmpl); // not addConstant: it merges lists that compare equal ([0.0] and [-0.0])
					int index = (int)chunk->constants.size() - 1;
					if (index > 65535)
						throw MemoryError("Too many constants in one chunk (limit 65535)", l->line, l->col);
					emitByte(OpCode::OP_BUILD_LIST_CONST, l->line, l->col);
					chunk->write((uint8_t)((index >> 8) & 0xff), l->line, l->col);
					chunk->write((uint8_t)(index & 0xff), l->line, l->col);
					break;
				}
			}
			countByte(l->elements.size(), l->line, l->col); // refuse before the elements run out of slots: the message names the real limit
			for (auto item : l->elements) {
				compile(item);
				pushTemp();
			}
			popTemps((int)l->elements.size());
			emitByte(OpCode::OP_BUILD_LIST, l->line, l->col);
			chunk->write(countByte(l->elements.size(), l->line, l->col), l->line, l->col);
			break;
		}
		case ExprType::SET: {
			auto s = static_cast<SetExpr *>(e);
			countByte(s->elements.size(), s->line, s->col);
			for (auto item : s->elements) {
				compile(item);
				pushTemp();
			}
			popTemps((int)s->elements.size());
			emitByte(OpCode::OP_BUILD_SET, s->line, s->col);
			chunk->write(countByte(s->elements.size(), s->line, s->col), s->line, s->col);
			break;
		}
		case ExprType::TUPLE: {
			auto t = static_cast<TupleExpr *>(e);
			countByte(t->elements.size(), t->line, t->col);
			for (auto item : t->elements) {
				compile(item);
				pushTemp();
			}
			popTemps((int)t->elements.size());
			emitByte(OpCode::OP_BUILD_TUPLE, t->line, t->col);
			chunk->write(countByte(t->elements.size(), t->line, t->col), t->line, t->col);
			break;
		}
		case ExprType::DICT: {
			auto d = static_cast<DictExpr *>(e);
			countByte(d->items.size(), d->line, d->col);
			for (auto &item : d->items) {
				compile(item.first);
				pushTemp();
				compile(item.second);
				popTemps(1);
				emitByte(OpCode::OP_COLON, d->line, d->col);
				pushTemp();
			}
			popTemps((int)d->items.size());
			emitByte(OpCode::OP_BUILD_DICT, d->line, d->col);
			chunk->write(countByte(d->items.size(), d->line, d->col), d->line, d->col);
			break;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			compile(r->start);
			pushTemp();
			compile(r->end);
			pushTemp();
			if (r->step)
				compile(r->step);
			else
				emitConstant(Value::Int(1), r->line, r->col);
			popTemps(2);
			emitByte(OpCode::OP_BUILD_RANGE, r->line, r->col);
			uint8_t flags = 0;
			if (r->startInclusive)
				flags |= 0x01;
			if (r->endInclusive)
				flags |= 0x02;
			chunk->write(flags, r->line, r->col);
			break;
		}
		case ExprType::INC_DEC: {
			auto incdec = static_cast<IncDecExpr *>(e);
			if (auto v = dynamic_cast<VarExpr *>(incdec->expr)) {
				int arg = resolveLocal(v->name);
				if (arg != -1) {
					emitByte(OpCode::OP_GET_LOCAL, e->line, e->col);
					chunk->write((uint8_t)arg, e->line, e->col);
				} else {
					emitIdentifier(OpCode::OP_GET_VAR, v->name, e->line, e->col);
				}
				if (!incdec->isPrefix)
					emitByte(OpCode::OP_DUP, e->line, e->col);
				emitByte(OpCode::OP_INCDEC, e->line, e->col);
				chunk->write((incdec->isIncrement ? 1 : 0) | (incdec->isPrefix ? 0 : 2), e->line, e->col);
				if (auto sp = specOf(v->name)) { // `x++` past INT_MAX must not grow a typed `int` into a BigInt
					int sl = resolveLocal(v->name);
					emitTypeCheck(sp, sl != -1 && !locals[sl].specOwner.empty() ? locals[sl].specOwner : v->name, e->line, e->col);
				}
				if (arg != -1) {
					emitByte(OpCode::OP_SET_LOCAL, e->line, e->col);
					chunk->write((uint8_t)arg, e->line, e->col);
				} else {
					emitIdentifier(OpCode::OP_SET_VAR, v->name, e->line, e->col);
				}
				if (!incdec->isPrefix)
					emitByte(OpCode::OP_POP, e->line, e->col);
			} else if (auto get = dynamic_cast<GetExpr *>(incdec->expr)) {
				compile(get->object);
				emitIdentifier(OpCode::OP_INC_PROPERTY, get->name, e->line, e->col);
				chunk->write(incdec->isIncrement ? 1 : 0, e->line, e->col);
				chunk->write(incdec->isPrefix ? 1 : 0, e->line, e->col);
			} else if (auto idx = dynamic_cast<IndexExpr *>(incdec->expr)) {
				compile(idx->base);
				compile(idx->index);
				emitByte(OpCode::OP_INC_INDEX, e->line, e->col);
				chunk->write(incdec->isIncrement ? 1 : 0, e->line, e->col);
				chunk->write(incdec->isPrefix ? 1 : 0, e->line, e->col);
			} else {
				throw SyntaxError("Increment/Decrement only supported on assignable expressions", e->line, e->col);
			}
			break;
		}
		case ExprType::VECTOR: {
			auto ve = static_cast<VectorExpr *>(e);
			countByte(ve->elements.size(), ve->line, ve->col);
			for (auto *el : ve->elements) {
				compile(el);
				pushTemp();
			}
			popTemps((int)ve->elements.size());
			emitByte(OpCode::OP_BUILD_VECTOR, ve->line, ve->col);
			chunk->write(countByte(ve->elements.size(), ve->line, ve->col), ve->line, ve->col);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto m = static_cast<MethodCallExpr *>(e);
			if (markTaskResult(e)) break;
			if (m->object->type == ExprType::VAR && !gUserDeclared.count(static_cast<VarExpr *>(m->object)->name) && resolveLocal(static_cast<VarExpr *>(m->object)->name) == -1) { // `Json.stringify(d, %indent = 2)`: a built-in module
				const string &mod = static_cast<VarExpr *>(m->object)->name;
				string fk, fm;
				if (!mod.empty() && isupper((unsigned char)mod[0]) && libraryFile(mod).empty()) rewriteNamedBuiltin(m->args, nullptr, "@" + mod, m->method, m->line, m->col, &fk, &fm);
				if (!fk.empty()) {
					vector<CopyMode> cm(2, CopyMode::SHALLOW);
					auto *call = new CallExpr("__named_fail", {new StringExpr(fk), new StringExpr(fm)}, cm);
					call->line = m->line;
					call->col = m->col;
					call->args[0]->line = call->args[1]->line = m->line;
					call->args[0]->col = call->args[1]->col = m->col;
					compile(call);
					break;
				}
			}
			compile(m->object);
			pushTemp();
			bool spread = false;
			for (auto *a : m->args)
				spread |= a->type == ExprType::SPREAD;
			if (spread) {
				compileSpreadArgs(m->args, m->line, m->col);
				popTemps(2);
				emitByte(OpCode::OP_SPREAD_EXPAND, m->line, m->col);
				chunk->write(1, m->line, m->col);
				int spreadName = chunk->addConstant(Value::String(m->method));
				emitWidePrefix(spreadName, m->line, m->col);
				emitByte(OpCode::OP_INVOKE, m->line, m->col);
				chunk->write((uint8_t)(spreadName & 0xff), m->line, m->col);
				chunk->write(0, m->line, m->col);
				break;
			}
			countByte(m->args.size(), m->line, m->col);
			for (auto arg : m->args) {
				compile(arg);
				pushTemp();
			}
			popTemps(1 + (int)m->args.size());
			int nameIdx = chunk->addConstant(Value::String(m->method));
			emitWidePrefix(nameIdx, m->line, m->col);
			emitByte(OpCode::OP_INVOKE, m->line, m->col);
			chunk->write((uint8_t)(nameIdx & 0xff), m->line, m->col);
			chunk->write(countByte(m->args.size(), m->line, m->col), m->line, m->col);
			break;
		}
		// will add more cases
		default:
			break;
		}
	}

// `x is in [1, 2, 3]` (also `{..}` and `(..)`): a list, set or tuple literal whose elements are all int/float/str/bool constants is a temporary nobody can observe
bool ByteCodeCompiler::constMembershipLiteral(Expr *e, Value &out) {
	if (!e || foldingOff() || (e->type != ExprType::LIST && e->type != ExprType::SET && e->type != ExprType::TUPLE))
		return false;
	const vector<Expr *> &els = e->type == ExprType::LIST ? static_cast<ListExpr *>(e)->elements : e->type == ExprType::SET ? static_cast<SetExpr *>(e)->elements : static_cast<TupleExpr *>(e)->elements;
	vector<Value> vals;
	for (auto *el : els) {
		Value v;
		if (!tryExtractConstant(el, v) || (v.type != ValueType::INT && v.type != ValueType::FLOAT && v.type != ValueType::STRING && v.type != ValueType::BOOL))
			return false;
		vals.push_back(v);
	}
	if (e->type == ExprType::LIST)
		out = Value::List(vals);
	else if (e->type == ExprType::TUPLE)
		out = Value::Tuple(vals);
	else {
		ValueSet set;
		for (auto &v : vals)
			setAdd(set, v);
		out = Value::Set(set);
	}
	return true;
}

static bool isPctE(Expr *a) { return a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON && static_cast<BinExpr *>(a)->argForm == '%'; }

// D211: the call of a built-in function / module function written with `%name = value` arguments becomes the positional call at compile time (a skipped
// parameter gets its default). Returns false when the callee is not a known built-in: the arguments then travel as named-argument packs.
bool ByteCodeCompiler::rewriteNamedBuiltin(vector<Expr *> &args, vector<CopyMode> *modes, const string &scope, const string &name, int line, int col, string *failKind, string *failMsg) {
	if (!std::any_of(args.begin(), args.end(), isPctE)) return false;
	if (name.compare(0, 2, "__") == 0) return false; // the compiler's own helpers (`spawn f(%n = 1)` is `__spawn(f, ...)`: the names belong to f)
	auto &rows = strictRows(scope, name);
	if (rows.empty()) return false;
	vector<string> given;
	given.reserve(args.size());
	for (auto *a : args) given.push_back(isPctE(a) ? static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val : "");
	string shown = scope.empty() ? "'" + name + "'" : scope.substr(1) + "." + name;
	NamedPlan pl = strictPlanNames(rows, given, shown);
	if (!pl.ok) { // the error is raised when the call runs (it can be caught there): the caller compiles `__named_fail(kind, message)` in its place
		*failKind = pl.kind;
		*failMsg = pl.error;
		return true;
	}
	int last = -1;
	bool moved = false;
	for (int s : pl.src) if (s >= 0) { moved |= s < last; last = std::max(last, s); }
	auto valueOf = [](Expr *a) { return isPctE(a) ? static_cast<BinExpr *>(a)->right : a; };
	if (moved)
		for (auto *a : args) {
			bool impure = false;
			std::function<void(Expr *)> walk = [&](Expr *x) { // shortcut: only the common expression kinds are searched for calls; anything else counts as impure
				if (!x) return;
				switch (x->type) {
				case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::VAR: return;
				case ExprType::BINARY: walk(static_cast<BinExpr *>(x)->left); walk(static_cast<BinExpr *>(x)->right); return;
				case ExprType::GET: walk(static_cast<GetExpr *>(x)->object); return;
				case ExprType::INDEX: walk(static_cast<IndexExpr *>(x)->base); walk(static_cast<IndexExpr *>(x)->index); return;
				default: impure = true;
				}
			};
			walk(valueOf(a));
			if (impure) {
				*failKind = "order";
				*failMsg = "the named arguments of " + shown + " are written in another order than its parameters and one of them runs code: write them in the order of the parameters";
				return true;
			}
		}
	vector<Expr *> pos;
	for (size_t p = 0; p < pl.src.size(); p++) {
		if (pl.src[p] >= 0) { pos.push_back(valueOf(args[pl.src[p]])); continue; }
		string text;
		char k = strictDefaultKind(pl.fill[p], &text);
		Expr *lit = k == 'b' ? (Expr *)new BoolExpr(text == "true") : k == 's' ? (Expr *)new StringExpr(text) : k == 'n' ? (Expr *)new VarExpr("None") : (Expr *)new NumberExpr(atof(text.c_str()), k == 'f', text);
		lit->line = line;
		lit->col = col;
		pos.push_back(lit);
	}
	for (auto *a : args) // `println(a, b, %sep = ", ")`: the built-in itself takes the name
		if (isPctE(a) && std::find(rows[0]->kwNames.begin(), rows[0]->kwNames.end(), static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val) != rows[0]->kwNames.end()) pos.push_back(a);
	args = pos;
	if (modes) modes->assign(pos.size(), CopyMode::SHALLOW);
	return true;
}

void ByteCodeCompiler::compileBinary(BinExpr *b) {
		if (b->op == TokenType::COLON && b->argForm == '%') { // `%name = value` that stays a named-argument pack: `__kwp(name, value)` makes it
			vector<CopyMode> m(2, CopyMode::SHALLOW);
			auto *call = new CallExpr("__kwp", {b->left, b->right}, m);
			call->line = b->line;
			call->col = b->col;
			compile(call);
			return;
		}
		if (b->op == TokenType::NOT) {
			compile(b->right);
			emitByte(OpCode::OP_NOT, b->line, b->col);
			return; // Exit early!
		}
		if (b->op == TokenType::BITWISE_NOT) {
			compile(b->right);
			emitByte(OpCode::OP_BITWISE_NOT, b->line, b->col);
			return;
		}
		// constant folding (experimental):
		Value foldedResult;
		if (tryExtractConstant(b, foldedResult)) {
			if (b->unary && isNegatedLiteral(b) && (foldedResult.type == ValueType::INT || foldedResult.type == ValueType::FLOAT))
				foldedResult.fw = FW_LITERAL; // `x + -2`: a negated number written in the source is a literal too
			emitConstant(foldedResult, b->line, b->col);
			return;
		}
		if (b->rowRepeat && b->left && b->left->type == ExprType::LIST && static_cast<ListExpr *>(b->left)->elements.size() == 1) { // D191: `__sa_rep(row, N)`
			vector<CopyMode> m(2, CopyMode::SHALLOW);
			auto *call = new CallExpr("__sa_rep", {static_cast<ListExpr *>(b->left)->elements[0], b->right}, m);
			call->line = b->line;
			call->col = b->col;
			compile(call);
			return;
		}
		if (b->op == TokenType::MINUS && b->unary) {
			compile(b->right);
			emitByte(OpCode::OP_NEGATE, b->line, b->col);
			return;
		}
		if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right && b->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(b->right)->name)) {
			// `x is int`: a type test, whatever `int` is in scope
			vector<CopyMode> m(2, CopyMode::SHALLOW);
			auto *call = new CallExpr("__istype", {b->left, new StringExpr((b->op == TokenType::IS_NOT ? "!" : "") + (static_cast<VarExpr *>(b->right)->isSpec ? static_cast<VarExpr *>(b->right)->isSpec->str() : static_cast<VarExpr *>(b->right)->name))}, m);
			call->line = b->line;
			call->col = b->col;
			call->args[1]->line = b->line;
			call->args[1]->col = b->col;
			compile(call);
			return;
		}
		ValueType lt = tryExtractType(b->left);
		ValueType rt = tryExtractType(b->right);
		// the FAST_* ops trust these guesses blindly (a BigInt or a coerced param breaks them); the generic ops
		// check the types and take the same int/float fast path, so they are used instead
		(void)lt;
		(void)rt;
		const bool isFastInt = false, isFastFloat = false, isFastStr = false;
		if (isCompileOnly)
			checkSignMix(b);
		markLiteralOperand(b->left);
		compile(b->left);
		pushTemp();
		markLiteralOperand(b->right);
		Value constColl;
		bool constLocal = false; // D154: the right side is a `let const` local of this function bound to a literal of constants
		if ((b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && b->right && b->right->type == ExprType::VAR && !foldingOff()) {
			int slot = resolveLocal(static_cast<VarExpr *>(b->right)->name);
			if (slot >= 0 && locals[slot].hasConstColl) {
				constColl = locals[slot].constColl;
				constLocal = true;
			}
		}
		if ((b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && (constLocal || constMembershipLiteral(b->right, constColl))) {
			// D149: a literal of constants is built once into the constant pool, not on every test
			int index = chunk->addConstant(constColl);
			if (index > 65535)
				throw MemoryError("Too many constants in one chunk (limit 65535)", b->line, b->col);
			popTemps(1);
			emitByte(OpCode::OP_IS_IN_CONST, b->line, b->col);
			chunk->write((uint8_t)((index >> 8) & 0xff), b->line, b->col);
			chunk->write((uint8_t)(index & 0xff), b->line, b->col);
			chunk->write(b->op == TokenType::IS_NOT_IN ? 1 : 0, b->line, b->col);
			return;
		}
		compile(b->right);
		popTemps(1);
		switch (b->op) {
		case TokenType::PLUS:
			emitByte(isFastInt ? OpCode::OP_FAST_IADD : (isFastFloat ? OpCode::OP_FAST_FADD : (isFastStr ? OpCode::OP_FAST_SADD : OpCode::OP_ADD)), b->line, b->col);
			break;
		case TokenType::MINUS:
			emitByte(isFastInt ? OpCode::OP_FAST_ISUB : (isFastFloat ? OpCode::OP_FAST_FSUB : OpCode::OP_SUB), b->line, b->col);
			break;
		case TokenType::STAR:
			emitByte(isFastInt ? OpCode::OP_FAST_IMUL : (isFastFloat ? OpCode::OP_FAST_FMUL : OpCode::OP_MUL), b->line, b->col);
			break;
		case TokenType::SLASH:
			emitByte(isFastFloat ? OpCode::OP_FAST_FDIV : OpCode::OP_DIV, b->line, b->col); // int / int gives a float, never OP_FAST_IDIV
			break;
		case TokenType::FLOOR_DIV:
			emitByte(OpCode::OP_FLOOR_DIV, b->line, b->col);
			break;
		case TokenType::MOD:
			emitByte(OpCode::OP_MOD, b->line, b->col);
			break;
		case TokenType::POW:
			emitByte(OpCode::OP_POW, b->line, b->col);
			break;
		case TokenType::BITWISE_AND:
			emitByte(OpCode::OP_BITWISE_AND, b->line, b->col);
			break;
		case TokenType::BITWISE_OR:
			emitByte(OpCode::OP_BITWISE_OR, b->line, b->col);
			break;
		case TokenType::BITWISE_XOR:
			emitByte(OpCode::OP_BITWISE_XOR, b->line, b->col);
			break;
		case TokenType::BITWISE_SHL:
			emitByte(OpCode::OP_BITWISE_SHL, b->line, b->col);
			break;
		case TokenType::BITWISE_SHR:
			emitByte(OpCode::OP_BITWISE_SHR, b->line, b->col);
			break;
			// Logic
		case TokenType::GT:
			emitByte(OpCode::OP_GT, b->line, b->col);
			break;
		case TokenType::GTE:
			emitByte(OpCode::OP_GTE, b->line, b->col);
			break;
		case TokenType::EQ:
			emitByte(OpCode::OP_EQ, b->line, b->col);
			break;
		case TokenType::NEQ:
			emitByte(OpCode::OP_NEQ, b->line, b->col);
			break;
		case TokenType::STRICT_EQ:
			emitByte(OpCode::OP_STRICT_EQ, b->line, b->col);
			break;
		case TokenType::STRICT_NEQ:
			emitByte(OpCode::OP_STRICT_NEQ, b->line, b->col);
			break;
		case TokenType::LT:
			emitByte(OpCode::OP_LT, b->line, b->col);
			break;
		case TokenType::LTE:
			emitByte(OpCode::OP_LTE, b->line, b->col);
			break;
			// Identity & Membership
		case TokenType::IS:
			emitByte(OpCode::OP_IS, b->line, b->col);
			break;
		case TokenType::IS_NOT:
			emitByte(OpCode::OP_IS_NOT, b->line, b->col);
			break;
		case TokenType::IS_IN:
			emitByte(OpCode::OP_IS_IN, b->line, b->col);
			break;
		case TokenType::IS_NOT_IN:
			emitByte(OpCode::OP_IS_NOT_IN, b->line, b->col);
			break;
			// Logical (non-short-circuiting)
		case TokenType::XOR:
			emitByte(b->bar ? OpCode::OP_SET_XOR : OpCode::OP_XOR, b->line, b->col);
			break;
		case TokenType::NXOR:
			emitByte(OpCode::OP_NXOR, b->line, b->col);
			break;
			//"pairing" op
		case TokenType::COLON:
			emitByte(OpCode::OP_COLON, b->line, b->col);
			break;
		default:
			break;
		}
	}

void ByteCodeCompiler::compileLogical(BinExpr *l) {
		if (l->bar && (l->op == TokenType::AND || l->op == TokenType::OR)) {
			// `a | b` / `a & b`: union / intersection when a is a set (b is then evaluated and must be one too, else `or` / `and`); any other a short-circuits as before.
			// The left value stays on the stack under b, so the join instruction sees both.
			const bool isOr = l->op == TokenType::OR;
			compile(l->left);
			int endJump = emitJump(isOr ? OpCode::OP_JUMP_SET_OR : OpCode::OP_JUMP_SET_AND, l->line, l->col);
			pushTemp();
			compile(l->right);
			popTemps(1);
			emitByte(isOr ? OpCode::OP_SET_OR : OpCode::OP_SET_AND, l->line, l->col);
			patchJump(endJump);
			return;
		}
		if (l->op == TokenType::AND) {
			compile(l->left);
			int endJump = emitJump(OpCode::OP_JUMP_IF_FALSE, l->line, l->col);
			emitByte(OpCode::OP_POP, l->line, l->col); // Pop left if it was true
			compile(l->right);
			patchJump(endJump);
		} else if (l->op == TokenType::OR) {
			compile(l->left);
			int elseJump = emitJump(OpCode::OP_JUMP_IF_FALSE, l->line, l->col);
			int endJump = emitJump(OpCode::OP_JUMP, l->line, l->col);
			patchJump(elseJump);
			emitByte(OpCode::OP_POP, l->line, l->col); // Pop left if it was false
			compile(l->right);
			patchJump(endJump);
		} else if (l->op == TokenType::NAND || l->op == TokenType::NOR) {
			// both operands are always evaluated: whether the right one is an instance with __r_nand__/__r_nor__ is only
			// known once it exists, so a plain left value cannot skip it (OP_NAND/OP_NOR try __nand__, then __r_nand__)
			compile(l->left);
			compile(l->right);
			emitByte(l->op == TokenType::NAND ? OpCode::OP_NAND : OpCode::OP_NOR, l->line, l->col);
		}
	}

void ByteCodeCompiler::emitByte(OpCode op, int line, int col) { chunk->write(op, line, col); }

// the fixed-width kind an operand certainly has (a suffix literal, a constructor call, a variable declared with one), or FW_NONE
static uint8_t staticFixedKind(ByteCodeCompiler &cc, Expr *e) {
	if (!e)
		return FW_NONE;
	if (e->type == ExprType::NUMBER)
		return static_cast<NumberExpr *>(e)->fw;
	if (e->type == ExprType::CALL) {
		auto *call = static_cast<CallExpr *>(e);
		if (!call->callee && call->args.size() == 1)
			return fwFromName(call->name);
	}
	if (e->type == ExprType::VAR)
		if (auto sp = cc.specOf(static_cast<VarExpr *>(e)->name); sp && sp->alts.empty() && sp->base == ValueType::FIXED)
			return sp->fw;
	return FW_NONE;
}
// `ymm -c`: an unsigned and a signed fixed-width operand together is a compile error (a plain run only warns)
void ByteCodeCompiler::checkSignMix(BinExpr *b) {
	switch (b->op) {
	case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR: case TokenType::SLASH: case TokenType::FLOOR_DIV: case TokenType::MOD: case TokenType::POW:
	case TokenType::BITWISE_AND: case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR:
		break;
	default:
		return;
	}
	uint8_t l = staticFixedKind(*this, b->left), r = staticFixedKind(*this, b->right);
	if (l == FW_NONE || r == FW_NONE || fwIsFloat(l) || fwIsFloat(r) || fwIsSigned(l) == fwIsSigned(r))
		return;
	throw TypeError(std::string("cannot mix ") + fwName(l) + " and " + fwName(r) + ": an unsigned and a signed fixed-width number need an explicit cast", b->line, b->col)
		.help(std::string("write ") + fwName(fwIsSigned(l) ? r : l) + "-to-signed conversion yourself, e.g. int64(x) + y; a plain `ymm file` run only warns, a build (`ymm -c`) refuses");
}
// `-2`, `-(-2)`: a minus in front of a number that markLiteralOperand has marked as an operand written in the source
static bool isNegatedLiteral(Expr *e) {
	if (e->type == ExprType::NUMBER)
		return static_cast<NumberExpr *>(e)->lit && !static_cast<NumberExpr *>(e)->fw;
	return e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->unary && static_cast<BinExpr *>(e)->op == TokenType::MINUS && isNegatedLiteral(static_cast<BinExpr *>(e)->right);
}
void ByteCodeCompiler::markLiteralOperand(Expr *e) {
	if (e && e->type == ExprType::NUMBER)
		static_cast<NumberExpr *>(e)->lit = true;
	else if (e && e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->unary && static_cast<BinExpr *>(e)->op == TokenType::MINUS)
		markLiteralOperand(static_cast<BinExpr *>(e)->right);
}
void ByteCodeCompiler::emitConstant(Value v, int line, int col) {
		int index = chunk->addConstant(v);
		if (index > 255) {
			if (index > 65535)
				throw MemoryError("Too many constants in one chunk (limit 65535)",
					line, col);
			emitByte(OpCode::OP_CONSTANT_LONG, line, col);
			chunk->write((uint8_t)((index >> 8) & 0xff), line, col);
			chunk->write((uint8_t)(index & 0xff), line, col);
		} else {
			emitByte(OpCode::OP_CONSTANT, line, col);
			chunk->write(static_cast<uint8_t>(index), line, col);
		}
	}

int ByteCodeCompiler::emitJump(OpCode instruction, int line, int col) {
		emitByte(instruction, line, col);
		chunk->write(0xff, line, col);
		chunk->write(0xff, line, col);
		return (int)chunk->code.size() - 2;
	}

void ByteCodeCompiler::patchJump(int offset) {
		int jump = (int)chunk->code.size() - offset - 2;
		if (jump > 65535)
			throw RangeError("Too much code to jump over!", 0, 0);
		chunk->code[offset] = (uint8_t)((jump >> 8) & 0xff);
		chunk->code[offset + 1] = (uint8_t)(jump & 0xff);
	}

void ByteCodeCompiler::compileWithMode(Expr *expr, int line, int col) {
		if (auto o = dynamic_cast<OwnershipExpr *>(expr)) {
			if (o->mode == CopyMode::DEEP) {
				compile(o->expr);
				emitByte(OpCode::OP_DEEP_COPY, line, col);
			} else if (o->mode == CopyMode::REF)
				compile(expr);
		} else {
			compile(expr);
			if (expr->type != ExprType::LIST && expr->type != ExprType::DICT &&
				 expr->type != ExprType::SET && expr->type != ExprType::VECTOR &&
				 expr->type != ExprType::LAMBDA && expr->type != ExprType::NUMBER &&
				 expr->type != ExprType::BOOL)
				emitByte(OpCode::OP_SHALLOW_COPY, line, col);
		}
	}

vector<CaptureSpec> ByteCodeCompiler::resolveCaptures(const vector<CaptureSpec> &caps, const vector<ParamSpec> &params, const vector<Stmt *> &body, int line, int col) {
	vector<CaptureSpec> out;
	std::set<string> taken;
	for (auto &p : params)
		taken.insert(p.name);
	CaptureSpec wild;
	bool hasWild = false;
	for (auto &c : caps) {
		if (c.wildcard) {
			wild = c;
			hasWild = true;
			continue;
		}
		if (taken.count(c.name))
			throw SyntaxError("'" + c.name + "' is both a parameter and a capture", c.line ? c.line : line, c.col ? c.col : col);
		taken.insert(c.name);
		out.push_back(c);
	}
	if (hasWild) { // `*`: the names the body uses from outside. A probe compile of the body finds them (it emits a global access for each)
		std::set<string> freeSet;
		Chunk *probeChunk = new Chunk();
		ByteCodeCompiler probe(probeChunk);
		probe.inFunction = true;
		probe.knownGlobals = knownGlobals;
		probe.unbuilt = unbuilt;
		probe.knownEnums = knownEnums;
		probe.nestedAlias = nestedAlias;
		probe.globalSpecs = globalSpecs;
		probe.globalLets = globalLets;
		probe.noFold = noFold;
		probe.freeNames = &freeSet;
		probe.beginScope();
		for (auto &p : params)
			probe.addLocal(p.name);
		for (auto &c : out)
			probe.addLocal(c.name);
		try {
			for (auto *st : body)
				probe.compileStmt(st);
		} catch (...) { // a real error is reported by the real compile
		}
		for (const string &n : freeSet) {
			if (taken.count(n))
				continue;
			if (resolveLocal(n) != -1 || globalLets.count(n)) {
				CaptureSpec c = wild;
				c.name = n;
				c.wildcard = false;
				out.push_back(c);
			}
		}
	}
	if (out.size() > 120)
		throw SyntaxError("A closure captures at most 120 variables", line, col);
	for (auto &c : out)
		if (c.isConst) {
			auto hit = capchk::firstWrite(body, c.name);
			if (hit.found)
				throw SyntaxError("'" + c.name + "' is captured with `@const`: the closure may read it but not change it (" + hit.what + "); capture it with `@" + c.name + "` to write it", hit.line ? hit.line : c.line, hit.col ? hit.col : c.col);
		}
	return out;
}

// stack: [function value]. Leaves one function value: a copy of it that holds the captured values (`__closure` builds it)
void ByteCodeCompiler::emitClosureBind(const vector<CaptureSpec> &resolved, int line, int col) {
	pushTemp(); // the function value
	for (const auto &c : resolved) {
		auto *v = new VarExpr(c.name);
		v->line = line;
		v->col = col;
		if (c.mode == CopyMode::REF) {
			emitVarRef(c.name, line, col);
		} else {
			compile(v);
			emitByte(c.mode == CopyMode::DEEP ? OpCode::OP_DEEP_COPY : OpCode::OP_SHALLOW_COPY, line, col);
		}
		pushTemp();
	}
	popTemps((int)resolved.size() + 1);
	emitIdentifier(OpCode::OP_GET_VAR, "__closure", line, col);
	emitByte(OpCode::OP_CALL, line, col);
	chunk->write(countByte(resolved.size() + 1, line, col), line, col);
}

void ByteCodeCompiler::emitIdentifier(OpCode op, const string &name0, int line, int col) {
		if (freeNames && (op == OpCode::OP_GET_VAR || op == OpCode::OP_SET_VAR || op == OpCode::OP_REF_VAR))
			freeNames->insert(name0);
		string name = name0;
		if (!nestedAlias.empty() && (op == OpCode::OP_GET_VAR || op == OpCode::OP_SET_VAR || op == OpCode::OP_REF_VAR)) {
			auto al = nestedAlias.find(name0);
			if (al != nestedAlias.end())
				name = al->second;
		}
		int index = chunk->addConstant(Value::String(name));
		emitWidePrefix(index, line, col);
		emitByte(op, line, col);
		chunk->write(static_cast<uint8_t>(index & 0xff), line, col);
	}

void ByteCodeCompiler::emitWidePrefix(int index, int line, int col) {
		if (index <= 255)
			return;
		if (index > 65535)
			throw RangeError("Too many names and constants in one function (limit 65536 per function or top level; each variable name and each distinct value uses one)", line, col);
		g_ymcNeedsWide = true; // a .ymc / .yb of this program is format version 5 / 6
		emitByte(OpCode::OP_WIDE, line, col);
		chunk->write((uint8_t)(index >> 8), line, col);
	}

void ByteCodeCompiler::emitLoop(int loopStart, int line, int col) {
		emitByte(OpCode::OP_LOOP, line, col);
		int offset = (int)chunk->code.size() - loopStart + 2;
		if (offset > 65535)
			throw RangeError("Loop body too large", line, col);
		chunk->write((uint8_t)((offset >> 8) & 0xff), line, col);
		chunk->write((uint8_t)(offset & 0xff), line, col);
	}

void ByteCodeCompiler::emitTypeCheck(const std::shared_ptr<TypeSpec> &spec, const string &name, int line, int col) {
	// an identical spec (same text, same warn flag, no default expressions) is shared: 300 `total += N` on one `int` variable need one spec, not 300
	int specIdx = -1;
	if (spec && spec->defaults.empty())
		for (size_t i = 0; i < chunk->typeSpecs.size(); i++) {
			const auto &o = chunk->typeSpecs[i];
			if (o && o->defaults.empty() && o->warnPlain == spec->warnPlain && o->storeText() == spec->storeText()) {
				specIdx = (int)i;
				break;
			}
		}
	if (specIdx < 0) {
		if (chunk->typeSpecs.size() >= 256)
			throw RangeError("Too many typed declarations in one function (limit 256 different types per function or top level)", line, col);
		chunk->typeSpecs.push_back(spec);
		specIdx = (int)chunk->typeSpecs.size() - 1;
	}
	int nameIdx = chunk->addConstant(Value::String(name));
	emitWidePrefix(nameIdx, line, col);
	emitByte(OpCode::OP_CHECK_TYPE, line, col);
	chunk->write((uint8_t)specIdx, line, col);
	chunk->write((uint8_t)(nameIdx & 0xff), line, col);
}

void ByteCodeCompiler::emitVarRef(const string &name, int line, int col) {
	const int local = resolveLocal(name);
	if (local != -1) {
		emitByte(OpCode::OP_REF_LOCAL, line, col);
		chunk->write((uint8_t)local, line, col);
	} else
		emitIdentifier(OpCode::OP_REF_VAR, name, line, col);
	if (auto sp = specOf(name))
		emitTypeCheck(sp, "@" + (local != -1 && !locals[local].specOwner.empty() ? locals[local].specOwner : name), line, col);
}

// an expression that can only produce a number (never an object with operator overloads)
bool ByteCodeCompiler::isStaticNumeric(Expr *e) {
	if (!e)
		return false;
	if (e->type == ExprType::NUMBER)
		return true;
	if (e->type == ExprType::VAR) {
		ValueType t = tryExtractType(e);
		return t == ValueType::INT || t == ValueType::FLOAT || t == ValueType::BIGINT;
	}
	if (e->type == ExprType::INDEX) { // xs[i] where xs is declared list()/vector()[int()|float()]: writes into it are checked
		auto ix = static_cast<IndexExpr *>(e);
		if (ix->base->type != ExprType::VAR)
			return false;
		std::shared_ptr<TypeSpec> spec = specOf(static_cast<VarExpr *>(ix->base)->name);
		if (!spec || !spec->alts.empty() || (spec->base != ValueType::LIST && spec->base != ValueType::VECTOR) || spec->args.empty())
			return false;
		for (const auto &a : spec->args)
			if (!a->alts.empty() || a->isRef || (a->base != ValueType::INT && a->base != ValueType::FLOAT))
				return false;
		return true;
	}
	if (e->type == ExprType::BINARY) {
		auto b = static_cast<BinExpr *>(e);
		switch (b->op) {
		case TokenType::PLUS:
		case TokenType::MINUS:
		case TokenType::STAR:
		case TokenType::SLASH:
		case TokenType::FLOOR_DIV:
		case TokenType::MOD:
			return isStaticNumeric(b->left) && isStaticNumeric(b->right);
		default:
			return false;
		}
	}
	return false;
}

// a parameter written `p: float` is a declared float: `p = 3` in the body stores 3.0, as for `let x: float` (`p: float()` and `:=` lock the type instead)
static std::shared_ptr<TypeSpec> paramSpec(const ParamSpec &p) {
	if (p.spec || p.type != ValueType::FLOAT || p.mode == CopyMode::REF)
		return p.spec;
	static const auto floatSpec = [] { auto s = std::make_shared<TypeSpec>(); s->base = ValueType::FLOAT; return s; }();
	return floatSpec;
}

std::shared_ptr<TypeSpec> ByteCodeCompiler::specOf(const string &name) {
	int arg = resolveLocal(name);
	if (arg != -1)
		return locals[arg].spec;
	auto it = globalSpecs.find(name);
	return it == globalSpecs.end() ? nullptr : it->second;
}

const Value *ByteCodeCompiler::knownGlobal(const string &name) const {
	static const Value unbuiltValue = Value::NoType();
	if (unbuilt.count(name))
		return &unbuiltValue;
	auto it = knownGlobals->vars.find(name);
	return it == knownGlobals->vars.end() ? nullptr : &it->second;
}
ByteCodeCompiler::KnownGlobals &ByteCodeCompiler::ownGlobals() {
	if (knownGlobals.use_count() > 1) {
		auto copy = std::make_shared<KnownGlobals>();
		copy->vars = knownGlobals->vars;
		knownGlobals = std::move(copy);
	}
	return *knownGlobals;
}
void ByteCodeCompiler::setKnownGlobal(const string &name, const Value &v) {
	unbuilt.erase(name);
	KnownGlobals &g = ownGlobals();
	g.vars[name] = v;
	if (g.env) {
		g.env->vars.erase(name); // the entries are const: a second definition is no assignment
		g.env->set(name, v, false, true);
	}
}
void ByteCodeCompiler::emitFunction(FuncStmt *f, bool isMethod, const vector<Stmt *> &fieldInits) {
		Chunk *funcChunk = new Chunk();
		ByteCodeCompiler subCompiler(funcChunk);
		subCompiler.isCompileOnly = this->isCompileOnly;
		subCompiler.interp = this->interp;
		subCompiler.knownGlobals = this->knownGlobals;
		subCompiler.noFold = this->noFold;
		subCompiler.unbuilt = this->unbuilt;
		subCompiler.unbuilt.insert(f->name);
		subCompiler.knownEnums = this->knownEnums;
		subCompiler.inFunction = true;
		subCompiler.globalSpecs = this->globalSpecs;
		subCompiler.sectionAccess = sectionAccess;
		subCompiler.nestedAlias = nestedAlias; // the nested functions of the enclosing functions stay visible
		subCompiler.globalLets = globalLets;
		subCompiler.freeNames = freeNames;
		vector<CaptureSpec> caps;
		if (f->hasCaptures) {
			if (isMethod)
				throw SyntaxError("A method has no capture list: its object is `self`", f->line, f->col);
			caps = resolveCaptures(f->captures, f->params, f->body, f->line, f->col);
			if (!freeNames) f->captures = caps;
		}
		lastCaptures = caps;
		{
			static int nestedSeq = 0; // every definition site gets its own keys: two functions may each define a `helper`
			vector<string> own;
			collectNestedFuncs(f->body, own);
			for (auto &n : own)
				subCompiler.nestedAlias[n] = n + "@" + f->name + "#" + std::to_string(++nestedSeq);
		}
		std::set<string> paramNames;
			for (const auto &param : f->params)
				if (!paramNames.insert(param.name).second)
					throw SyntaxError("Duplicate parameter '" + param.name + "' in function '" + f->name + "'", f->line, f->col);
			subCompiler.returnsRef = f->returnsRef;
			subCompiler.returnsConst = f->returnsConst;
		subCompiler.beginScope();
		vector<ParamSpec> actualParams;
		if (isMethod) {
			actualParams.push_back({"self", CopyMode::SHALLOW, ValueType::NOTYPE,
				nullptr, nullptr, false, false, false});
			actualParams.push_back({"obj", CopyMode::SHALLOW, ValueType::NOTYPE,
				nullptr, nullptr, false, false, false});
		}
		for (const auto &param : f->params)
			actualParams.push_back(param);
		if (!f->hasCaptures && f->typeParams.empty() && !f->isCached && !f->returnsRef && !getenv("YMM_NO_READONLY_ARGS"))
			rop::markReadOnlyParams(actualParams, f->body);
		for (size_t pi = 0; pi < actualParams.size(); pi++) {
			auto &param = actualParams[pi];
			if (param.defaultValue != nullptr) {
				param.defaultChunk = new Chunk();
				ByteCodeCompiler subCompilerDef(param.defaultChunk);
				subCompilerDef.isCompileOnly = this->isCompileOnly;
				subCompilerDef.interp = this->interp;
				subCompilerDef.knownGlobals = this->knownGlobals;
				subCompilerDef.unbuilt = this->unbuilt;
				subCompilerDef.noFold = this->noFold;
				subCompilerDef.nestedAlias = nestedAlias; // `f(g = helper)`: a nested function is visible in a default too
				for (size_t j = 0; j < pi; j++) // earlier parameters are visible to a default value
					subCompilerDef.addLocal(actualParams[j].name);
				subCompilerDef.compile(param.defaultValue);
				subCompilerDef.emitByte(OpCode::OP_RETURN, f->line, f->col);
			}
		}
		for (const auto &param : actualParams) {
			subCompiler.addLocal(param.name);
			subCompiler.locals.back().spec = paramSpec(param);
			if ((param.type == ValueType::INT || param.type == ValueType::FLOAT) && !param.spec && param.mode != CopyMode::REF) {
				subCompiler.locals.back().hasKnownType = true; // a typed param is locked to its type
				subCompiler.locals.back().knownType = param.type;
			}
		}
		for (const auto &c : caps) // captured values sit in the slots after the parameters (the call pushes them)
			subCompiler.addLocal(c.name);
		subCompiler.sectionAccess = AccessLevel::PUBLIC; // body-level fields already carry their section's access
		for (auto *init : fieldInits)
			subCompiler.compileStmt(init);
		subCompiler.sectionAccess = sectionAccess;
		for (auto bodyStmt : f->body)
			subCompiler.compileStmt(bodyStmt);
		subCompiler.emitByte(OpCode::OP_NOTYPE, f->line, f->col);
		subCompiler.emitByte(OpCode::OP_RETURN, f->line, f->col);
		auto *funcObj = new FunctionObject(
			actualParams, f->returnType, f->defaultRetArgs, f->returnsConst,
			f->body, nullptr, f->isCached, funcChunk, f->returnsRef);
		funcObj->returnSpec = f->returnSpec;
		funcObj->captureSlots = (int)caps.size();
		funcObj->usesSelf = isMethod && subCompiler.usedSelf;
		for (auto *retArg : f->defaultRetArgs) {
			Chunk *retChunk = new Chunk();
			ByteCodeCompiler retCompiler(retChunk);
			retCompiler.isCompileOnly = this->isCompileOnly;
			retCompiler.interp = this->interp;
			retCompiler.nestedAlias = nestedAlias;
			retCompiler.compile(retArg);
			retCompiler.emitByte(OpCode::OP_RETURN, f->line, f->col);
			funcObj->defaultRetChunks.push_back(retChunk);
		}
		funcObj->name = f->name;
		Value funcVal;
		funcVal.type = ValueType::FUNCTION;
#ifdef VM_DEBUG_MODE
		if (DEBUGGER_MODE_IS_ENABLED)
			funcVal.__DEBUGGING__NAME__ = funcObj->name;
#endif
		funcVal.ref = std::shared_ptr<HeapObject>(funcObj);
		emitConstant(funcVal, f->line, f->col);
		// a function that defines another one is never run at compile time: the definition would land in the throw-away VM
		// (a nested function is visible to the rest of the program once the outer function has run)
		if (!isMethod && caps.empty() && !noFold.count(f->name) && !definesNested(f->body) && !nestedAlias.count(f->name)) {
			subCompiler.knownGlobals.reset(); // the body is compiled: nobody else reads the table, it is changed in place
			setKnownGlobal(f->name, funcVal);
		}
	}
