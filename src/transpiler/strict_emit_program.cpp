// Emitter driver: `run`, hook / destructor checks, class emission, top-level statements, captures, parameters, `emitFunc`; the public entry points.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"
#include "../strict_walk.hpp"
#include <regex>

int gIntOverflow = 0;
bool gFxRelease = false; // `--release`: fixed-width arithmetic wraps (YS_FX_RELEASE in the generated file)


namespace ysemit {
static bool vecReturnsOwned(FuncStmt *f);

// `new_X`; `new_X_<i>` for one of several constructors, and for a class `X_<digits>` (it would read as the i-th constructor of a class `X`)
static std::string factoryName(const std::string &cls, size_t i, size_t n) {
	size_t e = cls.find_last_not_of("0123456789");
	bool numbered = e != std::string::npos && e + 1 < cls.size() && cls[e] == '_';
	return "new_" + cls + (n > 1 || numbered ? "_" + std::to_string(i) : "");
}

// adds `add` to every line number of a statement, after taking out what an earlier call added
static void moveLines(const std::vector<Stmt *> &ss, int add) {
	auto at = [&](int &line) { line %= 1000000; if (line > 0) line += add; };
	std::function<void(Expr *)> ex;
	std::function<void(const std::vector<Stmt *> &)> body;
	auto params = [&](std::vector<ParamSpec> &ps) { for (auto &p : ps) { at(p.line); if (p.defaultValue) sw::visit(p.defaultValue, ex); } };
	ex = [&](Expr *x) {
		at(x->line);
		if (x->type == ExprType::LAMBDA) { auto *l = static_cast<LambdaExpr *>(x); params(l->params); body(l->body); }
	};
	body = [&](const std::vector<Stmt *> &b) {
		sw::visitStmts(b, [&](Stmt *s) {
			at(s->line);
			if (s->type == StmtType::FUNC) { auto *f = static_cast<FuncStmt *>(s); at(f->nameLine); params(f->params); body(f->body); }
			else if (s->type == StmtType::CLASS) for (auto *b2 : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->privateBody, &static_cast<ClassStmt *>(s)->protectedBody}) body(*b2);
			else if (s->type == StmtType::LET) at(static_cast<LetStmt *>(s)->eqLine);
			else if (s->type == StmtType::MULTI_LET) at(static_cast<MultiLetStmt *>(s)->eqLine);
			else if (s->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(s)->catches) at(c.line);
		}, ex);
	};
	body(ss);
}
// `path`: the import that brought the statement ("": the program itself); an instance of an imported generic belongs to the file of the generic
void Emitter::stampFile(Stmt *st, const std::string &path) {
		std::string from = path;
		if (st->type == StmtType::CLASS && !static_cast<ClassStmt *>(st)->genericFile.empty()) from = static_cast<ClassStmt *>(st)->genericFile;
		if (st->type == StmtType::FUNC && !static_cast<FuncStmt *>(st)->genericFile.empty()) from = static_cast<FuncStmt *>(st)->genericFile;
		if (from.empty()) return;
		const std::string name = std::filesystem::path(from).filename().string();
		size_t n = std::find(fileNames.begin(), fileNames.end(), name) - fileNames.begin();
		if (n == fileNames.size()) fileNames.push_back(name);
		if (n > 2000) unsup("more than 2000 imported files", st->line, st->col);
		moveLines({st}, (int)n * 1000000);
		stamped.push_back(st);
	}
Emitter::~Emitter() { moveLines(stamped, 0); } // the tree goes on to the other backend when this one refuses the program

bool Emitter::run(const std::vector<Stmt *> &program0, const std::string &script, std::string &cpp) {
		{ static Emitter *self; self = this; gXferOk = [](TypeP t) { return self->xferTypeOk(t); }; }
		gUserClasses.clear();
		gClassParents.clear();
		gEnumKind.clear();
		gMonoDisplay.clear();
		for (Stmt *t : program0) {
			if (t && t->type == StmtType::CLASS) // the method instances of a generic method (`map_str`) are shown as the method the program wrote (`map`)
				for (auto *body : {&static_cast<ClassStmt *>(t)->publicBody, &static_cast<ClassStmt *>(t)->privateBody, &static_cast<ClassStmt *>(t)->protectedBody})
					for (Stmt *m : *body)
						if (m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->genericOrigin.empty()) gMonoDisplay[static_cast<FuncStmt *>(m)->name] = static_cast<FuncStmt *>(m)->genericOrigin;
			if (t && t->type == StmtType::CLASS && !static_cast<ClassStmt *>(t)->genericOrigin.empty()) gMonoDisplay[static_cast<ClassStmt *>(t)->name] = static_cast<ClassStmt *>(t)->genericOrigin;
			if (t && t->type == StmtType::FUNC && !static_cast<FuncStmt *>(t)->genericOrigin.empty()) gMonoDisplay[static_cast<FuncStmt *>(t)->name] = static_cast<FuncStmt *>(t)->genericOrigin;
		}
		prog0 = &program0;
		ffiPrepare(program0);
		push(); // globals
		{ // LT3: a top-level `let g : int = 6` after `let g : int = 5` of the file is the same name bound again (the functions read the latest value): an assignment, when both are plain scalars of one type
			std::map<std::string, LetStmt *> firstLet;
			auto &p0 = const_cast<std::vector<Stmt *> &>(program0);
			for (size_t i = 0; i < p0.size(); i++) {
				if (p0[i]->type != StmtType::LET) continue;
				auto *l = static_cast<LetStmt *>(p0[i]);
				auto it = firstLet.find(l->name);
				if (it == firstLet.end()) { firstLet[l->name] = l; continue; }
				LetStmt *f = it->second;
				K k = kindOf(l->sty);
				if (l->isConst || f->isConst || !l->value || !l->sty || !f->sty || l->asNarrow || f->asNarrow || l->sty->str() != f->sty->str() || !(k == K::I || k == K::F || k == K::B || k == K::S) || bigT(l->sty) || l->isLocked != f->isLocked || (l->spec != nullptr) != (f->spec != nullptr)) continue;
				auto *tv = new VarExpr(l->name);
				tv->sty = l->sty; tv->line = l->line; tv->col = l->col;
				auto *as = new AssignStmt(tv, TokenType::ASSIGN, l->value);
				as->line = l->line; as->col = l->col;
				p0[i] = as;
				topRebind.insert(as);
			}
		}
		loadModules(program0, 0, 0);
		if (!cycHit && !badHit) { // a method named __parents__: the VM refuses it when the class is defined, before main runs
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			for (Stmt *st : program0) {
				if (st->type != StmtType::CLASS) continue;
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body)
						if (m->type == StmtType::FUNC && static_cast<FuncStmt *>(m)->name == "__parents__") {
							if (!plain(program0) || !mods.empty()) unsup("a method named __parents__ in a program whose files run statements first", m->line, m->col);
							cpp = "// Auto generated by y-- strict native backend (reserved method name)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"NameError\", " + quote("'__parents__' is a reserved name (it reads the class's reflection property) and cannot be a method of '" + c->name + "'") + ", " + std::to_string(c->line) + ", 0); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
							return true;
						}
			}
		}
		if (badHit && !cycHit) { // the imports before it ran fine and the file does not parse: the program is the error
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			bool ok = plain(program0);
			for (auto &m : mods) ok = ok && plain(m.program);
			if (!ok) unsup("import of " + badLib + " (a file that does not parse) in a program whose files run statements first", badLine, badCol);
			cpp = "// Auto generated by y-- strict native backend (import of a file with a syntax error)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::import_syntax_error(" + quote(badHit->file) + ", " + quote(badHit->source) + ", " + std::to_string(badLine) + ", " + std::to_string(badCol) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
			return true;
		}
		if (badHit) unsup("import of " + badLib + " (a file that does not parse) together with a cycle", badLine, badCol);
		if (cycHit) { // nothing but declarations ran before the cycle: the program is the error
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			bool ok = plain(program0);
			for (auto &m : mods) ok = ok && plain(m.program);
			if (!ok) unsup("circular import in a program whose files run statements before the cycle", cycLine, cycCol);
			cpp = "// Auto generated by y-- strict native backend (circular import)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"CircularImportError\", " + quote("Circular import detected: " + cycLib) + ", " + std::to_string(cycLine) + ", " + std::to_string(cycCol) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
			return true;
		}
		{ // the VM binds an imported variable to a COPY of its value taken at import time: the module keeps its own (renamed `name__ymod<id>`), the file gets `let name : T = name__ymod<id>` after the import
			auto &p0 = const_cast<std::vector<Stmt *> &>(program0);
			std::map<std::string, int> impCount; // imports of each module, in any scope, by the file and the modules
			auto cnt = [&](const std::vector<Stmt *> &prog) {
				auto sf = [&](Stmt *x) { if (x->type == StmtType::IMPORT) impCount[static_cast<ImportStmt *>(x)->libName]++; };
				for (Stmt *st : prog) {
					if (st->type == StmtType::IMPORT) sf(st);
					else if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, [](Expr *) {});
					else if (st->type == StmtType::CLASS) {
						auto *c = static_cast<ClassStmt *>(st);
						for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(ms)->body, sf, [](Expr *) {});
					}
				}
			};
			cnt(program0);
			for (auto &o : mods) cnt(o.program);
			std::set<std::string> declared;
			for (Stmt *st : program0) {
				if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared.insert(n);
				else if (st->type == StmtType::FUNC) declared.insert(static_cast<FuncStmt *>(st)->name);
				else if (st->type == StmtType::CLASS) declared.insert(static_cast<ClassStmt *>(st)->name);
			}
			for (size_t i = 0; i < p0.size(); i++) {
				if (p0[i]->type != StmtType::IMPORT) continue;
				auto *im = static_cast<ImportStmt *>(p0[i]);
				auto mi = modId.find(im->libName);
				if (mi == modId.end() || mi->second < 0 || impCount[im->libName] != 1) continue;
				ModInfo &m = mods[mi->second];
				std::set<std::string> names(im->symbols.begin(), im->symbols.end());
				bool star = names.count("*") > 0;
				std::vector<Stmt *> adds;
				std::vector<LetStmt *> vars;
				for (Stmt *st : m.program) {
					if (st->type != StmtType::LET) continue;
					auto *l = static_cast<LetStmt *>(st);
					if (l->isConst || !(star || names.count(l->name))) continue;
					K k = kindOf(l->sty);
					if (!(k == K::I || k == K::F || k == K::B || k == K::S) || bigT(l->sty) || declared.count(l->name)) continue; // another shape stays refused by fileImport
					vars.push_back(l);
				}
				for (LetStmt *l : vars) {
					const std::string n = l->name;
					renameModuleVar(m, n, program0, true);
					auto *ve = new VarExpr(l->name);
					ve->sty = l->sty; ve->line = im->line; ve->col = im->col;
					auto *nl = new LetStmt(n, ve, false, l->isLocked, l->access);
					nl->spec = l->spec; nl->sty = l->sty; nl->line = im->line; nl->col = im->col;
					adds.push_back(nl);
					splitVars.insert(l);
				}
				p0.insert(p0.begin() + i + 1, adds.begin(), adds.end());
				i += adds.size();
			}
		}
		std::vector<Stmt *> program = program0; // the file's statements, then every module's: one C++ unit
		{
			std::set<std::string> seen;
			auto note = [&](const std::string &n, Stmt *st) { if (!seen.insert(n).second) unsup("name '" + n + "' declared by the file and a module (or two modules)", st->line, st->col); };
			// `Stack[int]` in two files is one class made from one declaration: the second copy is left out
			std::map<std::string, std::pair<std::string, ClassStmt *>> made; // the instance -> where it and its members are written, the copy that is kept
			std::map<const FuncStmt *, FuncStmt *> kept; // a method of a copy that is left out -> the one that is kept
			auto again = [&](Stmt *st) {
				if (st->type != StmtType::CLASS || static_cast<ClassStmt *>(st)->genericOrigin.empty()) return false;
				auto *c = static_cast<ClassStmt *>(st);
				std::string at = c->genericOrigin + " " + std::to_string(c->line) + ":" + std::to_string(c->col);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) at += (ms->type == StmtType::FUNC ? " " + static_cast<FuncStmt *>(ms)->name : " .") + " " + std::to_string(ms->line) + ":" + std::to_string(ms->col);
				auto f = made.emplace(c->name, std::make_pair(at, c));
				if (f.second || f.first->second.first != at) return false;
				ClassStmt *k = f.first->second.second;
				const std::vector<Stmt *> *from[] = {&c->publicBody, &c->privateBody, &c->protectedBody}, *to[] = {&k->publicBody, &k->privateBody, &k->protectedBody};
				for (int b = 0; b < 3; b++)
					for (size_t i = 0; i < from[b]->size() && i < to[b]->size(); i++)
						if ((*from[b])[i]->type == StmtType::FUNC && (*to[b])[i]->type == StmtType::FUNC) kept[static_cast<FuncStmt *>((*from[b])[i])] = static_cast<FuncStmt *>((*to[b])[i]);
				return true;
			};
			for (Stmt *st : program0) {
				again(st);
				if (st->type == StmtType::CLASS) note(static_cast<ClassStmt *>(st)->name, st);
				else if (st->type == StmtType::LET) note(static_cast<LetStmt *>(st)->name, st);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) note(n, st);
			}
			for (auto &m : mods) {
				// LT2: a variable of the module that has the name of one of the file's (the VM keeps them apart): renamed inside the module, `name__ymod<id>`
				for (Stmt *st : m.program)
					if (st->type == StmtType::LET && seen.count(static_cast<LetStmt *>(st)->name)) renameModuleVar(m, static_cast<LetStmt *>(st)->name, program0);
				for (Stmt *st : m.program) {
					if (again(st)) continue;
					if (st->type == StmtType::CLASS) note(static_cast<ClassStmt *>(st)->name, st);
					else if (st->type == StmtType::LET) note(static_cast<LetStmt *>(st)->name, st);
					else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) note(n, st);
					else if (st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == "main") unsup("module with a main function", st->line, st->col);
					program.push_back(st);
					stampFile(st, m.path);
				}
			}
			for (Stmt *st : program0) stampFile(st, "");
			if (!kept.empty()) { // every call goes to the copy that is kept
				auto point = [&](Expr *x) {
					if (!x->res || !x->res->decl) return;
					auto k = kept.find(x->res->decl);
					if (k != kept.end()) const_cast<Resolved *>(x->res)->decl = k->second;
				};
				auto none = [](Stmt *) {};
				for (Stmt *st : program) {
					if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, none, point);
					else if (st->type == StmtType::CLASS) {
						auto *c = static_cast<ClassStmt *>(st);
						for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
							for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(ms)->body, none, point); else visitStmts({ms}, none, point);
					} else visitStmts({st}, none, point);
				}
			}
		}
		dropUnusedMethods(program);
		collectClasses(program);
		stackFields(program);
		sinkInits(program); // (after collectClasses: the kind of a list of objects needs the class names)
		computeValueClasses(program); // (before any C++ type name is made)
		computeMessageTuples(program);
		computeBoxed(program);
		computeTO(program);
		computeConstTags(program);
		computeFieldConst(program);
		computeNarrowConst(program);
		checkConstFlows(program);
		computeConstLeaks();
		computeSO(program);
		computeKeepOpt(program);
		progPtr = &program;
		computeRisky(program);
		computeConsts(program);
		computeStrFrozen(program);
		checkStrCells(program);
		checkLibHeld(program);
		lateCells();
		checkConstAlias(program);
		computeBinds(program);
		std::vector<FuncStmt *> funcs;
		for (Stmt *s : program) {
			if (s->type == StmtType::FUNC) funcs.push_back(static_cast<FuncStmt *>(s));
		}
		hoistNested(program, funcs);
		{ // LT2: function rebinding
			std::map<std::string, int> fcount;
			for (FuncStmt *f : funcs) fcount[f->name]++;
			std::set<std::string> cand;
			auto scanA = [&](const std::vector<Stmt *> &body) {
				visitStmts(body, [&](Stmt *st) {
					if (st->type != StmtType::ASSIGN) return;
					auto *as = static_cast<AssignStmt *>(st);
					if (as->op == TokenType::ASSIGN && as->target->type == ExprType::VAR && as->target->sty && as->target->sty->k == TK::Func && fcount.count(static_cast<VarExpr *>(as->target)->name)) cand.insert(static_cast<VarExpr *>(as->target)->name);
				}, [](Expr *) {});
			};
			for (FuncStmt *f : funcs) scanA(f->body);
			for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanA(f->body);
			for (Stmt *st : program) // a top-level assignment: the VM runs it before later definitions exist
				if (st->type != StmtType::FUNC && st->type != StmtType::CLASS)
					visitStmt(st, [&](Stmt *x) { if (x->type == StmtType::ASSIGN && static_cast<AssignStmt *>(x)->target->type == ExprType::VAR) cand.erase(static_cast<VarExpr *>(static_cast<AssignStmt *>(x)->target)->name); }, [](Expr *) {});
			for (const std::string &n : cand) {
				FuncStmt *fd = nullptr;
				for (FuncStmt *f : funcs) if (f->name == n) fd = f;
				bool ok = fcount[n] == 1 && fd && !fd->isCached && fd->sty && kindOf(fd->sty) == K::FN;
				auto plain = [&](TypeP t) { K k = kindOf(t); return (k == K::I || k == K::F || k == K::B || k == K::S) && !bigT(t); };
				if (ok) for (auto &p : fd->params) if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || p.defaultValue || !plain(p.sty)) ok = false;
				if (ok && !(plain(fd->retSty) || kindOf(fd->retSty) == K::N)) ok = false;
				if (ok) rebound.insert(n);
			}
		}
		{
			auto scanW = [&](const std::vector<Stmt *> &body) {
				visitStmts(body, [&](Stmt *st) {
					if (st->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(st)->catches) { if (c.types.empty()) catchNames.insert("Error"); for (auto &n : c.types) catchNames.insert(n); }
					if (st->type != StmtType::THROW) return;
					auto *t = static_cast<ThrowStmt *>(st);
					if (!t->errorType.empty() ? isWarnName(t->errorType) : (t->message && t->message->sty && classOfType(t->message->sty) && isWarnName(classOfType(t->message->sty)->name))) anyWarnThrow = true;
				}, [](Expr *) {});
			};
			scanW(program);
			for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanW(f->body);
			for (FuncStmt *f : funcs) scanW(f->body);
		}
		computeWeak();
		checkDestructors(program, funcs);
		checkHooks(program, funcs);
		checkRefHooks(program, funcs);
		// S15 n23 / n24: the VM defines the top level in order. A function used as a value before its `define` is a NameError there; a name imported from a library and then
		// defined by the file is a type-lock error. Neither is matched.
		{
			std::map<std::string, int> defLine;
			std::set<std::string> imported;
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC) defLine[static_cast<FuncStmt *>(st)->name] = st->line;
				else if (st->type == StmtType::IMPORT && static_cast<ImportStmt *>(st)->libName.find(".ymm") == std::string::npos) for (auto &sy : static_cast<ImportStmt *>(st)->symbols) imported.insert(sy);
			}
			// the VM raises the type-lock error when the definition runs; only declarations came before, so the program is that error
			auto locked = [&](const std::string &n, Stmt *st) {
				bool plain = mods.empty();
				for (Stmt *x : program0) {
					if (x == st) break;
					if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) plain = false;
				}
				if (!plain) unsup("a name imported from a library and defined by the file", st->line, st->col);
				cpp = "// Auto generated by y-- strict native backend (a name imported from a library and defined by the file)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"RuntimeError\", " + quote("Type mismatch: variable '" + n + "' is type-locked.") + ", " + std::to_string(st->line) + ", " + std::to_string(st->col) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
				return true;
			};
			// 8G: a method defined twice with the same parameters in one class: the VM raises NameError when the class is defined; only declarations came before, so the program is that error
			for (Stmt *st : program) {
				if (st->type != StmtType::CLASS) continue;
				auto *cs = static_cast<ClassStmt *>(st);
				std::set<std::string> seenSig;
				for (auto *body : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *m : *body) {
						if (m->type != StmtType::FUNC) continue;
						auto *mf = static_cast<FuncStmt *>(m);
						if (mf->name == "__construct__" || seenSig.insert(sigKey(mf)).second) continue;
						bool plain = mods.empty();
						for (Stmt *x : program0) {
							if (x == st) break;
							if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) plain = false;
						}
						if (!plain) break;
						cpp = "// Auto generated by y-- strict native backend (a method defined twice in one class)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"NameError\", " + quote("Method '" + mf->name + "' of '" + cs->name + "' is already defined with the same parameters") + ", " + std::to_string(st->line) + ", " + std::to_string(st->col) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
						return true;
					}
			}
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC && imported.count(static_cast<FuncStmt *>(st)->name)) return locked(static_cast<FuncStmt *>(st)->name, st);
				if (st->type == StmtType::CLASS && imported.count(static_cast<ClassStmt *>(st)->name)) return locked(static_cast<ClassStmt *>(st)->name, st);
				if (st->type == StmtType::LET) {
					auto *l = static_cast<LetStmt *>(st);
					if (imported.count(l->name)) unsup("a name imported from a library and defined by the file", st->line, st->col);
					visit(l->value, [&](Expr *x) {
						if (x->type == ExprType::VAR && defLine.count(static_cast<VarExpr *>(x)->name) && defLine[static_cast<VarExpr *>(x)->name] > st->line) unsup("a function used as a value before its definition (the VM raises NameError)", x->line, x->col);
					});
				}
			}
		}
		std::map<std::string, int> counts;
		for (FuncStmt *f : funcs) {
			FnInfo fi;
			fi.f = f;
			fi.cpp = FNC(f->name, counts[f->name]++);
			fi.ret = kindOf(f->retSty);
			if (tupRes(f->retSty) && !f->isCached) fi.ret = K::TR;
			if (fi.ret == K::TL || (fi.ret == K::VC && !vecReturnsOwned(f))) unsup("vector or list-tuple result", f->line, f->col);
			fi.retTy = f->retSty;
			if (f->name == "main") {
				// S16: `main(args: list[...])`: the VM passes the list of the script's own arguments, empty when the program runs without any
				mainF = f;
				hasMain = true;
			}
			if (fi.ret == K::X || (fi.ret == K::TO && f->isCached) || objKeyed(f->retSty)) unsup("function result type " + (f->retSty ? f->retSty->str() : std::string("?")) + " of " + f->name, f->line, f->col);
			prepFn(fi);
			fns[f] = fi;
		}
		// methods and constructors
		std::map<std::string, std::vector<std::pair<CInfo *, FuncStmt *>>> bySig;
		for (CInfo *ci : classOrder) {
			int ctorIdx = 0;
			for (FuncStmt *f : ci->methods) {
				FnInfo fi;
				fi.f = f;
				fi.cls = ci;
				fi.isCtor = f->name == "__construct__";
				if (fi.isCtor) {
					fi.cpp = "ctor_" + std::to_string(ctorIdx++);
					fi.ret = K::N;
				} else {
					std::string k = sigKey(f);
					if (!sigIds.count(k)) { int n = (int)sigIds.size(); sigIds[k] = n; }
					fi.cpp = MNC(f->name, sigIds[k]);
					fi.ret = kindOf(f->retSty);
			if (tupRes(f->retSty) && !f->isCached) fi.ret = K::TR;
			if (fi.ret == K::TL || (fi.ret == K::VC && !vecReturnsOwned(f))) unsup("vector or list-tuple result", f->line, f->col);
					fi.retTy = f->retSty;
					if (fi.ret == K::X || (fi.ret == K::TO && f->isCached) || objKeyed(f->retSty)) unsup("method result type " + (f->retSty ? f->retSty->str() : std::string("?")), f->line, f->col);
					// N1 (D196): a method returning a dict is native: the VM folds a call with constant arguments only for a plain function (compiler.cpp `!isMethod`), so no method result is re-inserted
					for (auto &prev : bySig[k]) if (prev.first == ci && prev.second->name == f->name) unsup("two methods named " + f->name + " with the same signature in one class (the VM keeps the last)", f->line, f->col);
					bySig[k].push_back({ci, f});
				}
				prepFn(fi);
				fns[f] = fi;
			}
		}
		for (CInfo *ci : classOrder) if (ci->fam) for (FuncStmt *f : ci->methods) if (!fns[f].isCtor) fns[f].isVirtual = true;
		checkEarlyReads();
		for (auto &kv : bySig)
			for (auto &x : kv.second)
				for (auto &y : kv.second)
					if (x.first != y.first && (isAncestor(x.first, y.first) || isAncestor(y.first, x.first))) {
						fns[x.second].isVirtual = true;
						if (x.second->retSty != y.second->retSty) {
							auto numeric = [&](TypeP t) { K k = kindOf(t); return k == K::I || k == K::F || k == K::NM; };
							if (!numeric(x.second->retSty) || !numeric(y.second->retSty)) unsup("override of " + x.second->name + " with another result type", y.second->line, y.second->col);
							// LT2: a call through the ancestor narrows the result to the ancestor's declared type; an override that answers with another numeric kind (an `int` method overridden by a
							// `float` one) would reach that narrowing as the wrong kind: only an `int | float` ancestor can take both
							bool xa = isAncestor(x.first, y.first);
							TypeP anc = xa ? x.second->retSty : y.second->retSty, desc = xa ? y.second->retSty : x.second->retSty;
							if (kindOf(anc) != K::NM && kindOf(anc) != kindOf(desc)) unsup("override of " + x.second->name + " with a result of another numeric kind than the ancestor's", y.second->line, y.second->col);
							fns[x.second].wide = fns[y.second].wide = true;
						}
					}
		sameParams();
		for (auto &kv : bySig) { // one C++ result type for every method of an override group
			bool any = false;
			for (auto &x : kv.second) any = any || fns[x.second].wide;
			if (any) for (auto &x : kv.second) fns[x.second].wide = true;
		}
		// generics v5 (5a) and v5.1: a function (an instance, or a plain function that returns a generic call) or a method of a generic class instance whose result the VM shares with a list gets a
		// cell twin (a result that is another twin's result is shared too: repeat until nothing changes). A method that hands back a field of `this` gets a reference twin.
		{
			auto twinable = [&](FuncStmt *f, FnInfo &fi) {
				return !fi.cellTwin && !fi.refTwin && riskyResults.count(f->name) && !(strFrozen && !strCallMut && f->retSty && f->retSty->k == TK::Str) && isCellKind(fi.ret) && !bigT(f->retSty) && !fi.retRef && !fi.retFld && !fi.retGlob && fi.retElem < 0 && !f->returnsRef && !f->isCached && f->ffiKey.empty() && !fi.wide && !fi.isVirtual && !fi.isCtor;
			};
			for (bool more = true; more;) {
				more = false;
				for (FuncStmt *f : funcs) {
					FnInfo &fi = fns[f];
					if (!twinable(f, fi) || (f->genericOrigin.empty() && !mods.empty())) continue;
					bool sh = false;
					BoxScope boxScope(*this, f); // D221
					visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::RETURN && twinShared(static_cast<ReturnStmt *>(st)->value)) sh = true; }, [](Expr *) {});
					if (sh) { fi.cellTwin = true; more = true; }
				}
				for (CInfo *ci : classOrder) {
					if (!ci->decl || ci->fam) continue;
					for (FuncStmt *f : ci->methods) {
						FnInfo &fi = fns[f];
						if (!twinable(f, fi)) continue;
						bool sh = false;
						BoxScope boxScope(*this, f); // D221
						visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::RETURN && twinShared(static_cast<ReturnStmt *>(st)->value)) sh = true; }, [](Expr *) {});
						if (sh) { fi.cellTwin = true; more = true; }
					}
				}
			}
			for (CInfo *ci : classOrder) {
				if (!ci->decl || ci->fam) continue;
				for (FuncStmt *f : ci->methods) {
					FnInfo &fi = fns[f];
					if (!twinable(f, fi)) continue;
					bool allFld = true, anyRet = false;
					std::set<std::string> names;
					visitStmts(f->body, [&](Stmt *st) {
						if (st->type != StmtType::RETURN) return;
						anyRet = true;
						Expr *rv = static_cast<ReturnStmt *>(st)->value;
						bool ok = rv && rv->type == ExprType::GET && static_cast<GetExpr *>(rv)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(rv)->object)->name == "self" && rv->sty && kindOf(rv->sty) == fi.ret && cppK(fi.ret, rv->sty) == cppK(fi.ret, fi.retTy);
						if (!ok) allFld = false; else names.insert(static_cast<GetExpr *>(rv)->name);
					}, [](Expr *) {});
					if (anyRet && allFld && fi.ret != K::S) { // (a string field: the VM does not edit it in place consistently, the refusal stays)
						// N1 (D196): a field that a method hands out in a shared position is a cell of its own (`ys::FCell`); the method then gets the cell twin instead of the reference twin
						fi.refTwin = true;
						for (auto &n : names) cellFieldNames.insert(n);
					}
				}
			}
			for (CInfo *ci : classOrder) {
				if (!ci->decl || ci->fam) continue;
				for (FuncStmt *f : ci->methods) {
					FnInfo &fi = fns[f];
					if (fi.refTwin && (fi.ret == K::LI || fi.ret == K::LF || fi.ret == K::LB || fi.ret == K::LX || fi.ret == K::G)) { fi.refTwin = false; fi.cellTwin = true; }
				}
			}
		}
		for (CInfo *ci : classOrder) {
			std::vector<FuncStmt *> cts = effectiveCtors(ci);
			if (cts.empty()) ci->factories[nullptr] = factoryName(ci->name, 0, 1);
			for (size_t i = 0; i < cts.size(); i++) ci->factories[cts[i]] = factoryName(ci->name, i, cts.size());
		}
		for (auto &kv : fns) kv.second.leaf = !hasCalls(kv.second.f);
		findDepths();
		std::string fwd, structs, classDefs;
		for (auto &m : mods) { // each module's top level becomes a function that runs once, when first imported
			std::string saved = top;
			top.clear();
			mainTop = &m.program; // 8L: the same order rules as the main file's initialisers (the module's top level runs when it is first imported)
			for (Stmt *s : m.program) topStmt(s);
			mainTop = nullptr;
			m.body = top;
			top = saved;
			protos += "static void ymod_" + std::to_string(m.id) + "();\n";
		}
		mainTop = &program0;
		for (Stmt *s : program0) topStmt(s);
		mainTop = nullptr;
		for (CInfo *ci : classOrder) if (refills(*ci)) refilled.insert(ci->name);
		for (CInfo *ci : classOrder) emitClass(*ci, fwd, structs, classDefs); // after the globals are declared: a method reads them
		for (FuncStmt *f : funcs) emitFuncKeep(fns[f]);
		for (size_t vi_ = 0; vi_ < pendingVariants.size(); vi_++) emitFuncKeep(fns[pendingVariants[vi_]]);
		if (!refused.empty()) { // every function that was refused: the first is the reason, the others are listed with it
			gAlsoRefused.clear();
			for (size_t ri = 1; ri < refused.size(); ri++) {
				const Unsup &r = refused[ri];
				gAlsoRefused += r.what + " at " + std::to_string(r.line % 1000000) + ":" + std::to_string(r.col) + (r.line >= 1000000 ? " (file " + fileNames[r.line / 1000000] + ")" : std::string()) + "\n";
			}
			throw refused[0];
		}
		toMode = true;
		for (size_t ti = 0; ti < toWanted.size(); ti++) emitFunc0(*toWanted[ti]); // (one asks for another while it is emitted)
		toMode = false;
		for (size_t i = 0; i < pendingExact.size(); i++) emitExact(pendingExact[i]);
		for (auto &m : mods) defs += "static void ymod_" + std::to_string(m.id) + "() {\n    static bool _done = false;\n    if (_done) return;\n    _done = true;\n" + m.body + "}\n";
		std::ostringstream o;
		o << "// Auto generated by y-- strict native backend (docs/strict-mode-log-s3.md, s5)\n" << (gFxRelease ? "#define YS_FX_RELEASE 1\n" : "") << "#include \"ylang/strict_rt.hpp\"\n#include \"ylang/strict_rt_files.hpp\"\n" << (gUsesMeth ? "#include \"ylang/strict_rt_methods.hpp\"\n" : "") << ((gUsesConc || gSpawnTicks) ? "#include \"ylang/strict_task.hpp\"\n" : "") << "#include \"ylang/strict_new.hpp\"\n\n";
		for (const std::string &n : rebound) {
			FuncStmt *fd = nullptr;
			for (FuncStmt *f : funcs) if (f->name == n) fd = f;
			auto *ve = new VarExpr(n);
			ve->sty = fd->sty;
			ve->line = fd->line; ve->col = fd->col;
			gfnDefs += "static " + cppT(fd->sty) + " gfn_" + n + " = " + namedFnValueRaw(n, ve).c + ";\n";
		}
		std::string cids;
		for (CInfo *ci : classOrder) if (!gValCls.count(ci->name)) cids += "inline const ys::ClassId ys_cid_" + ci->name + "{" + quote(dn(ci->name)) + ", [](const ys::Obj *o) { return dynamic_cast<const " + CN(ci->name) + " *>(o) != nullptr; }};\ninline const ys::ClassId *" + CN(ci->name) + "::ys_clsid() const { return &ys_cid_" + ci->name + "; }\n"; // LT8A
		for (Expr *w : markWant) if (!markDone.count(w)) unsup("a const list / dict / object that is copied where the marks of its elements cannot be set (D217)", w->line, w->col); // the VM marks the inner values of the copy
		{ // a value struct is a member of others: complete, and after the values it holds
			std::string vals;
			std::set<std::string> done;
			std::function<void(CInfo &)> put = [&](CInfo &ci) {
				if (!gValCls.count(ci.name) || !done.insert(ci.name).second) return;
				for (LetStmt *l : allFields(ci)) if (kindOf(l->sty) == K::O) put(classes[classOfType(l->sty)->name]);
				vals += valStructs[ci.name];
			};
			for (CInfo *ci : classOrder) put(*ci);
			fwd = clsDecls + vals + fwd;
		}
		o << "\002" << fwd << structs << cids << globals << "\n" << protos << gfnDefs << "\n" << classDefs << defs << "\n";
		o << "static void y_top() {\n";
		if (!dynGlobals.empty() || !objGlobals.empty() || !dtorClasses.empty() || usesLibs) {
			o << "    struct _Free { ~_Free() {" << (dtorClasses.empty() && !usesLibs ? "" : " ys::run_exit_destructors();");
			for (auto &g : dynGlobals) o << " " << g << " = ys::mk(0);";
			for (auto &g : objGlobals) o << " " << g << " = {};";
			o << " } } _free;\n";
		}
		o << top;
		if (hasMain) o << mainCall(mainF, script + ".ymm");
		gOneWorkerWhy = gUsesConc ? sharedStateOf(program0) : "";
		// `exit()` in the main program only, nothing with a destructor and no open file in a task: the other workers have nothing to finish. C called by the main program only: it stays on its thread
		const bool ownTasks = !libTasks && !gUsesThreads;
		const bool exitOk = ownTasks && !taskExit && !taskLib && dtorClasses.empty(), ffiOk = ownTasks && !taskFfi;
		if (gUsesConc && getenv("YS_WORKERS_NOTE")) fprintf(stderr, "ys: one worker because of: %s%s%s%s%s%s\n", gOneWorkerWhy.c_str(), gXferVm ? " [VM values cross tasks]" : "", taskExit ? " [a task may exit]" : "", taskFfi ? " [a task may call C]" : "", taskLib ? " [a task holds a library object]" : "", dtorClasses.empty() ? "" : " [destructors]");
		std::string files; // see fileNames
		if (fileNames.size() > 1) {
			files = "// a line number over 1,000,000 is a line of an imported file: 1,000,000 * its place in this list + the line\nstatic const char *const file_names[] = {";
			for (size_t i = 0; i < fileNames.size(); i++) files += (i ? ", " : "") + quote(fileNames[i]);
			files += "};\n";
		}
		const std::string start = "}\n\003" + files + "int main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; " + (files.empty() ? "" : "ys::set_files(file_names); ");
		if (gUsesConc) o << start << "return ys::tk::run_main(" << quote(script + ".ymm") << ", prog::y_top, " << quote(gTaskFlags + ((mtUnsafeCode(o.str()) && !exitOk) || gXferVm || !gOneWorkerWhy.empty() ? " mt-unsafe" : "") + (mtBridgeCode(o.str()) ? " mt-bridge" : "") + (usesFfi(o.str()) && !ffiOk ? " ffi" : "") + (dtorClasses.empty() ? "" : " dtors") + (gUsesThreads ? " threads" : "")) << "); }\n";
		else o << start << "return ys::run_main(" << quote(script + ".ymm") << ", prog::y_top); }\n";
		cpp = o.str();
		return true;
	}

