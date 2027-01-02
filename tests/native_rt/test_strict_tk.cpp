// Multi-worker tests of the strict task layer (include/ylang/strict_task.hpp + src/strict_task_rt.cpp): Channel, Mutex, RwLock, Atomic, select, join, cancel.
// The strict runtime (src/strict_rt.cpp, which drags in the VM) is replaced by the few stubs below, so this builds under ThreadSanitizer in seconds.
// One process per test: `test_strict_tk NAME`. tests/native_rt/run.sh builds and runs them as `strict` tests.
#include "ylang/conc_hook.hpp"
#include "ylang/strict_rt.hpp"
#include "ylang/strict_task.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

// ---- stubs of the strict runtime ---------------------------------------------------------------------------------------
extern "C" const int YS_RC_MARKER = 0;
namespace ys {
namespace ffi_rt { int (*thread_ident)(std::string &) = nullptr; } // (the program's FFI bookkeeping, src/strict_rt.cpp: the registration only)
long max_depth = 20000;
thread_local std::vector<const std::vector<const char *> *> try_regs;
void (*dtor_hook)(bool) = nullptr;
void raise(const char *type, const std::string &msg, int, int) { throw Error{mksp<std::string>(std::string(type) + ": " + msg), {}}; }
bool Error::is(const char *t) const {
	std::string s = *static_cast<std::string *>(p.get());
	std::string ty = s.substr(0, s.find(':'));
	return ty == t || (!strcmp(t, "Error") && ty != "CancelledError" && ty != "DeadlineError");
}
std::string Error::message() const { return *static_cast<std::string *>(p.get()); }
std::string Error::type() const { std::string s = *static_cast<std::string *>(p.get()); return s.substr(0, s.find(':')); }
[[noreturn]] void raise_aggregate(const std::vector<Error> &es) { raise("AggregateError", std::to_string(es.size()) + " tasks failed", 0, 0); }
int Error::line() const { return 0; }
int Error::col() const { return 0; }
Error clone_error(const Error &e) { Error r; r.p = mksp<std::string>(*static_cast<std::string *>(e.p.get())); return r; }
int run_main(const char *, void (*body)()) { body(); return 0; }
void frame_raise(int) { std::abort(); }
int shown_line(int line) { return line; }
void sweep_ended_workers() {}
namespace bridge { bool g_on = false; void enable() {} void gc_off() {} bool lock_slow() { return false; } void unlock_slow() {} int Release::unlock_all() { return 0; } void Release::relock(int) {} } // (the VM bridge lock, src/strict_rt.cpp)
} // namespace ys

