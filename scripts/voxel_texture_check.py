"""voxel_texture_check.py <CLodEval.exe> <cache.clodmeta> <base color .dds/.png> [--cutoff 0.502] [--rays 256] [--name x]

Holds a mesh's voxels against its cut-out texture, with no renderer: which texels their UVs name, and how much of the view they
cover beside the source triangles, alpha tested or not. One line per voxel group of the mesh, finest first.
  clear%   cells whose texel fails the alpha test          black%  cells whose texel is black (all of RGB below 8/255)
  opacity  mean stored opacity of the cells kept           cover   share of parallel rays through the group's box that its cells stop
  cut      the same for the triangles, alpha tested        solid   the same for the triangles without the test
"cover" is a drawn image's coverage, as every kept cell draws solid; it should be near "cut". A group that stands for a part of the
mesh is held against the triangles in its box, so only a root group's figures are exact."""
import argparse, csv, os, subprocess, sys, tempfile
import numpy as np
from PIL import Image

DIRECTIONS = np.array([[1, 0, 0], [0, 1, 0], [.7, .7, .1], [-.7, .7, .1], [.6, .3, .74], [.2, -.6, .77]], float)

def read(path):
    with open(path) as f:
        head = f.readline().strip().split(",")
        rows = np.loadtxt(f, delimiter=",", ndmin=2)
    return head, rows

def texel(image, uv):
    h, w = image.shape[:2]
    uv = uv - np.floor(uv)
    return image[np.minimum((uv[:, 1] * h).astype(int), h - 1), np.minimum((uv[:, 0] * w).astype(int), w - 1)]

def coverage(direction, low, high, rays, tri, image, cutoff, cells, width):
    """Orthographic coverage of the box: cells, cut-out triangles, solid triangles, as counts of pixels."""
    d = direction / np.linalg.norm(direction)
    a = np.cross(d, [0, 0, 1.0]) if abs(d[2]) < .9 else np.cross(d, [0, 1.0, 0]); a /= np.linalg.norm(a); b = np.cross(d, a)
    corners = np.array([[x, y, z] for x in (low[0], high[0]) for y in (low[1], high[1]) for z in (low[2], high[2])])
    p = np.stack([corners @ a, corners @ b], 1); lo, size = p.min(0), (p.max(0) - p.min(0)).max(); step = size / rays
    solid, cut = np.zeros((rays, rays), bool), np.zeros((rays, rays), bool)
    for t in tri:
        q = np.stack([t[:, :3] @ a, t[:, :3] @ b], 1); q = (q - lo) / step
        x0, y0 = np.maximum(np.floor(q.min(0)).astype(int), 0); x1, y1 = np.minimum(np.ceil(q.max(0)).astype(int) + 1, rays)
        area = (q[1, 0] - q[0, 0]) * (q[2, 1] - q[0, 1]) - (q[2, 0] - q[0, 0]) * (q[1, 1] - q[0, 1])
        if x1 <= x0 or y1 <= y0 or abs(area) < 1e-9: continue
        gx, gy = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5)
        w1 = ((gx - q[0, 0]) * (q[2, 1] - q[0, 1]) - (q[2, 0] - q[0, 0]) * (gy - q[0, 1])) / area
        w2 = ((q[1, 0] - q[0, 0]) * (gy - q[0, 1]) - (gx - q[0, 0]) * (q[1, 1] - q[0, 1])) / area
        inside = (w1 >= 0) & (w2 >= 0) & (w1 + w2 <= 1)
        if not inside.any(): continue
        ys, xs = np.nonzero(inside); solid[ys + y0, xs + x0] = True
        u = t[0, 3:] + w1[inside][:, None] * (t[1, 3:] - t[0, 3:]) + w2[inside][:, None] * (t[2, 3:] - t[0, 3:])
        keep = texel(image, u)[:, 3] >= cutoff; cut[ys[keep] + y0, xs[keep] + x0] = True
    # A cell's silhouette: march the pixel's ray through the grid.
    grid = np.round((cells - low) / width).astype(int); n = grid.max(0) + 1
    full = np.zeros(n + 1, bool); full[tuple(grid.T)] = True
    gx, gy = np.meshgrid(np.arange(rays) + .5, np.arange(rays) + .5)
    origin = (lo[0] + gx * step)[..., None] * a + (lo[1] + gy * step)[..., None] * b
    depth = corners @ d; hit = np.zeros((rays, rays), bool)
    for s in np.arange(depth.min(), depth.max() + width / 8, width / 8):
        c = np.floor((origin + s * d - low) / width).astype(int); ok = ((c >= 0) & (c < n)).all(-1); c[~ok] = n
        hit |= full[tuple(np.moveaxis(c, -1, 0))]
    return hit.sum(), cut.sum(), solid.sum()

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("tool"); ap.add_argument("mesh"); ap.add_argument("texture")
    ap.add_argument("--cutoff", type=float, default=128 / 255); ap.add_argument("--rays", type=int, default=256); ap.add_argument("--name", default="")
    o = ap.parse_args()
    image = np.asarray(Image.open(o.texture).convert("RGBA"), np.float32) / 255
    with tempfile.TemporaryDirectory() as tmp:
        c, t = os.path.join(tmp, "c.csv"), os.path.join(tmp, "t.csv")
        subprocess.run([o.tool, "voxel-samples", o.mesh, "--cells", c, "--triangles", t], check=True, stdin=subprocess.DEVNULL)
        with open(c) as f: empty = len(f.readlines()) < 2
        if empty: print(f"{o.name or o.mesh}: no voxels"); return
        head, cells = read(c); _, tri = read(t)
    clear = image[..., 3] < o.cutoff; black = (image[..., :3] < 8 / 255).all(-1)
    print(f"{o.name or o.mesh}: texture {clear.mean():.1%} transparent, {black[clear].mean() if clear.any() else 0:.1%} of that black, {black[~clear].mean():.1%} of the rest black; {len(tri)} triangles")
    print(f"  {'group':>5} {'depth':>5} {'width':>7} {'cells':>6} {'clear%':>6} {'black%':>6} {'opacity':>7} {'cover':>6} {'cut':>6} {'solid':>6} {'cover/cut':>9}")
    tri = tri.reshape(-1, 3, 5)
    for g in sorted(set(cells[:, 0]), key=lambda g: (cells[cells[:, 0] == g][0, 1], g)):
        r = cells[cells[:, 0] == g]; w = r[0, 3]; xyz = r[:, 4:7]; low, high = xyz.min(0), xyz.max(0) + w
        s = texel(image, r[:, 7:9]); mid = tri[..., :3].mean(1); inside = ((mid >= low - w) & (mid <= high + w)).all(1)
        n = np.array([coverage(d, low, high, o.rays, tri[inside], image, o.cutoff, xyz, w) for d in DIRECTIONS], float).sum(0) / (len(DIRECTIONS) * o.rays ** 2)
        print(f"  {int(g):5} {int(r[0, 1]):5} {w:7.2f} {len(r):6} {(s[:, 3] < o.cutoff).mean():6.1%} {(s[:, :3] < 8 / 255).all(1).mean():6.1%} {r[:, 9].mean():7.2f} {n[0]:6.3f} {n[1]:6.3f} {n[2]:6.3f} {n[0] / max(n[1], 1e-9):9.2f}")

if __name__ == "__main__":
    main()
