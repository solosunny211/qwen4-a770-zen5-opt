import struct
import sys
import json
from collections import defaultdict

GGML_TYPES = {
    0: ("F32", 1, 4),
    1: ("F16", 1, 2),
    2: ("Q4_0", 32, 18),
    3: ("Q4_1", 32, 20),
    6: ("Q5_0", 32, 22),
    7: ("Q5_1", 32, 24),
    8: ("Q8_0", 32, 34),
    9: ("Q8_1", 32, 36),
    10: ("Q2_K", 256, 84),
    11: ("Q3_K", 256, 110),
    12: ("Q4_K", 256, 144),
    13: ("Q5_K", 256, 176),
    14: ("Q6_K", 256, 210),
    15: ("Q8_K", 256, 292),
    16: ("IQ2_XXS", 256, 66),
    17: ("IQ2_XS", 256, 74),
    18: ("IQ3_XXS", 256, 98),
    19: ("IQ1_S", 256, 50),
    20: ("IQ4_NL", 32, 18),
    21: ("IQ3_S", 256, 110),
    22: ("IQ2_S", 256, 82),
    23: ("IQ4_XS", 256, 136),
    24: ("I8", 1, 1),
    25: ("I16", 1, 2),
    26: ("I32", 1, 4),
    27: ("I64", 1, 8),
    28: ("F64", 1, 8),
    29: ("IQ1_M", 256, 56),
    30: ("BF16", 1, 2),
    34: ("TQ1_0", 256, 54),
    35: ("TQ2_0", 256, 66),
    39: ("MXFP4", 32, 17),
}

def read_str(f):
    n = struct.unpack("<Q", f.read(8))[0]
    return f.read(n).decode("utf-8", errors="replace")

def skip_val(f, vtype):
    if vtype in (0, 1, 7):
        f.read(1)
    elif vtype in (2, 3):
        f.read(2)
    elif vtype in (4, 5, 6):
        f.read(4)
    elif vtype == 8:
        read_str(f)
    elif vtype == 9:
        etype, count = struct.unpack("<IQ", f.read(12))
        if etype in (0, 1, 7):
            f.seek(count, 1)
        elif etype in (2, 3):
            f.seek(count * 2, 1)
        elif etype in (4, 5, 6):
            f.seek(count * 4, 1)
        elif etype in (10, 11, 12):
            f.seek(count * 8, 1)
        else:
            for _ in range(count):
                skip_val(f, etype)
    elif vtype in (10, 11, 12):
        f.read(8)
    else:
        raise ValueError(f"Unknown vtype {vtype}")

