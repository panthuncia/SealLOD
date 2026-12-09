"""Check a ProgramBins.cs capture (docs/material/Materials_Program_Bins.md, "Validation").

For each lighting mode under the capture directory, the program pixels (every pixel whose header is complex, grouped by
connected screen region, so one group per bound sphere) are compared with the CPU reference material.program wrote (<sphere>.expect.csv:
the stored surface over a grid of texture coordinates):

  - guide: per pixel, the nearest CPU sample in (base colour, perceptual roughness, sqrt F0); the distance is the largest
    per-channel difference. A group is matched to the CPU file whose median distance is smallest.
  - header: the pixel's closure count, covers and kind bits against that nearest sample's (extra bases left out: they follow
    the geometry's normals, which the CPU sample does not have).
  - records: no two complex pixels share a record offset (the per-bin prefix sum gives each its own).
  - lit: no NaN, Inf or negative value in the lit target over the group; the group's mean luminance per mode.

    python scripts/program_bins_check.py <capture directory> [--tolerance 0.03]

Exit status 1 when a check fails.
"""

import argparse
import csv
import glob
import os
import sys

import numpy as np
from scipy import ndimage, spatial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from material_image_compare import read_image, read_raw  # noqa: E402

HEADER_SIMPLE = 1 << 12
HEADER_DOMAIN = 1 << 13
# Version, closures, covers; the kind and cover bits (16-22).
HEADER_COMPARED = 0x3FF | (0x7F << 16)


def read_uint(path):
    import json
    with open(path + '.json', encoding='utf-8') as f:
        meta = json.load(f)
    return np.fromfile(path, dtype=np.uint32, count=meta['width'] * meta['height']).reshape(meta['height'], meta['width'])


def read_expect(path):
    rows = list(csv.DictReader(open(path, encoding='utf-8')))
    header = np.array([int(r['header']) for r in rows], dtype=np.uint32)
    features = np.array([[int(r['base_r']) / 255.0, int(r['base_g']) / 255.0, int(r['base_b']) / 255.0, float(r['roughness']),
                          int(r['spec_r']) / 255.0, int(r['spec_g']) / 255.0, int(r['spec_b']) / 255.0] for r in rows])
    closures = np.array([int(r['closures']) for r in rows])
    return header, features, closures


def nearest(pixels, features):
    """Per pixel: the index of the nearest CPU sample (largest per-channel difference) and that distance."""
    distance, index = spatial.cKDTree(features).query(pixels, p=np.inf)
    return index, distance


def check_mode(directory, expects, tolerance):
    failures = []
    header = read_uint(os.path.join(directory, 'raw_br.surface.slab-header.bin'))
    offsets = read_uint(os.path.join(directory, 'raw_materials.surface.record-offset.bin'))
    base = read_raw(os.path.join(directory, 'raw_sarp.surface.base-color-opacity.bin'))
    normal = read_raw(os.path.join(directory, 'raw_sarp.surface.normal-roughness.bin'))
    spec = read_raw(os.path.join(directory, 'raw_sarp.surface.specular-ao.bin'))
    lit = read_image(os.path.join(directory, 'hdr.bin'))
    complex_ = (header != 0) & ((header & (HEADER_SIMPLE | HEADER_DOMAIN)) == 0)
    closures = (header >> 4) & 7
    print(f'{os.path.basename(directory)}: {int(complex_.sum())} complex pixels; by closures: '
          + ', '.join(f'{c}: {int((complex_ & (closures == c)).sum())}' for c in range(1, 5)))
    used = offsets[complex_]
    duplicates = len(used) - len(np.unique(used))
    print(f'  records: {len(used)} offsets, {duplicates} shared, largest {int(used.max()) if len(used) else 0}')
    if duplicates:
        failures.append(f'{directory}: {duplicates} complex pixels share a record offset')
    luminance = lit[..., :3] @ np.array([0.2126, 0.7152, 0.0722])
    means = {}
    # One group per connected complex region: the spheres are apart on screen. (The identity target names a wave's
    # records, not an object, so it cannot group.)
    regions, count_regions = ndimage.label(complex_)
    for value in range(1, count_regions + 1):
        mask = regions == value
        count = int(mask.sum())
        if count < 64:
            continue
        pixels = np.concatenate([base[mask][:, :3], normal[mask][:, 3:4], spec[mask][:, :3]], axis=1)
        scored = []
        for name, (eh, ef, ec) in expects.items():
            sample = pixels[:: max(1, count // 512)]
            _, d = nearest(sample, ef)
            scored.append((float(np.median(d)), name))
        _, name = min(scored)
        eh, ef, ec = expects[name]
        index, d = nearest(pixels, ef)
        same = ((header[mask] & HEADER_COMPARED) == (eh[index] & HEADER_COMPARED)).mean()
        values = lit[mask][:, :3]
        bad = int((~np.isfinite(values)).any(axis=1).sum() + (values < 0).any(axis=1).sum())
        means[name] = float(luminance[mask].mean())
        print(f'  {name}: {count} pixels, guide distance p50 {np.percentile(d, 50):.4f} p99 {np.percentile(d, 99):.4f} '
              f'max {d.max():.4f}; header equal {same:.4f} (CPU closures {sorted(set(ec[index].tolist()))}); '
              f'lit mean luminance {means[name]:.4f}, bad {bad}')
        if np.percentile(d, 99) > tolerance:
            failures.append(f'{directory} {name}: guide p99 {np.percentile(d, 99):.4f} above {tolerance}')
        if same < 0.99:
            failures.append(f'{directory} {name}: header equal for {same:.4f} of pixels')
        if bad:
            failures.append(f'{directory} {name}: {bad} lit pixels NaN, Inf or negative')
    return failures, means


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('directory')
    parser.add_argument('--tolerance', type=float, default=0.03)
    args = parser.parse_args()
    expects = {os.path.basename(p)[:-len('.expect.csv')]: read_expect(p) for p in glob.glob(os.path.join(args.directory, '*.expect.csv'))}
    if not expects:
        sys.exit(f'{args.directory}: no .expect.csv files')
    failures = []
    means = {}
    for mode in sorted(os.listdir(args.directory)):
        directory = os.path.join(args.directory, mode)
        if os.path.isfile(os.path.join(directory, 'raw_br.surface.slab-header.bin')):
            f, m = check_mode(directory, expects, args.tolerance)
            failures += f
            means[mode] = m
    if 'deferred_vsm' in means and 'stochastic' in means:
        for name in sorted(set(means['deferred_vsm']) & set(means['stochastic'])):
            a, b = means['deferred_vsm'][name], means['stochastic'][name]
            print(f'lit {name}: deferred_vsm {a:.4f}, stochastic {b:.4f}, ratio {b / a if a else float("nan"):.4f}')
    for f in failures:
        print('FAIL', f)
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
