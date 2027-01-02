#!/usr/bin/env python3
"""Compare openRBRVR performance log runs across settings, even when every run is a different stage.

    python perflog_analyze.py "<RBR>/Plugins/openRBRVR/perf" [--ref-draws 1500] [--last N] [--json]

Stages differ in how much they draw, so raw GPU times of two runs are not comparable. This script
uses the per-second detail files (perfLogDetail) to separate the stage load from the settings:

1. Per run: a linear fit  gpu_ms = a + b * draws  over the driving seconds. `gpu@ref` is that line
   evaluated at a fixed reference load (--ref-draws), i.e. "what this run's settings cost at the
   same amount of geometry". Runs with the same settings should have similar gpu@ref.
2. Settings: every run's config snapshots (perf/snapshots) are parsed into key=value pairs. Keys
   whose value differs between the analysed runs are the candidate settings. Together with run
   columns such as the render resolution they form "setting groups".
3. Across runs: least squares  gpu_ms = c + k * draws + sum(effect_s * [setting s active])  over all
   seconds of all runs. `effect_s` is the estimated GPU cost (ms per frame) of a setting value
   relative to the first group. Effects are only identifiable when settings were changed separately;
   settings that always changed together are reported as one combined change.

Only the Python standard library is used. Nothing is written.
"""

import argparse
import csv
import json
import math
import sys
from collections import OrderedDict
from pathlib import Path

# Run columns that describe settings (in addition to the snapshot files)
SETTING_COLUMNS = [
    "res_left", "res_focus_left", "supersampling", "peripheral_supersampling", "msaa", "peripheral_msaa",
    "quad_view", "multiview", "render_context", "runtime", "version", "commit",
]
# Changes in these columns don't change the rendering cost
IGNORED_SETTINGS = {"commit", "version"}
# Snapshot keys that never affect performance
IGNORED_SNAPSHOT_KEYS = (
    "perflog", "debug", "desktopwindow", "desktopeye", "overlaytranslate", "recenter",
    # Input, force feedback, audio, seat and camera positions: no rendering cost
    "forcefeedback", "ffb", "joy", "control", "steer", "pedal", "deadzone", "sound", "volume", "audio",
    "seat", "camera", "fov", "pacenote", "codriver", "language", "player", "lastcar", "laststage",
)


def to_float(v):
    try:
        f = float(v)
        return f if math.isfinite(f) else None
    except (TypeError, ValueError):
        return None


