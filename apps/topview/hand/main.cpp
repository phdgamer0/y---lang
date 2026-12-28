// Hand-written C++17 version of apps/topview/src/{main,snapshot,table}.ymm (the one-table modes `once` and `between`; the curses
// program src/live.ymm is a separate program with the Ncurses library and is not ported): same stat parsing, same rows, same ordering
// (cpu and memory sort by (-value, pid), name by "lowered-name pid:8"), same texts and messages.
// Differs: the process "dict" is a vector in insertion order plus an index map (an existing pid keeps its place when a later folder
// overwrites it, as a dict does); int() of a number beyond int64 in a stat line counts as a bad line (the VM would make a bigint);
// the directory listing uses std::filesystem like the VM's Os.ListNames (a regular file as root lists its lines, as there).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

struct IOError { std::string message; };
struct ValueError { std::string message; };

static const char *WS = " \t\n\r\v\f";
static bool isws(char c) { return c && std::strchr(WS, c); }
static std::string trimmed(const std::string &s) {
	size_t b = s.find_first_not_of(WS);
	if (b == std::string::npos) return "";
	return s.substr(b, s.find_last_not_of(WS) + 1 - b);
}
static std::vector<std::string> splitWs(const std::string &s) {
	std::vector<std::string> out;
	size_t i = 0;
	while (i < s.size()) {
		while (i < s.size() && isws(s[i])) i++;
		size_t j = i;
		while (j < s.size() && !isws(s[j])) j++;
		if (j > i) out.push_back(s.substr(i, j - i));
		i = j;
	}
	return out;
}
static int64_t toInt(const std::string &text) { // int(): blanks around, sign, digits, fits 64 bits
	std::string t = trimmed(text);
	bool n = !t.empty() && t[0] == '-';
	if (!t.empty() && (t[0] == '-' || t[0] == '+')) t.erase(0, 1);
	if (t.empty() || t.find_first_not_of("0123456789") != std::string::npos) throw ValueError{"Invalid literal for int(): '" + text + "'"};
	errno = 0;
	long long v = std::strtoll(((n ? "-" : "") + t).c_str(), nullptr, 10);
	if (errno) throw ValueError{"Invalid literal for int(): '" + text + "'"};
	return v;
}
static double toFloat(const std::string &text) {
	std::string t = trimmed(text);
	char *end = nullptr;
	double d = 0;
	if (!t.empty() && t.find_first_of("xXpP") == std::string::npos) { d = std::strtod(t.c_str(), &end); if (end == t.c_str() + t.size()) return d; }
	throw ValueError{"Could not convert string to float: '" + text + "'"};
}
static std::string readFile(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) throw IOError{"Cannot find or open file: " + path};
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Process {
	int64_t pid, parent;
	std::string name, state;
	int64_t ticks, threads, pages;
};

static Process parseStat(const std::string &text) {
	size_t open = text.find('('), close = text.rfind(')');
	if (open == std::string::npos || close == std::string::npos || close < open) throw ValueError{"not a stat line"};
	std::vector<std::string> rest = splitWs(text.substr(close + 1));
	if (rest.size() < 22) throw ValueError{"a stat line with too few fields"};
	Process p;
	p.pid = toInt(text.substr(0, open));
	p.parent = toInt(rest[1]);
	p.name = text.substr(open + 1, close - open - 1);
	p.state = rest[0];
	p.ticks = toInt(rest[11]) + toInt(rest[12]);
	p.threads = toInt(rest[17]);
	p.pages = toInt(rest[21]);
	return p;
}

struct Snapshot {
	std::vector<Process> processes; // insertion order
	std::unordered_map<int64_t, size_t> index;
	int64_t skipped = 0, totalKb = 0, freeKb = 0;

	explicit Snapshot(const std::string &root) {
		std::vector<std::string> names;
		std::error_code ec;
		if (!fs::exists(root, ec)) throw IOError{"Path not found: " + root};
		if (fs::is_directory(root, ec)) {
			for (const auto &e : fs::directory_iterator(root)) names.push_back(e.path().filename().string());
		} else if (fs::is_regular_file(root, ec)) {
			std::ifstream file(root);
			std::string line;
			while (std::getline(file, line)) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				names.push_back(line);
			}
		} else throw IOError{"Path is not a valid file or directory: " + root};
		for (const std::string &name : names) {
			if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
			try {
				Process p = parseStat(readFile(root + "/" + name + "/stat"));
				auto it = index.find(p.pid);
				if (it == index.end()) { index[p.pid] = processes.size(); processes.push_back(std::move(p)); }
				else processes[it->second] = std::move(p);
			} catch (IOError &) { skipped++; }
			catch (ValueError &) { skipped++; }
		}
		std::string mem = readFile(root + "/meminfo");
		size_t from = 0;
		while (from <= mem.size()) {
			size_t at = mem.find('\n', from);
			if (at == std::string::npos) at = mem.size();
			std::vector<std::string> parts = splitWs(mem.substr(from, at - from));
			from = at + 1;
			if (parts.size() < 2) continue;
			if (parts[0] == "MemTotal:") totalKb = toInt(parts[1]);
			if (parts[0] == "MemAvailable:") freeKb = toInt(parts[1]);
		}
	}
	const Process *find(int64_t pid) const {
		auto it = index.find(pid);
		return it == index.end() ? nullptr : &processes[it->second];
	}
	// the children of every process, each list in order of pid; a process whose parent is not here is a root (key 0)
	std::map<int64_t, std::vector<int64_t>> children() const {
		std::vector<int64_t> pids;
		for (auto &p : processes) pids.push_back(p.pid);
		std::sort(pids.begin(), pids.end());
		std::map<int64_t, std::vector<int64_t>> out;
		for (int64_t pid : pids) {
			const Process &p = *find(pid);
			int64_t up = find(p.parent) ? p.parent : 0;
			out[up].push_back(pid);
		}
		return out;
	}
};

