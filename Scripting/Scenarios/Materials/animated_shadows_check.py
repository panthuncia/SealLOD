"""Compares AnimatedShadows.cs's captures: python animated_shadows_check.py <ANIMATED_SHADOWS_DIR> [--images]

Each still must match its reference (the same shapes with every shadow page rebuilt). A pixel differs when its luminance is off by
more than a quarter of the brighter of the two; soft shadow edges leave a few. The panel's motion while time displaces it must match
its motion while the model moves as far. Exits 1 on a failure. --images writes a PNG beside each capture."""
import json
import sys
from pathlib import Path

import numpy as np

PAIRS = [("t12", "t12_ref"), ("t12_moving", "t12_ref"), ("t4_stepped", "t4_ref"), ("v4", "t4_ref"), ("v12", "t12_ref")]
MAX_DIFFERING = 0.0015  # of the image
MOTION_TOLERANCE = 0.02  # of the model's motion


def still(root: Path, name: str) -> np.ndarray:
    side = json.loads(next((root / name).glob("*.json")).read_text())
    data = np.fromfile(root / name / "hdr_pre_upscale.mean.bin", "<f4")
    width = side.get("width")
    if width is None:
        width = round((data.size / 4 * side["camera"]["aspect"]) ** 0.5)
    return data.reshape(-1, width, 4)[..., :3] if data.size % (width * 4) == 0 else data[-(data.size // (width * 4)) * width * 4:].reshape(-1, width, 4)[..., :3]


def raw(path: Path, kind: str) -> np.ndarray:
    side = json.loads(Path(str(path) + ".json").read_text())
    channels = side["row_bytes"] // side["width"] // np.dtype(kind).itemsize
    return np.fromfile(path, kind).reshape(side["height"], side["width"], channels).astype(np.float64)


def check_stills(root: Path, images: bool) -> bool:
    ok = True
    luminance = {}
    for name in sorted({n for pair in PAIRS for n in pair}):
        if not (root / name).exists():
            continue
        image = still(root, name)
        luminance[name] = image @ np.array([0.2126, 0.7152, 0.0722])
        if images:
            from PIL import Image
            Image.fromarray((np.clip(image / 1.5, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)).resize((960, 600)).save(root / f"{name}.png")
    a, b = luminance["t4_ref"], luminance["t12_ref"]
    apart = (abs(a - b) > 0.25 * np.maximum(a, b) + 1e-3).mean()
    print(f"the two references differ on {apart:.2%} of the image")
    ok &= apart > 0.02
    for name, reference in PAIRS:
        if name not in luminance:
            print(f"  FAIL {name}: no capture")
            ok = False
            continue
        a, b = luminance[name], luminance[reference]
        off = (abs(a - b) > 0.25 * np.maximum(a, b) + 1e-3).mean()
        good = off <= MAX_DIFFERING
        ok &= good
        print(f"{'' if good else '  FAIL '}{name} against {reference}: {off:.3%} of the image differs")
    return ok


def check_motion(root: Path) -> bool:
    def frames(name):
        out = []
        for depth in sorted((root / name).glob("*LinearDepth*.bin")):
            motion = depth.with_name(depth.name.replace(DEPTH, MOTION))
            out.append((raw(depth, "<f4")[..., 0], raw(motion, "<f2")[..., :2]))
        return out
    DEPTH = next((root / "moving_time").glob("*LinearDepth*.bin")).name.rsplit(".", 2)[0]
    MOTION = next((root / "moving_time").glob("*otion*.bin")).name.rsplit(".", 2)[0]
    timed, moved = frames("moving_time"), frames("moving_model")
    # The panel: where the model's motion is not zero, away from its outline. The two runs' frames are matched by depth, since the
    # model's transform reaches the GPU a few frames after the script writes it.
    best = None
    for j, (d1, m1) in enumerate(moved):
        panel = np.hypot(m1[..., 0], m1[..., 1]) > 1e-6
        inner = panel.copy()
        for axis in (0, 1):
            for shift in (-4, 4):
                inner &= np.roll(panel, shift, axis)
        if inner.sum() < 1000:
            continue
        for i, (d0, m0) in enumerate(timed):
            gap = np.median(abs(d0[inner] - d1[inner]) / d1[inner])
            if best is None or gap < best[0]:
                best = (gap, i, j, inner, m0, m1)
    if best is None:
        print("  FAIL motion: the model never moved")
        return False
    gap, i, j, inner, m0, m1 = best
    size = np.hypot(m1[..., 0], m1[..., 1])[inner]
    off = np.hypot(*(m0 - m1)[inner].T) / size
    good = gap < 1e-3 and np.percentile(off, 95) < MOTION_TOLERANCE
    print(f"{'' if good else '  FAIL '}motion (frames {i}, {j}; depth within {gap:.1e}): {inner.sum()} pixels, off by {np.median(off):.2%} "
          f"(95th percentile {np.percentile(off, 95):.2%}) of the model's")
    return good


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    passed = check_stills(directory, "--images" in sys.argv)
    passed = check_motion(directory) and passed
    sys.exit(0 if passed else 1)
