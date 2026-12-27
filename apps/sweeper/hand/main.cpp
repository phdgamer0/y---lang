// Hand-written C++17 version of apps/sweeper/src/main.ymm: same rules, same random mines (Random.Generator, xoshiro128**), same output.
// The y-- messages of numbers that do not parse are reproduced; "Invalid literal" accepts only [+-]digits here.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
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
	uint32_t below(uint32_t n) {
		uint64_t limit = 4294967296ull - 4294967296ull % n;
		uint32_t u = next_u32();
		while (u >= limit) u = next_u32();
		return u % n;
	}
};

enum CellState { HIDDEN, FLAGGED, OPEN };

struct Cell {
	bool mine = false;
	int around = 0;
	CellState state = HIDDEN;
	char glyph(bool reveal_all) const {
		if (state == FLAGGED) return reveal_all && !mine ? 'x' : 'F';
		if (state == HIDDEN) return reveal_all && mine ? '*' : '#';
		if (mine) return '@';
		return around == 0 ? '.' : (char)('0' + around);
	}
};

struct BadMove : std::runtime_error {
	using std::runtime_error::runtime_error;
};

class Board {
public:
	int w, h, mines;
	Generator rng;
	std::vector<Cell> cells;
	bool placed = false, exploded = false;
	int open_count = 0, flags = 0;

	Board(int w_, int h_, int mines_, int64_t seed) : w(w_), h(h_), mines(mines_), rng(seed) {
		if (w < 2 || h < 2 || w > 60 || h > 40) throw std::invalid_argument("board size " + std::to_string(w) + "x" + std::to_string(h) + " is out of range");
		if (mines < 1 || mines > w * h - 9) throw std::invalid_argument("cannot place " + std::to_string(mines) + " mines on " + std::to_string(w) + "x" + std::to_string(h));
		cells.resize((size_t)w * h);
	}
	bool won() const { return open_count == w * h - mines; }
	bool over() const { return exploded || won(); }
	std::vector<std::pair<int, int>> neighbours(int x, int y) const {
		std::vector<std::pair<int, int>> out;
		for (int dy = -1; dy < 2; dy++)
			for (int dx = -1; dx < 2; dx++) {
				if (dx == 0 && dy == 0) continue;
				int nx = x + dx, ny = y + dy;
				if (nx >= 0 && ny >= 0 && nx < w && ny < h) out.emplace_back(nx, ny);
			}
		return out;
	}
	Cell &at(int x, int y) {
		if (x < 0 || y < 0 || x >= w || y >= h) throw BadMove("(" + std::to_string(x) + ", " + std::to_string(y) + ") is outside the board");
		return cells[(size_t)y * w + x];
	}
	int reveal(int x, int y) {
		Cell &c = at(x, y);
		if (!placed) place(x, y);
		if (c.state == FLAGGED) throw BadMove("that cell is flagged");
		if (c.state == OPEN) return 0;
		return flood(x, y);
	}
	void flag(int x, int y) {
		Cell &c = at(x, y);
		switch (c.state) {
		case HIDDEN: c.state = FLAGGED; flags++; break;
		case FLAGGED: c.state = HIDDEN; flags--; break;
		default: throw BadMove("that cell is open");
		}
	}
	int chord(int x, int y) {
		Cell &c = at(x, y);
		if (c.state != OPEN || c.around == 0) throw BadMove("chord needs an open number");
		auto near = neighbours(x, y);
		int flagged = 0;
		for (auto [nx, ny] : near) flagged += cells[(size_t)ny * w + nx].state == FLAGGED;
		if (flagged != c.around) throw BadMove(std::to_string(flagged) + " flags around a " + std::to_string(c.around));
		int opened = 0;
		for (auto [nx, ny] : near)
			if (cells[(size_t)ny * w + nx].state == HIDDEN) opened += flood(nx, ny);
		return opened;
	}
	std::string display() const {
		bool reveal_all = over();
		std::string out = "    ";
		for (int x = 0; x < w; x++) {
			if (x) out += ' ';
			out += (char)('0' + x % 10);
		}
		for (int y = 0; y < h; y++) {
			char head[16];
			std::snprintf(head, sizeof head, "\n%3d ", y);
			out += head;
			for (int x = 0; x < w; x++) {
				if (x) out += ' ';
				out += cells[(size_t)y * w + x].glyph(reveal_all);
			}
		}
		return out;
	}

private:
	void place(int sx, int sy) {
		int left = mines;
		while (left > 0) {
			int x = (int)rng.below(w), y = (int)rng.below(h);
			if (std::abs(x - sx) <= 1 && std::abs(y - sy) <= 1) continue;
			Cell &c = cells[(size_t)y * w + x];
			if (c.mine) continue;
			c.mine = true;
			left--;
			for (auto [nx, ny] : neighbours(x, y)) cells[(size_t)ny * w + nx].around++;
		}
		placed = true;
	}
	int flood(int x, int y) {
		std::vector<std::pair<int, int>> stack{{x, y}};
		int opened = 0;
		while (!stack.empty()) {
			auto [cx, cy] = stack.back();
			stack.pop_back();
			Cell &c = cells[(size_t)cy * w + cx];
			if (c.state != HIDDEN) continue;
			c.state = OPEN;
			if (c.mine) {
				exploded = true;
				return opened;
			}
			opened++;
			open_count++;
			if (c.around == 0)
				for (auto p : neighbours(cx, cy)) stack.push_back(p);
		}
		return opened;
	}
};

