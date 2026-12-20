/* options: --prefix strips a library prefix, -I finds a header, -D selects code, --only picks names (options.args has the command line) */
#ifndef OPTIONS_H
#define OPTIONS_H
#include "extra.h"

#ifdef WITH_EXTRA
int my_extra(void);
#endif
#if LEVEL >= 3
int my_level3(void);
#else
int my_level_low(void);
#endif

#define MY_LIMIT 10
#define MY_NAME "options"
#define OTHER_THING 1
int my_init(int flags);
int my_class(int in);
void my_shutdown(void);
int unrelated_function(void);
#endif
