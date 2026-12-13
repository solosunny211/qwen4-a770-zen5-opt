#include <immintrin.h>
#include <cstdint>
#include <cstdio>

#if !defined(__AVX512F__) || !defined(__AVX512VNNI__) || !defined(__AVX512VBMI__)
#error Expected AVX-512F, AVX-512 VNNI, and VBMI.
#endif

__declspec(noinline) void dot(const unsigned char* lhs, const signed char* rhs,
                              const unsigned char* indices, int* result) {
    auto v = _mm512_permutexvar_epi8(_mm512_loadu_si512(indices), _mm512_loadu_si512(lhs));
    auto d = _mm512_dpbusd_epi32(_mm512_set1_epi32(23), v, _mm512_loadu_si512(rhs));
    _mm512_storeu_si512(result, d);
}

int main(int argc, char**) {
    unsigned char lhs[64], indices[64];
    signed char rhs[64];
    int result[16];
    for (int i = 0; i < 64; i++) {
        lhs[i] = static_cast<unsigned char>(i * 61 + argc);
        rhs[i] = static_cast<signed char>((i * 89 + 11) % 256 - 128);
        indices[i] = static_cast<unsigned char>((i * 7 + argc) & 63);
    }
    dot(lhs, rhs, indices, result);
    for (int lane = 0; lane < 16; lane++) {
        int expected = 23;
        for (int j = lane*4; j < lane*4 + 4; j++) expected += lhs[indices[j]] * rhs[j];
        if (result[lane] != expected) { std::printf("FAIL lane %d\n", lane); return 1; }
    }
    std::puts("PASS ZMM AVX512F/VNNI/VBMI macros, 16/16 lanes exact vs scalar");
}
