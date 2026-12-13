// Standalone Windows oneAPI probe. Default: a small, exact FP32 test.
// --large additionally checks kernel loads and stores on both sides of 4 GiB.
#include <sycl/sycl.hpp>
#include <sycl/ext/oneapi/experimental/graph.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using u32 = std::uint32_t;
using u64 = std::uint64_t;
static_assert(sizeof(std::size_t) == 8, "Build for 64-bit Windows");

sycl::device find_a770() {
    for (const auto& d : sycl::device::get_devices(sycl::info::device_type::gpu)) {
        if (d.get_backend() != sycl::backend::ext_oneapi_level_zero ||
            d.get_info<sycl::info::device::vendor_id>() != 0x8086) continue;
        const auto name = d.get_info<sycl::info::device::name>();
        bool match = false;
        std::cout << "Level Zero GPU: " << name;
        try {
            const auto id = d.get_info<sycl::ext::intel::info::device::device_id>();
            std::cout << " PCI ID 0x" << std::hex << id << std::dec;
            match = (id & 0xffffu) == 0x56a0;
        } catch (const sycl::exception&) {
            std::cout << " PCI ID unavailable, using product name";
            match = name.find("A770") != std::string::npos && name.find("A770M") == std::string::npos;
        }
        std::cout << '\n';
        if (match) return d;
    }
    throw std::runtime_error("No Intel Arc A770 on the Level Zero backend");
}

template<class T> auto allocate(sycl::queue& q, std::size_t n) {
    auto release = [&q](T* p) { sycl::free(p, q); };
    T* p = sycl::malloc_device<T>(n, q);
    if (!p) throw std::runtime_error("USM device allocation returned null for " +
                                     std::to_string(n * sizeof(T)) + " bytes");
    return std::unique_ptr<T, decltype(release)>(p, release);
}

#include "matrix_probe.hpp"
void probe_memory(const char* phase);

void check_arithmetic(sycl::queue& q) {
    constexpr std::size_t n = 4096;
    std::vector<float> data(n);
    for (std::size_t i = 0; i < n; ++i) data[i] = static_cast<float>(i);
    auto mem = allocate<float>(q, n);
    float* p = mem.get();
    q.memcpy(p, data.data(), n * sizeof(float)).wait_and_throw();
    q.parallel_for(sycl::range<1>(n), [=](sycl::id<1> i) {
        p[i[0]] = p[i[0]] * 1.5f + 5.0f;
    }).wait_and_throw();
    q.memcpy(data.data(), p, n * sizeof(float)).wait_and_throw();
    for (std::size_t i = 0; i < n; ++i)
        if (data[i] != static_cast<float>(i) * 1.5f + 5.0f)
            throw std::runtime_error("FP32 mismatch at index " + std::to_string(i));
    std::cout << "PASS exact FP32 arithmetic: " << n << " values\n";
}

void check_rounding(sycl::queue& q) {
    constexpr std::size_t n = 65536;
    auto dev = allocate<float>(q, n * 4);
    float* p = dev.get();
    std::vector<float> h(n*4);
    for (u32 i = 0; i < n; ++i) {
        h[i] = static_cast<float>((i * 2654435761u >> 8) + 1);
        h[n+i] = i % 2 ? 127.0f : static_cast<float>((i * 16807u % 80389u) + 1);
    }
    q.memcpy(p, h.data(), 2 * n * sizeof(float)).wait_and_throw();
    q.parallel_for(sycl::range<1>(n), [=](sycl::id<1> item) {
        const auto i = item[0];
        p[2*n+i] = p[i] / p[n+i];
        p[3*n+i] = sycl::sqrt(p[i]);
    }).wait_and_throw();
    q.memcpy(h.data()+2*n, p+2*n, 2 * n * sizeof(float)).wait_and_throw();
    std::size_t div_errors=0, sqrt_errors=0;
    for (u32 i=0; i<n; ++i) {
        div_errors += h[i] / h[n+i] != h[2*n+i];
        const float root = static_cast<float>(std::sqrt(static_cast<double>(h[i])));
        if (std::sqrt(h[i]) != root) throw std::runtime_error("host sqrt disagreement");
        if (root != h[3*n+i]) {
            if (sqrt_errors < 2) std::cout << std::hexfloat << "sqrt input=" << h[i]
                << " ref=" << root << " got=" << h[3*n+i] << std::defaultfloat << '\n';
            ++sqrt_errors;
        }
    }
    std::cout << "FP32 samples=" << n << " division mismatches=" << div_errors
              << " sqrt mismatches=" << sqrt_errors << '\n';
    if (div_errors || sqrt_errors) throw std::runtime_error("FP32 rounding");
}

void check_graph(sycl::queue& q) {
    namespace sx = sycl::ext::oneapi::experimental;
    constexpr std::size_t n = 1024;
    auto mem = allocate<u32>(q, n);
    u32* p = mem.get();
    q.fill(p, u32{1}, n).wait_and_throw();
    sx::command_graph<sx::graph_state::modifiable> a(q.get_context(), q.get_device());
    sx::command_graph<sx::graph_state::modifiable> b(q.get_context(), q.get_device());
    a.begin_recording(q);
    q.parallel_for(sycl::range<1>(n), [=](sycl::id<1> i) {
        p[i[0]] = 3u * p[i[0]] + static_cast<u32>(i[0]);
    });
    a.end_recording();
    auto exec_a = a.finalize();
    b.begin_recording(q);
    q.parallel_for(sycl::range<1>(n), [=](sycl::id<1> i) { p[i[0]] ^= 0x5555u; });
    b.end_recording();
    auto exec_b = b.finalize();
    for (int r = 0; r < 5; ++r) {
        q.ext_oneapi_graph(exec_a).wait_and_throw();
        q.ext_oneapi_graph(exec_b).wait_and_throw();
    }
    std::vector<u32> data(n);
    q.memcpy(data.data(), p, n * sizeof(u32)).wait_and_throw();
    for (u32 i = 0; i < n; ++i) {
        u32 expected = 1;
        for (int r = 0; r < 5; ++r) expected = (3u * expected + i) ^ 0x5555u;
        if (data[i] != expected) throw std::runtime_error("graph mismatch at " + std::to_string(i));
    }
    std::cout << "PASS command graphs: 2 captures, 5 paired replays, " << n << " values\n";
}

