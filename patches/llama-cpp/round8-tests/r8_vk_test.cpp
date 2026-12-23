#include "ggml.h"
#include "ggml-alloc.h"
#include "ggml-backend.h"
#include "ggml-cpu.h"
#include "ggml-vulkan.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void fill_rand(std::vector<float> & v, uint32_t seed, float scale = 1.0f) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-scale, scale);
    for (float & x : v) x = dist(rng);
}

static void quantize_tensor(ggml_type t, const std::vector<float> & src, std::vector<uint8_t> & dst, int64_t nrows, int64_t ncols) {
    dst.resize(ggml_row_size(t, ncols) * nrows);
    ggml_quantize_chunk(t, src.data(), dst.data(), 0, nrows, ncols, nullptr);
}

static void dequantize_tensor(ggml_type t, const std::vector<uint8_t> & src, std::vector<float> & dst, int64_t nrows, int64_t ncols) {
    dst.resize(nrows * ncols);
    const auto * tr = ggml_get_type_traits(t);
    const size_t rb = ggml_row_size(t, ncols);
    for (int64_t r = 0; r < nrows; ++r) {
        tr->to_float(src.data() + r * rb, dst.data() + r * ncols, ncols);
    }
}

static bool report(const char * name, const std::vector<float> & got, const std::vector<float> & ref, float tol, double us = -1.0) {
    float max_err = 0.0f;
    size_t max_i = 0;
    int nans = 0;
    double sq = 0.0;
    for (size_t i = 0; i < ref.size(); ++i) {
        if (!std::isfinite(got[i]) || !std::isfinite(ref[i])) {
            nans++;
            continue;
        }
        float d = std::fabs(got[i] - ref[i]);
        sq += double(d) * double(d);
        if (d > max_err) { max_err = d; max_i = i; }
    }
    double rmse = std::sqrt(sq / std::max<size_t>(1, ref.size()));
    bool ok = (nans == 0 && max_err <= tol);
    if (us >= 0.0) {
        printf("[%s] %-50s max_err=%.6g rmse=%.6g  %7.1f us\n",
               ok ? "PASS" : "FAIL", name, max_err, rmse, us);
    } else {
        printf("[%s] %-50s max_err=%.6g rmse=%.6g (at %zu: got=%.5f ref=%.5f)\n",
               ok ? "PASS" : "FAIL", name, max_err, rmse, max_i, got[max_i], ref[max_i]);
    }
    fflush(stdout);
    return ok;
}

