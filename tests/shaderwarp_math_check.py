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

# ---- Motion-aware reprojection (RG-MC): a Python mirror of the shader branch and the CPU gate ----
# Constants exactly as the add-on sends them (shaderwarp.cpp): 32 px cap at 1920 wide, 1.5 px/frame threshold,
# agreement max(1 px, 0.25*|r_tile|), 45 degree direction reject, 75% of a tile's samples valid and agreeing.
RG_W, RG_H = 1920, 1080
RG_GATE = (32.0, 1.5, 1.0, 0.25)
RG_GATE2 = (0.75, 0.70710678, 16.0)
RG_FAIL = []


def check(name, ok):
    if not ok:
        RG_FAIL.append(name)
        print("RG-MC FAIL:", name)


def capped(shift, width=RG_W):
    cap = RG_GATE[0] * width / 1920.0
    l = math.hypot(shift[0], shift[1])
    if l > cap and l > 0.0:
        return (shift[0] * cap / l, shift[1] * cap / l)
    return shift


def mv_alpha(dt_us, game_us):
    if game_us == 0:
        return -1.0
    ratio = dt_us / game_us
    if ratio > 0.6:
        return -1.0
    return min(ratio, 0.5)


def decode_vector(raw, extent, pars, jitter=(0.0, 0.0)):
    if extent[2] < 0.5 or extent[0] < 1.0 or extent[1] < 1.0:
        return None
    if not (math.isfinite(raw[0]) and math.isfinite(raw[1])):
        return None
    if pars[0] != 0.0 and math.isfinite(pars[0]) and (raw[0] == pars[0] or raw[1] == pars[0]):
        return None
    if extent[2] < 1.5:
        vec = (raw[0], raw[1])
    else:
        vec = (raw[0] * extent[0] * 0.5, -raw[1] * extent[1] * 0.5)
    if pars[1] > 0.5:
        vec = (vec[0] - jitter[0], vec[1] - jitter[1])
    return vec if (math.isfinite(vec[0]) and math.isfinite(vec[1])) else None


def camera_q(pf, size, rotation, proj):
    qcam = pf
    if abs(proj[0]) < 1e-9 or abs(proj[1]) < 1e-9:
        return None
    ndc = (pf[0] / size[0] * 2.0 - 1.0, 1.0 - pf[1] / size[1] * 2.0)
    ray = (ndc[0] / proj[0], ndc[1] / proj[1], 1.0)
    v = [ray[0] * rotation[0 * 4 + k] + ray[1] * rotation[1 * 4 + k] + ray[2] * rotation[2 * 4 + k] for k in range(3)]
    if v[2] <= 1e-6:
        return None
    n2 = (v[0] * proj[0] / v[2], v[1] * proj[1] / v[2])
    q = ((n2[0] * 0.5 + 0.5) * size[0], (0.5 - n2[1] * 0.5) * size[1])
    return q if (math.isfinite(q[0]) and math.isfinite(q[1])) else None


