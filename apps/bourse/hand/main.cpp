// Hand-written C++17 version of apps/bourse/src/*.ymm: price levels in std::map (sorted by price), a deque of shared orders per level,
// open orders in a std::map by id (ids only grow, so this is the y-- dict's insertion order, which the simulation's cancel relies on),
// trade listeners as std::function, same simulated traders (Random.Generator), same output. stderr: "N orders/s" as in the program.
// int() accepts [+-]digits only.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <string>
#include <unordered_map>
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
	int64_t randint(int64_t lo, int64_t hi) { return lo + below(hi - lo + 1); }
};

struct Error : std::runtime_error {
	using std::runtime_error::runtime_error;
};
struct Usage : Error {
	using Error::Error;
};
struct MarketError : Error {
	using Error::Error;
};
struct ValueError : Error {
	using Error::Error;
};

[[noreturn]] static void assertion(const std::string &msg) {
	std::cout.flush();
	std::cerr << "assertion failed: " << msg << "\n";
	std::exit(1);
}

static int64_t py_int(const std::string &s) {
	size_t i = (!s.empty() && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
	bool ok = i < s.size();
	for (size_t j = i; j < s.size(); j++) ok = ok && s[j] >= '0' && s[j] <= '9';
	if (!ok) throw ValueError("Invalid literal for int(): '" + s + "'");
	return std::stoll(s);
}

static std::string money(int64_t cents) {
	int64_t a = cents < 0 ? -cents : cents;
	char buf[24];
	std::snprintf(buf, sizeof buf, ".%02d", (int)(a % 100));
	return (cents < 0 ? "-" : "") + std::to_string(a / 100) + buf;
}
static std::string right(const std::string &s, size_t w) { return s.size() >= w ? s : std::string(w - s.size(), ' ') + s; }
static std::string left(const std::string &s, size_t w) { return s.size() >= w ? s : s + std::string(w - s.size(), ' '); }
static std::string rj(int64_t v, size_t w) { return right(std::to_string(v), w); }

static int64_t cents(const std::string &text) {
	std::vector<std::string> parts;
	size_t a = 0;
	for (;;) {
		size_t b = text.find('.', a);
		parts.push_back(text.substr(a, b == std::string::npos ? b : b - a));
		if (b == std::string::npos) break;
		a = b + 1;
	}
	if (parts.size() > 2 || (parts.size() == 2 && parts[1].size() > 2)) throw MarketError("'" + text + "' is no price");
	try {
		int64_t whole = py_int(parts[0]);
		return whole * 100 + (parts.size() == 2 ? py_int((parts[1] + "00").substr(0, 2)) : 0);
	} catch (const ValueError &) {
		throw MarketError("'" + text + "' is no price");
	}
}

enum class Side { BUY = 1, SELL = 2 };
enum class Kind { LIMIT = 1, MARKET = 2, NOW_OR_NEVER = 3, ALL_OR_NONE = 4 };

struct Order {
	int64_t id;
	std::string owner;
	Side side;
	Kind kind;
	int64_t price, amount, left;
	Order(int64_t id_, std::string owner_, Side s, Kind k, int64_t p, int64_t a) : id(id_), owner(std::move(owner_)), side(s), kind(k), price(p), amount(a), left(a) {}
	bool done() const { return left == 0; }
	std::string str() const { return "#" + std::to_string(id) + " " + owner + " " + (side == Side::BUY ? "buy" : "sell") + " " + std::to_string(left) + "/" + std::to_string(amount) + " @ " + money(price); }
};
using OrderPtr = std::shared_ptr<Order>;

struct Trade {
	std::string buyer, seller;
	int64_t price, amount, at;
	std::string str() const { return buyer + " bought " + std::to_string(amount) + " from " + seller + " at " + money(price); }
};

struct Level {
	int64_t price;
	std::deque<OrderPtr> orders;
	int64_t total = 0;
	void add(const OrderPtr &o) {
		orders.push_back(o);
		total += o.get()->left;
	}
};

class Book {
public:
	std::string name;
	std::map<int64_t, Level> buys, sells;
	std::map<int64_t, OrderPtr> open;
	std::vector<Trade> trades;
	std::vector<std::function<void(const Trade &)>> listeners;
	int64_t last = 0;

	explicit Book(std::string n) : name(std::move(n)) {}
	void on_trade(std::function<void(const Trade &)> f) { listeners.push_back(std::move(f)); }
	std::optional<int64_t> best(Side side) const {
		if (side == Side::BUY) return buys.empty() ? std::nullopt : std::optional<int64_t>(buys.rbegin()->first);
		return sells.empty() ? std::nullopt : std::optional<int64_t>(sells.begin()->first);
	}
	std::optional<int64_t> spread() const {
		auto b = best(Side::BUY), s = best(Side::SELL);
		if (b && s) return *s - *b;
		return std::nullopt;
	}
	// returns what was traded; the rest of a limit order waits in the book
	std::vector<Trade> place(const OrderPtr &op, int64_t now) {
		Order &o = *op;
		if (o.amount <= 0 || (o.price <= 0 && o.kind != Kind::MARKET)) throw MarketError("order " + std::to_string(o.id) + ": price and amount must be positive");
		if (open.count(o.id)) throw MarketError("order " + std::to_string(o.id) + " exists already");
		if (o.kind == Kind::ALL_OR_NONE && available(o) < o.amount) return {};
		std::vector<Trade> made;
		while (!o.done()) {
			auto best_price = best(o.side == Side::BUY ? Side::SELL : Side::BUY);
			if (!best_price || !crosses(o, *best_price)) break;
			auto &across = o.side == Side::BUY ? sells : buys;
			Level &level = across.at(*best_price);
			while (!o.done() && !level.orders.empty()) {
				Order &resting = *level.orders.front();
				int64_t n = std::min(o.left, resting.left);
				o.left -= n;
				resting.left -= n;
				level.total -= n;
				made.push_back(o.side == Side::BUY ? Trade{o.owner, resting.owner, *best_price, n, now} : Trade{resting.owner, o.owner, *best_price, n, now});
				if (resting.done()) {
					open.erase(resting.id);
					level.orders.pop_front();
				}
			}
			if (level.orders.empty()) across.erase(*best_price);
		}
		if (!o.done() && o.kind == Kind::LIMIT) {
			auto &mine = o.side == Side::BUY ? buys : sells;
			auto it = mine.find(o.price);
			if (it == mine.end()) it = mine.emplace(o.price, Level{o.price, {}, 0}).first;
			it->second.add(op);
			open[o.id] = op;
		}
		for (const Trade &t : made) {
			trades.push_back(t);
			last = t.price;
			for (auto &f : listeners) f(t);
		}
		return made;
	}
	OrderPtr cancel(int64_t id) {
		auto found = open.find(id);
		if (found == open.end()) throw MarketError("no open order " + std::to_string(id));
		OrderPtr o = found->second;
		auto &mine = o->side == Side::BUY ? buys : sells;
		Level &level = mine.at(o->price);
		level.orders.erase(std::remove_if(level.orders.begin(), level.orders.end(), [&](const OrderPtr &x) { return x->id == id; }), level.orders.end());
		level.total -= o->left;
		if (level.orders.empty()) mine.erase(o->price);
		open.erase(id);
		return o;
	}
	std::vector<std::tuple<int64_t, int64_t, int64_t>> depth(Side side, size_t n) const {
		std::vector<std::tuple<int64_t, int64_t, int64_t>> out;
		auto add = [&](const std::pair<const int64_t, Level> &kv) { out.emplace_back(kv.first, kv.second.total, kv.second.orders.size()); };
		if (side == Side::BUY) {
			for (auto it = buys.rbegin(); it != buys.rend() && out.size() < n; ++it) add(*it);
		} else {
			for (auto it = sells.begin(); it != sells.end() && out.size() < n; ++it) add(*it);
		}
		return out;
	}
	// what must hold after every order
	void check() const {
		size_t n = 0;
		for (Side side : {Side::BUY, Side::SELL}) {
			const auto &mine = side == Side::BUY ? buys : sells;
			for (const auto &[p, level] : mine) {
				if (level.orders.empty()) assertion("empty level " + std::to_string(p));
				int64_t sum = 0;
				for (const auto &o : level.orders) sum += o->left;
				if (sum != level.total) assertion("total of level " + std::to_string(p));
				for (const auto &o : level.orders)
					if (!(o->price == p && o->side == side && open.count(o->id))) assertion("order " + std::to_string(o->id) + " is in the wrong place");
				n += level.orders.size();
			}
		}
		if (n != open.size()) assertion("open orders");
		auto s = spread();
		if (s && *s <= 0) assertion("the book is crossed");
	}

private:
	static bool crosses(const Order &o, int64_t price) {
		if (o.kind == Kind::MARKET) return true;
		return o.side == Side::BUY ? price <= o.price : price >= o.price;
	}
	int64_t available(const Order &o) const {
		const auto &across = o.side == Side::BUY ? sells : buys;
		int64_t sum = 0;
		for (const auto &[p, level] : across)
			if (crosses(o, p)) sum += level.total;
		return sum;
	}
};

struct Account {
	std::string name;
	int64_t cash = 0, traded = 0;
	std::unordered_map<std::string, int64_t> shares;
	int64_t worth(const std::unordered_map<std::string, int64_t> &prices) const {
		int64_t s = cash;
		for (const auto &[k, n] : shares) {
			auto it = prices.find(k);
			s += n * (it == prices.end() ? 0 : it->second);
		}
		return s;
	}
};
class Bank {
public:
	std::vector<std::unique_ptr<Account>> accounts; // in the order they were created
	std::unordered_map<std::string, Account *> by_name;
	Account &of(const std::string &name) {
		auto it = by_name.find(name);
		if (it != by_name.end()) return *it->second;
		accounts.push_back(std::make_unique<Account>());
		accounts.back()->name = name;
		return *(by_name[name] = accounts.back().get());
	}
	void settle(const std::string &symbol, const Trade &t) {
		for (auto [who, sign] : {std::pair<const std::string &, int>{t.buyer, 1}, {t.seller, -1}}) {
			Account &a = of(who);
			a.cash -= sign * t.price * t.amount;
			a.shares[symbol] += sign * t.amount;
			a.traded += t.amount;
		}
	}
	int64_t total_cash() const {
		int64_t s = 0;
		for (const auto &a : accounts) s += a->cash;
		return s;
	}
};
struct Candle {
	int64_t start_minute; // minutes after midnight, 09:00 plus the slot
	int64_t first, high, low, last, amount = 0;
	void add(int64_t price, int64_t n) {
		high = std::max(high, price);
		low = std::min(low, price);
		last = price;
		amount += n;
	}
	std::string str() const {
		char hm[8];
		std::snprintf(hm, sizeof hm, "%02d:%02d", (int)((start_minute / 60) % 24), (int)(start_minute % 60));
		return std::string(hm) + " " + right(money(first), 8) + " " + right(money(high), 8) + " " + right(money(low), 8) + " " + right(money(last), 8) + " " + rj(amount, 7);
	}
};
struct Chart {
	int64_t minutes, slot = -1;
	std::vector<Candle> candles;
	explicit Chart(int64_t m) : minutes(m) {}
	void add(const Trade &t) {
		int64_t s = t.at / (minutes * 60); // at >= 0
		if (s != slot) {
			slot = s;
			candles.push_back({9 * 60 + s * minutes, t.price, t.price, t.price, t.price});
		}
		candles.back().add(t.price, t.amount);
	}
};

class Exchange {
public:
	Book book;
	Bank bank;
	Chart chart{5};
	int64_t now = 0, next_id = 1;
	explicit Exchange(const std::string &symbol) : book(symbol) {
		book.on_trade([this, symbol](const Trade &t) { bank.settle(symbol, t); });
		book.on_trade([this](const Trade &t) { chart.add(t); });
	}
	OrderPtr order(const std::string &owner, Side side, Kind kind, int64_t price, int64_t amount) {
		auto o = std::make_shared<Order>(next_id, owner, side, kind, price, amount);
		next_id++;
		book.place(o, now);
		return o;
	}
	void show_book() const {
		std::cout << book.name << ": last " << money(book.last) << ", " << book.open.size() << " open, " << book.trades.size() << " trades\n";
		auto sells = book.depth(Side::SELL, 5);
		for (auto it = sells.rbegin(); it != sells.rend(); ++it) {
			auto [price, amount, n] = *it;
			std::cout << "  " << std::string(16, ' ') << " " << right(money(price), 8) << " " << rj(amount, 6) << " (" << n << ")\n";
		}
		for (auto [price, amount, n] : book.depth(Side::BUY, 5)) std::cout << "  " << rj(amount, 8) << " " << right("(" + std::to_string(n) + ")", 7) << " " << right(money(price), 8) << "\n";
	}
	void show_accounts() const {
		std::unordered_map<std::string, int64_t> prices{{book.name, book.last}};
		std::vector<const Account *> all_of;
		for (const auto &a : bank.accounts) all_of.push_back(a.get());
		std::stable_sort(all_of.begin(), all_of.end(), [&](const Account *a, const Account *b) { return -a->worth(prices) < -b->worth(prices); });
		for (const Account *a : all_of) {
			auto it = a->shares.find(book.name);
			std::cout << "  " << left(a->name, 8) << " " << right(money(a->cash), 12) << " " << rj(it == a->shares.end() ? 0 : it->second, 6) << " " << right(money(a->worth(prices)), 12) << "\n";
		}
		if (bank.total_cash() != 0) assertion("money appeared");
	}
};

static int64_t number_after(const std::vector<std::string> &w) {
	if (w.size() != 2) throw MarketError("'" + w[0] + "' wants one number");
	return py_int(w[1]);
}

static void command(Exchange &x, const std::vector<std::string> &w) {
	const std::string &c = w[0];
	if (c == "book") x.show_book();
	else if (c == "accounts") x.show_accounts();
	else if (c == "tick") x.now += number_after(w);
	else if (c == "cancel") {
		OrderPtr o = x.book.cancel(number_after(w));
		std::cout << "cancelled " << o->str() << "\n";
	} else if (c == "candles") {
		for (const Candle &cd : x.chart.candles) std::cout << "  " << cd.str() << "\n";
	} else {
		if ((c != "buy" && c != "sell") || w.size() < 4) {
			std::string all;
			for (size_t i = 0; i < w.size(); i++) all += (i ? " " : "") + w[i];
			throw MarketError("'" + all + "' is not understood");
		}
		bool market = w[3] == "market";
		auto has = [&](const char *s) { return std::find(w.begin(), w.end(), s) != w.end(); };
		Kind kind = market ? Kind::MARKET : has("now") ? Kind::NOW_OR_NEVER : has("all") ? Kind::ALL_OR_NONE : Kind::LIMIT;
		size_t before = x.book.trades.size();
		int64_t price = market ? 0 : cents(w[3]);
		int64_t amount = py_int(w[2]);
		OrderPtr o = x.order(w[1], c == "buy" ? Side::BUY : Side::SELL, kind, price, amount);
		std::cout << o->str() << "\n";
		for (size_t i = before; i < x.book.trades.size(); i++) std::cout << "   " << x.book.trades[i].str() << "\n";
	}
}

static void run_file(const std::string &path) {
	std::ifstream f(path);
	if (!f) throw Error("Cannot find or open file: " + path);
	Exchange x("YMM");
	std::string line;
	for (int i = 1; std::getline(f, line); i++) {
		size_t a = line.find_first_not_of(" \t\r\n\f\v"), b = line.find_last_not_of(" \t\r\n\f\v");
		std::string t = a == std::string::npos ? "" : line.substr(a, b - a + 1);
		std::vector<std::string> w;
		for (size_t p = 0; p < t.size();) {
			size_t q = t.find(' ', p);
			if (q == std::string::npos) q = t.size();
			if (q > p) w.push_back(t.substr(p, q - p));
			p = q + 1;
		}
		if (w.empty()) continue;
		try {
			command(x, w);
		} catch (const MarketError &e) {
			std::cout << "line " << i << ": " << e.what() << "\n";
		} catch (const ValueError &e) {
			std::cout << "line " << i << ": " << e.what() << "\n";
		}
	}
}

static void simulate(int64_t orders, int64_t seed) {
	if (orders < 1) throw Usage("at least 1 order");
	Exchange x("SIM");
	Generator random(seed);
	static const char *const names[6] = {"ann", "bob", "cid", "dee", "eve", "fay"};
	int64_t mid = 10000;
	auto t0 = std::chrono::steady_clock::now();
	for (int64_t i = 0; i < orders; i++) {
		x.now += random.randint(0, 3);
		mid = std::max<int64_t>(500, mid + random.randint(-3, 3));
		Side side = random.below(2) == 0 ? Side::BUY : Side::SELL;
		int64_t away = random.randint(-10, 60);
		int64_t dice = random.below(20);
		if (dice == 0 && !x.book.open.empty()) {
			auto it = x.book.open.begin();
			std::advance(it, random.below((int64_t)x.book.open.size()));
			x.book.cancel(it->first);
			continue;
		}
		Kind kind = dice == 1 ? Kind::MARKET : dice == 2 ? Kind::NOW_OR_NEVER : dice == 3 ? Kind::ALL_OR_NONE : Kind::LIMIT;
		const char *who = names[random.below(6)];
		int64_t price = side == Side::BUY ? mid - away : mid + away;
		x.order(who, side, kind, price, random.randint(1, 100));
		if (i % 500 == 0) x.book.check();
	}
	x.book.check();
	std::fprintf(stderr, "%.0f orders/s\n", orders / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	x.show_book();
	x.show_accounts();
	for (size_t i = 0; i < std::min<size_t>(8, x.chart.candles.size()); i++) std::cout << "  " << x.chart.candles[i].str() << "\n";
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	int status = 0;
	try {
		std::string cmd = argc > 1 ? argv[1] : "";
		if (cmd == "run" && argc == 3) run_file(argv[2]);
		else if (cmd == "simulate" && argc == 4) {
			int64_t n = py_int(argv[2]);
			int64_t seed = py_int(argv[3]);
			simulate(n, seed);
		} else throw Usage("bourse run FILE | bourse simulate ORDERS SEED");
	} catch (const Usage &e) {
		std::cout.flush();
		std::cerr << "usage: " << e.what() << "\n";
		status = 2;
	} catch (const Error &e) {
		std::cout.flush();
		std::cerr << "bourse: " << e.what() << "\n";
		status = 1;
	}
	return status;
}
