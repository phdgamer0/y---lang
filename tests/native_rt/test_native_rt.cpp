// Unit tests and measurements for the native task runtime (include/ylang/task_rt.hpp).
// One process per test: `test_native_rt NAME`. tests/native_rt/run.sh builds and runs them all.
#include "task_rt.hpp"

#ifdef YS_CTX_FIBER // Windows fibers backend (MinGW): sockets instead of pipes and epoll
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <atomic>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static double secs() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static long rss_kb() {
	FILE *f = fopen("/proc/self/status", "r");
	char l[256];
	long v = -1;
	while (f && fgets(l, sizeof l, f)) if (!strncmp(l, "VmRSS:", 6)) v = atol(l + 6);
	if (f) fclose(f);
	return v;
}

// ---- tests ------------------------------------------------------------------------------------------------
static void t_basic() {
	int n = 0;
	ys::run([&] {
		auto h = ys::spawn([&] { n += 1; ys::yield(); n += 10; });
		ys::yield();
		h.join();
		n += 100;
	});
	CHECK(n == 111);
}

static void t_throughput() {
	const long total = 1000000, batch = 1024;
	long count = 0;
	double t0 = secs();
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (long done = 0; done < total; done += batch) {
			for (long i = 0; i < batch; i++) hs.push_back(ys::spawn([&count] { count++; }));
			for (auto &h : hs) h.join();
			hs.clear();
		}
	});
	double dt = secs() - t0;
	CHECK(count >= total);
	printf("  1M short tasks: %.2f M tasks/s (%.0f ns per spawn+run+join)\n", double(count) / dt / 1e6, dt / double(count) * 1e9);
	ys::Stats s = ys::stats();
	printf("  stacks mapped %llu (slots reused)\n", (unsigned long long)s.stacks_mapped);
	CHECK(s.stacks_mapped <= 2048);
}

static void t_switch_cost() {
	const long n = 2000000;
	double dt = 0;
	ys::run([&] {
		auto other = ys::spawn([&] { for (long i = 0; i < n; i++) ys::yield(); });
		double t0 = secs();
		for (long i = 0; i < n; i++) ys::yield();
		other.join();
		dt = secs() - t0;
	});
	// each yield is task -> scheduler -> task: two switches
	printf("  yield: %.1f ns per yield (two switches), %.1f ns per switch\n", dt / double(2 * n) * 1e9, dt / double(4 * n) * 1e9);
}

static void t_memory() {
	const int n = 100000;
	ys::WaitList wl;
	long before = rss_kb(), mid = 0;
	double t0 = 0, t1 = 0;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		hs.reserve(n);
		t0 = secs();
		for (int i = 0; i < n; i++) hs.push_back(ys::spawn([&] { ys::block_on(wl); }));
		ys::yield(); // let every task start and block
		t1 = secs();
		mid = rss_kb();
		CHECK(ys::stats().live == size_t(n) + 1);
		ys::wake_all(wl);
		for (auto &h : hs) h.join();
	});
	printf("  100k blocked tasks: %.0f bytes RSS per task, spawn+first run %.0f ns per task\n", double(mid - before) * 1024 / n, (t1 - t0) / n * 1e9);
}

static void t_pingpong() {
	const int n = 200000;
	ys::Channel<int> a(1), b(1);
	long long sum = 0;
	double dt = 0;
	ys::run([&] {
		auto h = ys::spawn([&] { for (int i = 0; i < n; i++) b.send(a.recv() + 1); });
		double t0 = secs();
		for (int i = 0; i < n; i++) {
			a.send(i);
			sum += b.recv();
		}
		h.join();
		dt = secs() - t0;
	});
	CHECK(sum == (long long)n * (n - 1) / 2 + n);
	printf("  ping-pong over channels: %.0f ns per round trip\n", dt / n * 1e9);
}

static void t_channel_close() {
	ys::Channel<int> c(2);
	std::vector<int> got;
	bool closed_seen = false, send_closed = false;
	ys::run([&] {
		auto prod = ys::spawn([&] { for (int i = 0; i < 5; i++) c.send(i); c.close(); });
		try {
			for (;;) got.push_back(c.recv());
		} catch (const ys::ClosedError &) { closed_seen = true; }
		prod.join();
		try { c.send(1); } catch (const ys::ClosedError &) { send_closed = true; }
	});
	CHECK((got == std::vector<int>{0, 1, 2, 3, 4}));
	CHECK(closed_seen && send_closed);
}