def agrees(a, b, tol):
    if (a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 > tol * tol:
        return False
    la, lb = math.hypot(*a), math.hypot(*b)
    if la > 1e-6 and lb > 1e-6 and (a[0] * b[0] + a[1] * b[1]) < RG_GATE2[1] * la * lb:
        return False
    return True


def residual_at(p, raw_at, extent, pars, jitter, rotation, proj, camera=True):
    d = decode_vector(raw_at(p), extent, pars, jitter)
    if d is None:
        return None
    if pars[2] > 0.5 and camera:
        pf = (p[0] + 0.5, p[1] + 0.5)
        qc = camera_q(pf, (extent[0], extent[1]), rotation, proj)
        if qc is None:
            return None
        r = (d[0] - (qc[0] - pf[0]), d[1] - (qc[1] - pf[1]))
    else:
        r = d
    return r if (math.isfinite(r[0]) and math.isfinite(r[1])) else None


def tile_gate(samples):
    """samples: 64 entries, residual pair or None. Returns (r_tile or None, active, agree, n)."""
    valid = [s for s in samples if s is not None]
    n = len(valid)
    if n == 0:
        return None, False, 0, 0
    xs = sorted([s[0] for s in valid] + [3.4e38] * (64 - n))
    ys = sorted([s[1] for s in valid] + [3.4e38] * (64 - n))
    if n % 2 == 1:
        rt = (xs[n // 2], ys[n // 2])
    else:
        rt = (0.5 * (xs[n // 2 - 1] + xs[n // 2]), 0.5 * (ys[n // 2 - 1] + ys[n // 2]))
    tol = max(RG_GATE[2], RG_GATE[3] * math.hypot(*rt))
    agree = sum(1 for s in valid if agrees(s, rt, tol))
    need = math.ceil(RG_GATE2[0] * 64.0 - 0.001)
    active = n >= need and agree + 0.001 >= RG_GATE2[0] * n and math.hypot(*rt) >= RG_GATE[1]
    return rt, active, agree, n


def tile_prior(grid, gx, gy, gw, gh):
    if grid[gy][gx] is not None and grid[gy][gx][2] > 0.5:
        return grid[gy][gx][:2]
    for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (1, -1), (-1, 1), (1, 1)):
        qx, qy = gx + dx, gy + dy
        if qx < 0 or qy < 0 or qx >= gw or qy >= gh:
            continue
        if grid[qy][qx] is not None and grid[qy][qx][2] > 0.5:
            return grid[qy][qx][:2]
    return None


def rg_mc(own, pf, from_uv, rt, raw_at, extent, pars, jitter, rotation, proj, alpha, camera=True):
    """Mirror of the shader's RG-MC candidate: returns (hit, q)."""
    def res(p):
        return residual_at(p, raw_at, extent, pars, jitter, rotation, proj, camera)

    tol = max(RG_GATE[2], RG_GATE[3] * math.hypot(*rt))
    rp = res(own)
    output_ok = rp is not None and agrees(rp, rt, tol)
    # (r is current to previous, the DLSS convention: the object moves by -r per game frame, so the extra picture,
    # alpha game frames on, looks for its content at its old place q = p + alpha * r, the opposite side from r.)
    q = (pf[0] + capped((alpha * rt[0], alpha * rt[1]))[0], pf[1] + capped((alpha * rt[0], alpha * rt[1]))[1])

    def res_q(qq):
        if qq[0] < 0.0 or qq[1] < 0.0 or qq[0] >= extent[0] or qq[1] >= extent[1]:
            return None
        return res((int(qq[0]), int(qq[1])))

    rs = res_q(q)
    accepted = (rs is not None and agrees(rs, rt, tol)) or output_ok
    if not accepted:
        q = (from_uv[0] * extent[0], from_uv[1] * extent[1])
        for _ in range(2):
            rq = res_q(q)
            if rq is None:
                break
            sh = capped((alpha * rq[0], alpha * rq[1]))
            q = (q[0] + (pf[0] + sh[0] - q[0]) * 0.7, q[1] + (pf[1] + sh[1] - q[1]) * 0.7)
            rs = res_q(q)
            if rs is not None and agrees(rs, rt, tol):
                accepted = True
                break
    return (True, q) if accepted else (False, q)


# Decode cases, Y sign, sentinel, non-finite.
ext_pix = (RG_W, RG_H, 1.0, 0.5)
ext_nrm = (RG_W, RG_H, 2.0, 0.5)
check("pixel-space decode", decode_vector((10.0, -5.0), ext_pix, (0.0, 0.0, 0.0)) == (10.0, -5.0))
check("pixel-space decode y keeps sign", decode_vector((0.0, 7.0), ext_pix, (0.0, 0.0, 0.0)) == (0.0, 7.0))
check("normalised decode x", abs(decode_vector((0.01, 0.02), ext_nrm, (0.0, 0.0, 0.0))[0] - 0.01 * RG_W * 0.5) < 1e-9)
check("normalised decode y flipped", abs(decode_vector((0.01, 0.02), ext_nrm, (0.0, 0.0, 0.0))[1] - (-0.02 * RG_H * 0.5)) < 1e-9)
check("decode off", decode_vector((10.0, 5.0), (RG_W, RG_H, 0.0, 0.5), (0.0, 0.0, 0.0)) is None)
check("sentinel raw x reject", decode_vector((3.0, 1.0), ext_pix, (3.0, 0.0, 0.0)) is None)
check("sentinel raw y reject", decode_vector((1.0, 3.0), ext_pix, (3.0, 0.0, 0.0)) is None)
check("sentinel zero is no sentinel", decode_vector((0.0, 1.0), ext_pix, (0.0, 0.0, 0.0)) == (0.0, 1.0))
check("sentinel non-finite is no sentinel", decode_vector((1.0, 2.0), ext_pix, (float("nan"), 0.0, 0.0)) == (1.0, 2.0))
check("sentinel other value passes", decode_vector((3.0, 1.0), ext_pix, (4.0, 0.0, 0.0)) == (3.0, 1.0))
check("non-finite raw reject", decode_vector((float("inf"), 1.0), ext_pix, (0.0, 0.0, 0.0)) is None)
check("nan raw reject", decode_vector((1.0, float("nan")), ext_pix, (0.0, 0.0, 0.0)) is None)

# Jitter: this frame's minus the previous frame's, only when the jittered flag is set.
check("jitter on", decode_vector((10.0, 5.0), ext_pix, (0.0, 1.0, 0.0), (0.25, -0.5)) == (9.75, 5.5))
check("jitter off", decode_vector((10.0, 5.0), ext_pix, (0.0, 0.0, 0.0), (0.25, -0.5)) == (10.0, 5.0))

# Alpha: dt over the game interval, 0.5 cap, off above 0.6 game frames or with no interval.
check("alpha zero dt", mv_alpha(0, 20000) == 0.0)
check("alpha ratio", abs(mv_alpha(5000, 20000) - 0.25) < 1e-12)
check("alpha below half", abs(mv_alpha(9999, 20000) - 0.49995) < 1e-12)
check("alpha at half", mv_alpha(10000, 20000) == 0.5)
check("alpha clamped at 0.5", mv_alpha(11000, 20000) == 0.5)
check("alpha still on at 0.6", mv_alpha(12000, 20000) == 0.5)
check("alpha off over 0.6", mv_alpha(12001, 20000) < 0.0)
check("alpha off over one frame", mv_alpha(25000, 20000) < 0.0)
check("alpha off no interval", mv_alpha(5000, 0) < 0.0)
check("alpha off zero over zero", mv_alpha(0, 0) < 0.0)

# Cap: 32 px at 1920 wide, scaled with the width.
L = math.hypot(*capped((100.0, 0.0)))
check("cap 32 px at 1920", abs(L - 32.0) < 1e-6 and abs(capped((100.0, 0.0))[0] - 32.0) < 1e-6)
check("cap scaled at 960", abs(capped((100.0, 0.0), 960)[0] - 16.0) < 1e-6 and abs(capped((0.0, 100.0), 960)[1] - 16.0) < 1e-6)
check("cap keeps small shift", capped((3.0, 4.0)) == (3.0, 4.0))
check("cap diagonal", abs(math.hypot(*capped((40.0, 40.0))) - 32.0) < 1e-6)

# Camera field: a yawed previous camera; residual subtracts the per-pixel field only when the camera flag is set.
def yaw_rotation(rad):
    c, s = math.cos(rad), math.sin(rad)
    cur = [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)]
    prev = [(c, 0.0, -s), (0.0, 1.0, 0.0), (s, 0.0, c)]  # right, up, fwd of the previous camera
    out = [0.0] * 16
    for j in range(3):
        for i in range(3):
            out[j * 4 + i] = sum(cur[j][k] * prev[i][k] for k in range(3))
    out[15] = 1.0
    return out


YAW = yaw_rotation(math.radians(2.0))
P00, P11 = 1.0 / (math.tan(math.radians(75.0) / 2) * RG_W / RG_H), 1.0 / math.tan(math.radians(75.0) / 2)
P = (P00, P11)
pf0 = (960.5, 540.5)
q0 = camera_q(pf0, (RG_W, RG_H), YAW, P)
check("camera_q identity at centre gives the same pixel", max(abs(a - b) for a, b in zip(camera_q((400.5, 300.5), (RG_W, RG_H), [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1], P), (400.5, 300.5))) < 1e-9)
check("camera_q turns the view", q0 is not None and abs(q0[0] - pf0[0]) > 5.0)
q_off = camera_q((100.5, 200.5), (RG_W, RG_H), YAW, P)
cam_flow = (q_off[0] - 100.5, q_off[1] - 200.5)
raw_cam = lambda p: cam_flow  # every pixel's raw vector equals the camera field there
r_on = residual_at((100, 200), raw_cam, ext_pix, (0.0, 0.0, 1.0), (0.0, 0.0), YAW, P)
r_off = residual_at((100, 200), raw_cam, ext_pix, (0.0, 0.0, 0.0), (0.0, 0.0), YAW, P)
check("camera field subtracted once with flag", r_on is not None and abs(r_on[0]) < 1e-9 and abs(r_on[1]) < 1e-9)
check("camera flag off leaves raw", r_off is not None and abs(r_off[0] - cam_flow[0]) < 1e-9 and abs(r_off[1] - cam_flow[1]) < 1e-9)

# agrees: tolerance and the 45 degree direction reject.
check("agrees within tolerance", agrees((1.3, 0.0), (0.7, 0.6), 1.0))
check("agrees rejects distance", not agrees((1.3, 0.0), (0.2, 0.0), 1.0))
check("agrees rejects off direction inside tolerance", not agrees((1.3, 0.0), (0.7, 0.75), 1.0))
check("agrees rejects opposite", not agrees((5.0, 0.0), (-5.0, 0.0), 2.5))

# Tile gate: coherent, noise, threshold, validity, median, 75% agreement, odd and even counts.
coh = [(5.0, 2.0)] * 64
rt, act, ag, n = tile_gate(coh)
check("tile coherent active", act and rt == (5.0, 2.0) and ag == 64 and n == 64)
noise = [(5.0, 2.0) if i % 2 == 0 else (-5.0, -2.0) for i in range(64)]
rt, act, ag, n = tile_gate(noise)
check("tile noise inactive", not act and abs(rt[0]) < 1e-9 and abs(rt[1]) < 1e-9)
rt, act, ag, n = tile_gate([(1.4, 0.0)] * 64)
check("tile below 1.5 px/frame", not act)
rt, act, ag, n = tile_gate([(1.6, 0.0)] * 64)
check("tile above 1.5 px/frame", act and abs(rt[0] - 1.6) < 1e-9)
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 48 + [None] * 16)
check("tile 48 of 64 active", act and n == 48 and ag == 48)
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 47 + [None] * 17)
check("tile 47 of 64 inactive", not act and n == 47)
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 36 + [(-5.0, -2.0)] * 12 + [None] * 16)
check("tile 36 of 48 agreeing active", act and n == 48 and ag == 36 and rt == (5.0, 2.0))
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 35 + [(-5.0, -2.0)] * 13 + [None] * 16)
check("tile 35 of 48 agreeing inactive", not act and n == 48 and ag == 35)
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 48 + [(0.0, 0.0)] + [None] * 15)
check("tile odd median and 48 of 49", act and rt == (5.0, 2.0) and ag == 48 and n == 49)
rt, act, ag, n = tile_gate([(5.0, 2.0)] * 24 + [(7.0, 2.0)] * 24 + [None] * 16)
check("tile even median", act and abs(rt[0] - 6.0) < 1e-9 and abs(rt[1] - 2.0) < 1e-9 and ag == 48)
check("tile empty", tile_gate([None] * 64)[1] is False)