FuncStmt *Emitter::refHookOf(const std::string &cls) {
		auto it = classes.find(cls);
		if (it == classes.end()) return nullptr;
		for (CInfo *x : it->second.mro)
			for (FuncStmt *f : x->methods) if (f->name == "__ref__") return f;
		return nullptr;
	}

// An instance of a generic class has every method of the generic: one that no code names is left out, so a method whose types have no native form (`items() -> list[tuple[K, V]]` with a class V)
// does not refuse a program that never calls it.
void Emitter::dropUnusedMethods(const std::vector<Stmt *> &program) {
	std::vector<std::pair<std::vector<Stmt *> *, FuncStmt *>> cand;
	std::set<std::string> named;
	bool reflects = false;
	std::function<void(Stmt *)> sf;
	std::function<void(Expr *)> ef = [&](Expr *x) {
		if (x->type == ExprType::GET) named.insert(static_cast<GetExpr *>(x)->name);
		else if (x->type == ExprType::METHOD_CALL) named.insert(static_cast<MethodCallExpr *>(x)->method);
		else if (x->type == ExprType::STRING) named.insert(static_cast<StringExpr *>(x)->val);
		else if (x->type == ExprType::LAMBDA) visitStmts(static_cast<LambdaExpr *>(x)->body, sf, ef);
		if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->name.find("names__") != std::string::npos) reflects = true; // the tables of a class list its methods
	};
	sf = [&](Stmt *st) { if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef); };
	for (Stmt *st : program) {
		if (st->type != StmtType::CLASS) { visitStmt(st, sf, ef); continue; }
		auto *cs = static_cast<ClassStmt *>(st);
		for (auto *body : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
			for (Stmt *m : *body) {
				if (!cs->genericOrigin.empty() && m->type == StmtType::FUNC && static_cast<FuncStmt *>(m)->name.compare(0, 2, "__") != 0) cand.push_back({body, static_cast<FuncStmt *>(m)});
				else visitStmt(m, sf, ef);
			}
	}
	for (bool grew = true; grew && !reflects;) { // a method that is kept names others
		grew = false;
		for (auto &c : cand) if (c.second && named.count(c.second->name)) { visitStmt(c.second, sf, ef); c.second = nullptr; grew = true; }
	}
	if (reflects) return;
	for (auto &c : cand) if (c.second) c.first->erase(std::remove(c.first->begin(), c.first->end(), static_cast<Stmt *>(c.second)), c.first->end());
}

void Emitter::checkRefHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		bool any = false;
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__ref__") {
					any = true;
					if (!f->params.empty()) unsup("__ref__ with parameters", f->line, f->col);
					visitStmts(f->body, [&](Stmt *st) {
						if (st->type != StmtType::RETURN) return;
						auto *r = static_cast<ReturnStmt *>(st);
						if (!r->value || r->value->type != ExprType::VAR || static_cast<VarExpr *>(r->value)->name != "self") refGeneral = true;
					}, [](Expr *) {});
					if (!f->retSty || f->retSty->k != TK::Class || f->retSty->name != ci->name) unsup("__ref__ whose result type is not its own class", f->line, f->col);
				}
		if (!any) return;
		auto hookedT = [&](TypeP t) -> bool {
			if (!t) return false;
			if (t->k == TK::Union) return classOfType(t) && refHookOf(classOfType(t)->name);
			return t->k == TK::Class && refHookOf(t->name);
		};
		// `@x` is an OwnershipExpr (let value, method argument) or a plain argument of a CALL whose mode is REF
		auto hooked = [&](Expr *e) -> bool { return e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF && hookedT(static_cast<OwnershipExpr *>(e)->expr->sty); };
		auto refArgs = [&](Expr *x, std::vector<Expr *> &out) { // the `@x` arguments of a call: the operand expressions (the key of the set is the argument expression)
			auto refParam = [&](size_t i) { return x->res && x->res->decl && i < x->res->decl->params.size() && x->res->decl->params[i].mode == CopyMode::REF && !x->res->decl->params[i].isVariadic && !x->res->decl->params[i].isKwargs; }; // an argument bound to an `@` parameter is bound by reference too: the hook runs (probed: p12)
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); for (size_t i = 0; i < c->args.size(); i++) if (((i < c->modes.size() && c->modes[i] == CopyMode::REF) || (refParam(i) && c->args[i]->type == ExprType::VAR)) && hookedT(c->args[i]->sty)) out.push_back(c->args[i]); }
			else if (x->type == ExprType::METHOD_CALL) { auto &ma = static_cast<MethodCallExpr *>(x)->args; for (size_t i = 0; i < ma.size(); i++) if (hooked(ma[i]) || (refParam(i) && ma[i]->type == ExprType::VAR && hookedT(ma[i]->sty))) out.push_back(ma[i]); }
		};
		std::set<Expr *> okRefs;
		auto operand = [&](Expr *c) { return c->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(c)->expr : c; };
		auto scanBody = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				std::vector<Expr *> cand;
				if (st->type == StmtType::LET) { Expr *v = static_cast<LetStmt *>(st)->value; if (v && hooked(v)) cand.push_back(v); }
				else if (st->type == StmtType::EXPR) {
					Expr *x = static_cast<ExprStmt *>(st)->expr;
					if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
						refArgs(x, cand);
						bool pure = x->type != ExprType::METHOD_CALL || !effectful(static_cast<MethodCallExpr *>(x)->object);
						const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
						for (Expr *a : args) if (std::find(cand.begin(), cand.end(), a) == cand.end() && effectful(a)) pure = false;
						if (!pure || refGeneral) cand.clear(); // a hook that may return another object: only `let r = @x` is native
					}
				}
				std::vector<VarExpr *> vars;
				for (Expr *c : cand) {
					Expr *o = operand(c);
					if (o->type != ExprType::VAR || static_cast<VarExpr *>(o)->name == "self" || !o->sty || o->sty->k != TK::Class) { cand.clear(); vars.clear(); break; }
					vars.push_back(static_cast<VarExpr *>(o));
				}
				for (Expr *c : cand) okRefs.insert(c);
				if (!vars.empty()) refHookStmts[st] = vars;
			}, [&](Expr *x) {
				if (hooked(x)) pendingRefs.insert(x);
				std::vector<Expr *> ra;
				refArgs(x, ra);
				for (Expr *a : ra) pendingRefs.insert(a);
			});
		};
		scanBody(program);
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanBody(f->body);
		for (FuncStmt *f : funcs) scanBody(f->body);
		for (Expr *x : pendingRefs) if (!okRefs.count(x)) unsup("`@x` of an object whose class has __ref__ outside `let r = @x` and a call statement with pure arguments", x->line, x->col);
	}

	// parameter i of method f has a default and another method of the same name and arity has a different one (all of them literals)
