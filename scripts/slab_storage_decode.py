"""Decode the slab storage of a capture.hdr "surface" capture (docs/material/Slab_Implementation_Plan.md P3.5, P3.8).

Reads raw_br.surface.slab-header.bin; for pixels whose header counts a coat, the cover in raw_sarp.surface.payload0/1.bin;
for pixels with the fuzz bit, the fuzz record in raw_br.surface.slab-fuzz.bin; and for pixels with the glint bit, the glint
context in raw_br.surface.slab-glint.bin; for pixels with an extension kind, its record in raw_materials.surface.slab-ext.bin (layout:
Plugins/Materials/SlabCore/include/ORGMaterials/Slab/SlabStorage.h, Plugins/Materials/shaders/include/slabStorage.hlsli). Prints pixel counts by layout, closure
count, template and tier, and the covers' and fuzz records' value ranges; checks that every header decodes to a known
layout with its written bit set, and that stored covers and fuzz layers are present and in range. When the capture holds the
identity (raw_sarp.surface.identity.bin) and linear depth (raw_Builtin__PrimaryCamera__LinearDepthMap.bin), it also checks
that every covered pixel (one a surface writer wrote, or one the deferred pass lights) has a header, a slab's or a domain's
(layout 5, P5b.3).

    python scripts/slab_storage_decode.py <capture directory> [--json out.json]

Exit status 1 when a check fails.
"""

import argparse
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from material_image_compare import read_raw  # noqa: E402

# SlabStorage.h kSlabStorageLayoutVersion: header bit 17 marks a fuzz layer, its record in br.surface.slab-fuzz; bit 18 a glint,
# its context in br.surface.slab-glint (SlabGlint.h EncodeGlint); bit 19 a domain pixel (no closures, its contributor lights it);
# bits 20-24 the extension kind (layout 6): closure 0 is the registered closure kind with that id (16-31), its 16-byte record in
# materials.surface.slab-ext.
LAYOUT_VERSION = 6
FIRST_REGISTERED_KIND = 16
TEMPLATES = {0: 'unsupported', 1: 'single', 2: 'single_coverage', 3: 'mix2', 4: 'layer', 5: 'layer_mix2', 6: 'layer2'}


def read_uint(path, channels=1):
    with open(path + '.json', encoding='utf-8') as f:
        meta = json.load(f)
    width, height = meta['width'], meta['height']
    if meta['row_bytes'] != width * 4 * channels:
        raise ValueError(f'{path}: expected {channels} 32-bit channel(s)')
    shape = (height, width) if channels == 1 else (height, width, channels)
    return np.fromfile(path, dtype=np.uint32, count=width * height * channels).reshape(shape)


def unorm10(bits, shift):
    return ((bits >> shift) & 1023).astype(np.float64) / 1023.0