static void t_timers() {
	std::vector<int> order;
	double t0 = secs(), dt = 0;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int ms : {60, 20, 40, 10, 30}) hs.push_back(ys::spawn([&, ms] { ys::sleep_ns(ms * 1000000LL); order.push_back(ms); }));
		for (auto &h : hs) h.join();
		dt = secs() - t0;
	});
	CHECK((order == std::vector<int>{10, 20, 30, 40, 60}));
	CHECK(dt > 0.058 && dt < 0.2);
	printf("  5 timers up to 60 ms finished in %.1f ms, in order\n", dt * 1000);
	// a runnable task keeps running while the other sleeps
	long spins = 0;
	ys::run([&] {
		auto s = ys::spawn([&] { ys::sleep_ns(20000000); });
		while (!s.done()) { spins++; ys::yield(); }
		s.join();
	});
	CHECK(spins > 10);
}

static void t_virtual_clock() {
	ys::set_deterministic(7);
	double t0 = secs();
	std::vector<int> order;
	int64_t v = 0;
	ys::run([&] {
		auto a = ys::spawn([&] { ys::sleep_ns(5000000000LL); order.push_back(5); });
		auto b = ys::spawn([&] { ys::sleep_ns(2000000000LL); order.push_back(2); });
		a.join(); b.join();
		v = ys::now_ns();
	});
	CHECK(secs() - t0 < 1.0);
	CHECK((order == std::vector<int>{2, 5}));
	CHECK(v >= 5000000000LL);
	printf("  7 s of virtual sleeps took %.1f ms of real time\n", (secs() - t0) * 1000);
}

static std::string trace_for(uint64_t seed) {
	ys::set_deterministic(seed);
	std::string tr;
	ys::Channel<int> ch(1);
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int id = 0; id < 6; id++)
			hs.push_back(ys::spawn([&, id] {
				for (int i = 0; i < 5; i++) {
					tr += char('a' + id);
					ys::yield();
				}
				if (id % 2) ch.send(id); else { try { ch.recv(); } catch (...) {} }
				tr += char('A' + id);
			}));
		for (auto &h : hs) h.join();
	});
	return tr;
}
static void t_deterministic() {
	std::string a = trace_for(42), b = trace_for(42), c = trace_for(43), d = trace_for(1234);
	CHECK(a == b);
	CHECK(a != c || a != d);
	CHECK(a.size() == 36);
	printf("  seed 42: %s\n  seed 42: %s\n  seed 43: %s\n", a.c_str(), b.c_str(), c.c_str());
}

static void t_fifo_order() { // without a seed the order is plain FIFO
	std::string tr;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int id = 0; id < 3; id++) hs.push_back(ys::spawn([&, id] { for (int i = 0; i < 2; i++) { tr += char('a' + id); ys::yield(); } }));
		for (auto &h : hs) h.join();
	});
	CHECK(tr == "abcabc");
}

struct Boom : std::runtime_error { using std::runtime_error::runtime_error; };
static void t_exceptions() {
	bool got = false, other_ok = false;
	std::string msg;
	ys::run([&] {
		auto bad = ys::spawn([] { ys::yield(); throw Boom("boom in task"); });
		auto good = ys::spawn([&] { ys::yield(); other_ok = true; });
		try { bad.join(); } catch (const Boom &e) { got = true; msg = e.what(); }
		good.join();
	});
	CHECK(got && other_ok && msg == "boom in task");
	// the root's own exception comes out of run()
	bool root_thrown = false;
	try { ys::run([] { throw Boom("root"); }); } catch (const Boom &) { root_thrown = true; }
	CHECK(root_thrown);
	// a task yielding inside a catch block must not corrupt another task's exception state
	std::string r;
	ys::run([&] {
		auto a = ys::spawn([&] {
			try { throw Boom("A"); }
			catch (const Boom &) {
				ys::yield(); ys::yield();
				try { throw; } catch (const Boom &e) { r += e.what(); }
			}
		});
		auto b = ys::spawn([&] {
			ys::yield();
			try { throw Boom("B"); } catch (const Boom &e) { r += e.what(); ys::yield(); }
		});
		a.join(); b.join();
	});
	CHECK(r == "BA" || r == "AB");
	CHECK(r.size() == 2);
	// deep unwinding across many frames on a task stack
	struct R { static int f(int d) { if (d == 0) throw Boom("deep"); return f(d - 1) + 1; } };
	bool deep = false;
	ys::run([&] { try { R::f(100); } catch (const Boom &) { deep = true; } });
	CHECK(deep);
}

