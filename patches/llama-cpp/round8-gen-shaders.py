"""Compile and spirv-val validate all Round 8 v2 A770 Vulkan shaders into r8-shaders.hpp."""
from pathlib import Path
import concurrent.futures
import subprocess as sp

HERE = Path(__file__).resolve().parents[1]
R8_SHADERS = HERE / "src/ggml/src/ggml-vulkan/shaders"
UPSTREAM_SHADERS = Path(r"F:\LocalLLM\llama.cpp-src\ggml\src\ggml-vulkan\vulkan-shaders")
BUILD_SHADERS = HERE / "build/shaders"
GLSLC = r"C:\VulkanSDK\1.4.363.0\Bin\glslc.exe"
SPIRV_VAL = r"C:\VulkanSDK\1.4.363.0\Bin\spirv-val.exe"

BASE_F32_B = {"FLOAT_TYPE": "float", "FLOAT_TYPEV2": "vec2", "B_TYPE": "float", "B_TYPEV2": "vec2", "B_TYPEV4": "vec4", "D_TYPE": "float"}
BASE_F16_B = {"FLOAT_TYPE": "float", "FLOAT_TYPEV2": "vec2", "B_TYPE": "float16_t", "B_TYPEV2": "f16vec2", "B_TYPEV4": "f16vec4", "D_TYPE": "float"}

def resolve_shader(fname: str) -> Path:
    p = R8_SHADERS / fname
    if p.exists():
        return p
    p2 = UPSTREAM_SHADERS / fname
    assert p2.exists(), f"Missing shader: {fname}"
    return p2

def build_specs():
    specs = []
    def add(name, shader, defs):
        specs.append((name, resolve_shader(shader), defs))

    # 1. R8-1: Barrier-free, SLM-free subgroupShuffle Q6_K dense mul_mat_vec (LM Head 1.63x @ rows=2)
    for b_tag, b_dict in [("f32", BASE_F32_B), ("f16", BASE_F16_B)]:
        for r_tag, r_defs in [("_sg", {"USE_SUBGROUP_ADD": "1"}), ("_sg_nosh", {"USE_SUBGROUP_ADD_NO_SHMEM": "1"})]:
            d = {**b_dict, **r_defs, "R8_SUBGROUP_SHUFFLE": "1", "DATA_A_Q6_K": "1"}
            add(f"r8_mmv_q6_k_{b_tag}_f32{r_tag}", "mul_mat_vec_q6_k.comp", d)

    # 2. R8-2: Single-dispatch batched MUL_MAT_ID (groups_y = nei0 * nei1) across 13 standard GGUF types
    #    (uses upstream mul_mat_vec.comp / mul_mat_vec_q4_k.comp with zero register bloat,
    #     and barrier-free subgroupShuffle mul_mat_vec_q6_k.comp for Q6_K)
    mmid_types = [
        ("f32",  "mul_mat_vec.comp",      {}),
        ("f16",  "mul_mat_vec.comp",      {}),
        ("bf16", "mul_mat_vec.comp",      {}),
        ("q4_0", "mul_mat_vec.comp",      {}),
        ("q4_1", "mul_mat_vec.comp",      {}),
        ("q5_0", "mul_mat_vec.comp",      {}),
        ("q5_1", "mul_mat_vec.comp",      {}),
        ("q8_0", "mul_mat_vec.comp",      {}),
        ("q2_k", "mul_mat_vec_q2_k.comp", {}),
        ("q3_k", "mul_mat_vec_q3_k.comp", {}),
        ("q4_k", "mul_mat_vec_q4_k.comp", {}),
        ("q5_k", "mul_mat_vec_q5_k.comp", {}),
        ("q6_k", "mul_mat_vec_q6_k.comp", {"R8_SUBGROUP_SHUFFLE": "1"}),
    ]
    for tname, sfile, extra in mmid_types:
        for r_tag, r_defs in [("_sg", {"USE_SUBGROUP_ADD": "1"}), ("_sg_nosh", {"USE_SUBGROUP_ADD_NO_SHMEM": "1"})]:
            d = {**BASE_F32_B, **r_defs, **extra, "MUL_MAT_ID": "1", "R8_MMID_BATCH": "1", f"DATA_A_{tname.upper()}": "1"}
            add(f"r8_mmv_id_{tname}_f32{r_tag}", sfile, d)

    # 3. R8-3: Fused vec4 MOE_WEIGHTED_SUM (up to 18 ops -> 1 dispatch, 1.87x)
    add("r8_moe_weighted_sum_f32", "moe_weighted_sum.comp", {})

    # 4. R8-4: Register-cached vec4 RMS_NORM / RMS_NORM_MUL (single data_a load, 1.22-1.30x)
    add("r8_rms_norm_vec4_f32", "rms_norm_vec4.comp", {
        "A_TYPE": "float", "B_TYPE": "float", "D_TYPE": "float", "FLOAT_TYPE": "float",
    })

    return specs

