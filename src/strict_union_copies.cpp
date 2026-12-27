// Union parameters of plain values (docs/union-templates.md): in a native build `define function f(p: int | float)` gets one C++ copy per member type
// (f[int], f[float]), and a union copy for a call whose argument is a union itself. The function becomes a generic of the native pass only (type parameter
// `__U<position>` with the union as its constraint), so the machinery of src/strict_generic.cpp makes the copies. The VM and the diagnostics see the program as written.
#include "ylang/strict_check.hpp"
#include "ylang/lexer.hpp"
#include "strict_walk.hpp"
#include <map>
#include <set>

static const size_t kMaxCopies = 12; // per function, the union copies counted: two parameters of two types (3 * 3), or of three and two (4 * 3)

static bool plainUnion(const TypeSpec *t) { // only int, float, bool and str: other unions gain little or nothing (docs/union-templates.md)
	if (!t || t->alts.size() < 2 || t->isRef || t->isConst || t->isJson) return false;
	for (auto &a : t->alts) {
		bool plain = a->base == ValueType::INT || a->base == ValueType::FLOAT || a->base == ValueType::BOOL || a->base == ValueType::STRING;
		if (!plain || !a->isPlain() || !a->defaults.empty() || a->isRef || a->isConst) return false;
	}
	return true;
}

// the parameter keeps the value it was given: nothing in the function assigns it, takes it by reference or hands it to a function that can
static bool onlyRead(const std::vector<Token> &t, size_t body, const std::string &name, const std::set<std::string> &refFunctions) {
	std::vector<bool> refCall; // per open parenthesis: the arguments of a function with a `@` parameter
	int inRef = 0;
	for (size_t q = body; q < t.size(); q++) {
		if (t[q].type == TokenType::LPAREN) {
			refCall.push_back(t[q - 1].type == TokenType::IDENTIFIER && refFunctions.count(t[q - 1].value));
			inRef += refCall.back();
		} else if (t[q].type == TokenType::RPAREN && !refCall.empty()) {
			inRef -= refCall.back();
			refCall.pop_back();
		}
		if (t[q].type != TokenType::IDENTIFIER || t[q].value != name || t[q - 1].type == TokenType::DOT) continue;
		if (inRef || t[q - 1].type == TokenType::AT || t[q - 1].type == TokenType::INCREMENT || t[q - 1].type == TokenType::DECREMENT) return false;
		if (t[q - 1].type == TokenType::MOD && t[q + 1].type == TokenType::ASSIGN) continue; // the name of an argument: `g(%p = 1)`
		if (t[q + 1].type == TokenType::IS) // `if p is int as @n: {`: n writes p
			for (size_t k = q + 2; k + 1 < t.size() && t[k].type != TokenType::LBRACE; k++)
				if (t[k].value == "as" && t[k + 1].type == TokenType::AT) return false;
		int depth = 0;
		for (size_t k = q + 1; k < t.size() && (t[k].line == t[k - 1].line || t[k - 1].type == TokenType::COMMA); k++) { // `p = 1`, `p += 1`, `p++`, `p, q = 1, 2`
			TokenType tt = t[k].type;
			const std::string &v = t[k].value;
			if (tt == TokenType::LPAREN || tt == TokenType::LBRACKET) depth++;
			else if (tt == TokenType::RPAREN || tt == TokenType::RBRACKET) { if (--depth < 0) break; }
			if (depth) continue;
			if (tt == TokenType::ASSIGN || tt == TokenType::COLON_EQ || tt == TokenType::INCREMENT || tt == TokenType::DECREMENT) return false;
			if (k == q + 1 && v.size() >= 2 && v.back() == '=' && v != "==" && v != "!=" && v != "<=" && v != ">=" && v != "===" && v != "!==") return false;
			if (tt != TokenType::COMMA && tt != TokenType::IDENTIFIER && tt != TokenType::DOT) break; // no longer a list of targets
		}
	}
	return true;
}

std::vector<UnionCopied> markUnionCopies(const std::vector<Stmt *> &program, const std::vector<Token> &tokens, const std::set<std::string> &skip) {
	std::vector<UnionCopied> done;
	std::map<std::string, int> defs;
	std::set<std::string> asValue, refFunctions;
	auto refs = [&](const FuncStmt *f) { for (auto &p : f->params) if (p.mode == CopyMode::REF) refFunctions.insert(f->name); };
	auto collect = [&](Stmt *s) {
		if (s->type == StmtType::FUNC) refs(static_cast<FuncStmt *>(s));
		else if (s->type == StmtType::CLASS)
			for (auto *b : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->privateBody, &static_cast<ClassStmt *>(s)->protectedBody})
				for (Stmt *m : *b) if (m && m->type == StmtType::FUNC) refs(static_cast<FuncStmt *>(m));
	};
	for (Stmt *s : program) if (s) collect(s);
	for (auto &kv : gRefParams) for (bool r : kv.second) if (r) refFunctions.insert(kv.first); // imported ones and local functions too
	for (size_t i = 1; i + 1 < tokens.size(); i++) { // a name that is used other than in a call is a function value: it needs the one signature that was written
		if (tokens[i].type != TokenType::IDENTIFIER) continue;
		if (tokens[i - 1].type == TokenType::FUNCTION) defs[tokens[i].value]++;
		else if (tokens[i + 1].type != TokenType::LPAREN || tokens[i - 1].type == TokenType::DOT) asValue.insert(tokens[i].value);
	}
	for (Stmt *s : program) {
		if (!s || s->type != StmtType::FUNC) continue;
		auto *f = static_cast<FuncStmt *>(s);
		if (!f->typeParams.empty() || !f->gsrc || f->isCached || f->hasCaptures || !f->ffiKey.empty() || defs[f->name] != 1 || asValue.count(f->name) || skip.count(f->name)) continue;
		const auto &t = f->gsrc->tokens;
		size_t body = 1;
		while (body < t.size() && t[body].type != TokenType::LBRACE) body++;
		size_t copies = 1;
		for (size_t i = 0; i < f->params.size(); i++) {
			ParamSpec &p = f->params[i];
			if (!plainUnion(p.spec.get()) || p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || p.defaultValue || copies * (p.spec->alts.size() + 1) > kMaxCopies) continue;
			if (!p.isConst && !onlyRead(t, body, p.name, refFunctions)) continue;
			copies *= p.spec->alts.size() + 1;
			f->typeParams.push_back("__U" + std::to_string(i));
			f->typeBounds.push_back(p.spec);
			f->typeDefaults.push_back(nullptr);
		}
		if (!f->typeParams.empty()) done.push_back({f->name, f->line, t.size() > 1 ? t[t.size() - 2].line : f->line});
	}
	return done;
}

// the functions an error of the rewritten program is about: they go back to one version with a variant
std::set<std::string> unionCopiesToDrop(const std::vector<Diagnostic> &errors, const std::vector<UnionCopied> &done) {
	std::set<std::string> drop;
	auto names = [](const std::string &text, const std::string &name) {
		for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at + 1)) {
			auto word = [&](size_t i) { return i < text.size() && (std::isalnum((unsigned char)text[i]) || text[i] == '_'); };
			if (!(at && word(at - 1)) && !word(at + name.size())) return true;
		}
		return false;
	};
	for (auto &d : errors) {
		size_t before = drop.size();
		for (auto &u : done)
			if ((d.line >= u.firstLine && d.line <= u.lastLine) || names(d.title, u.name)) drop.insert(u.name);
		if (drop.size() == before && before == 0) // about none of them in particular
			for (auto &u : done) drop.insert(u.name);
	}
	return drop;
}