bool Emitter::dfltDiff(FuncStmt *f, size_t i) {
		if (i >= f->params.size() || !f->params[i].defaultValue) return false;
		auto lit = [](Expr *a) { return a && (a->type == ExprType::STRING || a->type == ExprType::NUMBER || a->type == ExprType::BOOL); };
		auto same = [](Expr *a, Expr *b) {
			if (a->type != b->type) return false;
			if (a->type == ExprType::STRING) return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
			if (a->type == ExprType::NUMBER) return static_cast<NumberExpr *>(a)->raw == static_cast<NumberExpr *>(b)->raw && static_cast<NumberExpr *>(a)->val == static_cast<NumberExpr *>(b)->val;
			return static_cast<BoolExpr *>(a)->value == static_cast<BoolExpr *>(b)->value;
		};
		bool diff = false;
		const CInfo *owner = nullptr; // only the classes of one family matter: an unrelated class with a method of the same name has its own defaults
		for (CInfo *oc : classOrder) for (FuncStmt *g : oc->methods) if (g == f) owner = oc;
		for (CInfo *oc : classOrder)
			for (FuncStmt *g : oc->methods)
				if (g != f && (!owner || classRelated(oc->name, owner->name)) && g->name == f->name && g->params.size() == f->params.size() && g->params[i].defaultValue) {
					if (!lit(g->params[i].defaultValue) || !lit(f->params[i].defaultValue)) return false;
					if (!same(g->params[i].defaultValue, f->params[i].defaultValue)) diff = true;
				}
		return diff;
	}

// N7: the lambdas that are the body of a `spawn<<..>>` / `Thread.start<<..>>` (an ordinary closure is not)
static std::set<const Expr *> spawnLambdas(const std::vector<FuncStmt *> &all) {
	std::set<const Expr *> r;
	for (FuncStmt *f : all)
		Emitter::visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type != ExprType::CALL) return;
			auto *c = static_cast<CallExpr *>(x);
			if (c->name.compare(0, 7, "__spawn") == 0 || c->name == "__thread_block")
				for (Expr *a : c->args) if (a->type == ExprType::LAMBDA) r.insert(a);
		});
	return r;
}

void Emitter::checkHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__copy__") copyClasses.insert(ci->name);
		if (copyClasses.empty()) return;
		auto bad = [&](const std::string &why, int line, int col) { unsup("__copy__ outside the matched shapes: " + why, line, col); };
		std::vector<FuncStmt *> all = funcs;
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) all.push_back(f);
		for (CInfo *ci : classOrder) {
			if (!copyClasses.count(ci->name)) continue;
			FuncStmt *h = nullptr;
			for (FuncStmt *f : ci->methods) if (f->name == "__copy__") h = f;
			if (ci->mro.size() > 1 || !ci->errRoot.empty()) bad("a class with the hook that inherits", h->line, h->col);
			for (CInfo *o : classOrder) if (o != ci && isAncestor(ci, o)) bad("a class with the hook that is inherited", h->line, h->col);
			if (!h->params.empty() || !h->retSty || (h->retSty->k != TK::None && (h->retSty->k != TK::Class || h->retSty->name != ci->name))) bad("__copy__ that does not return its own class", h->line, h->col);
		}
		for (CInfo *ci : classOrder) { // a hook that returns nothing makes the bound variable None (ch10/copy5): only a `let` / `=` to a variable is modelled (the variable may then be null)
			if (!copyClasses.count(ci->name)) continue;
			for (FuncStmt *f : ci->methods) if (f->name == "__copy__" && f->retSty && f->retSty->k == TK::None) copyNone.insert(ci->name);
		}
		auto mark = [&](Expr *v, const char *site) {
			if (!v || !hookedT(v->sty)) return;
			if (!copyNone.empty() && v->sty->k == TK::Class && copyNone.count(v->sty->name) && std::string(site) != "a let" && std::string(site) != "an assignment") bad(std::string("an object whose hook returns nothing bound by ") + site, v->line, v->col);
			switch (v->type) {
			case ExprType::VAR: if (static_cast<VarExpr *>(v)->name == "self" || static_cast<VarExpr *>(v)->name == "None") bad(std::string("`self` bound by ") + site, v->line, v->col); hookAt[v] = 1; break;
			case ExprType::GET: case ExprType::INDEX: hookAt[v] = 1; break;
			case ExprType::CALL: case ExprType::METHOD_CALL: hookAt[v] = 2; break;
			case ExprType::OWNERSHIP:
				break; // `$x`: the copy is a fresh object; `@x`: a reference, no hook runs (probed: copy2)
			case ExprType::INC_DEC: if (static_cast<IncDecExpr *>(v)->isPrefix) hookAt[v] = 1; break; // `++c` is the variable itself (held: the hook runs); `c++` is the old value, made without it (probed: inc4)
			default: bad(std::string("an object of this form bound by ") + site, v->line, v->col);
			}
		};
		auto callArgs = [&](Expr *x, const std::vector<Expr *> &args, const std::vector<CopyMode> *modes) {
			bool any = false;
			for (Expr *a : args) if (a && a->sty && hookMentions(a->sty)) any = true;
			if (!any) return;
			const Resolved *r = x->res;
			if (r && r->kind == Resolved::Builtin) return; // println(x) and the like bind nothing
			bool user = r && (r->kind == Resolved::UserFunction || r->kind == Resolved::Method || r->kind == Resolved::Constructor || r->kind == Resolved::StaticMethod);
			if (!user || !r->decl) bad("an object with the hook passed to a built-in, a function value or a constructor without a body", x->line, x->col);
			const FuncStmt *d = r->decl;
			for (size_t i = 0; i < args.size(); i++) {
				Expr *a = args[i];
				if (!a->sty || !hookMentions(a->sty)) continue;
				if (i < d->params.size() && d->params[i].mode == CopyMode::REF && !d->params[i].isVariadic && !d->params[i].isKwargs) continue; // an `@` parameter binds the argument itself: no hook (probed: p12)
				if (i >= d->params.size() || d->params[i].isVariadic || d->params[i].isKwargs || d->params[i].mode != CopyMode::SHALLOW) bad("an object with the hook passed to a parameter that is variadic, `@` or `$`", a->line, a->col);
				if (modes && i < modes->size() && (*modes)[i] == CopyMode::REF) continue; // `f(@x)`: no hook runs
				if (r->kind == Resolved::Constructor) { // rule of 2026-12-15 (VM): a fresh object passed to a constructor is bound as it is (ys::hk_fresh), a held one is copied
					if (a->type == ExprType::OWNERSHIP) bad("a `$` argument of an object with the hook to a constructor", a->line, a->col);
					mark(a, "a constructor argument");
					continue;
				}
				mark(a, "an argument");
			}
		};
		// N7: what a task boundary does with an object that has the hook is done by ys::xfer (the hook runs there, once, as the VM): the arguments of `spawn f(x)`, of `send` / `try_send` / `Mutex` and of a
		// select send case bind nothing by themselves, and the body of a `spawn<<..>>` is not an ordinary closure (its by-value captures are copied by the spawner, hooked objects with `hk_held` first)
		const std::set<const Expr *> spawnLams = spawnLambdas(all);
		auto concCall = [&](Expr *x) {
			if (x->type == ExprType::CALL) { const std::string &n = static_cast<CallExpr *>(x)->name; return n.compare(0, 7, "__spawn") == 0 || n == "__thread_block" || n == "Channel" || n == "Mutex" || n == "RwLock"; }
			if (x->type != ExprType::METHOD_CALL) return false;
			auto *m = static_cast<MethodCallExpr *>(x);
			TypeP ot = m->object ? m->object->sty : nullptr;
			if (ot && ot->k == TK::Class && (ot->name == "channel" || ot->name == "mutex" || ot->name == "rwlock" || ot->name == "selecth" || ot->name == "atomic")) return true;
			return m->object && m->object->type == ExprType::VAR && (static_cast<VarExpr *>(m->object)->name == "Thread" || static_cast<VarExpr *>(m->object)->name == "Task") && !ot;
		};
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::LET: mark(static_cast<LetStmt *>(st)->value, "a let"); break;
				case StmtType::MULTI_LET: for (Expr *v : static_cast<MultiLetStmt *>(st)->values) if (v && v->sty && hookMentions(v->sty)) bad("a multiple let of an object with the hook", st->line, st->col); break;
				case StmtType::ASSIGN: {
					auto *a = static_cast<AssignStmt *>(st);
					if (!a->value || !a->value->sty || !hookMentions(a->value->sty)) break;
					if (a->target->type != ExprType::VAR || a->op != TokenType::ASSIGN) bad("a store of an object with the hook into a field or an element", st->line, st->col);
					mark(a->value, "an assignment");
					break;
				}
				case StmtType::MULTI_ASSIGN: for (Expr *v : static_cast<MultiAssignStmt *>(st)->values) if (v && v->sty && hookMentions(v->sty)) bad("a multiple assignment of an object with the hook", st->line, st->col); break;
				case StmtType::FOR_EACH: {
					auto *fe = static_cast<ForEachStmt *>(st);
					bool h = false;
					for (auto *vs : fe->varStys) if (vs && hookMentions(vs)) h = true;
					if (!h) break;
					if (fe->loopVars.size() != 1 || (!fe->isRef.empty() && fe->isRef[0]) || fe->collections.size() != 1 || fe->collections[0]->type != ExprType::VAR) bad("a loop over objects with the hook other than `for x in list_variable`", st->line, st->col);
					hookAt[fe->collections[0]] = 3; // a marker: the loop variable binds with ys::hk_held (the emitter reads it from the loop)
					break;
				}
				default: break;
				}
			}, [&](Expr *x) {
				if (concCall(x)) return;
				if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); callArgs(x, c->args, &c->modes); }
				else if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); callArgs(x, m->args, nullptr); }
				else if (x->type == ExprType::LAMBDA && spawnLams.count(x)) {}
				else if (x->type == ExprType::LAMBDA) bad("a lambda in a file with __copy__", x->line, x->col);
				else if (x->type == ExprType::COMPREHENSION && x->sty && hookMentions(x->sty)) bad("a comprehension over objects with the hook", x->line, x->col);
			});
		(void)program;
	}

void Emitter::computeWeak() {
	std::set<std::string> targets;
	for (CInfo *ci : classOrder)
		for (LetStmt *l : allFields(*ci))
			if (l->isWeak) {
				const SType *c = l->sty ? classOfType(l->sty) : nullptr;
				if (!c || !classes.count(c->name)) unsup("weak field of a type that is not a class", l->line, l->col);
				CInfo &t = classes.at(c->name);
				if (t.fam) unsup("weak field that points at a class of a multiple-inheritance family", l->line, l->col);
				for (CInfo *x : classOrder) if (x == &t || isAncestor(&t, x)) targets.insert(x->name); // the class and every subclass can be the object
				targets.insert(t.name);
			}
	for (const std::string &n : targets) {
		CInfo &c = classes.at(n);
		bool top = true;
		for (CInfo *x : c.mro) if (x != &c && targets.count(x->name)) top = false;
		if (top) weakAnchors.insert(n);
		weakFamily.insert(n);
	}
}

void Emitter::checkDestructors(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		std::vector<CInfo *> ds;
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__destruct__") ds.push_back(ci);
		if (ds.empty()) return;
		for (CInfo *c : ds) dtorClasses.insert(c->name);
		FuncStmt *dt0 = nullptr;
		for (FuncStmt *f : ds[0]->methods) if (f->name == "__destruct__") dt0 = f;
		auto bad = [&](const std::string &why, int line, int col) { unsup("__destruct__ outside the matched shapes: " + why, line, col); };
		if (!mods.empty()) bad("a file with imports of strict modules", dt0->line, dt0->col);
		std::vector<FuncStmt *> all = funcs;
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) all.push_back(f);
		// the holders: a class with a destructor, or with a field that can hold one (a fixpoint over the field types; a field of a base class counts for its descendants)
		holderClasses = dtorClasses;
		for (bool changed = true; changed;) {
			changed = false;
			for (CInfo *ci : classOrder) {
				if (holderClasses.count(ci->name)) continue;
				for (LetStmt *l : allFields(*ci)) if (!l->isWeak && dtorHolds(l->sty)) { holderClasses.insert(ci->name); changed = true; break; }
				if (!holderClasses.count(ci->name)) for (CInfo *pp : ci->parents) if (holderClasses.count(pp->name)) { holderClasses.insert(ci->name); changed = true; break; }
			}
		}
		for (CInfo *d : ds) {
			FuncStmt *dt = nullptr;
			for (FuncStmt *f : d->methods) if (f->name == "__destruct__") dt = f;
			// LT8I: a single-inheritance family whose classes hold no object that has a destructor (only scalars, strings, lists of scalars): the C++ destructors run
			// derived first and `ddead` is one flag of the object, so the most derived __destruct__ runs once (its super().__destruct__() is an ordinary call)
			auto simpleFamily = [&](CInfo *c) {
				std::vector<CInfo *> fam;
				fam.reserve(c->mro.size());
				for (CInfo *x : c->mro) fam.push_back(x);
				for (CInfo *x : classOrder) if (x != c && isAncestor(c, x)) for (CInfo *y : x->mro) fam.push_back(y);
				for (CInfo *x : fam) {
					if (x->fam || x->parents.size() > 1) return false;
					for (LetStmt *l : allFields(*x)) if (dtorHolds(l->sty) || kindOf(l->sty) == K::O || kindOf(l->sty) == K::LO || kindOf(l->sty) == K::G) return false;
				}
				return true;
			};
			if ((d->mro.size() > 1 || !d->errRoot.empty()) && !simpleFamily(d)) bad("a derived class", dt->line, dt->col);
			for (CInfo *ci : classOrder) if (ci != d && isAncestor(d, ci) && !simpleFamily(d)) bad("a class with a derived class", dt->line, dt->col);
			if (!dt->params.empty()) bad("destructor with parameters", dt->line, dt->col);
			// LT8K: a destructor that keeps `self` (`saved.append(self)`) brings the object back: op_dec runs the destructor before it deletes (ys_predtor) and keeps an object that is held again
		}
		// the fields of a holder: the ones that hold an object with a destructor go newest first (release_kids), the rest are cleared after them in no defined order (the VM's hash map)
		for (CInfo *ci : classOrder) {
			if (!holderClasses.count(ci->name)) continue;
			int others = 0;
			for (LetStmt *l : allFields(*ci)) if (dtorHolds(l->sty) && !(kindOf(l->sty) == K::O && dtorDirect(l->sty))) others++;
			if (others > 1) bad("a class with two fields that hold objects with a destructor in a container (the VM clears them in no fixed order)", ci->decl ? ci->decl->line : 0, ci->decl ? ci->decl->col : 0);
		}
		// an error in a destructor is a Warning that the VM shows (or hands to a waiting `catch Warning`: not matched)
		bool canFail = false, catchesWarn = false;
		for (CInfo *d : ds) {
			FuncStmt *dt = nullptr;
			for (FuncStmt *f : d->methods) if (f->name == "__destruct__") dt = f;
			visitStmts(dt->body, [&](Stmt *st) {
				if (st->type != StmtType::EXPR && st->type != StmtType::ASSIGN && st->type != StmtType::LET && st->type != StmtType::IF) canFail = true;
			}, [&](Expr *x) {
				switch (x->type) {
				case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::VAR: case ExprType::GET: case ExprType::FSTRING: break;
				case ExprType::BINARY: { auto op = static_cast<BinExpr *>(x)->op; if (op != TokenType::PLUS && op != TokenType::MINUS && op != TokenType::STAR && op != TokenType::STRICT_EQ && op != TokenType::STRICT_NEQ && op != TokenType::LT && op != TokenType::GT && op != TokenType::LTE && op != TokenType::GTE) canFail = true; break; }
				case ExprType::CALL: { const std::string &n = static_cast<CallExpr *>(x)->name; if (!isPrintFn(n) && n != "string" && n != "length") canFail = true; break; }
				default: canFail = true;
				}
			});
		}
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type != StmtType::TRY) return;
				auto *ts = static_cast<TryStmt *>(st);
				for (auto &c : ts->catches) {
					if (c.types.empty()) catchesWarn = true;
					for (auto &n : c.types) if (n == "Error" || isWarnName(n)) catchesWarn = true;
				}
			}, [](Expr *) {});
		pendOn = canFail && catchesWarn; // a failing destructor under such a catch waits for the end of the try or a return
		// (27 Dec 2026: a return / break / continue out of a try with finally destroys the locals of the try first, as C++ does: nothing to refuse)
		const std::set<const Expr *> spawnLams = spawnLambdas(all);
		for (FuncStmt *f : all)
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA && !spawnLams.count(x)) bad("a lambda in the file", x->line, x->col);
				if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "main" ) bad("a call of main", x->line, x->col);
			});
		for (Stmt *st : program)
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value) visit(static_cast<LetStmt *>(st)->value, [&](Expr *x) { if (x->type == ExprType::LAMBDA) bad("a lambda in the file", x->line, x->col); });
		// a temporary that holds an object with a destructor lives to the end of the statement in C++ and dies as soon as nothing holds it in the VM: only the positions where
		// nothing can happen in between are native (the whole value of a let / assignment / return / expression statement, the elements of a list, tuple, set or dict literal there, one argument of
		// such a call, the receiver of such a call)
		auto producer = [&](Expr *x) {
			if (!x->sty || !dtorHolds(x->sty)) return false;
			return x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LIST || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP);
		};
		auto checkBody = [&](std::vector<Stmt *> &body) {
			std::set<Expr *> okE;
			std::function<void(Expr *, int)> allow = [&](Expr *e, int depth) {
				if (!e) return;
				okE.insert(e);
				if (e->type == ExprType::LIST || e->type == ExprType::TUPLE || e->type == ExprType::SET || e->type == ExprType::DICT) { kids(e, [&](Expr *el) { allow(el, depth); }); return; }
				if (e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->op == TokenType::STAR && static_cast<BinExpr *>(e)->left->type == ExprType::LIST) { allow(static_cast<BinExpr *>(e)->left, depth); return; } // `[obj] * n`: the result holds the objects, the literal only drops its handles
				if (depth > 0) return;
				if (e->type == ExprType::CALL) {
					const std::string &cn = static_cast<CallExpr *>(e)->name;
					if (isPrintFn(cn)) return; // a built-in print of a temporary: not matched
					for (Expr *a : static_cast<CallExpr *>(e)->args) allow(a, 1);
				} else if (e->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(e);
					allow(m->object, 1);
					for (Expr *a : m->args) allow(a, 1);
				} else if (e->type == ExprType::GET) allow(static_cast<GetExpr *>(e)->object, 1);
			};
			visitStmts(body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::LET: allow(static_cast<LetStmt *>(st)->value, 0); break;
				case StmtType::ASSIGN: allow(static_cast<AssignStmt *>(st)->value, 0); break;
				case StmtType::RETURN: allow(static_cast<ReturnStmt *>(st)->value, 0); break;
				case StmtType::EXPR: allow(static_cast<ExprStmt *>(st)->expr, 0); break;
				case StmtType::THROW: if (static_cast<ThrowStmt *>(st)->errorType.empty()) allow(static_cast<ThrowStmt *>(st)->message, 0); break; // LT8K: `throw E(...)`: the new object goes into the thrown error
				default: break;
				}
			}, [](Expr *) {});
			std::set<const Expr *> recv; // `f().name.upper()`: the string is changed in place, not a value
			visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
				std::vector<Expr *> ops;
				if (x->type == ExprType::METHOD_CALL) recv.insert(static_cast<MethodCallExpr *>(x)->object);
				const bool user = x->res && (x->res->kind == Resolved::UserFunction || x->res->kind == Resolved::Method || x->res->kind == Resolved::Constructor) && x->res->decl && !x->res->decl->returnsRef;
				if (user && x->type == ExprType::CALL) ops = static_cast<CallExpr *>(x)->args;
				else if (user && x->type == ExprType::METHOD_CALL) { ops = static_cast<MethodCallExpr *>(x)->args; ops.push_back(static_cast<MethodCallExpr *>(x)->object); }
				else if (x->type == ExprType::GET && x->sty && (kindOf(x->sty) == K::I || kindOf(x->sty) == K::F || kindOf(x->sty) == K::B || kindOf(x->sty) == K::O || (kindOf(x->sty) == K::S && !recv.count(x)))) ops = {static_cast<GetExpr *>(x)->object};
				for (Expr *o : ops) if (o && producer(o)) { dtorWrap.insert(x); okE.insert(o); }
			});
			visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
				if (producer(x) && !okE.count(x)) bad("a temporary object in the middle of an expression (the VM destroys it earlier than C++ would)", x->line, x->col);
			});
		};
		for (FuncStmt *f : all) checkBody(f->body);
		// a temporary passed as an argument is held by the caller's expression in C++ and by nothing but the parameter in the VM: a function that rebinds that parameter
		// would destroy the object there in the VM and not in C++
		for (FuncStmt *f : all)
			for (auto &pm : f->params) {
				if (!pm.sty || !dtorHolds(pm.sty)) continue;
				visitStmts(f->body, [&](Stmt *st) {
					if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == pm.name) bad("a function that assigns to its parameter '" + pm.name + "' that can hold an object with a destructor", st->line, st->col); }
					if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == pm.name) bad("a function that assigns to its parameter '" + pm.name + "' that can hold an object with a destructor", st->line, st->col);
				}, [](Expr *) {});
			}
		{ // the top-level statements: the same rule for a let
			std::vector<Stmt *> tl;
			for (Stmt *st : program) if (st->type == StmtType::LET || st->type == StmtType::EXPR || st->type == StmtType::ASSIGN) tl.push_back(st);
			checkBody(tl);
		}
	}

	// ---------------------------------------------------------------------------------------------- classes
