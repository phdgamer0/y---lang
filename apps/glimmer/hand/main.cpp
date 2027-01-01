// Hand-written C++17 version of apps/glimmer/src/*.ymm: the same ray tracer (spheres, planes, triangles, a tree of boxes, shadow rays,
// mirror bounces with a noise stream per pixel), a thread per core taking rows from a shared counter (the y-- program spawns a task per
// row, and its native runtime starts hardware_concurrency workers), the same text preview and the same SHA-256 of the picture.
// Not done: the optional FILE.png (Raylib); the line "written: ..." is missing when it is given. stderr: "drawn: T s" as in the program.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct Error : std::runtime_error {
	using std::runtime_error::runtime_error;
};
struct Usage : Error {
	using Error::Error;
};

struct Vec {
	double x, y, z;
	Vec operator+(const Vec &o) const { return {x + o.x, y + o.y, z + o.z}; }
	Vec operator-(const Vec &o) const { return {x - o.x, y - o.y, z - o.z}; }
	Vec operator*(double k) const { return {x * k, y * k, z * k}; }
	Vec mix(const Vec &o) const { return {x * o.x, y * o.y, z * o.z}; }
	double dot(const Vec &o) const { return x * o.x + y * o.y + z * o.z; }
	Vec cross(const Vec &o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
	double size() const { return std::sqrt(dot(*this)); }
	Vec unit() const {
		double s = size();
		if (s == 0.0) throw Error("a direction of length 0");
		return *this * (1.0 / s);
	}
	Vec mirrored(const Vec &n) const { return *this - n * (2.0 * dot(n)); }
};

struct Turn {
	double m[3][3];
	Turn(double ax, double ay, double az) {
		double cx = std::cos(ax * M_PI / 180.0), sx = std::sin(ax * M_PI / 180.0);
		double cy = std::cos(ay * M_PI / 180.0), sy = std::sin(ay * M_PI / 180.0);
		double cz = std::cos(az * M_PI / 180.0), sz = std::sin(az * M_PI / 180.0);
		double t[3][3] = {{cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx}, {sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx}, {-sy, cy * sx, cy * cx}};
		std::memcpy(m, t, sizeof m);
	}
	Vec apply(const Vec &v) const {
		double in[3] = {v.x, v.y, v.z}, out[3] = {0.0, 0.0, 0.0};
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++) out[i] += m[i][j] * in[j];
		return {out[0], out[1], out[2]};
	}
};

// a small random stream: xorshift64, its own state per pixel
struct Noise {
	uint64_t state;
	explicit Noise(int64_t seed) : state((uint64_t)(seed + 1) * 0x9E3779B97F4A7C15ull) {}
	double next() {
		state ^= state >> 12;
		state ^= state << 25;
		state ^= state >> 27;
		return (double)(int64_t)(state >> 32) / 4294967296.0;
	}
	Vec point() {
		for (;;) {
			double a = 2.0 * next() - 1.0;
			double b = 2.0 * next() - 1.0;
			double c = 2.0 * next() - 1.0;
			Vec v{a, b, c};
			if (v.dot(v) < 1.0) return v;
		}
	}
};

