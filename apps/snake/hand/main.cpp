// Hand-written C++17 version of apps/snake/src/main.ymm: same rules, same Random.Generator (xoshiro-like, as in apps/bourse/hand),
// same output. The body is a std::deque of points, the occupied set is a w*h byte grid (the program has a set of tuples; the
// points are always on the board when they are stored), a food drop finds the k-th free cell in row order with the number of free cells
// of every row, k = rng.below(number of free cells), as the program does.
// Differs: int() accepts only values that fit an int64 (the VM's int() of a string makes a bigint for longer ones); the usage
// errors are the program's own messages, read errors other than "file not found" are not imitated.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <stdexcept>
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

struct ValueError { std::string message; };
struct IndexError {};
struct GameOver { std::string reason, message; };

static int64_t parseInt(const std::string &s) { // int(): optional blanks, optional sign, digits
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

struct Options {
	int64_t w = 16, h = 8, seed = 7;
	bool wrap = false, quiet = false;
	bool hasScript = false;
	std::string script;
};

enum { UP, RIGHT, DOWN, LEFT };
static const int STEP_X[4] = {0, 1, 0, -1}, STEP_Y[4] = {-1, 0, 1, 0};

struct Point { int64_t x, y; };

class Snake {
public:
	explicit Snake(const Options &o) : opt(o), rng(o.seed), occupied((size_t)(o.w * o.h), 0), freeIn((size_t)o.h, o.w) {
		for (int i = 0; i < 3; i++) grow({2 + i, opt.h / 2});
		food = dropFood();
	}
	void turn(char letter) {
		int wanted;
		switch (letter) {
		case 'u': wanted = UP; break;
		case 'r': wanted = RIGHT; break;
		case 'd': wanted = DOWN; break;
		case 'l': wanted = LEFT; break;
		default: return;
		}
		if ((wanted + 2) % 4 == heading) return; // no U-turn
		heading = wanted;
	}
	void tick() {
		ticks++;
		const Point head = body.back();
		Point next{head.x + STEP_X[heading], head.y + STEP_Y[heading]};
		if (next.x < 0 || next.y < 0 || next.x >= opt.w || next.y >= opt.h) {
			if (!opt.wrap) throw GameOver{"hit the wall", "hit the wall at " + show(next)};
			next = {(next.x + opt.w) % opt.w, (next.y + opt.h) % opt.h};
		}
		if (next.x == food.x && next.y == food.y) {
			score += 10;
			grow(next);
			food = dropFood();
			return;
		}
		const Point tail = body.front();
		body.pop_front();
		if (occupied[tail.y * opt.w + tail.x]) freeIn[tail.y]++;
		occupied[tail.y * opt.w + tail.x] = 0;
		if (occupied[next.y * opt.w + next.x]) throw GameOver{"bit itself", "bit itself at " + show(next)};
		grow(next);
	}
	void display(std::string &out) const {
		const Point head = body.back();
		std::string bar = "+" + std::string(opt.w, '-') + "+";
		out += bar;
		out += '\n';
		for (int64_t y = 0; y < opt.h; y++) {
			out += '|';
			for (int64_t x = 0; x < opt.w; x++) {
				if (head.x == x && head.y == y) out += '@';
				else if (occupied[y * opt.w + x]) out += 'o';
				else if (food.x == x && food.y == y) out += '*';
				else out += ' ';
			}
			out += "|\n";
		}
		out += bar;
		char buf[96];
		std::snprintf(buf, sizeof buf, "\nscore %04lld  length %zu  tick %lld\n", (long long)score, body.size(), (long long)ticks);
		out += buf;
	}
	static std::string show(const Point &p) { return "<" + std::to_string(p.x) + "," + std::to_string(p.y) + ">"; }

	const Options &opt;
	Generator rng;
	std::deque<Point> body;
	std::vector<char> occupied;
	std::vector<int64_t> freeIn; // how many cells of each row are free
	int heading = RIGHT;
	int64_t score = 0, ticks = 0;
	Point food{0, 0};
	void grow(Point p) {
		body.push_back(p);
		if (!occupied[p.y * opt.w + p.x]) freeIn[p.y]--;
		occupied[p.y * opt.w + p.x] = 1;
	}
	Point dropFood() {
		int64_t free = 0;
		for (int64_t n : freeIn) free += n;
		if (free == 0) throw GameOver{"no room left", "no room left at " + show(body.back())};
		int64_t k = rng.below(free);
		int64_t y = 0;
		for (; k >= freeIn[y]; y++) k -= freeIn[y];
		for (int64_t x = 0; x < opt.w; x++)
			if (!occupied[y * opt.w + x]) {
				if (k == 0) return {x, y};
				k--;
			}
		throw GameOver{"no room left", "no room left at " + show(body.back())};
	}
};

static Options parseArgs(const std::vector<std::string> &argv) {
	Options opt;
	size_t i = 0;
	while (i < argv.size()) {
		const std::string &word = argv[i];
		if (word == "--wrap") opt.wrap = true;
		else if (word == "--quiet") opt.quiet = true;
		else if (word == "--seed") {
			i++;
			if (i >= argv.size()) throw IndexError{};
			opt.seed = parseInt(argv[i]);
		} else if (word == "--size") {
			i++;
			if (i >= argv.size()) throw IndexError{};
			std::vector<std::string> parts;
			size_t from = 0, at;
			while ((at = argv[i].find('x', from)) != std::string::npos) { parts.push_back(argv[i].substr(from, at - from)); from = at + 1; }
			parts.push_back(argv[i].substr(from));
			if (parts.size() != 2) throw ValueError{"Cannot unpack " + std::to_string(parts.size()) + " values into 2 variables"};
			opt.w = parseInt(parts[0]);
			opt.h = parseInt(parts[1]);
			if (opt.w < 6 || opt.h < 3) throw ValueError{"the board must be at least 6x3"};
		} else {
			if (!word.empty() && word[0] == '-') throw ValueError{"unknown option " + word};
			opt.script = word;
			opt.hasScript = true;
		}
		i++;
	}
	return opt;
}

int main(int argc, char **argv) {
	Options opt;
	try { opt = parseArgs(std::vector<std::string>(argv + 1, argv + argc)); }
	catch (ValueError &e) { std::fprintf(stderr, "usage error: %s\n", e.message.c_str()); return 2; }
	catch (IndexError &) { std::fprintf(stderr, "usage error: option needs a value\n"); return 2; }
	if (!opt.hasScript) { std::fprintf(stderr, "usage: snake [--size WxH] [--seed N] [--wrap] [--quiet] script\n"); return 2; }
	std::string moves;
	{
		std::ifstream f(opt.script, std::ios::binary);
		if (!f) { std::fprintf(stderr, "Cannot find or open file: %s\n", opt.script.c_str()); return 1; }
		std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		for (char c : text) if (c == 'u' || c == 'd' || c == 'l' || c == 'r' || c == '.') moves += c;
	}
	Snake game(opt);
	std::string out;
	game.display(out);
	try {
		for (char m : moves) {
			game.turn(m);
			game.tick();
			if (!opt.quiet) game.display(out);
		}
		out += "script finished, still alive\n";
	} catch (GameOver &e) { out += "GAME OVER: " + e.message + " - " + e.reason + "\n"; }
	game.display(out);
	std::fwrite(out.data(), 1, out.size(), stdout);
	return 0;
}
