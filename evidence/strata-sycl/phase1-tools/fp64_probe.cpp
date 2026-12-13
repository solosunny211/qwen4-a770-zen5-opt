// Separate capability test so a rejected AOT link cannot block other probes.
#include <sycl/sycl.hpp>
#include <cstdio>
int main() try {
    sycl::queue q(sycl::gpu_selector_v);
    const bool supported=q.get_device().has(sycl::aspect::fp64);
    std::printf("SYCL fp64 feature flag: %s\n", supported ? "yes" : "no");
    if (!supported) return 2;
    double* p=sycl::malloc_device<double>(1,q);
    if (!p) return 3;
    double x = 9.0;
    q.memcpy(p,&x,sizeof(double)).wait_and_throw();
    q.single_task([=]() { p[0]=1.0 / sycl::sqrt(p[0]); }).wait_and_throw();
    q.memcpy(&x,p,sizeof(double)).wait_and_throw();
    sycl::free(p,q);
    return x == 1.0/3.0 ? 0 : 1;
} catch (const std::exception& e) {
    std::fprintf(stderr,"FP64 probe: %s\n", e.what());
    return 4;
}