def load_runs(perf):
    runs = []
    with open(perf / "runs.jsonl", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                try:
                    runs.append(json.loads(line))
                except json.JSONDecodeError:
                    pass
    return runs


def parse_snapshot(path):
    """Flatten an ini or toml file into {"section.key": value}."""
    out = {}
    section = ""
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return out
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line[0] in ";#":
            continue
        if line.startswith("[") and "]" in line:
            section = line[1:line.index("]")].strip().lower()
            continue
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        key = (section + "." if section else "") + k.strip().lower()
        out[key] = v.strip().strip("'\"")
    return out


def run_settings(run, perf, cache):
    s = OrderedDict()
    for col in SETTING_COLUMNS:
        if col in run and col not in IGNORED_SETTINGS:
            s[col] = str(run.get(col))
    for key, value in run.items():
        if key.startswith("snapshot_") and value:
            name = key[len("snapshot_"):]
            path = perf / "snapshots" / f"{name}-{value}.txt"
            if path not in cache:
                cache[path] = parse_snapshot(path)
            for k, v in cache[path].items():
                if any(x in k for x in IGNORED_SNAPSHOT_KEYS):
                    continue
                s[f"{name}:{k}"] = v
    return s


def load_detail(perf, run):
    name = run.get("detail_file")
    if not name:
        return []
    rows = []
    try:
        with open(perf / name, newline="", encoding="utf-8") as f:
            for r in csv.DictReader(f):
                frames = to_float(r.get("frames"))
                gpu = to_float(r.get("gpu_mean_ms"))
                draws = to_float(r.get("draws_mean"))
                samples = to_float(r.get("gpu_samples"))
                # Driving seconds only: a full second of frames and a sane GPU value
                if None in (frames, gpu, draws, samples) or frames < 30 or samples < 5 or not (0 < gpu < 100):
                    continue
                rows.append((draws, gpu))
    except OSError:
        pass
    return rows


def solve(a, b):
    """Solve a x = b (square, small) with Gaussian elimination and partial pivoting. None if singular."""
    n = len(a)
    m = [row[:] + [b[i]] for i, row in enumerate(a)]
    for col in range(n):
        piv = max(range(col, n), key=lambda r: abs(m[r][col]))
        if abs(m[piv][col]) < 1e-9:
            return None
        m[col], m[piv] = m[piv], m[col]
        for r in range(n):
            if r != col:
                f = m[r][col] / m[col][col]
                for c in range(col, n + 1):
                    m[r][c] -= f * m[col][c]
    return [m[i][n] / m[i][i] for i in range(n)]


def least_squares(xs, ys, ridge=1e-6):
    k = len(xs[0])
    ata = [[0.0] * k for _ in range(k)]
    aty = [0.0] * k
    for x, y in zip(xs, ys):
        for i in range(k):
            aty[i] += x[i] * y
            for j in range(k):
                ata[i][j] += x[i] * x[j]
    for i in range(1, k):
        ata[i][i] += ridge
    return solve(ata, aty)


def line_fit(rows):
    if len(rows) < 10:
        return None
    xs = [[1.0, d] for d, _ in rows]
    ys = [g for _, g in rows]
    coef = least_squares(xs, ys)
    if coef is None:
        return None
    resid = [y - (coef[0] + coef[1] * x[1]) for x, y in zip(xs, ys)]
    rmse = math.sqrt(sum(r * r for r in resid) / len(resid))
    return coef[0], coef[1], rmse


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("perf_dir", type=Path)
    ap.add_argument("--ref-draws", type=float, default=1500.0, help="reference load in draw calls per frame")
    ap.add_argument("--last", type=int, default=0, help="only the last N runs")
    ap.add_argument("--json", action="store_true", help="machine readable output")
    args = ap.parse_args()

    perf = args.perf_dir
    runs = load_runs(perf)
    # Runs of plugin versions without the detail columns or with the broken GPU timer are skipped
    runs = [r for r in runs if to_float(r.get("gpu_mean_ms")) is not None and to_float(r.get("gpu_mean_ms")) < 100]
    if args.last:
        runs = runs[-args.last:]

    cache = {}
    data = []
    for r in runs:
        rows = load_detail(perf, r)
        if not rows:
            continue
        data.append({"run": r, "settings": run_settings(r, perf, cache), "rows": rows, "fit": line_fit(rows)})
    if not data:
        sys.exit("No runs with usable per-second detail (perfLogDetail with draw counts) found.")

    # Settings that differ between the analysed runs
    keys = OrderedDict()
    for d in data:
        for k in d["settings"]:
            keys[k] = True
    varying = [k for k in keys if len({d["settings"].get(k, "<unset>") for d in data}) > 1]

    # Group runs by their combination of varying settings
    def group_key(d):
        return tuple(d["settings"].get(k, "<unset>") for k in varying)

    groups = OrderedDict()
    for d in data:
        groups.setdefault(group_key(d), []).append(d)
    group_ids = {g: i for i, g in enumerate(groups)}

    # Indicator columns: one per (setting, value) that is not the value of the first group.
    # Settings that always change together end up as identical columns; merge them into one feature.
    base = next(iter(groups))
    raw_features = []
    for i, k in enumerate(varying):
        for v in OrderedDict((d["settings"].get(k, "<unset>"), True) for d in data):
            if v != base[i]:
                raw_features.append((k, v))
    patterns = OrderedDict()
    for k, v in raw_features:
        pattern = tuple(d["settings"].get(k, "<unset>") == v for d in data)
        patterns.setdefault(pattern, []).append(f"{k}={v}")
    features = [(" + ".join(names), pattern) for pattern, names in patterns.items()]

    # Across-run fit: gpu = c + k * draws + sum(effects)
    xs, ys = [], []
    for di, d in enumerate(data):
        ind = [1.0 if pattern[di] else 0.0 for _, pattern in features]
        for draws, gpu in d["rows"]:
            xs.append([1.0, draws / 1000.0] + ind)
            ys.append(gpu)
    coef = least_squares(xs, ys) if len(xs) > len(xs[0]) else None

    result = {
        "ref_draws": args.ref_draws,
        "runs": [],
        "varying_settings": varying,
        "groups": [],
        "model": None,
    }
    for d in data:
        r, fit = d["run"], d["fit"]
        at_ref = fit[0] + fit[1] * args.ref_draws if fit else None
        result["runs"].append({
            "timestamp": r.get("timestamp"),
            "stage": f"{r.get('stage_id')} {r.get('stage_name') or ''}".strip(),
            "group": group_ids[group_key(d)],
            "driving_s": r.get("driving_s"),
            "seconds_used": len(d["rows"]),
            "gpu_mean_ms": r.get("gpu_mean_ms"),
            "gpu_p90_ms": r.get("gpu_p90_ms"),
            "over_budget_pct": r.get("over_budget_pct"),
            "draws_mean": r.get("draws_mean"),
            "gpu_at_ref_ms": round(at_ref, 2) if at_ref is not None else None,
            "ms_per_1000_draws": round(fit[1] * 1000, 3) if fit else None,
            "fit_rmse_ms": round(fit[2], 2) if fit else None,
            "gpu_seg_invalid_pct": round(100.0 * (to_float(r.get("gpu_seg_invalid")) or 0) / max(to_float(r.get("frames")) or 1, 1), 1),
        })
    for g, members in groups.items():
        result["groups"].append({
            "group": group_ids[g],
            "runs": len(members),
            "settings": {k: v for k, v in zip(varying, g)},
        })
    if coef:
        result["model"] = {
            "baseline_group": 0,
            "intercept_ms": round(coef[0], 3),
            "ms_per_1000_draws": round(coef[1], 3),
            "effects_ms": {name: round(c, 3) for (name, _), c in zip(features, coef[2:])},
            "seconds": len(ys),
            "note": "effects are relative to group 0 at equal draw calls; combined names changed together",
        }

    if args.json:
        json.dump(result, sys.stdout, indent=2)
        print()
        return

    print(f"# openRBRVR perf analysis ({len(data)} runs, reference load {args.ref_draws:.0f} draw calls)\n")
    print("## Runs\n")
    print("| start (UTC) | stage | group | driving s | GPU mean | GPU p90 | over budget % | draws | GPU @ref | ms/1000 draws | invalid % |")
    print("|---|---|---|---|---|---|---|---|---|---|---|")
    for x in result["runs"]:
        print(f"| {x['timestamp']} | {x['stage']} | {x['group']} | {x['driving_s']} | {x['gpu_mean_ms']} | {x['gpu_p90_ms']} | "
              f"{x['over_budget_pct']} | {x['draws_mean']} | {x['gpu_at_ref_ms']} | {x['ms_per_1000_draws']} | {x['gpu_seg_invalid_pct']} |")
    print("\n## Setting groups\n")
    if not varying:
        print("All runs used the same settings.")
    for g in result["groups"]:
        print(f"- group {g['group']} ({g['runs']} runs): " + ", ".join(f"{k}={v}" for k, v in g["settings"].items()))
    print("\n## Estimated cost of setting changes (ms GPU per frame, at equal draw calls, vs group 0)\n")
    if not result["model"]:
        print("Not enough data for the across-run fit.")
    else:
        m = result["model"]
        print(f"Base: {m['intercept_ms']} ms + {m['ms_per_1000_draws']} ms per 1000 draw calls ({m['seconds']} driving seconds)\n")
        if not m["effects_ms"]:
            print("No setting changes to estimate.")
        for name, eff in m["effects_ms"].items():
            print(f"- {eff:+.2f} ms: {name}")
        print("\nChanges listed together on one line always happened together and can't be told apart yet.")


if __name__ == "__main__":
    main()
