#include <cstdio>
#include <memory>
#include <vector>
struct Particle {
	double x, y, vx, vy;
	explicit Particle(long long i) {
		x = i * 0.5; y = i * 0.25; vx = 1.0 + i * 0.001; vy = 0.5 - i * 0.0005;
	}
	void step(double dt) {
		x += vx * dt;
		y += vy * dt;
		if (x > 100.0) vx = -vx;
		if (y > 100.0 || y < 0.0) vy = -vy;
	}
};
int main() {
	std::vector<std::unique_ptr<Particle>> ps;
	for (long long i = 0; i < 500; i++) ps.push_back(std::make_unique<Particle>(i));
	for (int s = 0; s < 300000; s++)
		for (auto &p : ps) p->step(0.01);
	double t = 0.0;
	for (auto &p : ps) t += p->x + p->y;
	printf("%lld\n", (long long)(t * 1000.0));
	return 0;
}
