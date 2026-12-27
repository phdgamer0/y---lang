// Hand-written C++17 version of apps/chess/src/*.ymm: 0x88 board, pseudo-legal generation + legality check by make/unmake, alpha-beta with
// iterative deepening, transposition table (unordered_map), killer moves, quiescence; same move ordering (sort on (-rank, move)),
// same Zobrist keys (Random.Generator), same output. int() of a command argument accepts [+-]digits only.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

// ---- Random.Generator (xoshiro128**, src/stdymm/generator.ymm)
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
};

struct ValueError : std::runtime_error {
	using std::runtime_error::runtime_error;
};
struct FenError : ValueError {
	using ValueError::ValueError;
};
struct IndexError : std::runtime_error {
	IndexError() : std::runtime_error("missing argument") {}
};

enum Piece { EMPTY, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING };
constexpr int WHITE = 0, BLACK = 8;
const char *const START_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
constexpr int WK = 1, WQ = 2, BK = 4, BQ = 8;
constexpr int FLAG_CAPTURE = 1, FLAG_EP = 2, FLAG_DOUBLE = 4, FLAG_CASTLE = 8;

static inline int make_move_int(int src, int dst, int promo, int flags) { return src | dst << 7 | promo << 14 | flags << 17; }
static inline int move_from(int m) { return m & 127; }
static inline int move_to(int m) { return (m >> 7) & 127; }
static inline int move_promo(int m) { return (m >> 14) & 7; }
static inline int move_flags(int m) { return m >> 17; }

static std::string square_name(int s) { return std::string(1, (char)('a' + (s & 7))) + std::to_string((s >> 4) + 1); }
static int parse_square(const std::string &t) {
	if (t.size() != 2 || t[0] < 'a' || t[0] > 'h' || t[1] < '1' || t[1] > '8') throw FenError("bad square '" + t + "'");
	return (t[0] - 'a') + (t[1] - '1') * 16;
}
static std::string move_text(int m) {
	int promo = move_promo(m);
	std::string s = square_name(move_from(m)) + square_name(move_to(m));
	if (promo) s += " pnbrqk"[promo];
	return s;
}

static int64_t py_int(const std::string &s) {
	size_t i = 0;
	if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
	if (i == s.size()) throw ValueError("Invalid literal for int(): '" + s + "'");
	for (size_t j = i; j < s.size(); j++)
		if (s[j] < '0' || s[j] > '9') throw ValueError("Invalid literal for int(): '" + s + "'");
	return std::stoll(s);
}

static std::vector<std::string> split_ws(const std::string &s) {
	std::istringstream in(s);
	std::vector<std::string> out;
	for (std::string w; in >> w;) out.push_back(w);
	return out;
}
static std::string join(const std::vector<std::string> &v, const std::string &sep) {
	std::string r;
	for (size_t i = 0; i < v.size(); i++) r += (i ? sep : "") + v[i];
	return r;
}

constexpr int KNIGHT_STEPS[8] = {33, 31, 18, 14, -33, -31, -18, -14};
constexpr int KING_STEPS[8] = {1, -1, 16, -16, 15, 17, -15, -17};

static std::vector<int64_t> random_keys(int n, int seed) {
	Generator rng(seed);
	std::vector<int64_t> v(n);
	for (auto &k : v) {
		int64_t a = rng.next_u32();
		int64_t b = rng.next_u32();
		k = (a << 31) ^ b;
	}
	return v;
}
static const std::vector<int64_t> PIECE_KEYS = random_keys(16 * 128, 1), CASTLE_KEYS = random_keys(16, 2), EP_KEYS = random_keys(8, 3);
constexpr int64_t SIDE_KEY = 1181783497276652981LL;
static std::array<int, 128> castle_masks() {
	std::array<int, 128> m;
	m.fill(15);
	m[0] = 15 ^ WQ;
	m[7] = 15 ^ WK;
	m[4] = 15 ^ (WK | WQ);
	m[112] = 15 ^ BQ;
	m[119] = 15 ^ BK;
	m[116] = 15 ^ (BK | BQ);
	return m;
}
static const std::array<int, 128> CASTLE_MASK = castle_masks();