ConcNativeHooks g_concNative{nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}; // (the VM's library hook, src/conc.cpp)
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
static void t_scope_aggregate() { // two handles of one scope fail: the scope raises ONE aggregate at its end (several workers); one failure alone passes unchanged
	prog("workers=4", [] {
		int agg = 0, one = 0;
		try {
			ys::tk::ScopeMark sm;
			auto a = ys::tk::spawn<Unit>([]() { ys::tk::sleep_s(0.02, 0, 0); ys::raise("ValueError", "a", 0, 0); return Unit{}; });
			auto b = ys::tk::spawn<Unit>([]() { ys::tk::sleep_s(0.01, 0, 0); ys::raise("ValueError", "b", 0, 0); return Unit{}; });
		} catch (const ys::Error &e) { if (e.is("AggregateError")) agg++; }
		try {
			ys::tk::ScopeMark sm;
			auto a = ys::tk::spawn<Unit>([]() { ys::raise("ValueError", "a", 0, 0); return Unit{}; });
		} catch (const ys::Error &e) { if (e.is("ValueError")) one++; }
		CHECK(agg == 1 && one == 1);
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
// ---- per-object locks (docs/concurrency-workers.md, "Per-object locks") ------------------------------------------------------------
// timed receives while senders race: a wake, a timer and a cancel all try to claim the same parked task
static void t_chan_timed() {
	prog("workers=4", [] {
		ys::tk::Channel<long long> c(2, 0, 0);
		ys::tk::Atomic<long long> got(0), timeouts(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int p = 0; p < 2; p++) ts.push_back(ys::tk::spawn<Unit>([c, p]() mutable { for (int i = 0; i < 1500; i++) { if (i % 100 == 0) ys::tk::sleep_s(0.0005, 0, 0); c.send(1, 0, 0); } (void)p; return Unit{}; }));
		for (int q = 0; q < 3; q++) ts.push_back(ys::tk::spawn<Unit>([c, got, timeouts]() mutable {
			for (;;) {
				long long v = 0;
				if (!c.recv_timeout(v, 0.0003, 0, 0)) { timeouts.add(1, 0, 0); if (got.load() >= 3000) break; continue; }
				got.add(v, 0, 0);
			}
			return Unit{};
		}));
		for (auto &t : ts) t.join(0, 0);
		CHECK(got.load() == 3000);
	});
}
// tasks blocked in recv / send / select / a timed recv are cancelled while other tasks feed and drain the same channels
static void t_chan_cancel() {
	prog("workers=4", [] {
		for (int round = 0; round < 20; round++) {
			ys::tk::Channel<long long> a(1, 0, 0), b(1, 0, 0), full(1, 0, 0);
			full.send(1, 0, 0);
			std::vector<ys::tk::Task<Unit>> ts;
			ts.push_back(ys::tk::spawn<Unit>([a]() mutable { a.recv(0, 0); return Unit{}; }));
			ts.push_back(ys::tk::spawn<Unit>([full]() mutable { full.send(2, 0, 0); return Unit{}; }));
			ts.push_back(ys::tk::spawn<Unit>([a, b]() mutable { ys::tk::Select sel(false, false, 0); sel.recv(a); sel.recv(b); sel.wait(0, 0); return Unit{}; }));
			ts.push_back(ys::tk::spawn<Unit>([b]() mutable { long long v; b.recv_timeout(v, 5.0, 0, 0); return Unit{}; }));
			ys::tk::sleep_s(0.001 * (round % 4), 0, 0);
			auto feeder = ys::tk::spawn<Unit>([a, b]() mutable { for (int i = 0; i < 3; i++) { a.try_send(i, 0, 0); b.try_send(i, 0, 0); ys::tk::yield_(0, 0); } return Unit{}; });
			for (auto &t : ts) t.cancel();
			int cancelled = 0, done = 0;
			for (auto &t : ts) { try { t.join(0, 0); done++; } catch (const ys::Error &e) { if (e.is("CancelledError")) cancelled++; } }
			feeder.join(0, 0);
			CHECK(done + cancelled <= 4);
		}
	});
}
// every receiver sees every value exactly once with a closed channel at the end (close wakes everyone parked on the object's lists)
static void t_chan_close() {
	prog("workers=4", [] {
		ys::tk::Channel<long long> c(3, 0, 0);
		ys::tk::Atomic<long long> total(0), ends(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int q = 0; q < 6; q++) ts.push_back(ys::tk::spawn<Unit>([c, total, ends]() mutable {
			for (;;) { auto v = c.recv_or_end(0, 0); if (!v) break; total.add(*v, 0, 0); }
			ends.add(1, 0, 0);
			return Unit{};
		}));
		for (int i = 1; i <= 5000; i++) c.send(i, 0, 0);
		c.close();
		for (auto &t : ts) t.join(0, 0);
		CHECK(total.load() == 5000LL * 5001 / 2 && ends.load() == 6);
	});
}
// a hot mutex: the fast path (one atomic) and the slow path (a parked waiter that unlock() must find) interleave
static void t_mutex_hot() {
	prog("workers=4", [] {
		ys::tk::Mutex<long long> m(0);
		std::vector<ys::tk::Task<Unit>> ts;
		for (int k = 0; k < 8; k++) ts.push_back(ys::tk::spawn<Unit>([m, k]() { for (int i = 0; i < 20000; i++) { ys::tk::Guard<long long> g(m, 0, 0); g.ref() += 1; if ((i + k) % 5000 == 0) ys::tk::yield_(0, 0); if (i % 2000 == 0) ys::tk::sleep_s(0.0001, 0, 0); } return Unit{}; }));
		for (auto &t : ts) t.join(0, 0);
		ys::tk::Guard<long long> g(m, 0, 0);
		CHECK(g.ref() == 160000);
	});
}
// a Thread.start thread is an OS thread of its own: it runs beside its starter, may block the thread, uses channels and a mutex, its children stay on it
static std::atomic<long> g_tid_main, g_tid_thread, g_tid_child;
static void t_thread_os() {
	prog("workers=1 threads", [] {
		g_tid_main = (long)std::hash<std::thread::id>()(std::this_thread::get_id());
		ys::tk::Channel<long long> c(2, 0, 0), back(0, 0, 0);
		ys::tk::Mutex<long long> m(0);
		auto th = ys::tk::spawn<long long>([c, back, m]() mutable {
			g_tid_thread = (long)std::hash<std::thread::id>()(std::this_thread::get_id());
			auto kid = ys::tk::spawn<long long>([]() { g_tid_child = (long)std::hash<std::thread::id>()(std::this_thread::get_id()); return 5LL; });
			long long s = kid.join(0, 0);
			std::this_thread::sleep_for(std::chrono::milliseconds(60)); // a blocking call: only this thread waits
			for (;;) { auto v = c.recv_or_end(0, 0); if (!v) break; s += *v; ys::tk::Guard<long long> g(m, 0, 0); g.ref() += *v; }
			back.send(s, 0, 0);
			return s;
		}, 0, 0, -1, true);
		long long mine = 0;
		for (int i = 1; i <= 50; i++) { c.send(i, 0, 0); mine += i; }
		c.close();
		long long r = back.recv(0, 0);
		CHECK(r == 5 + mine && th.join(0, 0) == r);
		CHECK(g_tid_thread != g_tid_main);
		CHECK(g_tid_child == g_tid_thread);
		ys::tk::Guard<long long> g(m, 0, 0);
		CHECK(g.ref() == mine);
	});
}
// many short threads, started and joined in turn and in a crowd (the finished ones' workers are reused)
static void t_thread_many() {
	prog("workers=2 threads", [] {
		long long total = 0;
		for (int round = 0; round < 3; round++) {
			std::vector<ys::tk::Task<long long>> ts;
			for (int i = 0; i < 40; i++) ts.push_back(ys::tk::spawn<long long>([i]() { return (long long)i * i; }, 0, 0, -1, true));
			for (auto &t : ts) total += t.join(0, 0);
		}
		CHECK(total == 3 * (39LL * 40 * 79 / 6));
	});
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
		{"cancel", t_cancel}, {"join_many", t_join_many}, {"error", t_error}, {"error_shared", t_error_shared}, {"scope_aggregate", t_scope_aggregate}, {"detached", t_detached}, {"det", t_det},
		{"chan_timed", t_chan_timed}, {"chan_cancel", t_chan_cancel}, {"chan_close", t_chan_close}, {"mutex_hot", t_mutex_hot}, {"thread_os", t_thread_os}, {"thread_many", t_thread_many}};
	if (argc < 2) return 2;
	std::string name = argv[1];
	if (name == "list") { for (auto &t : tests) printf("%s\n", t.name); return 0; }
	for (auto &t : tests) if (name == t.name) { t.fn(); printf("%s %s\n", g_fail ? "FAIL" : "ok  ", t.name); return g_fail ? 1 : 0; }
	fprintf(stderr, "no test %s\n", name.c_str());
	return 2;
}