struct Dtor { int *c; ~Dtor() { ++*c; } };
static void t_deadlock() {
	int unwound = 0;
	ys::Channel<int> a(1), b(1);
	bool dead = false;
	std::string what;
	try {
		ys::run([&] {
			auto t1 = ys::spawn([&] { Dtor d{&unwound}; b.send(a.recv()); });
			auto t2 = ys::spawn([&] { Dtor d{&unwound}; a.send(b.recv()); });
			t1.join(); t2.join();
		});
	} catch (const ys::DeadlockError &e) { dead = true; what = e.what(); }
	CHECK(dead);
	CHECK(unwound == 2); // blocked tasks were unwound, destructors ran
	printf("  %s\n", what.c_str());
	// no deadlock while a timer is pending
	bool fine = true;
	try { ys::run([] { auto h = ys::spawn([] { ys::sleep_ns(5000000); }); h.join(); }); } catch (...) { fine = false; }
	CHECK(fine);
}

static void t_cancel() {
	int cleaned = 0;
	bool slept = false, recvd = false, spun = false;
	ys::Channel<int> never(1);
	ys::run([&] {
		auto s = ys::spawn([&] { Dtor d{&cleaned}; try { ys::sleep_ns(10000000000LL); } catch (const ys::Cancelled &) { slept = true; throw; } });
		auto r = ys::spawn([&] { Dtor d{&cleaned}; try { never.recv(); } catch (const ys::Cancelled &) { recvd = true; throw; } });
		auto b = ys::spawn([&] { Dtor d{&cleaned}; try { for (;;) ys::task_tick(); } catch (const ys::Cancelled &) { spun = true; throw; } });
		ys::yield(); ys::yield();
		double t0 = secs();
		s.cancel(); r.cancel(); b.cancel();
		for (ys::Handle *h : {&s, &r, &b}) {
			try { h->join(); CHECK(false); } catch (const ys::Cancelled &) {}
		}
		CHECK(secs() - t0 < 1.0);
	});
	CHECK(slept && recvd && spun && cleaned == 3);
}

static void t_tick() {
	ys::set_budget(1000);
	long a = 0, b = 0;
	bool stop = false;
	ys::run([&] {
		auto h = ys::spawn([&] { for (int i = 0; i < 50; i++) { b++; ys::yield(); } stop = true; });
		while (!stop) { a++; ys::task_tick(); } // never calls yield: only the tick lets `h` run
		h.join();
	});
	CHECK(b == 50 && a > 0);
	// one task alone: the tick must be cheap (no switch)
	ys::Stats s0 = ys::stats();
	double dt = 0;
	long n = 400000000;
	ys::run([&] { double t0 = secs(); volatile long x = 0; for (long i = 0; i < n; i++) { x = x + 1; ys::task_tick(); } dt = secs() - t0; });
	CHECK(ys::stats().switches - s0.switches == 1);
	printf("  task_tick in a loop with one task: %.2f ns per iteration (loop body is one add)\n", dt / double(n) * 1e9);
}

static void t_tls() {
	static ys::TaskLocal<int> v;
	static int dtors = 0;
	struct D { int x = 0; ~D() { ++dtors; } };
	static ys::TaskLocal<D> d;
	std::vector<int> seen;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int id = 1; id <= 3; id++) hs.push_back(ys::spawn([&, id] { *v = id * 10; d->x = id; ys::yield(); ys::yield(); seen.push_back(*v + d->x); }));
		for (auto &h : hs) h.join();
		*v = 5; // the root task has its own
		CHECK(*v == 5);
	});
	CHECK((seen == std::vector<int>{11, 22, 33}));
	CHECK(dtors == 3);
}

