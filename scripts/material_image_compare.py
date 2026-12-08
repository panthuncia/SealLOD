"""Image comparison for the slab material work (docs/material/Slab_Implementation_Plan.md P0.2, P0.6).

Reads the uncompressed DDS files `capture.hdr` writes (RGBA32F, RGBA16F, R32F), and its raw reads (a target `raw:<resource>`,
or `surface` for the canonical surface targets) through their .json sidecars. Reports how two renders differ in ways that
matter for material changes:

    material_image_compare.py compare A B [--tile N] [--diff OUT.dds] [--tolerances T.json] [--json]
        A against B (B is the baseline). Exits 1 when --tolerances is given and a metric exceeds it.
    material_image_compare.py aa OUT.json IMAGE IMAGE [IMAGE...] [--tile N] [--margin M]
        Tolerances from A/A runs: the same configuration rendered twice or more. Every pair is compared and each metric's
        worst value, times the margin (default 1.5), is written as its tolerance.
    material_image_compare.py check A B T [--tile N]
        compare with --tolerances, printing only the verdict.

T (--tolerances, check) is a JSON file of metric limits or the name of a profile in config/material_image_tolerances.json:
deferred, stochastic, pathtraced or surface (P0.6, from the baseline A/A sets).

Metrics, all on RGB and relative to the baseline's mean luminance unless noted:
    mean_abs        mean absolute per-pixel, per-channel difference
    p95_abs, p99_abs, max_abs
                    percentiles and maximum of the per-pixel largest channel difference
    tile_mean, tile_p95, tile_max
                    the same on NxN tile means (default 16): local averaging removes noise and leaves bias, which is
                    the error a material change is judged by (the method of docs/deferred-shading-optimization-experiments.md)
    mean_ratio      mean luminance of A over B (1 is unbiased)
Background pixels (zero alpha in both, for surface dumps) are excluded when --mask-alpha is given.
"""
import argparse
import itertools
import json
import os
import struct
import sys

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)

# DXGI format -> (dtype, stored channels, scale). UNorm formats are scaled to [0, 1].
DXGI_LAYOUTS = {
    2: (np.float32, 4, None),   # R32G32B32A32_FLOAT
    6: (np.float32, 3, None),   # R32G32B32_FLOAT
    10: (np.float16, 4, None),  # R16G16B16A16_FLOAT
    28: (np.uint8, 4, 255.0),   # R8G8B8A8_UNORM
    41: (np.float32, 1, None),  # R32_FLOAT
}
D3DFMT_LAYOUTS = {116: (np.float32, 4, None), 113: (np.float16, 4, None)}
# rhi::Format ordinal (the raw sidecar's "format") -> (dtype, channels, scale).
RAW_LAYOUTS = {
    2: (np.float32, 4, None),   # R32G32B32A32_Float
    10: (np.float16, 4, None),  # R16G16B16A16_Float
    16: (np.float32, 2, None),  # R32G32_Float
    24: (np.uint8, 4, 255.0),   # R8G8B8A8_UNorm
    30: (np.float16, 2, None),  # R16G16_Float
    37: (np.float32, 1, None),  # R32_Float
    38: (np.uint32, 1, None),   # R32_UInt (the slab header; scripts/slab_storage_decode.py decodes it)
}
METRICS = ('mean_abs', 'p95_abs', 'p99_abs', 'max_abs', 'tile_mean', 'tile_p95', 'tile_max')


def to_rgba(pixels, scale):
    """HxWxC -> HxWx4 float64: one channel is broadcast to RGB, missing channels are 0 and alpha 1."""
    height, width, stored = pixels.shape
    pixels = pixels.astype(np.float64)
    if scale is not None:
        pixels /= scale
    if stored == 1:
        return np.concatenate([np.repeat(pixels, 3, axis=2), np.ones((height, width, 1))], axis=2)
    if stored < 4:
        pad = np.zeros((height, width, 3 - stored)) if stored < 3 else np.zeros((height, width, 0))
        return np.concatenate([pixels, pad, np.ones((height, width, 1))], axis=2)
    return pixels