def compile_one(spec):
    name, spath, defs = spec
    spv = BUILD_SHADERS / f"{name}.spv"
    # IMPORTANT: glslc searches the directory of the input .comp file BEFORE -I dirs!
    # Stage upstream .comp files into BUILD_SHADERS/_stage/ (which has NO mul_mat_vec_base.glsl)
    # so #include "mul_mat_vec_base.glsl" ALWAYS resolves to R8_SHADERS first.
    compile_src = spath
    if spath.parent == UPSTREAM_SHADERS:
        stage_dir = BUILD_SHADERS / "_stage"
        stage_dir.mkdir(parents=True, exist_ok=True)
        compile_src = stage_dir / spath.name
        src_bytes = spath.read_bytes()
        if not compile_src.exists() or compile_src.read_bytes() != src_bytes:
            compile_src.write_bytes(src_bytes)

    base_cmd = [
        GLSLC,
        "-fshader-stage=compute",
        "--target-env=vulkan1.2",
        "-I", str(R8_SHADERS),
        "-I", str(UPSTREAM_SHADERS),
    ]
    for k, v in sorted(defs.items()):
        base_cmd.append(f"-D{k}={v}")

    # Hard verification: every R8_MMID_BATCH shader MUST preprocess R8's batched get_offsets!
    if defs.get("R8_MMID_BATCH") == "1":
        pre = sp.run(base_cmd + ["-E", str(compile_src)],
                     stdout=sp.PIPE, stderr=sp.STDOUT, creationflags=sp.CREATE_NO_WINDOW)
        pre_txt = pre.stdout.decode("utf-8", errors="replace")
        if pre.returncode != 0 or "gl_WorkGroupID.y / p.nei0" not in pre_txt:
            raise RuntimeError(f"R8_MMID_BATCH include check FAILED for {name} (did not include R8 mul_mat_vec_base.glsl)!")

    cmd = list(base_cmd)
    if "bf16" not in name:
        cmd.append("-O")
    cmd.extend([str(compile_src), "-o", str(spv)])
    r = sp.run(cmd, stdout=sp.PIPE, stderr=sp.STDOUT, creationflags=sp.CREATE_NO_WINDOW)
    if r.returncode != 0:
        raise RuntimeError(f"glslc failed for {name}:\n{r.stdout.decode('utf-8', errors='replace')}")
    r2 = sp.run([SPIRV_VAL, "--target-env", "vulkan1.2", str(spv)],
                stdout=sp.PIPE, stderr=sp.STDOUT, creationflags=sp.CREATE_NO_WINDOW)
    if r2.returncode != 0:
        raise RuntimeError(f"spirv-val failed for {name}:\n{r2.stdout.decode('utf-8', errors='replace')}")
    data = spv.read_bytes()
    assert len(data) > 0 and len(data) % 4 == 0
    return name, data

def main():
    BUILD_SHADERS.mkdir(parents=True, exist_ok=True)
    specs = build_specs()
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        for res in ex.map(compile_one, specs):
            results.append(res)

    hpp_lines = [
        "#pragma once",
        "#include <cstdint>",
        "#include <cstddef>",
        "// Auto-generated by round8/engine/scripts/gen_shaders.py (validated with spirv-val).",
        "",
    ]
    cpp_lines = [
        '#include "r8-shaders.hpp"',
        "",
    ]
    total_bytes = 0
    for name, data in results:
        total_bytes += len(data)
        hpp_lines.append(f"extern const uint32_t {name}_data[{len(data)//4}];")
        hpp_lines.append(f"static constexpr size_t {name}_len = {len(data)};")
        words = [int.from_bytes(data[i:i+4], "little") for i in range(0, len(data), 4)]
        cpp_lines.append(f"const uint32_t {name}_data[{len(words)}] = {{")
        for i in range(0, len(words), 12):
            cpp_lines.append("    " + ", ".join(f"0x{w:08x}u" for w in words[i:i+12]) + ",")
        cpp_lines.append("};")
        cpp_lines.append("")

    (BUILD_SHADERS / "r8-shaders.hpp").write_text("\n".join(hpp_lines) + "\n", encoding="utf-8")
    (BUILD_SHADERS / "r8-shaders.cpp").write_text("\n".join(cpp_lines) + "\n", encoding="utf-8")
    print(f"OK: compiled & spirv-val validated {len(results)} shaders ({total_bytes:,} bytes SPIR-V).")

if __name__ == "__main__":
    main()
