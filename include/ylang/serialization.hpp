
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
// Versions 3 and 4 (concurrency, 2026-12-20; written only by a program that spawns or has closure captures, others stay byte-identical): 3 = 1 and
// 4 = 2, and every chunk ends with the names of its closure captures (TransferError texts name them) and may hold OP_BREAK / OP_CONTINUE as the
// early-exit markers of a program that spawns. Versions 1 and 2 files load as before (capture names show as '?').
constexpr uint32_t YMC_FORMAT_VERSION = 1;
constexpr uint32_t YMC_FORMAT_VERSION_FLAGS = 2;
constexpr uint32_t YMC_FORMAT_VERSION_CAPS = 3;
constexpr uint32_t YMC_FORMAT_VERSION_FLAGS_CAPS = 4;
// Versions 5 and 6 (D172; written only by a program with more than 256 names and constants in one function, others stay byte-identical): 5 = 3 and
// 6 = 4, and the code may hold OP_WIDE (the high byte of the next instruction's name operand).
constexpr uint32_t YMC_FORMAT_VERSION_WIDE = 5;
constexpr uint32_t YMC_FORMAT_VERSION_FLAGS_WIDE = 6;
inline bool g_ymcNeedsWide = false; // set by the compiler: an OP_WIDE was emitted in this process
inline bool g_ymcNeedsCaps = false; // set by the compiler: a closure with captures or a `spawn` was compiled in this process
inline uint32_t ymcVersionFor(bool flags) { if (g_ymcNeedsWide) return flags ? YMC_FORMAT_VERSION_FLAGS_WIDE : YMC_FORMAT_VERSION_WIDE; return flags ? (g_ymcNeedsCaps ? YMC_FORMAT_VERSION_FLAGS_CAPS : YMC_FORMAT_VERSION_FLAGS) : (g_ymcNeedsCaps ? YMC_FORMAT_VERSION_CAPS : YMC_FORMAT_VERSION); }
inline bool ymcVersionKnown(uint64_t v) { return v >= YMC_FORMAT_VERSION && v <= YMC_FORMAT_VERSION_FLAGS_WIDE; }
inline bool ymcVersionHasFlags(uint64_t v) { return v == YMC_FORMAT_VERSION_FLAGS || v == YMC_FORMAT_VERSION_FLAGS_CAPS || v == YMC_FORMAT_VERSION_FLAGS_WIDE; }
inline bool ymcVersionHasCaps(uint64_t v) { return v >= YMC_FORMAT_VERSION_CAPS; }
// the .ymm a compiled file came from: lets errors quote the source line while the file is unchanged
struct CompiledSource {
	std::string path;
	uint64_t size = 0, hash = 0;
	bool strict = false; // made from a `#mode=strict` file that passed the strict checks
	bool module = false; // made from a `#module` file: running it is refused (it is imported by programs)
	bool release = false; // `-c --release`: fixed-width arithmetic wraps instead of raising OverflowError
};
uint64_t hashSource(const std::string &text);
void saveCompiled(Chunk *chunk, std::ostream &os, const CompiledSource &src);
// throws std::runtime_error with a readable message for a missing/other version header or a truncated/corrupt file
Chunk *loadCompiled(std::istream &is, CompiledSource &src);

#endif // SERIALIZATION_HPP
