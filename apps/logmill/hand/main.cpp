// Hand-written C++17 version of apps/logmill/src/*.ymm: same log-line grammar (the regex of entry.ymm is matched by a hand-written scanner
// that accepts exactly the same lines: PCRE2 in byte mode, \S \d \w ASCII), same Stats / Route, same report, JSON and made-up log
// (same Random.Generator as apps/bourse/hand), same three ways through the work:
//   alone  = one loop,   mapped = a pool of threads over chunks of 500 lines (Task.map),
//   piped  = a feeder thread, 4 workers and a bounded channel of 4 (as in mill.ymm), results added in file order.
// Differs: libz's crc32 is called directly (link with -lz; the program reaches it through `extern "z"`); a .gz file is read through the
// `gzip -dc` program exactly as the program does (so its messages are the same); chunks are index ranges over the line views, not
// copied lists; numbers beyond int64 in a log line or in the byte sums end in an uncaught TypeError (the VM's int() makes a bigint
// that the typed fields refuse), as does an hour above 23 (IndexError): "error: Class: message" on stderr, exit 1 (the VM prints its
// full diagnostic).
#include <zlib.h>

#include <unistd.h>
#include <sys/wait.h>
#include <poll.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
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
};

struct IOError { std::string message; };
struct ValueError { std::string message; };
struct Crash { std::string what; }; // an error the program does not catch