constexpr double NEAR = 0.0001;
struct Ray {
	Vec start, way;
	Vec at(double t) const { return start + way * t; }
};
struct Material {
	std::string name;
	Vec color;
	double shine, glow;
	bool checker;
	Vec color_at(const Vec &p) const {
		if (!checker) return color;
		return std::fmod(std::floor(p.x) + std::floor(p.z), 2.0) == 0.0 ? color : color * 0.2;
	}
};
struct Hit {
	double t;
	Vec point, normal;
	const Material *material;
};
struct Box {
	Vec low, high;
	Box operator+(const Box &o) const {
		return {{std::min(low.x, o.low.x), std::min(low.y, o.low.y), std::min(low.z, o.low.z)}, {std::max(high.x, o.high.x), std::max(high.y, o.high.y), std::max(high.z, o.high.z)}};
	}
	Vec middle() const { return (low + high) * 0.5; }
	bool met(const Ray &r, double most) const {
		double from_t = NEAR, to_t = most;
		const double s[3] = {r.start.x, r.start.y, r.start.z}, w[3] = {r.way.x, r.way.y, r.way.z}, lo[3] = {low.x, low.y, low.z}, hi[3] = {high.x, high.y, high.z};
		for (int axis = 0; axis < 3; axis++) {
			if (std::fabs(w[axis]) < 0.000000001) {
				if (s[axis] < lo[axis] || s[axis] > hi[axis]) return false;
				continue;
			}
			double a = (lo[axis] - s[axis]) / w[axis];
			double b = (hi[axis] - s[axis]) / w[axis];
			from_t = std::max(from_t, std::min(a, b));
			to_t = std::min(to_t, std::max(a, b));
			if (from_t > to_t) return false;
		}
		return true;
	}
};

struct Shape {
	const Material *material;
	explicit Shape(const Material *m) : material(m) {}
	virtual ~Shape() = default;
	virtual double distance(const Ray &r, double most) const = 0; // or -1.0 for a miss; hit_at then builds the hit for that distance
	virtual Hit hit_at(const Ray &r, double t) const = 0;
	virtual std::optional<Box> box() const { return std::nullopt; }
};
struct Sphere : Shape {
	Vec center;
	double radius;
	Sphere(Vec c, double r, const Material *m) : Shape(m), center(c), radius(r) {}
	double distance(const Ray &r, double most) const override {
		Vec to = r.start - center;
		double b = to.dot(r.way);
		double d = b * b - to.dot(to) + radius * radius;
		if (d < 0.0) return -1.0;
		double root = std::sqrt(d);
		double t = -b - root > NEAR ? -b - root : -b + root;
		if (t <= NEAR || t >= most) return -1.0;
		return t;
	}
	Hit hit_at(const Ray &r, double t) const override {
		Vec p = r.at(t);
		return {t, p, (p - center) * (1.0 / radius), material};
	}
	std::optional<Box> box() const override {
		Vec r{radius, radius, radius};
		return Box{center - r, center + r};
	}
};
struct Plane : Shape {
	Vec point, normal;
	Plane(Vec p, Vec n, const Material *m) : Shape(m), point(p), normal(n.unit()) {}
	double distance(const Ray &r, double most) const override {
		double down = normal.dot(r.way);
		if (std::fabs(down) < 0.000001) return -1.0;
		double t = normal.dot(point - r.start) / down;
		if (t <= NEAR || t >= most) return -1.0;
		return t;
	}
	Hit hit_at(const Ray &r, double t) const override { return {t, r.at(t), normal.dot(r.way) < 0.0 ? normal : normal * -1.0, material}; }
};
struct Triangle : Shape {
	Vec a, ab, ac, normal;
	Triangle(Vec a_, Vec b, Vec c, const Material *m) : Shape(m), a(a_), ab(b - a_), ac(c - a_), normal(ab.cross(ac).unit()) {}
	double distance(const Ray &r, double most) const override {
		Vec p = r.way.cross(ac);
		double det = ab.dot(p);
		if (std::fabs(det) < 0.000000001) return -1.0;
		Vec s = r.start - a;
		double u = s.dot(p) / det;
		if (u < 0.0 || u > 1.0) return -1.0;
		Vec q = s.cross(ab);
		double v = r.way.dot(q) / det;
		if (v < 0.0 || u + v > 1.0) return -1.0;
		double t = ac.dot(q) / det;
		if (t <= NEAR || t >= most) return -1.0;
		return t;
	}
	Hit hit_at(const Ray &r, double t) const override { return {t, r.at(t), normal.dot(r.way) < 0.0 ? normal : normal * -1.0, material}; }
	std::optional<Box> box() const override {
		Vec e{NEAR, NEAR, NEAR};
		Box b = Box{a, a} + Box{a + ab, a + ab} + Box{a + ac, a + ac};
		return Box{b.low - e, b.high + e};
	}
};
// either two halves or a few shapes
struct Tree {
	Box bounds;
	std::vector<const Shape *> leaves;
	std::vector<std::unique_ptr<Tree>> halves;
	Tree(const std::vector<const Shape *> &shapes, const std::vector<Box> &boxes, int depth = 0) : bounds(boxes[0]) {
		for (const Box &b : boxes) bounds = bounds + b;
		if (shapes.size() <= 3 || depth > 20) {
			leaves = shapes;
			return;
		}
		int axis = depth % 3;
		std::vector<double> middles;
		for (const Box &b : boxes) {
			Vec m = b.middle();
			middles.push_back(axis == 0 ? m.x : axis == 1 ? m.y : m.z);
		}
		std::vector<size_t> order(shapes.size());
		for (size_t i = 0; i < order.size(); i++) order[i] = i;
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return middles[a] < middles[b]; });
		size_t half = order.size() / 2;
		for (auto [from, to] : {std::pair<size_t, size_t>{0, half}, {half, order.size()}}) {
			std::vector<const Shape *> ss;
			std::vector<Box> bs;
			for (size_t k = from; k < to; k++) ss.push_back(shapes[order[k]]), bs.push_back(boxes[order[k]]);
			halves.push_back(std::make_unique<Tree>(ss, bs, depth + 1));
		}
	}
	int count() const {
		int n = 1;
		for (const auto &h : halves) n += h->count();
		return n;
	}
};

