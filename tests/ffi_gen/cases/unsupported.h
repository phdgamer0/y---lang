/* attributes are ignored, everything else the tool cannot map is skipped with a comment, and parsing goes on after each one */
#ifndef UNSUPPORTED_H
#define UNSUPPORTED_H
#include <stddef.h>

#ifdef _WIN32
#define API __declspec(dllexport)
#else
#define API __attribute__((visibility("default")))
#endif

API int attr_visible(int x);
int attr_pure(int x) __attribute__((pure, nothrow));
__attribute__((noreturn)) void die(const char *why);
extern int plain_extern(void) __asm__("plain_extern_alias");
static inline int twice(int x) { return x * 2; }
static inline int thrice(int x) {
	if (x > 0) { return x * 3; }
	return 0;
}
extern int global_counter;
extern const char *global_name;
int table[16];
long double wide(long double x);
double _Complex cmul(double _Complex a, double _Complex b);
__int128 huge(void);
int after_everything(int x);
struct Point { int x; int y; } make_point(void);
int mixed_decl(int a), second_decl(double b);
void (*callback_var)(int);
const int *const_ptr_result(void);
int variadic_size(size_t n, ...);
#endif
