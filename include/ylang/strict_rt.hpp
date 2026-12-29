#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // the GCC builtins used below; libraries do not get the /FI of y---lang's own targets (found next to this header, whatever -I the library uses)
#endif
#ifndef YLANG_STRICT_RT_HPP
#define YLANG_STRICT_RT_HPP
// The whole run-time header of the native backend for `#mode=strict` files: the umbrella of the strict_rt_*.hpp files (docs/build-flags.md, "The header").
// A generated program includes only the parts it uses (src/transpiler/strict_emit_program.cpp); a library or script that includes this file gets everything.
// what this header always included: kept so a library or script that relied on it still builds
#include <atomic>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <functional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <variant>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cfloat>
#include "ylang/ordtable.hpp"
#include "ylang/stable_sort.hpp"
#include "ylang/lib_typed.hpp"
#include "ylang/fixed_kinds.hpp"
#include "ylang/strict_rt_core.hpp"
#include "ylang/strict_rt_bridge.hpp"
#include "ylang/strict_rt_fixed.hpp"
#include "ylang/strict_rt_vmvals.hpp"
#include "ylang/strict_rt_numunion.hpp"
#include "ylang/strict_rt_func.hpp"
#include "ylang/strict_rt_opt.hpp"
#include "ylang/strict_rt_obj.hpp"
#include "ylang/strict_rt_dict.hpp"
#include "ylang/strict_rt_lstov.hpp"
#include "strict_native_rt.hpp" // stack_array / span / bitset / ordered_map (D187)
#include "ylang/strict_rt_ffi.hpp"
#endif
