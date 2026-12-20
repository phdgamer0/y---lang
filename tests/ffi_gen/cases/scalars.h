/* prototypes, scalar types and typedefs */
#ifndef SCALARS_H
#define SCALARS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned int uint;
typedef uint32_t flags_t;
typedef double real;
typedef const char *cstr;

int add(int a, int b);
void nothing(void);
long long big_mul(long a, unsigned long long b, unsigned short c, signed char d);
unsigned char low_byte(unsigned x);
float halve(float f);
double scale(real v, float k);
_Bool is_ok(bool x);
size_t measure(const char *text);
mystery_type broken(int a);   /* unknown type: skipped, parsing goes on */
flags_t combine(flags_t a, uint b);
int8_t i8(int8_t a);
uint64_t u64(uint64_t a);
intptr_t addr_of(void);
size_t count_chars(const char *text, char ch);
const char *version(void);
char *make_name(unsigned int id);
int greet(cstr who, const char *const *more);
void *raw(void *p, const void *q);
int get_pair(int *a, int *b);
double sum(const double *xs, size_t n);
int fill(int out[4], const int in[]);
int in(int from, int class, int self);
int old_style();
#endif