# Halo: own tile first, then cardinal neighbours in order, then diagonals.
INACTIVE = (9.0, 9.0, 0.0, 0.0)
grid = [[None] * 3 for _ in range(3)]  # None is outside or inactive, both skipped
grid[1][1] = INACTIVE
grid[1][0] = (3.0, 1.0, 1.0, 1.0)  # (-1, 0)
grid[1][2] = (4.0, 1.0, 1.0, 1.0)  # (1, 0)
grid[0][1] = (1.0, 2.0, 1.0, 1.0)  # (0, -1)
grid[2][1] = (1.0, 3.0, 1.0, 1.0)  # (0, 1)
check("halo cardinal order", tile_prior(grid, 1, 1, 3, 3) == (3.0, 1.0))
grid[1][0] = INACTIVE
check("halo next cardinal", tile_prior(grid, 1, 1, 3, 3) == (4.0, 1.0))
grid[1][2] = INACTIVE
check("halo vertical next", tile_prior(grid, 1, 1, 3, 3) == (1.0, 2.0))
grid[0][1] = INACTIVE
check("halo last cardinal", tile_prior(grid, 1, 1, 3, 3) == (1.0, 3.0))
grid[2][1] = INACTIVE
grid[0][0] = (7.0, 7.0, 1.0, 1.0)
grid[0][2] = (8.0, 8.0, 1.0, 1.0)
check("halo diagonal order", tile_prior(grid, 1, 1, 3, 3) == (7.0, 7.0))
grid[0][0] = INACTIVE
check("halo next diagonal", tile_prior(grid, 1, 1, 3, 3) == (8.0, 8.0))
grid[0][2] = INACTIVE
grid[2][2] = (2.5, 2.5, 1.0, 1.0)
check("halo last diagonal", tile_prior(grid, 1, 1, 3, 3) == (2.5, 2.5))
check("halo edge finds nothing active", tile_prior(grid, 2, 0, 3, 3) is None)
grid[0][1] = (2.0, 2.0, 1.0, 1.0)
check("halo edge neighbour", tile_prior(grid, 0, 0, 3, 3) == (2.0, 2.0))
grid[1][1] = (5.0, 5.0, 1.0, 1.0)
check("halo own active first", tile_prior(grid, 1, 1, 3, 3) == (5.0, 5.0))