void check_large(sycl::queue& q) {
    constexpr u64 boundary = u64{1} << 32;
    constexpr std::size_t band = 65536, words = band / sizeof(u32), total = words * 3;
    const std::array<u64, 3> starts{0, boundary - band, boundary};
    probe_memory("before");
    std::cout << "Testing one " << boundary + band << "-byte USM device allocation\n";
    auto arena = allocate<unsigned char>(q, boundary + band);
    auto offsets = allocate<u64>(q, starts.size());
    auto seen = allocate<u32>(q, total);
    auto* base = arena.get();
    u64* positions = offsets.get();
    u32* observed = seen.get();
    std::vector<u32> input(total), loaded(total), stored(total);
    for (std::size_t i = 0; i < total; ++i)
        input[i] = 0x47210000u + static_cast<u32>(i);
    q.memcpy(positions, starts.data(), starts.size() * sizeof(u64)).wait_and_throw();
    for (std::size_t b = 0; b < starts.size(); ++b)
        q.memcpy(base + starts[b], input.data() + b * words, band).wait_and_throw();
    // Establish that host copies alone are correct before testing kernel addressing.
    for (std::size_t b = 0; b < starts.size(); ++b)
        q.memcpy(stored.data() + b * words, base + starts[b], band).wait_and_throw();
    if (stored != input) throw std::runtime_error("memcpy roundtrip failed before kernel launch");
    probe_memory("after_memcpy");
    std::cout << "PASS memcpy roundtrip of all three bands\n";
    // The first and last bands alias under truncated addressing. Separate reads
    // from writes and serialize the bands so even the negative control is repeatable.
    q.parallel_for(sycl::range<1>(total), [=](sycl::id<1> item) {
        const auto i = item[0];
        const u64 offset = positions[i / words] + (i % words) * sizeof(u32);
        observed[i] = *reinterpret_cast<const u32*>(base + offset);
    }).wait_and_throw();
    q.memcpy(loaded.data(), observed, total * sizeof(u32)).wait_and_throw();
    q.memcpy(observed, input.data(), total * sizeof(u32)).wait_and_throw();
    for (std::size_t b = 0; b < starts.size(); ++b) {
        q.parallel_for(sycl::range<1>(words), [=](sycl::id<1> item) {
            const auto idx = item[0];
            auto* dst = reinterpret_cast<u32*>(base + positions[b] + idx * sizeof(u32));
            *dst = (observed[b * words + idx] ^ 0xa55a1234u) + 17u;
        }).wait_and_throw();
    }
    for (std::size_t b = 0; b < starts.size(); ++b)
        q.memcpy(stored.data() + b * words, base + starts[b], band).wait_and_throw();
    probe_memory("after_gpu");
    std::size_t errors = 0, read_errors[3]{}, write_errors[3]{};
    for (std::size_t i = 0; i < total; ++i) {
        const u32 expected = (input[i] ^ 0xa55a1234u) + 17u;
        read_errors[i / words] += loaded[i] != input[i];
        write_errors[i / words] += stored[i] != expected;
        if (loaded[i] == input[i] && stored[i] == expected) continue;
        if (++errors <= 6)
            std::cerr << "offset=" << starts[i / words] + (i % words) * sizeof(u32)
                      << std::hex << " read=0x" << loaded[i] << " expected=0x" << input[i]
                      << " stored=0x" << stored[i] << " expected=0x" << expected << std::dec << '\n';
    }
    for (std::size_t b = 0; b < starts.size(); ++b) {
        std::cout << "offset=" << starts[b] << " words=" << words << " read_errors=" << read_errors[b]
                  << " write_errors=" << write_errors[b] << '\n';
    }
    if (errors) throw std::runtime_error("USM read/write mismatches: " + std::to_string(errors));
    std::cout << "PASS 4 GiB boundary: " << total << " loads and " << total << " stores\n";
}

int main(int argc, char** argv) try {
    const std::string opt = argc > 1 ? argv[1] : "";
    if (argc > 2 || (!opt.empty() && opt != "--large" && opt != "--graph" && opt != "--rounding" && opt != "--matrix")) {
        std::cerr << "Usage: sycl_probe [--large|--graph|--rounding|--matrix]\n";
        return 2;
    }
    std::cout << std::unitbuf;
    const char* relaxed = std::getenv("UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS");
    std::cout << "UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=" << (relaxed ? relaxed : "<unset>") << '\n';
    const auto gpu = find_a770();
    std::cout << "Driver=" << gpu.get_info<sycl::info::device::driver_version>()
              << " VRAM_bytes=" << gpu.get_info<sycl::info::device::global_mem_size>()
              << " max_mem_alloc_size=" << gpu.get_info<sycl::info::device::max_mem_alloc_size>() << '\n';
    sycl::queue q(gpu, [](sycl::exception_list errors) {
        for (const auto& e : errors) std::rethrow_exception(e);
    }, sycl::property_list{sycl::property::queue::in_order{}});
    check_arithmetic(q);
    if (opt == "--matrix") check_matrix(q);
    if (opt == "--rounding") check_rounding(q);
    if (opt == "--graph") check_graph(q);
    if (opt == "--large") check_large(q);
    q.wait_and_throw();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}