def parse_gguf(path):
    tensors = []
    with open(path, "rb") as f:
        magic = f.read(4)
        assert magic == b"GGUF", f"Bad magic: {magic}"
        version, n_tensors, n_kv = struct.unpack("<IQQ", f.read(20))
        for _ in range(n_kv):
            _key = read_str(f)
            vtype = struct.unpack("<I", f.read(4))[0]
            skip_val(f, vtype)
        for _ in range(n_tensors):
            name = read_str(f)
            n_dims = struct.unpack("<I", f.read(4))[0]
            dims = list(struct.unpack(f"<{n_dims}Q", f.read(8 * n_dims)))
            ttype, offset = struct.unpack("<IQ", f.read(12))
            tname, blck, tsize = GGML_TYPES.get(ttype, (f"TYPE_{ttype}", 1, 0))
            n_elem = 1
            for d in dims:
                n_elem *= d
            nbytes = (n_elem // blck) * tsize if blck > 0 else 0
            tensors.append({
                "name": name,
                "dims": dims,
                "type": tname,
                "bytes": nbytes,
                "offset": offset,
            })
    return tensors

if __name__ == "__main__":
    path = sys.argv[1]
    tensors = parse_gguf(path)
    out_json = sys.argv[2] if len(sys.argv) > 2 else None
    if out_json:
        with open(out_json, "w", encoding="utf-8") as fp:
            json.dump(tensors, fp, indent=2)

    # Summarize all blk.*.ffn_*_exps
    layers = defaultdict(dict)
    other_totals = defaultdict(int)
    ple_total = 0
    for t in tensors:
        n = t["name"]
        if n.startswith("blk.") and ".ffn_" in n and "_exps.weight" in n:
            parts = n.split(".")
            blk = int(parts[1])
            kind = parts[2]
            layers[blk][kind] = (t["type"], t["bytes"], t["dims"])
        elif "per_layer" in n:
            ple_total += t["bytes"]
            other_totals["per_layer*"] += t["bytes"]
        else:
            other_totals[t["type"]] += t["bytes"]

    print(f"Total tensors: {len(tensors)}, Total bytes: {sum(t['bytes'] for t in tensors)/1024**3:.3f} GiB")
    print(f"PLE bytes: {ple_total/1024**2:.2f} MiB")
    print("\nLayer | gate_exps | up_exps | down_exps | Layer MoE MiB | Type pattern")
    print("-" * 85)
    total_moe_all = 0
    total_cpu22 = 0
    total_gpu18 = 0
    cpu22_by_type = defaultdict(int)
    gpu18_by_type = defaultdict(int)
    all40_by_type = defaultdict(int)
    for blk in sorted(layers.keys()):
        d = layers[blk]
        g = d.get("ffn_gate_exps", ("-", 0, []))
        u = d.get("ffn_up_exps", ("-", 0, []))
        dn = d.get("ffn_down_exps", ("-", 0, []))
        # check fused gate_up_exps
        gu = d.get("ffn_gate_up_exps", None)
        lbytes = sum(v[1] for v in d.values())
        total_moe_all += lbytes
        for k, (tp, nb, dims) in d.items():
            all40_by_type[tp] += nb
            if blk < 22:
                cpu22_by_type[tp] += nb
            elif blk < 40:
                gpu18_by_type[tp] += nb
        if blk < 22:
            total_cpu22 += lbytes
        elif blk < 40:
            total_gpu18 += lbytes
        if gu:
            pat = f"gate_up={gu[0]}({gu[1]/1024**2:.1f}M) down={dn[0]}({dn[1]/1024**2:.1f}M)"
            print(f"{blk:5d} | {gu[0]:9s} | (fused) | {dn[0]:9s} | {lbytes/1024**2:13.2f} | {pat} dims={gu[2]} / {dn[2]}")
        else:
            pat = f"g={g[0]} u={u[0]} d={dn[0]}"
            print(f"{blk:5d} | {g[0]:9s} | {u[0]:7s} | {dn[0]:9s} | {lbytes/1024**2:13.2f} | {pat} dims={g[2]}")

    print("-" * 85)
    print(f"All MoE layers ({len(layers)}): {total_moe_all/1024**2:.2f} MiB ({total_moe_all/1024**3:.3f} GiB)")
    print(f"CPU 0..21 (ncmoe=22): {total_cpu22/1024**2:.2f} MiB ({total_cpu22/1024**3:.3f} GiB)")
    print(f"  by type: " + ", ".join(f"{k}={v/1024**2:.2f} MiB ({v*100/total_cpu22:.1f}%)" for k, v in sorted(cpu22_by_type.items())))
    print(f"GPU 22..39 (18 layers): {total_gpu18/1024**2:.2f} MiB ({total_gpu18/1024**3:.3f} GiB)")
    print(f"  by type: " + ", ".join(f"{k}={v/1024**2:.2f} MiB ({v*100/total_gpu18:.1f}%)" for k, v in sorted(gpu18_by_type.items())))
    print(f"All 40+ layers by type: " + ", ".join(f"{k}={v/1024**2:.2f} MiB" for k, v in sorted(all40_by_type.items())))
    print("\nNon-MoE / Non-PLE tensors summary:")
    non_moe = [t for t in tensors if not (t["name"].startswith("blk.") and "_exps.weight" in t["name"]) and "per_layer" not in t["name"]]
    print(f"  count={len(non_moe)}, total={sum(t['bytes'] for t in non_moe)/1024**2:.2f} MiB")
    # Also check blk.40 tensors
    b40 = [t for t in tensors if t["name"].startswith("blk.40.")]
    if b40:
        print(f"\nblk.40 (MTP) tensors ({len(b40)}, {sum(t['bytes'] for t in b40)/1024**2:.2f} MiB):")
        for t in b40:
            print(f"  {t['name']:45s} {t['type']:6s} {str(t['dims']):24s} {t['bytes']/1024**2:7.2f} MiB")