void Emitter::emitClass(CInfo &ci, std::string &fwd, std::string &structs, std::string &d) {
		const std::string C = CN(ci.name);
		const bool val = gValCls.count(ci.name) > 0; // held in place (strict_emit_value.cpp): a plain struct, without the counted base
		const std::string H = objCpp(ci.name);
		clsDecls += "struct " + C + ";\n";
		if (constTags && !val) clsDecls += "\003template <> struct ys::cvt<prog::" + C + "> : std::true_type {};\n\002";
		if (ci.fam) clsDecls += "\003namespace ys { template <> struct IsFam<prog::" + C + "> : std::true_type {}; }\n\002"; // a specialization of the runtime's template stands in the runtime's namespace
		const bool isErr = isErrC(&ci);
		bool hasDtor = false;
		for (FuncStmt *f : ci.methods) if (f->name == "__destruct__") hasDtor = true;
		if (ci.fam) { // multiple-inheritance family: what the run-time MRO machinery does not model is refused
			if (hasDtor) unsup("__destruct__ in a class of a multiple-inheritance family", ci.decl->line, ci.decl->col);
			for (const std::string &sn : staticNames(&ci)) if (memberNamed(sn)) unsup("static field in a class of a multiple-inheritance family (read or written)", ci.decl->line, ci.decl->col); // D229: declared and listed by reflection only: the slots below, no accessors
			if (copyClasses.count(ci.name)) unsup("__copy__ in a class of a multiple-inheritance family", ci.decl->line, ci.decl->col);
			for (FuncStmt *f : ci.methods) if (f->name == "__clone__") unsup("__clone__ in a class of a multiple-inheritance family", f->line, f->col);
		}
		std::string baseList;
		if (ci.fam) {
			for (CInfo *p : ci.parents) baseList += std::string(baseList.empty() ? "" : ", ") + "virtual " + CN(p->name);
			if (baseList.empty()) baseList = ci.errRoot.empty() ? "virtual ys::Obj" : "virtual ys::ErrObj";
		} else baseList = ci.par ? CN(ci.par->name) : ci.errRoot.empty() ? std::string("ys::Obj") : std::string("ys::ErrObj");
		// `final`: no other class of the program derives from it (class tests compare one address then, ys::down, and its methods are called directly)
		const bool leaf = std::none_of(classOrder.begin(), classOrder.end(), [&](CInfo *o) { return o != &ci && std::find(o->mro.begin(), o->mro.end(), &ci) != o->mro.end(); });
		std::string st = val ? "struct " + C + " final {\n    static constexpr bool ys_opt = " + (gValOpt.count(ci.name) ? "true" : "false") + ", ys_deep = " + (valDeep(ci) ? "true" : "false") + ";\n" : "struct " + C + (leaf ? " final" : "") + " : " + baseList + (hasDtor && !ancHasDtor(&ci) ? ", ys::DReg" : "") + (weakAnchors.count(ci.name) ? ", ys::WeakAnchor" : "") + " {\n";
		if (ci.fam) st += std::string("    ") + (ci.parents.empty() ? "virtual " : "") + "int ys_cid() const" + (ci.parents.empty() ? "" : " override") + " { return " + std::to_string(ci.cid) + "; }\n";
		for (LetStmt *l : allFields(ci)) {
			K k = kindOf(l->sty);
			if (dupField.count(l)) continue;
			{ const std::string fn = l->name.substr(5); if (!ci.errRoot.empty() && (fn == "message" || fn == "code" || fn == "line" || fn == "col")) continue; } // the runtime's ErrObj has these: a second member would hide them from an `Error`-typed read
			if (k == K::N && l->sty->k == TK::None) { st += "    std::nullptr_t " + FLD(l->name.substr(5)) + "{};\n"; continue; } // a field of type None (8G): only None fits
			if (!(k == K::I || k == K::M || k == K::F || k == K::FX || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || k == K::O || k == K::LO || k == K::G || k == K::P || k == K::U || k == K::NM || k == K::T || k == K::ER || k == K::CL || k == K::FN || k == K::HD || k == K::D || k == K::SE || (k == K::RG && (l->sty->k == TK::Bytes || l->sty->k == TK::Tuple || libValT(l->sty) || libClassType(l->sty) || fileUnionT(l->sty) || isFxUnion(l->sty) || isWideUnion(l->sty) || libList(l->sty)))))
				unsup("field of type " + l->sty->str(), l->line, l->col);
			if (l->isWeak) { std::string ct = cppK(k, l->sty); st += "    ys::wp" + ct.substr(ct.find('<')) + " " + FLD(l->name.substr(5)) + ";\n"; continue; }
			if (cellField(l->name.substr(5), l->sty)) st += "    ys::FCell<" + cppK(k, l->sty) + "> " + FLD(l->name.substr(5)) + ";\n";
			else st += "    " + (bigT(l->sty) ? std::string("ys::Num") : cppK(k, l->sty)) + " " + FLD(l->name.substr(5)) + "{};\n"; // a bigint field: an int or a BigInt, owned (copied with the object)
			if (trackedOwners.count(ci.name)) {
				std::string n = l->name.substr(5);
				st += "    bool h_" + FLD(n) + " = true;\n    " + C + " *ys_ck_" + FLD(n) + "(int l, int c) { if (!h_" + FLD(n) + ") ys::raise(\"AttributeError\", std::string(\"Instance of '\") + ys_cname() + \"' has no attribute '" + n + "'\", l, c); return this; }\n";
			}
		}
		st += "    void ys_init_" + ci.name + "();\n";
		for (FuncStmt *f : ci.methods) { // 8G: a default another override changes is read through a virtual of the run-time class (ch09/ex76)
			if (f->name == "__construct__") continue;
			for (size_t i = 0; i < f->params.size(); i++) {
				if (!dfltDiff(f, i)) continue;
				if (ci.fam) unsup("a method whose override has another default value for a parameter (multiple inheritance)", f->line, f->col);
				const ParamSpec &p = f->params[i];
				K pk = kindOf(p.sty);
				if (!(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(p.sty) || p.mode != CopyMode::SHALLOW) unsup("a method whose override has another default value for a parameter", f->line, f->col);
				bool ov = false;
				for (size_t xi = 1; xi < ci.mro.size(); xi++) for (FuncStmt *g : ci.mro[xi]->methods) if (g->name == f->name && g->params.size() == f->params.size()) ov = true;
				std::string dn = "ys_dflt_" + f->name + "_" + std::to_string(i);
				st += "    " + std::string(ov ? "" : "virtual ") + cppK(pk, p.sty) + " " + dn + "()" + (ov ? " override" : "") + ";\n";
				d += cppK(pk, p.sty) + " " + C + "::" + dn + "() { return " + conv(ex(p.defaultValue), pk, Sink{"ys::S_PARAM", p.name, f->line, f->col}, f->line, f->col, p.sty) + "; }\n";
			}
		}
		for (FuncStmt *f : ci.methods) {
			FnInfo &fi = fns[f];
			st += std::string("    ") + (fi.isVirtual ? "virtual " : "") + (fi.isCtor ? std::string("void") : fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " " + fi.cpp + "(" + csParams(fi, true) + ");\n";
			if (asksOnce(fi)) st += std::string("    ") + (fi.isCtor ? std::string("void") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " " + fi.cpp + "__deep(" + csParams(fi, true) + ");\n";
			for (const char *twin : {"__in(", "__deep("}) if (twin[2] == 'i' ? hasTwin(fi) : hasDeep(fi)) st += std::string("    ") + (fi.isVirtual ? "virtual " : "") + (fi.isCtor ? std::string("void") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " " + fi.cpp + twin + csParams(fi, true) + ");\n";
			if (fi.cellTwin) st += "    ys::Cp<" + cppK(fi.ret, fi.retTy) + "> " + fi.cpp + "__cell(" + csParams(fi, true) + ");\n"; // generics v5.1: the twins of a method
			if (fi.refTwin) st += "    " + cppK(fi.ret, fi.retTy) + " &" + fi.cpp + "__ref(" + csParams(fi, true) + ");\n";
			if (toEligible(fi)) st += "    void " + fi.cpp + "__to(ys::Wr &" + (csParams(fi, true).empty() ? std::string() : ", " + csParams(fi, true)) + ");\n"; // speed/text 5: defined when a join uses it
			if (fi.retFld && fi.isVirtual) unsup("a method returning a reference that is overridden", f->line, f->col);
		}
		if (ci.fam) { // every method is virtual in a family; a class that does not define the winner of the MRO forwards to it (C++ needs one final overrider)
			std::set<std::string> seen;
			for (FuncStmt *f : ci.methods) seen.insert(fns[f].cpp);
			for (size_t xi = 1; xi < ci.mro.size(); xi++)
				for (FuncStmt *f : ci.mro[xi]->methods) {
					FnInfo &fi = fns[f];
					if (fi.isCtor || seen.count(fi.cpp)) continue;
					seen.insert(fi.cpp);
					std::string args;
					for (size_t k = 0; k < fi.argNames.size(); k++) args += (k ? ", " : "") + fi.argNames[k];
					if (takesCs(fi)) args += std::string(args.empty() ? "" : ", ") + "ys_cs";
					st += "    " + std::string(fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy)) + " " + fi.cpp + "(" + csParams(fi, true) + ") override { return " + CN(ci.mro[xi]->name) + "::" + fi.cpp + "(" + args + "); }\n";
				}
		}
		{ // static fields (S13): a slot of this class per visible field; a read walks up to the first class with a slot; `obj.f` goes through the run-time class
			for (const std::string &n : staticNames(&ci)) {
				LetStmt *dl = staticDecl(&ci, n), *own = nullptr;
				for (LetStmt *l : ci.statics) if (l->name == "obj." + n) own = l;
				if (ci.fam && !own) continue; // D229: a class of a multiple-inheritance family keeps the slots it declares itself (the MRO lookup of the others is not modelled; nothing reads them: memberNamed)
				K k = kindOf(dl->sty);
				std::string T = cppK(k, dl->sty), slot = "ss_" + ci.name + "_" + n;
				const bool lstS = isList(k) || k == K::G || k == K::D; // (a dict static is read as the slot itself too: never assigned)
				const std::string TR = lstS ? T + " &" : T; // a list static is read as the slot itself: an in-place change reaches every class that shares it
				bool first = true;
				if (ci.par) for (const std::string &pn : staticNames(ci.par)) if (pn == n) first = false;
				std::string init;
				if (own) {
					push();
					FnInfo initFi;
					initFi.cls = &ci;
					initFi.leaf = true;
					cur = &initFi;
					Sink sk0{"ys::S_FIELD", n, own->line, own->col};
					init = convE(own->value, k, sk0, own->sty);
					cur = nullptr;
					pop();
				}
				if (own && init.find('\001') != std::string::npos) { fwd += "inline " + T + " ssi_" + ci.name + "_" + n + "();\n"; d += "inline " + T + " ssi_" + ci.name + "_" + n + "() { return " + init + "; }\n"; init = "ssi_" + ci.name + "_" + n + "()"; } // a statement expression is a lambda with a capture default: not allowed at namespace scope; the body is defined with the methods (the globals it reads are declared by then)
				fwd += "inline ys::SSlot<" + T + "> " + slot + (own ? "{true, " + init + "}" : std::string()) + ";\n";
				fwd += "inline " + TR + " sget_" + ci.name + "_" + n + "() { return " + (own ? slot + ".v" : slot + ".has ? " + slot + ".v : sget_" + ci.par->name + "_" + n + "()") + "; }\n";
				fwd += "inline void sset_" + ci.name + "_" + n + "(" + T + " v) { " + slot + ".has = true; " + slot + ".v = std::move(v); " + slot + ".lit = true; }\n";
				// ruling 6 (2026-12-14): `instance.f = v` writes the slot of the nearest class (from the run-time class up) that has one, as the VM writes the class that declares the field
				fwd += "inline void sthr_" + ci.name + "_" + n + "(" + T + " v) { " + (own || first ? std::string() : "if (!" + slot + ".has) return sthr_" + ci.par->name + "_" + n + "(std::move(v)); ") + slot + ".has = true; " + slot + ".v = std::move(v); " + slot + ".lit = true; }\n";
				if (ci.fam) continue; // no accessors (see above)
				if (k == K::S) {
					// `+=` on a string (probed: docs/strict-mode-log-s13.md): a slot's string starts as the program's constant (`lit`); the first `+=` makes a new string, the later ones append IN
					// PLACE. A class with no slot of its own takes a copy of the result; when the owner's string is no longer the constant, the append changes the owner's string too.
					const std::string cn = ci.name + "_" + n, pn = ci.par ? ci.par->name + "_" + n : "";
					bool top = own || first;
					fwd += "inline bool slit_" + cn + "() { return " + (top ? slot + ".lit" : slot + ".has ? " + slot + ".lit : slit_" + pn + "()") + "; }\n";
					fwd += "inline void sinp_" + cn + "(const std::string &x) { " + (top ? slot + ".v += x; " + slot + ".lit = false;" : "if (" + slot + ".has) { " + slot + ".v += x; " + slot + ".lit = false; } else sinp_" + pn + "(x);") + " }\n";
					fwd += "inline void sapp_" + cn + "(const std::string &x) { " + (top ? slot + ".v += x; " + slot + ".lit = false;" : "if (" + slot + ".has) { " + slot + ".v += x; " + slot + ".lit = false; return; } " + slot + ".v = sget_" + pn + "() + x; " + slot + ".has = true; " + slot + ".lit = false;") + " }\n";
					st += std::string("    ") + (first ? "virtual " : "") + "void ys_sapp_" + n + "(const std::string &x)" + (first ? "" : " override") + ";\n";
					d += "void " + C + "::ys_sapp_" + n + "(const std::string &x) { sapp_" + cn + "(x); }\n";
				}
				st += std::string("    ") + (first ? "virtual " : "") + TR + " ys_sget_" + n + "() const" + (first ? "" : " override") + ";\n";
				st += std::string("    ") + (first ? "virtual " : "") + "void ys_sset_" + n + "(" + T + " v)" + (first ? "" : " override") + ";\n";
				st += std::string("    ") + (first ? "virtual " : "") + "void ys_sthr_" + n + "(" + T + " v)" + (first ? "" : " override") + ";\n";
				d += "void " + C + "::ys_sthr_" + n + "(" + T + " v) { sthr_" + ci.name + "_" + n + "(std::move(v)); }\n";
				d += TR + " " + C + "::ys_sget_" + n + "() const { return sget_" + ci.name + "_" + n + "(); }\n";
				d += "void " + C + "::ys_sset_" + n + "(" + T + " v) { sset_" + ci.name + "_" + n + "(std::move(v)); }\n";
			}
		}
		if (copyClasses.count(ci.name)) {
			FuncStmt *hf = nullptr;
			for (FuncStmt *f : ci.methods) if (f->name == "__copy__") hf = f;
			st += hf->retSty && hf->retSty->k == TK::None ? "    ys::op<" + C + "> ys_hk_copy() { " + fns[hf].cpp + "(); return nullptr; }\n" // the hook returns nothing: the copy is None (ch10/copy5)
			    : "    ys::op<" + C + "> ys_hk_copy() { return " + fns[hf].cpp + "(); }\n";
			st += "    bool ys_xhook() const override { return true; }\n    ys::op<ys::Obj> ys_xcopy() override { return ys_hk_copy(); }\n"; // N7: a task boundary runs the hook instead of the field copy
		}
		{ // a field that holds a closure with an `@` capture: an error of this class cannot cross a task (docs/concurrency.md)
			std::string xb;
			for (LetStmt *l : allFields(ci)) {
				K fk = kindOf(l->sty);
				if (l->isWeak || val) continue;
				const std::string f = TF(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty);
				if (fk == K::FN) xb += "if (" + f + ".refcap) return " + f + ".refcap; ";
				else if (fk == K::O || fk == K::LO || fk == K::G || fk == K::D || fk == K::TO) xb += "if (const char *b = ys::xbadof(" + f + ", w)) return b; "; // N7: every field, list and nested object (the VM's checkTransferable)
			}
			if (!xb.empty()) st += "    const char *ys_xbadw(ys::FWalk &w) const override { " + xb + "return nullptr; }\n";
		}
		{ // ruling 2: the destructor runs once (a sweep at exit may have run it), then the fields that hold objects with a destructor go newest first
			std::string kidsRel, dk;
			for (LetStmt *l : allFields(ci)) {
				if (kindOf(l->sty) != K::O || l->isWeak || objCpp(classOfType(l->sty)->name).compare(0, 8, "ys::held") == 0) continue; // (an object held in place never reaches one with a destructor)
				if (dtorDirect(l->sty)) kidsRel += std::string(kidsRel.empty() ? "" : ", ") + "ys::kid_of(" + TF(l->name.substr(5)) + ")";
				dk += "        if (" + TF(l->name.substr(5)) + ") o.push_back(" + TF(l->name.substr(5)) + ");\n";
			}
			if (refilled.count(ci.name)) {
				std::string words;
				for (LetStmt *l : allFields(ci)) if (isCellKind(kindOf(l->sty))) words += (words.empty() ? "" : " + ") + ("ys::bulk(" + FLD(l->name.substr(5)) + ")");
				st += "    bool ys_predtor() override { return ys::Spare<" + C + ">::keep(this, " + words + "); }\n";
			}
			if (!hasDtor && weakAnchors.count(ci.name)) // the object is gone for its weak handles from the moment its last strong handle goes
				st += "    bool ys_predtor() override { wk_kill(); return " + (ci.par ? CN(ci.par->name) : std::string("ys::Obj")) + "::ys_predtor(); }\n";
			if (hasDtor) {
				FuncStmt *df = nullptr;
				for (FuncStmt *f : ci.methods) if (f->name == "__destruct__") df = f;
				st += "    ys::Obj *ys_dobj() override { return this; }\n    bool ys_predtor() override { " + std::string(weakFamily.count(ci.name) ? "wk_kill(); " : "") + "ys_run_dtor(); return true; }\n";
				st += "    void ys_run_dtor() override { if (ddead) return; ddead = true; ys::DtorRun _run; try { " + fns[df].cpp + "(); } catch (ys::Error &_de) { ys::dtor_failed(" + quote(dn(ci.name)) + ", _de); } }\n";
				st += "    void ys_dkids(std::vector<ys::op<ys::Obj>> &o) override;\n"; // out of line: the field classes are complete there
				d += "void " + C + "::ys_dkids(std::vector<ys::op<ys::Obj>> &o) {\n" + dk + "}\n";
			}
			// a chain of objects of one class (`next`, `left`, `right`) would be destroyed by recursion, one C++ frame per link: the last such field is unlinked in a loop,
			// a link at a time while this object holds the only reference to it (the order of destruction is not observable without `__destruct__`)
			std::string chain;
			if (!hasDtor && kidsRel.empty())
				for (LetStmt *l : ci.fields)
					if (!l->isWeak && kindOf(l->sty) == K::O && cppT(l->sty) == "ys::op<" + C + ">") chain = FLD(l->name.substr(5));
			if (!chain.empty()) {
				st += "    ~" + C + "();\n";
				d += C + "::~" + C + "() { while (" + chain + " && " + chain + ".use_count() == 1) { auto _n = std::move(" + chain + "); " + chain + " = std::move(_n->" + chain + "); } }\n";
			} else if (hasDtor || !kidsRel.empty()) {
				st += "    ~" + C + "();\n";
				d += C + "::~" + C + "() {" + (hasDtor ? " ys_run_dtor();" : "") + (kidsRel.empty() ? "" : " ys::release_kids({" + kidsRel + "});") + " }\n";
			}
		}
		if (isErr) st += "    std::vector<std::string> ys_lineage() const override;\n";
		if (val) {
			st += "    const char *ys_cname() const { return " + quote(dn(ci.name)) + "; }\n    bool ys_ideq(const " + C + " &) const;\n    std::string ys_str() const;\n    std::string ys_lstr() const" + (hasInspect(ci) ? ";\n" : " { return ys_str(); }\n");
			if (valDeep(ci)) st += "    void ys_deepen(ys::Memo &);\n    void ys_xdeepen(ys::DMemo &);\n";
			valStructs[ci.name] = st + "};\n";
			st.clear();
		} else {
		st += "    const char *ys_cname() const override { return " + quote(dn(ci.name)) + "; }\n";
		st += "    const ys::ClassId *ys_clsid() const override;\n";
		if (gHashCls.count(ci.name)) st += "    std::size_t ys_vhash() const override;\n";
		st += "    bool ys_ideq(const ys::Obj &) const override;\n    std::string ys_str() const override;\n" + std::string(hasInspect(ci) ? "    std::string ys_lstr() const override;\n" : "") + "    ys::op<ys::Obj> ys_clone(ys::Memo &) const override;\n    void ys_deepen_" + ci.name + "(ys::Memo &);\n" + (xferClassOk(ci.name) ? "    ys::op<ys::Obj> ys_xfer(ys::DMemo &) const override;\n    void ys_xdeepen_" + ci.name + "(ys::DMemo &);\n    void ys_xkids(ys::FWalk &) const override;\n" + (dtorClasses.count(ci.name) ? "    const char *ys_xfz() const override { return \"__destruct__\"; }\n" : copyClasses.count(ci.name) ? "    const char *ys_xfz() const override { return \"__copy__\"; }\n" : std::string()) : std::string()) + "};\n";
		}
		structs += st;
		// field initialisers: run at the start of every constructor of this class (docs/strict-mode-log-s5.md)
		{
			push();
			FnInfo initFi;
			initFi.cls = &ci;
			initFi.leaf = true;
			cur = &initFi;
			zeroSign = 0;
			std::string body;
			if (!ci.errRoot.empty()) body += "    this->" + FLD("message") + " = std::string(); this->" + FLD("code") + " = ys::err_code(" + quote(ci.errRoot) + "); this->" + FLD("line") + " = 0; this->" + FLD("col") + " = 0;\n";
			for (LetStmt *l : ci.fields) {
				K k = kindOf(l->sty);
				if (k == K::G && !gFieldInitOk(l)) unsup("list-of-strings field initialised from a non-literal (element sharing not probed)", l->line, l->col);
				Sink sk{"ys::S_FIELD", l->name.substr(5), l->line, l->col};
				body += "    this->" + FLD(l->name.substr(5)) + " = " + (bigT(l->sty) ? "ys::Num(" + convE(l->value, k, sk, l->sty) + ")" : convE(l->value, k, sk, l->sty)) + ";\n";
			}
			cur = nullptr;
			pop();
			d += "void " + C + "::ys_init_" + ci.name + "() {\n" + body + "}\n";
		}
		// printing: __display__ else __to_string__ (the nearest definition of each, the VM's lookup order), else `<C instance>`
		{
			FuncStmt *disp = nullptr, *tos = nullptr;
			for (CInfo *x : ci.mro) if (!disp)
				for (FuncStmt *f : x->methods) if (f->name == "__display__" && f->params.empty()) { disp = f; break; }
			for (CInfo *x : ci.mro) if (!tos)
				for (FuncStmt *f : x->methods) if (f->name == "__to_string__" && f->params.empty()) { tos = f; break; }
			FuncStmt *use = disp ? disp : isErr ? nullptr : tos; // an error instance ignores __to_string__ (probed)
			d += "std::string " + C + "::ys_str() const {\n";
			if (use && kindOf(use->retSty) != K::S) d += "    ys::DispGuard _dg;\n    const_cast<" + C + " *>(this)->" + CN(fns[use].cls->name) + "::" + fns[use].cpp + "();\n    ys::raise(\"TypeError\", " + quote(use->name + "() must return a string, got " + vmTypeName(use->retSty, use->line, use->col)) + ", ys::g_disp_line, ys::g_disp_col);\n";
			else if (use) d += "    ys::DispGuard _dg;\n    return const_cast<" + C + " *>(this)->" + CN(fns[use].cls->name) + "::" + fns[use].cpp + "();\n";
			else if (isErr) d += "    return ys::fmt_err(*this, " + quote(dn(ci.name)) + ");\n";
			else d += "    return \"<" + dn(ci.name) + " instance>\";\n";
			d += "}\n";
			if (hasInspect(ci)) { // LT-B4: inside a container the VM shows __inspect__ (else __display__)
				FuncStmt *insp = nullptr;
				for (CInfo *x : ci.mro) if (!insp)
					for (FuncStmt *f : x->methods) if (f->name == "__inspect__" && f->params.empty()) { insp = f; break; }
				if (!insp || isErr) unsup("__inspect__ with parameters or in an error class", ci.decl ? ci.decl->line : 0, 0);
				if (kindOf(insp->retSty) != K::S) d += "std::string " + C + "::ys_lstr() const {\n    ys::DispGuard _dg;\n    const_cast<" + C + " *>(this)->" + CN(fns[insp].cls->name) + "::" + fns[insp].cpp + "();\n    ys::raise(\"TypeError\", " + quote("__inspect__() must return a string, got " + vmTypeName(insp->retSty, insp->line, insp->col)) + ", ys::g_disp_line, ys::g_disp_col);\n}\n";
				else d += "std::string " + C + "::ys_lstr() const {\n    ys::DispGuard _dg;\n    return const_cast<" + C + " *>(this)->" + CN(fns[insp].cls->name) + "::" + fns[insp].cpp + "();\n}\n";
			}
		}
		if (!val && gHashCls.count(ci.name)) { // the VM's ValueHash of an instance (objects.cpp): the class name, then the xor of one hash per (field name, field value) pair
			d += "std::size_t " + C + "::ys_vhash() const {\n    std::size_t fx = 0, ph;\n";
			for (LetStmt *l : allFields(ci)) {
				std::string n = l->name.substr(5);
				TypeP ft = l->sty;
				std::string vh = ft->k == TK::Int ? "std::hash<long long>{}(" + TF(n) + ")" : ft->k == TK::Float ? "std::hash<double>{}(" + TF(n) + ")" : ft->k == TK::Bool ? "std::hash<bool>{}(" + TF(n) + ")" : "std::hash<std::string>{}(" + TF(n) + ")";
				d += "    ph = std::hash<std::string>{}(" + quote(n) + ");\n    ph ^= (" + vh + " + 0x9e3779b9) + 0x9e3779b9 + (ph << 6) + (ph >> 2);\n    fx ^= ph;\n";
			}
			d += "    std::size_t seed = 0;\n    seed ^= std::hash<std::string>{}(" + quote(dn(ci.name)) + ") + 0x9e3779b9 + (seed << 6) + (seed >> 2);\n    seed ^= fx + 0x9e3779b9 + (seed << 6) + (seed >> 2);\n    return seed;\n}\n";
		}
		// `===` on objects compares the class and every field, deeply (the VM's strictEquals; probed in docs/strict-mode-log-s5.md)
		{
			d += val ? "bool " + C + "::ys_ideq(const " + C + " &x) const {\n    return true" : "bool " + C + "::ys_ideq(const ys::Obj &o) const {\n    if (typeid(*this) != typeid(o)) return false;\n    auto &x = " + (ci.fam ? "dynamic_cast" : "static_cast") + "<const " + C + " &>(o);\n    return true";
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			if (isErr) d += " && " + FLD("message") + " == x." + FLD("message") + " && " + FLD("code") + " == x." + FLD("code") + " && " + FLD("line") + " == x." + FLD("line") + " && " + FLD("col") + " == x." + FLD("col");
			for (CInfo *x : chain)
				for (LetStmt *l : allFields(*x)) d += " && ys::feq(" + TF(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ", x." + FLD(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ")";
			d += ";\n}\n";
		}
		if (isErr) { // the class, its user ancestors, then the built-in ones (the VM's class chain of an error instance)
			std::string lin;
			std::string root;
			for (CInfo *x : ci.mro) { lin += (lin.empty() ? "" : ", ") + quote(dn(x->name)); if (!x->errRoot.empty()) root = x->errRoot; }
			for (std::string b = root; !b.empty();) {
				lin += ", " + quote(b);
				const ErrorTypeInfo *ei = findErrorType(b);
				b = ei ? ei->parent : std::string();
			}
			d += "std::vector<std::string> " + C + "::ys_lineage() const { return {" + lin + "}; }\n";
		}
		// `$x` of a class with a `__clone__` hook (S17): the hook's result is the copy (once per original: the memo), the fields are not touched
		FuncStmt *cloneHook = nullptr;
		for (FuncStmt *f : ci.methods) if (f->name == "__clone__") cloneHook = f;
		if (val) { // `$x` and the copy that crosses a task: only a field that holds a handle has anything to do
			if (valDeep(ci)) {
				std::string a, b;
				for (LetStmt *l : allFields(ci)) {
					const std::string f = TF(l->name.substr(5));
					if (kindOf(l->sty) == K::O && (!gValCls.count(classOfType(l->sty)->name) || valDeep(classes[classOfType(l->sty)->name]))) { a += "    " + f + " = ys::dp(" + f + ", m);\n"; b += "    " + f + " = ys::deep(" + f + ", m);\n"; }
				}
				d += "void " + C + "::ys_deepen(ys::Memo &m) {\n" + a + "}\nvoid " + C + "::ys_xdeepen(ys::DMemo &m) {\n" + b + "}\n";
			}
		} else if (cloneHook) {
			bool kin = ci.par != nullptr || !ci.errRoot.empty();
			for (auto &kv : classes) if (kv.second.par == &ci) kin = true;
			if (kin) unsup("__clone__ in a class that inherits or is inherited (the result type would not be the class)", cloneHook->line, cloneHook->col);
			const bool cloneNone = cloneHook->retSty && cloneHook->retSty->k == TK::None && cloneHook->params.empty(); // LT3: the hook runs, then the VM raises (probed: clone_noreturn)
			if (!cloneNone && (!cloneHook->params.empty() || !cloneHook->retSty || cloneHook->retSty->k != TK::Class || cloneHook->retSty->name != ci.name)) unsup("__clone__ that does not return its own class", cloneHook->line, cloneHook->col);
			visitStmts(cloneHook->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name == "self")
					unsup("__clone__ that copies self", x->line, x->col);
			});
			if (cloneNone) d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &) const {\n    const_cast<" + C + " *>(this)->" + CN(ci.name) + "::" + fns[cloneHook].cpp + "();\n    ys::raise(\"TypeError\", \"__clone__ must return the new object (it returned nothing)\", ys::g_clone_line, ys::g_clone_col);\n}\n";
			else
				d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &m) const {\n    ys::op<" + C + "> r = const_cast<" + C + " *>(this)->" + CN(ci.name) + "::" + fns[cloneHook].cpp + "();\n    m.m[this] = r;\n    return r;\n}\n";
			d += "void " + C + "::ys_deepen_" + ci.name + "(ys::Memo &) {}\n";
			// `c++` as a value: the VM copies the old value field by field, without running the hook (probed: ch10/inc4)
			d += "static ys::op<" + C + "> ys_plain_" + ci.name + "(const ys::op<" + C + "> &p) {\n    if (!p) return nullptr;\n    ys::Memo m;\n    auto o = ys::omk<" + C + ">(*p);\n    m.m[p.get()] = o;\n";
			for (LetStmt *l : allFields(ci)) {
				K k = kindOf(l->sty);
				if (l->isWeak) continue;
				if (k == K::O || k == K::LO) d += "    o->" + FLD(l->name.substr(5)) + " = ys::dp(o->" + FLD(l->name.substr(5)) + ", m);\n";
				else if (k == K::D && !dictScalar(l->sty)) d += "    o->" + FLD(l->name.substr(5)) + " = " + dictDeep("o->" + FLD(l->name.substr(5)), l->sty) + ";\n"; // D218
				else if (k == K::G && !frozenStrs(l->sty)) d += "    o->" + FLD(l->name.substr(5)) + " = ys::deep(o->" + FLD(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ");\n";
			}
			d += "    return o;\n}\n";
			protos += "static ys::op<" + C + "> ys_plain_" + ci.name + "(const ys::op<" + C + "> &);\n";
		} else
		// `$x`: a copy of the object whose object fields are copied too
		{
			d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &m) const {\n    auto o = ys::omk<" + C + ">(*this);\n    m.m[this] = o;\n";
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			for (CInfo *x : chain) d += "    o->ys_deepen_" + x->name + "(m);\n";
			d += "    return o;\n}\n";
			d += "void " + C + "::ys_deepen_" + ci.name + "(ys::Memo &m) {\n";
			std::vector<LetStmt *> dfl = allFields(ci);
			for (LetStmt *l : dfl) {
				K k = kindOf(l->sty);
				if (l->isWeak) { d += "    ys::wdp(" + TF(l->name.substr(5)) + ", m, this, false);\n"; continue; }
				if (k == K::O || k == K::LO) d += "    " + TF(l->name.substr(5)) + " = ys::dp(" + TF(l->name.substr(5)) + ", m);\n";
				else if (k == K::D && !dictScalar(l->sty)) d += "    " + TF(l->name.substr(5)) + " = " + dictDeep(TF(l->name.substr(5)), l->sty) + ";\n"; // D218
				else if (k == K::G && !frozenStrs(l->sty)) d += "    " + TF(l->name.substr(5)) + " = ys::deep(" + TF(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ");\n";
			}
			d += "}\n";
		}
		if (!val && xferClassOk(ci.name)) { // N7: the copy that crosses a task boundary: the fields are copied with the transfer rules (hooks of the objects they hold run, sharing inside one transfer is kept)
			d += "ys::op<ys::Obj> " + C + "::ys_xfer(ys::DMemo &m) const {\n    auto o = ys::omk<" + C + ">(*this);\n    static_cast<ys::Memo *>(m.om)->m[this] = o;\n";
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			for (CInfo *x : chain) d += "    o->ys_xdeepen_" + x->name + "(m);\n";
			d += "    return o;\n}\nvoid " + C + "::ys_xdeepen_" + ci.name + "(ys::DMemo &m) {\n";
			for (LetStmt *l : allFields(ci)) {
				K k = kindOf(l->sty);
				if (l->isWeak) { d += "    ys::wxf(" + TF(l->name.substr(5)) + ", m, this);\n"; continue; }
				if (k == K::O || k == K::LO || k == K::G || k == K::D || k == K::TO) d += "    " + TF(l->name.substr(5)) + " = ys::deep(" + TF(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ", m);\n";
			}
			d += "}\nvoid " + C + "::ys_xkids(ys::FWalk &w) const {\n";
			for (CInfo *x : ci.mro)
				for (LetStmt *l : allFields(*x)) {
					K k = kindOf(l->sty);
					if (l->isWeak) continue;
					if (k == K::O || k == K::LO || k == K::G || k == K::D || k == K::TO) d += "    ys::fwalk(" + TF(l->name.substr(5)) + fsfx(l->name.substr(5), l->sty) + ", w);\n";
				}
			d += "}\n";
		}
		// factories: argument evaluation, then the object, then the constructor
		std::vector<FuncStmt *> cts = effectiveCtors(&ci);
		if (cts.empty()) {
			std::string nm = ci.factories[nullptr] = factoryName(ci.name, 0, 1);
			std::string inits;
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			for (CInfo *x : chain) inits += "    ys_new->ys_init_" + x->name + "();\n";
			d += "static " + H + " " + nm + "() {\n" + "    auto ys_new = ys::" + (val ? "hmk<" : "omk<") + C + ">();\n" + "" + inits + "    return ys_new;\n}\n";
			protos += "static " + H + " " + nm + "();\n";
		}
		for (size_t i = 0; i < cts.size(); i++) {
			FnInfo &fi = fns[cts[i]];
			std::string nm = factoryName(ci.name, i, cts.size());
			ci.factories[cts[i]] = nm;
			std::string args;
			for (size_t k = 0; k < fi.argNames.size(); k++) args += (k ? ", " : "") + fi.argNames[k];
			const size_t start = d.size();
			std::string sig = "static " + H + " " + nm + "(" + fi.params + ")";
			protos += sig + ";\n";
			d += sig + " {\n" + "    auto ys_new = ys::" + (refilled.count(ci.name) ? "Spare<" + C + ">::get" : (val ? "hmk<" : "omk<") + C + ">") + "();\n" + "";
			for (CInfo *sk : ci.mro) // a class whose constructor skips super().__construct__ (this one or an ancestor): the fields above it do not exist yet
				if (sk->skipSuper)
					for (size_t xi = 1; xi < sk->mro.size(); xi++)
						for (LetStmt *l : allFields(*sk->mro[xi])) d += "    ys_new->h_" + FLD(l->name.substr(5)) + " = false;\n";
			if (fi.cls != &ci) d += "    ys_new->ys_init_" + ci.name + "();\n"; // inherited constructor: this class's initialisers first
			else if (ci.mro.size() > 1 && !ancHasCtor(&ci)) { // no ancestor constructor: their initialisers run first, root first
				std::vector<CInfo *> chain;
				chain.assign(ci.mro.rbegin(), ci.mro.rend() - 1);
				for (CInfo *x : chain) d += "    ys_new->ys_init_" + x->name + "();\n";
			}
			d += "    ys_new->" + std::string(fi.cls != &ci ? CN(fi.cls->name) + "::" : "") + fi.cpp + "(" + args + ");\n    return ys_new;\n}\n";
			if (hasTwin(fi)) { // the same object for callers in `__in` and `__deep` bodies (strict_emit_levels.cpp)
				const std::string plain = d.substr(start);
				for (const char *twin : {"__in", "__deep"}) {
					if (twin[2] == 'd' && !hasDeep(fi)) continue;
					std::string t = plain;
					t.insert(t.find(nm + "(") + nm.size(), twin);
					t.insert(t.rfind(fi.cpp + "(") + fi.cpp.size(), twin);
					protos += t.substr(0, t.find(" {\n")) + ";\n";
					d += t;
				}
			}
		}
		for (FuncStmt *f : ci.methods) emitFuncKeep(fns[f]);
	}

void Emitter::topStmt(Stmt *s) {
		switch (s->type) {
		case StmtType::FUNC:
			if (static_cast<FuncStmt *>(s)->hasCaptures) { // `define function f<<base>>(...)`: the VM binds the value of `base` when the function is defined; a global `let const` scalar defined before it never changes, so reading the global is the same
				auto *fd = static_cast<FuncStmt *>(s);
				for (auto &cs : fd->captures) {
					VarInfo *cv = cs.wildcard ? nullptr : find(cs.name);
					bool plainK = cv && (cv->k == K::I || cv->k == K::F || cv->k == K::B || cv->k == K::S) && !(cv->ty && bigT(cv->ty));
					bool shadow = false;
					for (auto &pp : fd->params) if (pp.name == cs.name) shadow = true;
					if (!cv || cs.mode != CopyMode::SHALLOW || !cv->global || cv->boxed || !isConstName(cs.name) || !plainK || shadow) unsup("a capture list on a top-level function (only `define lambda function<<...>>` closures, and the names of global `let const` scalars, are native)", s->line, s->col);
				}
			}
			return;
		case StmtType::CLASS: return;
		case StmtType::IMPORT: {
			auto *im = static_cast<ImportStmt *>(s);
			static const std::set<std::string> ok = {"Math", "Random", "Time", "Os", "System", "Regex", "FileStream", "Vector", "Events", "Serial", "Ffi", "Process", "Json", "Hash", "Encoding", "Csv", "Itertools", "Collections"};
			if (modId.count(im->libName)) { top += "    " + fileImport(im, false) + "\n"; return; }
			if (!libImport(im) && !ok.count(im->libName)) unsup("import of " + im->libName, s->line, s->col);
			return;
		}
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			if (l->name.compare(0, 7, "__ffib_") == 0 || l->name.compare(0, 7, "__ffis_") == 0) { ffiTop(l); return; }
			checkNoCalls(l->value, s);
			std::string body;
			letStmt(l, body, true);
			top += body;
			if (l->isConst && kindOf(l->sty) == K::I && !bigT(l->sty)) // `let const SIDE: int = 10`: SIDE * SIDE cannot overflow
				if (VarInfo *v = find(l->name); v && l->value) v->bound = std::min(v->bound, mag(l->value));
			return;
		}
		case StmtType::MULTI_LET: {
			auto *l = static_cast<MultiLetStmt *>(s);
			for (auto *v : l->values) checkNoCalls(v, s);
			std::string body;
			multiLet(l, body, true);
			top += body;
			return;
		}
		case StmtType::ASSIGN: { // LT3: the second `let g` of the file (see run())
			auto *a = static_cast<AssignStmt *>(s);
			if (!topRebind.count(a)) unsup("top-level statement", s->line, s->col);
			checkNoCalls(a->value, s);
			VarInfo *vi = find(static_cast<VarExpr *>(a->target)->name);
			if (!vi || !vi->global || vi->dyn || vi->boxed || vi->isAlias) unsup("a global declared twice", s->line, s->col);
			Em e = ex(a->value);
			if (e.big && !safeInt(a->value)) unsup("a global declared again with a value that can leave 64 bits", s->line, s->col);
			Sink sk{vi->locked ? "ys::S_LOCKED" : "ys::S_TYPED", static_cast<VarExpr *>(a->target)->name, a->line, a->col};
			top += "    " + vi->cpp + " = " + conv(e, vi->k, sk, a->line, a->col, vi->ty) + ";\n";
			return;
		}
		default: unsup("top-level statement", s->line, s->col);
		}
	}

void Emitter::hoistNested(const std::vector<Stmt *> &program, std::vector<FuncStmt *> &funcs) {
		std::vector<FuncStmt *> roots = funcs;
		for (Stmt *st : program) if (st->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(st);
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) roots.push_back(static_cast<FuncStmt *>(ms));
		}
		std::vector<FuncStmt *> outers = funcs; // top-level functions, then the nested ones found (a nested function may hold another)
		for (size_t oi = 0; oi < outers.size(); oi++) {
			FuncStmt *outer = outers[oi];
			std::vector<FuncStmt *> found;
			visitStmts(outer->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) found.push_back(static_cast<FuncStmt *>(st)); }, [](Expr *) {});
			for (FuncStmt *n : found) {
				size_t idx = 0;
				bool direct = false;
				for (size_t i = 0; i < outer->body.size(); i++) if (outer->body[i] == n) { direct = true; idx = i; }
				if (!direct) unsup("function defined inside a block of a function", n->line, n->col);
				if (n->hasCaptures) unsup("a capture list on a nested function `define function name<<...>>` (only `define lambda function<<...>>` closures are native; use a lambda or run it with ymm)", n->line, n->col);
				std::set<const Expr *> okCalls;
				std::vector<Stmt *> after(outer->body.begin() + idx, outer->body.end());
				visitStmts(after, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::CALL) okCalls.insert(x); });
				int total = 0, ok = 0;
				for (FuncStmt *r : roots) visitStmts(r->body, [](Stmt *) {}, [&](Expr *x) {
					if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n->name && n->ffiKey.empty()) unsup("a nested function used as a value", x->line, x->col); // (an extern function is a plain C pointer call: it may be passed around)
					if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->res && static_cast<CallExpr *>(x)->res->decl == n) { total++; if (okCalls.count(x)) ok++; }
				});
				if (total != ok) unsup("call of a nested function outside its function or before its definition (the VM raises NameError)", n->line, n->col);
				nestedOk.insert(n);
				funcs.push_back(n);
				outers.push_back(n);
				roots.push_back(n);
			}
		}
		rootFuncs = std::move(roots);
		progRef = &program;
	}

