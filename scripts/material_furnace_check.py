"""White-furnace check of the material baselines (docs/material/Slab_Implementation_Plan.md P0.3, Phase 1 gate).

In a uniform environment of radiance 1 with nothing else in view, a convex object's pixel shows its directional albedo
E(mu) at that pixel's view cosine. This script predicts every sphere pixel of MaterialBaselines.cs's furnace layout from the
captured normals and the f64 reference (SlabReferenceTool albedo), and reports measured / predicted per fixture and path.

    material_furnace_check.py BASELINES_DIR [--tool PATH] [--json OUT]

BASELINES_DIR is SLAB_BASELINE_DIR/furnace. Masks and normals come from deferred_noshadow/1's surface targets; the camera
position from its .capture.json. The fixture table below must match the scenario's furnace layout and make_fixtures.py.
"""
import argparse
import csv
import io
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import material_image_compare as mic  # noqa: E402

ROUGHNESS = (5, 20, 40, 60, 80, 100)
RADIUS = 0.5


def fixtures():
    """name -> (centre, reference parameters, mask predicate inputs)."""
    out = {}
    for i, r in enumerate(ROUGHNESS):
        x = (i - (len(ROUGHNESS) - 1) / 2.0) * 3.0
        out[f'dielectric_r{r:02d}'] = ((x, 0.5, 0.0), {'diffuse': '0.8', 'f0': '0.04', 'roughness': r / 100.0},
                                       ('base', (0.8, 0.8, 0.8), r / 100.0))
        out[f'metal_r{r:02d}'] = ((x, 0.5, -3.0), {'diffuse': '0', 'f0': '1,0.78,0.34', 'roughness': r / 100.0},
                                  ('f0', (1.0, 0.78, 0.341), r / 100.0))
    out['red_dielectric'] = ((0.0, 0.5, 3.0), {'diffuse': '0.7,0.08,0.05', 'f0': '0.04', 'roughness': 0.5},
                             ('base', (0.698, 0.078, 0.051), 0.5))
    return out


def albedo_table(tool, parameters):
    args = [tool, 'albedo', '--steps', '128', '--diffuse', parameters['diffuse'], '--f0', parameters['f0'],
            '--roughness', str(parameters['roughness'])]
    text = subprocess.run(args, check=True, capture_output=True, text=True).stdout
    rows = list(csv.DictReader(io.StringIO(text)))
    mu = np.array([float(r['mu']) for r in rows])
    rgb = np.array([[float(r['r']), float(r['g']), float(r['b'])] for r in rows])
    return mu, rgb


def erode(mask, r=3):
    out = mask.copy()
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            out &= np.roll(np.roll(mask, dy, 0), dx, 1)
    return out


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('baselines')
    parser.add_argument('--tool', default=None, help='SlabReferenceTool.exe (default: searched under ../../build)')
    parser.add_argument('--json')
    args = parser.parse_args(argv)
    root = Path(args.baselines)
    tool = args.tool
    if tool is None:
        found = sorted(Path(__file__).resolve().parents[2].glob('build/*/BasicRenderer/**/SlabReferenceTool.exe'))
        if not found:
            parser.error('SlabReferenceTool.exe not found; pass --tool')
        tool = str(found[0])

    surface = root / 'deferred_noshadow' / '1'
    base = mic.read_image(str(surface / 'raw_sarp.surface.base-color-opacity.bin'))[..., :3]
    f0 = mic.read_image(str(surface / 'raw_sarp.surface.specular-ao.bin'))[..., :3] ** 2  # stored square-root encoded (BF-21)
    normal_roughness = mic.read_image(str(surface / 'raw_sarp.surface.normal-roughness.bin'))
    normals, roughness = normal_roughness[..., :3], normal_roughness[..., 3]
    sidecar = json.loads((surface / 'all.bin.capture.json').read_text(encoding='utf-8'))
    eye = np.array(sidecar['camera']['position'])

    images = {}
    for mode, name in (('deferred_noshadow', 'hdr.bin'), ('deferred_vsm', 'hdr.bin'), ('stochastic', 'hdr.bin'),
                       ('pathtraced', 'accumulation.dds')):
        path = root / mode / '1' / name
        if path.exists():
            images[mode] = mic.read_image(str(path))[..., :3]

    results = {}
    print('| Fixture | px | predicted | ' + ' | '.join(f'{m} / predicted' for m in images) + ' |')
    print('|---|---|---|' + '---|' * len(images))
    for name, (centre, parameters, (field, value, r)) in fixtures().items():
        source = base if field == 'base' else f0
        mask = np.all(np.abs(source - np.array(value)) < 0.01, axis=-1) & (np.abs(roughness - r) < 0.01)
        mask = erode(mask)
        count = int(mask.sum())
        if count == 0:
            print(f'| {name} | 0 | (no pixels) |')
            continue
        n = normals[mask]
        n /= np.linalg.norm(n, axis=1, keepdims=True)
        point = np.array(centre) + RADIUS * n
        v = eye - point
        v /= np.linalg.norm(v, axis=1, keepdims=True)
        mu = np.clip(np.sum(n * v, axis=1), 0.0, 1.0)
        table_mu, table_rgb = albedo_table(tool, parameters)
        predicted = np.stack([np.interp(mu, table_mu, table_rgb[:, c]) for c in range(3)], axis=1)
        predicted_lum = float((predicted @ mic.LUMA).mean())
        entry = {'pixels': count, 'predicted': predicted_lum, 'measured': {}}
        cells = []
        for mode, image in images.items():
            measured = image[mask]
            ratio = float((measured @ mic.LUMA).mean()) / predicted_lum
            per_channel = measured.mean(axis=0) / predicted.mean(axis=0)
            entry['measured'][mode] = {'ratio': ratio, 'per_channel': per_channel.tolist()}
            cells.append(f'{ratio:.3f} ({per_channel[0]:.2f},{per_channel[1]:.2f},{per_channel[2]:.2f})')
        results[name] = entry
        print(f'| {name} | {count} | {predicted_lum:.4f} | ' + ' | '.join(cells) + ' |')
    if args.json:
        Path(args.json).write_text(json.dumps(results, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
