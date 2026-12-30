// Every header a library can include. run.sh compiles this with -DYLANG_LIBRARY -DYLANG_HOST_TABLE -fkeep-inline-functions and links it with -shared -Wl,-z,defs:
// a name of ymm that inline code of a header needs and the host table does not give is an unresolved name there (LNK2019 on Windows).
#include "ymmlib.hpp"
#include "ylang/bytes_kit.hpp"
#include "ylang/conc.hpp"
#include "ylang/fixed.hpp"
#include "ylang/ordtable.hpp"
#include "ylang/serialization.hpp"
