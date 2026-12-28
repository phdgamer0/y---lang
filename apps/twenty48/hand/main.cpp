// Hand-written C++17 version of apps/twenty48/src/main.ymm: same rules, same expectimax (move order a w d s, chance nodes over the free
// cells in row-major order with tiles 2 (0.9) and 4 (0.1), same heuristic with its float sums taken in the same order), same
// Random.Generator (as in apps/bourse/hand), same output.
// Differs: the grid is a 4x4 int array in a struct (the program has list[list[int]] and copies it with $), log2i is a count-leading-zeros
// instead of a cached shift loop (cells are positive), int() accepts only values that fit an int64, an uncaught IndexError / ValueError of
// the argument parsing prints "error: Class: message" and exits 1 (the VM prints its full diagnostic).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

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
	int64_t below(int64_t n) {
		uint64_t limit = 4294967296ull - 4294967296ull % n;
		uint32_t u = next_u32();
		while (u >= limit) u = next_u32();
		return u % n;
	}
};

static inline int log2i(int v) { return v > 1 ? 31 - __builtin_clz((unsigned)v) : 0; }

struct Grid {
	int c[4][4] = {};
	int64_t score = 0;

	int freeCells(int (&out)[16]) const {
		int n = 0;
		for (int r = 0; r < 4; r++)
			for (int k = 0; k < 4; k++)
				if (c[r][k] == 0) out[n++] = r * 4 + k;
		return n;
	}
	// the new grid, or false when nothing moves
	bool moved(char dir, Grid &res) const {
		const bool tr = dir == 'w' || dir == 's', rev = dir == 'd' || dir == 's';
		int g[4][4], out[4][4];
		for (int r = 0; r < 4; r++)
			for (int k = 0; k < 4; k++) g[r][k] = tr ? c[k][r] : c[r][k];
		int64_t gained = 0;
		for (int r = 0; r < 4; r++) {
			int row[4], line[4] = {0, 0, 0, 0}, n = 0;
			for (int k = 0; k < 4; k++) row[k] = rev ? g[r][3 - k] : g[r][k];
			bool canMerge = false;
			for (int k = 0; k < 4; k++) {
				int v = row[k];
				if (v == 0) continue;
				if (canMerge && line[n - 1] == v) { line[n - 1] *= 2; gained += v * 2; canMerge = false; }
				else { line[n++] = v; canMerge = true; }
			}
			for (int k = 0; k < 4; k++) out[r][k] = rev ? line[3 - k] : line[k];
		}
		bool same = true;
		for (int r = 0; r < 4; r++)
			for (int k = 0; k < 4; k++) {
				res.c[r][k] = tr ? out[k][r] : out[r][k];
				if (res.c[r][k] != c[r][k]) same = false;
			}
		if (same) return false;
		res.score = score + gained;
		return true;
	}
	bool stuck() const {
		Grid t;
		for (char d : {'w', 'a', 's', 'd'}) if (moved(d, t)) return false;
		return true;
	}
	int bestTile() const {
		int m = 0;
		for (auto &row : c) for (int v : row) if (v > m) m = v;
		return m;
	}
	double heuristic() const {
		int empties = 0;
		double smooth = 0.0, mono = 0.0;
		for (int r = 0; r < 4; r++) {
			for (int k = 0; k < 4; k++) {
				const int v = c[r][k];
				if (v == 0) { empties++; continue; }
				if (k < 3 && c[r][k + 1] > 0) smooth -= std::abs(log2i(v) - log2i(c[r][k + 1]));
				if (r < 3 && c[r + 1][k] > 0) smooth -= std::abs(log2i(v) - log2i(c[r + 1][k]));
				mono += log2i(v) * (r + k);
			}
		}
		return score * 0.05 + empties * 12.5 + smooth * 1.5 + mono * 0.8;
	}
};

static std::string commas(int64_t v) {
	std::string s = std::to_string(v < 0 ? -v : v), out;
	for (size_t i = 0; i < s.size(); i++) {
		if (i && (s.size() - i) % 3 == 0) out += ',';
		out += s[i];
	}
	return v < 0 ? "-" + out : out;
}
static void show(const Grid &g, std::string &out) {
	for (int r = 0; r < 4; r++) {
		for (int k = 0; k < 4; k++) {
			std::string cell = g.c[r][k] == 0 ? "." : std::to_string(g.c[r][k]);
			out.append(cell.size() < 6 ? 6 - cell.size() : 0, ' ');
			out += cell;
		}
		out += '\n';
	}
	out += "score " + commas(g.score) + "\n";
}

static void spawnTile(Grid &g, Generator &rng) {
	int fr[16];
	int n = g.freeCells(fr);
	if (n == 0) return;
	int f = fr[rng.below(n)];
	g.c[f / 4][f % 4] = rng.below(10) == 0 ? 4 : 2;
}

static double expect(const Grid &g, int depth, bool chance) {
	if (depth == 0) return g.heuristic();
	if (chance) {
		int fr[16];
		int n = g.freeCells(fr);
		if (n == 0) return g.heuristic();
		double total = 0.0;
		for (int i = 0; i < n; i++) {
			static const int tiles[2] = {2, 4};
			static const double weights[2] = {0.9, 0.1};
			for (int t = 0; t < 2; t++) {
				Grid child = g;
				child.c[fr[i] / 4][fr[i] % 4] = tiles[t];
				total += weights[t] * expect(child, depth - 1, false);
			}
		}
		return total / n;
	}
	double best = -1000.0;
	Grid next;
	for (char d : {'a', 'w', 'd', 's'}) {
		if (g.moved(d, next)) { double v = expect(next, depth - 1, true); if (v > best) best = v; }
	}
	return best;
}