bool Emitter::globalListFrozen(const std::string &g) {
		auto it = frozenCache.find(g);
		if (it != frozenCache.end()) return it->second;
		bool ok = mods.empty() && progRef;
		LetStmt *decl = nullptr;
		if (ok) for (Stmt *st : *progRef) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g) { if (decl) ok = false; decl = static_cast<LetStmt *>(st); }
			if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == g) ok = false;
		}
		if (ok && (!decl || !decl->sty || bigT(decl->sty) || constNames.count(g))) ok = false;
		if (ok) { K gk = kindOf(decl->sty); if (!(gk == K::LI || gk == K::LF)) ok = false; }
		std::set<Expr *> good;
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::MULTI_LET) ok = false;
				if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g && st != decl) ok = false;
				if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == g) ok = false;
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) ok = false;
				if (x->type == ExprType::INDEX) {
					auto *ix = static_cast<IndexExpr *>(x);
					if (ix->base->type == ExprType::VAR && ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE) good.insert(ix->base);
				} else if (x->type == ExprType::CALL) {
					auto *c = static_cast<CallExpr *>(x);
					if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "length")) for (auto *a : c->args) good.insert(a);
				} else if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					if (m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && m->res->sig[0] != '!') good.insert(m->object);
				}
			});
			visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == g && !good.count(x)) ok = false; });
		};
		if (ok) {
			for (FuncStmt *r : rootFuncs) {
				for (auto &p : r->params) if (p.name == g) ok = false;
				scan(r->body);
			}
			for (Stmt *st : *progRef) if (st->type != StmtType::FUNC && st->type != StmtType::CLASS) scan({st});
		}
		return frozenCache[g] = ok;
	}

	// `@g[i]` / `g[i]` of such a global in the return of `f`