#ifdef YS_CTX_FIBER
static void t_fd() { // a connected loopback socket pair; the numbers 1 and 4 are the event bits of wait_fd (in, out)
	WSADATA d;
	WSAStartup(MAKEWORD(2, 2), &d);
	SOCKET ls = socket(AF_INET, SOCK_STREAM, 0), a = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in sa{};
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int len = sizeof sa;
	CHECK(bind(ls, (sockaddr *)&sa, sizeof sa) == 0 && listen(ls, 1) == 0 && getsockname(ls, (sockaddr *)&sa, &len) == 0 && connect(a, (sockaddr *)&sa, sizeof sa) == 0);
	SOCKET b = accept(ls, nullptr, nullptr);
	closesocket(ls);
	std::string got;
	ys::run([&] {
		auto r = ys::spawn([&] {
			ys::wait_fd((int)b, 1);
			char buf[16];
			int n = recv(b, buf, sizeof buf, 0);
			got.assign(buf, size_t(n));
		});
		ys::sleep_ns(10000000);
		CHECK(got.empty());
		CHECK(send(a, "hi", 2, 0) == 2);
		r.join();
	});
	CHECK(got == "hi");
	closesocket(a); closesocket(b);
}
#else
static void t_fd() {
	int p[2];
	CHECK(pipe2(p, O_NONBLOCK) == 0);
	std::string got;
	ys::run([&] {
		auto r = ys::spawn([&] {
			ys::wait_fd(p[0], EPOLLIN);
			char buf[16];
			ssize_t n = read(p[0], buf, sizeof buf);
			got.assign(buf, size_t(n));
		});
		ys::sleep_ns(10000000);
		CHECK(got.empty());
		CHECK(write(p[1], "hi", 2) == 2);
		r.join();
	});
	CHECK(got == "hi");
	close(p[0]); close(p[1]);
}
#endif

#ifndef YS_CTX_FIBER
static void t_fd_timeout() { // wait_fd_for (1.5): a descriptor wait with a deadline: ready first, time first, cancelled while it waits; the timer and the epoll entry are both cleaned up
	int p[2], q[2];
	CHECK(pipe2(p, O_NONBLOCK) == 0 && pipe2(q, O_NONBLOCK) == 0);
	uint32_t quick = 99, slow = 99, ready = 99;
	bool cancelled = false;
	double waited = 0;
	ys::run([&] {
		auto a = ys::spawn([&] { double t0 = secs(); slow = ys::wait_fd_for(p[0], EPOLLIN, 30000000); waited = secs() - t0; }); // nothing arrives: 0 after about 30 ms
		auto b = ys::spawn([&] { quick = ys::wait_fd_for(q[0], EPOLLIN, 2000000000LL); });                                  // data arrives long before the 2 s
		auto c = ys::spawn([&] { try { ys::wait_fd_for(p[0], EPOLLIN, 5000000000LL); } catch (const ys::Cancelled &) { cancelled = true; throw; } });
		ys::sleep_ns(5000000);
		CHECK(write(q[1], "x", 1) == 1);
		b.join();
		a.join();
		c.cancel();
		try { c.join(); CHECK(false); } catch (const ys::Cancelled &) {}
		CHECK(write(p[1], "y", 1) == 1);
		ready = ys::wait_fd_for(p[0], EPOLLIN, 1000000000LL); // already readable: returns at once with the event
		ys::sleep_ns(1000000); // the timers still work
	});
	CHECK(slow == 0 && waited >= 0.025 && waited < 1.0);
	CHECK(quick != 0 && quick != 99);
	CHECK(ready != 0 && ready != 99);
	CHECK(cancelled);
	close(p[0]); close(p[1]); close(q[0]); close(q[1]);
}
static void t_fd_shared() { // two tasks wait for the same descriptor: epoll keeps one entry per descriptor, both must wake; then a plain wait on it still works
	int p[2];
	CHECK(pipe2(p, O_NONBLOCK) == 0);
	int got = 0;
	ys::run([&] {
		auto rd = [&] { char c; for (;;) { ys::wait_fd_for(p[0], EPOLLIN, 2000000000LL); if (read(p[0], &c, 1) == 1) break; } got++; };
		auto a = ys::spawn(rd);
		auto b = ys::spawn(rd);
		auto c = ys::spawn([&] { ys::wait_fd(p[0], EPOLLIN); });
		ys::sleep_ns(5000000);
		c.cancel();
		try { c.join(); CHECK(false); } catch (const ys::Cancelled &) {}
		CHECK(write(p[1], "x", 1) == 1);
		ys::sleep_ns(5000000);
		CHECK(got == 1);
		CHECK(write(p[1], "y", 1) == 1);
		a.join();
		b.join();
		CHECK(write(p[1], "z", 1) == 1);
		CHECK(ys::wait_fd_for(p[0], EPOLLIN, 1000000000LL) != 0);
	});
	CHECK(got == 2);
	close(p[0]); close(p[1]);
}
static void t_fd_closed() { // a task closes the descriptor another one waits on: the waiter wakes (epoll itself says nothing); a second waiter of the same descriptor too
	int p[2];
	CHECK(pipe2(p, O_NONBLOCK) == 0);
	int woke = 0;
	ys::run([&] {
		auto a = ys::spawn([&] { CHECK(ys::wait_fd(p[0], EPOLLIN) != 0); woke++; });
		auto b = ys::spawn([&] { CHECK(ys::wait_fd_for(p[0], EPOLLIN, 5000000000LL) != 0); woke++; });
		ys::sleep_ns(5000000);
		CHECK(woke == 0);
		const double t0 = secs();
		close(p[0]);
		a.join();
		b.join();
		CHECK(secs() - t0 < 2);
	});
	CHECK(woke == 2);
	close(p[1]);
}
#else
static void t_fd_timeout() {}
static void t_fd_shared() {}
static void t_fd_closed() {}
#endif