// Single-backend Vulkan gallocr MOE_WEIGHTED_SUM test (also stresses aggressive memory reuse at T=58)
static bool test_moe_sum_single(ggml_backend_t vk, int64_t D, int64_t K, int64_t T, bool has_merge, bool has_extra) {
    std::vector<float> va(D * K * T), vb(D * K * T), vw(K * T), vex(D * T);
    fill_rand(va, 900 + (uint32_t)T, 1.0f);
    fill_rand(vb, 901 + (uint32_t)T, 1.0f);
    fill_rand(vw, 902 + (uint32_t)T, 0.5f);
    fill_rand(vex, 903 + (uint32_t)T, 1.0f);

    std::vector<float> ref(D * T, 0.0f);
    for (int64_t t = 0; t < T; ++t) {
        for (int64_t d = 0; d < D; ++d) {
            float acc = 0.0f;
            for (int64_t e = 0; e < K; ++e) {
                float x = va[(t * K + e) * D + d];
                if (has_merge) x += vb[(t * K + e) * D + d];
                float p = x * vw[t * K + e];
                acc = (e == 0) ? p : (acc + p);
            }
            if (has_extra) acc += vex[t * D + d];
            ref[t * D + d] = acc;
        }
    }

    ggml_init_params ip{ ggml_tensor_overhead() * 64 + ggml_graph_overhead(), nullptr, true };
    ggml_context * ctx = ggml_init(ip);
    ggml_tensor * ta = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, D, K, T);
    ggml_tensor * tb = has_merge ? ggml_new_tensor_3d(ctx, GGML_TYPE_F32, D, K, T) : nullptr;
    ggml_tensor * tw = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, 1, K, T);
    ggml_tensor * tex = has_extra ? ggml_new_tensor_2d(ctx, GGML_TYPE_F32, D, T) : nullptr;
    ggml_set_input(ta);
    if (tb) ggml_set_input(tb);
    ggml_set_input(tw);
    if (tex) ggml_set_input(tex);

    ggml_tensor * exps = has_merge ? ggml_add(ctx, ta, tb) : ta;
    ggml_tensor * mul = ggml_mul(ctx, exps, tw);
    std::vector<ggml_tensor *> vs(K);
    for (int64_t e = 0; e < K; ++e) vs[e] = ggml_view_2d(ctx, mul, D, T, mul->nb[2], (size_t)e * mul->nb[1]);
    ggml_tensor * cur = vs[0];
    for (int64_t e = 1; e < K; ++e) cur = ggml_add(ctx, cur, vs[e]);
    ggml_tensor * dst = has_extra ? ggml_add(ctx, cur, tex) : cur;
    ggml_set_output(dst);

    ggml_cgraph * gf = ggml_new_graph(ctx);
    for (int64_t e = 0; e < K; ++e) ggml_build_forward_expand(gf, vs[e]);
    ggml_build_forward_expand(gf, dst);

    ggml_gallocr_t ga = ggml_gallocr_new(ggml_backend_get_default_buffer_type(vk));
    ggml_gallocr_alloc_graph(ga, gf);
    for (int i = 0; i < ggml_graph_n_nodes(gf); ++i) ggml_graph_node(gf, i)->flags |= GGML_TENSOR_FLAG_COMPUTE;

    bool ok = true;
    std::vector<float> got(D * T);
    for (int iter = 0; iter < 5; ++iter) {
        // Re-upload inputs each iter because raw gallocr (without graph_optimize) legally aliases dst over dead inputs!
        ggml_backend_tensor_set(ta, va.data(), 0, ggml_nbytes(ta));
        if (tb) ggml_backend_tensor_set(tb, vb.data(), 0, ggml_nbytes(tb));
        ggml_backend_tensor_set(tw, vw.data(), 0, ggml_nbytes(tw));
        if (tex) ggml_backend_tensor_set(tex, vex.data(), 0, ggml_nbytes(tex));
        ggml_backend_graph_compute(vk, gf);
        ggml_backend_tensor_get(dst, got.data(), 0, ggml_nbytes(dst));
        for (size_t i = 0; i < ref.size(); ++i) {
            if (std::fabs(got[i] - ref[i]) > 1e-5f) { ok = false; break; }
        }
        if (!ok) break;
    }

    char label[96];
    snprintf(label, sizeof(label), "R8-3  MOE_SUM single m=%d ex=%d T=%lld", (int)has_merge, (int)has_extra, (long long)T);
    ok &= report(label, got, ref, 1e-5f);
    ggml_gallocr_free(ga);
    ggml_free(ctx);
    return ok;
}