struct ValueError { std::string msg; };
static int64_t parseInt(const std::string &s) {
	size_t a = 0, b = s.size();
	auto sp = [](char c) { return c == ' ' || (c >= 9 && c <= 13); };
	while (a < b && sp(s[a])) a++;
	while (b > a && sp(s[b - 1])) b--;
	size_t i = a;
	if (i < b && (s[i] == '+' || s[i] == '-')) i++;
	bool ok = i < b;
	for (size_t k = i; k < b; k++) if (s[k] < '0' || s[k] > '9') ok = false;
	if (!ok) throw ValueError{"Invalid literal for int(): '" + s + "'"};
	errno = 0;
	long long v = std::strtoll(s.c_str() + a, nullptr, 10);
	if (errno) throw ValueError{"integer too large for this hand version: '" + s + "'"};
	return v;
}

static void autoplay(int depth, int64_t seed, int64_t limit) {
	Generator rng(seed);
	Grid g;
	spawnTile(g, rng);
	spawnTile(g, rng);
	const char keys[4] = {'a', 'w', 'd', 's'};
	int64_t counts[4] = {0, 0, 0, 0}, moves = 0;
	while (moves < limit) {
		bool have = false;
		double bestV = 0;
		int bestD = 0;
		Grid next;
		for (int i = 0; i < 4; i++) {
			if (g.moved(keys[i], next)) {
				double value = expect(next, depth, true);
				if (!have || value > bestV) { have = true; bestV = value; bestD = i; }
			}
		}
		if (!have) break;
		counts[bestD]++;
		if (g.moved(keys[bestD], next)) g = next;
		spawnTile(g, rng);
		moves++;
	}
	std::string out;
	show(g, out);
	char buf[512];
	std::snprintf(buf, sizeof buf, "moves %lld, best tile %d, used {\"a\" : %lld, \"w\" : %lld, \"d\" : %lld, \"s\" : %lld}, last value %.3f, stuck %s\n",
				  (long long)moves, g.bestTile(), (long long)counts[0], (long long)counts[1], (long long)counts[2], (long long)counts[3], g.heuristic(), g.stuck() ? "true" : "false");
	out += buf;
	std::fwrite(out.data(), 1, out.size(), stdout);
}

static std::string repr(const std::string &s) {
	std::string r = "\"";
	for (char c : s) {
		if (c == '"') r += "\\\"";
		else if (c == '\\') r += "\\\\";
		else if (c == '\t') r += "\\t";
		else if (c == '\r') r += "\\r";
		else if (c == '\n') r += "\\n";
		else r += c;
	}
	return r + "\"";
}

static void interactive() {
	Generator rng(2048);
	Grid g;
	spawnTile(g, rng);
	spawnTile(g, rng);
	std::vector<Grid> history;
	std::string out, line;
	show(g, out);
	std::ios::sync_with_stdio(false);
	while (!g.stuck()) {
		if (!std::getline(std::cin, line)) break; // EOFError
		size_t a = 0, b = line.size();
		auto sp = [](char c) { return c == ' ' || (c >= 9 && c <= 13); };
		while (a < b && sp(line[a])) a++;
		while (b > a && sp(line[b - 1])) b--;
		std::string key = line.substr(a, b - a);
		for (auto &ch : key) if (ch >= 'A' && ch <= 'Z') ch += 32;
		if (key == "u") {
			if (history.empty()) { out += "nothing to undo\n"; continue; }
			g = history.back();
			history.pop_back();
		} else if (key == "w" || key == "a" || key == "s" || key == "d") {
			Grid next;
			if (!g.moved(key[0], next)) { out += "no change\n"; continue; }
			history.push_back(g);
			g = next;
			spawnTile(g, rng);
		} else { out += "unknown key " + repr(key) + "\n"; continue; }
		show(g, out);
	}
	out += "final score " + std::to_string(g.score) + " history " + std::to_string(history.size()) + "\n";
	std::fwrite(out.data(), 1, out.size(), stdout);
}

int main(int argc, char **argv) {
	std::vector<std::string> args(argv + 1, argv + argc);
	try {
		if (!args.empty() && args[0] == "auto") {
			if (args.size() < 2) throw std::string("IndexError: List index out of range");
			int64_t depth = parseInt(args[1]);
			if (args.size() < 3) throw std::string("IndexError: List index out of range");
			int64_t seed = parseInt(args[2]);
			int64_t limit = args.size() > 3 ? parseInt(args[3]) : 1000000;
			autoplay((int)depth, seed, limit);
		} else if (!args.empty()) {
			std::fprintf(stderr, "unknown mode %s\n", args[0].c_str());
			return 64;
		} else interactive();
	} catch (ValueError &e) { std::fprintf(stderr, "error: ValueError: %s\n", e.msg.c_str()); return 1; }
	catch (std::string &e) { std::fprintf(stderr, "error: %s\n", e.c_str()); return 1; }
	return 0;
}
