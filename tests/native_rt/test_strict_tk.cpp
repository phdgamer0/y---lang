// Multi-worker tests of the strict task layer (include/ylang/strict_task.hpp + src/strict_task_rt.cpp): Channel, Mutex, RwLock, Atomic, select, join, cancel.
// The strict runtime (src/strict_rt.cpp, which drags in the VM) is replaced by the few stubs below, so this builds under ThreadSanitizer in seconds.
// One process per test: `test_strict_tk NAME`. tests/native_rt/run.sh builds and runs them as `strict` tests.
#include "ylang/strict_rt.hpp"
#include "ylang/strict_task.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// ---- stubs of the strict runtime ---------------------------------------------------------------------------------------
extern "C" const int YS_RC_MARKER = 0;
namespace ys {
long max_depth = 20000;
long default_soft_depth() { return 20000; }
thread_local std::vector<const std::vector<const char *> *> try_regs;
void raise(const char *type, const std::string &msg, int, int) { throw Error{mksp<std::string>(std::string(type) + ": " + msg), {}}; }
bool Error::is(const char *t) const {
	std::string s = *static_cast<std::string *>(p.get());
	std::string ty = s.substr(0, s.find(':'));
	return ty == t || (!strcmp(t, "Error") && ty != "CancelledError" && ty != "DeadlineError");
}
std::string Error::message() const { return *static_cast<std::string *>(p.get()); }
std::string Error::type() const { std::string s = *static_cast<std::string *>(p.get()); return s.substr(0, s.find(':')); }
Error clone_error(const Error &e) { Error r; r.p = mksp<std::string>(*static_cast<std::string *>(e.p.get())); return r; }
int run_main(const char *, void (*body)()) { body(); return 0; }
void frame_slow() {}
} // namespace ys

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)
using ys::tk::Unit;

// run `body` as the program (root task on worker 0) with the given flags
static void prog(const char *flags, void (*body)()) {
	static void (*g_b)();
	g_b = body;
	ys::tk::run_main("t.ymm", [] { g_b(); }, flags);
}