static std::vector<std::string> split(const std::string &s) {
	std::vector<std::string> out;
	size_t i = 0;
	while (i < s.size()) {
		while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
		size_t j = i;
		while (j < s.size() && !std::isspace((unsigned char)s[j])) j++;
		if (j > i) out.push_back(s.substr(i, j - i));
		i = j;
	}
	return out;
}

static int64_t to_int(const std::string &s) {
	char *end;
	errno = 0;
	long long v = std::strtoll(s.c_str(), &end, 10);
	if (s.empty() || *end || errno || std::isspace((unsigned char)s[0])) throw std::invalid_argument("Invalid literal for int(): '" + s + "'");
	return v;
}

static void play(Board &board) {
	std::cout << board.display() << "\n";
	int turn = 0;
	while (!board.over()) {
		std::cout << "> " << std::flush;
		std::string line;
		if (!std::getline(std::cin, line)) {
			std::cout << "\nbye\n";
			return;
		}
		for (char &c : line) c = (char)std::tolower((unsigned char)c);
		auto words = split(line);
		if (words.empty()) continue;
		if (words[0] == "q") {
			std::cout << "bye\n";
			return;
		}
		turn++;
		try {
			if (words.size() != 3) throw BadMove("expected: r|f|c X Y");
			int64_t x = to_int(words[1]), y = to_int(words[2]);
			if (x < INT32_MIN / 2 || x > INT32_MAX / 2 || y < INT32_MIN / 2 || y > INT32_MAX / 2) throw BadMove("(" + std::to_string(x) + ", " + std::to_string(y) + ") is outside the board");
			if (words[0] == "r") {
				int n = board.reveal((int)x, (int)y);
				std::cout << "opened " << n << "\n";
			}
			else if (words[0] == "f") {
				board.flag((int)x, (int)y);
				std::cout << "flags " << board.flags << " / " << board.mines << "\n";
			} else if (words[0] == "c") {
				int n = board.chord((int)x, (int)y);
				std::cout << "opened " << n << "\n";
			}
			else throw BadMove("unknown command '" + words[0] + "'");
		} catch (const BadMove &e) {
			std::cout << "? " << e.what() << "\n";
			continue;
		} catch (const std::invalid_argument &e) {
			std::cout << "not a number: " << e.what() << "\n";
			continue;
		}
		std::cout << board.display() << "\n";
	}
	if (board.won()) std::cout << "you won in " << turn << " turns\n";
	else std::cout << "boom after " << turn << " turns, " << board.open_count << " cells open\n";
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	int64_t numbers[4] = {10, 8, 10, 1};
	try {
		for (int i = 1; i < argc; i++) {
			int64_t v = to_int(argv[i]);
			if (i - 1 >= 4) throw std::out_of_range("too many arguments");
			numbers[i - 1] = v;
		}
		Board board((int)numbers[0], (int)numbers[1], (int)numbers[2], numbers[3]);
		play(board);
	} catch (const std::invalid_argument &e) {
		std::cout.flush();
		std::cerr << "sweeper: " << e.what() << "\n";
		return 2;
	} catch (const std::out_of_range &) {
		std::cerr << "sweeper: too many arguments\n";
		return 2;
	}
	return 0;
}
