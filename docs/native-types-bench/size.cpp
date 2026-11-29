// sizeof of the VM's Value, the vector the VM uses today, and a few native layouts.
// Build: c++ -std=c++17 -I include -I include/ylang -fsyntax-only size.cpp  (static_assert prints sizes in the error), or run the mirror below.
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>
struct HeapObject;
enum class VT : int { A };
struct ValueMirror {           // same members, same order, as `struct Value` in include/ylang/objects.hpp (no VM_DEBUG_MODE)
    VT type; bool isConst, isLocked; bool isAddress;
    union { long long i; double f; bool b; void* p; };
    std::shared_ptr<HeapObject> ref;
};
struct P1 { std::uint8_t a; std::int64_t b; std::uint8_t c; };            // declaration order
struct P2 { std::int64_t b; std::uint8_t a; std::uint8_t c; };            // reordered
int main() {
    std::printf("Value(mirror)=%zu  int64=%zu  int8=%zu  float32=%zu\n", sizeof(ValueMirror), sizeof(std::int64_t), sizeof(std::int8_t), sizeof(float));
    std::printf("struct{u8,i64,u8}=%zu  reordered=%zu  std::array<u8,16>=%zu\n", sizeof(P1), sizeof(P2), sizeof(std::array<std::uint8_t, 16>));
    std::printf("bytes for 1M elements: list in VM %zu MB, vector<int64> %zu MB, vector<uint8> %zu MB, bitset %zu KB\n",
        sizeof(ValueMirror) * 1000000 >> 20, sizeof(std::int64_t) * 1000000 >> 20, (size_t)1000000 >> 20, (size_t)1000000 / 8 >> 10);
}
