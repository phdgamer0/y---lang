#pragma once
#include <string>

// The text between the branches of `if ... else if ... else`. cl nests every `else if` and stops after about 80 of them (error C1061), so a long
// chain goes on in an `if` of its own every 50 branches; `flag` says that no branch was taken yet. A short chain is written as it always was.
class IfChain {
	std::string flag;
	int branch = 1;
	bool open = false;

public:
	IfChain(size_t branches, const std::string &name) : flag(branches > 50 ? name : "") {}
	std::string begin(const std::string &indent) const { return flag.empty() ? "" : indent + "{\n" + indent + "bool " + flag + " = false;\n"; }
	// in front of the `if` of every branch but the first
	std::string next(const std::string &indent) {
		if (flag.empty() || branch++ % 50 != 0) return "else ";
		std::string r = "else " + flag + " = true;\n" + (open ? indent + "}\n" : "") + indent + "if (" + flag + ") {\n" + indent + flag + " = false;\n" + indent;
		open = true;
		return r;
	}
	std::string end(const std::string &indent) const { return flag.empty() ? "" : (open ? indent + "}\n" : "") + indent + "}\n"; }
};
