
#ifndef ASSEMBLER_HPP
#define ASSEMBLER_HPP

#include "objects.hpp"
#include "serialization.hpp"
#include <iostream>
#include <sstream>
#include <string>

std::string opToMnemonic(OpCode op);

OpCode mnemonicToOp(const std::string &mn);

std::string escapeString(const std::string &s);

std::string unescapeString(const std::string &s);

struct AssemblyState {
	std::map<FunctionObject *, int> funcToId;
	std::vector<FunctionObject *> funcs;

	int getId(FunctionObject *f);

	void collect(Chunk *c);
};

void saveChunkAssembly(Chunk *chunk, std::ostream &os, AssemblyState &state, std::string indent = "");

void saveAssembly(Chunk *mainChunk, std::ostream &os, const CompiledSource *src = nullptr);

Chunk *loadChunkAssembly(std::istream &is, std::map<int, FunctionObject *> &funcs);

// throws std::runtime_error when the .version line is missing or another version
Chunk *loadAssembly(std::istream &is, CompiledSource *src = nullptr);

// Cheap structural check of a loaded program (not a full verifier): known opcodes, whole instructions,
// constant indexes and jump targets inside the chunk, line tables as long as the code. Throws runtime_error.
void verifyChunk(Chunk *chunk);

#endif // ASSEMBLER_HPP