struct Undo {
	int move, captured, castling, ep, half;
	int64_t key;
};

class Position {
public:
	std::array<int, 128> cells{};
	int side = WHITE, castling = 0, ep = -1, half = 0, full = 1;
	std::array<int, 2> kings{-1, -1};
	std::vector<Undo> history;
	int64_t key = 0;

	Position() { load(START_FEN); }

	void load(const std::string &fen) {
		std::vector<std::string> parts = split_ws(fen);
		if (parts.size() < 4) throw FenError("a FEN has at least 4 fields: '" + fen + "'");
		cells.fill(0);
		kings = {-1, -1};
		history.clear();
		std::vector<std::string> ranks;
		{
			size_t a = 0;
			for (;;) {
				size_t b = parts[0].find('/', a);
				ranks.push_back(parts[0].substr(a, b == std::string::npos ? b : b - a));
				if (b == std::string::npos) break;
				a = b + 1;
			}
		}
		if (ranks.size() != 8) throw FenError(std::to_string(ranks.size()) + " ranks in '" + parts[0] + "'");
		for (int i = 0; i < 8; i++) {
			int file = 0;
			for (char ch : ranks[i]) {
				if (ch >= '0' && ch <= '9') {
					file += ch - '0';
					continue;
				}
				const char *p = std::strchr(" pnbrqk", std::tolower((unsigned char)ch));
				int kind = p && ch ? (int)(p - " pnbrqk") : -1;
				if (kind <= 0 || file > 7) throw FenError("bad rank '" + ranks[i] + "'");
				int color = std::isupper((unsigned char)ch) ? WHITE : BLACK;
				int sq = (7 - i) * 16 + file;
				cells[sq] = kind | color;
				if (kind == KING) kings[color >> 3] = sq;
				file++;
			}
			if (file != 8) throw FenError("bad rank '" + ranks[i] + "'");
		}
		if (kings[0] < 0 || kings[1] < 0) throw FenError("both sides need a king");
		if (parts[1] == "w") side = WHITE;
		else if (parts[1] == "b") side = BLACK;
		else throw FenError("bad side '" + parts[1] + "'");
		castling = 0;
		for (int i = 0; i < 4; i++)
			if (parts[2].find("KQkq"[i]) != std::string::npos) castling |= 1 << i;
		ep = parts[3] == "-" ? -1 : parse_square(parts[3]);
		half = parts.size() > 4 ? (int)py_int(parts[4]) : 0;
		full = parts.size() > 5 ? (int)py_int(parts[5]) : 1;
		key = compute_key();
	}
	std::string fen() const {
		std::vector<std::string> ranks;
		for (int r = 7; r >= 0; r--) {
			std::string row;
			int gap = 0;
			for (int f = 0; f < 8; f++) {
				int p = cells[r * 16 + f];
				if (p == 0) {
					gap++;
					continue;
				}
				if (gap > 0) row += std::to_string(gap), gap = 0;
				char ch = " pnbrqk"[p & 7];
				row += (p & 8) ? ch : (char)std::toupper(ch);
			}
			if (gap > 0) row += std::to_string(gap);
			ranks.push_back(row);
		}
		std::string rights;
		for (int i = 0; i < 4; i++)
			if (castling & (1 << i)) rights += "KQkq"[i];
		return join(ranks, "/") + " " + (side == WHITE ? "w" : "b") + " " + (rights.empty() ? "-" : rights) + " " + (ep < 0 ? "-" : square_name(ep)) + " " + std::to_string(half) + " " + std::to_string(full);
	}
	int64_t compute_key() const {
		int64_t k = 0;
		for (int sq = 0; sq < 128; sq++)
			if ((sq & 136) == 0 && cells[sq] != 0) k ^= PIECE_KEYS[cells[sq] * 128 + sq];
		k ^= CASTLE_KEYS[castling];
		if (ep >= 0) k ^= EP_KEYS[ep & 7];
		if (side == BLACK) k ^= SIDE_KEY;
		return k;
	}
	bool attacked(int sq, int by) const {
		int back = by == WHITE ? -16 : 16;
		for (int d : {back - 1, back + 1}) {
			int s = sq + d;
			if ((s & 136) == 0 && cells[s] == (PAWN | by)) return true;
		}
		for (int d : KNIGHT_STEPS) {
			int s = sq + d;
			if ((s & 136) == 0 && cells[s] == (KNIGHT | by)) return true;
		}
		for (int i = 0; i < 8; i++) {
			int d = KING_STEPS[i];
			int s = sq + d;
			if ((s & 136) == 0 && cells[s] == (KING | by)) return true;
			int slider = i < 4 ? ROOK : BISHOP;
			while ((s & 136) == 0) {
				int p = cells[s];
				if (p != 0) {
					if ((p & 8) == by && ((p & 7) == slider || (p & 7) == QUEEN)) return true;
					break;
				}
				s += d;
			}
		}
		return false;
	}
	bool in_check() const { return attacked(kings[side >> 3], side ^ 8); }