// the tree of boxes in the order a walk visits them: the first half of node n is n + 1; a box the ray misses is left by going to `after` (no recursion)
struct Flat {
	struct Node {
		Box box;
		size_t first, last, after;
	};
	std::vector<Node> nodes;
	std::vector<const Shape *> shapes;
	explicit Flat(const Tree &root) { add(root); }
	bool nearest(const Ray &r, double most, Hit &best) const {
		double near_t = most;
		const Shape *s = nullptr;
		for (size_t at = 0; at < nodes.size();) {
			const Node &n = nodes[at];
			if (!n.box.met(r, near_t)) { at = n.after; continue; }
			for (size_t i = n.first; i < n.last; i++) {
				double d = shapes[i]->distance(r, near_t);
				if (!(d < 0.0)) s = shapes[i], near_t = d;
			}
			at++;
		}
		if (!s) return false;
		best = s->hit_at(r, near_t);
		return true;
	}
	bool blocked(const Ray &r, double most) const {
		for (size_t at = 0; at < nodes.size();) {
			const Node &n = nodes[at];
			if (!n.box.met(r, most)) { at = n.after; continue; }
			for (size_t i = n.first; i < n.last; i++) if (!(shapes[i]->distance(r, most) < 0.0)) return true;
			at++;
		}
		return false;
	}

private:
	void add(const Tree &t) {
		const size_t at = nodes.size();
		nodes.push_back({t.bounds, shapes.size(), 0, 0});
		shapes.insert(shapes.end(), t.leaves.begin(), t.leaves.end());
		nodes[at].last = shapes.size();
		for (const auto &h : t.halves) add(*h);
		nodes[at].after = nodes.size();
	}
};

struct Light {
	Vec at;
	double power;
};

[[noreturn]] static void scene_error(const std::string &what, int line) { throw Error("line " + std::to_string(line) + ": " + what); }

static double num(const std::vector<std::string> &a, size_t i, int line) {
	if (i >= a.size()) scene_error("a number is missing", line);
	const char *s = a[i].c_str();
	char *end;
	double v = std::strtod(s, &end);
	if (a[i].empty() || *end) scene_error("'" + a[i] + "' is not a number", line);
	return v;
}
static Vec vec(const std::vector<std::string> &a, size_t i, int line) {
	double x = num(a, i, line);
	double y = num(a, i + 1, line);
	double z = num(a, i + 2, line);
	return {x, y, z};
}
static int level(double v) { return (int)(255.0 * std::pow(std::max(0.0, std::min(1.0, v)), 0.45) + 0.5); }