# Candidate acceptance: source at q_c OR output at p; damped fixed point; neither agrees; cap on the shift.
# r = (10, 0) is a current-to-previous vector: the object was 10 px to the right of its place now, so it moves
# left at 10 px a game frame. The extra picture, alpha = 0.5 on, shows it 5 px further left, and the source for
# output pixel pf is 5 px to its right: q_c = pf + 5 = (105.5, 100.5) (texel 105).
own = (100, 100)
pf = (100.5, 100.5)
from_uv = (pf[0] / RG_W, pf[1] / RG_H)
tile_r = (10.0, 0.0)  # shift with alpha 0.5 is 5 px, well inside the cap
extent = ext_pix
pars_nocam = (0.0, 0.0, 0.0)
rot_id = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
qc = (pf[0] + 5.0, pf[1])  # (105.5, 100.5)
hit, q = rg_mc(own, pf, from_uv, tile_r, lambda p: (10.0, 0.0), extent, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("source agrees at q_c", hit and abs(q[0] - qc[0]) < 1e-9 and abs(q[1] - qc[1]) < 1e-9)
check("source texel at q_c is 105", int(qc[0]) == 105 and int(qc[1]) == 100)
hit, q = rg_mc(own, pf, from_uv, tile_r, lambda p: (16.0, 0.0) if p[0] == 105 else (10.0, 0.0), extent, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("source disagrees, output at p agrees", hit and abs(q[0] - qc[0]) < 1e-9)
hit, q = rg_mc(own, pf, from_uv, tile_r, lambda p: (16.0, 0.0), extent, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("neither agrees rejects", not hit)
# Fixed point: the output residual (16 px) and q_c's residual (0, background) disagree with the 10 px tile.
# Step 1: r at own is 16, q = 100.5 + 0.7 * (0.5 * 16) = 106.1 (texel 106), where the residual 16 px disagrees
# (distance 6 > 2.5). Step 2: q = 106.1 + 0.7 * ((100.5 + 8) - 106.1) = 107.78 (texel 107), where 10 px agrees.
# Accepted at 107.78.
def field(p):
    if p[0] == 105:
        return (0.0, 0.0)
    if p[0] in (100, 106):
        return (16.0, 0.0)
    if p[0] == 107:
        return (10.0, 0.0)
    return (0.0, 0.0)
hit, q = rg_mc(own, pf, from_uv, tile_r, field, extent, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("fixed point accepts on the second step", hit and abs(q[0] - 107.78) < 0.01)
# One step only would stop at 106.1 with a residual that disagrees: not accepted when 107 still holds 16 px.
def field_onestep(p):
    if p[0] in (100, 106, 107):
        return (16.0, 0.0)
    return (0.0, 0.0)
hit, q = rg_mc(own, pf, from_uv, tile_r, field_onestep, extent, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("fixed point rejects when the landing residual disagrees", not hit and abs(q[0] - 107.78) < 0.01)
# Cap in the candidate and the steps: a 200 px tile residual with alpha 0.5 asks for 100 px, capped to 32 px:
# q_c = pf + 32 = 132.5 (texel 132), and the uncapped 232.5 (texel 232) is never read.
seen = []


def raw_big(p):
    seen.append(p)
    if p[0] == 132:  # pf + 32 = 132.5 -> texel 132
        return (200.0, 0.0)
    return (0.0, 0.0)


hit, q = rg_mc(own, pf, from_uv, (200.0, 0.0), raw_big, extent, (0.0, 0.0, 0.0), (0.0, 0.0), rot_id, P, 0.5)
check("candidate capped to 32 px", hit and abs(q[0] - (pf[0] + 32.0)) < 1e-9 and (132, 100) in seen and (232, 100) not in seen)

# End to end from a known moving object, in the direction DLSS uses (current to previous: the vector is the place in
# the previous frame minus the place in this frame). Frame N-1 holds the object at x in [800, 840); frame N at
# x in [812, 852): it moved 12 px to the right. A pixel on the object in frame N carries raw (-12, 0); the static
# background carries (0, 0). The extra picture is half a game frame on (alpha = 0.5), so the object should be shown
# at x in [818, 858), and the source for an output pixel on it is the object's place in frame N, 6 px to its left.
OBJ_PREV = (800, 840)
OBJ_NOW = (812, 852)
MOVE = OBJ_NOW[0] - OBJ_PREV[0]  # +12 px a game frame to the right


def object_frame_now(x):
    return OBJ_NOW[0] <= x < OBJ_NOW[1]


def raw_object(p):
    return (-float(MOVE), 0.0) if object_frame_now(p[0]) else (0.0, 0.0)


def residual_object(p):
    return residual_at(p, raw_object, ext_pix, (0.0, 0.0, 0.0), (0.0, 0.0), rot_id, P)


obj_px = [(x, y) for y in (100, 101) for x in range(OBJ_NOW[0], OBJ_NOW[0] + 32)]  # 64 samples, all on the object
rt, act, ag, n = tile_gate([residual_object(q) for q in obj_px])
check("moving object tile is active with the vector it really has", act and rt == (-float(MOVE), 0.0) and n == 64)

# On the object (in both footprints): the source is the object's place in frame N, 6 px behind the output pixel.
own = (820, 100)
pf = (820.5, 100.5)
hit, q = rg_mc(own, pf, (pf[0] / RG_W, pf[1] / RG_H), rt, raw_object, ext_pix, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("moving object moves on the way it is going", hit and abs(q[0] - (pf[0] - 0.5 * MOVE)) < 1e-9 and abs(q[1] - pf[1]) < 1e-9)
check("moving object source is on the object in frame N", hit and object_frame_now(int(q[0])))
# Trailing strip (vacated behind the object): output agrees, the candidate is background in frame N (fill), not the object.
own = (814, 100)
pf = (814.5, 100.5)
hit, q = rg_mc(own, pf, (pf[0] / RG_W, pf[1] / RG_H), rt, raw_object, ext_pix, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("trailing strip takes the background behind the object", hit and abs(q[0] - (pf[0] - 0.5 * MOVE)) < 1e-9 and not object_frame_now(int(q[0])))
# Leading strip (uncovered ahead of the object): the source agrees, the object's frame-N front edge is shown there.
own = (856, 100)
pf = (856.5, 100.5)
hit, q = rg_mc(own, pf, (pf[0] / RG_W, pf[1] / RG_H), rt, raw_object, ext_pix, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("leading strip takes the object's front edge", hit and abs(q[0] - (pf[0] - 0.5 * MOVE)) < 1e-9 and object_frame_now(int(q[0])))
# Far from the object: background at p and at q_c, no candidate accepted, today's path stays.
own = (950, 100)
pf = (950.5, 100.5)
hit, q = rg_mc(own, pf, (pf[0] / RG_W, pf[1] / RG_H), rt, raw_object, ext_pix, pars_nocam, (0.0, 0.0), rot_id, P, 0.5)
check("background away from the object is left alone", not hit)

# The same object with the camera turned (camera_motion_included set): the raw vector is the camera field plus the
# object's own (-12, 0). The residual subtracts the camera field and the source is the same as without the turn.
def raw_cam_object(p):
    pf_ = (p[0] + 0.5, p[1] + 0.5)
    qc_ = camera_q(pf_, (RG_W, RG_H), YAW, P)
    c = (qc_[0] - pf_[0], qc_[1] - pf_[1])
    return (c[0] - MOVE, c[1]) if object_frame_now(p[0]) else c


def residual_cam_object(p):
    return residual_at(p, raw_cam_object, ext_pix, (0.0, 0.0, 1.0), (0.0, 0.0), YAW, P)


rt_c, act_c, ag_c, n_c = tile_gate([residual_cam_object(q) for q in obj_px])
check("camera turn subtracted: object tile keeps its own vector", act_c and abs(rt_c[0] + MOVE) < 1e-9 and abs(rt_c[1]) < 1e-9)
rc_behind = residual_cam_object((500, 100))
check("camera turn subtracted: static background has no residual", rc_behind is not None and abs(rc_behind[0]) < 1e-9 and abs(rc_behind[1]) < 1e-9)
own = (820, 100)
pf = (820.5, 100.5)
hit, q = rg_mc(own, pf, (pf[0] / RG_W, pf[1] / RG_H), rt_c, raw_cam_object, ext_pix, (0.0, 0.0, 1.0), (0.0, 0.0), YAW, P, 0.5)
check("moving object with the camera turned moves on the way it is going", hit and abs(q[0] - (pf[0] - 0.5 * MOVE)) < 1e-9 and abs(q[1] - pf[1]) < 1e-9)

print(f"RG-MC mirror: {len(RG_FAIL)} failed")
print("OK" if (p95 <= 1.0 and not RG_FAIL) else "FAIL")
raise SystemExit(0 if (p95 <= 1.0 and not RG_FAIL) else 1)