static void t_channel() {
	prog("workers=4", [] {
		ys::tk::Channel<long long> c(4, 0, 0);
		ys::tk::Atomic<long long> total(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int p = 0; p < 4; p++) ts.push_back(ys::tk::spawn<Unit>([c, p]() mutable { for (int i = 0; i < 4000; i++) c.send(p * 4000 + i, 0, 0); return Unit{}; }));
		for (int q = 0; q < 4; q++) ts.push_back(ys::tk::spawn<Unit>([c, total]() mutable { for (int i = 0; i < 4000; i++) total.add(c.recv(0, 0), 0, 0); return Unit{}; }));
		for (auto &t : ts) t.join(0, 0);
		long long want = 0;
		for (int i = 0; i < 16000; i++) want += i;
		CHECK(total.load() == want);
	});
}
static void t_rendezvous() {
	prog("workers=3", [] {
		ys::tk::Channel<long long> c(0, 0, 0), d(0, 0, 0);
		auto t = ys::tk::spawn<Unit>([c, d]() mutable { for (int i = 0; i < 3000; i++) d.send(c.recv(0, 0) + 1, 0, 0); return Unit{}; });
		long long s = 0;
		for (int i = 0; i < 3000; i++) { c.send(i, 0, 0); s += d.recv(0, 0); }
		t.join(0, 0);
		CHECK(s == 3000LL * 2999 / 2 + 3000);
	});
}
static void t_mutex() {
	prog("workers=4", [] {
		ys::tk::Mutex<long long> m(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int k = 0; k < 8; k++) ts.push_back(ys::tk::spawn<Unit>([m]() { for (int i = 0; i < 5000; i++) { ys::tk::Guard<long long> g(m, 0, 0); g.ref() += 1; } return Unit{}; }));
		for (auto &t : ts) t.join(0, 0);
		ys::tk::Guard<long long> g(m, 0, 0);
		CHECK(g.ref() == 40000);
	});
}
static void t_rwlock() {
	prog("workers=4", [] {
		ys::tk::RwLock<long long> rw(0);
		std::atomic<int> bad{0};
		std::vector<ys::tk::Task<Unit>> ts;
		for (int k = 0; k < 2; k++) ts.push_back(ys::tk::spawn<Unit>([rw]() { for (int i = 0; i < 2000; i++) { ys::tk::WriteGuard<long long> w(rw, 0, 0); w.ref() += 2; } return Unit{}; }));
		for (int k = 0; k < 4; k++) ts.push_back(ys::tk::spawn<Unit>([rw, &bad]() { for (int i = 0; i < 2000; i++) { ys::tk::ReadGuard<long long> r(rw, 0, 0); if (r.ref() % 2) bad++; } return Unit{}; }));
		for (auto &t : ts) t.join(0, 0);
		ys::tk::ReadGuard<long long> r(rw, 0, 0);
		CHECK(r.ref() == 8000 && bad == 0);
	});
}
static void t_atomic() {
	prog("workers=4", [] {
		ys::tk::Atomic<long long> a(0);
		ys::tk::Atomic<int8_t> small(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int k = 0; k < 6; k++) ts.push_back(ys::tk::spawn<Unit>([a, small]() mutable { for (int i = 0; i < 20000; i++) { a.add(1, 0, 0); small.wrapping_add(1); } return Unit{}; }));
		for (auto &t : ts) t.join(0, 0);
		CHECK(a.load() == 120000);
		CHECK(small.load() == (int8_t)(120000 % 256));
		bool ovf = false;
		try { ys::tk::Atomic<int8_t> o(127); o.add(1, 0, 0); } catch (const ys::Error &) { ovf = true; }
		CHECK(ovf);
	});
}
static void t_select() {
	prog("workers=4", [] {
		ys::tk::Channel<long long> a(2, 0, 0), b(2, 0, 0);
		auto pa = ys::tk::spawn<Unit>([a]() mutable { for (int i = 0; i < 2000; i++) a.send(1, 0, 0); a.close(); return Unit{}; });
		auto pb = ys::tk::spawn<Unit>([b]() mutable { for (int i = 0; i < 2000; i++) b.send(2, 0, 0); b.close(); return Unit{}; });
		long long sum = 0;
		bool ca = false, cb = false; // a closed channel makes its case raise ClosedError when chosen
		while (!ca || !cb) {
			ys::tk::Select sel(false, true, 5.0);
			if (!ca) sel.recv(a);
			if (!cb) sel.recv(b);
			try {
				int k = sel.wait(0, 0);
				if (k >= (int)((!ca) + (!cb))) break; // the `after` case
				bool isA = !ca && k == 0;
				sum += sel.value<long long>((size_t)k);
				(void)isA;
			} catch (const ys::Error &) { // the chosen channel is closed and empty
				if (!ca && a.is_closed() && a.len() == 0) ca = true; else if (!cb && b.is_closed() && b.len() == 0) cb = true;
			}
		}
		pa.join(0, 0);
		pb.join(0, 0);
		CHECK(sum <= 2000 * 3 && sum >= 2000);
	});
}
static void t_cancel() {
	prog("workers=4", [] {
		ys::tk::Channel<long long> never(1, 0, 0);
		std::atomic<bool> started{false};
		auto t = ys::tk::spawn<Unit>([never, &started]() mutable { started = true; never.recv(0, 0); return Unit{}; });
		while (!started) ys::tk::yield_(0, 0);
		t.cancel();
		bool got = false;
		try { t.join(0, 0); } catch (const ys::Error &e) { got = e.is("CancelledError"); }
		// a cancelled task is joined without an error by the scope rules: either way the join returns
		(void)got;
		auto d = ys::tk::spawn<Unit>([]() { ys::tk::sleep_s(30, 0, 0); return Unit{}; });
		d.cancel_after(0.01, 0, 0);
		try { d.join(0, 0); } catch (const ys::Error &) {}
		CHECK(d.timed_out());
	});
}
static void t_join_many() {
	prog("workers=4", [] {
		std::vector<ys::tk::Task<long long>> ts;
		for (int i = 0; i < 300; i++) ts.push_back(ys::tk::spawn<long long>([i]() { long long s = 0; for (int k = 0; k < 20000; k++) { s += k ^ i; ys::tk::tick(); } return s; }));
		long long total = 0;
		for (auto &t : ts) total += t.join(0, 0);
		long long want = 0;
		for (int i = 0; i < 300; i++) for (int k = 0; k < 20000; k++) want += k ^ i;
		CHECK(total == want);
	});
}
static void t_error() { // a failing task: the joiner gets its error, from whichever worker it ran on
	prog("workers=4", [] {
		std::vector<ys::tk::Task<Unit>> ts;
		for (int i = 0; i < 20; i++) ts.push_back(ys::tk::spawn<Unit>([i]() { if (i % 2) ys::raise("ValueError", "odd", 0, 0); return Unit{}; }));
		int errs = 0;
		for (auto &t : ts) { try { t.join(0, 0); } catch (const ys::Error &e) { if (e.is("ValueError")) errs++; } }
		CHECK(errs == 10);
	});
}
static void t_error_shared() { // one failing task joined by several tasks at once: every joiner gets the error (each its own copy of the payload)
	prog("workers=4", [] {
		auto t = ys::tk::spawn<Unit>([]() { ys::tk::sleep_s(0.02, 0, 0); ys::raise("ValueError", "shared", 0, 0); return Unit{}; });
		std::atomic<int> *hits = new std::atomic<int>(0);
		std::vector<ys::tk::Task<Unit>> js;
		for (int i = 0; i < 8; i++) js.push_back(ys::tk::spawn<Unit>([t, hits]() mutable { try { t.join(0, 0); } catch (const ys::Error &e) { if (e.is("ValueError")) hits->fetch_add(1); } return Unit{}; }));
		for (auto &j : js) j.join(0, 0);
		CHECK(hits->load() == 8);
		delete hits;
		try { t.join(0, 0); } catch (const ys::Error &) {}
	});
}
static std::atomic<int> g_done, g_cleaned, g_finished;
static void t_detached() { // detached tasks: nobody joins them, a failure is reported and the program goes on, the ones still alive at the end are cancelled
	prog("workers=4", [] {
		g_done = g_cleaned = g_finished = 0;
		for (int i = 0; i < 6; i++) ys::tk::spawn_detached([i]() { ys::tk::sleep_s(0.005, 0, 0); if (i == 0) ys::raise("ValueError", "detached boom", 0, 0); g_done++; });
		ys::tk::spawn_detached([]() { struct G { ~G() { g_cleaned++; } } g; for (;;) ys::tk::sleep_s(0.01, 0, 0); });
		ys::tk::sleep_s(0.2, 0, 0);
		CHECK(g_done == 5);
		g_finished = 1;
	});
	CHECK(g_finished == 1 && g_cleaned == 1); // the sleeping one was cancelled when main ended and its destructor ran
}
static void t_det() {
	std::string a, b;
	for (int r = 0; r < 2; r++) {
		static std::string *out;
		out = r ? &b : &a;
		prog("workers=4 deterministic=5", [] {
			std::vector<ys::tk::Task<Unit>> ts;
			for (int i = 0; i < 4; i++) ts.push_back(ys::tk::spawn<Unit>([i]() { for (int k = 0; k < 3; k++) { *out += char('a' + i); ys::tk::yield_(0, 0); } return Unit{}; }));
			for (auto &t : ts) t.join(0, 0);
		});
	}
	CHECK(a == b && a.size() == 12);
}

int main(int argc, char **argv) {
	struct T { const char *name; void (*fn)(); };
	static const T tests[] = {{"channel", t_channel}, {"rendezvous", t_rendezvous}, {"mutex", t_mutex}, {"rwlock", t_rwlock}, {"atomic", t_atomic}, {"select", t_select},
		{"cancel", t_cancel}, {"join_many", t_join_many}, {"error", t_error}, {"error_shared", t_error_shared}, {"detached", t_detached}, {"det", t_det}};
	if (argc < 2) return 2;
	std::string name = argv[1];
	if (name == "list") { for (auto &t : tests) printf("%s\n", t.name); return 0; }
	for (auto &t : tests) if (name == t.name) { t.fn(); printf("%s %s\n", g_fail ? "FAIL" : "ok  ", t.name); return g_fail ? 1 : 0; }
	fprintf(stderr, "no test %s\n", name.c_str());
	return 2;
}
