/* constants with C's own arithmetic (types, wrapping, division toward zero), macros that fail one after another, layouts a member's own attribute changes */
#define Q1 (-7 / 2)
#define Q2 (-7 % 2)
#define ALL (~0U)
#define ALLP (~0)
#define OCT 010L
#define OCT2 010
#define TOP (1ULL << 63)
#define SZ ((unsigned long)-1)
#define CAST ((unsigned char)300)
#define SH (1U << 31)
#define SHS (1 << 31)
#define BIG (4000000000U + 4000000000U)
#define NEG (1 << -1)
#define CMP (-1 < 0U)
#define A1 sizeof(int)
#define A2 sizeof(int)
#define B1 A1
#define B2 A1
#define B3 A1
#define B4 A1
#define B5 A1
#define B6 A1
#define B7 A1
#define B8 A1
#define B9 A1
#define B10 A1
#define GOOD 5
#define USEGOOD GOOD
struct P { char a; int b __attribute__((packed)); };
struct Al { char a; _Alignas(16) int b; };
struct Am { int b; } __attribute__((aligned));
struct An { int b; } __attribute__((aligned(sizeof(double))));
enum E { E1 = -7 / 2, E2 = 1 << 4, E3 };
struct Q { int v[-7 / 2 + 5]; };
void f(struct P *p, struct Al *q, struct Am *r, struct An *s, struct Q *t);
