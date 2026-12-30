// OrdMap / OrdSet: the one hash table of y-- dicts and sets, used identically by the VM (DictObject, SetObject) and by the native runtime
// (ys::Dict, ys::Set). Compact insertion-ordered layout (as CPython's dict): a dense vector of entries in insertion order plus an open-addressing
// index (linear probing, 32-bit slots, Fibonacci-hashed so identity hashes do not cluster). Iteration is in insertion order, so a given
// sequence of operations gives the same order everywhere with no rehash or bucket-count bookkeeping. An erase leaves a hole in the entry vector
// (compacted when the table is rebuilt by an insert), so erase never moves another entry. The standard library only.
#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

template <class T, class KeyOf, class Hash, class Eq> class OrdTable {
  protected:
	struct Node {
		T v;
		std::size_t h;
		bool live;
	};
	static constexpr std::uint32_t EMPTY = 0xFFFFFFFFu, DEL = 0xFFFFFFFEu; // DEL: a deleted entry; only a library built before kill() closed the gaps still writes it
	static constexpr std::size_t SMALL = 8; // the first entry reserves 8 entries (what rebuild(1) did); up to 8 entries the table has no index
	std::vector<Node> nodes_;
	std::vector<std::uint32_t> idx_; // power-of-two size, or empty
	std::size_t live_ = 0, head_ = 0, ecap_ = 0; // head_: no live node before it; ecap_: entries that fit before the next rebuild
	unsigned shift_ = 64;
	Hash hash_;
	Eq eq_;

	std::size_t slot(std::size_t h) const { return (std::size_t)(((std::uint64_t)h * 0x9E3779B97F4A7C15ull) >> shift_); }
	// the entry of key k (npos: none); *at gets its index slot
	static constexpr std::size_t npos = (std::size_t)-1;
	template <class K> std::size_t locate(const K &k, std::size_t h, std::size_t *at = nullptr) const {
		if (idx_.empty()) { // small table: no index, a scan of the entries (at most SMALL, see put)
			for (std::size_t j = 0; j < nodes_.size(); j++)
				if (nodes_[j].h == h && nodes_[j].live && eq_(KeyOf()(nodes_[j].v), k)) return j;
			return npos;
		}
		const std::uint32_t *idx = idx_.data();
		const std::size_t mask = idx_.size() - 1;
		for (std::size_t i = slot(h);; i = (i + 1) & mask) {
			std::uint32_t s = idx[i];
			if (s == EMPTY) return npos;
			if (s != DEL && nodes_[s].h == h && eq_(KeyOf()(nodes_[s].v), k)) {
				if (at) *at = i;
				return s;
			}
		}
	}
	// rebuild with room for `want` entries in all (the live ones included; `want` is the live count + 1 from put, the requested size from reserve):
	// drops the holes, keeps the order. The entry vector is sized to twice `want` and filled by moves, the index keeps at most two slots in three used
	// (a table of up to 2048 entries at most one in four, up to 64 one in two: the index still fits the first cache levels, and a look-up mostly ends at the first slot).
	void rebuild(std::size_t want) {
		std::size_t ecap = want < 4 ? 8 : want * 2;
		std::size_t cap = 8;
		while (cap < (ecap <= 64 ? ecap * 2 : ecap <= 2048 ? ecap * 4 : ecap + ecap / 2)) {
			if (cap >= (std::size_t)1 << 31) throw std::length_error("OrdTable");
			cap <<= 1;
		}
		ecap_ = ecap;
		std::vector<Node> n;
		n.reserve(ecap);
		for (auto &x : nodes_)
			if (x.live) n.push_back(std::move(x));
		nodes_ = std::move(n);
		head_ = 0;
		idx_.assign(cap, EMPTY);
		unsigned bits = 0;
		while (((std::size_t)1 << bits) < cap) bits++;
		shift_ = 64 - bits;
		std::size_t mask = cap - 1;
		for (std::size_t j = 0; j < nodes_.size(); j++) {
			std::size_t i = slot(nodes_[j].h);
			while (idx_[i] != EMPTY) i = (i + 1) & mask;
			idx_[i] = (std::uint32_t)j;
		}
	}
	template <class K, class... A> std::pair<std::size_t, bool> put(const K &k, A &&...a) {
		std::size_t h = hash_(k), f = locate(k, h);
		if (f != npos) return {f, false};
		return {add_new(h, std::forward<A>(a)...), true};
	}
	// the entry is not there: append it (the index is built or grown as the table fills)
	template <class... A> std::size_t add_new(std::size_t h, A &&...a) {
		if (idx_.empty() && nodes_.size() < SMALL) { // a table of up to SMALL entries keeps no index: one allocation for the entries, none for the index
			if (nodes_.empty()) { nodes_.reserve(SMALL); ecap_ = SMALL; }
			nodes_.push_back(Node{T(std::forward<A>(a)...), h, true});
			live_++;
			return nodes_.size() - 1;
		}
		if (idx_.empty() || nodes_.size() == ecap_) rebuild(live_ + 1);
		std::size_t mask = idx_.size() - 1, i = slot(h);
		while (idx_[i] != EMPTY && idx_[i] != DEL) i = (i + 1) & mask;
		nodes_.push_back(Node{T(std::forward<A>(a)...), h, true});
		idx_[i] = (std::uint32_t)(nodes_.size() - 1);
		live_++;
		return nodes_.size() - 1;
	}

  public:
	OrdTable() {}
	~OrdTable() { if constexpr (!std::is_trivially_destructible_v<T> && std::is_default_constructible_v<T> && std::is_move_assignable_v<T>) for (auto &n : nodes_) n.v = T(); } // entries die in insertion order (libc++ destroys the entry vector back to front)
	OrdTable(const OrdTable &o) : idx_(o.idx_), live_(o.live_), head_(o.head_), ecap_(o.ecap_), shift_(o.shift_), hash_(o.hash_), eq_(o.eq_) { // the copy keeps the entry vector's room, so inserts use the rebuild rule
		nodes_.reserve(o.ecap_);
		for (auto &x : o.nodes_) nodes_.push_back(x);
	}
	OrdTable(OrdTable &&o) noexcept { swap(o); } // the moved-from table is a valid empty one
	OrdTable &operator=(const OrdTable &o) { if (this != &o) { OrdTable t(o); swap(t); } return *this; }
	OrdTable &operator=(OrdTable &&o) noexcept { OrdTable t; t.swap(o); swap(t); return *this; }
	void swap(OrdTable &o) noexcept {
		nodes_.swap(o.nodes_); idx_.swap(o.idx_);
		std::swap(live_, o.live_); std::swap(head_, o.head_); std::swap(ecap_, o.ecap_); std::swap(shift_, o.shift_);
		std::swap(hash_, o.hash_); std::swap(eq_, o.eq_);
	}
	using value_type = T;
	using size_type = std::size_t;
	using hasher = Hash;
	using key_equal = Eq;
	template <bool C> class Iter {
		friend class OrdTable;
		using Tab = typename std::conditional<C, const OrdTable, OrdTable>::type;
		Tab *t_ = nullptr;
		std::size_t i_ = 0;
		void skip() { while (i_ < t_->nodes_.size() && !t_->nodes_[i_].live) i_++; }

	  public:
		Iter(Tab *t, std::size_t i) : t_(t), i_(i) {}
		using iterator_category = std::forward_iterator_tag;
		using value_type = T;
		using difference_type = std::ptrdiff_t;
		using pointer = typename std::conditional<C, const T *, T *>::type;
		using reference = typename std::conditional<C, const T &, T &>::type;
		Iter() {}
		template <bool D, class = typename std::enable_if<C && !D>::type> Iter(const Iter<D> &o) : t_(o.t_), i_(o.i_) {}
		reference operator*() const { return t_->nodes_[i_].v; }
		pointer operator->() const { return &t_->nodes_[i_].v; }
		Iter &operator++() { i_++; skip(); return *this; }
		Iter operator++(int) { Iter r = *this; ++*this; return r; }
		template <bool D> bool operator==(const Iter<D> &o) const { return i_ == o.i_; }
		template <bool D> bool operator!=(const Iter<D> &o) const { return i_ != o.i_; }
		template <bool D> friend class Iter;
	};
	using iterator = Iter<false>;
	using const_iterator = Iter<true>;

	std::size_t size() const { return live_; }
	bool empty() const { return live_ == 0; }
	// entries that fit before the next rebuild (what `reserve()` reports on)
	std::size_t bucket_count() const { return ecap_; }
	float max_load_factor() const { return 1.0f; }
	void max_load_factor(float) {}
	Hash hash_function() const { return hash_; }
	Eq key_eq() const { return eq_; }
	iterator begin() { while (head_ < nodes_.size() && !nodes_[head_].live) head_++; return iterator(this, head_); }
	const_iterator begin() const { std::size_t i = head_; while (i < nodes_.size() && !nodes_[i].live) i++; return const_iterator(this, i); }
	iterator end() { return iterator(this, nodes_.size()); }
	const_iterator end() const { return const_iterator(this, nodes_.size()); }
	const_iterator cbegin() const { return begin(); }
	const_iterator cend() const { return end(); }
	void clear() {
		// entries die in insertion order on every platform: libc++'s vector clear() destroys back to front
		if constexpr (std::is_default_constructible_v<T> && std::is_move_assignable_v<T>)
			for (auto &n : nodes_) n.v = T();
		nodes_.clear(); idx_.clear(); live_ = head_ = ecap_ = 0; shift_ = 64;
	}
	void reserve(std::size_t n) { if (n > bucket_count() && n > 0) rebuild(n); }
	void rehash(std::size_t n) { reserve(n); }
	template <class K> iterator find(const K &k) { std::size_t f = locate(k, hash_(k)); return iterator(this, f == npos ? nodes_.size() : f); }
	template <class K> const_iterator find(const K &k) const { std::size_t f = locate(k, hash_(k)); return const_iterator(this, f == npos ? nodes_.size() : f); }
	// the entry whose hash is h and for which pred(key) holds, or end(): a lookup by a key that is not a Key (a one-char view) without building one
	template <class P> std::size_t locate_hashed(std::size_t h, P pred) const {
		if (idx_.empty()) {
			for (std::size_t j = 0; j < nodes_.size(); j++)
				if (nodes_[j].h == h && nodes_[j].live && pred(KeyOf()(nodes_[j].v))) return j;
			return npos;
		}
		const std::uint32_t *idx = idx_.data();
		const std::size_t mask = idx_.size() - 1;
		for (std::size_t i = slot(h);; i = (i + 1) & mask) {
			std::uint32_t s = idx[i];
			if (s < DEL) { if (nodes_[s].h == h && pred(KeyOf()(nodes_[s].v))) return s; }
			else if (s == EMPTY) return npos;
		}
	}
	template <class P> const_iterator find_hashed(std::size_t h, P pred) const { std::size_t f = locate_hashed(h, pred); return const_iterator(this, f == npos ? nodes_.size() : f); }
	template <class P> iterator find_hashed(std::size_t h, P pred) { std::size_t f = locate_hashed(h, pred); return iterator(this, f == npos ? nodes_.size() : f); }
	// Look-ups of a loop that never changes the table: one byte per place of the hash says "no key hashes here", so most look-ups of a missing key end after one load.
	// The bytes are made once as many look-ups as pay for them went by; until then every place says "maybe".
	class View {
		struct Places { const std::uint8_t *at; std::uint64_t shift; }; // (returned in registers: the view itself stays in registers too)
		static constexpr std::uint8_t all[2] = {1, 1};
		const OrdTable *t_;
		Places p_;
		std::size_t left_; // look-ups before the bytes are made; 0: they are made
		static std::size_t place(std::size_t h, std::uint64_t shift) { return (std::size_t)(((std::uint64_t)h * 0x9E3779B97F4A7C15ull) >> shift); }
		static __attribute__((noinline)) Places made(const OrdTable *t) {
			unsigned bits = 6;
			while (((std::size_t)1 << bits) < t->nodes_.size() * 16) bits++;
			auto *at = new (std::nothrow) std::uint8_t[(std::size_t)1 << bits]();
			if (!at) return {all, 63};
			for (auto &x : t->nodes_) at[place(x.h, 64 - bits)] = 1; // (a deleted entry only costs a look-up)
			return {at, 64 - bits};
		}

	  public:
		explicit View(const OrdTable *t) : t_(t), p_{all, 63}, left_(t->nodes_.size() <= 65536 ? t->nodes_.size() + 32 : npos) {}
		View(const View &) = delete;
		~View() { if (p_.shift != 63) delete[] p_.at; }
		template <class K> __attribute__((always_inline)) bool has(const K &k) {
			const std::size_t h = t_->hash_(k);
			if (__builtin_expect(!p_.at[place(h, p_.shift)], 1)) return false;
			if (left_ && !--left_) p_ = made(t_);
			return t_->locate(k, h) != npos;
		}
	};
	View view() const { return View(this); }
	template <class K> std::size_t count(const K &k) const { return locate(k, hash_(k)) != npos; }
	template <class K> bool contains(const K &k) const { return locate(k, hash_(k)) != npos; }
	template <class K> std::size_t erase(const K &k) {
		std::size_t at = 0, f = locate(k, hash_(k), &at); // 0: a small table has no index, and an unset `at` handed to kill is undefined (clang then drops the whole small-table branch)
		if (f == npos) return 0;
		kill(f, at);
		return 1;
	}
	iterator erase(const_iterator it) {
		std::size_t f = it.i_, at = 0;
		if (!idx_.empty()) {
			std::size_t mask = idx_.size() - 1;
			for (at = slot(nodes_[f].h);; at = (at + 1) & mask)
				if (idx_[at] == f) break;
		}
		kill(f, at);
		iterator r(this, f);
		r.skip();
		return r;
	}
	iterator erase(iterator it) { return erase(const_iterator(it)); }
	bool operator==(const OrdTable &o) const { // same keys (and values), any order
		if (live_ != o.live_) return false;
		for (auto &x : *this) {
			auto f = o.find(KeyOf()(x));
			if (f == o.end() || !same(x, *f)) return false;
		}
		return true;
	}
	bool operator!=(const OrdTable &o) const { return !(*this == o); }

  private:
	void kill(std::size_t f, std::size_t at) {
		if (!idx_.empty()) { // the slot becomes free: a later entry of the run that cannot be found past it moves into it (a marker left there would make every look-up of a missing key longer)
			std::size_t mask = idx_.size() - 1;
			for (std::size_t j = (at + 1) & mask; idx_[j] != EMPTY; j = (j + 1) & mask)
				if (idx_[j] == DEL || ((j - slot(nodes_[idx_[j]].h)) & mask) >= ((j - at) & mask)) { idx_[at] = idx_[j]; at = j; }
			idx_[at] = EMPTY;
		}
		T dying = std::move(nodes_[f].v); // freed last: a destructor may be user code that changes this table
		nodes_[f].v = T();
		nodes_[f].live = false;
		live_--;
	}
	template <class X> static bool same(const X &a, const X &b) { return a == b; }
};

