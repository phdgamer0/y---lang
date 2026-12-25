/* A small C library for the FFI tests (tests/ffi/run.sh builds it as libffitest.so / .dylib / ffitest.dll). Plain C ABI, no y-- headers. */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

/* scalars: every fixed-width type and bool */
EXPORT int8_t ft_i8(int8_t a) { return (int8_t)(a + 1); }
EXPORT int16_t ft_i16(int16_t a) { return (int16_t)(a + 1); }
EXPORT int32_t ft_i32(int32_t a) { return a + 1; }
EXPORT int64_t ft_i64(int64_t a) { return a + 1; }
EXPORT uint8_t ft_u8(uint8_t a) { return (uint8_t)(a + 1); }
EXPORT uint16_t ft_u16(uint16_t a) { return (uint16_t)(a + 1); }
EXPORT uint32_t ft_u32(uint32_t a) { return a + 1; }
EXPORT uint64_t ft_u64(uint64_t a) { return a + 1; }
EXPORT float ft_f32(float a) { return a * 2.0f; }
EXPORT double ft_f64(double a, double b) { return a + b; }
EXPORT bool ft_not(bool a) { return !a; }
EXPORT int32_t ft_mix(int8_t a, double b, uint16_t c, float d, int64_t e) { return (int32_t)(a + (int)b + c + (int)d + (int)e); }
EXPORT uint64_t ft_u64_max(void) { return 18446744073709551615ULL; }
EXPORT int64_t ft_i64_min(void) { return INT64_MIN; }
EXPORT long ft_long(long a) { return a * 2; }
EXPORT size_t ft_size(size_t a) { return a + 1; }

/* strings */
EXPORT const char *ft_greeting(void) { return "hello from C"; }
EXPORT const char *ft_null_str(void) { return NULL; }
EXPORT const char *ft_bad_utf8(void) { return "ab\xff" "cd"; }
EXPORT size_t ft_strlen(const char *s) { return s ? strlen(s) : 0; }
EXPORT const char *ft_maybe(const char *s) { return s; }
EXPORT char *ft_dup_upper(const char *s) {
	size_t n = strlen(s);
	char *r = (char *)malloc(n + 1);
	for (size_t i = 0; i <= n; i++) r[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];
	return r;
}
static int g_freed = 0;
EXPORT char *ft_make_owned(void) { char *r = (char *)malloc(8); memcpy(r, "owned!!", 8); return r; }
EXPORT void ft_release(void *p) { g_freed++; free(p); }
EXPORT int32_t ft_freed_count(void) { return g_freed; }

/* buffers and arrays */
EXPORT int32_t ft_sum_bytes(const uint8_t *b, size_t n) { int32_t s = 0; for (size_t i = 0; i < n; i++) s += b[i]; return s; }
EXPORT void ft_fill(uint8_t *b, size_t n, uint8_t v) { for (size_t i = 0; i < n; i++) b[i] = v; }
EXPORT float ft_sum_f32(const float *xs, size_t n) { float s = 0; for (size_t i = 0; i < n; i++) s += xs[i]; return s; }
EXPORT void ft_double_all(int32_t *xs, size_t n) { for (size_t i = 0; i < n; i++) xs[i] *= 2; }

/* out-parameters */
EXPORT int32_t ft_divmod(int32_t a, int32_t b, int32_t *rem) { *rem = a % b; return a / b; }
EXPORT void ft_minmax(const double *xs, size_t n, double *lo, double *hi) { *lo = *hi = xs[0]; for (size_t i = 1; i < n; i++) { if (xs[i] < *lo) *lo = xs[i]; if (xs[i] > *hi) *hi = xs[i]; } }
EXPORT bool ft_flag(bool *f) { bool old = *f; *f = !old; return old; }

/* opaque handles and raw pointers */
typedef struct { int32_t value; } Counter;
EXPORT Counter *ft_counter_new(int32_t start) { Counter *c = (Counter *)malloc(sizeof *c); c->value = start; return c; }
EXPORT int32_t ft_counter_add(Counter *c, int32_t d) { c->value += d; return c->value; }
EXPORT void ft_counter_free(Counter *c) { free(c); }
EXPORT Counter *ft_counter_none(void) { return NULL; }
EXPORT int32_t ft_ptr_is_null(void *p) { return p == NULL; }
EXPORT void *ft_ptr_echo(void *p) { return p; }
EXPORT void ft_write_ints(int32_t *p, int32_t n) { for (int32_t i = 0; i < n; i++) p[i] = i * i; }
EXPORT int32_t *ft_new_block(int32_t size) { int32_t *p = (int32_t *)malloc((size_t)size); *p = 77; return p; }
EXPORT void ft_free_block(int32_t *p) { free(p); }
EXPORT void ft_new_int(int32_t **out) { *out = (int32_t *)malloc(sizeof(int32_t)); **out = 77; }

