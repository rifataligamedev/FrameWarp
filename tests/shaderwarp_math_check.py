#!/usr/bin/env python3
"""Offline check of the software warp's gather loop (src/shaderwarp_shader.inl), mirrored in Python.

For a synthetic depth field and two cameras (rendered and target, differing by a small mouse-turn rotation and a
camera translation), every target pixel's source pixel found by the 3-step fixed-point loop is compared with the
brute-force forward mapping (project each rendered pixel and see where it lands). Prints the error in pixels.

Run from the repository root:  python3 tests/shaderwarp_math_check.py
"""
import math


def matmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def vecmul(v, m):
    return [sum(v[k] * m[k][j] for k in range(4)) for j in range(4)]


def inverse(m):
    # 4x4 Gauss-Jordan, enough for the affine and projective matrices used here.
    a = [list(row) + [1.0 if i == j else 0.0 for j in range(4)] for i, row in enumerate(m)]
    for c in range(4):
        p = max(range(c, 4), key=lambda r: abs(a[r][c]))
        a[c], a[p] = a[p], a[c]
        d = a[c][c]
        a[c] = [x / d for x in a[c]]
        for r in range(4):
            if r != c:
                f = a[r][c]
                a[r] = [x - f * y for x, y in zip(a[r], a[c])]
    return [row[4:] for row in a]


def rot_y(t):
    c, s = math.cos(t), math.sin(t)
    return [[c, 0, -s, 0], [0, 1, 0, 0], [s, 0, c, 0], [0, 0, 0, 1]]


def rot_x(t):
    c, s = math.cos(t), math.sin(t)
    return [[1, 0, 0, 0], [0, c, s, 0], [0, -s, c, 0], [0, 0, 0, 1]]


def translate(x, y, z):
    return [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [x, y, z, 1]]


def perspective(fov_deg, aspect, near=0.1, far=1000.0):
    f = 1.0 / math.tan(math.radians(fov_deg) / 2)
    return [[f / aspect, 0, 0, 0], [0, f, 0, 0], [0, 0, far / (far - near), 1], [0, 0, -near * far / (far - near), 0]]


W, H = 240, 135
ASPECT = W / H
PROJ = perspective(75.0, ASPECT)

# Rendered camera at the origin looking +z; target camera turned ~1.5 deg yaw, 0.4 deg pitch and moved 3 cm.
VP_RENDERED = matmul(rot_x(0.0), PROJ)
VP_TARGET = matmul(matmul(rot_y(math.radians(1.5)), rot_x(math.radians(0.4))), PROJ)
MOVE = (0.03, 0.01, 0.02)  # the camera moving in world space = world moving the other way in view space
VP_TARGET = matmul(VP_TARGET, translate(-MOVE[0], -MOVE[1], -MOVE[2]))

M = matmul(inverse(VP_TARGET), VP_RENDERED)                        # target clip -> rendered clip
Q = matmul(inverse(VP_RENDERED), VP_TARGET)                        # rendered clip -> target clip of the same point


def rendered_depth(uv):
    """Device depth of a slanted plane 8 m ahead, as a function of rendered screen uv."""
    nx, ny = uv[0] * 2 - 1, 1 - uv[1] * 2
    z_view = 8.0 + 0.6 * nx + 0.5 * ny
    f = 1.0 / math.tan(math.radians(75.0) / 2)
    x_view = nx * z_view * ASPECT / f
    y_view = ny * z_view / f
    clip = vecmul([x_view, y_view, z_view, 1.0], PROJ)
    return clip[2] / clip[3]


def gather(px, py):
    """Mirror of the shader's loop for output pixel (px, py). Returns the source uv as a float pair."""
    ndc = ((px + 0.5) / W * 2 - 1, 1 - (py + 0.5) / H * 2)
    from_uv = ((px + 0.5) / W, (py + 0.5) / H)
    # Start at the same screen position: the rendered depth there, seen by the target camera, is the first guess.
    ct = vecmul([ndc[0], ndc[1], rendered_depth(from_uv), 1.0], Q)
    if ct[3] <= 1e-7:
        return from_uv
    z = ct[2] / ct[3]
    for _ in range(3):
        cr = vecmul([ndc[0], ndc[1], z, 1.0], M)
        suv = (cr[0] / cr[3] * 0.5 + 0.5, 0.5 - cr[1] / cr[3] * 0.5)
        from_uv = suv
        if not (0 <= suv[0] <= 1 and 0 <= suv[1] <= 1):
            return suv
        d = rendered_depth(suv)
        ct = vecmul([suv[0] * 2 - 1, 1 - suv[1] * 2, d, 1.0], Q)
        if ct[3] > 1e-7:
            z = ct[2] / ct[3]
    return from_uv


def forward(px, py):
    """Where rendered pixel (px, py) lands on the target screen, in target pixel units."""
    uv = ((px + 0.5) / W, (py + 0.5) / H)
    d = rendered_depth(uv)
    c = vecmul([uv[0] * 2 - 1, 1 - uv[1] * 2, d, 1.0], Q)
    return (c[0] / c[3] * 0.5 + 0.5) * W, (0.5 - c[1] / c[3] * 0.5) * H


# Brute force: for each target pixel, the rendered pixel whose forward projection lands nearest.
targets = {}
for py in range(0, H, 3):
    for px in range(0, W, 3):
        targets[(px, py)] = None
for py in range(H):
    for px in range(W):
        fx, fy = forward(px, py)
        tx, ty = int(fx), int(fy)
        if 0 <= tx < W and 0 <= ty < H:
            for ox in (-1, 0, 1):
                for oy in (-1, 0, 1):
                    key = (tx + ox, ty + oy)
                    if key in targets:
                        err = math.hypot(fx - (key[0] + 0.5), fy - (key[1] + 0.5))
                        if targets[key] is None or err < targets[key][0]:
                            targets[key] = (err, px, py)

errs, holes, checked = [], 0, 0
for (tx, ty), hit in targets.items():
    gu, gv = gather(tx, ty)
    inside = 0 <= gu <= 1 and 0 <= gv <= 1
    if not inside or hit is None:
        holes += 1  # source off-screen: the shader keeps the edge here
        continue
    checked += 1
    # source pixel found by gather vs the brute-force source pixel (allowing for the forward map's pixel quantisation)
    errs.append(math.hypot(gu * W - (hit[1] + 0.5), gv * H - (hit[2] + 0.5)))
errs.sort()
mean = sum(errs) / max(len(errs), 1)
p95 = errs[int(len(errs) * 0.95)] if errs else 0.0
worst = errs[-1] if errs else 0.0
print(f"checked {checked} pixels, skipped {holes} (source off-screen), mean source error {mean:.3f} px, p95 {p95:.3f} px, max {worst:.3f} px")
print("OK" if p95 <= 1.0 else "FAIL")
raise SystemExit(0 if p95 <= 1.0 else 1)
