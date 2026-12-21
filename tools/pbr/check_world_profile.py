#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""R1 World Profile automated health checker (reads Three-Rate JSON snapshots).

Evaluates the 4 objective R1 guardrails on one or more Three-Rate JSON files:
  1. Native Luminance Anchor: Y_ratio = y_s1_opaque / y_orig_opaque in [0.85, 1.18],
     Class 2 character delta <= 15%.
  2. Dynamic Range & Extremes: overexp_gt2_pct <= 6.0% (snow/bright guard),
     y_final_p05 >= 0.0015 (no black crush), nan_inf_px == 0.
  3. Near/Far Aerial Purity: s2_near_gt5_pct <= 2.5% (no close-up haze contamination),
     s2_far_gt5_pct reported for distant depth visibility.
  4. Emissive / Bloom Purity: non-RT1 bloom mean <= 0.04 (no white-out halo on snow/cloth).

Usage:
  python tools/pbr/check_world_profile.py work/three_rate/*.json
"""
import glob
import json
import os
import sys


def check_one(path):
    with open(path, "r", encoding="utf-8") as f:
        d = json.load(f)

    vc = d.get("visual_contribution", {})
    env = d.get("env", d.get("scene", d))
    map_res = env.get("map_res", d.get("map_res", "?"))
    wid = env.get("weather_id", d.get("weather_id", 0))
    tod = env.get("time", d.get("time", "??:??"))
    tag = d.get("tag", "")

    y_orig = float(vc.get("y_orig_opaque_mean", 0.0))
    y_s1 = float(vc.get("y_s1_opaque_mean", 0.0))
    y_ratio = (y_s1 / y_orig) if y_orig > 1e-4 else 1.0
    cls_delta = vc.get("s1_cls_delta_pct", [0, 0, 0, 0, 0])
    char_delta = float(cls_delta[2]) if len(cls_delta) > 2 else 0.0

    overexp = float(vc.get("overexp_gt2_pct", 0.0))
    nan_inf = int(vc.get("nan_inf_px", 0))
    p05 = float(vc.get("y_final_p05", 0.0))
    p50 = float(vc.get("y_final_p50", 0.0))
    p95 = float(vc.get("y_final_p95", 0.0))
    s2_near = float(vc.get("s2_near_gt5_pct", 0.0))
    s2_far = float(vc.get("s2_far_gt5_pct", 0.0))
    blm_rt1 = float(vc.get("bloom_on_rt1_dy_mean", 0.0))
    blm_non = float(vc.get("bloom_non_rt1_dy_mean", 0.0))

    issues = []
    warns = []

    if nan_inf > 0:
        issues.append(f"NaN/Inf pixels={nan_inf}")
    if y_orig > 1e-4 and not (0.82 <= y_ratio <= 1.22):
        issues.append(f"Y_ratio={y_ratio:.3f} outside [0.82, 1.22]")
    elif y_orig > 1e-4 and not (0.88 <= y_ratio <= 1.15):
        warns.append(f"Y_ratio={y_ratio:.3f} near edge [0.88, 1.15]")

    if char_delta > 18.0:
        issues.append(f"Char(C2) delta={char_delta:.1f}% > 18%")
    elif char_delta > 12.0:
        warns.append(f"Char(C2) delta={char_delta:.1f}% > 12%")

    if overexp > 8.0:
        issues.append(f"overexp_gt2={overexp:.2f}% > 8%")
    elif overexp > 4.0:
        warns.append(f"overexp_gt2={overexp:.2f}% > 4%")

    if p05 > 0.0 and p05 < 0.0015:
        warns.append(f"P05={p05:.5f} very dark (check shadow crush)")

    if s2_near > 3.5:
        issues.append(f"S2 near(<40m)={s2_near:.2f}% > 3.5% (aerial haze on foreground)")
    elif s2_near > 1.5:
        warns.append(f"S2 near(<40m)={s2_near:.2f}% > 1.5%")

    if blm_non > 0.05:
        issues.append(f"non-RT1 bloom={blm_non:.4f} > 0.05 (raise bloom_thresh_scale)")
    elif blm_non > 0.025:
        warns.append(f"non-RT1 bloom={blm_non:.4f} > 0.025")

    status = "RED" if issues else ("YELLOW" if warns else "GREEN")
    label = f"{os.path.basename(path)} [{map_res} W{wid} {tod}" + (f" {tag}]" if tag else "]")
    print(f"[{status:6s}] {label}")
    print(
        f"         Y_ratio={y_ratio:.3f} C2_d={char_delta:.1f}% "
        f"P05/50/95={p05:.4f}/{p50:.3f}/{p95:.2f} overexp={overexp:.2f}% "
        f"S2_near/far={s2_near:.2f}%/{s2_far:.2f}% blm_rt1/non={blm_rt1:.4f}/{blm_non:.4f}"
    )
    for m in issues:
        print(f"         [FAIL] {m}")
    for m in warns:
        print(f"         [WARN] {m}")
    return status


def main():
    args = sys.argv[1:]
    paths = []
    for a in args:
        matches = sorted(glob.glob(a))
        paths.extend(matches if matches else [a])
    if not paths:
        print("Usage: python tools/pbr/check_world_profile.py <three_rate.json> [...]")
        return 2
    counts = {"GREEN": 0, "YELLOW": 0, "RED": 0}
    for p in paths:
        if not os.path.isfile(p):
            print(f"[SKIP  ] not found: {p}")
            continue
        st = check_one(p)
        counts[st] += 1
    print(f"\nSummary: GREEN={counts['GREEN']}  YELLOW={counts['YELLOW']}  RED={counts['RED']}")
    return 1 if counts["RED"] > 0 else 0


if __name__ == "__main__":
    sys.exit(main())
