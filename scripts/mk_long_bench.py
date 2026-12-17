#!/usr/bin/env python3
"""Make tests/transpile/bench/strict/long/: ~1 s copies of ten bench programs (ymm + hand C++), same algorithm, bigger loop counts."""
import os
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = R + "/tests/transpile/bench/strict"
S = {
    'method_calls': [('3000000', '800000000')],
    'object_tree': [('100000', '1500000')],
    'linked_list': [('1000000', '3000000'), ('s.sum() + s.sum() + s.sum()', 's.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum() + s.sum()')],
    'particles': [('0..2000', '0..300000'), ('s < 2000', 's < 300000')],
    'state_machine': [('1000000', '500000000')],
    'fib': [('fib(35)', 'fib(40)')],
    'collatz': [('300000', '3000000')],
    'matrix_nested': [('n: int = 120', 'n: int = 500'), ('n = 120', 'n = 500')],
    'string_list': [('200000', '2000000'), ('199999', '1999999')],
}
os.makedirs(D + "/long", exist_ok=True)
for n, subs in S.items():
    for ext in ('ymm', 'cpp'):
        t = open(f'{D}/{n}.{ext}').read()
        for a, b in subs:
            t = t.replace(a, b)
        open(f'{D}/long/{n}.{ext}', 'w').write(t)
# prime_sieve: lists are capped at 1M elements, so repeat the sieve 300 times instead
open(D + "/long/prime_sieve.ymm", "w").write("""#mode=strict
define function main() -> None: {
   let total: int = 0
   for rep in 0..300 do: {
      let n: int = 900000
      let sieve: list[bool] = [true] * (n + 1)
      let i: int = 2
      while i * i <= n do: {
         if sieve[i]: {
            let j: int = i * i
            while j <= n do: {
               sieve[j] = false
               j += i
            }
         }
         i += 1
      }
      let c: int = 0
      for k in range(2, n + 1) do: { if sieve[k]: { c += 1 } }
      total += c
   }
   println(total)
}
""")
open(D + "/long/prime_sieve.cpp", "w").write("""#include <cstdio>
#include <vector>
int main() { long long total = 0; for (int rep = 0; rep < 300; rep++) { long long n = 900000; std::vector<unsigned char> sieve(n + 1, 1); long long i = 2;
  while (i * i <= n) { if (sieve[i]) { long long j = i * i; while (j <= n) { sieve[j] = 0; j += i; } } i += 1; }
  long long c = 0; for (long long k = 2; k < n + 1; k++) if (sieve[k]) c += 1; total += c; } printf("%lld\\n", total); }
""")