// ---------------------------------------------------------------- entry
struct Entry {
	std::string_view host;
	int hour;
	std::string_view verb, path;
	int status;
	int64_t size, millis;
};
static inline bool isSp(unsigned char c) { return c == ' ' || (c >= 9 && c <= 13); }
static inline bool isDig(unsigned char c) { return c >= '0' && c <= '9'; }
static inline bool isWord(unsigned char c) { return isDig(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

namespace {
struct Scan {
	const char *p, *end;
	bool lit(char c) { if (p < end && *p == c) { p++; return true; } return false; }
	bool lit(const char *s) { size_t n = std::strlen(s); if ((size_t)(end - p) >= n && !std::memcmp(p, s, n)) { p += n; return true; } return false; }
	bool nonSpace(std::string_view &out) { // \S+
		const char *b = p;
		while (p < end && !isSp(*p)) p++;
		out = std::string_view(b, p - b);
		return p > b;
	}
	size_t digits() { const char *b = p; while (p < end && isDig(*p)) p++; return p - b; }
	bool two(int &v) { if (end - p >= 2 && isDig(p[0]) && isDig(p[1])) { v = (p[0] - '0') * 10 + (p[1] - '0'); p += 2; return true; } return false; }
};
bool toInt64(std::string_view d, int64_t &out) {
	uint64_t v = 0;
	for (char c : d) { if (v > (UINT64_MAX - 9) / 10) return false; v = v * 10 + (c - '0'); }
	if (v > (uint64_t)INT64_MAX) return false;
	out = (int64_t)v;
	return true;
}
}

// None when the line is not a log line
static bool parse(std::string_view line, Entry &e) {
	Scan s{line.data(), line.data() + line.size()};
	std::string_view user, tmp;
	if (!s.nonSpace(e.host) || !s.lit(' ') || !s.nonSpace(tmp) || !s.lit(' ') || !s.nonSpace(user) || !s.lit(" [")) return false;
	if (!s.digits() || !s.lit('/')) return false;
	{ const char *b = s.p; while (s.p < s.end && isWord(*s.p)) s.p++; if (s.p == b) return false; }
	if (!s.lit('/') || !s.digits() || !s.lit(':')) return false;
	int minute, second;
	if (!s.two(e.hour) || !s.lit(':') || !s.two(minute) || !s.lit(':') || !s.two(second) || !s.lit(' ')) return false;
	if (!(s.lit('+') || s.lit('-'))) return false;
	for (int i = 0; i < 4; i++) if (s.p < s.end && isDig(*s.p)) s.p++; else return false;
	if (!s.lit("] \"")) return false;
	{ const char *b = s.p; while (s.p < s.end && *s.p >= 'A' && *s.p <= 'Z') s.p++; if (s.p == b) return false; e.verb = std::string_view(b, s.p - b); }
	if (!s.lit(' ') || !s.nonSpace(e.path) || !s.lit(" HTTP/")) return false;
	{ const char *b = s.p; while (s.p < s.end && (isDig(*s.p) || *s.p == '.')) s.p++; if (s.p == b) return false; }
	if (!s.lit("\" ")) return false;
	{
		if (s.end - s.p < 3 || !isDig(s.p[0]) || !isDig(s.p[1]) || !isDig(s.p[2])) return false;
		e.status = (s.p[0] - '0') * 100 + (s.p[1] - '0') * 10 + (s.p[2] - '0');
		s.p += 3;
	}
	if (!s.lit(' ')) return false;
	std::string_view sizeText, msText;
	if (s.p < s.end && *s.p == '-') { s.p++; e.size = 0; sizeText = {}; }
	else { const char *b = s.p; if (!s.digits()) return false; sizeText = std::string_view(b, s.p - b); }
	if (!s.lit(' ')) return false;
	{ const char *b = s.p; if (!s.digits()) return false; msText = std::string_view(b, s.p - b); }
	if (s.p != s.end) return false;
	if (!sizeText.empty() && !toInt64(sizeText, e.size)) throw Crash{"TypeError: Type mismatch for 'size': expected int(), got bigint()"};
	if (!toInt64(msText, e.millis)) throw Crash{"TypeError: Type mismatch for 'millis': expected int(), got bigint()"};
	return true;
}
// without the query, and with every number replaced: /shop/42?x=1 is /shop/:n
static std::string clean(std::string_view path) {
	size_t q = path.find('?');
	if (q != std::string_view::npos) path = path.substr(0, q);
	std::string out;
	out.reserve(path.size());
	for (size_t i = 0; i < path.size();) {
		if (path[i] == '/' && i + 1 < path.size() && isDig(path[i + 1])) {
			i++;
			while (i < path.size() && isDig(path[i])) i++;
			out += "/:n";
		} else out += path[i++];
	}
	return out;
}

// ---------------------------------------------------------------- stats
struct Route {
	int64_t hits = 0, errors = 0, bytes = 0;
	std::vector<int64_t> times;
	void count(const Entry &e) {
		hits++;
		if (__builtin_add_overflow(bytes, e.size, &bytes)) throw Crash{"TypeError: Cannot change type of locked field 'bytes': it holds int(), got bigint()"};
		if (e.status >= 500) errors++;
		times.push_back(e.millis);
	}
	void join(const Route &o) {
		hits += o.hits;
		errors += o.errors;
		if (__builtin_add_overflow(bytes, o.bytes, &bytes)) throw Crash{"TypeError: Cannot change type of locked field 'bytes': it holds int(), got bigint()"};
		times.insert(times.end(), o.times.begin(), o.times.end());
	}
	// the time that p percent of the requests stay under (nearest rank)
	int64_t percentile(int64_t p) const {
		if (times.empty()) return 0;
		std::vector<int64_t> sorted = times;
		std::sort(sorted.begin(), sorted.end());
		return sorted[std::max<int64_t>(0, ((int64_t)sorted.size() * p + 99) / 100 - 1)];
	}
};
struct Stats {
	int64_t lines = 0, bad = 0;
	std::string firstBad;
	std::unordered_map<std::string, Route> routes;
	std::map<int, int64_t> statuses;
	std::unordered_map<std::string, int64_t> hosts;
	int64_t hours[24] = {};

	void count(std::string_view line) {
		lines++;
		Entry e;
		if (parse(line, e)) {
			if (e.hour > 23) throw Crash{"IndexError: List index out of bounds"};
			std::string name = std::string(e.verb) + " " + clean(e.path);
			routes[name].count(e);
			statuses[e.status]++;
			hosts[std::string(e.host)]++;
			hours[e.hour]++;
		} else {
			bad++;
			if (firstBad.empty()) firstBad = std::string(line);
		}
	}
	void join(const Stats &o) {
		lines += o.lines;
		bad += o.bad;
		if (firstBad.empty()) firstBad = o.firstBad;
		for (auto &kv : o.routes) routes[kv.first].join(kv.second);
		for (auto &kv : o.statuses) statuses[kv.first] += kv.second;
		for (auto &kv : o.hosts) hosts[kv.first] += kv.second;
		for (int i = 0; i < 24; i++) hours[i] += o.hours[i];
	}
};
typedef std::vector<std::string_view> Lines;
static Stats countAll(const Lines &lines, size_t from, size_t to) {
	Stats out;
	for (size_t i = from; i < to; i++) if (!lines[i].empty()) out.count(lines[i]);
	return out;
}

// ---------------------------------------------------------------- mill
static std::vector<std::pair<size_t, size_t>> chunks(size_t n, size_t size) {
	std::vector<std::pair<size_t, size_t>> out;
	for (size_t start = 0; start < n; start += size) out.push_back({start, std::min(n, start + size)});
	return out;
}
static Stats alone(const Lines &lines) { return countAll(lines, 0, lines.size()); }

// run fn(i) for i in [0, n) on a pool of threads; the first Crash is rethrown after all are done
template <class F> static void parallelFor(size_t n, F fn) {
	std::atomic<size_t> next{0};
	std::exception_ptr failure;
	std::mutex fm;
	auto work = [&] {
		for (size_t i; (i = next++) < n;) {
			try { fn(i); } catch (...) { std::lock_guard<std::mutex> g(fm); if (!failure) failure = std::current_exception(); }
		}
	};
	size_t t = std::max<size_t>(1, std::min<size_t>(n, std::thread::hardware_concurrency()));
	std::vector<std::thread> pool;
	for (size_t i = 1; i < t; i++) pool.emplace_back(work);
	work();
	for (auto &th : pool) th.join();
	if (failure) std::rethrow_exception(failure);
}
static Stats mapped(const Lines &lines, size_t size) {
	auto parts = chunks(lines.size(), size);
	std::vector<Stats> results(parts.size());
	parallelFor(parts.size(), [&](size_t i) { results[i] = countAll(lines, parts[i].first, parts[i].second); });
	Stats total;
	for (auto &part : results) total.join(part);
	return total;
}

template <class T> class Channel {
	std::mutex m;
	std::condition_variable notFull, notEmpty;
	std::deque<T> q;
	size_t cap;
	bool closed = false;

public:
	explicit Channel(size_t c) : cap(c) {}
	void send(T v) {
		std::unique_lock<std::mutex> l(m);
		notFull.wait(l, [&] { return q.size() < cap; });
		q.push_back(std::move(v));
		notEmpty.notify_one();
	}
	bool recv(T &out) {
		std::unique_lock<std::mutex> l(m);
		notEmpty.wait(l, [&] { return !q.empty() || closed; });
		if (q.empty()) return false;
		out = std::move(q.front());
		q.pop_front();
		notFull.notify_one();
		return true;
	}
	void close() {
		std::lock_guard<std::mutex> l(m);
		closed = true;
		notEmpty.notify_all();
		notFull.notify_all();
	}
};
struct Part { size_t index; size_t from, to; };
struct Done { size_t index; Stats stats; };

static Stats piped(const Lines &lines, size_t size, int workers) {
	Channel<Part> work(4);
	Channel<Done> done(4);
	auto parts = chunks(lines.size(), size);
	std::exception_ptr failure;
	std::mutex fm;
	std::thread feeder([&] {
		for (size_t i = 0; i < parts.size(); i++) work.send({i, parts[i].first, parts[i].second});
		work.close();
	});
	std::vector<std::thread> crew;
	for (int w = 0; w < workers; w++)
		crew.emplace_back([&] {
			Part p;
			while (work.recv(p)) {
				try { done.send({p.index, countAll(lines, p.from, p.to)}); }
				catch (...) { std::lock_guard<std::mutex> g(fm); if (!failure) failure = std::current_exception(); done.send({p.index, Stats()}); }
			}
		});
	std::thread closer([&] { for (auto &t : crew) t.join(); done.close(); });
	// the parts arrive in any order; they are added in the order of the file, so the result does not depend on it
	std::map<size_t, Stats> waiting;
	size_t next = 0;
	Stats total;
	Done item;
	try {
		while (done.recv(item)) {
			waiting[item.index] = std::move(item.stats);
			for (auto it = waiting.find(next); it != waiting.end(); it = waiting.find(next)) { total.join(it->second); waiting.erase(it); next++; }
		}
	} catch (...) { closer.join(); feeder.join(); throw; }
	closer.join();
	feeder.join();
	if (failure) std::rethrow_exception(failure);
	return total;
}

// ---------------------------------------------------------------- source
static std::string trimmed(const std::string &s) {
	size_t b = 0, e = s.size();
	while (b < e && isSp(s[b])) b++;
	while (e > b && isSp(s[e - 1])) e--;
	return s.substr(b, e - b);
}
static std::string load(const std::string &path) {
	if (path.size() >= 3 && path.compare(path.size() - 3, 3, ".gz") == 0) { // Process.run(["gzip", "-dc", path])
		int outp[2], errp[2];
		if (pipe(outp) || pipe(errp)) throw IOError{"cannot start gzip"};
		pid_t pid = fork();
		if (pid == 0) {
			dup2(outp[1], 1); dup2(errp[1], 2);
			close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]);
			execlp("gzip", "gzip", "-dc", path.c_str(), (char *)nullptr);
			_exit(127);
		}
		close(outp[1]); close(errp[1]);
		std::string out, err;
		struct pollfd fds[2] = {{outp[0], POLLIN, 0}, {errp[0], POLLIN, 0}};
		int open = 2;
		char buf[65536];
		while (open) {
			poll(fds, 2, -1);
			for (int i = 0; i < 2; i++) {
				if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
				ssize_t n = read(fds[i].fd, buf, sizeof buf);
				if (n > 0) (i ? err : out).append(buf, n);
				else { close(fds[i].fd); fds[i].fd = -1; open--; }
			}
		}
		int status = 0;
		waitpid(pid, &status, 0);
		int code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
		if (code != 0) throw IOError{trimmed(err)};
		return out;
	}
	std::ifstream f(path, std::ios::binary);
	if (!f) throw IOError{"Cannot find or open file: " + path};
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static std::string checksum(const std::string &text) {
	char buf[16];
	std::snprintf(buf, sizeof buf, "%08lx", (unsigned long)crc32(0, (const Bytef *)text.data(), (uInt)text.size()));
	return buf;
}
static std::string make(int64_t count, int64_t seed) {
	Generator random(seed);
	static const char *paths[] = {"/", "/login", "/shop/{}", "/shop/{}/buy?ref=mail", "/api/users/{}", "/static/app.js", "/search?q=lamp"};
	std::string out;
	char buf[512];
	for (int64_t i = 0; i < count; i++) {
		if (random.below(200) == 0) { out += "-- worker " + std::to_string(i) + " restarted --\n"; continue; }
		std::string path = paths[random.below(7)];
		std::string num = std::to_string(random.below(5000));
		for (size_t at; (at = path.find("{}")) != std::string::npos;) path.replace(at, 2, num);
		int64_t roll = random.below(100);
		int status = roll < 88 ? 200 : roll < 92 ? 302 : roll < 97 ? 404 : 500;
		const char *verb = path.find("buy") != std::string::npos || path == "/login" ? "POST" : "GET";
		int64_t second = i * 86400 / count;
		int64_t a = random.below(4), b = random.below(250);
		int64_t size = random.below(40000);
		int64_t x = random.below(40);
		int64_t ms = 3 + x * random.below(30);
		std::snprintf(buf, sizeof buf, "10.0.%lld.%lld - - [26/Dec/2026:%02lld:%02lld:%02lld +0000] \"%s %s HTTP/1.1\" %d %lld %lld\n", (long long)a, (long long)b,
					  (long long)(second / 3600), (long long)(second / 60 % 60), (long long)(second % 60), verb, path.c_str(), status, (long long)size, (long long)ms);
		out += buf;
	}
	if (out.empty()) return "\n";
	return out;
}

// ---------------------------------------------------------------- main
static std::string pad(const std::string &s, size_t w, bool left) {
	if (s.size() >= w) return s;
	return left ? std::string(w - s.size(), ' ') + s : s + std::string(w - s.size(), ' ');
}
static std::string num(int64_t v, size_t w) { return pad(std::to_string(v), w, true); }
static std::string kb(int64_t bytes) {
	char buf[64];
	if (bytes < 10000000) std::snprintf(buf, sizeof buf, "%.1f KB", bytes / 1024.0);
	else std::snprintf(buf, sizeof buf, "%.1f MB", bytes / 1048576.0);
	return buf;
}
static std::vector<std::string> report(const Stats &s) {
	std::vector<std::string> out;
	out.push_back(std::to_string(s.lines) + " lines, " + std::to_string(s.bad) + " not understood" + (s.bad > 0 ? " (first: " + s.firstBad + ")" : "") + ", " + std::to_string(s.hosts.size()) + " hosts");
	std::string st = "status ";
	bool first = true;
	for (auto &kv : s.statuses) { if (!first) st += ", "; first = false; st += std::to_string(kv.first) + ": " + std::to_string(kv.second); }
	out.push_back(st);
	std::vector<std::string> top;
	for (auto &kv : s.routes) top.push_back(kv.first);
	std::sort(top.begin(), top.end(), [&](const std::string &a, const std::string &b) {
		int64_t ha = s.routes.at(a).hits, hb = s.routes.at(b).hits;
		return ha != hb ? ha > hb : a < b;
	});
	out.push_back(pad("route", 24, false) + pad("hits", 8, true) + pad("5xx", 6, true) + pad("sent", 12, true) + pad("p50", 6, true) + pad("p99", 6, true));
	for (size_t i = 0; i < top.size() && i < 8; i++) {
		const Route &r = s.routes.at(top[i]);
		out.push_back(pad(top[i], 24, false) + num(r.hits, 8) + num(r.errors, 6) + pad(kb(r.bytes), 12, true) + num(r.percentile(50), 6) + num(r.percentile(99), 6));
	}
	int64_t most = std::max<int64_t>(1, *std::max_element(s.hours, s.hours + 24));
	for (int h = 0; h < 24; h++) {
		int64_t n = s.hours[h];
		if (n > 0) { char hb[8]; std::snprintf(hb, sizeof hb, "%02d", h); out.push_back(std::string(hb) + " " + std::string(n * 40 / most, '#') + " " + std::to_string(n)); }
	}
	return out;
}
static std::string jstr(const std::string &s) {
	std::string r = "\"";
	for (unsigned char c : s) {
		if (c == '"') r += "\\\"";
		else if (c == '\\') r += "\\\\";
		else if (c == '\n') r += "\\n";
		else if (c == '\r') r += "\\r";
		else if (c == '\t') r += "\\t";
		else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); r += b; }
		else r += (char)c;
	}
	return r + "\"";
}
static std::string asJson(const Stats &s) {
	std::vector<std::string> names;
	for (auto &kv : s.routes) names.push_back(kv.first);
	std::sort(names.begin(), names.end());
	std::string out = "{\n  \"lines\": " + std::to_string(s.lines) + ",\n  \"bad\": " + std::to_string(s.bad) + ",\n  \"routes\": [";
	if (names.empty()) out += "]";
	for (size_t i = 0; i < names.size(); i++) {
		const Route &r = s.routes.at(names[i]);
		out += std::string(i ? ",\n" : "\n") + "    {\n      \"route\": " + jstr(names[i]) + ",\n      \"hits\": " + std::to_string(r.hits) + ",\n      \"errors\": " + std::to_string(r.errors) +
			   ",\n      \"bytes\": " + std::to_string(r.bytes) + ",\n      \"p50\": " + std::to_string(r.percentile(50)) + ",\n      \"p99\": " + std::to_string(r.percentile(99)) + "\n    }";
	}
	if (!names.empty()) out += "\n  ]";
	return out + "\n}";
}
static Stats way(const std::string &name, const Lines &lines) {
	if (name == "alone") return alone(lines);
	if (name == "mapped") return mapped(lines, 500);
	if (name == "piped") return piped(lines, 500, 4);
	throw ValueError{"unknown way '" + name + "': alone, mapped or piped"};
}
static Lines split(const std::string &text) {
	Lines out;
	size_t from = 0;
	for (;;) {
		size_t at = text.find('\n', from);
		if (at == std::string::npos) { out.emplace_back(text.data() + from, text.size() - from); return out; }
		out.emplace_back(text.data() + from, at - from);
		from = at + 1;
	}
}
static int64_t toInt(const std::string &text) {
	size_t a = 0, b = text.size();
	while (a < b && isSp(text[a])) a++;
	while (b > a && isSp(text[b - 1])) b--;
	size_t i = a;
	if (i < b && (text[i] == '+' || text[i] == '-')) i++;
	bool ok = i < b;
	for (size_t k = i; k < b; k++) if (!isDig(text[k])) ok = false;
	errno = 0;
	long long v = ok ? std::strtoll(text.c_str() + a, nullptr, 10) : 0;
	if (!ok || errno) throw ValueError{"Invalid literal for int(): '" + text + "'"};
	return v;
}
static std::string join(const std::vector<std::string> &v) {
	std::string s;
	for (size_t i = 0; i < v.size(); i++) { if (i) s += '\n'; s += v[i]; }
	return s;
}

