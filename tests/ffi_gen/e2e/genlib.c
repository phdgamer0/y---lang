/* The library behind genlib.h. */
#include "genlib.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

struct gl_counter { int32_t value; };

EXPORT int32_t gl_add(int32_t a, int32_t b) { return a + b; }
EXPORT double gl_scale(double v, float k) { return v * k; }
EXPORT const char *gl_name(void) { return "genlib"; }
EXPORT size_t gl_count(const char *text, char ch) { size_t n = 0; for (; *text; text++) if (*text == ch) n++; return n; }
EXPORT bool gl_is_even(int32_t n) { return n % 2 == 0; }
EXPORT int32_t gl_divmod(int32_t a, int32_t b, int32_t *rem) { *rem = a % b; return a / b; }
EXPORT gl_color gl_next_color(gl_color c) { return c == GL_RED ? GL_GREEN : c == GL_GREEN ? GL_BLUE : GL_RED; }
EXPORT gl_counter *gl_counter_new(int32_t start) { gl_counter *c = (gl_counter *)malloc(sizeof *c); c->value = start; return c; }
EXPORT int32_t gl_counter_add(gl_counter *c, int32_t d) { c->value += d; return c->value; }
EXPORT void gl_counter_free(gl_counter *c) { free(c); }

EXPORT gl_vec2 gl_vadd(gl_vec2 a, gl_vec2 b) { gl_vec2 r = {a.x + b.x, a.y + b.y}; return r; }
EXPORT float gl_vlen2(const gl_vec2 *v) { return v->x * v->x + v->y * v->y; }
EXPORT void gl_vscale(gl_vec2 *v, float k) { v->x *= k; v->y *= k; }
EXPORT int32_t gl_sum(const int32_t *xs, size_t n) { int32_t s = 0; for (size_t i = 0; i < n; i++) s += xs[i]; return s; }
EXPORT int32_t gl_apply(int32_t (*f)(int32_t), int32_t x) { return f(f(x)); }
EXPORT int32_t gl_sum_var(int32_t n, ...) { va_list ap; va_start(ap, n); int32_t s = 0; for (int32_t i = 0; i < n; i++) s += va_arg(ap, int32_t); va_end(ap); return s; }
