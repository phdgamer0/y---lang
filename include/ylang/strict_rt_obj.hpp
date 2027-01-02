#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_opt.hpp"
#include <unordered_set>
namespace ys {
// ---------------------------------------------------------------------------------------------------- objects (docs/strict-mode-log-s5.md)
// A class instance is shared everywhere the VM shares it (`let b := a`, parameters, fields, list elements...): every object is held through a
// std::shared_ptr to a struct that derives from Obj; None is the null handle. `$x` deep-copies through ys_clone.
struct Obj;
struct FWalk; // N7: the walk of a `@const` capture (frozen graph)
// a static field of one class (S13): `has` is false until the class is written (or declares it); a read then goes to the parent
template <class T> struct SSlot { bool has = false; T v{}; bool lit = true; }; // lit: a string that is still the program's constant (S13)
// D208: the weak fields of the copies made by one `$x` (or one task transfer) are settled when the copy is done: a weak field points at the COPY of its target when the target was copied too
// (a deep copy of a tree gets weak parents that are the copied parents), else a `$` copy keeps pointing at the original and a transfer gets None
struct Memo {
	std::unordered_map<const Obj *, op<Obj>> m;
	struct Post { const Obj *orig; op<Obj> holder; std::function<void(Obj *)> fix; };
	std::vector<Post> post;
	~Memo() { for (auto &p : post) { auto it = m.find(p.orig); if (it != m.end()) p.fix(it->second.get()); } }
}; // one `$x`: an object reached twice is copied once (the VM's deep copy keeps the sharing, and cycles)
// D208: weak fields. Only the classes that some weak field can point at carry a WeakAnchor (8 bytes, the topmost such class of a hierarchy); a program without `weak` has none of this.
// The anchor holds a small control block, made at the first weak store to the object: its count is the number of weak handles plus one for the anchor while the object lives. The object
// clears `alive` when its last strong handle goes (op_dec, before the destructor runs), so a weak read never yields a dying object. Counts are plain: an object, its weak handles and the
// anchor are touched by one worker at a time (a task transfer copies, and never copies a weak handle: wxf).
struct WCB { uint64_t wc = 1; bool alive = true; };
inline void wcb_release(WCB *b) { if (b && --b->wc == 0) delete b; }
struct WeakAnchor {
	WCB *wk = nullptr;
	WeakAnchor() {}
	WeakAnchor(const WeakAnchor &) {} // a copy is a new object: nobody points at it weakly
	WeakAnchor &operator=(const WeakAnchor &) { return *this; }
	~WeakAnchor() { wk_kill(); }
	void wk_kill() { if (wk) { wk->alive = false; wcb_release(wk); wk = nullptr; } }
};
template <class T> class wp {
	WCB *b_ = nullptr;
	T *p_ = nullptr;
public:
	wp() = default;
	wp(std::nullptr_t) {}
	wp(const op<T> &o) { T *p = o.get(); if (p) { WeakAnchor *a = p; if (!a->wk) a->wk = new WCB; b_ = a->wk; ++b_->wc; p_ = p; } }
	wp(const wp &o) : b_(o.b_), p_(o.p_) { if (b_) ++b_->wc; }
	wp(wp &&o) noexcept : b_(o.b_), p_(o.p_) { o.b_ = nullptr; o.p_ = nullptr; }
	~wp() { wcb_release(b_); }
	wp &operator=(const wp &o) { wp t(o); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(wp &&o) noexcept { wp t(std::move(o)); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(const op<T> &o) { wp t(o); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(std::nullptr_t) { wp t; std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	T *get() const { return b_ && b_->alive ? p_ : nullptr; }
	op<T> lock() const { return op<T>(get()); }
	op<T> cview() const { return lock().cview(); }
	op<T> plain() const { return lock(); }
	bool cv() const { return false; }
	operator op<T>() const { return lock(); }
	explicit operator bool() const { return get() != nullptr; }
	T *operator->() const { return get(); }
	T &operator*() const { return *get(); }
	template <class O = Obj> unsigned long use_count() const { T *p = get(); return p ? static_cast<const O *>(p)->rc : 0; } // (a template: Obj is only declared here, clang looks inside a plain function at once)
};
template <class T> inline bool operator==(const wp<T> &a, std::nullptr_t) { return a.get() == nullptr; }
template <class T> inline bool operator!=(const wp<T> &a, std::nullptr_t) { return a.get() != nullptr; }
template <class T, class U> inline bool operator==(const wp<T> &a, const op<U> &b) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const wp<T> &a, const op<U> &b) { return a.get() != b.get(); }
template <class T, class U> inline bool operator==(const op<U> &b, const wp<T> &a) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const op<U> &b, const wp<T> &a) { return a.get() != b.get(); }
template <class T, class U> inline bool operator==(const wp<T> &a, const wp<U> &b) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const wp<T> &a, const wp<U> &b) { return a.get() != b.get(); }
template <class T> inline bool feq(const wp<T> &, const wp<T> &) { return true; } // `===` of two objects does not look through weak fields (the VM compares the empty slot): a tree and its weak parent would never end
// `$x`: the copy starts with the same weak target (the copy constructor); when the target is copied too, the copy's field is moved to the copy of it once the whole copy is done
template <class T> inline void wdp(wp<T> &f, Memo &m, Obj *holder, bool xf) {
	T *t = f.get();
	if (!t) { f = nullptr; return; }
	if (xf) f = nullptr;
	m.post.push_back({t, op<Obj>(holder), [&f](Obj *c) { f = op<T>(static_cast<T *>(c)); }});
}
struct ClassId;
struct Obj {
#if YS_SLAB
	static void *operator new(size_t n) { return slab::alloc(n); }
	static void operator delete(void *p, size_t n) { slab::release(p, n); }
#endif
	uint64_t rc = 0; // the number of handles (op) that hold the object; it is deleted when the last one goes
	Obj() {}
	Obj(const Obj &) {} // a copy (`$x`, ys_clone) is a new object: nobody holds it yet
	Obj &operator=(const Obj &) { return *this; }
	virtual ~Obj() {}
	virtual std::string ys_str() const { return "<instance>"; }
	virtual const char *ys_cname() const { return ""; }
	virtual const char *ys_xbadw(FWalk &) const { return nullptr; } // N4 / N7: the first field, element or nested object that holds a closure with an `@` capture (such an error cannot cross a task: TaskFailedError), else null
	const char *ys_xbad() const;
	virtual const ClassId *ys_clsid() const { return nullptr; } // 8F: `obj` in a method: the run-time class of self as a class value
	virtual std::string ys_lstr() const { return ys_str(); } // the text inside a printed list
	virtual op<Obj> ys_clone(Memo &) const { return nullptr; }
	virtual op<Obj> ys_xfer(DMemo &) const { return nullptr; } // N7: the copy that crosses a task boundary (fields copied with ys::deep in xf mode)
	virtual const char *ys_xfz() const { return nullptr; } // N7: why a frozen graph cannot hold this object ("__destruct__" / "__copy__"), else null
	virtual void ys_xkids(FWalk &) const {} // N7: visit the objects and containers held in fields
	virtual bool ys_xhook() const { return false; } // N7: the class has `__copy__`
	virtual op<Obj> ys_xcopy() { return nullptr; } // N7: runs `__copy__` (a result that is None falls back to the field copy, as the VM)
	virtual bool ys_ideq(const Obj &) const { return true; }
	virtual std::size_t ys_vhash() const { return 0; } // 8J: the VM's hash of an instance (emitted for the classes that can be a set element or a dict key)
	virtual bool ys_predtor() { return false; } // LT8K: a class with __destruct__ runs it here, before the delete: a destructor that stores `self` keeps the object alive
};
// `class[T]` (LT8A): a class held as a value. One ClassId per user class (emitted next to the class); a value is a pointer to it, so `===` is pointer identity.
struct ClassId { const char *name; bool (*isa)(const Obj *); };
typedef const ClassId *Cls;
inline std::string fmt_cls(Cls c) { return std::string("<class '") + c->name + "'>"; }
inline std::string fmt_g(const std::vector<Cp<Cls>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_cls(*v[i]); return r + "]"; } // 8D: a list of class values
inline std::string dfmt(Cls c) { return fmt_cls(c); } // 8D: a class value held by a dict
inline bool cls_is(Cls c, const Obj *o) { return o && c->isa(o); } // `x is kind`
template <class T> inline bool cls_is(Cls c, const op<T> &o) { return cls_is(c, static_cast<const Obj *>(o.get())); }
inline void op_inc(Obj *o) { ++o->rc; }
// the count is parked high while the destructor runs: a handle made to `this` in there (a method called on self) cannot delete the object a second time
__attribute__((noinline)) inline void op_dead(Obj *o) { // (out of line: op_dec is then small enough to be inlined everywhere)
	o->rc = 1ull << 62;
	if (o->ys_predtor() && o->rc > (1ull << 62)) { o->rc -= 1ull << 62; return; } // the destructor made a new handle that is still held: the object lives on (its destructor does not run again)
	delete o;
}
inline void op_dec(Obj *o) { if (--o->rc == 0) op_dead(o); }
// A dead object whose fields hold plain values waits for the next object of its class, and the constructor fills it again: its lists keep their memory (a search that makes a board per move
// allocated five blocks for each). One per class and thread. Emitter::refills makes sure that every constructor gives each field a value before anything reads one.
void at_thread_end(void (*f)());
template <class T> struct Spare {
	static inline YS_TLS T *one = nullptr;
	static inline YS_TLS bool known = false;
	static void end() { T *o = one; one = nullptr; delete o; }
	static bool keep(T *o, size_t words) { // ys_predtor of the class: the last handle is gone
		if (one || words > 4096) return false;
		if (!known) { known = true; at_thread_end(end); }
		one = o;
		o->rc = (1ull << 62) + 1; // for op_dec: someone holds it again
		return true;
	}
	static op<T> get() {
		T *o = one;
		if (!o) return omk<T>();
		one = nullptr;
		o->rc = 0;
		return op<T>(o);
	}
};
template <class T> inline unsigned long op<T>::use_count() const { return p_ ? static_cast<const Obj *>(un(p_))->rc : 0; }
// ruling 2 (2026-12-14): the objects of a class with __destruct__ are registered in creation order. At `exit` and at the end of the program the survivors are
// destroyed newest first, an object held in a field of another survivor right after its holder (the VM's runExitDestructors); the C++ destructor runs the
// user's destructor only once (ddead), so an object destroyed by that sweep is silent afterwards.
struct DReg {
	uint64_t dseq = 0;
	DReg *older = nullptr, *newer = nullptr; // its neighbours in `own`
	void *own = nullptr; // the RegSet of the worker that made the object (strict_rt.cpp)
	bool ddead = false;
	DReg();
	DReg(const DReg &);
	DReg &operator=(const DReg &) { return *this; }
	virtual ~DReg();
	virtual Obj *ys_dobj() = 0;
	virtual void ys_run_dtor() = 0; // runs __destruct__ once
	virtual void ys_dkids(std::vector<op<Obj>> &) {} // the objects held directly in fields
};
void run_exit_destructors();
void sweep_ended_workers(); // after the workers have been joined: the objects the ended workers left behind get their destructors (newest first), as the VM's exit does
// D208: there is no cycle collector in native programs (owner 2026-12-23: "never GC in native"). A circle of objects is freed when the program ends; at the end the objects with a
// `__destruct__` that are still alive get their destructors (newest first, the registry above), as the VM's exit does. `weak` fields (WeakAnchor / wp) are how a program avoids circles.
// the fields of an object that hold objects with a destructor go newest first (the VM's InstanceObject destructor); the rest after them
struct KidRel { uint64_t seq; std::function<void()> f; };
void release_kids(std::vector<KidRel> k);
inline uint64_t dseq_of(const Obj *o) { auto *d = o ? dynamic_cast<const DReg *>(o) : nullptr; return d ? d->dseq : 0; }
template <class T> KidRel kid_of(op<T> &f) { return KidRel{dseq_of(f.get()), [&f] { f.reset(); }}; }
// ruling 3 (2026-12-14): the `__copy__` hook at a plain binding. hk_held: the source is held by a variable, a field or an element (always a new copy); hk_fresh: the result of a
// call, copied only when something else holds it (the VM's use_count test). Inside the hook of an object, binding that same object is not a new copy.
inline std::vector<const void *> &hk_stack() { static thread_local std::vector<const void *> v; return v; }
template <class T> op<T> hk_held(const op<T> &s) {
	if (!s) return s;
	for (const void *p : hk_stack()) if (p == s.get()) return s;
	hk_stack().push_back(s.get());
	struct G { ~G() { hk_stack().pop_back(); } } g;
	op<T> keep = s;
	return keep->ys_hk_copy();
}
template <class T> op<T> hk_fresh(op<T> s) { if (s && s.use_count() > 1) return hk_held(s); return s; }
// the root of a user class that inherits a built-in error: the fields the VM's Error instances have
struct ErrObj : Obj {
	std::string message;
	int64_t code = 0, line = 0, col = 0;
	virtual std::vector<std::string> ys_lineage() const { return {}; } // this class, its user ancestors, then the built-in ones
	std::string ys_lstr() const override { auto l = ys_lineage(); return (l.empty() ? std::string("Error") : l[0]) + ": " + message; } // in a list an error never uses __display__
};
[[noreturn]] void throw_obj(const op<ErrObj> &o, int line, int col); // `throw obj`: the VM's throwErrorValue
Error obj_to_throw(const op<ErrObj> &o, int line, int col); // what throw_obj throws, after the check for None and the sweep of an uncaught error
// the same as throw_obj, but the `throw` is in the caller's frame: the unwinder has one frame less to search and clean up (cold: a hot caller keeps its register use, bourse +2.2% instructions without it)
[[noreturn]] __attribute__((always_inline, cold)) inline void throw_obj_inl(const op<ErrObj> &o, int line, int col) { throw obj_to_throw(o, line, col); }
void warn_obj(const op<ErrObj> &o, int line, int col); // `throw w` of an instance of a Warning class: a handler of an active try takes it, else it is shown and execution goes on
inline std::string fmt_err(const ErrObj &e, const char *cls) { return e.message.empty() ? std::string(cls) : std::string(cls) + ": " + e.message; } // an empty message prints the class alone (S15 n20)
// LT3: where the `$` that is copying objects stands: a __clone__ that returns nothing raises its TypeError there
inline YS_TLS int g_clone_line = 0, g_clone_col = 0;
inline void clone_at(int line, int col) { g_clone_line = line; g_clone_col = col; }
template <class T> inline op<T> err_init(op<T> o) { return o; }
template <class T> inline op<T> err_init(op<T> o, std::string m) { o->message = std::move(m); return o; }
template <class T> inline op<T> err_init(op<T> o, std::string m, int64_t c) { o->message = std::move(m); o->code = c; return o; }
// `a === b` on objects: the same object, or the same class with equal fields (deeply)
// a pair of objects being compared right now that is met again counts as equal (the VM's EqGuard, objects.cpp): objects that refer to themselves
struct OeqGuard {
	static std::vector<std::pair<const void *, const void *>> &active() { static thread_local std::vector<std::pair<const void *, const void *>> v; return v; }
	bool owns = false;
	bool enter(const void *a, const void *b) {
		auto &v = active();
		for (auto &p : v) if (p.first == a && p.second == b) return false;
		v.emplace_back(a, b);
		return owns = true;
	}
	~OeqGuard() { if (owns) active().pop_back(); }
};
template <class T, class U> inline bool oeq(const op<T> &a, const op<U> &b) {
	if (!a || !b) return !a && !b;
	if ((const void *)a.get() == (const void *)b.get()) return true;
	if (typeid(*a) != typeid(*b)) return false;
	OeqGuard g;
	if (!g.enter(a.get(), b.get())) return true;
	return a->ys_ideq(*b);
}
template <class T> inline bool feq(const T &a, const T &b) { return a == b; }
// LT1: an error held in a field is compared by its type, message, code and position (probed: the same message at another line is different)
inline bool feq(const Error &a, const Error &b) { return a.type() == b.type() && a.message() == b.message() && a.code() == b.code() && a.line() == b.line() && a.col() == b.col(); }
template <class T> inline bool deq(const op<T> &a, const op<T> &b) { return oeq(a, b); } // the elements of nested lists: by their fields, as `===` on the objects
template <class T> inline bool feq(const op<T> &a, const op<T> &b) { return oeq(a, b); }
inline bool feq(const Bytes &a, const Bytes &b) { return vm_streq(a.v, b.v); }
template <class T> inline i64 list_index_o(const std::vector<T> &v, const T &x) { for (size_t i = 0; i < v.size(); i++) if (oeq(v[i], x)) return (i64)i; return -1; } // 8H: xs.index(o) of a list of objects: the first equal one, -1 when none
template <class T> inline bool list_has_o(const T &x, const std::vector<T> &v) { return list_index_o(v, x) >= 0; }
template <class T> inline i64 list_count_o(const std::vector<T> &v, const T &x) { i64 n = 0; for (auto &e : v) if (oeq(e, x)) n++; return n; }
inline bool feq(const V &a, const V &b) { return vm_streq(a, b); } // a tuple of any length held in a field
template <class T> inline std::enable_if_t<std::is_base_of<Obj, T>::value, bool> feq(const std::vector<op<T>> &a, const std::vector<op<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!oeq(a[i], b[i])) return false;
	return true;
}
// a list of cells (strings or lists, held as shared_ptr): equal by value
template <class T> inline std::enable_if_t<!std::is_base_of<Obj, T>::value, bool> feq(const std::vector<ys::Cp<T>> &a, const std::vector<ys::Cp<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!feq(*a[i], *b[i])) return false;
	return true;
}
template <class T> inline std::string fmt_o(const op<T> &p) { return p ? p->ys_str() : std::string("None"); }
inline YS_TLS int g_disp_line = 0, g_disp_col = 0; // the print site of the object being shown (a __display__ / __inspect__ that returns a non-string raises there)
inline void disp_at(int line, int col) { g_disp_line = line; g_disp_col = col; }
template <class T> inline std::string lstr_o(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
inline std::string fmt_otup(const std::vector<std::string> &v) { std::string r = "("; for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += v[i]; } return r + (v.size() == 1 ? ",)" : ")"); } // 8H: a tuple literal of objects, printed (the elements are the text inside a printed list)
template <class T> inline std::string fmt_oset(const std::vector<op<T>> &v) { // 8H: a set literal of objects, printed: an element equal to an earlier one is dropped
	std::vector<op<T>> u;
	for (auto &e : v) { bool dup = false; for (auto &x : u) if (oeq(x, e)) { dup = true; break; } if (!dup) u.push_back(e); }
	std::string r = "{";
	for (size_t i = 0; i < u.size(); i++) { if (i) r += ", "; r += lstr_o(u[i]); }
	return r + "}";
}
template <class T> inline std::string fmt_lo(const std::vector<op<T>> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += v[i] ? v[i]->ys_lstr() : std::string("None"); }
	return r + "]";
}
// LT8K: the text of one element of a printed list that holds a union with object members (an object: its text inside a list, anything else as the list shows it)
template <class T> inline std::string lstr_ue(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
template <class T> inline std::string lstr_ue(const T &x) { V l = V::newlist(); V::push(l, vof(x)); std::string s = V::str(l); return s.substr(1, s.size() - 2); }
template <class... U> inline std::string fmt_g(const Lst<Cp<std::variant<U...>>> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + std::visit([](const auto &x) { return lstr_ue(x); }, *v[i]);
	return r + "]";
}
// the VM's NestGuard: a `$` copy of a chain of 1000 or more objects (the VM counts the copied one too) raises RecursionError (a long linked list would use up the C stack)
inline YS_TLS int nest_depth = 0;
struct NestGuard {
	NestGuard() { if (++nest_depth > 999) { --nest_depth; raise("RecursionError", "Maximum nesting depth exceeded (1000 nested containers). Does a container hold itself, or is the nesting far too deep?", 0, 0); } }
	~NestGuard() { --nest_depth; }
};
template <class T> struct IsFam : std::false_type {}; // a class of a multiple-inheritance family: Obj is a virtual base, so a downcast must be dynamic
template <class T> inline op<T> down(const op<Obj> &p) {
	if constexpr (IsFam<T>::value) return ys::dcast<T>(p);
	else return ys::scast<T>(p);
}
template <class T> inline op<T> dp(const op<T> &p, Memo &m) {
	if (!p) return nullptr;
	auto it = m.m.find(p.get());
	if (it != m.m.end()) return down<T>(it->second);
	NestGuard g;
	return down<T>(p->ys_clone(m));
}
template <class T> inline std::vector<op<T>> dp(const std::vector<op<T>> &v, Memo &m) { std::vector<op<T>> r; r.reserve(v.size()); for (auto &e : v) r.push_back(dp(e, m)); return r; }
template <class K, class T, class H> inline OrdMap<K, op<T>, H> dp(const OrdMap<K, op<T>, H> &d, Memo &m) { OrdMap<K, op<T>, H> r; for (auto &kv : d) r[kv.first] = dp(kv.second, m); return r; } // `$d` of a dict of objects
template <class T> inline std::string dfmt(const std::optional<T> &p); // `T | None` inside a printed dict
template <class T> inline std::string dfmt(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); } // an object inside a printed dict
template <class T> inline T dp_el(const T &x, Memo &) { return x; }
template <class T> inline op<T> dp_el(const op<T> &x, Memo &m) { return dp(x, m); }
template <class... T> inline OT<T...> dp(const OT<T...> &t, Memo &m) { OT<T...> r; std::apply([&](auto &...d) { std::apply([&](const auto &...e) { ((d = dp_el(e, m)), ...); }, static_cast<const std::tuple<T...> &>(t)); }, static_cast<std::tuple<T...> &>(r)); return r; } // `$t` of a tuple of objects: front to back
template <class X> inline X dp(const X &x) { Memo m; return dp(x, m); }
// `$g` of a list of lists of objects: the objects are copied (one memo for the whole copy: sharing inside it is kept)
template <class T> inline op<T> xfo(const op<T> &p, DMemo &m);
template <class T> inline op<T> deep(const op<T> &p, DMemo &m) {
	if (!m.objs) return p;
	if (m.xf) return xfo(p, m);
	if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
	return dp(p, *static_cast<Memo *>(m.om));
}
// ---- N7: values that cross a task boundary (docs/concurrency.md, "What crosses a boundary"). The VM's transferOut: a deep copy that keeps the sharing and the cycles inside it (one memo), runs
// `__copy__` of a hooked object INSTEAD of copying it (once, in the sender; the result is taken as it is, a None result falls back to the plain copy), never `__clone__`, and skips the hook of the
// root when nothing else holds it (a temporary is moved, not copied). The copy shares nothing with the original, so a worker never touches a count that another worker also changes.
template <class T> inline op<T> xfo(const op<T> &p, DMemo &m) {
	if (!p) return nullptr;
	if (p->ys_xhook() && static_cast<const void *>(p.get()) != m.nohook) {
		op<Obj> keep = p; // the hook is user code: it may drop the last other handle
		op<Obj> r = keep->ys_xcopy();
		if (r) return down<T>(r);
	}
	if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
	Memo &mm = *static_cast<Memo *>(m.om);
	auto it = mm.m.find(p.get());
	if (it != mm.m.end()) return down<T>(it->second);
	NestGuard g;
	op<Obj> r = p->ys_xfer(m);
	if (m.silent) if (auto *dr = dynamic_cast<DReg *>(r.get())) dr->ddead = true;
	return down<T>(r);
}
template <class T> inline void wxf(wp<T> &f, DMemo &m, Obj *holder) { wdp(f, *static_cast<Memo *>(m.om), holder, true); } // a weak field crossing a task: None, unless its target is part of the same transfer
template <class... T> inline OT<T...> deep(const OT<T...> &t, DMemo &m) { OT<T...> r; std::apply([&](auto &...d) { std::apply([&](const auto &...e) { ((d = deep(e, m)), ...); }, static_cast<const std::tuple<T...> &>(t)); }, static_cast<std::tuple<T...> &>(r)); return r; }
struct FWalk { std::unordered_set<const void *> seen; };
template <class T> inline const char *xbadof(const T &, FWalk &) { return nullptr; }
template <class T> inline const char *xbadof(const op<T> &p, FWalk &w) { return p && w.seen.insert(static_cast<const void *>(p.get())).second ? p->ys_xbadw(w) : nullptr; }
template <class T> inline const char *xbadof(const Cp<T> &p, FWalk &w) { return !InPlace<T>::value && p && w.seen.insert(p.id()).second ? xbadof(*p, w) : nullptr; }
template <class S> inline const char *xbadof(const std::vector<S> &v, FWalk &w) { for (auto &e : v) if (const char *b = xbadof(e, w)) return b; return nullptr; }
template <class S> inline const char *xbadof(const Lst<S> &v, FWalk &w) { for (auto &e : v) if (const char *b = xbadof(e, w)) return b; return nullptr; }
template <class... S> inline const char *xbadof(const std::variant<S...> &u, FWalk &w) { return std::visit([&](const auto &x) { return xbadof(x, w); }, u); }
template <class... S> inline const char *xbadof(const OT<S...> &t, FWalk &w) { const char *r = nullptr; std::apply([&](const auto &...e) { ((r = r ? r : xbadof(e, w)), ...); }, static_cast<const std::tuple<S...> &>(t)); return r; }
template <class K, class V, class H, class E> inline const char *xbadof(const ::OrdMap<K, V, H, E> &d, FWalk &w) { for (auto &kv : d) if (const char *b = xbadof(kv.second, w)) return b; return nullptr; }
inline const char *Obj::ys_xbad() const { FWalk w; return ys_xbadw(w); }
template <class T> inline void fwalk(const T &, FWalk &) {}
template <class T> inline void fwalk(const op<T> &p, FWalk &w) {
	if (!p || !w.seen.insert(static_cast<const void *>(p.get())).second) return;
	if (const char *why = p->ys_xfz()) raise("TransferError", std::string("a frozen graph shared between tasks cannot hold an object of class '") + p->ys_cname() + "': it has " + why + " (hooked objects are copied, never shared)", 0, 0);
	p->ys_xkids(w);
}
template <class T> inline void fwalk(const Cp<T> &p, FWalk &w) { if (!InPlace<T>::value && p && w.seen.insert(p.id()).second) fwalk(*p, w); }
template <class S> inline void fwalk(const std::vector<S> &v, FWalk &w) { for (auto &e : v) fwalk(e, w); }
template <class S> inline void fwalk(const Lst<S> &v, FWalk &w) { for (auto &e : v) fwalk(e, w); }
template <class... S> inline void fwalk(const std::variant<S...> &u, FWalk &w) { std::visit([&](const auto &x) { fwalk(x, w); }, u); }
template <class... S> inline void fwalk(const OT<S...> &t, FWalk &w) { std::apply([&](const auto &...e) { (fwalk(e, w), ...); }, static_cast<const std::tuple<S...> &>(t)); }
template <class K, class V, class H, class E> inline void fwalk(const ::OrdMap<K, V, H, E> &d, FWalk &w) { for (auto &kv : d) fwalk(kv.second, w); }
// `spawn<<@const x>>` of a task: the VM shares the frozen value; a graph that holds a hooked object is refused. Here the task gets a copy (a const value cannot show the difference); the object keeps its const mark
template <class T> inline T xfer_frozen(const T &x, int line, int col) {
	FWalk w;
	try { fwalk(x, w); } catch (Error &e) { raise("TransferError", e.message(), line, col); }
	return xfer_cap(x);
}
template <class T> struct XNeed : std::false_type {};
template <> struct XNeed<V> : std::true_type {};     // N10: the VM's own values are copied by the VM's transfer rules
template <> struct XNeed<Bytes> : std::true_type {};
template <> struct XNeed<Vec> : std::true_type {}; // does a copy of T have to walk it (an object, a shared cell)?
template <class T> struct XNeed<op<T>> : std::true_type {};
template <class T> struct XNeed<Cp<T>> : std::true_type {};
template <class S> struct XNeed<std::vector<S>> : XNeed<S> {};
template <class S> struct XNeed<Lst<S>> : XNeed<S> {};
template <class S> struct XNeed<std::optional<S>> : XNeed<S> {};
template <class... S> struct XNeed<std::tuple<S...>> : std::disjunction<XNeed<S>...> {};
template <class... S> struct XNeed<OT<S...>> : std::disjunction<XNeed<S>...> {};
template <class... S> struct XNeed<std::variant<S...>> : std::disjunction<XNeed<S>...> {};
template <class K, class V, class H, class E> struct XNeed<::OrdMap<K, V, H, E>> : std::disjunction<XNeed<K>, XNeed<V>> {};
template <class T> inline op<T> xfer(op<T> x) { DMemo m; m.xf = true; m.nohook = x.use_count() <= 1 ? static_cast<const void *>(x.get()) : nullptr; return deep(x, m); } // by value: a temporary is the only holder (moved), a variable is held twice
template <class T> inline op<T> xfer_cap(op<T> x) { DMemo m; m.xf = true; m.silent = true; m.nohook = x.use_count() <= 1 ? static_cast<const void *>(x.get()) : nullptr; return deep(x, m); }
template <class T> inline T xfer_cap(const T &x) { DMemo m; m.xf = true; m.silent = true; return deep(x, m); } // a capture of a task body: nothing the closure holds ever runs its destructor
// a message that nobody else holds (`ch.send((i, rows))` with fresh lists of numbers or texts) goes as it is
template <class T> inline bool msole(const T &) { return !XNeed<T>::value; }
template <class S> inline bool msole(const Cp<S> &c) { if constexpr (InPlace<S>::value) return true; else return c.raw()->rc == 1 && msole(*c); }
template <class S> inline bool msole(const std::vector<S> &v) { if constexpr (XNeed<S>::value) for (const S &e : v) if (!msole(e)) return false; return true; }
template <class... T> inline OT<T...> xfer(OT<T...> &&x) {
	if (std::apply([](const auto &...e) { return (msole(e) && ...); }, static_cast<const std::tuple<T...> &>(x))) return std::move(x);
	DMemo m; m.xf = true;
	return deep(static_cast<const OT<T...> &>(x), m);
}
template <class T> inline T xfer(const T &x) { if constexpr (XNeed<T>::value) { DMemo m; m.xf = true; return deep(x, m); } else return x; }
template <class T> inline op<T> xjoin(const op<T> &x) { DMemo m; m.xf = true; m.nohook = x.get(); return deep(x, m); } // join(): the result is held by the task alone
template <class T> inline T xjoin(const T &x) { return xfer(x); }