template <class K> struct OrdIdent { const K &operator()(const K &k) const { return k; } };
template <class P> struct OrdFirst { const typename P::first_type &operator()(const P &p) const { return p.first; } };

template <class K, class V, class H = std::hash<K>, class E = std::equal_to<K>> class OrdMap : public OrdTable<std::pair<K, V>, OrdFirst<std::pair<K, V>>, H, E> {
	using B = OrdTable<std::pair<K, V>, OrdFirst<std::pair<K, V>>, H, E>;

  public:
	using key_type = K;
	using mapped_type = V;
	using value_type = std::pair<K, V>;
	using iterator = typename B::iterator;
	OrdMap() {}
	OrdMap(std::initializer_list<value_type> l) { for (auto &x : l) insert(x); }
	template <class It> OrdMap(It a, It b) { for (; a != b; ++a) insert(*a); }
	std::pair<iterator, bool> insert(const value_type &x) { auto r = this->put(x.first, x.first, x.second); return {iterator(this, r.first), r.second}; }
	std::pair<iterator, bool> insert(value_type &&x) { auto r = this->put(x.first, std::move(x.first), std::move(x.second)); return {iterator(this, r.first), r.second}; }
	template <class P, class = typename std::enable_if<std::is_constructible<value_type, P &&>::value && !std::is_same<typename std::decay<P>::type, value_type>::value>::type>
	std::pair<iterator, bool> insert(P &&x) { return insert(value_type(std::forward<P>(x))); }
	template <class It> void insert(It a, It b) { for (; a != b; ++a) insert(*a); }
	template <class A, class Bv> std::pair<iterator, bool> emplace(A &&k, Bv &&v) { return insert(value_type(std::forward<A>(k), std::forward<Bv>(v))); }
	template <class A> std::pair<iterator, bool> try_emplace(A &&k) { auto r = this->put(k, std::forward<A>(k), V()); return {iterator(this, r.first), r.second}; }
	template <class A, class Bv> std::pair<iterator, bool> insert_or_assign(A &&k, Bv &&v) {
		auto r = this->put(k, std::forward<A>(k), std::forward<Bv>(v));
		if (!r.second) this->nodes_[r.first].v.second = std::forward<Bv>(v);
		return {iterator(this, r.first), r.second};
	}
	// d[k] = v; k may lie in the table: a new entry copies it before the entries move
	void set(const K &k, V &&v) {
		std::size_t h = this->hash_(k), f = this->locate(k, h);
		if (f != this->npos) { this->nodes_[f].v.second = std::move(v); return; }
		K own(k);
		this->add_new(h, std::move(own), std::move(v));
	}
	// a key that is not a K (a one-char view): looked up by its hash and a predicate; `mk` makes the K only when the entry is new
	template <class P, class MK> V &slot_hashed(std::size_t h, P pred, MK mk) {
		std::size_t f = this->locate_hashed(h, pred);
		if (f == this->npos) f = this->add_new(h, mk(), V());
		return this->nodes_[f].v.second;
	}
	V &operator[](const K &k) { return this->nodes_[this->put(k, k, V()).first].v.second; }
	// operator[] for a key that must be replaced by an owned copy (own(k)) when the entry is new and shared(k): one hash, no second lookup
	template <class S, class O> V &slot(const K &k, S shared, O own) {
		bool sh = shared(k); // before put: put adds a holder
		auto r = this->put(k, k, V());
		auto &n = this->nodes_[r.first].v;
		if (r.second && sh) n.first = own(k);
		return n.second;
	}
	V &operator[](K &&k) { return this->nodes_[this->put(k, std::move(k), V()).first].v.second; }
	V &at(const K &k) {
		auto f = this->find(k);
		if (f == this->end()) throw std::out_of_range("OrdMap::at");
		return f->second;
	}
	const V &at(const K &k) const {
		auto f = this->find(k);
		if (f == this->end()) throw std::out_of_range("OrdMap::at");
		return f->second;
	}
};

template <class K, class H = std::hash<K>, class E = std::equal_to<K>> class OrdSet : public OrdTable<K, OrdIdent<K>, H, E> {
	using B = OrdTable<K, OrdIdent<K>, H, E>;

  public:
	using key_type = K;
	using iterator = typename B::iterator;
	OrdSet() {}
	OrdSet(std::initializer_list<K> l) { for (auto &x : l) insert(x); }
	template <class It> OrdSet(It a, It b) { for (; a != b; ++a) insert(*a); }
	std::pair<iterator, bool> insert(const K &x) { auto r = this->put(x, x); return {iterator(this, r.first), r.second}; }
	std::pair<iterator, bool> insert(K &&x) { auto r = this->put(x, std::move(x)); return {iterator(this, r.first), r.second}; }
	template <class It> void insert(It a, It b) { for (; a != b; ++a) insert(*a); }
	template <class A> std::pair<iterator, bool> emplace(A &&x) { return insert(K(std::forward<A>(x))); }
};