static int depth(int n) { volatile char pad[256]; pad[0] = char(n); return n == 0 ? pad[0] : depth(n - 1) + pad[0] + 1; }
static void t_recursion_ok() {
	int r = 0;
	ys::run([&] { auto h = ys::spawn([&] { r = depth(100); }); h.join(); });
	CHECK(r > 0);
}

static int forever(int n) { volatile char pad[512]; pad[0] = char(n); return forever(n + 1) + pad[0]; }
static void t_guard_child() {
	ys::run([&] { auto h = ys::spawn([] { forever(0); }); h.join(); });
	puts("NOT REACHED");
}
static void t_guard(const char *self) {
	std::string cmd = std::string(self) + " guard_child 2>&1; echo \"status=$?\"";
	FILE *p = popen(cmd.c_str(), "r");
	std::string out;
	char buf[256];
	while (p && fgets(buf, sizeof buf, p)) out += buf;
	if (p) pclose(p);
	printf("  child output: %s", out.c_str());
	CHECK(out.find("RecursionError: Maximum recursion depth exceeded (task stack of 64 KB") != std::string::npos);
	CHECK(out.find("status=1") != std::string::npos);
	CHECK(out.find("NOT REACHED") == std::string::npos);
}

static void t_stack_size() {
	ys::set_task_stack(256 * 1024);
	int r = 0;
	ys::run([&] { auto h = ys::spawn([&] { r = depth(500); }); h.join(); }); // 500 * ~300 B fits 256 KB, not 64 KB? both fit: check the flag path
	CHECK(r > 0);
	bool late = false;
	try { ys::set_task_stack(1 << 20); } catch (const std::logic_error &) { late = true; }
	CHECK(late);
}

static void t_unjoined_and_misuse() {
	bool threw = false;
	try { ys::yield(); } catch (const std::logic_error &) { threw = true; }
	CHECK(threw);
	// spawn before run
	int n = 0;
	auto h = ys::spawn([&] { n = 1; });
	ys::run([&] { ys::yield(); });
	CHECK(n == 1 && h.done());
}

static void t_many_live() { // more live stacks than guarded slots: the pool still works, software limit applies
	ys::set_guard_slots(100);
	ys::WaitList wl;
	int woke = 0;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 1000; i++) hs.push_back(ys::spawn([&] { ys::block_on(wl); woke++; }));
		ys::yield();
		ys::wake_all(wl);
		for (auto &h : hs) h.join();
	});
	CHECK(woke == 1000);
}