// REAL 2-backend (Vulkan0 + CPU) ggml_backend_sched split-MoE test!
// Forces experts_b on CPU so ggml_backend_sched creates a cross-backend input_cpy on Vulkan0,
// exercising BOTH ggml-backend.cpp resolve_keep(alloc_deps) AND ggml-vulkan.cpp overlap guard!
static bool test_moe_sum_2backend(ggml_backend_t vk, ggml_backend_t cpu, int64_t D, int64_t K, int64_t T) {
    std::vector<float> va(D * K * T), vb(D * K * T), vw(K * T), vex(D * T);
    fill_rand(va, 1900 + (uint32_t)T, 1.0f);
    fill_rand(vb, 1901 + (uint32_t)T, 1.0f);
    fill_rand(vw, 1902 + (uint32_t)T, 0.5f);
    fill_rand(vex, 1903 + (uint32_t)T, 1.0f);

    std::vector<float> ref(D * T, 0.0f);
    for (int64_t t = 0; t < T; ++t) {
        for (int64_t d = 0; d < D; ++d) {
            float acc = 0.0f;
            for (int64_t e = 0; e < K; ++e) {
                float x = va[(t * K + e) * D + d] + vb[(t * K + e) * D + d];
                float p = x * vw[t * K + e];
                acc = (e == 0) ? p : (acc + p);
            }
            ref[t * D + d] = acc + vex[t * D + d];
        }
    }

    ggml_backend_t backends[2] = { vk, cpu };
    ggml_backend_buffer_type_t bufts[2] = {
        ggml_backend_get_default_buffer_type(vk),
        ggml_backend_get_default_buffer_type(cpu),
    };
    ggml_backend_sched_t sched = ggml_backend_sched_new(backends, bufts, 2, 1024, false, true);

    ggml_init_params ip{ ggml_tensor_overhead() * 96 + ggml_graph_overhead(), nullptr, true };
    ggml_context * ctx = ggml_init(ip);
    ggml_tensor * ta_in  = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, D, K, T);
    ggml_tensor * tb_in  = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, D, K, T);
    ggml_tensor * tw     = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, 1, K, T);
    ggml_tensor * tex_in = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, D, T);
    ggml_set_input(ta_in);
    ggml_set_input(tb_in);
    ggml_set_input(tw);
    ggml_set_input(tex_in);

    // Produce experts_a on Vulkan0, experts_b on CPU (exact Qwen4 split-MoE topology!)
    ggml_tensor * ta = ggml_scale(ctx, ta_in, 1.0f);
    ggml_tensor * tb = ggml_scale(ctx, tb_in, 1.0f);
    ggml_tensor * tex = ggml_scale(ctx, tex_in, 1.0f);

    ggml_tensor * exps = ggml_add(ctx, ta, tb);
    ggml_tensor * mul  = ggml_mul(ctx, exps, tw);
    std::vector<ggml_tensor *> vs(K);
    for (int64_t e = 0; e < K; ++e) vs[e] = ggml_view_2d(ctx, mul, D, T, mul->nb[2], (size_t)e * mul->nb[1]);
    ggml_tensor * cur = vs[0];
    for (int64_t e = 1; e < K; ++e) cur = ggml_add(ctx, cur, vs[e]);
    ggml_tensor * dst = ggml_add(ctx, cur, tex);
    ggml_tensor * final_out = ggml_scale(ctx, dst, 1.0f); // downstream Vulkan node so dst isn't a graph output
    ggml_set_output(final_out);

    ggml_cgraph * gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, ta);
    ggml_build_forward_expand(gf, tb);
    ggml_build_forward_expand(gf, tex);
    for (int64_t e = 0; e < K; ++e) ggml_build_forward_expand(gf, vs[e]);
    ggml_build_forward_expand(gf, final_out);

    ggml_backend_sched_set_tensor_backend(sched, ta_in,  vk);
    ggml_backend_sched_set_tensor_backend(sched, ta,     vk);
    ggml_backend_sched_set_tensor_backend(sched, tb_in,  cpu);
    ggml_backend_sched_set_tensor_backend(sched, tb,     cpu);
    ggml_backend_sched_set_tensor_backend(sched, tw,     vk);
    ggml_backend_sched_set_tensor_backend(sched, tex_in, vk);
    ggml_backend_sched_set_tensor_backend(sched, tex,    vk);
    ggml_backend_sched_set_tensor_backend(sched, exps,   vk);
    ggml_backend_sched_set_tensor_backend(sched, mul,    vk);
    ggml_backend_sched_set_tensor_backend(sched, dst,    vk);
    ggml_backend_sched_set_tensor_backend(sched, final_out, vk);

    if (!ggml_backend_sched_alloc_graph(sched, gf)) {
        fprintf(stderr, "sched_alloc_graph failed!\n");
        ggml_backend_sched_free(sched);
        ggml_free(ctx);
        return false;
    }

    ggml_backend_tensor_set(ta_in,  va.data(),  0, ggml_nbytes(ta_in));
    ggml_backend_tensor_set(tb_in,  vb.data(),  0, ggml_nbytes(tb_in));
    ggml_backend_tensor_set(tw,     vw.data(),  0, ggml_nbytes(tw));
    ggml_backend_tensor_set(tex_in, vex.data(), 0, ggml_nbytes(tex_in));

    bool ok = true;
    std::vector<float> got(D * T);
    for (int iter = 0; iter < 5; ++iter) {
        ggml_backend_sched_graph_compute(sched, gf);
        ggml_backend_tensor_get(final_out, got.data(), 0, ggml_nbytes(final_out));
        for (size_t i = 0; i < ref.size(); ++i) {
            if (std::fabs(got[i] - ref[i]) > 1e-5f) { ok = false; break; }
        }
        if (!ok) break;
    }

    char label[96];
    snprintf(label, sizeof(label), "R8-3  MOE_SUM 2-BACKEND (CPU+VK) T=%lld", (long long)T);
    ok &= report(label, got, ref, 1e-5f);
    ggml_backend_sched_free(sched);
    ggml_free(ctx);
    return ok;
}