static std::vector<std::string> split(const std::string &s, char sep) {
	std::vector<std::string> out;
	size_t a = 0;
	for (;;) {
		size_t b = s.find(sep, a);
		out.push_back(s.substr(a, b == std::string::npos ? b : b - a));
		if (b == std::string::npos) return out;
		a = b + 1;
	}
}

class Scene {
public:
	Vec eye{0.0, 1.0, -5.0}, sky{0.4, 0.6, 0.9};
	Turn turn{0.0, 0.0, 0.0};
	double zoom = 1.5;
	int depth = 4;
	std::vector<Light> lights;
	std::unordered_map<std::string, std::unique_ptr<Material>> materials;
	std::vector<std::unique_ptr<Shape>> owned;
	std::vector<const Shape *> open, shapes;
	std::unique_ptr<Tree> tree;
	std::unique_ptr<Flat> flat;

	explicit Scene(const std::string &text) {
		int i = 0;
		for (const std::string &line : split(text, '\n')) {
			i++;
			std::vector<std::string> words;
			for (const std::string &w : split(split(line, '~')[0], ' '))
				if (!w.empty()) words.push_back(w);
			if (!words.empty()) read(words[0], std::vector<std::string>(words.begin() + 1, words.end()), i);
		}
		std::vector<Box> boxes;
		for (const Shape *s : shapes)
			if (auto b = s->box()) boxes.push_back(*b);
		if (!boxes.empty()) tree = std::make_unique<Tree>(shapes, boxes), flat = std::make_unique<Flat>(*tree);
	}
	bool first_hit(const Ray &r, double most, Hit &best) const {
		double near_t = most;
		const Shape *plane = nullptr;
		for (const Shape *s : open) {
			double d = s->distance(r, near_t);
			if (!(d < 0.0)) plane = s, near_t = d;
		}
		if (flat && flat->nearest(r, near_t, best)) return true;
		if (plane) best = plane->hit_at(r, near_t);
		return plane != nullptr;
	}
	// is there anything between the ray's start and the distance `far_t`?
	bool blocked(const Ray &r, double far_t) const {
		for (const Shape *s : open) if (!(s->distance(r, far_t) < 0.0)) return true;
		return flat && flat->blocked(r, far_t);
	}
	Vec color(const Ray &r, int left, Noise &noise) const {
		Hit h;
		if (!first_hit(r, 1000000.0, h)) return sky * (0.5 + 0.5 * std::max(0.0, r.way.y));
		const Material &m = *h.material;
		Vec base = m.color_at(h.point);
		Vec sum_of = base * (0.1 + m.glow);
		for (const Light &l : lights) {
			Vec to = l.at - h.point;
			double far_t = to.size();
			Vec way = to * (1.0 / far_t);
			double slope = h.normal.dot(way);
			if (slope <= 0.0 || blocked(Ray{h.point, way}, far_t)) continue;
			sum_of = sum_of + base * (slope * l.power * (1.0 - m.shine)) + Vec{1.0, 1.0, 1.0} * (std::pow(std::max(0.0, r.way.mirrored(h.normal).dot(way)), 40.0) * m.shine);
		}
		if (left > 0 && m.shine > 0.0) {
			Vec way = (r.way.mirrored(h.normal) + noise.point() * (0.1 * (1.0 - m.shine))).unit();
			sum_of = sum_of * (1.0 - 0.8 * m.shine) + color(Ray{h.point, way}, left - 1, noise).mix(base) * (0.8 * m.shine);
		}
		return sum_of;
	}
	// one row of the picture as 24 bit colours
	std::vector<int64_t> row(int y, int width, int height, int samples) const {
		std::vector<int64_t> out;
		out.reserve(width);
		for (int x = 0; x < width; x++) {
			Noise noise((int64_t)y * width + x);
			Vec c{0.0, 0.0, 0.0};
			for (int s = 0; s < samples; s++) {
				double jx = samples > 1 ? noise.next() : 0.5;
				double dx = (x + jx - width / 2.0) / height;
				double jy = samples > 1 ? noise.next() : 0.5;
				double dy = (height / 2.0 - y - jy) / height;
				c = c + color(Ray{eye, turn.apply(Vec{dx, dy, zoom}).unit()}, depth, noise);
			}
			c = c * (1.0 / samples);
			out.push_back((int64_t)level(c.x) * 65536 + level(c.y) * 256 + level(c.z));
		}
		return out;
	}

private:
	const Material *material(const std::vector<std::string> &a, size_t i, int line) const {
		auto it = i < a.size() ? materials.find(a[i]) : materials.end();
		if (it == materials.end()) scene_error("unknown material '" + (i < a.size() ? a[i] : "") + "'", line);
		return it->second.get();
	}
	void add(Shape *s, bool is_open) {
		owned.emplace_back(s);
		(is_open ? open : shapes).push_back(s);
	}
	void read(const std::string &what, const std::vector<std::string> &a, int line) {
		if (what == "camera") {
			eye = vec(a, 0, line);
			double ax = num(a, 3, line), ay = num(a, 4, line), az = num(a, 5, line);
			turn = Turn(ax, ay, az);
			zoom = num(a, 6, line);
		} else if (what == "sky") sky = vec(a, 0, line);
		else if (what == "depth") depth = (int)num(a, 0, line);
		else if (what == "light") {
			Vec at = vec(a, 0, line);
			lights.push_back({at, num(a, 3, line)});
		} else if (what == "material") {
			if (a.size() < 5) scene_error("material NAME R G B SHINE [glow N] [checker]", line);
			Vec c = vec(a, 1, line);
			double shine = num(a, 4, line);
			auto g = std::find(a.begin(), a.end(), "glow");
			double glow = g != a.end() ? num(a, (g - a.begin()) + 1, line) : 0.0;
			bool checker = std::find(a.begin(), a.end(), "checker") != a.end();
			materials[a[0]] = std::make_unique<Material>(Material{a[0], c, shine, glow, checker});
		} else if (what == "sphere") {
			Vec c = vec(a, 0, line);
			double r = num(a, 3, line);
			add(new Sphere(c, r, material(a, 4, line)), false);
		} else if (what == "plane") {
			Vec p = vec(a, 0, line);
			Vec n = vec(a, 3, line);
			const Material *m = material(a, 6, line);
			add(new Plane(p, n, m), true);
		} else if (what == "triangle") {
			Vec p = vec(a, 0, line);
			Vec q = vec(a, 3, line);
			Vec r = vec(a, 6, line);
			add(new Triangle(p, q, r, material(a, 9, line)), false);
		} else if (what == "ring") { // ring X Y Z RADIUS COUNT SIZE MATERIAL
			Vec middle = vec(a, 0, line);
			int n = (int)num(a, 4, line);
			for (int i = 0; i < n; i++) {
				Vec off = Turn(0.0, 360.0 * i / n, 0.0).apply(Vec{num(a, 3, line), 0.0, 0.0});
				double r = num(a, 5, line);
				add(new Sphere(middle + off, r, material(a, 6, line)), false);
			}
		} else scene_error("unknown word '" + what + "'", line);
	}
};

