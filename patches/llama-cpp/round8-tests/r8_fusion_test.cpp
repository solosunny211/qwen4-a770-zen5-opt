// Adversarial C++ unit tests for Round 8 MOE_WEIGHTED_SUM graph fusion matcher & Vulkan SPIR-V math.
#include "ggml-vulkan-common.h"
#include "r8-shaders.hpp"
#include "r8-kernels.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// Stub get_misalign_bytes for offline graph-only testing (ctx == nullptr tests don't call it,
// non-null test passes fake ctx; we only test ctx == nullptr and also test check_use_counts=true).
uint32_t get_misalign_bytes(const ggml_backend_vk_context *, const ggml_tensor *) { return 0; }

struct graph_arena {
    ggml_context * ctx = nullptr;
    ggml_cgraph  * gf  = nullptr;

    graph_arena() {
        ggml_init_params p{};
        p.mem_size   = 4 * 1024 * 1024;
        p.mem_buffer = nullptr;
        p.no_alloc   = true;
        ctx = ggml_init(p);
        gf  = ggml_new_graph_custom(ctx, 256, false);
    }
    ~graph_arena() { ggml_free(ctx); }
};

static void mark_all_compute(ggml_cgraph * gf) {
    for (int i = 0; i < gf->n_nodes; ++i) {
        gf->nodes[i]->flags |= GGML_TENSOR_FLAG_COMPUTE;
    }
}

static ggml_tensor * build_moe_pattern(
        graph_arena & a, int64_t E, int64_t K, int64_t T,
        bool with_merge, bool with_extra, bool swap_extra_order,
        ggml_tensor ** out_mul = nullptr, ggml_tensor ** out_merge = nullptr,
        ggml_tensor ** out_moe = nullptr) {
    ggml_tensor * hot = ggml_new_tensor_3d(a.ctx, GGML_TYPE_F32, E, K, T);
    ggml_tensor * cur = hot;
    if (with_merge) {
        ggml_tensor * cold = ggml_new_tensor_3d(a.ctx, GGML_TYPE_F32, E, K, T);
        cur = ggml_add(a.ctx, hot, cold);
        if (out_merge) *out_merge = cur;
    }
    ggml_tensor * w = ggml_new_tensor_3d(a.ctx, GGML_TYPE_F32, 1, K, T);
    ggml_tensor * weighted = ggml_mul(a.ctx, cur, w);
    if (out_mul) *out_mul = weighted;
    ggml_build_forward_expand(a.gf, weighted);

    std::vector<ggml_tensor *> views(K);
    for (int64_t i = 0; i < K; ++i) {
        views[i] = ggml_view_2d(a.ctx, weighted, E, T, weighted->nb[2], (size_t)i * weighted->nb[1]);
        ggml_build_forward_expand(a.gf, views[i]);
    }
    ggml_tensor * moe = views[0];
    for (int64_t i = 1; i < K; ++i) {
        moe = ggml_add(a.ctx, moe, views[i]);
        ggml_build_forward_expand(a.gf, moe);
    }
    if (out_moe) *out_moe = moe;
    ggml_tensor * fin = moe;
    if (with_extra) {
        ggml_tensor * shexp = ggml_new_tensor_2d(a.ctx, GGML_TYPE_F32, E, T);
        fin = swap_extra_order ? ggml_add(a.ctx, shexp, moe) : ggml_add(a.ctx, moe, shexp);
        ggml_build_forward_expand(a.gf, fin);
    }
    mark_all_compute(a.gf);
    return fin;
}

