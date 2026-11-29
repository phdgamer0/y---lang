#!/bin/bash
# Where one compile of a generated program spends its time. Run from the repository root.
# usage: scripts/hunt/ctime.sh file.cpp [std, default c++17] [opt, default -O0]
# Prints: wall time and peak memory without and with the precompiled header, the top entries of -ftime-report,
# the preprocessed line count, and how many functions (and how much text) land in the object file.
R="$PWD"; HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"
STD="${2:-c++17}"; OPT="${3:--O0}"
C="$HUNT/ctime/$STD$OPT"; mkdir -p "$C/pch"; export TMPDIR="$R/build/tmp"
F="-w -std=$STD -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src ${EXTRA_F:-}"
cp "$1" "$C/p.cpp"; cd "$C" || exit 1
if [ ! -f pch/pch.hpp.gch ]; then
    echo '#include "ylang/transpiler_runtime.hpp"' > pch/pch.hpp
    /usr/bin/time -f "build precompiled header: %e s, %M KB" c++ $F $OPT -x c++-header pch/pch.hpp -o pch/pch.hpp.gch
    ls -la pch/pch.hpp.gch | awk '{printf "precompiled header size: %.0f MB\n", $5 / 1048576}'
fi
/usr/bin/time -f "compile without pch: %e s, %M KB" c++ $F $OPT -c p.cpp -o p_nopch.o -ftime-report 2> tr_nopch.txt; tail -1 tr_nopch.txt
/usr/bin/time -f "compile with pch:    %e s, %M KB" c++ $F $OPT -Ipch -include pch.hpp -c p.cpp -o p_pch.o -ftime-report 2> tr_pch.txt; tail -1 tr_pch.txt
/usr/bin/time -f "link:                %e s" c++ p_pch.o -o p.bin -no-pie -rdynamic -Wl,-rpath,"$R/build/release" "$R/build/release/libylang_core.so" -lm -ldl -lrt
echo "-- -ftime-report without pch (wall seconds, top entries)"
grep -E "^ [a-zA-Z]|^ *phase|TOTAL" tr_nopch.txt | awk -F'[()]' '{print}' | sort -t: -k2 -rn | head -${TOP:-12} | cut -c1-110
echo "-- -ftime-report with pch"
grep -E "^ [a-zA-Z]|^ *phase|TOTAL" tr_pch.txt | sort -t: -k2 -rn | head -${TOP:-12} | cut -c1-110
echo "-- sizes"
echo "preprocessed lines: $(c++ $F -E p.cpp | wc -l)"
echo "functions in the object: $(nm -S p_pch.o | awk '$3 ~ /[tTwW]/' | wc -l)"
nm -S p_pch.o | awk '$3 ~ /[tTwW]/ {s += strtonum("0x" $2)} END {printf "text in those functions: %.0f KB\n", s / 1024}'
ls -la p_pch.o p.bin | awk '{printf "%s: %.0f KB\n", $9, $5 / 1024}'
echo "-- 12 largest functions"
nm -S --size-sort -C p_pch.o | awk '$3 ~ /[tTwW]/' | tail -12 | awk '{printf "%6d  ", strtonum("0x" $2); $1=$2=$3=""; print substr($0, 1, 110)}'
