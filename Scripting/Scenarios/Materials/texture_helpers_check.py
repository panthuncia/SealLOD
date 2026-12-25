"""Compares TextureHelpers.cs's captures: python texture_helpers_check.py <TEXTURE_HELPERS_DIR> [--images]

Each card with a helper must look like the same card with its written-out twin. Blocks of 16 by 16 pixels are compared (the path
tracer leaves noise): one differs when its mean luminance is off by more than a twentieth of the brighter of the two. Exits 1 on a failure. --images writes a PNG beside each capture."""
import sys
from pathlib import Path

import numpy as np

from animated_shadows_check import still

CARDS = ["scroll", "spin", "flipbook", "flow", "footprints", "filtered noise", "vertex alpha", "vertex alpha coverage"]
MAX_DIFFERING = 0.005  # of the card's blocks
BLOCK = 16


def blocks(image: np.ndarray) -> np.ndarray:
    rows, columns = image.shape[0] // BLOCK, image.shape[1] // BLOCK
    return image[:rows * BLOCK, :columns * BLOCK].reshape(rows, BLOCK, columns, BLOCK).mean((1, 3))


def main() -> int:
    root = Path(sys.argv[1])
    images = {}
    for name in ("helpers", "twins"):
        if not (root / name).exists():
            print(f"  FAIL {name}: no capture")
            return 1
        images[name] = still(root, name)
        if "--images" in sys.argv:
            from PIL import Image
            Image.fromarray((np.clip(images[name] / 1.5, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)).save(root / f"{name}.png")
    a, b = (image @ np.array([0.2126, 0.7152, 0.0722]) for image in images.values())
    height, width = a.shape
    # The camera looks at the grid's centre from 4.2 m with a vertical field of view of 40 degrees.
    metre = height / (2 * 4.2 * np.tan(np.radians(20)))
    ok = True
    for index, card in enumerate(CARDS):
        x = width / 2 + (index % 4 - 1.5) * 1.1 * metre
        top = height / 2 + (-1.05 if index < 4 else 0.05) * metre
        rows, columns = slice(round(top), round(top + metre)), slice(round(x - metre / 2), round(x + metre / 2))
        p, q = blocks(a[rows, columns]), blocks(b[rows, columns])
        off = (abs(p - q) > 0.05 * np.maximum(p, q) + 1e-3).mean()
        shown = p.max() > 0.02
        good = off <= MAX_DIFFERING and shown
        ok &= good
        print(f"{'' if good else '  FAIL '}{card}: {off:.3%} of the card differs{'' if shown else ', and it is black'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