static bool test_rms(ggml_backend_t vk, const char * name, int64_t ne0, int64_t ne1, int64_t ne2, bool do_mul, bool misalign4) {
    const int64_t pad = misalign4 ? 1 : 0;
    const int64_t stride0 = ne0 + pad;
    std::vector<float> x_raw(stride0 * ne1 * ne2), w(ne0);
    fill_rand(x_raw, 700 + (uint32_t)ne0 + (uint32_t)do_mul, 1.5f);
    fill_rand(w, 701 + (uint32_t)ne0, 0.8f);

    const float eps = 1e-6f;
    std::vector<float> ref(ne0 * ne1 * ne2);
    for (int64_t r = 0; r < ne1 * ne2; ++r) {
        double ss = 0.0;
        for (int64_t c = 0; c < ne0; ++c) {
            float v = x_raw[r * stride0 + pad + c];
            ss += double(v) * double(v);
        }
        float inv = 1.0f / std::sqrt(float(ss / double(ne0)) + eps);
        for (int64_t c = 0; c < ne0; ++c) {
            float y = x_raw[r * stride0 + pad + c] * inv;
            if (do_mul) y *= w[c];
            ref[r * ne0 + c] = y;
        }
    }

    ggml_init_params ip{ ggml_tensor_overhead() * 24 + ggml_graph_overhead(), nullptr, true };
    ggml_context * ctx = ggml_init(ip);
    ggml_tensor * tx_raw = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, stride0, ne1, ne2);
    ggml_tensor * tx = misalign4
        ? ggml_view_3d(ctx, tx_raw, ne0, ne1, ne2, tx_raw->nb[1], tx_raw->nb[2], sizeof(float))
        : tx_raw;
    ggml_tensor * tw = do_mul ? ggml_new_tensor_1d(ctx, GGML_TYPE_F32, ne0) : nullptr;
    ggml_tensor * rn = ggml_rms_norm(ctx, tx, eps);
    ggml_tensor * d  = do_mul ? ggml_mul(ctx, rn, tw) : rn;
    ggml_cgraph * gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, d);

    ggml_backend_buffer_t buf = ggml_backend_alloc_ctx_tensors(ctx, vk);
    ggml_backend_tensor_set(tx_raw, x_raw.data(), 0, ggml_nbytes(tx_raw));
    if (tw) ggml_backend_tensor_set(tw, w.data(), 0, ggml_nbytes(tw));

    ggml_backend_graph_compute(vk, gf);
    std::vector<float> got(ne0 * ne1 * ne2);
    ggml_backend_tensor_get(d, got.data(), 0, ggml_nbytes(d));
    ggml_backend_buffer_free(buf);
    ggml_free(ctx);
    return report(name, got, ref, 1e-5f);
}

