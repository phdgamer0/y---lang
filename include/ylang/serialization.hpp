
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
// Version 1: no flags. Version 2 (written only for a `#mode=strict` file, so other files stay byte-identical) adds a flags byte
// after the source hash (bit 0: strict). Both are read.
constexpr uint32_t YMC_FORMAT_VERSION = 1;
constexpr uint32_t YMC_FORMAT_VERSION_FLAGS = 2;
// the .ymm a compiled file came from: lets errors quote the source line while the file is unchanged
struct CompiledSource {
	std::string path;
	uint64_t size = 0, hash = 0;
	bool strict = false; // made from a `#mode=strict` file that passed the strict checks
	bool release = false; // `-c --release`: fixed-width arithmetic wraps instead of raising OverflowError
};
uint64_t hashSource(const std::string &text);
void saveCompiled(Chunk *chunk, std::ostream &os, const CompiledSource &src);
// throws std::runtime_error with a readable message for a missing/other version header or a truncated/corrupt file
Chunk *loadCompiled(std::istream &is, CompiledSource &src);

#endif // SERIALIZATION_HPP