bool Emitter::globalElemRet(const FuncStmt *f, Expr *v) {
		if (v->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(v);
		if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		const std::string &g = static_cast<VarExpr *>(ix->base)->name;
		bool shadow = false;
		for (auto &p : f->params) if (p.name == g) shadow = true;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g) shadow = true;
			if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == g) shadow = true;
		}, [](Expr *) {});
		return !shadow && globalListFrozen(g);
	}

void Emitter::checkNoCalls(Expr *e, Stmt *at) {
		visit(e, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::ModuleFunction && mainTop && at) return; // `Math.Sqrt(2.0)`, `Raylib.Color(1, 2, 3, 255)`: runs no code of the program
			if (x->type == ExprType::METHOD_CALL && !(x->res && x->res->kind == Resolved::BuiltinMethod && (x->res->owner == "bitset" || x->res->owner == "ordered_map" || (mainTop && at)))) unsup("call in a top-level initialiser", x->line, x->col);
			if (x->type != ExprType::CALL) return;
			auto *c = static_cast<CallExpr *>(x);
			if (c->nativeSpec) return; // `bitset[N]()`
			if (mainTop && at && c->sty && kindOf(c->sty) == K::HD && (c->name == "Channel" || c->name == "Mutex" || c->name == "RwLock" || c->name == "Atomic")) return; // D214: a global that all tasks share
			if (mainTop && at && !c->res && c->sty && (c->name == "Channel" || c->name == "Mutex" || c->name == "RwLock" || c->name == "Atomic")) unsup("a global " + c->name + " of " + c->sty->str() + ": the tasks cannot copy what it holds natively (a class with a field of function type, for example, is not transferred between tasks)", x->line, x->col);
			if (!mainTop || !at || !c->res) unsup("call in a top-level initialiser", x->line, x->col);
			auto k = c->res->kind;
			if (k == Resolved::Builtin || k == Resolved::ModuleFunction) return;
			if (k != Resolved::UserFunction && k != Resolved::Constructor) unsup("call in a top-level initialiser", x->line, x->col);
			std::map<std::string, int> defAt, declAt; // functions and classes: the line of their `define`; globals: the line of their `let`
			std::vector<std::pair<FuncStmt *, int>> all;
			for (Stmt *st : *mainTop) {
				if (st->type == StmtType::FUNC) { defAt[static_cast<FuncStmt *>(st)->name] = st->line; all.push_back({static_cast<FuncStmt *>(st), st->line}); }
				else if (st->type == StmtType::CLASS) {
					auto *cs = static_cast<ClassStmt *>(st);
					defAt[cs->name] = st->line;
					for (auto *body : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
						for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) all.push_back({static_cast<FuncStmt *>(ms), st->line});
				} else if (st->type == StmtType::LET) { if (!declAt.count(static_cast<LetStmt *>(st)->name)) declAt[static_cast<LetStmt *>(st)->name] = st->line; }
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (!declAt.count(n)) declAt[n] = st->line;
			}
			if (k == Resolved::UserFunction && defAt.count(c->name) && defAt[c->name] >= at->line && !classes.count(c->name)) {
				// the function is defined after this line: the VM raises NameError here (functions are not hoisted); the arguments must not run code first
				bool plain = true;
				for (auto *a : c->args) visit(a, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL || y->type == ExprType::SPREAD) plain = false; });
				if (plain) { nameErrCalls.insert(c); return; }
			}
			std::set<const FuncStmt *> seen;
			std::vector<std::pair<FuncStmt *, int>> todo;
			auto addName = [&](const std::string &n) {
				auto ci = classes.find(n);
				std::set<const FuncStmt *> ctors; // of this class and what it inherits, not every constructor of the program
				if (ci != classes.end()) for (CInfo *m : ci->second.mro) ctors.insert(m->ctors.begin(), m->ctors.end());
				for (auto &fl : all) if (fl.first->name == n || ctors.count(fl.first)) todo.push_back(fl);
			};
			addName(c->name);
			bool hooks = false; // a value that can be an object turned up: an operator, a text or a comparison of it runs a hook the text does not name
			auto hook = [&](TypeP t) {
				std::function<bool(TypeP)> data = [&](TypeP u) { // numbers, texts, None and collections of them
					if (!u || u->k == TK::Class || u->k == TK::ClassObj || u->k == TK::Any || u->k == TK::Func) return false;
					return std::all_of(u->args.begin(), u->args.end(), data);
				};
				if (hooks || data(t)) return;
				hooks = true;
				for (auto &fl : all) { const std::string &n = fl.first->name; if (n.size() > 4 && n.compare(0, 2, "__") == 0 && n.compare(n.size() - 2, 2, "__") == 0 && n != "__construct__" && n != "__destruct__") todo.push_back(fl); } // `__helper` is an ordinary method
			};
			hook(c->sty);
			for (Expr *a : c->args) visit(a, [&](Expr *y) { hook(y->sty); });
			while (!todo.empty()) {
				auto fl = todo.back();
				todo.pop_back();
				if (!seen.insert(fl.first).second) continue;
				if (fl.second >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
				visitStmts(fl.first->body, [](Stmt *) {}, [&](Expr *y) {
					hook(y->sty);
					if (y->type == ExprType::VAR) {
						auto &n = static_cast<VarExpr *>(y)->name;
						if (std::any_of(fl.first->params.begin(), fl.first->params.end(), [&](const ParamSpec &p) { return p.name == n; })) return; // its own parameter, not the global of that name
						if (declAt.count(n) && declAt[n] >= at->line) unsup("call in a top-level initialiser that reads a global declared later", x->line, x->col);
						if (defAt.count(n) && defAt[n] >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
					} else if (y->type == ExprType::CALL) addName(static_cast<CallExpr *>(y)->name);
					else if (y->type == ExprType::METHOD_CALL) addName(static_cast<MethodCallExpr *>(y)->method);
				});
			}
			if (defAt.count(c->name) && defAt[c->name] >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
		});
	}

	// ---------------------------------------------------------------------------------------------- functions
	// ---- closures (docs/closures.md) ----
void Emitter::usedNames(const std::vector<Stmt *> &body, std::set<std::string> &out) { // every variable name a body mentions, nested closures included
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(x)->name);
			else if (x->type == ExprType::LAMBDA) usedNames(static_cast<LambdaExpr *>(x)->body, out);
		});
	}

	// the names that the closures made in `body` hold by reference. A non-const `@a` counts as written whenever the closure runs (the lint guarantees the body writes it on some path),
	// so an analysis of the enclosing function that looks for writes must count every capture of that kind as one.
std::set<std::string> Emitter::capRefNames(const std::vector<Stmt *> &body, bool withConst) {
		std::set<std::string> r;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type != ExprType::LAMBDA) return;
			auto *l = static_cast<LambdaExpr *>(x);
			for (auto &c : l->captures)
				if (c.mode == CopyMode::REF && (withConst || !c.isConst)) { if (c.wildcard) usedNames(l->body, r); else r.insert(c.name); }
		});
		return r;
	}

	// the closure only lives where it was made: called at once, or bound by `let f = <lambda>` where `f` is only ever called
bool Emitter::lamLocal(const std::vector<Stmt *> &body, LambdaExpr *l) {
		bool iife = false;
		LetStmt *home = nullptr;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value == l) home = static_cast<LetStmt *>(st); },
			[&](Expr *x) { if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->callee == l) iife = true; });
		if (iife) return true;
		if (!home) return false;
		bool safe = true;
		int lets = 0;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == home->name) lets++; }, [&](Expr *x) {
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == home->name) safe = false;
			if (x->type == ExprType::LAMBDA) {
				auto *o = static_cast<LambdaExpr *>(x);
				for (auto &c : o->captures) {
					if (c.name == home->name) safe = false;
					if (c.wildcard) { std::set<std::string> u; usedNames(o->body, u); if (u.count(home->name)) safe = false; }
				}
			}
		});
		return safe && lets == 1;
	}

std::set<std::string> Emitter::capBoxScan(const std::vector<Stmt *> &body) {
		std::set<std::string> r;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type != ExprType::LAMBDA) return;
			auto *l = static_cast<LambdaExpr *>(x);
			bool anyRef = false;
			for (auto &c : l->captures) anyRef |= c.mode == CopyMode::REF;
			if (!anyRef || lamLocal(body, l)) return;
			for (auto &c : l->captures) if (c.mode == CopyMode::REF) { if (c.wildcard) usedNames(l->body, r); else r.insert(c.name); }
		});
		return r;
	}

	// LT8E: every change the statements make to the variable n is `n = v` or `n += v` of the name itself (the VM's string loop keeps the object it started on: an append or a new
	// string is not seen; an in-place method, an index store or a reference could be)
bool Emitter::strPlainWrites(const std::vector<Stmt *> &body, const std::string &n) {
		bool ok = true;
		auto rootIs = [&](Expr *e) {
			while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
			return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n;
		};
		for (auto &w : capWritten(body)) if (w == n) ok = false;
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (rootIs(t) && t->type != ExprType::VAR) ok = false; }
			else if (st->type == StmtType::DELETE) { if (rootIs(static_cast<DeleteStmt *>(st)->target)) ok = false; }
			else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (rootIs(t)) ok = false; }
		}, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL && rootIs(static_cast<MethodCallExpr *>(x)->object)) ok = false;
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && rootIs(static_cast<OwnershipExpr *>(x)->expr)) ok = false;
			else if (x->type == ExprType::LAMBDA) ok = false;
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->res && c->res->decl)
					for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++)
						if (c->res->decl->params[i].mode == CopyMode::REF && rootIs(c->args[i])) ok = false;
			}
		});
		return ok;
	}

// can the function write its `@` parameter `name`, itself or by handing it on? (a method call counts unless it is known to read)
bool Emitter::writesParam(const FuncStmt *f0, const std::string &name0) {
		std::vector<std::pair<const FuncStmt *, std::string>> todo{{f0, name0}};
		std::set<std::pair<const FuncStmt *, std::string>> seen(todo.begin(), todo.end());
		static const std::set<std::string> reads = {"get", "keys", "values", "items", "contains", "has", "has_key", "index", "find", "index_of", "count", "join", "split", "startswith", "endswith", "starts_with", "ends_with", "is_empty", "size", "first", "last", "slice", "copy", "to_list", "sum", "min", "max"};
		while (!todo.empty()) {
			const auto [f, name] = todo.back();
			todo.pop_back();
			bool w = false;
			std::set<Expr *> args; // `@name` as an argument of a known function
			auto mine = [&, &name = name](Expr *e) {
				while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
				return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name;
			};
			if (capWritten(f->body).count(name)) return true;
			visitStmts(f->body, [&](Stmt *s) {
				if (s->type == StmtType::ASSIGN) {
					auto *a = static_cast<AssignStmt *>(s);
					const bool points = a->target->type == ExprType::VAR && a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF; // `n = @y`: the name refers to y from here on, nothing is stored
					w = w || (!points && mine(a->target));
				} else if (s->type == StmtType::DELETE) w = w || mine(static_cast<DeleteStmt *>(s)->target);
				else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) w = w || mine(t);
			}, [&](Expr *x) {
				if (x->type == ExprType::INC_DEC) w = w || mine(static_cast<IncDecExpr *>(x)->expr);
				else if (x->type == ExprType::OWNERSHIP) w = w || (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && !args.count(x) && mine(static_cast<OwnershipExpr *>(x)->expr));
				else if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
					if (x->type == ExprType::METHOD_CALL && mine(static_cast<MethodCallExpr *>(x)->object) && !reads.count(static_cast<MethodCallExpr *>(x)->method)) w = true;
					const FuncStmt *d = x->res ? x->res->decl : nullptr;
					const std::vector<Expr *> &as = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
					if (!d && x->type == ExprType::CALL) // a function value: what it does with `@name` is not known
						for (size_t i = 0; i < as.size() && i < static_cast<CallExpr *>(x)->modes.size(); i++) w = w || (static_cast<CallExpr *>(x)->modes[i] == CopyMode::REF && mine(as[i]));
					for (size_t i = 0; d && i < as.size() && i < d->params.size(); i++) {
						Expr *a = as[i];
						if (a->type == ExprType::OWNERSHIP) a = static_cast<OwnershipExpr *>(a)->expr;
						if (!mine(a)) continue;
						args.insert(as[i]);
						if (d->params[i].mode == CopyMode::REF && !d->params[i].isConst && seen.insert({d, d->params[i].name}).second) todo.push_back({d, d->params[i].name});
					}
				}
			});
			if (w) return true;
		}
		return false;
	}

std::set<std::string> Emitter::mutatedNames(const std::vector<Stmt *> &body) {
		std::set<std::string> m;
		for (auto &n : capWritten(body)) m.insert(n);
		auto root = [&](Expr *e) {
			while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
			if (e && e->type == ExprType::VAR) m.insert(static_cast<VarExpr *>(e)->name);
		};
		visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) root(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::DELETE) root(static_cast<DeleteStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) root(t);
			else if (s->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(s);
				bool anyRef = false; // sp12: a loop with copies of the elements only reads the collection: a list parameter that is only iterated is bound by `const &`
				for (bool r : f->isRef) anyRef = anyRef || r;
				if (anyRef) for (auto *c : f->collections) root(c);
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL) {
				// a built-in method that only reads (`line.contains(x)`, `text.lines()`, `xs.sorted()`) does not change its receiver: a parameter that is only read through such calls stays `const &`
				static const std::set<std::string> textReads = {"contains", "lines", "starts_with", "ends_with", "find", "rfind", "count", "split", "trimmed", "index"};
				auto *mc = static_cast<MethodCallExpr *>(x);
				const bool reads = x->res && x->res->kind == Resolved::BuiltinMethod && mc->object->sty && mc->object->sty->k == TK::Str && textReads.count(mc->method);
				if (!reads) root(static_cast<MethodCallExpr *>(x)->object);
			}
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) root(static_cast<OwnershipExpr *>(x)->expr);
			else if (x->type == ExprType::INC_DEC) root(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->res && c->res->decl)
					for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++)
						if (c->res->decl->params[i].mode == CopyMode::REF) root(c->args[i]);
			}
		});
		return m;
	}

	// `*xs: T` is a tuple at run time. Natively it is a list[T] that the body may only iterate, index, and take the length of
	// (anything else would print or behave as a list): variadicGuard checks that and gives every use of the name the list type.
TypeP Emitter::kwargsDict(const ParamSpec &p) { // `**kw: T` is a dict[str, T] (run-time dict, insertion order of the call's keywords)
		if (!p.isKwargs || !p.sty || p.mode == CopyMode::REF || bigT(p.sty) || p.sty->k == TK::Enum) return nullptr;
		K k = kindOf(p.sty);
		if (!(k == K::I || k == K::F || k == K::B || k == K::S || k == K::U)) return nullptr;
		TypeP d = tDict(tStr(), p.sty);
		return kindOf(d) == K::D ? d : nullptr;
	}

