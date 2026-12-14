#pragma once
// MSVC has no <unistd.h>: the few POSIX calls the sources use live in <io.h> and <process.h> (names enabled by _CRT_NONSTDC_NO_WARNINGS)
#include <io.h>
#include <process.h>
#include <direct.h>
#include <stdlib.h>
#include <sys/types.h>
#include <BaseTsd.h>
#ifndef _SSIZE_T_DEFINED
typedef SSIZE_T ssize_t;
#define _SSIZE_T_DEFINED
#endif
#ifndef STDIN_FILENO
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#endif