// ---- several workers (docs/concurrency-workers.md) ------------------------------------------------------------------------
static const int kW = 4;
static void t_mt_spawn() { // many independent tasks: all results right, more than one worker took part
	ys::set_workers(kW);
	std::atomic<int> seen[kW];
	for (auto &x : seen) x = 0;
	std::atomic<long> total{0};
	int nw = 0;
	ys::run([&] {
		nw = ys::workers();
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 400; i++)
			hs.push_back(ys::spawn([&, i] {
				long s = 0;
				for (int k = 0; k < 200000; k++) { s += (k ^ i) & 7; ys::task_tick(); }
				total += s;
				seen[ys::current_worker()]++;
			}));
		for (auto &h : hs) h.join();
	});
	int used = 0;
	for (auto &x : seen) used += x > 0;
	long want = 0;
	for (int i = 0; i < 400; i++) for (int k = 0; k < 200000; k++) want += (k ^ i) & 7;
	CHECK(total == want);
	CHECK(nw == kW);
	CHECK(used > 1);
	printf("  %d workers, %d took tasks\n", nw, used);
}
static void t_mt_channel() { // producers and consumers on different workers
	ys::set_workers(kW);
	ys::Channel<int> c(4);
	std::atomic<long> sum{0};
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int p = 0; p < 4; p++) hs.push_back(ys::spawn([&, p] { for (int i = 0; i < 5000; i++) c.send(p * 5000 + i); }));
		for (int q = 0; q < 4; q++) hs.push_back(ys::spawn([&] { for (int i = 0; i < 5000; i++) sum += c.recv(); }));
		for (auto &h : hs) h.join();
	});
	long want = 0;
	for (int i = 0; i < 20000; i++) want += i;
	CHECK(sum == want);
}
static void t_mt_thread() { // spawn_thread: the task runs on an OS thread of its own (also with one pool worker), blocking there does not stop the pool, its children stay on it
	ys::set_workers(1);
	ys::set_threads(true);
	std::thread::id main_id = std::this_thread::get_id(), thr_id, kid_id;
	std::atomic<int> pool_ran{0};
	long got = 0;
	ys::Channel<int> c(2);
	ys::run([&] {
		ys::Handle th = ys::spawn_thread([&] {
			thr_id = std::this_thread::get_id();
			ys::Handle kid = ys::spawn([&] { kid_id = std::this_thread::get_id(); });
			kid.join();
			std::this_thread::sleep_for(std::chrono::milliseconds(80)); // blocks this thread only
			for (int i = 0; i < 100; i++) got += c.recv();
		});
		for (int i = 0; i < 100; i++) { c.send(i); if (i == 3) pool_ran++; }
		th.join();
	});
	ys::set_threads(false);
	CHECK(thr_id != main_id && kid_id == thr_id && pool_ran == 1 && got == 4950);
}
static void t_mt_pingpong() { // two tasks that wake each other across workers
	ys::set_workers(2);
	ys::Channel<int> a(1), b(1);
	long sum = 0;
	ys::run([&] {
		auto h = ys::spawn([&] { for (int i = 0; i < 20000; i++) b.send(a.recv() + 1); });
		for (int i = 0; i < 20000; i++) { a.send(i); sum += b.recv(); }
		h.join();
	});
	CHECK(sum == 20000L * 19999 / 2 + 20000);
}
static void t_mt_timers() { // sleeping tasks on every worker wake in order, a deadline cancels across workers
	ys::set_workers(kW);
	std::atomic<int> woke{0};
	bool cancelled = false;
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 16; i++) hs.push_back(ys::spawn([&, i] { ys::sleep_ns((16 - i) * 2000000LL); woke++; }));
		auto d = ys::spawn([&] { try { ys::sleep_ns(10000000000LL); } catch (const ys::Cancelled &) { cancelled = true; throw; } });
		ys::sleep_ns(1000000);
		d.cancel_after(5000000);
		for (auto &h : hs) h.join();
		try { d.join(); } catch (const ys::Cancelled &) {}
	});
	CHECK(woke == 16 && cancelled);
}
static void t_mt_deadlock() { // every worker idle and every task blocked: the deadlock is found
	ys::set_workers(kW);
	ys::Channel<int> a(1), b(1);
	bool dead = false;
	try {
		ys::run([&] {
			auto t1 = ys::spawn([&] { b.send(a.recv()); });
			auto t2 = ys::spawn([&] { a.send(b.recv()); });
			t1.join(); t2.join();
		});
	} catch (const ys::DeadlockError &) { dead = true; }
	CHECK(dead);
	bool fine = true;
	try { ys::run([] { auto h = ys::spawn([] { ys::sleep_ns(20000000); }); h.join(); }); } catch (...) { fine = false; }
	CHECK(fine);
}
static void t_mt_cancel() { // cancel a task spinning on another worker
	ys::set_workers(kW);
	std::atomic<bool> started{false};
	bool spun = false;
	ys::run([&] {
		auto b = ys::spawn([&] { try { started = true; for (;;) ys::task_tick(); } catch (const ys::Cancelled &) { spun = true; throw; } });
		while (!started) ys::yield();
		b.cancel();
		try { b.join(); CHECK(false); } catch (const ys::Cancelled &) {}
	});
	CHECK(spun);
}
static void t_mt_det() { // --deterministic: one worker whatever was asked, same output
	std::string a, b;
	for (int r = 0; r < 2; r++) {
		ys::set_workers(kW);
		ys::set_deterministic(7);
		std::string &out = r ? b : a;
		ys::run([&] {
			CHECK(ys::workers() == 1);
			std::vector<ys::Handle> hs;
			for (int i = 0; i < 6; i++) hs.push_back(ys::spawn([&, i] { for (int k = 0; k < 3; k++) { out += char('a' + i); ys::yield(); } }));
			for (auto &h : hs) h.join();
		});
	}
	CHECK(a == b && a.size() == 18);
}
static void t_mt_many() { // many tasks that block and wake across workers
	ys::set_workers(kW);
	ys::WaitList wl;
	std::atomic<int> woke{0};
	ys::run([&] {
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 2000; i++) hs.push_back(ys::spawn([&] { ys::block_on(wl); woke++; }));
		while (woke < 2000) { ys::wake_all(wl); ys::sleep_ns(1000000); } // a task that has not parked yet is woken by a later round
		for (auto &h : hs) h.join();
	});
	CHECK(woke == 2000);
}