def oct_decode(e):
    n = np.stack([e[..., 0], e[..., 1], 1.0 - np.abs(e[..., 0]) - np.abs(e[..., 1])], axis=-1)
    t = np.clip(-n[..., 2], 0.0, 1.0)
    n[..., 0] += np.where(n[..., 0] >= 0.0, -t, t)
    n[..., 1] += np.where(n[..., 1] >= 0.0, -t, t)
    return n / np.linalg.norm(n, axis=-1, keepdims=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('directory')
    parser.add_argument('--json', help='write the summary here as JSON')
    args = parser.parse_args()

    header = read_uint(os.path.join(args.directory, 'raw_br.surface.slab-header.bin'))
    layout = header & 0xF
    closures = (header >> 4) & 0x7
    template = (header >> 7) & 0x7
    tier = (header >> 10) & 0x3
    written = (header >> 31) & 1
    colored = (header >> 16) & 1
    fuzzed = (header >> 17) & 1
    glinted = (header >> 18) & 1
    domained = (header >> 19) & 1
    extension_kind = (header >> 20) & 0x1F

    failures = []
    written_header = layout != 0
    domain = written_header & (domained == 1)
    slab = written_header & ~domain
    summary = {'pixels': int(header.size), 'no_header': int((~written_header).sum()), 'slab': int(slab.sum()), 'domain': int(domain.sum())}
    if np.any(domain & (closures != 0)):
        failures.append(f'{int((domain & (closures != 0)).sum())} domain headers that count closures')

    # Coverage (P5b.3): every pixel a surface writer wrote (its identity) and every pixel the deferred pass lights (a linear
    # depth that is not the far value, 0x7F7FFFFF) has a header.
    identity_path = os.path.join(args.directory, 'raw_sarp.surface.identity.bin')
    depth_path = os.path.join(args.directory, 'raw_Builtin__PrimaryCamera__LinearDepthMap.bin')
    if os.path.exists(identity_path + '.json') and os.path.exists(depth_path + '.json'):
        identity = read_uint(identity_path, 2)
        depth = read_uint(depth_path)
        covered_pixels = (identity[..., 0] != 0xFFFFFFFF) | (depth != 0x7F7FFFFF)
        summary['covered'] = int(covered_pixels.sum())
        missing = covered_pixels & ~written_header
        summary['covered_without_header'] = int(missing.sum())
        if missing.any():
            ys, xs = np.nonzero(missing)
            failures.append(f'{int(missing.sum())} covered pixels without a header (first at x={int(xs[0])}, y={int(ys[0])})')
    else:
        summary['covered'] = None
    if np.any(written_header & (layout != LAYOUT_VERSION)):
        failures.append(f"{int((written_header & (layout != LAYOUT_VERSION)).sum())} headers with an unknown layout")
    if np.any(written_header & (written == 0)):
        failures.append(f'{int((written_header & (written == 0)).sum())} headers without the written bit')
    if np.any(slab & ((closures < 1) | (closures > 4))):
        failures.append('closure counts outside 1-4')
    groups = {}
    for c in range(1, 5):
        for t in range(8):
            for r in range(4):
                count = int((slab & (closures == c) & (template == t) & (tier == r)).sum())
                if count:
                    groups[f'{c} closure(s), {TEMPLATES.get(t, t)}, tier {r}'] = count
    summary['groups'] = groups
    summary['colored_transmission'] = int((slab & (colored == 1)).sum())

    # The fuzz layer (P5b.1): its sheen is a closure, so a fuzzed pixel counts it; its record is sqrt(colour) and weight and
    # roughness as 10-bit unorms (SlabEncodeFuzz).
    fuzz = slab & (fuzzed == 1)
    summary['fuzz'] = int(fuzz.sum())
    if np.any(fuzz & (closures < 2)):
        failures.append(f'{int((fuzz & (closures < 2)).sum())} fuzzed pixels that do not count the sheen closure')
    if fuzz.any():
        record = read_uint(os.path.join(args.directory, 'raw_br.surface.slab-fuzz.bin'), 2)[fuzz]
        color = np.stack([unorm10(record[:, 0], s) for s in (0, 10, 20)], axis=-1) ** 2
        stats = {}
        for name, values in (('color', color), ('weight', unorm10(record[:, 1], 0)), ('roughness', unorm10(record[:, 1], 10))):
            stats[name] = {'min': values.min(axis=0).tolist(), 'mean': values.mean(axis=0).tolist(), 'max': values.max(axis=0).tolist()}
        summary['fuzz_records'] = stats
        if np.any(unorm10(record[:, 1], 0) <= 0.0):
            failures.append(f'{int((unorm10(record[:, 1], 0) <= 0.0).sum())} stored fuzz layers with no weight (partial closures)')

    # The glint (P5b.2): x, y = cell << 11 | 11-bit fraction (x bits 26-31 the level), z = half(sigma xx, xy), w = half(sigma yy)
    # | unorm8(blend) << 16 | log-coded micro-roughness << 24 (SlabGlint.h EncodeGlint).
    glint = slab & (glinted == 1)
    summary['glint'] = int(glint.sum())
    if glint.any():
        record = read_uint(os.path.join(args.directory, 'raw_br.surface.slab-glint.bin'), 4)[glint]
        level = (record[:, 0] >> 26).astype(np.float64)
        sigma_xx = (record[:, 2] & 0xFFFF).astype(np.uint16).view(np.float16).astype(np.float64)
        sigma_yy = (record[:, 3] & 0xFFFF).astype(np.uint16).view(np.float16).astype(np.float64)
        blend = ((record[:, 3] >> 16) & 0xFF) / 255.0
        micro = 1.0e-3 * (1.0e3 ** (((record[:, 3] >> 24) & 0xFF) / 255.0))
        stats = {}
        for name, values in (('level', level), ('blend', blend), ('sigma_xx', sigma_xx), ('sigma_yy', sigma_yy), ('micro_roughness', micro)):
            stats[name] = {'min': float(values.min()), 'mean': float(values.mean()), 'max': float(values.max())}
        summary['glint_records'] = stats
        if np.any(~np.isfinite(sigma_xx) | ~np.isfinite(sigma_yy) | (sigma_xx <= 0.0) | (sigma_yy <= 0.0)):
            failures.append('glint footprints that are not positive and finite')

    # The coat: a cover in the payloads when the count has room for it beside the base and any sheen.
    covered = slab & (closures >= np.where(fuzz, 3, 2))
    if np.any(covered & (tier == 0)):
        failures.append(f'{int((covered & (tier == 0)).sum())} pixels with a cover but tier 0 (slab row not published)')
    if covered.any():
        p0 = read_raw(os.path.join(args.directory, 'raw_sarp.surface.payload0.bin'))[covered]
        p1 = read_raw(os.path.join(args.directory, 'raw_sarp.surface.payload1.bin'))[covered]
        normal = oct_decode(p1[:, 2:4])
        stats = {}
        for name, values in (('transmittance', p0[:, 0:3]), ('coverage', p0[:, 3]), ('f0', p1[:, 0]), ('base_roughness', p1[:, 1])):
            stats[name] = {'min': float(values.min()), 'mean': float(values.mean()), 'max': float(values.max())}
            if values.min() < 0.0 or values.max() > 1.0:
                failures.append(f'cover {name} outside [0, 1]')
        summary['covers'] = stats
        if np.any(p0[:, 3] <= 0.0):
            failures.append(f'{int((p0[:, 3] <= 0.0).sum())} stored covers with no coverage (partial closures)')
        if np.any(np.abs(p1[:, 2:4]) > 1.0 + 1e-3):
            failures.append('octahedral normals outside [-1, 1]')
        summary['base_normal_z'] = {'min': float(normal[:, 2].min()), 'max': float(normal[:, 2].max())}

    # The extension kind (layout 6, P5b.5): a registered closure kind's id, its record (the kind's own encoding) in the ext plane.
    extended = slab & (extension_kind != 0)
    summary['extension'] = int(extended.sum())
    if np.any(written_header & (extension_kind != 0) & (extension_kind < FIRST_REGISTERED_KIND)):
        failures.append('extension kinds below the registered range (16-31)')
    if np.any(domain & (extension_kind != 0)):
        failures.append(f'{int((domain & (extension_kind != 0)).sum())} domain headers with an extension kind')
    if extended.any():
        kinds = {}
        for kind in np.unique(extension_kind[extended]):
            kinds[str(int(kind))] = int((extended & (extension_kind == kind)).sum())
        summary['extension_kinds'] = kinds
        ext_path = os.path.join(args.directory, 'raw_materials.surface.slab-ext.bin')
        if os.path.exists(ext_path + '.json'):
            record = read_uint(ext_path, 4)[extended]
            # Most kinds keep floats in the record; show them as such, and the raw words' range.
            as_float = record.view(np.float32).astype(np.float64)
            summary['extension_records'] = {
                'words_min': record.min(axis=0).tolist(), 'words_max': record.max(axis=0).tolist(),
                'as_float_min': np.nan_to_num(as_float).min(axis=0).tolist(), 'as_float_max': np.nan_to_num(as_float).max(axis=0).tolist()}
        else:
            failures.append('extension pixels but no materials.surface.slab-ext capture')

    summary['failures'] = failures
    print(json.dumps(summary, indent=2))
    if args.json:
        with open(args.json, 'w', encoding='utf-8') as f:
            json.dump(summary, f, indent=2)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
