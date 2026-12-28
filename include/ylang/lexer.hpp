#pragma once
#ifndef YLANG_LEXER_HPP
#define YLANG_LEXER_HPP
#include "types.hpp"
#include "errors.hpp"
#include <vector>
enum class TokenType {
	LET,
	DEFINE,
	FUNCTION,
	RETURN,
	IF,
	ELSE_IF,
	ELSE,
	FOR,
	WHILE,
	DO,
	THEN,
	BREAK,
	CONTINUE,
	SKIP,
	DELETE,
	TRUE,
	FALSE,
	AT,
	DOLLAR,
	DOT_DOT,
	DOT_DOT_DOT,
	CONST,
	ASSERT,
	FSTRING,
	BYTES, // b"...": the value holds the raw bytes
	SWITCH,
	CASE,
	DEFAULT,
	IDENTIFIER,
	NUMBER,
	STRING,
	INCREMENT,
	DECREMENT,
	TRY,
	THROW,
	CATCH,
	FINALLY,
	IMPORT,
	FROM,
	ASSIGN,
	ARROW,
	LPAREN,
	RPAREN,
	COLON,
	COMMA,
	LBRACE,
	RBRACE,
	LBRACKET,
	RBRACKET,
	COLON_EQ,
	BITWISE_AND,
	BITWISE_OR,
	BITWISE_XOR,
	BITWISE_NOT,
	BITWISE_SHL,
	BITWISE_SHR,
	BITWISE_AND_EQ,
	BITWISE_OR_EQ,
	BITWISE_XOR_EQ,
	BITWISE_NOT_EQ,
	BITWISE_SHL_EQ,
	BITWISE_SHR_EQ,
	PLUS_PLUS,
	MINUS_MINUS,
	HASHTAG,
	PLUS,
	MINUS,
	STAR,
	SLASH,
	DOT,
	PLUS_EQ,
	MINUS_EQ,
	STAR_EQ,
	DIV_EQ,
	FLOOR_DIV,
	FLOOR_DIV_EQ,
	MOD,
	MOD_EQ,
	GT,
	LT,
	EQ,
	STRICT_EQ,
	STRICT_NEQ,
	GTE,
	LTE,
	NEQ,
	POW,
	POW_EQ,
	IS,
	IN,
	IS_IN,
	IS_NOT,
	IS_NOT_IN,
	PROTECTED,
	AND,
	OR,
	NOT,
	XOR,
	NAND,
	NOR,
	NXOR,
	AND_EQ,
	OR_EQ,
	XOR_EQ,
	CACHED,
	LAMBDA,
	OMIT,
	CLASS,
	INHERITS,
	PUBLIC,
	PRIVATE,
	END
};
struct Token {
	TokenType type;
	string value;
	int line;
	int col;
	vector<std::pair<int, int>> map{}; // f-strings: source (line, col) of each char of value
};
// problems the lexer found (unterminated strings, stray characters); it keeps going, the driver reports them
inline std::vector<LangError> lexErrors;
// the file being lexed (<<import>> / <<engrave>> paths are relative to it) and the -D NAME[=value] flags (they act as <<replace>> macros)
inline std::string lexSourcePath;
// while a module is read, relative paths in it (<<import>>, and the generics of the files it imports: see Parser::Parser) count from the module's folder
struct LexPathScope {
	std::string saved = lexSourcePath;
	explicit LexPathScope(const std::string &file) { lexSourcePath = file; }
	~LexPathScope() { lexSourcePath = saved; }
	LexPathScope(const LexPathScope &) = delete;
	LexPathScope &operator=(const LexPathScope &) = delete;
};
inline std::vector<std::pair<std::string, std::string>> lexDefines;
TokenType keywordType(const string &w);
vector<Token> tokenize(const string &code, std::unordered_map<std::string, std::string>& macros);
vector<Token> tokenize(const string &code);
// the `#mode=...` line at the head of a file. cleaned: the text with that line blanked (same line and column numbers);
// errors: unknown mode, mode set twice. A `#mode` anywhere else is a lexer error (misplaced-mode-pragma).
struct PragmaInfo {
	bool found = false, strict = false;
	int line = 0;
	bool module = false;	  // `#module` / `#module name`: the file is a module (it is imported, never run)
	string moduleName;		  // the optional name after `#module`
	int moduleLine = 0, moduleCol = 0;
	vector<LangError> errors;
	string cleaned;
};
PragmaInfo scanPragma(const string &code);
// -------------------- ERROR SYSTEM --------------------

#endif // YLANG_LEXER_HPP
