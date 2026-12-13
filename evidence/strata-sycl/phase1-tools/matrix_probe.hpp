#pragma once
#include <sycl/ext/oneapi/bfloat16.hpp>
#include <sycl/ext/oneapi/matrix/matrix.hpp>

// Include after allocate<T>. A is row-major, B is column-major, both with stride 16.
template<class T>
inline void check_matrix_type(sycl::queue& q, const char* label) {
    namespace jm = sycl::ext::oneapi::experimental::matrix;
    T host[256];
    float result[64];
    for (int r = 0; r < 8; ++r) for (int k = 0; k < 16; ++k) {
        host[16*r+k]       = T(float((r*7 + k*3 + r*k) % 11 - 5));
        host[128+16*r+k]   = T(float((r*5 + k*2 + r*k) % 13 - 6));
    }
    auto src = allocate<T>(q, 256);
    auto dst = allocate<float>(q, 64);
    T* in = src.get();
    float* out = dst.get();
    q.memcpy(in, host, sizeof(host)).wait_and_throw();
    q.memset(out, 0xff, sizeof(result)).wait_and_throw();
    q.parallel_for(sycl::nd_range<1>(sycl::range<1>(8), sycl::range<1>(8)),
                   [=](sycl::nd_item<1> it) [[sycl::reqd_sub_group_size(8)]] {
        auto sg = it.get_sub_group();
        constexpr auto space = sycl::access::address_space::global_space;
        constexpr auto decor = sycl::access::decorated::no;
        jm::joint_matrix<sycl::sub_group, T, jm::use::a, 8, 16, jm::layout::row_major> a;
        jm::joint_matrix<sycl::sub_group, T, jm::use::b, 16, 8, jm::layout::col_major> b;
        jm::joint_matrix<sycl::sub_group, float, jm::use::accumulator, 8, 8> c;
        jm::joint_matrix_fill(sg, c, 1.0f);
        jm::joint_matrix_load(sg, a, sycl::address_space_cast<space, decor>(in), 16);
        jm::joint_matrix_load(sg, b, sycl::address_space_cast<space, decor>(in + 128), 16);
        jm::joint_matrix_mad(sg, c, a, b, c);
        jm::joint_matrix_store(sg, c, sycl::address_space_cast<space, decor>(out), 8, jm::layout::row_major);
    }).wait_and_throw();
    q.memcpy(result, out, sizeof(result)).wait_and_throw();
    for (int r = 0; r < 8; ++r) for (int j = 0; j < 8; ++j) {
        float expected = 1.0f;
        for (int k = 0; k < 16; ++k) expected += float(host[16*r+k]) * float(host[128+16*j+k]);
        if (result[8*r+j] != expected)
            throw std::runtime_error(std::string(label) + " joint_matrix mismatch at element " +
                std::to_string(8*r+j) + ", got " + std::to_string(result[8*r+j]) +
                ", expected " + std::to_string(expected));
    }
    std::cout << "PASS SG8 joint_matrix 8x8x16 " << label << " -> FP32: 64/64 exact\n";
}

inline void check_matrix(sycl::queue& q) {
    check_matrix_type<sycl::half>(q, "FP16");
    check_matrix_type<sycl::ext::oneapi::bfloat16>(q, "BF16");
}