	void pseudo_moves(bool captures_only, std::vector<int> &out) const {
		for (int src = 0; src < 120; src++) {
			if (src & 136) continue;
			int p = cells[src];
			if (p == 0 || (p & 8) != side) continue;
			switch (p & 7) {
			case PAWN: pawn_moves(src, captures_only, out); break;
			case KNIGHT: step_moves(src, KNIGHT_STEPS, captures_only, out); break;
			case KING:
				step_moves(src, KING_STEPS, captures_only, out);
				if (!captures_only) castle_moves(src, out);
				break;
			case ROOK: slide_moves(src, 0, 4, captures_only, out); break;
			case BISHOP: slide_moves(src, 4, 8, captures_only, out); break;
			case QUEEN: slide_moves(src, 0, 8, captures_only, out); break;
			}
		}
	}
	std::vector<int> legal_moves() {
		std::vector<int> pseudo, out;
		pseudo_moves(false, pseudo);
		for (int m : pseudo)
			if (make(m)) {
				out.push_back(m);
				unmake();
			}
		return out;
	}
	// false (and nothing changed) when the move leaves the own king in check
	bool make(int m) {
		int src = move_from(m), dst = move_to(m), flags = move_flags(m), promo = move_promo(m);
		int us = side;
		int piece = cells[src];
		int captured = cells[dst];
		int64_t k = key;
		if (flags & FLAG_EP) {
			int pawn_sq = us == WHITE ? dst - 16 : dst + 16;
			captured = cells[pawn_sq];
			cells[pawn_sq] = 0;
			k ^= PIECE_KEYS[captured * 128 + pawn_sq];
		} else if (captured != 0) k ^= PIECE_KEYS[captured * 128 + dst];
		history.push_back({m, captured, castling, ep, half, key});
		cells[src] = 0;
		int placed = promo == 0 ? piece : (promo | us);
		cells[dst] = placed;
		k ^= PIECE_KEYS[piece * 128 + src] ^ PIECE_KEYS[placed * 128 + dst];
		if ((piece & 7) == KING) {
			kings[us >> 3] = dst;
			if (flags & FLAG_CASTLE) {
				int rook_from = dst > src ? dst + 1 : dst - 2;
				int rook_to = dst > src ? dst - 1 : dst + 1;
				int rook = cells[rook_from];
				cells[rook_from] = 0;
				cells[rook_to] = rook;
				k ^= PIECE_KEYS[rook * 128 + rook_from] ^ PIECE_KEYS[rook * 128 + rook_to];
			}
		}
		k ^= CASTLE_KEYS[castling];
		castling &= CASTLE_MASK[src] & CASTLE_MASK[dst];
		k ^= CASTLE_KEYS[castling];
		if (ep >= 0) k ^= EP_KEYS[ep & 7];
		ep = (flags & FLAG_DOUBLE) ? (src + dst) / 2 : -1;
		if (ep >= 0) k ^= EP_KEYS[ep & 7];
		half = (captured != 0 || (piece & 7) == PAWN) ? 0 : half + 1;
		if (us == BLACK) full++;
		side = us ^ 8;
		key = k ^ SIDE_KEY;
		if (attacked(kings[us >> 3], us ^ 8)) {
			unmake();
			return false;
		}
		return true;
	}
	void unmake() {
		Undo u = history.back();
		history.pop_back();
		int src = move_from(u.move), dst = move_to(u.move), flags = move_flags(u.move);
		side ^= 8;
		int us = side;
		if (us == BLACK) full--;
		int piece = move_promo(u.move) == 0 ? cells[dst] : (PAWN | us);
		cells[src] = piece;
		cells[dst] = 0;
		if (flags & FLAG_EP) cells[us == WHITE ? dst - 16 : dst + 16] = u.captured;
		else cells[dst] = u.captured;
		if ((piece & 7) == KING) {
			kings[us >> 3] = src;
			if (flags & FLAG_CASTLE) {
				int rook_from = dst > src ? dst + 1 : dst - 2;
				int rook_to = dst > src ? dst - 1 : dst + 1;
				cells[rook_from] = cells[rook_to];
				cells[rook_to] = 0;
			}
		}
		castling = u.castling;
		ep = u.ep;
		half = u.half;
		key = u.key;
	}
	int find_move(const std::string &text) {
		for (int m : legal_moves())
			if (move_text(m) == text) return m;
		throw ValueError("illegal move '" + text + "'");
	}
	int repetitions() const {
		int n = 0;
		for (const Undo &u : history) n += u.key == key;
		return n;
	}
	std::string display() const {
		std::vector<std::string> rows;
		for (int r = 7; r >= 0; r--) {
			std::string row = std::to_string(r + 1) + " ";
			for (int f = 0; f < 8; f++) {
				int p = cells[r * 16 + f];
				char ch = ".pnbrqk"[p & 7];
				row += std::string(" ") + ((p & 8) ? ch : (char)std::toupper(ch));
			}
			rows.push_back(row);
		}
		rows.push_back("   a b c d e f g h");
		return join(rows, "\n");
	}

private:
	void pawn_moves(int src, bool captures_only, std::vector<int> &out) const {
		int up = side == WHITE ? 16 : -16, home = side == WHITE ? 1 : 6, last = side == WHITE ? 7 : 0;
		int one = src + up;
		if (cells[one] == 0 && (!captures_only || (one >> 4) == last)) {
			add_pawn(src, one, 0, last, out);
			if ((src >> 4) == home && cells[one + up] == 0 && !captures_only) out.push_back(make_move_int(src, one + up, 0, FLAG_DOUBLE));
		}
		for (int d : {-1, 1}) {
			int dst = one + d;
			if (dst & 136) continue;
			int target = cells[dst];
			if (target != 0 && (target & 8) != side) add_pawn(src, dst, FLAG_CAPTURE, last, out);
			else if (dst == ep) out.push_back(make_move_int(src, dst, 0, FLAG_CAPTURE | FLAG_EP));
		}
	}
	static void add_pawn(int src, int dst, int flags, int last, std::vector<int> &out) {
		if ((dst >> 4) != last) {
			out.push_back(make_move_int(src, dst, 0, flags));
			return;
		}
		for (int promo : {QUEEN, ROOK, BISHOP, KNIGHT}) out.push_back(make_move_int(src, dst, promo, flags));
	}
	void step_moves(int src, const int (&steps)[8], bool captures_only, std::vector<int> &out) const {
		for (int d : steps) {
			int dst = src + d;
			if (dst & 136) continue;
			int target = cells[dst];
			if (target == 0) {
				if (!captures_only) out.push_back(make_move_int(src, dst, 0, 0));
			} else if ((target & 8) != side) out.push_back(make_move_int(src, dst, 0, FLAG_CAPTURE));
		}
	}
	void slide_moves(int src, int first, int last, bool captures_only, std::vector<int> &out) const {
		for (int i = first; i < last; i++) {
			int d = KING_STEPS[i];
			int dst = src + d;
			while ((dst & 136) == 0) {
				int target = cells[dst];
				if (target != 0) {
					if ((target & 8) != side) out.push_back(make_move_int(src, dst, 0, FLAG_CAPTURE));
					break;
				}
				if (!captures_only) out.push_back(make_move_int(src, dst, 0, 0));
				dst += d;
			}
		}
	}
	void castle_moves(int src, std::vector<int> &out) const {
		int them = side ^ 8;
		int shrt = side == WHITE ? WK : BK, lng = side == WHITE ? WQ : BQ;
		if ((castling & (shrt | lng)) == 0 || attacked(src, them)) return;
		if ((castling & shrt) && cells[src + 1] == 0 && cells[src + 2] == 0 && !attacked(src + 1, them)) out.push_back(make_move_int(src, src + 2, 0, FLAG_CASTLE));
		if ((castling & lng) && cells[src - 1] == 0 && cells[src - 2] == 0 && cells[src - 3] == 0 && !attacked(src - 1, them)) out.push_back(make_move_int(src, src - 2, 0, FLAG_CASTLE));
	}
};

