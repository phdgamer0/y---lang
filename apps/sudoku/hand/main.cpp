// Hand-written C++17 version of apps/sudoku/src/main.ymm: same algorithm (bit masks, fewest-candidates cell first),
// same output. Messages of uncaught errors on stderr are short, not the y-- diagnostics; stdout and exit status are equal.
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

constexpr int ALL = 511;

struct PuzzleError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

// xoshiro128** seeded as Random.Generator (src/stdymm/generator.ymm)
class Generator {
	uint32_t s0, s1, s2, s3;
	static uint32_t mix(uint64_t v) {
		uint32_t x = (uint32_t)v;
		x = ((x >> 16) ^ x) * 73244475u;
		x = ((x >> 16) ^ x) * 73244475u;
		return (x >> 16) ^ x;
	}
	static uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

public:
	explicit Generator(int64_t seed) {
		uint64_t lo = (uint64_t)seed % 4294967296ull, hi = ((uint64_t)seed / 4294967296ull) % 4294967296ull;
		s0 = mix(lo + 1640531527ull);
		s1 = mix(hi + 3281063054ull + s0);
		s2 = mix(lo + hi + 4921594581ull + s1);
		s3 = mix(lo + 2 * hi + 6562126108ull + s2);
		if (!s0 && !s1 && !s2 && !s3) s0 = 1;
	}
	uint32_t next_u32() {
		uint32_t result = rotl(s1 * 5, 7) * 9;
		uint32_t t = s1 << 9;
		s2 ^= s0;
		s3 ^= s1;
		s1 ^= s2;
		s0 ^= s3;
		s2 ^= t;
		s3 = rotl(s3, 11);
		return result;
	}
	uint32_t below(uint32_t n) {
		uint64_t limit = 4294967296ull - 4294967296ull % n;
		uint32_t u = next_u32();
		while (u >= limit) u = next_u32();
		return u % n;
	}
	std::vector<int> permutation(int n) {
		std::vector<int> r(n);
		for (int i = 0; i < n; i++) r[i] = i;
		for (int i = n - 1; i > 0; i--) std::swap(r[i], r[below(i + 1)]);
		return r;
	}
};

static inline int box_of(int r, int c) { return r / 3 * 3 + c / 3; }

// the number of set bits of every 9-bit mask, as the y-- program keeps it; -DHAND_POPCOUNT uses the instruction instead (measured separately)
static const std::array<int, 512> BIT_COUNTS = [] {
	std::array<int, 512> t{};
	for (int m = 0; m < 512; m++) for (int k = 0; k < 9; k++) t[m] += m >> k & 1;
	return t;
}();
static inline int bit_count(int m) {
#ifdef HAND_POPCOUNT
	return __builtin_popcount(m);
#else
	return BIT_COUNTS[m];
#endif
}

class Sudoku {
public:
	std::array<int, 81> cells{};
	std::array<int, 9> rows{}, cols{}, boxes{};
	int nodes = 0, solutions = 0;

	explicit Sudoku(const std::string &text) {
		if (text.size() != 81) throw PuzzleError("a puzzle has 81 cells, not " + std::to_string(text.size()));
		for (int i = 0; i < 81; i++) {
			char ch = text[i];
			if (ch == '.' || ch == '0') continue;
			if (ch < '0' || ch > '9') throw PuzzleError(std::string("bad character '") + ch + "' at cell " + std::to_string(i));
			if (!put(i / 9, i % 9, ch - '0'))
				throw PuzzleError(std::string(1, ch) + " at row " + std::to_string(i / 9 + 1) + ", column " + std::to_string(i % 9 + 1) + " breaks the rules");
		}
	}
	bool put(int r, int c, int v) {
		int bit = 1 << (v - 1);
		if (((rows[r] | cols[c] | boxes[box_of(r, c)]) & bit) != 0) return false;
		cells[r * 9 + c] = v;
		rows[r] |= bit;
		cols[c] |= bit;
		boxes[box_of(r, c)] |= bit;
		return true;
	}
	int clear_cell(int r, int c) {
		int v = cells[r * 9 + c];
		if (v == 0) return 0;
		int keep = ALL ^ (1 << (v - 1));
		cells[r * 9 + c] = 0;
		rows[r] &= keep;
		cols[c] &= keep;
		boxes[box_of(r, c)] &= keep;
		return v;
	}
	int candidates(int r, int c) const { return ALL & ~(rows[r] | cols[c] | boxes[box_of(r, c)]); }
	// counts solutions up to `limit`; the board holds the first one when limit is 1
	bool search(int limit) {
		nodes++;
		int best = -1, best_mask = 0, fewest = 10;
		for (int i = 0; i < 81; i++) {
			if (cells[i] != 0) continue;
			int mask = candidates(i / 9, i % 9);
			int n = bit_count(mask);
			if (n < fewest) {
				best = i;
				best_mask = mask;
				fewest = n;
				if (n <= 1) break;
			}
		}
		if (best < 0) {
			solutions++;
			return solutions >= limit;
		}
		for (int v = 1; v < 10; v++) {
			if ((best_mask & (1 << (v - 1))) == 0) continue;
			put(best / 9, best % 9, v);
			if (search(limit)) return true;
			clear_cell(best / 9, best % 9);
		}
		return false;
	}
	std::string line() const {
		std::string s;
		for (int v : cells) s += (char)('0' + v);
		return s;
	}
	std::string display() const {
		std::string out;
		for (int r = 0; r < 9; r++) {
			if (r % 3 == 0 && r > 0) out += "------+-------+------\n";
			for (int c = 0; c < 9; c++) {
				int v = cells[r * 9 + c];
				out += v == 0 ? '.' : (char)('0' + v);
				if (c == 8) out += '\n';
				else out += (c % 3 == 2) ? " | " : " ";
			}
		}
		out.pop_back();
		return out;
	}
};