/* errno */
#ifdef _WIN32 /* `errno` in an extern declaration is GetLastError() there (docs/ffi.md) */
__declspec(dllimport) void __stdcall SetLastError(unsigned long);
EXPORT int32_t ft_fail(int32_t code) { SetLastError((unsigned long)code); return -1; }
#else
EXPORT int32_t ft_fail(int32_t code) { errno = code; return -1; }
#endif
EXPORT int32_t ft_ok(void) { errno = 0; return 5; }

/* structs */
typedef struct { float x, y; } Vec2;
typedef struct { uint8_t r, g, b, a; } Color;
typedef struct { int32_t a; double b; int8_t c; } Mixed;
typedef struct { int64_t id; int32_t w, h; } Tex;
#pragma pack(push, 1)
typedef struct { uint8_t tag; uint32_t value; } Packed;
#pragma pack(pop)
typedef struct { float m[4]; int32_t n; } Arr4;
EXPORT Vec2 ft_vadd(Vec2 a, Vec2 b) { Vec2 r = {a.x + b.x, a.y + b.y}; return r; }
EXPORT float ft_vlen2(const Vec2 *p) { return p->x * p->x + p->y * p->y; }
EXPORT void ft_vscale(Vec2 *p, float s) { p->x *= s; p->y *= s; }
EXPORT Color ft_color_mix(Color a, Color b) { Color r = {(uint8_t)((a.r + b.r) / 2), (uint8_t)((a.g + b.g) / 2), (uint8_t)((a.b + b.b) / 2), 255}; return r; }
EXPORT Mixed ft_mixed(Mixed m, int32_t k) { Mixed r = {m.a * k, m.b * k, (int8_t)(m.c + k)}; return r; }
EXPORT Tex ft_tex(int32_t w, int32_t h) { Tex t = {(int64_t)w * 1000 + h, w, h}; return t; }
EXPORT int32_t ft_tex_area(Tex t) { return t.w * t.h; }
EXPORT uint32_t ft_packed_value(const Packed *p) { return p->value + p->tag; }
EXPORT Arr4 ft_arr4(float s) { Arr4 a = {{s, s * 2, s * 3, s * 4}, 4}; return a; }
EXPORT size_t ft_sizeof_vec2(void) { return sizeof(Vec2); }
EXPORT size_t ft_sizeof_mixed(void) { return sizeof(Mixed); }

/* callbacks */
typedef int32_t (*IntFn)(int32_t);
typedef int (*CmpFn)(const void *, const void *);
typedef void (*EventFn)(int32_t);
typedef double (*MathFn)(double, int32_t);
EXPORT int32_t ft_apply(IntFn f, int32_t x) { return f(x); }
EXPORT int32_t ft_apply3(IntFn f, int32_t x) { return f(f(f(x))); }
EXPORT double ft_apply_math(MathFn f, double x) { return f(x, 3); }
EXPORT void ft_sort_ints(int32_t *xs, size_t n, CmpFn cmp) { qsort(xs, n, sizeof(int32_t), cmp); }
static EventFn g_event = NULL;
EXPORT void ft_set_event(EventFn f) { g_event = f; }
EXPORT void ft_fire(int32_t v) { if (g_event) g_event(v); }
EXPORT int32_t ft_has_event(void) { return g_event != NULL; }
EXPORT void ft_clear_event(void) { g_event = NULL; }

/* a callback called from a thread of the library's own (the interpreter does not live there: ymm aborts with a message) */
#ifndef _WIN32
#include <pthread.h>
static void *thread_main(void *arg) { ((EventFn)arg)(1); return NULL; }
EXPORT void ft_fire_from_thread(EventFn f) { pthread_t t; pthread_create(&t, NULL, thread_main, (void *)f); pthread_join(t, NULL); }
#endif

/* variadic */
EXPORT int32_t ft_sum_var(int32_t n, ...) { va_list ap; va_start(ap, n); int32_t s = 0; for (int32_t i = 0; i < n; i++) s += va_arg(ap, int32_t); va_end(ap); return s; }
EXPORT double ft_avg_var(int32_t n, ...) { va_list ap; va_start(ap, n); double s = 0; for (int32_t i = 0; i < n; i++) s += va_arg(ap, double); va_end(ap); return n ? s / n : 0; }

/* a plain C char (D172: c_char('a') / c_char(97)) */
EXPORT int32_t ft_char_code(char c) { return (int32_t)(unsigned char)c; }
EXPORT char ft_next_char(char c) { return (char)(c + 1); }
/* a variadic function with mixed argument types: a tag string (i = int32, d = double, s = string), then one argument per tag; returns the sum (a string counts its length) */
EXPORT double ft_mixed_var(const char *tags, ...) {
	va_list ap; va_start(ap, tags); double s = 0;
	for (const char *t = tags; *t; t++) {
		if (*t == 'i') s += va_arg(ap, int32_t);
		else if (*t == 'd') s += va_arg(ap, double);
		else if (*t == 's') s += (double)strlen(va_arg(ap, const char *));
	}
	va_end(ap); return s;
}