void Emitter::variadicGuard(FuncStmt *f, const std::string &name, TypeP lt) {
		std::set<Expr *> ok;
		auto isVar = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
		auto allow = [&](Expr *e) { if (isVar(e)) ok.insert(e); };
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::FOR_EACH) for (auto *c : static_cast<ForEachStmt *>(st)->collections) allow(c);
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "length" &&static_cast<CallExpr *>(x)->args.size() == 1 && !static_cast<CallExpr *>(x)->callee) allow(static_cast<CallExpr *>(x)->args[0]);
			else if (x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee && (isPrintFn(static_cast<CallExpr *>(x)->name) || static_cast<CallExpr *>(x)->name == "typeof")) // S23: printed as a tuple
			{ for (Expr *a : static_cast<CallExpr *>(x)->args) if (isVar(a)) { ok.insert(a); varTuple.insert(a); } }
			else if (x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee && static_cast<CallExpr *>(x)->name == "list" && static_cast<CallExpr *>(x)->args.size() == 1) allow(static_cast<CallExpr *>(x)->args[0]); // 8L: `list(songs)`: a copy of the list
			else if (x->type == ExprType::INDEX) allow(static_cast<IndexExpr *>(x)->base);
			else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "to_list" && static_cast<MethodCallExpr *>(x)->args.empty()) allow(static_cast<MethodCallExpr *>(x)->object);
			else if (x->type == ExprType::COMPREHENSION) {
				auto *c = static_cast<CompExpr *>(x);
				allow(c->iterable);
				for (auto &cl : c->rest) allow(cl.iterable);
			}
		});
		std::vector<Expr *> uses;
		visitStmts(f->body, [&](Stmt *st) {
			auto root = [&](Expr *e) {
				while (e && e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base;
				if (isVar(e)) unsup("a variadic parameter that is assigned to", st->line, st->col);
			};
			if (st->type == StmtType::ASSIGN) root(static_cast<AssignStmt *>(st)->target);
			else if (st->type == StmtType::DELETE) root(static_cast<DeleteStmt *>(st)->target);
			else if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) root(t);
		}, [&](Expr *x) { if (isVar(x)) uses.push_back(x); });
		for (Expr *u : uses) {
			if (!ok.count(u)) unsup("a variadic parameter used as a whole (only a loop, an index and length() are native)", u->line, u->col);
			u->sty = lt;
		}
	}

// a function that returns a vector: the native result is a copy, the VM returns the very vector of a reference parameter or a global (probed), so only fresh values and plain locals are taken
static bool vecReturnsOwned(FuncStmt *f) {
	bool ok = true;
	std::set<std::string> refs;
	for (auto &p : f->params) if (p.mode == CopyMode::REF) refs.insert(p.name);
	Emitter::visitStmts(f->body, [&](Stmt *st) {
		if (st->type != StmtType::RETURN) return;
		Expr *v = static_cast<ReturnStmt *>(st)->value;
		if (!v) { ok = false; return; }
		if (v->type == ExprType::VAR) { if (refs.count(static_cast<VarExpr *>(v)->name)) ok = false; else for (auto &p : f->params) if (p.name == static_cast<VarExpr *>(v)->name && p.isConst) ok = false; }
		else if (!(v->type == ExprType::VECTOR || v->type == ExprType::BINARY || v->type == ExprType::CALL || v->type == ExprType::METHOD_CALL)) ok = false;
	}, [](Expr *) {});
	return ok;
}

std::string Emitter::paramDecl(const ParamSpec &p, const std::set<std::string> &mut, int line, int col) {
		K k = kindOf(p.sty);
		if (k == K::N && p.sty && p.sty->k == TK::None && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs) return "std::nullptr_t " + VN(p.name); // LT2: a parameter of type None
		if (k == K::X || k == K::N || k == K::TO || objKeyed(p.sty)) unsup("parameter type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
		if (k == K::TL || (k == K::VC && (p.isVariadic || p.isKwargs || p.mode == CopyMode::DEEP || (p.isConst && p.mode == CopyMode::REF)))) unsup("vector or list-tuple parameter", line, col);
		if (k == K::VC) return (p.mode == CopyMode::REF ? "ys::Vec &" : p.isConst ? "const ys::Vec &" : "ys::Vec ") + VN(p.name); // a vector argument is copied into the callee (the VM copies it); `@v` binds the caller's vector
		if ((p.isVariadic || p.isKwargs) && k != K::I && k != K::F && k != K::B && k != K::S && !(k == K::O && variadicList(p)) && !(k == K::U && (variadicList(p) || kwargsDict(p)))) unsup("variadic parameter of type " + p.sty->str(), line, col);
		if (p.isKwargs) {
			TypeP dt = kwargsDict(p);
			if (!dt) unsup("keyword-collecting parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
			return (mut.count(p.name) ? cppT(dt) + " " : "const " + cppT(dt) + " &") + VN(p.name);
		}
		if (p.isVariadic) {
			TypeP lt = variadicList(p);
			if (!lt) unsup("variadic parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
			return cppT(lt) + " " + VN(p.name); // the callee owns a copy of the arguments
		}
		if (isSpan(p.sty)) return nativeCpp(p.sty) + " " + VN(p.name); // D187: a view (pointer and length), passed by value
		std::string t = cppK(k, p.sty);
		bool boxed = isCellKind(k) && boxedNames.count(p.name);
		if (p.mode == CopyMode::DEEP && k == K::G && deepScalarList(p.sty) && !boxed && !capBoxParam(p)) { /* 8D: the callee copies the cells at the top of its body (prologue) */ }
		else if (p.mode == CopyMode::DEEP && (k == K::G || k == K::D || k == K::SE || k == K::FN)) unsup("a `$` parameter that holds objects or shared cells (the VM copies the argument, with its __clone__ hook)", line, col); // S17: it was passed as the caller's object
		if (bigT(p.sty)) {
			if (p.mode == CopyMode::REF) { // the caller's own variable, declared bigint too
				if (p.sty->k != TK::BigInt || p.isConst || capBoxParam(p)) unsup("a reference parameter of type bigint", line, col);
				return "ys::IOwn &" + VN(p.name);
			}
			return "ys::I " + PN(p.name); // owned by the callee: turned into a ys::IOwn (a BigInt) at the top of its body
		}
		if (cellP.count(&p)) return "const ys::Cp<" + t + "> &" + VN(p.name);
		if (p.mode == CopyMode::REF) {
			if (boxed) unsup("a reference parameter that is put in a list", line, col);
			if (constRefP.count(&p) || p.isConst) return "const " + t + " &" + VN(p.name); // `@const x`: also takes a const variable or a temporary (8J: for a union the call binds a converted copy)
			return t + " &" + VN(p.name);
		}
		if (capBoxParam(p)) return t + " " + PN(p.name); // moved into a heap box at the top of the function (a closure holds it by reference)
		if (k == K::D || k == K::T || k == K::SE || k == K::FN || k == K::NM || k == K::U) return mut.count(p.name) ? t + " " + VN(p.name) : "const " + t + " &" + VN(p.name);
		if (boxed) return t + " " + PN(p.name); // copied into a shared cell at the top of the function
		if (k == K::RG && p.sty && p.sty->k == TK::Bytes && !mut.count(p.name)) return "const " + t + " &" + VN(p.name); // a bytes the function only reads: bound as it is (the call sites copy when the call can write a bytes)
		if (isCellKind(k)) return mut.count(p.name) ? t + " " + VN(p.name) : "const " + t + " &" + VN(p.name);
		return t + " " + VN(p.name);
	}

bool Emitter::intRangeExpr(Expr *e) {
		auto isInt = [&](Expr *x) { return !x || (x->sty && (x->sty->k == TK::Int)); };
		if (e->type == ExprType::RANGE) { auto *r = static_cast<RangeExpr *>(e); return isInt(r->start) && isInt(r->end) && isInt(r->step); }
		if (e->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(e); if (c->name != "range" || c->callee) return false; for (auto *a : c->args) if (!isInt(a)) return false; return true; }
		if (e->type == ExprType::VAR) return intRangeVars.count(static_cast<VarExpr *>(e)->name) > 0;
		return false;
	}

FnInfo *Emitter::refVariant(FnInfo &base, unsigned mask, int line, int col) {
		auto key = std::make_pair((const FuncStmt *)base.f, mask);
		auto it = variantF.find(key);
		if (it != variantF.end()) return &fns[it->second];
		if (base.cls || base.f->isCached || base.retRef || base.retElem >= 0 || base.f->returnsRef || base.f->hasCaptures || !base.f->defaultRetArgs.empty()) unsup("an @ argument to a parameter that is not a reference parameter (this function)", line, col);
		FuncStmt *nf = new FuncStmt(*base.f);
		for (size_t i = 0; i < nf->params.size() && i < 31; i++) if (mask & (1u << i)) nf->params[i].mode = CopyMode::REF;
		FnInfo fi = base;
		fi.f = nf;
		fi.cpp = base.cpp + "_r" + std::to_string(mask);
		fi.params.clear();
		fi.decls.clear();
		fi.copyIn.clear();
		fi.argNames.clear();
		fi.cref.clear();
		fi.bref.clear();
		prepFn(fi);
		fns[nf] = fi;
		variantF[key] = nf;
		pendingVariants.push_back(nf);
		return &fns[nf];
	}

FnInfo *Emitter::constVariant(FnInfo &base, unsigned mask, int line, int col) {
		auto key = std::make_pair((const FuncStmt *)base.f, 0x80000000u | mask);
		auto it = variantF.find(key);
		if (it != variantF.end()) return &fns[it->second];
		if (base.cls || base.f->isCached || base.retRef || base.retElem >= 0 || base.f->returnsRef || base.f->hasCaptures || !base.f->defaultRetArgs.empty()) unsup("a const variable passed with @ (the VM raises ConstError)", line, col);
		for (size_t i = 0; i < base.f->params.size() && i < 31; i++) if (mask & (1u << i)) {
			const std::string &pn = base.f->params[i].name;
			bool bad = false;
			visitStmts(base.f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == pn && a->op != TokenType::ASSIGN) { Expr *r = a->value; if (!(r->type == ExprType::NUMBER || r->type == ExprType::STRING || r->type == ExprType::BOOL || r->type == ExprType::VAR)) bad = true; } }
				if (st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::FUNC) bad = true;
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA || x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) bad = true;
				if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<MethodCallExpr *>(x)->object)->name == pn) bad = true;
			});
			if (bad) unsup("a const variable passed with @ to a parameter the function uses in another way than reading or assigning", line, col);
		}
		FuncStmt *nf = new FuncStmt(*base.f);
		for (size_t i = 0; i < nf->params.size() && i < 31; i++) if (mask & (1u << i)) constRefP.insert(&nf->params[i]);
		FnInfo fi = base;
		fi.f = nf;
		fi.cpp = base.cpp + "_c" + std::to_string(mask);
		fi.params.clear();
		fi.decls.clear();
		fi.copyIn.clear();
		fi.argNames.clear();
		fi.cref.clear();
		fi.bref.clear();
		prepFn(fi);
		fns[nf] = fi;
		variantF[key] = nf;
		pendingVariants.push_back(nf);
		return &fns[nf];
	}

// The same function for an inner list whose cell can carry a const mark: the parameter is the cell, and a write through it raises ConstError as `rows[i].append(v)` does
FnInfo *Emitter::cellVariant(FnInfo &base, unsigned mask, int line, int col) {
		auto key = std::make_pair((const FuncStmt *)base.f, 0x40000000u | mask);
		auto it = variantF.find(key);
		if (it != variantF.end()) return &fns[it->second];
		if (base.cls || base.f->isCached || base.retRef || base.retElem >= 0 || base.f->returnsRef || base.f->hasCaptures || !base.f->defaultRetArgs.empty()) unsup("an inner list that may be const passed to a function of this kind", line, col);
		FuncStmt *nf = new FuncStmt(*base.f);
		for (size_t i = 0; i < nf->params.size() && i < 30; i++) if (mask & (1u << i)) cellP.insert(&nf->params[i]);
		FnInfo fi = base;
		fi.f = nf;
		fi.cpp = base.cpp + "_k" + std::to_string(mask);
		fi.params.clear();
		fi.decls.clear();
		fi.copyIn.clear();
		fi.argNames.clear();
		fi.cref.clear();
		fi.bref.clear();
		prepFn(fi);
		fns[nf] = fi;
		variantF[key] = nf;
		pendingVariants.push_back(nf);
		return &fns[nf];
	}

// `return m && 127`: what the results of a small function lie in, whatever its arguments are
const rng::Table *Emitter::resultRange(const Resolved *r) {
	if (!r->decl || !fns.count(r->decl) || !(r->kind == Resolved::UserFunction || r->kind == Resolved::Method) || !r->decl->retSty || r->decl->retSty->k != TK::Int) return nullptr;
	auto known = resultR.find(r->decl);
	if (known == resultR.end()) {
		known = resultR.emplace(r->decl, rng::Table()).first; // (a function that calls itself: nothing known)
		const FuncStmt *f = r->decl;
		size_t n = 0;
		visitStmts(f->body, [&](Stmt *) { n++; }, [](Expr *) {});
		bool one = n <= 12;
		if (r->kind == Resolved::Method) { directWrites(f); for (const FuncStmt *g : wMethods[f->name]) if (g != f && sameTree(g, f)) one = false; } // (an override may run)
		if (one) {
			rng::Facts got;
			got.retLo = INT64_MIN;
			got.retHi = INT64_MAX;
			computeFacts(const_cast<FuncStmt *>(f), &noNodes, &got);
			if (got.retSeen && (got.retLo != INT64_MIN || got.retHi != INT64_MAX)) known->second = {got.retLo, got.retHi, 1, true};
		}
	}
	return known->second.n ? &known->second : nullptr;
}

void Emitter::computeFacts(FuncStmt *f, const std::set<const void *> *assume, rng::Facts *only, const rng::Entry *entry) {
		if (!proofsOn) return;
		if (!refPosBuilt) {
			refPosBuilt = true;
			for (auto &kv : fns) for (size_t i = 0; i < kv.first->params.size(); i++) if (kv.first->params[i].mode == CopyMode::REF) refPosMap[kv.first->name].insert(i);
		}
		rng::Hooks h;
		h.refParam = [&](const std::string &n, size_t pos) { auto it = refPosMap.find(n); return it != refPosMap.end() && it->second.count(pos) > 0; };
		h.isGlobal = [&](const std::string &n) { auto it = scopes.front().find(n); return it != scopes.front().end() && it->second.global; };
		h.result = [&](const Resolved *r) { return resultRange(r); };
		h.intConst = [&](const std::string &n, long long &v) { auto it = scopes.front().find(n); if (it == scopes.front().end() || !it->second.global || !it->second.litc) return false; v = it->second.lval; return true; };
		h.enumRange = [&](const std::string &n, long long &lo, long long &hi) {
			auto it = enumMembers.find(n);
			if (it == enumMembers.end() || it->second.empty()) return false;
			lo = hi = it->second.front().second.i;
			for (auto &m : it->second) { if (m.second.isStr || m.second.isF) return false; lo = std::min(lo, m.second.i); hi = std::max(hi, m.second.i); }
			return true;
		};
		if (f->captures.empty()) h.table = [&](const std::string &n) -> const rng::Table * { auto it = scopes.front().find(n); return it != scopes.front().end() && it->second.global && !it->second.table.empty() ? &it->second.tab : nullptr; };
		bool userCode = false, userNoSelf = false; // anything that can run user code or hold an object: a list parameter could then be changed behind the function's back
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->sty && (x->sty->k == TK::Class || x->sty->k == TK::ClassObj) && !(x->res && x->res->kind == Resolved::EnumMember) && !(x->type == ExprType::VAR && x->sty->k == TK::ClassObj)) userCode = userNoSelf = true; // (reading `Mark.GREEN` or the name `Mark` runs nothing)
			if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::BINARY || x->type == ExprType::LAMBDA) && x->res && x->res->kind != Resolved::Builtin && x->res->kind != Resolved::BuiltinMethod && x->res->kind != Resolved::ModuleFunction && x->res->kind != Resolved::EnumMember) {
				userCode = true;
				if (!(x->type == ExprType::CALL && x->res->kind == Resolved::UserFunction && x->res->decl == f)) userNoSelf = true;
			}
			if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && !x->res) userCode = userNoSelf = true;
			if (x->type == ExprType::LAMBDA) userCode = userNoSelf = true;
		});
		bool otherCalls = false; // B4: the only calls are to itself and to built-ins (nothing else counts a frame)
		visitStmts(f->body, [](Stmt *st) { (void)st; }, [&](Expr *x) {
			if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
			bool self = x->type == ExprType::CALL && x->res && x->res->kind == Resolved::UserFunction && x->res->decl == f;
			bool bi = x->res && (x->res->kind == Resolved::Builtin || x->res->kind == Resolved::BuiltinMethod || x->res->kind == Resolved::ModuleFunction);
			if (!self && !bi) otherCalls = true;
		});
		bool nested = false;
		visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC || st->type == StmtType::CLASS || st->type == StmtType::TRY) nested = true; }, [](Expr *) {});
		rng::Facts nf = rng::analyze(f, f->params, f->body, h, userCode, assume, entry);
		if (assume || entry) { if (only) *only = std::move(nf); return; } // D226: the facts under an assumption belong to one versioned copy: not merged
		if (std::getenv("YS_DEBUG_PROOFS")) fprintf(stderr, "proofs %s: rec=%d user=%d other=%d nested=%d\n", f->name.c_str(), (int)nf.recOk, (int)userCode, (int)otherCalls, (int)nested);
		if (nf.recOk && !userNoSelf && !otherCalls && !nested) recInfo[f] = {nf.recParam, nf.recLo};
		for (auto *p : nf.safe) rf.safe.insert(p);
		for (auto *p : nf.nonneg) rf.nonneg.insert(p);
		for (auto *p : nf.inb) rf.inb.insert(p);
		for (auto *p : nf.halve) rf.halve.insert(p);
		for (auto &kv : nf.cand) rf.cand[kv.first] = kv.second;
		for (auto &kv : nf.term) { long long &t = rf.term[kv.first]; t = std::max(t, kv.second); }
	}

// The test at the entry of f that lets the range analysis drop more checks: its int parameters lie in [0, H - 1], H the highest bit of a mask in a test `(x && M) === 0` (there x is inside
// 0..H-1 when it was inside -H..2H-1), and the list fields of `self` that it indexes hold as many elements as the indexes it can then prove want. Returns the C++ condition and the facts
// that hold after it ("" when nothing is gained). A list field only counts when f and what it calls cannot resize it or give it another list (fieldLenStable).
std::string Emitter::entryGuard(FuncStmt *f, FnInfo &fi, rng::Facts &got) {
		std::set<long long> highs = {0};
		rng::maskHighs(f->body, highs);
		// without a mask test: an int parameter that ends a counted loop (`for i in 0..n`) is assumed in [1, 2^40], which keeps `i * K` and a division by n in 64 bits for any K below 2^23
		const bool counts = highs.size() == 1;
		if (counts) highs.insert(1LL << 40);
		std::set<std::string> bounds;
		std::set<const void *> heavy; // the `*`, `//`, `%` inside such loops: the second copy only pays when it frees one of them (a checked `+` is not worth a second copy of the function)
		if (counts) visitStmts(f->body, [&](Stmt *st) {
			if (st->type != StmtType::FOR_EACH) return;
			bool bound = false;
			for (Expr *c : static_cast<ForEachStmt *>(st)->collections)
				if (c->type == ExprType::RANGE && static_cast<RangeExpr *>(c)->end && static_cast<RangeExpr *>(c)->end->type == ExprType::VAR) { bounds.insert(static_cast<VarExpr *>(static_cast<RangeExpr *>(c)->end)->name); bound = true; }
			if (bound) visitStmt(st, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::STAR || static_cast<BinExpr *>(x)->op == TokenType::FLOOR_DIV || static_cast<BinExpr *>(x)->op == TokenType::MOD)) heavy.insert(x); });
		}, [](Expr *) {});
		std::vector<std::string> params, fields;
		std::map<std::string, std::string> fieldC;
		for (auto &p : f->params) if (p.sty && p.sty->k == TK::Int && !bigT(p.sty) && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && (!counts || bounds.count(p.name))) params.push_back(p.name);
		if (fi.cls && !counts) {
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type != ExprType::INDEX) return;
				Expr *b = static_cast<IndexExpr *>(x)->base;
				if (b->type != ExprType::GET || !b->sty || b->sty->k != TK::List || static_cast<GetExpr *>(b)->object->type != ExprType::VAR || static_cast<VarExpr *>(static_cast<GetExpr *>(b)->object)->name != "self") return;
				const std::string &n = static_cast<GetExpr *>(b)->name;
				if (!fsfx(n, b->sty).empty() || fieldC.count(n) || !fieldLenStable(f, n)) return;
				fieldC[n] = TF(n);
				fields.push_back(n);
			});
		}
		if (params.empty() && fields.empty()) return "";
		// A second copy only pays in a function with a loop, when the test frees arithmetic from its overflow checks (`+ - *` that cannot leave 64 bits, `% //` of non-negative numbers, and so
		// the variables that hold the results become plain ints): list reads alone are not worth it (the loop versioning of the nest planner does the same at a smaller price, and the bigger
		// code made a recursive search 36 % slower), and in straight-line code the test costs as much as it saves (make and unmake got slower)
		bool looped = false, recursive = false;
		visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::WHILE || st->type == StmtType::DO_WHILE || st->type == StmtType::FOR || st->type == StmtType::FOR_EACH) looped = true; },
			[&](Expr *x) { if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && x->res && x->res->decl == f) recursive = true; });
		if (!looped || recursive) return "";
		auto arith = [&](const rng::Facts &g) { size_t n = 0; for (auto *k : g.safe) n += !rf.safe.count(k) && (!counts || heavy.count(k)); for (auto *k : g.nonneg) n += !rf.nonneg.count(k) && (!counts || heavy.count(k)); return n; };
		auto gain = [&](const rng::Facts &g) { size_t n = arith(g); for (auto *k : g.inb) n += !rf.inb.count(k); return n; };
		std::map<std::string, long long> len; // the length each field is assumed to have
		auto run = [&](long long h, const std::vector<std::string> &ps, const std::vector<std::string> &fs, rng::Facts &out) {
			rng::Entry en;
			if (h > 0) for (auto &n : ps) en.params[n] = counts ? rng::mk(1, h) : rng::mk(0, h - 1);
			for (auto &n : fs) en.fields[n] = len.count(n) ? len[n] : 1 << 16;
			computeFacts(f, nullptr, &out, &en);
			return gain(out);
		};
		long long bestH = -1;
		size_t best = 0, bestArith = 0;
		for (long long h : highs) { rng::Facts g; size_t n = run(h, params, fields, g); if (arith(g) > 0 && n > best) { best = n; bestArith = arith(g); bestH = h; got = std::move(g); } }
		if (!bestArith) return "";
		for (auto &kv : got.need) len[kv.first] = kv.second;
		for (auto *list : {&params, &fields})  // drop what the proofs do not need
			for (size_t i = 0; i < list->size();) {
				std::vector<std::string> ps = params, fs = fields;
				auto &sub = list == &params ? ps : fs;
				sub.erase(sub.begin() + i);
				rng::Facts g;
				if (run(bestH, ps, fs, g) >= best) { list->erase(list->begin() + i); got = std::move(g); } else i++;
			}
		std::string cond;
		if (bestH > 0) for (auto &n : params) cond += (cond.empty() ? "" : " && ") + (counts ? "(uint64_t)" + VN(n) + " - 1ULL < " : "(uint64_t)" + VN(n) + " < ") + std::to_string(bestH) + "ULL";
		for (auto &n : fields) if (len.count(n)) cond += (cond.empty() ? "" : " && ") + fieldC[n] + ".size() >= " + std::to_string(len[n]) + "ULL";
		return cond;
	}

