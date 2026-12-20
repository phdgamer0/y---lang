/* structs: fields, nesting, arrays, opaque handles, packed and aligned, and the layouts that are skipped */
#ifndef STRUCTS_H
#define STRUCTS_H
#include <stdint.h>

typedef struct Vec2 { float x, y; } Vec2;
typedef struct { uint8_t r, g, b, a; } Color;
typedef struct Rect {
	Vec2 pos;
	Vec2 size;
	int32_t tags[4];
	Color fill;
	struct Rect *next;
	const char *label;
	double (*scorer)(double);
} Rect;
typedef struct Matrix { float m[16]; int rows, cols; } Matrix;

typedef struct Handle Handle;          /* opaque: only pointers exist */
struct Session;                        /* forward declared, never defined */
typedef struct __attribute__((packed)) { uint8_t tag; uint32_t value; } Packed;
typedef struct { char c; double d; } __attribute__((aligned(16))) Wide;

struct Bits { unsigned a : 3; unsigned b : 5; };
union Number { int i; float f; };
struct Flex { int n; int items[]; };

Vec2 vadd(Vec2 a, Vec2 b);
float vlen2(const Vec2 *v);
void vscale(Vec2 *v, float k);
Color blend(Color a, Color b);
Rect *rect_new(Vec2 pos, Vec2 size);
void rect_free(Rect *r);
Matrix identity(void);
Handle *open_handle(const char *path);
int read_handle(Handle *h, uint8_t *buf, unsigned long n);
void close_handle(Handle *h);
struct Session *session_start(void);
int session_end(struct Session *s);
uint32_t packed_value(const Packed *p);
struct Bits make_bits(void);
union Number make_number(void);
void use_number(union Number *n);
int flex_len(const struct Flex *f);
void bits_in(struct Bits b);
#endif