static bool test_mmid(ggml_backend_t vk, const char * name, ggml_type a_type, int64_t M, int64_t K, int64_t E, int64_t K_used, int64_t ne11, int64_t n_tok, bool with_skip) {
    std::vector<float> a_f32(E * M * K), b_f32(n_tok * ne11 * K);
    fill_rand(a_f32, 300 + (uint32_t)a_type + (uint32_t)M, 0.4f);
    fill_rand(b_f32, 400 + (uint32_t)n_tok, 0.4f);
    std::vector<uint8_t> a_q;
    std::vector<float> a_dq;
    quantize_tensor(a_type, a_f32, a_q, E * M, K);
    dequantize_tensor(a_type, a_q, a_dq, E * M, K);

    std::vector<int32_t> ids_v(K_used * n_tok);
    std::mt19937 rng(555 + (uint32_t)n_tok);
    for (int64_t t = 0; t < n_tok; ++t) {
        for (int64_t k = 0; k < K_used; ++k) {
            if (with_skip && ((t + k) % 3 == 0)) ids_v[t * K_used + k] = -1;
            else ids_v[t * K_used + k] = (int32_t)(rng() % E);
        }
    }

    std::vector<float> ref(M * K_used * n_tok, 0.0f);
    for (int64_t t = 0; t < n_tok; ++t) {
        for (int64_t ku = 0; ku < K_used; ++ku) {
            int32_t eid = ids_v[t * K_used + ku];
            if (eid < 0) continue;
            int64_t b_slot = ku % ne11;
            const float * bv = &b_f32[(t * ne11 + b_slot) * K];
            for (int64_t m = 0; m < M; ++m) {
                const float * av = &a_dq[(eid * M + m) * K];
                double s = 0.0;
                for (int64_t kk = 0; kk < K; ++kk) s += double(av[kk]) * double(bv[kk]);
                ref[(t * K_used + ku) * M + m] = float(s);
            }
        }
    }

    ggml_init_params ip{ ggml_tensor_overhead() * 16 + ggml_graph_overhead(), nullptr, true };
    ggml_context * ctx = ggml_init(ip);
    ggml_tensor * a = ggml_new_tensor_3d(ctx, a_type, K, M, E);
    ggml_tensor * b = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, K, ne11, n_tok);
    ggml_tensor * ids = ggml_new_tensor_2d(ctx, GGML_TYPE_I32, K_used, n_tok);
    ggml_tensor * d = ggml_mul_mat_id(ctx, a, b, ids);
    ggml_cgraph * gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, d);

    ggml_backend_buffer_t buf = ggml_backend_alloc_ctx_tensors(ctx, vk);
    ggml_backend_tensor_set(a, a_q.data(), 0, a_q.size());
    ggml_backend_tensor_set(b, b_f32.data(), 0, ggml_nbytes(b));
    ggml_backend_tensor_set(ids, ids_v.data(), 0, ggml_nbytes(ids));

    ggml_backend_graph_compute(vk, gf);
    std::vector<float> got(M * K_used * n_tok);
    ggml_backend_tensor_get(d, got.data(), 0, ggml_nbytes(d));
    ggml_backend_buffer_free(buf);
    ggml_free(ctx);
    return report(name, got, ref, 1e-3f);
}

static bool test_mmv(ggml_backend_t vk, const char * name, ggml_type a_type, int64_t M, int64_t K, int64_t N) {
    std::vector<float> a_f32(M * K), b_f32(N * K);
    fill_rand(a_f32, 100 + (uint32_t)M + (uint32_t)a_type, 0.5f);
    fill_rand(b_f32, 200 + (uint32_t)K + (uint32_t)N, 0.5f);
    std::vector<uint8_t> a_q;
    std::vector<float> a_dq;
    if (a_type == GGML_TYPE_F32) a_dq = a_f32;
    else { quantize_tensor(a_type, a_f32, a_q, M, K); dequantize_tensor(a_type, a_q, a_dq, M, K); }

    std::vector<float> ref(M * N, 0.0f);
    for (int64_t n = 0; n < N; ++n) {
        for (int64_t m = 0; m < M; ++m) {
            double s = 0.0;
            for (int64_t k = 0; k < K; ++k) s += double(a_dq[m * K + k]) * double(b_f32[n * K + k]);
            ref[n * M + m] = float(s);
        }
    }

    ggml_init_params ip{ ggml_tensor_overhead() * 16 + ggml_graph_overhead(), nullptr, true };
    ggml_context * ctx = ggml_init(ip);
    ggml_tensor * a = ggml_new_tensor_2d(ctx, a_type, K, M);
    ggml_tensor * b = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, K, N);
    ggml_tensor * d = ggml_mul_mat(ctx, a, b);
    ggml_cgraph * gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, d);

    ggml_backend_buffer_t buf = ggml_backend_alloc_ctx_tensors(ctx, vk);
    if (a_type == GGML_TYPE_F32) ggml_backend_tensor_set(a, a_f32.data(), 0, ggml_nbytes(a));
    else ggml_backend_tensor_set(a, a_q.data(), 0, a_q.size());
    ggml_backend_tensor_set(b, b_f32.data(), 0, ggml_nbytes(b));

    ggml_backend_graph_compute(vk, gf);
    std::vector<float> got(M * N);
    ggml_backend_tensor_get(d, got.data(), 0, ggml_nbytes(d));
    ggml_backend_buffer_free(buf);
    ggml_free(ctx);
    return report(name, got, ref, 1e-3f);
}

