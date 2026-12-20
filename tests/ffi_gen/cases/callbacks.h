/* function pointers: callback parameters, typedef'd function pointers, varargs */
#ifndef CALLBACKS_H
#define CALLBACKS_H
#include <stddef.h>

typedef int (*compare_fn)(const void *, const void *);
typedef void (*event_fn)(int code, const char *message, void *user);
typedef double (*unary_fn)(double);
typedef int handler_t(int);

void sort_items(void *base, size_t n, size_t width, compare_fn cmp);
void set_handler(event_fn on_event, void *user);
double integrate(unary_fn f, double a, double b, int steps);
int apply(int (*f)(int), int x);
int apply_named(handler_t *h, int x);
void *worker(void *(*start)(void *), void *arg);
int log_msg(const char *fmt, ...);
int sum_all(int count, ...);
int walk(int (*visit)(const char *name, int depth), const char *root);
event_fn get_handler(void);
int (*pick_op(int which))(int, int);
#endif