static int64_t perft(Position &pos, int64_t depth) {
	int64_t n = 0;
	std::vector<int> moves;
	pos.pseudo_moves(false, moves);
	for (int m : moves) {
		if (!pos.make(m)) continue;
		n += depth <= 1 ? 1 : perft(pos, depth - 1);
		pos.unmake();
	}
	return n;
}

// ---- search
constexpr int MATE = 100000;
constexpr int VALUES[8] = {0, 100, 320, 330, 500, 900, 0, 0};
enum Bound { EXACT, LOWER, UPPER };
struct Entry {
	int depth, score;
	Bound bound;
	int move;
};

static int evaluate(const Position &pos) {
	int score = 0;
	int bishops[2] = {0, 0};
	for (int sq = 0; sq < 120; sq++) {
		if (sq & 136) continue;
		int p = pos.cells[sq];
		if (p == 0) continue;
		int kind = p & 7;
		bool white = (p & 8) == 0;
		int row = white ? (sq >> 4) : 7 - (sq >> 4);
		int file = sq & 7;
		int value = VALUES[kind];
		int centre = std::min(file, 7 - file) + std::min(row, 7 - row);
		switch (kind) {
		case PAWN: value += row * row + ((file == 3 || file == 4) ? 8 : 0); break;
		case KING: value += 20 - centre * 8 - row * 6; break;
		case ROOK: value += row == 6 ? 15 : 0; break;
		case BISHOP: bishops[p >> 3]++; value += centre * 4; break;
		default: value += centre * 5; break;
		}
		score += white ? value : -value;
	}
	if (bishops[0] >= 2) score += 30;
	if (bishops[1] >= 2) score -= 30;
	return pos.side == WHITE ? score : -score;
}

