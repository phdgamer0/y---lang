// Makes the heavy script of the benchmark: an autopilot that walks the snake to the food on a wrapping board without biting itself
// (keeps its heading when that is among the best, otherwise takes the move that gets closest to the food on the torus; never a U-turn).
// It plays the real rules of hand/main.cpp.
// usage: gen_script W H SEED TICKS > script      (heavy.txt: 400 400 7 200000;  run it with `--wrap --quiet --size 400x400 heavy.txt`)
#define main hand_main
#include "main.cpp"
#undef main
int main(int argc, char **argv) {
	Options o; o.w = atoi(argv[1]); o.h = atoi(argv[2]); o.seed = atoll(argv[3]); o.wrap = true; o.quiet = true;
	long ticks = atol(argv[4]);
	Snake g(o);
	std::string out;
	const char L[4] = {'u', 'r', 'd', 'l'};
	const int turns[3] = {0, 1, 3}; // straight, right, left
	for (long t = 0; t < ticks; t++) {
		int best = -1; int64_t bd = 0;
		const Point head = g.body.back();
		for (int k = 0; k < 3; k++) {
			int d = (g.heading + turns[k]) % 4;
			int64_t nx = (head.x + STEP_X[d] + o.w) % o.w, ny = (head.y + STEP_Y[d] + o.h) % o.h;
			if (g.occupied[ny * o.w + nx]) continue;
			int64_t dx = std::abs(nx - g.food.x), dy = std::abs(ny - g.food.y);
			int64_t dist = std::min(dx, o.w - dx) + std::min(dy, o.h - dy);
			if (best < 0 || dist < bd) { best = d; bd = dist; }
		}
		if (best < 0) break;
		out += best == g.heading ? '.' : L[best];
		g.turn(L[best]); g.tick();
		if (out.size() % 100 == 0) out += '\n';
	}
	std::fwrite(out.data(), 1, out.size(), stdout);
	std::fputc('\n', stdout);
}