// a field read / method call / field store through a handle that is None (the checker's narrowing is not sound after `f(@x)`): the VM's AttributeError texts
[[noreturn]] void raise_none_get(const char *name, int line, int col);	// "Cannot read property 'name' of None"
[[noreturn]] void raise_none_call(const char *name, int line, int col); // "None() has no method 'name'"
[[noreturn]] void raise_none_set(int line, int col);							// "Cannot set property on non-object"
template <class T> inline T *nn_get(const op<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_get(name, line, col); return p.get(); }
template <class T> inline T *nn_call(const op<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_call(name, line, col); return p.get(); }
template <class T> inline T *nn_set(const op<T> &p, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_set(line, col); return p.get(); }
template <class T> inline std::string typeof_o(const op<T> &p) { return p ? "instance" : "None"; }
// Class tests. A class without subclasses is emitted `final`: an object is one of them exactly when its type_info is the class's own, one comparison of addresses (a dynamic_cast walks
// the class tree and compares names). The program is one executable, so a class has one type_info.
template <class T, class U> inline bool exactly(const U *p) {
#ifdef _MSC_VER
	return typeid(*p) == typeid(T);
#else
	return &typeid(*p) == &typeid(T);
#endif
}
template <class T, class U, class = void> struct down_static : std::false_type {}; // false: U is a virtual base of T (classes with several parents) or no base at all
template <class T, class U> struct down_static<T, U, std::void_t<decltype(static_cast<T *>(std::declval<U *>()))>> : std::true_type {};
template <class T, class U> inline T *down(U *p) {
	if (!p) return nullptr;
	if constexpr (down_static<T, U>::value) {
		if (exactly<T>(p)) return static_cast<T *>(p);
		if constexpr (std::is_final<T>::value) return nullptr;
	}
	return dynamic_cast<T *>(p);
}
template <class T, class U> inline bool obj_is(const op<U> &p) { return down<T>(p.get()) != nullptr; } // `o is C` on a value whose static class is an ancestor of C (null: false)
template <class T, class U> inline op<T> downcast(const op<U> &p) { op<T> r(down<T>(p.get())); return p.cv() ? r.cview() : r; } // `o is C as v` (after the `is` test): v is as const as o
template <class T, class U> inline bool is_a(const op<U> &p) { return down<T>(p.get()) != nullptr; }