def read_raw(path):
    """A capture.hdr raw read: tight rows, described by the .json sidecar beside it."""
    with open(path + '.json', encoding='utf-8') as f:
        meta = json.load(f)
    layout = RAW_LAYOUTS.get(meta['format'])
    if layout is None:
        raise ValueError(f'{path}: unsupported rhi format {meta["format"]}')
    dtype, stored, scale = layout
    width, height = meta['width'], meta['height']
    if meta['row_bytes'] != width * stored * np.dtype(dtype).itemsize:
        raise ValueError(f'{path}: row size {meta["row_bytes"]} does not match format {meta["format"]}')
    pixels = np.fromfile(path, dtype=dtype, count=width * height * stored).reshape(height, width, stored)
    return to_rgba(pixels, scale)


def read_image(path):
    """Returns an HxWx4 float64 array from a DDS file or a raw read with a sidecar."""
    if os.path.exists(path + '.json'):
        return read_raw(path)
    return read_dds(path)


def read_dds(path):
    """Returns an HxWx4 float64 array (one-channel files are broadcast to RGB with alpha 1)."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:4] != b'DDS ':
        raise ValueError(f'{path}: not a DDS file')
    height = int.from_bytes(data[12:16], 'little')
    width = int.from_bytes(data[16:20], 'little')
    fourcc = data[84:88]
    if fourcc == b'DX10':
        fmt = int.from_bytes(data[128:132], 'little')
        layout, offset = DXGI_LAYOUTS.get(fmt), 148
    else:
        fmt = int.from_bytes(fourcc, 'little')
        layout, offset = D3DFMT_LAYOUTS.get(fmt), 128
    if layout is None:
        raise ValueError(f'{path}: unsupported DDS format {fmt}')
    dtype, stored, scale = layout
    pixels = np.frombuffer(data, dtype=dtype, count=width * height * stored, offset=offset).reshape(height, width, stored)
    return to_rgba(pixels, scale)


def write_dds_rgba32f(path, image):
    """Writes an HxWx4 array as an RGBA32F DDS with a DX10 header (readable by read_dds and most viewers)."""
    height, width = image.shape[:2]
    header = bytearray(148)
    header[0:4] = b'DDS '
    struct.pack_into('<7I', header, 4, 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x8, height, width, width * 16, 0, 1)
    struct.pack_into('<2I', header, 76, 32, 0x4)  # pixel format: size, DDPF_FOURCC
    header[84:88] = b'DX10'
    struct.pack_into('<I', header, 108, 0x1000)  # caps: texture
    struct.pack_into('<5I', header, 128, 2, 3, 0, 1, 0)  # R32G32B32A32_FLOAT, TEXTURE2D, misc, array size 1
    with open(path, 'wb') as f:
        f.write(bytes(header))
        f.write(np.ascontiguousarray(image, dtype=np.float32).tobytes())


def tile_means(x, tile):
    h, w = x.shape[0] // tile, x.shape[1] // tile
    return x[:h * tile, :w * tile].reshape(h, tile, w, tile, -1).mean(axis=(1, 3))


def compare(a, b, tile=16, mask_alpha=False):
    if a.shape != b.shape:
        raise ValueError(f'image sizes differ: {a.shape[:2]} vs {b.shape[:2]}')
    rgb_a, rgb_b = a[..., :3], b[..., :3]
    valid = np.ones(a.shape[:2], dtype=bool)
    if mask_alpha:
        valid = (a[..., 3] > 0) | (b[..., 3] > 0)
    if not valid.any():
        raise ValueError('no pixels to compare')
    scale = max(float((rgb_b[valid] @ LUMA).mean()), 1e-12)
    diff = np.abs(rgb_a - rgb_b)
    per_pixel = diff.max(axis=2)[valid]
    masked = np.where(valid[..., None], rgb_a - rgb_b, 0.0)
    tiles = np.abs(tile_means(masked, tile)).max(axis=2).ravel()
    result = {
        'mean_abs': float(diff[valid].mean()) / scale,
        'p95_abs': float(np.percentile(per_pixel, 95)) / scale,
        'p99_abs': float(np.percentile(per_pixel, 99)) / scale,
        'max_abs': float(per_pixel.max()) / scale,
        'tile_mean': float(tiles.mean()) / scale,
        'tile_p95': float(np.percentile(tiles, 95)) / scale,
        'tile_max': float(tiles.max()) / scale,
        'mean_ratio': float((rgb_a[valid] @ LUMA).mean()) / scale,
        'pixels': int(valid.sum()),
        'baseline_mean_luminance': scale,
    }
    return result, np.concatenate([diff, np.ones(diff.shape[:2] + (1,))], axis=2)


PROFILES = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'config', 'material_image_tolerances.json')


def load_tolerances(name_or_path):
    if os.path.exists(name_or_path):
        with open(name_or_path, encoding='utf-8') as f:
            return json.load(f)
    with open(PROFILES, encoding='utf-8') as f:
        profiles = json.load(f)
    if name_or_path not in profiles or name_or_path.startswith('_'):
        raise SystemExit(f'no tolerance file or profile named {name_or_path!r} (profiles: '
                         + ', '.join(k for k, v in profiles.items() if isinstance(v, dict) and 'mean_abs' in v) + ')')
    return profiles[name_or_path]


def exceeded(result, tolerances):
    failures = []
    for metric in METRICS:
        if metric in tolerances and result[metric] > tolerances[metric]:
            failures.append(f'{metric} {result[metric]:.4g} > {tolerances[metric]:.4g}')
    if 'mean_ratio' in tolerances and abs(result['mean_ratio'] - 1.0) > tolerances['mean_ratio']:
        failures.append(f'|mean_ratio - 1| {abs(result["mean_ratio"] - 1.0):.4g} > {tolerances["mean_ratio"]:.4g}')
    return failures


def print_result(result):
    for key in METRICS + ('mean_ratio',):
        print(f'{key:>10}  {result[key]:.6g}')
    print(f'{"pixels":>10}  {result["pixels"]}   (baseline mean luminance {result["baseline_mean_luminance"]:.6g})')


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)
    p = sub.add_parser('compare')
    p.add_argument('a')
    p.add_argument('b')
    p.add_argument('--tile', type=int, default=16)
    p.add_argument('--diff')
    p.add_argument('--tolerances')
    p.add_argument('--mask-alpha', action='store_true')
    p.add_argument('--json', action='store_true')
    p = sub.add_parser('aa')
    p.add_argument('out')
    p.add_argument('images', nargs='+')
    p.add_argument('--tile', type=int, default=16)
    p.add_argument('--margin', type=float, default=1.5)
    p.add_argument('--mask-alpha', action='store_true')
    p = sub.add_parser('check')
    p.add_argument('a')
    p.add_argument('b')
    p.add_argument('tolerances')
    p.add_argument('--tile', type=int, default=16)
    p.add_argument('--mask-alpha', action='store_true')
    args = parser.parse_args(argv)

    if args.command == 'aa':
        if len(args.images) < 2:
            parser.error('aa needs at least two images of the same configuration')
        images = [read_image(path) for path in args.images]
        worst = {metric: 0.0 for metric in METRICS}
        worst_ratio = 0.0
        for a, b in itertools.combinations(images, 2):
            result, _ = compare(a, b, args.tile, args.mask_alpha)
            for metric in METRICS:
                worst[metric] = max(worst[metric], result[metric])
            worst_ratio = max(worst_ratio, abs(result['mean_ratio'] - 1.0))
        tolerances = {metric: value * args.margin for metric, value in worst.items()}
        tolerances['mean_ratio'] = worst_ratio * args.margin
        tolerances['_source'] = {'images': args.images, 'tile': args.tile, 'margin': args.margin}
        with open(args.out, 'w', encoding='utf-8') as f:
            json.dump(tolerances, f, indent=2)
            f.write('\n')
        print(json.dumps(tolerances, indent=2))
        return 0

    a, b = read_image(args.a), read_image(args.b)
    result, diff = compare(a, b, args.tile, args.mask_alpha)
    tolerance_path = args.tolerances
    if tolerance_path:
        failures = exceeded(result, load_tolerances(tolerance_path))
    else:
        failures = []
    if args.command == 'check':
        print('PASS' if not failures else 'FAIL: ' + '; '.join(failures))
        return 1 if failures else 0
    if getattr(args, 'diff', None):
        write_dds_rgba32f(args.diff, diff)
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print_result(result)
        for failure in failures:
            print('FAIL ' + failure)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