// ---- SHA-256
static std::string sha256_hex(const std::string &data) {
	static const uint32_t K[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	std::string msg = data;
	uint64_t bits = (uint64_t)data.size() * 8;
	msg += (char)0x80;
	while (msg.size() % 64 != 56) msg += (char)0;
	for (int i = 7; i >= 0; i--) msg += (char)(bits >> (8 * i));
	auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
	for (size_t off = 0; off < msg.size(); off += 64) {
		uint32_t w[64];
		for (int i = 0; i < 16; i++) w[i] = (uint32_t)(uint8_t)msg[off + 4 * i] << 24 | (uint32_t)(uint8_t)msg[off + 4 * i + 1] << 16 | (uint32_t)(uint8_t)msg[off + 4 * i + 2] << 8 | (uint8_t)msg[off + 4 * i + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
			uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
			hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
		}
		h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
	}
	char buf[65];
	for (int i = 0; i < 8; i++) std::snprintf(buf + 8 * i, 9, "%08x", h[i]);
	return buf;
}

static int64_t to_int(const std::string &s) {
	size_t i = (!s.empty() && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
	bool ok = i < s.size();
	for (size_t j = i; j < s.size(); j++) ok = ok && s[j] >= '0' && s[j] <= '9';
	if (!ok) throw Error("Invalid literal for int(): '" + s + "'");
	return std::stoll(s);
}

// light to dark letters, one for every 2 x 4 pixels
static std::string preview(const std::vector<std::vector<int64_t>> &rows) {
	std::string out;
	bool first = true;
	for (int y = 0; y < (int)rows.size() - 3; y += 4) {
		std::string line;
		for (int x = 0; x < (int)rows[0].size() - 1; x += 2) {
			int64_t c = rows[y][x];
			line += " .:-=+*#%@"[((c >> 16) + 2 * ((c >> 8) & 255) + (c & 255)) * 10 / 1024];
		}
		line.erase(line.find_last_not_of(" \t\n\r\f\v") + 1);
		out += (first ? "" : "\n") + line;
		first = false;
	}
	return out;
}

static void draw(const std::vector<std::string> &argv) {
	std::ifstream f(argv[0]);
	if (!f) throw Error("Cannot find or open file: " + argv[0]);
	std::stringstream ss;
	ss << f.rdbuf();
	Scene scene(ss.str());
	int64_t width = to_int(argv[1]), height = to_int(argv[2]), samples = to_int(argv[3]);
	if (width < 2 || height < 4 || samples < 1 || width * height * samples > 50000000) throw Usage("the size is not allowed");
	auto t0 = std::chrono::steady_clock::now();
	std::vector<std::vector<int64_t>> rows(height);
	std::atomic<int> next_row{0};
	auto work = [&] {
		for (int y; (y = next_row++) < height;) rows[y] = scene.row(y, (int)width, (int)height, (int)samples);
	};
	std::vector<std::thread> pool;
	unsigned n = std::max(1u, std::thread::hardware_concurrency());
	for (unsigned i = 0; i < n; i++) pool.emplace_back(work);
	for (auto &t : pool) t.join();
	std::fprintf(stderr, "drawn: %.3f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	std::cout << preview(rows) << "\n";
	std::string all;
	for (size_t y = 0; y < rows.size(); y++) {
		if (y) all += "\n";
		all += "[";
		for (size_t x = 0; x < rows[y].size(); x++) all += (x ? ", " : "") + std::to_string(rows[y][x]);
		all += "]";
	}
	std::cout << scene.shapes.size() << " shapes in " << (scene.tree ? scene.tree->count() : 0) << " boxes, picture " << sha256_hex(all).substr(0, 16) << "\n";
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	std::vector<std::string> args(argv + 1, argv + argc);
	int status = 0;
	try {
		if (args.size() < 4 || args.size() > 5) throw Usage("glimmer SCENE WIDTH HEIGHT SAMPLES [FILE.png]");
		draw(args);
	} catch (const Usage &e) {
		std::cout.flush();
		std::cerr << "usage: " << e.what() << "\n";
		status = 2;
	} catch (const Error &e) {
		std::cout.flush();
		std::cerr << "glimmer: " << e.what() << "\n";
		status = 1;
	}
	return status;
}