// ---- objects held in place (held): what the functions above do for a handle
template <class T> inline std::string fmt_o(const held<T> &p) { return p ? p->ys_str() : std::string("None"); }
template <class T> inline std::string lstr_o(const held<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
template <class T> inline std::string dfmt(const held<T> &p) { return lstr_o(p); }
template <class T> inline std::string fmt_lo(const std::vector<held<T>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += lstr_o(v[i]); } return r + "]"; }
template <class S> inline std::string fmt_g(const Lst<Cp<Lst<S>>> &v);
template <class T> inline std::string fmt_row(const Lst<op<T>> &v) { return fmt_lo(v); }
template <class T> inline std::string fmt_row(const Lst<held<T>> &v) { return fmt_lo(v); }
template <class S> inline std::string fmt_row(const Lst<S> &v) { return fmt_g(v); }
template <class S> inline std::string fmt_g(const Lst<Cp<Lst<S>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_row(*v[i]); return r + "]"; } // a list of rows of objects
template <class... T> inline std::string dfmt(const std::tuple<T...> &t);
template <class... T> inline std::string fmt_g(const Lst<Cp<OT<T...>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + dfmt(static_cast<const std::tuple<T...> &>(*v[i])); return r + "]"; } // a list of tuples that hold objects
template <class S> inline std::string dfmt(const Cp<Lst<S>> &p) { return fmt_row(*p); } // a list of objects held by a dict
template <class T> inline bool oeq(const held<T> &a, const held<T> &b) { return a && b ? a->ys_ideq(*b) : !a && !b; }
template <class T, class U> inline bool oeq(const held<T> &a, const held<U> &b) { return !a && !b; } // (objects of two unrelated classes)
template <class T, class U> inline bool oeq(const held<T> &a, const op<U> &b) { return !a && !b; }
template <class T, class U> inline bool oeq(const op<T> &a, const held<U> &b) { return !a && !b; }
template <class T> inline bool feq(const held<T> &a, const held<T> &b) { return oeq(a, b); }
template <class T> inline bool deq(const held<T> &a, const held<T> &b) { return oeq(a, b); }
template <class T> inline bool feq(const std::vector<held<T>> &a, const std::vector<held<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!oeq(a[i], b[i])) return false;
	return true;
}
template <class T> inline held<T> dp(const held<T> &p, Memo &m) { NestGuard g; held<T> r(p); if constexpr (T::ys_deep) if (r) r->ys_deepen(m); return r; }
template <class T> inline std::vector<held<T>> dp(const std::vector<held<T>> &v, Memo &m) {
	if (v.empty()) return {};
	NestGuard g;
	std::vector<held<T>> r(v);
	if constexpr (T::ys_deep) for (auto &e : r) if (e) e->ys_deepen(m);
	return r;
}
template <class K, class T, class H> inline OrdMap<K, held<T>, H> dp(const OrdMap<K, held<T>, H> &d, Memo &m) { OrdMap<K, held<T>, H> r(d); if constexpr (T::ys_deep) for (auto &kv : r) if (kv.second) kv.second->ys_deepen(m); return r; }
template <class T> inline held<T> dp_el(const held<T> &x, Memo &m) { return dp(x, m); }
template <class T> inline held<T> deep(const held<T> &p, DMemo &m) {
	if constexpr (T::ys_deep) {
		if (!m.objs || !p) return p;
		if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
		held<T> r(p);
		if (m.xf) r->ys_xdeepen(m);
		else r->ys_deepen(*static_cast<Memo *>(m.om));
		return r;
	} else return p;
}
template <class T> struct XNeed<held<T>> : std::bool_constant<T::ys_deep> {};
template <class T> inline T *nn_get(const held<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_get(name, line, col); return p.operator->(); }
template <class T> inline T *nn_call(const held<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_call(name, line, col); return p.operator->(); }
template <class T> inline std::string typeof_o(const held<T> &p) { return p ? "instance" : "None"; }
template <class T, class U> inline bool obj_is(const held<U> &p) { return (bool)p; } // (its class has no subclass)
template <class T, class U> inline bool is_a(const held<U> &p) { return (bool)p && std::is_base_of_v<T, U>; } // (its class has no subclass: only itself and its bases)
template <class T, class U> inline held<U> downcast(const held<U> &p) { return p; }
template <class T> inline held<T> ctag(const held<T> &p) { return p; }
template <class T> inline held<T> ctag_if(bool, const held<T> &p) { return p; }
template <class H, class C> inline C ctag_as(const held<H> &, const C &c) { return c; }

} // namespace ys
