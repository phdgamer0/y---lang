#include <cstdio>
#include <vector>
static double dot(const std::vector<double>& a, const std::vector<double>& b) { double s = 0.0; for (size_t i = 0; i < a.size(); i++) s += a[i] * b[i]; return s; }
static void axpy(double alpha, std::vector<double>& x, const std::vector<double>& y) { for (size_t i = 0; i < x.size(); i++) x[i] = alpha * x[i] + y[i]; }
int main() { std::vector<double> a, b; for (long long i = 0; i < 1000000; i++) { a.push_back(i * 0.5); b.push_back(1.0 / (i + 1)); }
  double total = 0.0; for (int r = 0; r < 20; r++) { total += dot(a, b); axpy(0.999, a, b); } printf("%.17g\n", total); }
