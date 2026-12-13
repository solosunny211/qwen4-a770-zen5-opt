"""Audit single-file Qwen4 GGUF metadata using the checked-out Strata code.

Reads only the header. No weight mmap, split, conversion, or inference.
Example from strata-sycl: py -3.14 -B tools/inspect_gguf.py --out logs/gguf-header.json
"""
from __future__ import annotations

import argparse
import collections
import json
import math
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MODEL = ROOT.parent / "models" / "OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "src" / "terminal" / "tools"))
from gguf_reader import GGUFFile


def payload(t):
    n = t.expected_bytes()
    if n is None:
        raise ValueError(f"Unsupported block type or shape in {t.name}")
    return n


def describe(t):
    return {"name": t.name, "type": t.type_name, "shape": t.shape, "bytes": payload(t), "offset_in_data": t.offset}


def plan_dense_pack(g, trunk, iq_pack):
    """Forecast iq_pack.index_standalone after a split, using shapes only."""
    from qwen4_split_gguf import merged_splits

    splits = merged_splits(g.metadata)
    merged = 0
    conversions = collections.Counter()
    disk_bytes = 0
    for t in g.tensors:
        if t.name not in trunk or iq_pack.is_expert(t.name) or t.name in iq_pack.NOT_IN_PACK:
            continue
        if t.name in splits:
            if t.shape[1] != splits[t.name][-1][2]:
                raise ValueError(f"Output rows disagree for {t.name}")
            merged += 1
        for name, lo, hi in splits.get(t.name, [(t.name, 0, math.prod(t.shape[1:]))]):
            src = t.type_name
            form = iq_pack.form_of(name)
            if src not in iq_pack.FLOAT and (form is None or
                    (name == "blk.1.ple_key.weight" and src in iq_pack.NATIVE_PLE_KEY)):
                continue
            dst = form or src
            if src != dst:
                conversions[f"{src} -> {dst}"] += 1
            # F32 -> F16 is narrowed on load, not on disk.
            width = 4 if dst == "F32" or (dst == "F16" and src == "F32") else 2
            size = t.shape[0] * (hi - lo) * width
            disk_bytes += (size + iq_pack.ALIGN - 1) // iq_pack.ALIGN * iq_pack.ALIGN
    return {"mode": "prediction from shapes only, assumes --compat-bf16 and a compatible expert layout",
            "merged_source_tensors": merged, "conversions": dict(conversions),
            "predicted_dense_bin_bytes": disk_bytes}


def inspect(model_path):
    g = GGUFFile(model_path)
    file_size = model_path.stat().st_size
    md = g.metadata
    if md.get("general.architecture") != "qwen4exp":
        raise ValueError("Expected qwen4exp")
    p = "qwen4exp."
    blocks = md[p + "block_count"]
    n_layers = blocks - md.get(p + "nextn_predict_layers", 0)
    n_experts = md[p + "expert_count"]
    roles = ("gate", "up", "down")
    tables = {t.name: t for t in g.tensors}
    if len(tables) != len(g.tensors):
        raise ValueError("Duplicate tensor name")
    data_end = g.data_start
    for t in sorted(g.tensors, key=lambda t: t.offset):
        start = g.data_start + t.offset
        if start < data_end or start % g.alignment:
            raise ValueError(f"Misaligned or overlapping tensor {t.name}")
        data_end = start + payload(t)
        if data_end > file_size:
            raise ValueError(f"Tensor {t.name} exceeds file length")
    group = collections.defaultdict(list)
    mismatches = []
    routed, drafter = set(), set()
    mtp_roles = {}
    for i in range(blocks):
        ts = [tables[f"blk.{i}.ffn_{r}_exps.weight"] for r in roles]
        key = "/".join(t.type_name for t in ts)
        if any(len(t.shape) != 3 or t.shape[2] != n_experts for t in ts):
            raise ValueError(f"Invalid routed expert dimensions at layer {i}")
        if i >= n_layers:
            mtp_roles[str(i)] = key
            drafter.update(n for n in tables if n.startswith(f"blk.{i}."))
            continue
        group[key].append(i)
        if ts[0].type_name != ts[1].type_name or payload(ts[0]) != payload(ts[1]):
            mismatches.append(i)
        routed.update(t.name for t in ts)
    ple_name = "per_layer_token_embd.weight"
    ple = tables.get(ple_name)
    trunk = set(tables) - drafter - {ple_name}
    categories = {"routed_experts": routed, "other_trunk": trunk - routed,
                  "mtp": drafter, "ple": {ple_name} if ple else set()}
    totals = {}
    for name, names in categories.items():
        size = sum(payload(tables[k]) for k in names)
        totals[name] = {"n_tensors": len(names), "bytes": size, "GiB": size / 2**30,
                        "types": dict(sorted(collections.Counter(tables[k].type_name for k in names).items()))}
    # Use the upstream function directly, substituting header-only records for
    # iq_pack.Model's file memmaps. expert_layout consumes no tensor bytes.
    dense_plan = None
    try:
        import iq_pack
    except ModuleNotFoundError as exc:
        pack = {"tested": False, "error": str(exc)}
    else:
        m = SimpleNamespace(files=[g], paths=[model_path],
                            where={t.name: (g, t, None, model_path) for t in g.tensors})
        check = iq_pack.expert_layout(m, model_path)
        pack = {"tested": True, "accepted": not isinstance(check, str),
                "message": check if isinstance(check, str) else f"{len(check[0])} layers"}
        dense_plan = plan_dense_pack(g, trunk, iq_pack)
    def template_info():
        s = md.get("tokenizer.chat_template", "")
        import re
        return {"length_chars": len(s),
                "generation_tags": re.findall(r"{%-?\s*(?:end)?generation\s*-?%}", s)}
    return {
        "mode": "header only, no mapped tensor data",
        "source_commit": subprocess.check_output(["git", "-C", str(ROOT / "src"), "rev-parse", "HEAD"], text=True).strip(),
        "model": str(model_path), "file_bytes": file_size, "file_GiB": file_size / 2**30,
        "header_and_alignment_bytes": g.data_start, "tensor_count": len(g.tensors), "tensor_types": g.by_type(),
        "payload_padding_bytes": file_size - g.data_start - sum(payload(t) for t in g.tensors),
        "architecture": md["general.architecture"], "file_type": md.get("general.file_type"), "trunk_layers": n_layers,
        "ranges_in_bounds": True, "tensor_bytes_by_category": totals,
        "trunk_bytes": sum(payload(tables[n]) for n in trunk),
        "routed_roles": roles, "trunk_role_types_by_layer": dict(group), "gate_up_mismatched_layers": mismatches,
        "iq_pack.expert_layout": pack, "dense_pack_forecast": dense_plan, "mtp_gate_up_down": mtp_roles,
        "ple": describe(ple) if ple else None, "chat_template": template_info(),
        "qwen4exp_metadata": {k: v for k, v in md.items() if k.startswith(p)},
        "tensors": [describe(t) for t in g.tensors],
    }


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("gguf", type=Path, nargs="?", default=DEFAULT_MODEL)
    ap.add_argument("--out", type=Path)
    args = ap.parse_args()
    result = inspect(args.gguf.resolve())
    if args.out:
        if args.out.suffix.lower() != ".json" or not args.out.resolve().is_relative_to((ROOT / "logs").resolve()):
            ap.error("--out must be a .json file in strata-sycl/logs")
        args.out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({k: v for k, v in result.items() if k not in {"tensors", "qwen4exp_metadata"}}, indent=2))
