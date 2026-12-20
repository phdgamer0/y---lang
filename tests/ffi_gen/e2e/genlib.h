/* A small C library for the y-ffi-gen end-to-end test: tests/ffi_gen/run.sh generates bindings from this header and runs programs against the built library. */
#ifndef GENLIB_H
#define GENLIB_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GL_VERSION "1.0"
#define GL_MAX 100
#define GL_RATIO 0.5
#define GL_FLAG_READ (1 << 0)
#define GL_FLAG_WRITE (1 << 1)

typedef enum { GL_RED, GL_GREEN = 4, GL_BLUE } gl_color;
typedef struct { float x, y; } gl_vec2;
typedef struct gl_counter gl_counter;

int32_t gl_add(int32_t a, int32_t b);
double gl_scale(double v, float k);
const char *gl_name(void);
size_t gl_count(const char *text, char ch);
bool gl_is_even(int32_t n);
int32_t gl_divmod(int32_t a, int32_t b, int32_t *rem);
gl_color gl_next_color(gl_color c);
gl_counter *gl_counter_new(int32_t start);
int32_t gl_counter_add(gl_counter *c, int32_t d);
void gl_counter_free(gl_counter *c);

gl_vec2 gl_vadd(gl_vec2 a, gl_vec2 b);
float gl_vlen2(const gl_vec2 *v);
void gl_vscale(gl_vec2 *v, float k);
int32_t gl_sum(const int32_t *xs, size_t n);
int32_t gl_apply(int32_t (*f)(int32_t), int32_t x);
int32_t gl_sum_var(int32_t n, ...);
#endif