int main() {
    // Test 1: Split layer (merge + 8 experts + shexp) -> 18 nodes fused!
    {
        graph_arena a;
        ggml_tensor * fin = build_moe_pattern(a, 2048, 8, 2, true, true, false);
        assert(a.gf->n_nodes == 18);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && m.has_merge && m.has_extra && m.n_nodes == 18 && m.n_experts == 8 && m.dst == fin);
    }
    // Test 2: Full-GPU layer (no merge + 8 experts + shexp, swapped operand order) -> 17 nodes fused!
    {
        graph_arena a;
        ggml_tensor * fin = build_moe_pattern(a, 2048, 8, 2, false, true, true);
        assert(a.gf->n_nodes == 17);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && !m.has_merge && m.has_extra && m.n_nodes == 17 && m.n_experts == 8 && m.dst == fin);
    }
    // Test 3: Split layer without shexp (e.g. Qwen3-MoE without shared expert) -> 17 nodes fused!
    {
        graph_arena a;
        ggml_tensor * fin = build_moe_pattern(a, 2048, 8, 2, true, false, false);
        assert(a.gf->n_nodes == 17);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && m.has_merge && !m.has_extra && m.n_nodes == 17 && m.n_experts == 8 && m.dst == fin);
    }
    // Test 4: Direct without shexp, K=2 (e.g. Mixtral 8x7B), T=1 -> 5 nodes fused!
    {
        graph_arena a;
        ggml_tensor * fin = build_moe_pattern(a, 4096, 2, 1, false, false, false);
        assert(a.gf->n_nodes == 5);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && !m.has_merge && !m.has_extra && m.n_nodes == 5 && m.n_experts == 2 && m.dst == fin);
    }
    // Test 5: Adversarial - extra consumer on `weighted` (use_count == K + 1) MUST REJECT!
    {
        graph_arena a;
        ggml_tensor * mul = nullptr;
        build_moe_pattern(a, 2048, 8, 2, true, true, false, &mul);
        ggml_tensor * leak = ggml_scale(a.ctx, mul, 2.0f);
        ggml_build_forward_expand(a.gf, leak);
        mark_all_compute(a.gf);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(!m.matched);
    }
    // Test 6: Adversarial - extra consumer on `merge_add` MUST REJECT merge_add fusion (may still fuse from mul)!
    {
        graph_arena a;
        ggml_tensor * merge = nullptr;
        build_moe_pattern(a, 2048, 8, 2, true, true, false, nullptr, &merge);
        ggml_tensor * leak = ggml_scale(a.ctx, merge, 2.0f);
        ggml_build_forward_expand(a.gf, leak);
        mark_all_compute(a.gf);
        auto m0 = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(!m0.matched);
        auto m1 = r8::match_moe_weighted_sum(nullptr, a.gf, 1, true);
        assert(m1.matched && !m1.has_merge && m1.has_extra && m1.n_nodes == 17);
    }
    // Test 7: Adversarial - extra consumer on `moe_out` MUST NOT absorb trailing ADD, but CAN fuse up to `moe_out`!
    {
        graph_arena a;
        ggml_tensor * moe = nullptr;
        build_moe_pattern(a, 2048, 8, 2, false, true, false, nullptr, nullptr, &moe);
        ggml_tensor * leak = ggml_scale(a.ctx, moe, 2.0f);
        ggml_build_forward_expand(a.gf, leak);
        mark_all_compute(a.gf);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && !m.has_merge && !m.has_extra && m.n_nodes == 16 && m.dst == moe);
    }
    // Test 8: Adversarial - non-multiple-of-4 n_embd MUST REJECT!
    {
        graph_arena a;
        build_moe_pattern(a, 2050, 8, 2, false, false, false);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(!m.matched);
    }
    // Test 9: Adversarial - K=13 (> 12) MUST REJECT (keeps bitmask safe < 31)!
    {
        graph_arena a;
        build_moe_pattern(a, 2048, 13, 2, false, false, false);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(!m.matched);
    }
    // Test 10: Prefill batch T=58 split layer with merge+extra -> 18 nodes fused, dst == fin!
    {
        graph_arena a;
        ggml_tensor * fin = build_moe_pattern(a, 2048, 8, 58, true, true, false);
        assert(a.gf->n_nodes == 18);
        auto m = r8::match_moe_weighted_sum(nullptr, a.gf, 0, true);
        assert(m.matched && m.has_merge && m.has_extra && m.n_nodes == 18 && m.n_experts == 8 && m.dst == fin);
    }

    printf("r8_fusion_test: ALL 10/10 TESTS PASSED (MOE_WEIGHTED_SUM fusion adversarial + prefill checks)\n");
    return 0;
}
