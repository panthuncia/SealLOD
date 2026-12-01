"""Static normal load at a crossing of two clamped guides. Run with Python, NumPy and SciPy."""

from itertools import product

import numpy as np
from scipy.optimize import root


LENGTH = 0.16       # m
N = 16              # midpoint quadrature loads per guide
WEIGHT = 1e-4       # N per guide
EI = (4e-6, 24e-6)  # N m^2, upper and lower cantilevers
DIAMETER = 0.004    # m, effective bundle contact distance
GAP = 0.0005        # m of initial clearance beyond DIAMETER
ARM = (np.arange(N) + 0.5) * LENGTH / N
CROSS = 11
CORNERS = np.array(list(product((0, 1), repeat=3)))


def compliance():
    """Cantilever Green function at two load arms. Forces are in units of one guide's weight."""
    near = np.minimum.outer(ARM, ARM)
    far = np.maximum.outer(ARM, ARM)
    return np.array([WEIGHT * near**2 * (3 * far - near) / (6 * stiffness) for stiffness in EI])


def rest_positions():
    pos = np.zeros((2, N, 3))
    pos[0, :, 0] = ARM - ARM[CROSS]
    pos[0, :, 1] = DIAMETER + GAP
    pos[1, :, 2] = ARM - ARM[CROSS]
    return pos


def sparse_contact(beam, free, gap):
    # Exact Schur complement of one unilateral normal row coupled to both beams.
    force = max(0.0, -(gap + free[0, CROSS] - free[1, CROSS]) / beam[:, CROSS, CROSS].sum())
    loads = np.zeros((2, N))
    loads[:, CROSS] = [force, -force]
    return free + (beam @ loads[..., None])[..., 0], loads


def slide_cycle(beam, normal_load, sign):
    # Local contact tangent halfway between the orthogonal guide axes. Only the transverse
    # component contributes bending compliance (axial compliance neglected). Keep the same
    # crossing for this short excursion. External force is applied to the upper guide.
    upper, lower = 0.5 * beam[:, CROSS, CROSS]
    anchor = 0.0
    slips = 0
    sliding = 0.0
    previous_force = 0.0
    for force in sign * np.r_[np.linspace(0, 0.30, 31), np.linspace(0.29, 0, 30)]:
        reaction = (anchor - upper * force) / (upper + lower)
        if sliding * (force - previous_force) > 0 or abs(reaction) > 0.4 * normal_load:
            reaction = np.copysign(0.3 * normal_load, reaction)
            sliding = -np.sign(reaction)
            anchor = upper * force + (upper + lower) * reaction
            slips += 1
        else:
            sliding = 0.0
        previous_force = force
    return anchor, reaction, slips


class GridPressure:
    """Vertical part of the S5 trilinear pressure gather and other-guide share, in force/guide weight.

    Unit guide mass, equal quadrature masses. Grid origin follows the head. Bounds pad the fixture.
    """

    def __init__(self, pos, voxel, phase, gain, local):
        self.voxel = voxel
        self.origin = pos.min(axis=(0, 1)) - voxel * (5 + np.array([0.31, phase, 0.63]))
        self.shape = tuple(np.ceil(np.ptp(pos, axis=(0, 1)) / voxel).astype(int) + 13)
        self.gain = gain  # pressure acceleration at unit overpressure, as a multiple of g
        rest_mass = self.splat(pos)[3].sum(axis=0)
        self.threshold = np.maximum(rest_mass, 0.05 * rest_mass.max()) if local else 1.25 * rest_mass.max()

    def splat(self, pos):
        coord = (pos - self.origin) / self.voxel
        base = np.floor(coord).astype(int)
        frac = coord - base
        indices = base[:, :, None, :] + CORNERS
        ids = np.ravel_multi_index(np.moveaxis(indices, -1, 0), self.shape)
        w = np.where(CORNERS, frac[:, :, None, :], 1 - frac[:, :, None, :])
        weights = w.prod(axis=-1)
        mass = np.stack([np.bincount(idx.ravel(), row.ravel() / N, minlength=np.prod(self.shape))
                         for idx, row in zip(ids, weights)])
        grad_y = w[..., 0] * w[..., 2] * (2 * CORNERS[:, 1] - 1)
        return ids, weights, grad_y, mass

    def forces(self, pos):
        ids, _, grad, masses = self.splat(pos)
        total = masses.sum(axis=0)
        pressure = np.maximum(total / self.threshold - 1, 0)
        other_share = masses[::-1] / np.maximum(total, 1e-20)
        at_corner = np.take_along_axis(pressure * other_share, ids.reshape(2, -1), axis=1).reshape(ids.shape)
        return -(self.gain / N) * np.sum(grad * at_corner, axis=2)


def compare():
    beam = compliance()
    free = -beam.sum(axis=-1) / N
    pos = rest_positions()

    def report(method, disp, loads, translated, level=1.0):
        gap = GAP + disp[0, CROSS] - disp[1, CROSS]
        print(f"{method},{level:.2f},{-1000 * disp[0, CROSS]:.3f},{1000 * gap:.3f},"
              f"{100 * loads[0].sum():.2f},{100 * loads[1].sum():.2f},{100 * translated:.2f}")

    print("method,gravity_fraction_reached,upper_sag_mm,surface_gap_mm,upper_push_pct,lower_push_pct,translated_net_pct_one_weight")
    report("independent", free, np.zeros_like(free), 0)
    displacement, loads = sparse_contact(beam, free, GAP)
    report("one crossing", displacement, loads, 0)
    assert abs(GAP + displacement[0, CROSS] - displacement[1, CROSS]) < 1e-12
    assert abs(loads.sum()) < 1e-12 and loads[0].sum() > 0
    # Separated pair and equal freefall must generate no reaction.
    assert not sparse_contact(beam, free, 0.02)[1].any()
    assert not sparse_contact(beam, np.full_like(free, -0.04), GAP)[1].any()

    for local in (False, True):
        for voxel in (0.01, 0.02):
            for phase in (0.23, 0.73):
                grid = GridPressure(pos, voxel, phase, gain=10, local=local)

                def residual(flat):
                    moved = pos.copy()
                    moved[:, :, 1] += flat.reshape(2, N)
                    load = grid.forces(moved)
                    return (flat.reshape(2, N) - level * free - (beam @ load[..., None])[..., 0]).ravel()

                # Follow the equilibrium from the unloaded shape. A trilinear gradient can jump across a cell face.
                # If continuation stalls there, show only the last verified load.
                disp = np.zeros_like(free)
                reached = 0.0
                for level in np.linspace(0.05, 1.0, 20):
                    sol = root(residual, (disp + 0.05 * free).ravel(), tol=1e-10)
                    if np.max(np.abs(residual(sol.x))) > 1e-7:
                        break
                    reached = level
                    disp = sol.x.reshape(2, N)
                moved = pos.copy()
                moved[:, :, 1] += disp
                # Translate both together inside the grid with all separations at rest. Any net push here is artificial.
                translated = grid.forces(pos + [0, -0.005, 0]).sum()
                label = "cell-rest" if local else "global"
                report(f"{label} {voxel*1000:g}mm phase {phase}", disp, grid.forces(moved), translated, reached)

    for sign in (-1, 1):
        offset, reaction, slips = slide_cycle(beam, loads[0].sum(), sign)
        assert slips and sign * offset > 0 and abs(reaction) <= 0.4 * loads[0].sum()
        print(f"tangential pulse {sign:+d}: retained relative offset {offset*1000:.3f} mm, "
              f"static reaction {reaction*100:.2f}% of one guide weight")


if __name__ == "__main__":
    compare()
