// Hand-written C++17 version of apps/wordle/src/main.ymm: same scoring, same entropy solver, same output.
// Uncaught-error messages on stderr are short, not the y-- diagnostics; stdout and exit status are equal.
// Differences in form only: the letter counts of score() are an array indexed by the byte (the program uses a dict), and the entropy
// buckets are 243 counters plus the order in which a code was first seen (the y-- dict adds in insertion order, and the sum of floats
// must be taken in that order to give the same bits).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

constexpr int WORD = 5;
enum Mark { GREY = 0, YELLOW = 1, GREEN = 2 };

struct WordError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

[[noreturn]] static void crash(const std::string &msg) {
	std::cout.flush();
	std::cerr << msg << "\n";
	std::exit(1);
}

// the marks as one base-3 number
static int score(const std::string &guess, const std::string &answer) {
	std::array<Mark, WORD> marks;
	marks.fill(GREY);
	std::array<int, 256> left{};
	for (int i = 0; i < WORD; i++) {
		if (guess[i] == answer[i]) marks[i] = GREEN;
		else left[(unsigned char)answer[i]]++;
	}
	for (int i = 0; i < WORD; i++) {
		if (marks[i] == GREEN) continue;
		int &n = left[(unsigned char)guess[i]];
		if (n > 0) {
			marks[i] = YELLOW;
			n--;
		}
	}
	int code = 0;
	for (Mark m : marks) code = code * 3 + m;
	return code;
}

static std::string paint(const std::string &guess, int code) {
	std::string cells[WORD];
	int rest = code;
	for (int i = 0; i < WORD; i++) {
		char ch = (char)std::toupper((unsigned char)guess[WORD - 1 - i]);
		switch (rest % 3) {
		case GREEN: cells[WORD - 1 - i] = std::string("[") + ch + "]"; break;
		case YELLOW: cells[WORD - 1 - i] = std::string("(") + ch + ")"; break;
		default: cells[WORD - 1 - i] = std::string(" ") + ch + " "; break;
		}
		rest /= 3;
	}
	std::string out;
	for (auto &c : cells) out += c;
	return out;
}

class Solver {
public:
	const std::vector<std::string> &words;
	std::vector<std::string> open;
	int asked = 0;

	explicit Solver(const std::vector<std::string> &w) : words(w), open(w) {}
	void reset() {
		open = words;
		asked = 0;
	}
	void learn(const std::string &guess, int code) {
		asked++;
		open.erase(std::remove_if(open.begin(), open.end(), [&](const std::string &w) { return score(guess, w) != code; }), open.end());
		if (open.empty()) throw WordError("no word fits after " + std::to_string(asked) + " guesses");
	}
	double entropy(const std::string &guess) const {
		std::array<int, 243> buckets{};
		std::vector<int> order;
		for (const std::string &w : open) {
			int code = score(guess, w);
			if (buckets[code]++ == 0) order.push_back(code);
		}
		double n = (double)open.size();
		double bits = 0.0;
		for (int code : order) {
			double k = buckets[code];
			bits -= k / n * std::log2(k / n);
		}
		return bits;
	}
	const std::string &next() const {
		if (open.size() <= 2) return open[0];
		const std::string *best = &open[0];
		double best_bits = -1.0;
		for (const std::string &w : open) {
			double bits = entropy(w);
			if (bits > best_bits) {
				best = &w;
				best_bits = bits;
			}
		}
		return *best;
	}
};

