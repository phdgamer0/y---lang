/* enums become typed constants; #define of integer, float and string literals become constants; the rest is skipped */
#ifndef ENUMS_DEFINES_H
#define ENUMS_DEFINES_H

enum Color { RED, GREEN = 5, BLUE };
typedef enum { MODE_OFF, MODE_ON = 1 << 4, MODE_AUTO = MODE_ON + 2 } Mode;
typedef enum Level { LOW = -1, MID, HIGH } Level;
enum Big { HUGE_VALUE = 0x80000000 };

#define MAX_ITEMS 16
#define MASK 0xFFu
#define OCT 0755
#define BIG 5000000000LL
#define NEG (-1)
#define TOO_BIG 0xFFFFFFFFFFFFFFFFULL
#define FLAG_A (1 << 0)
#define FLAG_B (1 << 3)
#define FLAGS (FLAG_A | FLAG_B)
#define NOT_ONE (~1)
#define CHAR_A 'A'
#define AREA (MAX_ITEMS * MAX_ITEMS + 1)
#define VERSION "1.2.3"
#define GREETING "hello \"world\"\n"
#define HEXY "a\x41"
#define PI 3.14159
#define EPS 1e-6f
#define HALF .5
#define SQUARE(x) ((x) * (x))
#define EMPTY
#define ALIAS MAX_ITEMS
#define UNDEFINED_ONE 7
#undef UNDEFINED_ONE
#define EXPR_WITH_CALL (compute(3))
#define _PRIVATE_NAME 1

Level next_level(Level l);
enum Color pick(Mode m, enum Big b);
#endif
