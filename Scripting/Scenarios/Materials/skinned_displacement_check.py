"""Compares SkinnedDisplacement.cs's captures: python skinned_displacement_check.py <SKINNED_DISPLACEMENT_DIR>

The bar's largest share of the image over a swing, displaced against plain. The displacement widens the bar, so displaced must not be
smaller. Exits 1 on a failure."""
import json
import sys
from pathlib import Path

import numpy as np


def shares(root: Path) -> list[float]:
    result = []
    for path in sorted(root.rglob("*.bin")):
        side = json.loads(Path(str(path) + ".json").read_text())
        depth = np.fromfile(path, "<f4").reshape(side["height"], side["width"], -1)[..., 0]
        result.append(float((np.isfinite(depth) & (depth > 0.0) & (depth < 5.0)).mean()))
    return result


if __name__ == "__main__":
    root = Path(sys.argv[1])
    plain, displaced = shares(root / "plain"), shares(root / "displaced")
    print("plain    ", " ".join(f"{s:.2f}" for s in plain))
    print("displaced", " ".join(f"{s:.2f}" for s in displaced))
    ok = bool(plain) and bool(displaced) and max(plain) > 0.1 and max(displaced) >= 0.98 * max(plain)
    print(f"{'' if ok else 'FAIL '}largest share: plain {max(plain, default=0):.3f}, displaced {max(displaced, default=0):.3f}")
    sys.exit(0 if ok else 1)