static std::string trimmed(const std::string &s) {
	size_t a = s.find_first_not_of(" \t\r\n\f\v"), b = s.find_last_not_of(" \t\r\n\f\v");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static int solve_file(const std::string &path) {
	std::ifstream f(path);
	if (!f) {
		std::cerr << "error[E0045 FileNotFoundError]: Cannot find or open file: " << path << "\n";
		std::exit(1);
	}
	int bad = 0, number = 0;
	long total_nodes = 0;
	std::string raw;
	while (std::getline(f, raw)) {
		std::string text = trimmed(raw);
		if (text.empty() || text[0] == '#') continue;
		number++;
		try {
			Sudoku s(text);
			if (s.search(1)) {
				std::cout << "#" << number << " solved in " << s.nodes << " nodes: " << s.line() << "\n";
				if (number == 1) std::cout << s.display() << "\n";
				total_nodes += s.nodes;
			} else {
				std::cout << "#" << number << " has no solution (" << s.nodes << " nodes)\n";
				bad++;
			}
		} catch (const PuzzleError &e) {
			std::cout << "#" << number << " rejected: " << e.what() << "\n";
			bad++;
		}
	}
	std::cout << "nodes " << total_nodes << " bad " << bad << "\n";
	return bad;
}

static int64_t to_int(const char *s) {
	char *end;
	errno = 0;
	long long v = std::strtoll(s, &end, 10);
	if (end == s || *end || errno) {
		std::cerr << "error[E0023 ValueError]: Invalid literal for int(): '" << s << "'\n";
		std::exit(1);
	}
	return v;
}

static void make(int64_t seed, int64_t clues) {
	if (clues < 22 || clues > 81) throw PuzzleError("clues must be 22 .. 81");
	Generator rng(seed);
	Sudoku s(std::string(81, '.'));
	std::vector<int> first = rng.permutation(9);
	for (int c = 0; c < 9; c++) s.put(0, c, first[c] + 1);
	s.search(1);
	int left = 81;
	for (int i : rng.permutation(81)) {
		if (left <= clues) break;
		int v = s.clear_cell(i / 9, i % 9);
		Sudoku probe(s.line());
		probe.search(2);
		if (probe.solutions != 1) s.put(i / 9, i % 9, v);
		else left--;
	}
	std::cout << s.display() << "\n" << s.line() << "\nclues " << left << "\n";
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	if (argc < 2) {
		std::cerr << "usage: sudoku solve FILE | make SEED CLUES\n";
		return 2;
	}
	try {
		if (std::string(argv[1]) == "solve") {
			if (argc < 3) { std::cerr << "error[E0031 IndexError]: List index out of range\n"; return 1; }
			int bad = solve_file(argv[2]);
			std::cout.flush();
			return bad > 0 ? 1 : 0;
		}
		if (argc < 4) { std::cerr << "error[E0031 IndexError]: List index out of range\n"; return 1; }
		int64_t seed = to_int(argv[2]), clues = to_int(argv[3]);
		make(seed, clues);
	} catch (const PuzzleError &e) {
		std::cout.flush();
		std::cerr << "error: " << e.what() << "\n";
		return 1;
	}
	return 0;
}
