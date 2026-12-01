"""Broadside free-fibre and impermeable-lock limits at 19 m/s. Optional input: wCurly.hair."""

import argparse
import struct

import numpy as np
from scipy.integrate import quad
from scipy.spatial import cKDTree


def drag_limits():
    speed, air, viscosity, hair, young, length = 19.0, 1.2, 1.8e-5, 1300, 3.5e9, 0.25
    print("diameter_um,N,Re,Cd,mass_kg_per_m,drag_N_per_m,initial_g,root_axial_pct,time_to_90pct_ms")
    for diameter, count, packing in [(40e-6, 1, 1), (80e-6, 1, 1), (80e-6, 100, 0.5)]:
        effective = diameter * np.sqrt(count / packing)
        area = np.pi * (diameter / 2)**2 * count
        mass = hair * area

        def coefficient(relative):
            # Re > 2 for this entire integration interval (the White branch of HairDragCrossFactor).
            return 1 + 10 * (air * effective * relative / viscosity)**(-2 / 3)

        def force(relative):
            return 0.5 * air * effective * coefficient(relative) * relative**2

        time = quad(lambda u: mass / force(u), 0.1 * speed, speed)[0]
        print(f"{diameter*1e6:.0f},{count},{air*effective*speed/viscosity:.2f},{coefficient(speed):.3f},"
              f"{mass:.6g},{force(speed):.6g},{force(speed)/mass/9.81:.1f},"
              f"{100*force(speed)*length/(young*area):.4f},{time*1000:.2f}")


def packing_probe(path):
    """Count distinct source fibres intersecting a disk normal to a sampled fibre at the stress scenario scale."""
    with open(path, "rb") as file:
        tag, strands, point_count, flags, default_segments = struct.unpack("<4s4I", file.read(20))
        if tag != b"HAIR" or not flags & 2:
            raise ValueError("expected a Yuksel file with positions")
        file.seek(128)
        segments = np.fromfile(file, "<u2", strands) if flags & 1 else np.full(strands, default_segments)
        points = np.fromfile(file, "<f4", 3 * point_count).reshape(-1, 3) * (0.016735 * 0.18)
    offsets = np.r_[0, np.cumsum(segments.astype(np.int64) + 1)]
    if offsets[-1] != len(points) or not segments.min():
        raise ValueError("invalid strand point counts")
    valid = np.ones(len(points), dtype=bool)
    valid[offsets[1:] - 1] = False
    start = np.flatnonzero(valid)
    dst = points[start + 1] - points[start]
    mid = points[start] + 0.5 * dst
    tree = cKDTree(mid)
    lengths = np.linalg.norm(dst, axis=1)
    broadphase_pad = 0.5 * lengths.max()
    rng = np.random.default_rng(19)
    counts, silhouettes = [], []
    # N aligned fibres at 50% packing would occupy a disk of this radius.
    radius = 40e-6 * np.sqrt(100 / 0.5)
    for strand in rng.choice(strands, 128, replace=False):
        for fraction in (0.25, 0.5, 0.75):
            point = offsets[strand] + int(fraction * segments[strand])
            idx = np.searchsorted(start, point)
            if lengths[idx] < 1e-9:
                continue
            normal = dst[idx] / lengths[idx]
            nearby = np.array(tree.query_ball_point(mid[idx], radius + broadphase_pad))
            dot = dst[nearby] @ normal
            keep = np.abs(dot) > 0.8 * lengths[nearby]
            nearby, dot = nearby[keep], dot[keep]
            relative = points[start[nearby]] - mid[idx]
            t = -(relative @ normal) / dot
            hits = relative + dst[nearby] * t[:, None]
            distance = np.linalg.norm(hits, axis=1)
            inside = (t >= 0) & (t <= 1) & (distance <= radius)
            ids = np.searchsorted(offsets[1:], start[nearby[inside]], side="right")
            # Keep the nearest intersection if one fibre winds through the disk twice.
            order = np.argsort(distance[inside])
            _, first = np.unique(ids[order], return_index=True)
            centres = hits[inside][order[first]]
            counts.append(len(centres))
            # Two independent broadside projections. Their union of widths is a geometric
            # silhouette only. A porous cylinder array also exchanges momentum inside its outline.
            axis = np.eye(3)[np.argmin(np.abs(normal))]
            axis = np.cross(axis, normal)
            axis /= np.linalg.norm(axis)
            for transverse in (axis, np.cross(normal, axis)):
                gaps = np.diff(np.sort(centres @ transverse))
                union = 80e-6 + np.minimum(gaps, 80e-6).sum()
                silhouettes.append(union / (80e-6 * len(centres)))
    print(f"{len(counts)} disks, radius {1000*radius:.3f} mm, aligned rendered fibres including centre, "
          f"p10/50/90/max = {np.percentile(counts, [10, 50, 90, 100])}, disks with 100+ = {np.sum(np.array(counts)>=100)}")
    print(f"union of projected widths / independent widths, two broadside views per disk, "
          f"p10/50/90 = {np.percentile(silhouettes, [10, 50, 90])}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wcurly", nargs="?")
    args = parser.parse_args()
    drag_limits()
    if args.wcurly:
        packing_probe(args.wcurly)