int main() {
    ggml_backend_t vk = ggml_backend_vk_init(0);
    ggml_backend_t cpu = ggml_backend_cpu_init();
    if (!vk || !cpu) { fprintf(stderr, "Backend init failed\n"); return 1; }
    ggml_backend_cpu_set_n_threads(cpu, 4);

    bool all = true;
    // R8-1: Q6_K dense barrier-free subgroupShuffle + rows=2 (N=1, N=2)
    all &= test_mmv(vk, "R8-1  Q6_K dense M=8192 K=2048 N=1 (MTP lm)",  GGML_TYPE_Q6_K, 8192, 2048, 1);
    all &= test_mmv(vk, "R8-1  Q6_K dense M=8192 K=2048 N=2 (Main lm)", GGML_TYPE_Q6_K, 8192, 2048, 2);
    all &= test_mmv(vk, "R8-1  Q6_K dense M=2048 K=512  N=2",           GGML_TYPE_Q6_K, 2048, 512,  2);

    // R8-2: Batched MMID + Q4_K wg=16/rows=4 + Q6_K shuffle (decode T=2 & prefill T=8 across mul_mat_vec/q4_k/q5_k/q6_k)
    all &= test_mmid(vk, "R8-2  MMID Q4_K M=512  K=2048 T=2 (gate/up)", GGML_TYPE_Q4_K, 512,  2048, 16, 8, 1, 2, true);
    all &= test_mmid(vk, "R8-2  MMID Q4_K M=2048 K=512  T=2 (down)",    GGML_TYPE_Q4_K, 2048, 512,  16, 8, 8, 2, true);
    all &= test_mmid(vk, "R8-2  MMID Q6_K M=2048 K=512  T=2 (down6k)",  GGML_TYPE_Q6_K, 2048, 512,  16, 8, 8, 2, true);
    all &= test_mmid(vk, "R8-2  MMID Q8_0 M=512  K=2048 T=2 (stdq)",    GGML_TYPE_Q8_0, 512,  2048, 16, 8, 1, 2, true);
    all &= test_mmid(vk, "R8-2  MMID Q5_K M=512  K=2048 T=2 (q5k)",     GGML_TYPE_Q5_K, 512,  2048, 16, 8, 1, 2, true);
    all &= test_mmid(vk, "R8-2  MMID Q4_K M=512  K=2048 T=8 (batch)",   GGML_TYPE_Q4_K, 512,  2048, 16, 8, 1, 8, true);

    // R8-3: Fused MOE_WEIGHTED_SUM single-backend + REAL 2-BACKEND (CPU+VK) split-MoE at T=2 & T=58!
    all &= test_moe_sum_single(vk, 2048, 8, 2,  true,  true);
    all &= test_moe_sum_single(vk, 2048, 8, 58, true,  true);
    all &= test_moe_sum_single(vk, 2048, 8, 2,  false, true);
    all &= test_moe_sum_single(vk, 2048, 8, 2,  false, false);
    all &= test_moe_sum_2backend(vk, cpu, 2048, 8, 2);
    all &= test_moe_sum_2backend(vk, cpu, 2048, 8, 58);

    // R8-4: Register-cached vec4 RMS_NORM & RMS_NORM_MUL (exact Qwen4 shapes + misaligned fallback)
    all &= test_rms(vk, "R8-4  RMS_NORM_MUL 2048x4x2 (hc_norm)",   2048, 4,  2, true,  false);
    all &= test_rms(vk, "R8-4  RMS_NORM_MUL 256x16x2 (q_norm)",    256,  16, 2, true,  false);
    all &= test_rms(vk, "R8-4  RMS_NORM_MUL 128x32x2 (ssm_norm)",  128,  32, 2, true,  false);
    all &= test_rms(vk, "R8-4  RMS_NORM     2048x4x2 (no mul)",    2048, 4,  2, false, false);
    all &= test_rms(vk, "R8-4  RMS_NORM_MUL 256x16x2 (misalign4)", 256,  16, 2, true,  true);

    ggml_backend_free(cpu);
    ggml_backend_free(vk);
    printf("\nSUMMARY: %s\n", all ? "ALL PASS" : "FAILURE DETECTED");
    return all ? 0 : 1;
}