static void t_mt_lazy_tiny() { // 1.4.1: a program of tiny tasks never starts the pool: the scheduler lock stays off, one worker did everything
	bool lazy = false;
#if defined(__SANITIZE_THREAD__)
	const int kTiny = 3000; // TSan runs out of room when tens of thousands of tasks are alive at once (run.sh skips throughput and memory for the same reason)
#else
	const int kTiny = 30000;
#endif
	for (int attempt = 0; attempt < 5 && !lazy; attempt++) { // the pool starts on measured task time: on a loaded machine a preempted tiny task looks long, so one lazy run of five is enough; the result must be right every time
		ys::set_workers(kW);
		std::atomic<int> seen_w{0};
		std::atomic<long> total{0};
		bool locks_on = true;
		ys::run([&] {
			std::vector<ys::Handle> hs;
			for (int i = 0; i < kTiny; i++) hs.push_back(ys::spawn([&, i] { total += i; if (ys::current_worker() != 0) seen_w++; }));
			for (auto &h : hs) h.join();
			locks_on = ys::g_mt;
		});
		CHECK(total == (long)kTiny * (kTiny - 1) / 2);
		lazy = seen_w == 0 && !locks_on;
	}
#if !defined(__SANITIZE_THREAD__) && !defined(__SANITIZE_ADDRESS__) // an instrumented task takes several times as long: "tiny" says nothing there
	CHECK(lazy);
#endif
}
static void t_mt_lazy_flip() { // 1.4.1: the pool starts while tasks are parked inside scheduler-lock scopes (channel, wait list, mutex-like waits) that took no lock: they resume, finish and release correctly
	ys::set_workers(kW);
	ys::Channel<int> c(2);
	ys::WaitList wl;
	std::atomic<int> woke{0}, started_mt{0};
	std::atomic<long> sum{0}, cpu{0};
	bool before = true, after = false;
	ys::run([&] {
		before = ys::g_mt;
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 6; i++) hs.push_back(ys::spawn([&] { ys::block_on(wl); woke++; }));
		for (int i = 0; i < 3; i++) hs.push_back(ys::spawn([&] { for (int k = 0; k < 100; k++) sum += c.recv(); }));
		ys::sleep_ns(1000000); // everyone parks while the lock is still off
		for (int i = 0; i < 16; i++) // CPU-bound tasks: the first one to end shows they outlast a hand-off, the pool starts while two are queued
			hs.push_back(ys::spawn([&] {
				long s = 0;
				for (long k = 0; k < 20000000; k++) { s += k & 3; ys::task_tick(); }
				cpu += s;
				if (ys::g_mt) started_mt++;
			}));
		ys::sleep_ns(150000000); // the unstarted tasks are a steal age old at a preemption turn: the pool starts while the blockers stay parked
		after = ys::g_mt;
		for (int i = 0; i < 300; i++) c.send(i % 10);
		while (woke < 6) { ys::wake_all(wl); ys::sleep_ns(1000000); }
		for (auto &h : hs) h.join();
	});
	CHECK(before == false);
	CHECK(after == true);
	CHECK(sum == 1350);
	CHECK(woke == 6);
	CHECK(cpu == 16L * 30000000);
	CHECK(started_mt >= 1);
}