class Searcher {
public:
	std::unordered_map<int64_t, Entry> table;
	std::array<int, 64> killers{};
	int64_t nodes = 0, hits = 0;

	std::pair<int, int> think(Position &pos, int64_t depth, bool talk) {
		std::pair<int, int> best{0, 0};
		nodes = 0;
		hits = 0;
		for (int d = 1; d < depth + 1; d++) {
			int score = negamax(pos, d, -MATE * 2, MATE * 2, 0);
			auto e = table.find(pos.key);
			if (e == table.end()) break;
			best = {e->second.move, score};
			if (talk) std::cout << "info depth " << d << " score " << score_text(score) << " nodes " << nodes << " pv " << line(pos, d) << "\n";
			if (std::abs(score) > MATE - 100) break;
		}
		return best;
	}
	static std::string score_text(int score) {
		if (std::abs(score) > MATE - 100) return "mate " + std::to_string((MATE - std::abs(score) + 1) / 2 * (score > 0 ? 1 : -1));
		return "cp " + std::to_string(score);
	}

private:
	std::string line(Position &pos, int depth) {
		std::vector<std::string> moves;
		while ((int)moves.size() < depth) {
			auto e = table.find(pos.key);
			if (e == table.end()) break;
			int mv = e->second.move;
			if (mv == 0 || !pos.make(mv)) break;
			moves.push_back(move_text(mv));
		}
		for (size_t i = 0; i < moves.size(); i++) pos.unmake();
		return join(moves, " ");
	}
	// moves by descending rank, equal ranks by move number (list.sort of (-rank, move) tuples compares both; checked against the VM's node counts)
	void order(const Position &pos, std::vector<int> &moves, int first, int ply) const {
		int killer = killers[ply];
		std::vector<std::pair<int, int>> keyed;
		keyed.reserve(moves.size());
		for (int m : moves) {
			int rank = 0;
			if (m == first) rank = 1000000;
			else if (move_flags(m) & FLAG_CAPTURE) rank = 10000 + VALUES[pos.cells[move_to(m)] & 7] * 10 - VALUES[pos.cells[move_from(m)] & 7];
			else if (move_promo(m) != 0) rank = 9000;
			else if (m == killer) rank = 8000;
			keyed.push_back({-rank, m});
		}
		std::sort(keyed.begin(), keyed.end(), [](const auto &a, const auto &b) { return a < b; });
		for (size_t i = 0; i < keyed.size(); i++) moves[i] = keyed[i].second;
	}
	int negamax(Position &pos, int depth, int alpha_in, int beta, int ply) {
		nodes++;
		if (ply > 0 && (pos.half >= 100 || pos.repetitions() > 0)) return 0;
		int alpha = alpha_in;
		int hash_move = 0;
		auto known = table.find(pos.key);
		if (known != table.end()) {
			const Entry &k = known->second;
			hash_move = k.move;
			if (k.depth >= depth && ply > 0) {
				hits++;
				if (k.bound == EXACT) return k.score;
				if (k.bound == LOWER && k.score >= beta) return k.score;
				if (k.bound == UPPER && k.score <= alpha) return k.score;
			}
		}
		bool check = pos.in_check();
		if (depth <= 0 && !check) return quiesce(pos, alpha, beta);
		int best = -MATE * 2, best_move = 0;
		std::vector<int> moves;
		pos.pseudo_moves(false, moves);
		order(pos, moves, hash_move, std::min(ply, 63));
		for (int m : moves) {
			if (!pos.make(m)) continue;
			int score = -negamax(pos, std::max(depth - 1, 0), -beta, -alpha, ply + 1);
			pos.unmake();
			if (score > best) best = score, best_move = m;
			alpha = std::max(alpha, score);
			if (alpha >= beta) {
				if ((move_flags(m) & FLAG_CAPTURE) == 0) killers[std::min(ply, 63)] = m;
				break;
			}
		}
		if (best_move == 0) return check ? -MATE + ply : 0;
		Bound bound = best >= beta ? LOWER : (best <= alpha_in ? UPPER : EXACT);
		table[pos.key] = Entry{depth, best, bound, best_move};
		return best;
	}
	int quiesce(Position &pos, int alpha_in, int beta) {
		nodes++;
		int stand = evaluate(pos);
		if (stand >= beta) return stand;
		int alpha = std::max(alpha_in, stand);
		int best = stand;
		std::vector<int> moves;
		pos.pseudo_moves(true, moves);
		order(pos, moves, 0, 0);
		for (int m : moves) {
			if (!pos.make(m)) continue;
			int score = -quiesce(pos, -beta, -alpha);
			pos.unmake();
			best = std::max(best, score);
			alpha = std::max(alpha, score);
			if (alpha >= beta) break;
		}
		return best;
	}
};

