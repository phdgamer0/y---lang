// A small C++ lexer over the emitted text (strings, raw strings, characters, comments and preprocessor lines are one token each), shared by the passes that rewrite or format it.
#pragma once
#include "strict_emit_internal.hpp"

namespace ysemit {

enum class CTK { Id, Num, Str, Chr, Comment, Pre, Punct, Space };

struct CTok {
	CTK k;
	size_t a, b; // [a, b) in the text
};

bool idStart(char c);
bool idChar(char c);
std::vector<CTok> lexCpp(const std::string &s);

} // namespace ysemit
