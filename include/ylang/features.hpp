// Features a build can leave out (docs/build-flags.md). CMakeLists.txt defines every YLANG_WITH_<FEATURE> as 0 or 1 for the core library and for what links it
// (the one table of features is there, with the preset `-DYLANG_PRESET=mini`); a build without CMake gets everything.
#pragma once
#include <string>

#ifndef YLANG_WITH_EVENTS
#define YLANG_WITH_EVENTS 1 // Events: keyboard and mouse (X11)
#endif
#ifndef YLANG_WITH_SERIAL
#define YLANG_WITH_SERIAL 1 // Serial ports
#endif
#ifndef YLANG_WITH_REGEX
#define YLANG_WITH_REGEX 1 // Regex (PCRE2)
#endif
#ifndef YLANG_WITH_JSON
#define YLANG_WITH_JSON 1 // Json (yyjson)
#endif
#ifndef YLANG_WITH_FILESTREAM
#define YLANG_WITH_FILESTREAM 1 // FileStream, Path, Permission
#endif
#ifndef YLANG_WITH_PROCESS
#define YLANG_WITH_PROCESS 1 // Process: start and talk to other programs
#endif
#ifndef YLANG_WITH_HASH
#define YLANG_WITH_HASH 1 // Hash (sha256, md5, ...) and Encoding (base64, hex, ...)
#endif
#ifndef YLANG_WITH_FFI
#define YLANG_WITH_FFI 1 // `extern` blocks and Ffi (libffi)
#endif
#ifndef YLANG_WITH_OLD_BACKEND
#define YLANG_WITH_OLD_BACKEND 1 // `ymm -t` of a program that is not `#mode=strict`
#endif

namespace ylang {
// "" when `lib` is part of this build (or is no built-in module); else the error text: what was left out and the CMake flag that did it
std::string leftOutModule(const std::string &lib);
// the same for a language feature that has no module name ("extern", "old-backend")
std::string leftOutFeature(const std::string &feature);
} // namespace ylang