class Engine {
public:
	Position pos;
	Searcher searcher;

	bool run(const std::string &line) {
		std::vector<std::string> w = split_ws(line);
		auto arg = [&](size_t i) -> const std::string & {
			if (i >= w.size()) throw IndexError();
			return w[i];
		};
		const std::string &cmd = w[0];
		if (cmd == "position") position(std::vector<std::string>(w.begin() + 1, w.end()));
		else if (cmd == "d") std::cout << pos.display() << "\n";
		else if (cmd == "fen") std::cout << pos.fen() << "\n";
		else if (cmd == "eval") std::cout << "eval " << evaluate(pos) << "\n";
		else if (cmd == "moves") {
			std::vector<std::string> names;
			for (int m : pos.legal_moves()) names.push_back(move_text(m));
			std::sort(names.begin(), names.end());
			std::cout << names.size() << " " << join(names, " ") << "\n";
		} else if (cmd == "perft") {
			int64_t d = py_int(arg(1));
			int64_t n = perft(pos, d);
			std::cout << "perft " << w[1] << " " << n << "\n";
		} else if (cmd == "divide") {
			int64_t total = 0;
			std::vector<std::string> rows;
			int64_t depth = py_int(arg(1));
			for (int m : pos.legal_moves()) {
				pos.make(m);
				int64_t n = perft(pos, depth - 1);
				pos.unmake();
				rows.push_back(move_text(m) + " " + std::to_string(n));
				total += n;
			}
			std::sort(rows.begin(), rows.end());
			std::cout << join(rows, "\n") << "\ntotal " << total << "\n";
		} else if (cmd == "go") {
			int64_t depth = py_int(arg(2));
			auto [m, score] = searcher.think(pos, depth, true);
			std::cout << "bestmove " << (m == 0 ? "(none)" : move_text(m)) << " " << score << "\n";
		} else if (cmd == "play") {
			int64_t plies = py_int(arg(1));
			int64_t depth = py_int(arg(2));
			play(plies, depth);
		} else if (cmd == "quit") return false;
		else throw ValueError("unknown command '" + cmd + "'");
		return true;
	}

private:
	void position(const std::vector<std::string> &w) {
		if (w.empty()) throw IndexError();
		size_t at = 1;
		if (w[0] == "startpos") pos.load(START_FEN);
		else if (w[0] == "fen") {
			auto it = std::find(w.begin(), w.end(), "moves");
			at = it - w.begin();
			pos.load(join(std::vector<std::string>(w.begin() + 1, w.begin() + at), " "));
		} else throw ValueError("position startpos|fen, not '" + w[0] + "'");
		if (at < w.size() && w[at] == "moves")
			for (size_t i = at + 1; i < w.size(); i++) pos.make(pos.find_move(w[i]));
	}
	void play(int64_t plies, int64_t depth) {
		std::vector<std::string> game;
		std::string result = "unfinished";
		for (int64_t i = 0; i < plies; i++) {
			int m = searcher.think(pos, depth, false).first;
			if (pos.legal_moves().empty()) {
				result = pos.in_check() ? "mate" : "stalemate";
				break;
			}
			if (pos.half >= 100 || pos.repetitions() >= 2) {
				result = "draw";
				break;
			}
			game.push_back(move_text(m));
			pos.make(m);
		}
		std::cout << join(game, " ") << "\n" << result << " " << pos.fen() << " " << (pos.key == pos.compute_key() ? "true" : "false") << "\n";
	}
};

int main() {
	std::ios::sync_with_stdio(false);
	Engine engine;
	int bad = 0;
	std::string line;
	while (std::getline(std::cin, line)) {
		size_t a = line.find_first_not_of(" \t\r\n\f\v");
		if (a == std::string::npos || line[0] == '#') continue;
		try {
			if (!engine.run(line)) break;
		} catch (const FenError &e) {
			bad++;
			std::cout << "fen error: " << e.what() << "\n";
		} catch (const ValueError &e) {
			bad++;
			std::cout << "error: " << e.what() << "\n";
		} catch (const IndexError &) {
			bad++;
			std::cout << "error: missing argument\n";
		}
	}
	std::cout.flush();
	return bad > 0 ? 1 : 0;
}