int main(int argc, char **argv) {
	std::vector<std::string> a(argv + 1, argv + argc);
	size_t n = a.size();
	std::string out;
	try {
		if (n >= 2 && a[0] == "report") {
			std::string text = load(a[1]);
			Lines lines = split(text);
			Stats s = way(n > 2 ? a[2] : "mapped", lines);
			if (n > 3 && a[3] == "json") out = asJson(s) + "\n";
			else {
				out = "checksum " + checksum(text) + "\n";
				for (auto &l : report(s)) out += l + "\n";
			}
		} else if (n == 3 && a[0] == "make") {
			int64_t count = toInt(a[1]);
			out = make(count, toInt(a[2]));
		} else if (n == 3 && a[0] == "race") {
			int64_t count = toInt(a[1]);
			std::string text = make(count, toInt(a[2]));
			Lines lines = split(text);
			std::string x = join(report(alone(lines))), y = join(report(mapped(lines, 500))), z = join(report(piped(lines, 500, 4)));
			out = x + "\n" + (x == y && y == z ? "all three agree" : "THEY DIFFER") + "\n";
		} else {
			std::fprintf(stderr, "usage: logmill report FILE [alone|mapped|piped] [json] | make COUNT SEED | race COUNT SEED\n");
			return 2;
		}
	} catch (IOError &e) { std::fprintf(stderr, "logmill: %s\n", e.message.c_str()); return 1; }
	catch (ValueError &e) { std::fprintf(stderr, "logmill: %s\n", e.message.c_str()); return 1; }
	catch (Crash &e) { std::fprintf(stderr, "error: %s\n", e.what.c_str()); return 1; }
	std::fwrite(out.data(), 1, out.size(), stdout);
	return 0;
}
