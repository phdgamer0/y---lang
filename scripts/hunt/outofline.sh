#!/bin/bash
# Prototype: the runtime header's inline functions and the std:: template instances they need compiled ONCE into an object,
# programs compiled without emitting them again. Run from the repository root.
# usage: scripts/hunt/outofline.sh prog.cpp ...
# How: rt.o = a translation unit that only includes the header, built with -fkeep-inline-functions (every inline function
# and what it instantiates is emitted). A program is then compiled with -fno-implicit-templates (GCC emits no implicit
# template instance) and linked with rt.o. Prints compile + link time and the function count for the normal build and
# for the prototype; a program whose prototype build does not link needs an instance rt.o lacks (reported).
R="$PWD"; HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"; OPT="${OPT:--O0}"
C="$HUNT/outofline/$OPT"; mkdir -p "$C/pch"; export TMPDIR="$R/build/tmp"
F="-w -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
L="-no-pie -rdynamic -Wl,-rpath,$R/build/release $R/build/release/libylang_core.so -lm -ldl -lrt"
cd "$C" || exit 1
if [ ! -f pch/pch.hpp.gch ]; then
    echo '#include "ylang/transpiler_runtime.hpp"' > pch/pch.hpp
    c++ $F $OPT -x c++-header pch/pch.hpp -o pch/pch.hpp.gch
fi
if [ ! -f rt.o ]; then
    echo '#include "ylang/transpiler_runtime.hpp"' > rt.cpp
    /usr/bin/time -f "rt.o (once): %e s" c++ $F -O2 -fkeep-inline-functions -c rt.cpp -o rt.o
    ls -la rt.o | awk '{printf "rt.o: %.1f MB\n", $5 / 1048576}'
fi
t() { local s e; s=$(date +%s%N); "$@"; local rc=$?; e=$(date +%s%N); T=$(awk -v d=$((e - s)) 'BEGIN { printf "%.2f", d / 1e9 }'); return $rc; }
for p in "$@"; do
    n="$(basename "$p" .cpp)"
    t c++ $F $OPT -Ipch -include pch.hpp -c "$p" -o "$n.a.o"; ta=$T
    t c++ "$n.a.o" -o "$n.a.bin" $L; tla=$T
    t c++ $F $OPT -fno-implicit-templates -Ipch -include pch.hpp -c "$p" -o "$n.b.o"; tb=$T
    if t c++ "$n.b.o" rt.o -o "$n.b.bin" $L 2> "$n.b.linkerr"; then tlb=$T; st="links"; else tlb=$T; st="link fails: $(grep -c 'undefined reference' "$n.b.linkerr") undefined"; fi
    fa=$(nm "$n.a.o" | awk '$2 ~ /[tTwW]/' | wc -l); fb=$(nm "$n.b.o" | awk '$2 ~ /[tTwW]/' | wc -l)
    same="-"; [ "$st" = links ] && { [ "$("./$n.a.bin" 2>&1 | md5sum)" = "$("./$n.b.bin" 2>&1 | md5sum)" ] && same="same output" || same="OUTPUT DIFFERS"; }
    printf '%-22s normal %5s s + link %4s s (%4d functions) | prototype %5s s + link %4s s (%4d functions) %s %s\n' "$n" "$ta" "$tla" "$fa" "$tb" "$tlb" "$fb" "$st" "$same"
done
