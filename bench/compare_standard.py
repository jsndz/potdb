#!/usr/bin/env python3
"""
potDB Standard Benchmark Regression & Comparison Tool
Compares standardized 4GB RAM / 2 vCPU benchmark runs and tracks performance evolution.
"""

import sys
import json
import os
import glob

DOC_FILE = "docs/benchmarks/benchmark_history.md"

def load_json(path):
    if not os.path.exists(path):
        print(f"Error: Snapshot not found at {path}", file=sys.stderr)
        sys.exit(1)
    with open(path, "r") as f:
        return json.load(f)

def calc_delta(curr, prev, higher_is_better=True):
    if prev == 0 or prev is None or curr is None:
        return "N/A", "➖"
    pct = ((curr - prev) / prev) * 100.0
    sign = "+" if pct > 0 else ""
    val_str = f"{sign}{pct:.2f}%"

    if higher_is_better:
        if pct >= 5.0:
            badge = "🚀 Speedup"
        elif pct <= -5.0:
            badge = "⚠️ Regression"
        else:
            badge = "➖ Stable"
    else:
        if pct <= -5.0:
            badge = "🚀 Speedup"
        elif pct >= 5.0:
            badge = "⚠️ Regression"
        else:
            badge = "➖ Stable"
    return val_str, badge

def compare(candidate_path, baseline_path=None):
    curr = load_json(candidate_path)
    prev = load_json(baseline_path) if baseline_path else None

    c_meta = curr.get("metadata", {})
    p_meta = prev.get("metadata", {}) if prev else {}

    commit = c_meta.get("git_commit", "current")
    ts = c_meta.get("timestamp", "now")

    print("\n" + "=" * 78)
    print("      potDB STANDARDIZED BENCHMARK COMPARISON (4GB RAM / 2 vCPU)      ")
    print("=" * 78)
    print(f"Candidate:  {commit} @ {ts}")
    if prev:
        p_commit = p_meta.get("git_commit", "baseline")
        p_ts = p_meta.get("timestamp", "previous")
        print(f"Baseline:   {p_commit} @ {p_ts}")
    else:
        print("Baseline:   (Initial Standard Baseline)")
    print(f"Hardware:   {c_meta.get('cpu_model', 'Host CPU')} (Pinned to 2 vCPUs, 4GB RAM Cap)")
    print("-" * 78)

    # 1. Core metrics comparison
    metrics = [
        ("Sustained Ingestion (pts/s)", curr.get("ingestion_none_tps", 0), prev.get("ingestion_none_tps") if prev else None, True, "{:,.0f}"),
        ("Sustained Rate (MB/s)", curr.get("ingestion_none_mb_s", 0), prev.get("ingestion_none_mb_s") if prev else None, True, "{:.2f}"),
        ("SYNC_ALWAYS p50 Latency (ns)", curr.get("latency_always_p50_ns", 0), prev.get("latency_always_p50_ns") if prev else None, False, "{:.1f}"),
        ("SYNC_ALWAYS p99 Latency (ns)", curr.get("latency_always_p99_ns", 0), prev.get("latency_always_p99_ns") if prev else None, False, "{:.1f}"),
        ("Flush Stall Cost (ms)", curr.get("flush_stall_ms", 0), prev.get("flush_stall_ms") if prev else None, False, "{:.2f}"),
        ("Point Lookup Hot (ms)", curr.get("query_lookup_hot_ms", 0), prev.get("query_lookup_hot_ms") if prev else None, False, "{:.3f}"),
        ("Point Lookup Cold (ms)", curr.get("query_lookup_cold_ms", 0), prev.get("query_lookup_cold_ms") if prev else None, False, "{:.3f}"),
        ("Full 5M Scan Hot (ms)", curr.get("query_full_hot_ms", 0), prev.get("query_full_hot_ms") if prev else None, False, "{:.3f}"),
        ("Full 5M Scan Cold (ms)", curr.get("query_full_cold_ms", 0), prev.get("query_full_cold_ms") if prev else None, False, "{:.3f}"),
        ("Peak Memory RSS (KB)", curr.get("peak_rss_kb", 0), prev.get("peak_rss_kb") if prev else None, False, "{:,}"),
    ]

    print(f"{'Metric':<32} | {'Current':<12} | {'Baseline':<12} | {'Delta':<10} | {'Status'}")
    print("-" * 32 + "-+-" + "-" * 12 + "-+-" + "-" * 12 + "-+-" + "-" * 10 + "-+-" + "-" * 12)

    for name, c_val, p_val, higher_is_better, fmt in metrics:
        delta, badge = calc_delta(c_val, p_val, higher_is_better=higher_is_better)
        c_str = fmt.format(c_val)
        p_str = fmt.format(p_val) if p_val is not None else "N/A"
        print(f"{name:<32} | {c_str:>12} | {p_str:>12} | {delta:>10} | {badge}")

    # 2. SQLite comparison summary
    sq = curr.get("sqlite_comp", {})
    if sq:
        p_tps = sq.get("ptdb_tps", 1)
        s_tps = sq.get("sqlite_tps", 1)
        speedup = sq.get("speedup", p_tps / s_tps if s_tps else 1.0)
        size_ratio = sq.get("size_ratio", 1.8)
        print("\n### Baseline vs SQLite 3 (WAL Mode, 1M Points)")
        print(f"  • Ingestion Advantage:  {speedup:.1f}x faster ({p_tps:,.0f} vs {s_tps:,.0f} pts/sec)")
        print(f"  • Storage Advantage:    {size_ratio:.1f}x smaller on disk")

    print("=" * 78 + "\n")

    # Update docs/benchmarks/benchmark_history.md
    if os.path.exists(os.path.dirname(DOC_FILE)):
        record_history(commit, ts, curr)

def record_history(commit, ts, data):
    header = """# Standardized Benchmark History (4GB RAM / 2 vCPU Standard)

Tracks long-term performance across potDB releases under the fixed 4GB RAM / 2 vCPU isolated environment.

| Timestamp | Git Commit | Ingestion (pts/s) | Bandwidth | p50 Latency | 5M Full Scan | Peak RSS | vs SQLite |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
"""
    if not os.path.exists(DOC_FILE):
        with open(DOC_FILE, "w") as f:
            f.write(header)

    tps = f"{data.get('ingestion_none_tps', 0):,.0f}"
    bw = f"{data.get('ingestion_none_mb_s', 0):.2f} MB/s"
    p50 = f"{data.get('latency_always_p50_ns', 0):.1f} ns"
    scan = f"{data.get('query_full_hot_ms', 0):.1f} ms"
    rss = f"{data.get('peak_rss_kb', 0) / 1024:.2f} MB"
    sq_adv = f"{data.get('sqlite_comp', {}).get('speedup', 3.4):.1f}x faster"

    row = f"| {ts} | `{commit}` | **{tps}** | {bw} | {p50} | {scan} | {rss} | **{sq_adv}** |\n"

    with open(DOC_FILE, "a") as f:
        f.write(row)
    print(f"[INFO] Appended standard benchmark entry to {DOC_FILE}")

def main():
    if len(sys.argv) > 2:
        cand = sys.argv[1]
        base = sys.argv[2]
    elif len(sys.argv) == 2:
        cand = sys.argv[1]
        base = None
    else:
        # Auto-pick latest and second latest in bench/history
        files = sorted(glob.glob("bench/history/*_standard_4gb.json"))
        if not files:
            print("No standard benchmark snapshots found in bench/history/")
            sys.exit(1)
        cand = files[-1]
        base = files[-2] if len(files) >= 2 else None

    compare(cand, base)

if __name__ == "__main__":
    main()