static void t_mt_two_long() { // 1.5: two CPU-bound tasks that never block: the pool starts at a preemption turn (before the second task is picked), so they use two workers
	ys::set_workers(2);
	std::atomic<unsigned> seen{0};
	ys::run([&] {
		auto spin = [&] {
			double t0 = secs();
			while (secs() - t0 < 0.15 || (seen != 3u && secs() - t0 < 3)) { ys::task_tick(); seen |= 1u << ys::current_worker(); } // (up to 3 s: a busy CI machine can take longer than 0.15 s to start the second thread)
		};
		auto a = ys::spawn(spin);
		auto b = ys::spawn(spin);
		a.join();
		b.join();
	});
	CHECK(seen == 3u);
}

static void t_mt_spread() { // a server's connection tasks (want_pool before spawn): they start on all workers, evenly, though one task spawns them all and they hardly ever run
	ys::set_workers(4);
	std::atomic<int> on[4] = {};
	ys::run([&] {
		ys::want_pool();
		ys::spawn([] {}).join(); // the accept loop of a server: the pool is on after it
		std::vector<ys::Handle> hs;
		for (int i = 0; i < 40; i++) {
			ys::want_pool();
			hs.push_back(ys::spawn([&] { on[ys::current_worker()]++; ys::sleep_ns(50000000); }));
		}
		for (auto &h : hs) h.join();
	});
	for (int i = 0; i < 4; i++) CHECK(on[i] >= 8 && on[i] <= 12);
}

int main(int argc, char **argv) {
	struct T { const char *name; void (*fn)(); };
	static const T tests[] = {
		{"basic", t_basic}, {"fifo_order", t_fifo_order}, {"throughput", t_throughput}, {"switch_cost", t_switch_cost},
		{"memory", t_memory}, {"pingpong", t_pingpong}, {"channel_close", t_channel_close}, {"timers", t_timers},
		{"virtual_clock", t_virtual_clock}, {"deterministic", t_deterministic}, {"exceptions", t_exceptions},
		{"deadlock", t_deadlock}, {"cancel", t_cancel}, {"tick", t_tick}, {"tls", t_tls}, {"fd", t_fd}, {"fd_timeout", t_fd_timeout}, {"fd_shared", t_fd_shared}, {"fd_closed", t_fd_closed},
		{"recursion_ok", t_recursion_ok}, {"stack_size", t_stack_size}, {"misuse", t_unjoined_and_misuse},
		{"many_live", t_many_live},
		{"mt_spawn", t_mt_spawn}, {"mt_channel", t_mt_channel}, {"mt_pingpong", t_mt_pingpong}, {"mt_thread", t_mt_thread}, {"mt_timers", t_mt_timers},
		{"mt_deadlock", t_mt_deadlock}, {"mt_cancel", t_mt_cancel}, {"mt_det", t_mt_det}, {"mt_many", t_mt_many}, {"mt_lazy_tiny", t_mt_lazy_tiny}, {"mt_lazy_flip", t_mt_lazy_flip}, {"mt_spread", t_mt_spread}, {"mt_two_long", t_mt_two_long},
	};
	if (argc < 2) {
		fprintf(stderr, "usage: %s NAME | list\n", argv[0]);
		return 2;
	}
	std::string name = argv[1];
	if (name == "list") {
		for (auto &t : tests) printf("%s\n", t.name);
#ifndef YS_CTX_FIBER
		puts("guard"); // needs a POSIX shell for `$?`
#endif
		return 0;
	}
	if (name == "guard") t_guard(argv[0]);
	else if (name == "guard_child") t_guard_child();
	else {
		bool found = false;
		for (auto &t : tests) if (name == t.name) { found = true; t.fn(); }
		if (!found) { fprintf(stderr, "no test %s\n", name.c_str()); return 2; }
	}
	printf("%s %s\n", g_fail ? "FAIL" : "ok  ", name.c_str());
	return g_fail ? 1 : 0;
}
