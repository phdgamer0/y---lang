#ifndef BASIC_H
#define BASIC_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define MAX_ITEMS 16
#define VERSION_STRING "1.2.3"
#define PI_LIKE 3.14159
#define FLAG_A (1 << 0)
#define FLAG_B (1 << 3)
#define BIG 5000000000
#define NEG (-1)
#define SQUARE(x) ((x) * (x))

enum Color { RED, GREEN = 5, BLUE };
typedef enum { MODE_OFF, MODE_ON } Mode;

typedef struct Vec2 { float x, y; } Vec2;
typedef struct { uint8_t r, g, b, a; } Rgba;
typedef struct Rect { Vec2 pos; Vec2 size; int32_t tags[4]; struct Rect *next; } Rect;
typedef struct Handle Handle;
struct Bits { unsigned a : 3; unsigned b : 5; };
union U { int i; float f; };

typedef int (*cmp_fn)(const void *, const void *);

int add(int a, int b);
double scale(double v, float k);
size_t count_chars(const char *text, char ch);
const char *version(void);
char *make_name(unsigned int id);
void set_cb(void (*cb)(int, void *), void *user);
void sort_items(void *base, size_t n, size_t width, cmp_fn cmp);
Vec2 vadd(Vec2 a, Vec2 b);
float vlen(const Vec2 *v);
void vscale(Vec2 *v, float k);
Handle *open_handle(const char *path, int flags);
int read_handle(Handle *h, uint8_t *buf, size_t n);
void close_handle(Handle *h);
double sum(const double *xs, size_t n);
int log_msg(const char *fmt, ...);
int get_pair(int *a, int *b);
enum Color next_color(enum Color c);
int mode_flag(Mode m);
struct Bits make_bits(void);
union U make_u(void);
static inline int twice(int x) { return x * 2; }
extern int global_counter;
long long big_mul(long a, unsigned long long b, unsigned short c, signed char d);
_Bool is_ok(bool x);
void fill(int out[4], const int in[]);
#endif