static std::string trimmed(const std::string &s) {
	size_t a = s.find_first_not_of(" \t\r\n\f\v"), b = s.find_last_not_of(" \t\r\n\f\v");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static std::vector<std::string> load(const std::string &path) {
	std::ifstream f(path);
	if (!f) throw std::ios_base::failure("Cannot find or open file: " + path);
	std::vector<std::string> words;
	std::string line;
	while (std::getline(f, line)) {
		std::string w = trimmed(line);
		for (char &c : w) c = (char)std::tolower((unsigned char)c);
		if (w.empty() || w[0] == '#') continue;
		bool alpha = std::all_of(w.begin(), w.end(), [](unsigned char c) { return std::isalpha(c) != 0; });
		if (w.size() != WORD || !alpha) throw WordError(path + ": bad word " + (w.find('\'') != std::string::npos ? "\"" + w + "\"" : "'" + w + "'"));
		words.push_back(w);
	}
	return words;
}

static int solve(Solver &solver, const std::string &answer, const std::string &first, bool show) {
	solver.reset();
	for (int turn = 1; turn < 20; turn++) {
		std::string guess = turn == 1 ? first : solver.next();
		int code = score(guess, answer);
		if (show) std::cout << paint(guess, code) << " " << solver.open.size() << "\n";
		if (guess == answer) return turn;
		solver.learn(guess, code);
	}
	return -1;
}

static void play(const std::vector<std::string> &words, const std::string &answer) {
	int tries = 6;
	while (tries > 0) {
		std::cout << tries << " left: " << std::flush;
		std::string guess;
		if (!std::getline(std::cin, guess)) {
			std::cout << "\ngave up, it was " << answer << "\n";
			return;
		}
		guess = trimmed(guess);
		for (char &c : guess) c = (char)std::tolower((unsigned char)c);
		if (guess.size() != WORD) {
			std::cout << "  " << guess.size() << " letters, need " << WORD << "\n";
			continue;
		}
		if (std::find(words.begin(), words.end(), guess) == words.end()) {
			std::cout << "  '" << guess << "' is not in the list\n";
			continue;
		}
		std::cout << paint(guess, score(guess, answer)) << "\n";
		if (guess == answer) {
			std::cout << "solved with " << tries - 1 << " tries left\n";
			return;
		}
		tries--;
	}
	std::cout << "no luck, it was " << answer << "\n";
}

static long to_int(const char *s) {
	char *end;
	long v = std::strtol(s, &end, 10);
	if (end == s || *end) crash(std::string("error[E0023 ValueError]: Invalid literal for int(): '") + s + "'");
	return v;
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	if (argc < 3) {
		std::cerr << "usage: wordle WORDS play|solve|bench ...\n";
		return 2;
	}
	std::vector<std::string> words;
	try {
		words = load(argv[1]);
	} catch (const std::ios_base::failure &e) {
		std::cerr << "cannot read the list: " << e.what() << "\n";
		return 1;
	} catch (const WordError &e) {
		std::cerr << e.what() << "\n";
		return 1;
	}
	std::string mode = argv[2]; // args[1]
	try {
		if (mode == "play") {
			if (argc < 4) crash("error[E0031 IndexError]: List index out of range");
			long i = to_int(argv[3]);
			if (i < 0) i += (long)words.size();
			if (i < 0 || i >= (long)words.size()) crash("error[E0031 IndexError]: List index out of range");
			play(words, words[i]);
			return 0;
		}
		if (words.empty()) crash("error[E0031 IndexError]: List index out of range");
		Solver solver(words);
		const std::string first = solver.next();
		if (mode == "solve") {
			if (argc < 4) crash("error[E0031 IndexError]: List index out of range");
			int turns = solve(solver, argv[3], first, true);
			std::cout << "turns " << turns << "\n";
			return 0;
		}
		long n = argc > 3 ? to_int(argv[3]) : (long)words.size();
		std::map<int, int> histogram;
		for (long i = 0; i < n && i < (long)words.size(); i++) histogram[solve(solver, words[i], first, false)]++;
		std::cout << "first guess " << first << "\n";
		long sum_turns = 0;
		for (auto &[t, count] : histogram) {
			char buf[64];
			std::snprintf(buf, sizeof buf, "%3d %5d ", t, count);
			std::cout << buf << std::string((size_t)(count * 40 / n), '#') << "\n";
			sum_turns += (long)t * count;
		}
		char buf[64];
		std::snprintf(buf, sizeof buf, "%.4f", (double)sum_turns / (double)n);
		std::cout << "average " << buf << "\n";
	} catch (const WordError &e) {
		crash(std::string("error[WordError]: ") + e.what());
	}
	return 0;
}
