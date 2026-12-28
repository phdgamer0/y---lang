// Hand-written C++17 version of apps/cavern/src/main.ymm: same world-file parser and errors, same rules, same Random.Generator
// (as in apps/bourse/hand), same output including the "> " prompt and the echo of every line.
// Differs: things are a small class hierarchy of unique_ptr (moved between room and bag; the program shares objects by reference),
// rooms and exits are insertion-ordered maps (vector + index); an uncaught error of the program (a bad number or a missing field in the
// world file, no room "cellar") prints "error: Class: message" and exits 1 (the VM prints its full diagnostic); take("all") is a loop here
// where the program recurses (the VM would stop at 20000 nested calls on a room with thousands of things).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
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

struct WorldError { std::string message; };
struct IOError { std::string message; };
struct Crash { std::string what; };

static std::string out; // everything the program prints
static void say(const std::string &s) { out += s; out += '\n'; }

static bool isSp(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static std::string trimmed(const std::string &s) {
	size_t b = 0, e = s.size();
	while (b < e && isSp(s[b])) b++;
	while (e > b && isSp(s[e - 1])) e--;
	return s.substr(b, e - b);
}
static std::vector<std::string> splitWs(const std::string &s) {
	std::vector<std::string> v;
	size_t i = 0;
	while (i < s.size()) {
		while (i < s.size() && isSp(s[i])) i++;
		size_t j = i;
		while (j < s.size() && !isSp(s[j])) j++;
		if (j > i) v.push_back(s.substr(i, j - i));
		i = j;
	}
	return v;
}
static std::vector<std::string> splitOn(const std::string &s, const std::string &sep) {
	std::vector<std::string> v;
	size_t from = 0, at;
	while ((at = s.find(sep, from)) != std::string::npos) { v.push_back(s.substr(from, at - from)); from = at + sep.size(); }
	v.push_back(s.substr(from));
	return v;
}
static std::string joinWith(const std::vector<std::string> &v, size_t from, const std::string &sep) {
	std::string r;
	for (size_t i = from; i < v.size(); i++) { if (i > from) r += sep; r += v[i]; }
	return r;
}
static int64_t toInt(const std::string &text) {
	size_t a = 0, b = text.size();
	while (a < b && isSp(text[a])) a++;
	while (b > a && isSp(text[b - 1])) b--;
	size_t i = a;
	if (i < b && (text[i] == '+' || text[i] == '-')) i++;
	bool ok = i < b;
	for (size_t k = i; k < b; k++) if (text[k] < '0' || text[k] > '9') ok = false;
	errno = 0;
	long long v = ok ? std::strtoll(text.c_str() + a, nullptr, 10) : 0;
	if (!ok || errno) throw Crash{"ValueError: Invalid literal for int(): '" + text + "'"};
	return v;
}
static const std::string &at(const std::vector<std::string> &v, size_t i) {
	if (i >= v.size()) throw Crash{"IndexError: List index out of bounds"};
	return v[i];
}

struct Player;
enum Kind : uint8_t { K_THING, K_FOOD, K_GEAR, K_LAMP, K_KEY, K_TREASURE }; // a tag instead of RTTI: `is Gear as g` is a tag test
struct Thing {
	std::string name, text;
	Kind kind = K_THING;
	bool frozen = false; // the program's `drop` command binds the object with `let const`: it stays const (book 4.8) and later writes raise ConstError
	Thing(std::string n, std::string t) : name(std::move(n)), text(std::move(t)) {}
	virtual ~Thing() {}
	virtual std::string describe() { return text; }
	virtual std::string use(Player &who);
	virtual int64_t value() { return 1; }
};
typedef std::unique_ptr<Thing> ThingP;
struct Food : Thing {
	int64_t energy;
	Food(std::string n, std::string t, int64_t e) : Thing(std::move(n), std::move(t)), energy(e) { kind = K_FOOD; }
	std::string use(Player &who) override;
};
struct Gear : Thing {
	int64_t attack, defence;
	bool worn = false;
	Gear(std::string n, std::string t, int64_t a, int64_t d) : Thing(std::move(n), std::move(t)), attack(a), defence(d) { kind = K_GEAR; }
	std::string use(Player &) override {
		if (frozen) throw Crash{"ConstError: Cannot change property 'worn' of a const object"};
		worn = !worn;
		return std::string("You ") + (worn ? "ready" : "put away") + " the " + name + ".";
	}
	std::string describe() override { return text + " (attack " + std::to_string(attack) + ", defence " + std::to_string(defence) + (worn ? ", in use" : "") + ")"; }
	int64_t value() override { return 5 + attack + defence; }
};
struct Lamp : Thing {
	bool lit = false;
	int64_t oil = 12;
	Lamp(std::string n, std::string t) : Thing(std::move(n), std::move(t)) { kind = K_LAMP; }
	std::string use(Player &) override {
		if (oil <= 0) return "The lamp is empty.";
		if (frozen) throw Crash{"ConstError: Cannot change property 'lit' of a const object"};
		lit = !lit;
		return lit ? "The lamp burns." : "The lamp is out.";
	}
	bool burn() {
		if (!lit) return false;
		if (frozen) throw Crash{"ConstError: Cannot change property 'oil' of a const object"};
		oil--;
		if (oil == 0) lit = false;
		return oil == 0;
	}
};
struct Key : Thing {
	std::string opens;
	Key(std::string n, std::string t, std::string o) : Thing(std::move(n), std::move(t)), opens(std::move(o)) { kind = K_KEY; }
};
struct Treasure : Thing {
	int64_t worth;
	Treasure(std::string n, std::string t, int64_t w) : Thing(std::move(n), std::move(t)), worth(w) { kind = K_TREASURE; }
	int64_t value() override { return worth; }
};
struct Foe { std::string name; int64_t hp, power, reward; };
struct Exit { std::string to, lock; bool locked; };

template <class V> struct OrderedMap { // a dict: insertion order, an existing key keeps its place
	std::vector<std::string> keys;
	std::vector<V> vals;
	std::unordered_map<std::string, size_t> idx;
	V *find(const std::string &k) { auto it = idx.find(k); return it == idx.end() ? nullptr : &vals[it->second]; }
	void set(const std::string &k, V v) {
		auto it = idx.find(k);
		if (it != idx.end()) vals[it->second] = std::move(v);
		else { idx[k] = keys.size(); keys.push_back(k); vals.push_back(std::move(v)); }
	}
};
struct Room {
	std::string id, title, text;
	bool dark = false;
	OrderedMap<Exit> exits;
	std::vector<ThingP> things;
	std::vector<Foe> foes;
};
struct Player {
	int64_t hp = 20, maxHp = 20, score = 0;
	std::vector<ThingP> bag;
	Thing *find(const std::string &name) {
		for (auto &t : bag) if (t->name == name) return t.get();
		return nullptr;
	}
	ThingP drop(const std::string &name) {
		for (size_t i = 0; i < bag.size(); i++)
			if (bag[i]->name == name) { ThingP t = std::move(bag[i]); bag.erase(bag.begin() + i); return t; }
		return nullptr;
	}
	int64_t attack() {
		int64_t n = 2;
		for (auto &t : bag) if (t->kind == K_GEAR) { auto *g = static_cast<Gear *>(t.get()); if (g->worn) n += g->attack; }
		return n;
	}
	int64_t defence() {
		int64_t n = 0;
		for (auto &t : bag) if (t->kind == K_GEAR) { auto *g = static_cast<Gear *>(t.get()); if (g->worn) n += g->defence; }
		return n;
	}
	bool hasLight() {
		for (auto &t : bag) if (t->kind == K_LAMP && static_cast<Lamp *>(t.get())->lit) return true;
		return false;
	}
};
std::string Thing::use(Player &) { return "You cannot use the " + name + "."; }
std::string Food::use(Player &who) {
	int64_t healed = std::min(energy, who.maxHp - who.hp);
	who.hp += healed;
	std::string nm = name;
	ThingP gone = who.drop(name); // may be this very object: it lives until the end of the call
	return "You eat the " + nm + " and gain " + std::to_string(healed) + " health.";
}

static ThingP makeThing(const std::string &line) {
	std::vector<std::string> parts = splitOn(line, " | ");
	if (parts.size() != 2) throw WorldError{"item needs a kind: " + line};
	std::vector<std::string> words = splitOn(parts[0], " ");
	std::string name = words[0];
	std::string text = joinWith(words, 1, " ");
	std::vector<std::string> kind = splitWs(parts[1]);
	const std::string &k = at(kind, 0);
	if (k == "food") return ThingP(new Food(name, text, toInt(at(kind, 1))));
	if (k == "weapon") return ThingP(new Gear(name, text, toInt(at(kind, 1)), 0));
	if (k == "armour") return ThingP(new Gear(name, text, 0, toInt(at(kind, 1))));
	if (k == "light") return ThingP(new Lamp(name, text));
	if (k == "key") return ThingP(new Key(name, text, at(kind, 1)));
	if (k == "treasure") return ThingP(new Treasure(name, text, toInt(at(kind, 1))));
	throw WorldError{"unknown kind " + k};
}

struct World {
	std::vector<std::unique_ptr<Room>> rooms; // insertion order
	std::unordered_map<std::string, size_t> idx;
	Room *find(const std::string &id) { auto it = idx.find(id); return it == idx.end() ? nullptr : rooms[it->second].get(); }
};
static void partition(const std::string &s, const std::string &sep, std::string &a, std::string &rest) {
	size_t at = s.find(sep);
	if (at == std::string::npos) { a = s; rest = ""; return; }
	a = s.substr(0, at);
	rest = s.substr(at + sep.size());
}
static World loadWorld(const std::string &path) {
	World w;
	Room *current = nullptr;
	std::ifstream f(path, std::ios::binary);
	if (!f) throw IOError{"Cannot find or open file: " + path};
	std::string line;
	for (int64_t n = 1; std::getline(f, line); n++) {
		std::string tl = trimmed(line);
		if (tl.empty()) continue;
		std::string word, rest;
		partition(tl, " ", word, rest);
		if (line[0] != ' ') {
			if (word != "room") throw WorldError{"line " + std::to_string(n) + ": expected a room"};
			std::string id, title;
			partition(rest, " ", id, title);
			auto room = std::make_unique<Room>();
			room->id = id;
			room->title = title;
			current = room.get();
			auto it = w.idx.find(id);
			if (it != w.idx.end()) w.rooms[it->second] = std::move(room);
			else { w.idx[id] = w.rooms.size(); w.rooms.push_back(std::move(room)); }
			continue;
		}
		if (!current) throw WorldError{"line " + std::to_string(n) + ": no room yet"};
		if (word == "exit") {
			std::vector<std::string> v = splitWs(rest);
			std::string to = at(v, 1);
			current->exits.set(at(v, 0), Exit{to, v.size() == 4 ? v[3] : "", v.size() == 4});
		} else if (word == "item") current->things.push_back(makeThing(rest));
		else if (word == "foe") {
			std::vector<std::string> v = splitWs(rest);
			const std::string &name = at(v, 0);
			int64_t hp = toInt(at(v, 1)), power = toInt(at(v, 2)), reward = toInt(at(v, 3));
			current->foes.push_back(Foe{name, hp, power, reward});
		} else if (word == "dark") current->dark = true;
		else current->text += (current->text.empty() ? "" : " ") + tl;
	}
	for (auto &room : w.rooms)
		for (size_t i = 0; i < room->exits.keys.size(); i++)
			if (!w.find(room->exits.vals[i].to)) throw WorldError{room->id + ": exit " + room->exits.keys[i] + " leads to unknown room " + room->exits.vals[i].to};
	return w;
}

class Game {
public:
	World &world;
	Room *here;
	Player player;
	Generator rng{99};
	bool done = false;
	int64_t turns = 0;
	Game(World &w, const std::string &start) : world(w) {
		here = w.find(start);
		if (!here) throw Crash{"KeyError: " + start};
	}
	void look() {
		say("\n== " + here->title);
		if (here->dark && !player.hasLight()) { say("It is too dark to see."); return; }
		say(here->text);
		if (!here->things.empty()) {
			std::string s = "You see: ";
			for (size_t i = 0; i < here->things.size(); i++) { if (i) s += ", "; s += here->things[i]->name; }
			say(s);
		}
		for (auto &foe : here->foes) say("A " + foe.name + " is here (" + std::to_string(foe.hp) + " health).");
		std::string s = "Exits: ";
		for (size_t i = 0; i < here->exits.keys.size(); i++) { if (i) s += ", "; s += here->exits.keys[i]; }
		say(s);
	}
	void command(const std::string &line) {
		std::string low = line;
		for (auto &c : low) if (c >= 'A' && c <= 'Z') c += 32;
		std::vector<std::string> words = splitWs(low);
		const std::string &verb = words[0];
		std::string noun = words.size() > 1 ? words[1] : "";
		turns++;
		if (verb == "look") look();
		else if (verb == "go") go(noun);
		else if (verb == "take") take(noun);
		else if (verb == "drop") {
			ThingP t = player.drop(noun);
			if (!t) say("You do not have that.");
			else { t->frozen = true; here->things.push_back(std::move(t)); say("Dropped."); }
		} else if (verb == "use") {
			Thing *t = player.find(noun);
			if (!t) say("You do not have that.");
			else say(t->use(player));
		} else if (verb == "bag") {
			for (auto &t : player.bag) {
				std::string nm = t->name;
				if (nm.size() < 8) nm.append(8 - nm.size(), ' ');
				say("  " + nm + " " + t->describe());
			}
			say("  health " + std::to_string(player.hp) + "/" + std::to_string(player.maxHp) + ", attack " + std::to_string(player.attack()) + ", defence " +
				std::to_string(player.defence()) + ", score " + std::to_string(player.score));
		} else if (verb == "hit") fight(noun);
		else if (verb == "quit") done = true;
		else say("I do not know how to " + verb + ".");
		afterTurn();
	}

private:
	void go(const std::string &dir) {
		Exit *e = here->exits.find(dir);
		if (!e) { say("You cannot go that way."); return; }
		if (e->locked) {
			bool opened = false;
			for (auto &t : player.bag) if (t->kind == K_KEY && static_cast<Key *>(t.get())->opens == e->lock) opened = true;
			if (!opened) { say("It is locked."); return; }
			say("The key turns.");
		}
		if (!here->foes.empty() && rng.below(3) == 0) { say("The " + here->foes[0].name + " blocks the way!"); return; }
		here = world.find(e->to);
		look();
	}
	void take(const std::string &noun) {
		for (;;) {
			bool taken = false;
			for (size_t i = 0; i < here->things.size(); i++) {
				ThingP &t = here->things[i];
				if (t->name == noun || noun == "all") {
					player.score += t->value();
					std::string nm = t->name;
					player.bag.push_back(std::move(t));
					here->things.erase(here->things.begin() + i);
					say("Taken: " + nm + ".");
					taken = true;
					break;
				}
			}
			if (taken && noun == "all") continue; // the program calls take("all") again
			if (!taken && noun != "all") say("There is no such thing here.");
			return;
		}
	}
	void fight(const std::string &noun) {
		for (auto &foe : here->foes) {
			if (foe.name != noun) continue;
			int64_t blow = player.attack() + rng.randint(0, 3);
			foe.hp -= blow;
			out += "You hit the " + foe.name + " for " + std::to_string(blow) + ". ";
			if (foe.hp <= 0) {
				say("It falls.");
				player.score += foe.reward;
				here->foes.erase(std::remove_if(here->foes.begin(), here->foes.end(), [](const Foe &f) { return f.hp <= 0; }), here->foes.end());
			} else say("It has " + std::to_string(foe.hp) + " left.");
			return;
		}
		say("Nobody of that name.");
	}
	void afterTurn() {
		for (auto &t : player.bag) if (t->kind == K_LAMP && static_cast<Lamp *>(t.get())->burn()) say("The lamp sputters and dies.");
		for (auto &foe : here->foes) {
			int64_t pain = std::max<int64_t>(0, foe.power + rng.randint(-1, 2) - player.defence());
			if (rng.below(2) == 0) continue;
			player.hp -= pain;
			say("The " + foe.name + " strikes for " + std::to_string(pain) + ". Health " + std::to_string(player.hp) + ".");
		}
		if (player.hp <= 0) { say("You die."); done = true; }
		if (player.find("crown") && here->foes.empty()) { say("You hold the crown. You win!"); done = true; }
	}
};

static void flush() { std::fwrite(out.data(), 1, out.size(), stdout); out.clear(); }

int main(int argc, char **argv) {
	std::string path = argc > 1 ? argv[1] : "world.txt";
	std::ios::sync_with_stdio(false);
	try {
		World world = loadWorld(path);
		Game game(world, "cellar");
		game.look();
		std::string raw;
		while (!game.done) {
			out += "> ";
			if (!std::getline(std::cin, raw)) throw 0; // EOFError
			std::string line = trimmed(raw);
			say(line);
			if (!line.empty()) game.command(line);
			if (out.size() > (1u << 20)) flush();
		}
		say(std::to_string(game.turns) + " turns, score " + std::to_string(game.player.score) + ", health " + std::to_string(game.player.hp));
	} catch (int) { out += "\nThe end of the script.\n"; }
	catch (WorldError &e) { flush(); std::fprintf(stderr, "bad world: %s\n", e.message.c_str()); return 1; }
	catch (IOError &e) { flush(); std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
	catch (Crash &e) { flush(); std::fprintf(stderr, "error: %s\n", e.what.c_str()); return 1; }
	flush();
	return 0;
}