enum class Order { CPU, MEMORY, NAME, TREE };
struct Row {
	const Process *process;
	double cpu, memory;
	int64_t depth;
	std::string text(size_t width) const {
		const Process &p = *process;
		char buf[96];
		std::snprintf(buf, sizeof buf, "%7lld %s %6.1f %6.1f %4lld ", (long long)p.pid, p.state.c_str(), cpu, memory, (long long)p.threads);
		std::string line = buf;
		for (int64_t i = 0; i < depth; i++) line += "  ";
		line += p.name;
		return line.size() <= width ? line : line.substr(0, width - 1) + "~";
	}
};
static const char *HEADER = "    PID S   CPU%   MEM%  THR NAME";
static const double TICKS = 100.0;

static Row rowOf(const Snapshot &before, const Snapshot &now, double seconds, int64_t pid, int64_t depth) {
	const Process &p = *now.find(pid);
	const Process *o = before.find(pid);
	int64_t old = o ? o->ticks : p.ticks;
	double cpu = (double)(p.ticks - old) / TICKS / seconds * 100.0;
	double memory = 100.0 * (double)p.pages * 4 / (double)std::max<int64_t>(1, now.totalKb);
	return {&p, cpu > 0.0 ? cpu : 0.0, memory, depth};
}
static void walk(const Snapshot &before, const Snapshot &now, double seconds, const std::map<int64_t, std::vector<int64_t>> &children, int64_t at, int64_t depth, std::vector<Row> &out) {
	auto it = children.find(at);
	if (it == children.end()) return;
	for (int64_t pid : it->second) {
		out.push_back(rowOf(before, now, seconds, pid, depth));
		walk(before, now, seconds, children, pid, depth + 1, out);
	}
}
static std::vector<Row> rows(const Snapshot &before, const Snapshot &now, double seconds, Order order) {
	std::vector<Row> out;
	if (order == Order::TREE) { walk(before, now, seconds, now.children(), 0, 0, out); return out; }
	for (auto &p : now.processes) out.push_back(rowOf(before, now, seconds, p.pid, 0));
	if (order == Order::CPU) {
		std::stable_sort(out.begin(), out.end(), [](const Row &a, const Row &b) { return -a.cpu < -b.cpu || (-a.cpu == -b.cpu && a.process->pid < b.process->pid); });
	} else if (order == Order::MEMORY) {
		std::stable_sort(out.begin(), out.end(), [](const Row &a, const Row &b) { return -a.memory < -b.memory || (-a.memory == -b.memory && a.process->pid < b.process->pid); });
	} else {
		std::vector<std::pair<std::string, Row>> keyed;
		keyed.reserve(out.size());
		for (auto &r : out) {
			std::string low = r.process->name;
			for (auto &c : low) if (c >= 'A' && c <= 'Z') c += 32;
			char buf[32];
			std::snprintf(buf, sizeof buf, " %8lld", (long long)r.process->pid);
			keyed.emplace_back(low + buf, r);
		}
		std::stable_sort(keyed.begin(), keyed.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
		for (size_t i = 0; i < keyed.size(); i++) out[i] = keyed[i].second;
	}
	return out;
}
static int64_t floordiv(int64_t a, int64_t b) { int64_t q = a / b; return (a % b && ((a < 0) != (b < 0))) ? q - 1 : q; }
static std::string summary(const Snapshot &now) {
	int64_t running = 0, threads = 0;
	for (auto &p : now.processes) { if (p.state == "R") running++; threads += p.threads; }
	int64_t used = now.totalKb - now.freeKb;
	std::string s = std::to_string(now.processes.size()) + " processes, " + std::to_string(running) + " running, " + std::to_string(threads) + " threads, " +
					std::to_string(floordiv(used, 1024)) + " of " + std::to_string(floordiv(now.totalKb, 1024)) + " MB used";
	if (now.skipped > 0) s += ", " + std::to_string(now.skipped) + " unreadable";
	return s;
}
static Order orderOf(const std::string &text) {
	if (text == "cpu") return Order::CPU;
	if (text == "memory") return Order::MEMORY;
	if (text == "name") return Order::NAME;
	if (text == "tree") return Order::TREE;
	throw ValueError{"unknown order '" + text + "'"};
}
static void show(const Snapshot &before, const Snapshot &now, double seconds, Order order) {
	std::string out = summary(now) + "\n" + HEADER + "\n";
	for (const Row &r : rows(before, now, seconds, order)) out += r.text(78) + "\n";
	std::fwrite(out.data(), 1, out.size(), stdout);
}

int main(int argc, char **argv) {
	std::vector<std::string> a(argv + 1, argv + argc);
	size_t n = a.size();
	try {
		if (n >= 2 && a[0] == "once") {
			Snapshot now(a[1]);
			show(now, now, 1.0, orderOf(n > 2 ? a[2] : "memory"));
		} else if (n >= 4 && a[0] == "between") {
			double seconds = toFloat(a[3]);
			if (seconds <= 0.0) throw ValueError{"SECONDS must be positive"};
			Snapshot before(a[1]);
			Snapshot now(a[2]);
			show(before, now, seconds, orderOf(n > 4 ? a[4] : "cpu"));
		} else {
			std::fprintf(stderr, "usage: topview once ROOT [ORDER] | between ROOT1 ROOT2 SECONDS [ORDER]\n");
			return 2;
		}
	} catch (IOError &e) { std::fprintf(stderr, "topview: %s\n", e.message.c_str()); return 1; }
	catch (ValueError &e) { std::fprintf(stderr, "topview: %s\n", e.message.c_str()); return 1; }
	return 0;
}
