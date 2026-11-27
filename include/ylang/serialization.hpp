
#ifndef SERIALIZATION_HPP
#define SERIALIZATION_HPP

#include "ylang/objects.hpp"
#include <iostream>
#include <string>
#include <cstdint>

// Forward declarations
void saveValue(const Value &v, std::ostream &os);
Value loadValue(std::istream &is);
void saveChunk(Chunk *chunk, std::ostream &os);
Chunk *loadChunk(std::istream &is);

void saveString(const std::string &str, std::ostream &os);

std::string loadString(std::istream &is);

void saveChunk(Chunk *chunk, std::ostream &os);

Chunk *loadChunk(std::istream &is);

void saveFunction(FunctionObject *func, std::ostream &os);

FunctionObject *loadFunction(std::istream &is);

void saveValue(const Value &v, std::ostream &os);

Value loadValue(std::istream &is);

void saveValues(const std::vector<Value> &vals, std::ostream &os);

std::vector<Value> loadValues(std::istream &is);

// .ymc file = magic + format version + where the source was + the chunk. Bump the version when the layout changes.
constexpr uint32_t YMC_FORMAT_VERSION = 1;
// the .ymm a compiled file came from: lets errors quote the source line while the file is unchanged
struct CompiledSource {
	std::string path;
	uint64_t size = 0, hash = 0;
};
uint64_t hashSource(const std::string &text);
void saveCompiled(Chunk *chunk, std::ostream &os, const CompiledSource &src);
// throws std::runtime_error with a readable message for a missing/other version header or a truncated/corrupt file
Chunk *loadCompiled(std::istream &is, CompiledSource &src);

#endif // SERIALIZATION_HPP