// sp8: the text `std::vector<T>{a, b, c}` of a list literal of scalars as `std::array<T, 3>{a, b, c}` (the literal lives on the stack); anything else comes back unchanged
std::string litArray(const std::string &base) {
	if (base.rfind("std::vector<", 0) != 0 || base.back() != '}') return base;
	size_t lb = base.find(">{");
	std::string in = lb == std::string::npos ? std::string() : base.substr(lb + 2, base.size() - lb - 3);
	bool ok = !in.empty() && in.find('<') == std::string::npos && in.find('"') == std::string::npos && in.find('\'') == std::string::npos && in.find('{') == std::string::npos && in.find('[') == std::string::npos;
	size_t cnt = 1;
	int depth = 0;
	for (char c : in) { if (c == '(') depth++; else if (c == ')') depth--; else if (c == ',' && depth == 0) cnt++; }
	if (!ok || depth != 0) return base;
	return "std::array<" + base.substr(12, lb - 12) + ", " + std::to_string(cnt) + ">{" + in + "}";
}

	// a list access the range analysis proved inside the list: no bounds check (ys::atu), else the checked one
std::string Emitter::atR(const std::string &base0, const std::string &iv, const std::string &where, const void *ix, bool bigIdx) {
		std::string base = iv.rfind("ys::later", 0) == 0 ? base0 : litArray(base0);
		if (proofsOn && !bigIdx && (rf.inb.count(ix) || verFast.count(ix) || (guardMode && gf.inb.count(ix)))) return "ys::atu(" + base + ", " + iv + ")";
		auto vf = verFlags.find(ix);
		if (proofsOn && !bigIdx && vf != verFlags.end()) return "(" + vf->second + " ? ys::atu(" + base + ", " + iv + ") : ys::at(" + base + ", " + iv + ", " + where + "))";
		return "ys::at(" + base + ", " + iv + ", " + where + ")";
	}

std::string Emitter::atW(const std::string &base, const std::string &iv, const std::string &where, const void *ix) {
		if (proofsOn && (rf.inb.count(ix) || verFast.count(ix) || (guardMode && gf.inb.count(ix)))) return "ys::atu(" + base + ", " + iv + ")";
		auto vf = verFlags.find(ix);
		if (proofsOn && vf != verFlags.end()) return "(" + vf->second + " ? ys::atu(" + base + ", " + iv + ") : ys::at_w(" + base + ", " + iv + ", " + where + "))";
		return "ys::at_w(" + base + ", " + iv + ", " + where + ")";
	}

	// B7: the plain local lists a loop body appends to once per turn (a statement of the body itself, not inside an `if` or an inner loop): their C++ names, to reserve room before the loop
bool litNum(Expr *x, double &v) {
	v = 0;
	if (!x) return true;
	const bool neg = x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS;
	if (neg) x = static_cast<BinExpr *>(x)->right;
	auto *n = x && x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : nullptr;
	if (!n || n->isFloat || n->fw || !(std::fabs(n->val) < 9007199254740992.0)) return false; // 2**53 + 1, which range_check refuses, reads as 2**53 here
	v = neg ? -n->val : n->val;
	return true;
}

// how often a loop runs when its range is written with literals, or its list written out; HUGE_VAL: not known here
double literalTurns(ForEachStmt *f) {
	if (f->collections.size() != 1 || !f->collections[0]) return HUGE_VAL;
	Expr *c = f->collections[0];
	if (c->type == ExprType::LIST) {
		for (Expr *x : static_cast<ListExpr *>(c)->elements) if (!x || x->type == ExprType::SPREAD) return HUGE_VAL;
		return (double)static_cast<ListExpr *>(c)->elements.size();
	}
	if (c->type != ExprType::RANGE) return HUGE_VAL;
	auto *r = static_cast<RangeExpr *>(c);
	double a = 0, b = 0, s = 1;
	if (!r->startInclusive || !litNum(r->start, a) || !litNum(r->end, b) || (r->step && !litNum(r->step, s)) || s == 0) return HUGE_VAL;
	const double n = r->endInclusive ? std::floor((b - a) / s) + 1 : std::ceil((b - a) / s);
	return n > 0 ? n : 0;
}

// A loop with a few literal turns whose body runs no other loop and no code of the program: no other task gets a turn inside it (ys::tk::tick), the loop or the call around it gives the turns
bool Emitter::shortLoop(ForEachStmt *f) {
	if (literalTurns(f) > 64) return false;
	bool ok = true;
	std::set<const Expr *> part; // what is only looked into: the object of a field, the list of an index
	std::function<bool(TypeP)> objects = [&](TypeP t) {
		if (!t) return false;
		if (t->k == TK::Class || t->k == TK::ClassObj || t->k == TK::Func || t->k == TK::Any || objects(t->ret)) return true;
		for (TypeP a : t->args) if (objects(a)) return true;
		return false;
	};
	auto see = [&](Expr *x) {
		if (x->type == ExprType::GET) part.insert(static_cast<GetExpr *>(x)->object);
		else if (x->type == ExprType::INDEX) part.insert(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::COMPREHENSION || x->type == ExprType::LAMBDA) ok = false;
		else if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
			const Resolved *r = x->res;
			if (!r || !(r->kind == Resolved::Builtin || r->kind == Resolved::BuiltinMethod || (r->kind == Resolved::ModuleFunction && r->owner == "Math"))) ok = false;
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->callee) part.insert(static_cast<CallExpr *>(x)->callee);
			if (x->type == ExprType::METHOD_CALL && r && r->kind == Resolved::ModuleFunction) part.insert(static_cast<MethodCallExpr *>(x)->object);
		}
	};
	visitStmts(f->body, [&](Stmt *s) {
		switch (s->type) {
		case StmtType::LET: case StmtType::MULTI_LET: case StmtType::ASSIGN: case StmtType::EXPR: case StmtType::IF: case StmtType::RETURN: case StmtType::BREAK: case StmtType::CONTINUE: break;
		case StmtType::SKIP: ok = ok && sw::plainSkip(s); break;
		default: ok = false;
		}
	}, see);
	visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (objects(x->sty) && !part.count(x)) ok = false; }); // any other use of an object can run a method of its class
	return ok;
}

// The lists the turns of a counted loop append to. Room is only capacity: nothing a program can see depends on it, so a guess may be wrong
std::vector<Emitter::Fill> Emitter::fillsOf(const std::vector<Stmt *> &body) {
	std::vector<Fill> r;
	if (!proofsOn) return r;
	std::set<std::string> declared;
	visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name); }, [](Expr *) {});
	std::function<void(const std::vector<Stmt *> &, double, bool, bool)> walk = [&](const std::vector<Stmt *> &ss, double turns, bool sure, bool inner) {
		for (Stmt *st : ss) {
			if (!st) continue;
			switch (st->type) {
			case StmtType::EXPR: {
				Expr *x = static_cast<ExprStmt *>(st)->expr;
				if (!x || x->type != ExprType::METHOD_CALL) break;
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->method != "append" || m->args.size() != 1 || m->object->type != ExprType::VAR) break;
				const std::string &n = static_cast<VarExpr *>(m->object)->name;
				VarInfo *vi = find(n);
				if (!vi || declared.count(n) || vi->boxed || vi->dyn || vi->viaRef || vi->refElem || vi->borrowed || vi->eref || vi->isAlias || vi->cpp.empty()) break;
				if (!(vi->k == K::LI || vi->k == K::LF || vi->k == K::LB || vi->k == K::G || vi->k == K::LO)) break;
				auto it = std::find_if(r.begin(), r.end(), [&](const Fill &f) { return f.list == vi->cpp; });
				if (it == r.end()) it = r.insert(r.end(), Fill{vi->cpp});
				it->most += turns;
				it->sure = it->sure && sure;
				it->inner = it->inner || inner;
				break;
			}
			case StmtType::IF: {
				auto *i = static_cast<IfStmt *>(st);
				walk(i->body, turns, false, inner);
				for (auto &el : i->elifs) walk(el.second, turns, false, inner);
				walk(i->elseBody, turns, false, inner);
				break;
			}
			case StmtType::FOR_EACH: { auto *l = static_cast<ForEachStmt *>(st); const double n = literalTurns(l); walk(l->body, n == 0 ? 0 : turns * n, sure && std::isfinite(n), true); break; }
			case StmtType::WHILE: walk(static_cast<WhileStmt *>(st)->body, HUGE_VAL, false, true); break;
			case StmtType::DO_WHILE: walk(static_cast<DoWhileStmt *>(st)->body, HUGE_VAL, false, true); break;
			case StmtType::FOR: walk(static_cast<ForStmt *>(st)->body, HUGE_VAL, false, true); break;
			case StmtType::SWITCH: for (auto &c : static_cast<SwitchStmt *>(st)->cases) walk(c.body, turns, false, inner); walk(static_cast<SwitchStmt *>(st)->defaultBody, turns, false, inner); break;
			case StmtType::TRY: walk(static_cast<TryStmt *>(st)->tryBlock, turns, false, inner); break;
			default: break;
			}
			visitStmts({st}, [&](Stmt *in) { if (in->type == StmtType::CONTINUE || in->type == StmtType::SKIP || in->type == StmtType::BREAK || in->type == StmtType::RETURN) sure = false; }, [](Expr *) {}); // what follows may not run
		}
	};
	walk(body, 1, true, false);
	return r;
}

// what a loop writes in front of itself and at the start of a turn. turns: its number of turns as C++ text, known: that number if it is known here; span: `start, pos, stop`; walked: the list it runs over
Emitter::Room Emitter::roomFor(ForEachStmt *f, const std::string &turns, double known, const std::string &span, const std::string &walked) {
	Room r;
	for (const Fill &l : fillsOf(f->body)) {
		if (l.list == walked || roomMade.count(l.list) || known == 0 || l.most == 0) continue;
		const double all = known * l.most; // (HUGE_VAL: not known)
		if ((l.sure || all <= 64) && all < 1e15) r.front.push_back("ys::reserve_for(" + l.list + ", " + std::to_string((long long)all) + ");\n");
		else if (l.sure && l.most < 1e6) r.front.push_back("ys::reserve_for(" + l.list + ", " + (l.most == 1 ? turns : turns + " * " + std::to_string((long long)l.most)) + ");\n");
		else if (l.inner) {
			const std::string had = tmp("had");
			r.front.push_back("const size_t " + had + " = " + l.list + ".size();\n");
			r.turn.push_back("ys::room_ahead(" + l.list + ", " + had + ", " + span + ");\n");
			continue; // (the inner loops still make room for a turn of theirs)
		} else if (l.most < 1e3) r.front.push_back("ys::reserve_few(" + l.list + ", " + (l.most == 1 ? turns : turns + " * " + std::to_string((long long)l.most)) + ");\n");
		else continue;
		r.made.push_back(l.list);
	}
	return r;
}
void Emitter::bodyWithRoom(ForEachStmt *f, const Room &room, std::string &out, int d) {
	const std::set<std::string> around = roomMade;
	roomMade.insert(room.made.begin(), room.made.end());
	for (const std::string &l : room.turn) out += ind(d) + l;
	bodyOf(f, out, d);
	roomMade = around;
}

// The emitter writes a statement expression `({ stmts; value; })` (a GCC extension cl.exe lacks) as "\001 stmts; value; })": "\001" stands for
// the `({`. This pass turns each into the immediately-invoked lambda `[&]() { stmts; return value; }()`, which GCC inlines at -O1 and up.
size_t skipLit(const std::string &s, size_t i) { // s[i] is a quote: the index after the literal
	char q = s[i++];
	while (i < s.size() && s[i] != q) i += s[i] == '\\' ? 2 : 1;
	return i + 1;
}

std::string lowerStmtExprs(const std::string &s) {
	std::string out;
	out.reserve(s.size() + s.size() / 8);
	for (size_t i = 0; i < s.size();) {
		char c = s[i];
		if (c == '"' || c == '\'') { size_t e = skipLit(s, i); out.append(s, i, e - i); i = e; continue; }
		if (c != '\001') { out += c; i++; continue; }
		size_t j = i + 1;
		int depth = 1; // the `{` of `({` is the sentinel
		while (j < s.size()) {
			char d = s[j];
			if (d == '"' || d == '\'') { j = skipLit(s, j); continue; }
			if (d == '{' || d == '\001') depth++;
			else if (d == '}' && --depth == 0) break;
			j++;
		}
		std::string body = lowerStmtExprs(s.substr(i + 1, j - i - 1));
		i = j + 2; // `})`
		size_t last = body.find_last_not_of(" \t\n");
		if (last == std::string::npos || body[last] != ';') { out += "[&]() __attribute__((always_inline)) {" + body + "}()"; continue; }
		body.resize(last); // drop the final ';'
		size_t st = 0; // start of the last statement: after the last top-level ';' or statement-ending '}'
		int d2 = 0;
		for (size_t k = 0; k < body.size(); k++) {
			char d = body[k];
			if (d == '"' || d == '\'') { k = skipLit(body, k) - 1; continue; }
			if (d == '(' || d == '{' || d == '[') d2++;
			else if (d == ')' || d == ']') d2--;
			else if (d == '}') {
				d2--;
				size_t n = body.find_first_not_of(" \t\n", k + 1);
				if (d2 == 0 && n != std::string::npos && (isalpha((unsigned char)body[n]) || body[n] == '_') && body.compare(n, 4, "else") != 0) st = k + 1;
			} else if (d == ';' && d2 == 0) st = k + 1;
		}
		size_t b = body.find_first_not_of(" \t\n", st);
		bool noValue = b == std::string::npos;
		for (const char *kw : {"if", "for", "while", "do", "switch", "{"}) if (!noValue && body.compare(b, strlen(kw), kw) == 0 && (kw[0] == '{' || !isalnum((unsigned char)body[b + strlen(kw)]))) noValue = true;
		if (noValue) out += "[&]() __attribute__((always_inline)) {" + body + "; }()";
		else out += "[&]() __attribute__((always_inline)) {" + body.substr(0, st) + " return " + body.substr(b) + "; }()";
	}
	return out;
}

} // namespace ysemit


using namespace ysemit;

std::string gOneWorkerWhy;
std::string gAlsoRefused;
void strictSetTaskFlags(const std::string &flags, bool usesSpawn) { gTaskFlags = flags; gSpawnTicks = usesSpawn && kNativeTasks; }


bool strictEmitCpp(const std::vector<Stmt *> &program, const std::string &scriptName, std::string &cpp, std::string &why) {
	gUsesConc = false;
	gOneWorkerWhy.clear();
	gAlsoRefused.clear();
	gUsesMeth = false;
	gUsesThreads = false;
	Emitter em;
	try {
		try {
			if (!em.run(program, scriptName, cpp)) return false;
		} catch (const Unsup &u) { // (an object held in place where the emitter has no text for it: the handles are the known way)
			if (gValCls.empty() && gMsgTuples.empty()) throw;
			if (getenv("YS_VALUES_LOG")) fprintf(stderr, "value classes: refused with objects in place (%s at %d:%d), written with handles\n", u.what.c_str(), u.line, u.col);
			struct Off { Off() { gNoValues = gNoMsgTuples = true; } ~Off() { gNoValues = gNoMsgTuples = false; } } off;
			gUsesConc = gUsesMeth = gUsesThreads = false;
			gOneWorkerWhy.clear();
			cpp.clear();
			Emitter again;
			if (!again.run(program, scriptName, cpp)) return false;
		}
		if (getenv("YMM_GNU_STMT_EXPR")) { // benchmark baseline: the GCC statement expressions the emitter used to write
			std::string g;
			for (char c : cpp) { if (c == '\001') g += "({"; else g += c; }
			cpp = g;
		} else cpp = lowerStmtExprs(cpp);
		std::set<std::string> callees;
		cpp = resolveNames(cpp, callees);
		{ // sp16: `return std::string("x", 1)` (also as a ternary result) is an out-of-line construct in libstdc++; up to 8 bytes ys::slit builds it with inline pushes (elsewhere the plain form keeps a function's size, and so its inlining, as it was)
			static const std::string pre = "std::string(\"";
			std::string r;
			r.reserve(cpp.size());
			size_t at = 0, from;
			while ((from = cpp.find(pre, at)) != std::string::npos) {
				size_t i = from + pre.size();
				while (i < cpp.size() && cpp[i] != '"') i += cpp[i] == '\\' ? 2 : 1;
				bool ok = i + 4 < cpp.size() && cpp[i + 1] == ',' && cpp[i + 2] == ' ' && cpp[i + 3] >= '1' && cpp[i + 3] <= '8' && cpp[i + 4] == ')';
				r.append(cpp, at, from - at);
				bool pos = (from >= 7 && (cpp.compare(from - 7, 7, "return ") == 0 || cpp.compare(from - 2, 2, "? ") == 0 || cpp.compare(from - 2, 2, ": ") == 0)) || (from >= 12 && cpp.compare(from - 12, 12, "std::string(") == 0);
				if (ok && pos) { r += "ys::slit(" + cpp.substr(from + 12, i - from - 11) + ", " + cpp[i + 3] + ")"; at = i + 5; }
				else { r += pre; at = from + pre.size(); }
			}
			r.append(cpp, at, std::string::npos);
			cpp = std::move(r);
		}
		cpp = polishCpp(cpp, callees);
		cpp = shapeCpp(cpp);
		cpp = ysemit::pickRtHeaders(formatCpp(cpp));
		return true;
	} catch (const Unsup &u) {
		why = u.what + " at " + std::to_string(u.line % 1000000) + ":" + std::to_string(u.col);
		if (u.line >= 1000000) why += " (file " + em.fileNames[u.line / 1000000] + ")";
		else { // (refused before the lines carry their file: name the files that have a node there)
			std::string files;
			auto look = [&](const std::vector<Stmt *> &prog, const std::string &name) {
				bool hit = false;
				auto sf = [&](Stmt *x) { if (x->line == u.line && x->col == u.col) hit = true; };
				auto ef = [&](Expr *x) { if (x->line == u.line && x->col == u.col) hit = true; };
				for (Stmt *st : prog) {
					sf(st);
					if (st->type == StmtType::FUNC) Emitter::visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef);
					else if (st->type == StmtType::CLASS)
						for (auto *body : {&static_cast<ClassStmt *>(st)->publicBody, &static_cast<ClassStmt *>(st)->privateBody, &static_cast<ClassStmt *>(st)->protectedBody})
							for (Stmt *m : *body) { sf(m); if (m->type == StmtType::FUNC) Emitter::visitStmts(static_cast<FuncStmt *>(m)->body, sf, ef); }
					else Emitter::visitStmts({st}, sf, ef);
				}
				if (hit) files += (files.empty() ? "" : " or ") + name;
			};
			look(program, scriptName + ".ymm");
			for (auto &m : em.mods) look(m.program, m.path);
			if (!files.empty()) why += " (file " + files + ")";
		}
		return false;
	}
}

