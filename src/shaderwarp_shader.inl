// Embedded HLSL for shaderwarp.cpp (cs_5_0, compiled at start-up with D3DCompile like the add-on's other passes).
// Registers: t0 colour (picture to warp), t1 depth (device depth, red channel raw), t2 backbuffer (picture with HUD),
// t3 uiColorAlpha (HUD colour + alpha; in the HUD-holding path, the mask in alpha and the picture to warp is the
// game's own frame, HUD pixels still in it - marked texels are never sampled), t4 noWarpMask (red > 0: leave the
// pixel where it is), t5 motion vectors (copied), t6 tile buffer (written by tile_main, read by main), u0 output,
// u1 tile buffer for tile_main.
// Conventions as in latewarp.h: row-major matrices, row-vector maths (clip = worldPos * WorldToView * ViewToClip).
// The motion-aware branch (b1, RG-MC) runs only on extra-layer pictures with the setting on; when mv_extent.z
// (decode) is 0 or alpha is 0 the output is the same as before.
static const char WARP_SOURCE[] = R"HLSL(
Texture2D<float4> colour : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float4> backbuffer : register(t2);
Texture2D<float4> ui : register(t3);
Texture2D<float> mask : register(t4);
Texture2D<float4> motion : register(t5);
Texture2D<float4> tiles : register(t6);
RWTexture2D<float4> output : register(u0);
RWTexture2D<float4> tile_output : register(u1);
SamplerState linear_clamp : register(s0);

cbuffer how : register(b0)
{
	float4 size;        // xy picture/output size
	float4 depth_size;  // xy depth texture size
	float4 mask_size;   // xy mask texture size (0: no mask), z: the picture to warp holds HUD pixels where the mask is set, w: dither seed
	float4 flags;       // x hud (backbuffer + ui given), y depth inverted, z pure turn (no depth), w clip z / w of a ray's direction
};
// Motion-vector constants (40 root constants; layout matches MvGpu in shaderwarp.cpp).
cbuffer motion_how : register(b1)
{
	float4 mv_extent;   // xy copied motion-vector extent, z decode (0 off, 1 pixel-space, 2 normalised), w alpha
	float4 mv_pars;     // x invalid value, y jittered, z camera motion included, w unused
	float4 mv_jitter;   // xy jitter this frame - previous frame (pixels), zw unused
	row_major float4x4 mv_rotation;  // R_prev^T * R_cur for a row view ray (ray in current view -> previous view)
	float4 mv_proj;     // xy view_to_clip[0], view_to_clip[5] (projection x and y scales)
	float4 mv_gate;     // x applied-shift cap in px at 1920 wide, y tile threshold px/frame, z agreement px, w agreement fraction of |r_tile|
	float4 mv_gate2;    // x minimum valid/agreeing fraction of a tile, y cos(max direction change), z tile pixels, w unused
};
// M maps target clip to rendered clip; inverseM is its inverse (rendered clip to target clip of the same point).
// Same 128 bytes as Latewarp.MatrixBuffer: the add-on writes it again when the card gets to the warp (the gate), so
// the shader reads both matrices here and from no present-time copy.
cbuffer cameras : register(b2) { row_major float4x4 M; row_major float4x4 inverseM; };

uint2 scaled(uint2 p, float4 target, float4 from)
{
	return min(uint2((p + 0.5) * from.xy / target.xy), uint2(max(from.xy - 1.0, 0.0)));
}

// Catmull-Rom bicubic from the 16 source texels around uv; texels outside the picture repeat its edge, as the
// clamped bilinear sample did. (A sharper resample than bilinear for the warp's sub-pixel moves.)
float4 bicubic(float2 uv)
{
	float2 p = uv * size.xy - 0.5;  // texel centres at whole numbers
	float2 c = floor(p);
	float2 f = p - c;
	float2 f2 = f * f, f3 = f2 * f;
	float wx[4] = {-0.5 * f3.x + f2.x - 0.5 * f.x, 1.5 * f3.x - 2.5 * f2.x + 1.0, -1.5 * f3.x + 2.0 * f2.x + 0.5 * f.x, 0.5 * f3.x - 0.5 * f2.x};
	float wy[4] = {-0.5 * f3.y + f2.y - 0.5 * f.y, 1.5 * f3.y - 2.5 * f2.y + 1.0, -1.5 * f3.y + 2.0 * f2.y + 0.5 * f.y, 0.5 * f3.y - 0.5 * f2.y};
	int2 last = int2(size.xy) - 1;
	int2 base = int2(c);
	float4 sum = 0.0;
	for (int j = 0; j < 4; j++)
	{
		int y = clamp(base.y + j - 1, 0, last.y);
		float4 span = 0.0;  // (not "line": a keyword of the language)
		for (int i = 0; i < 4; i++)
		{
			int x = clamp(base.x + i - 1, 0, last.x);
			span += colour[int2(x, y)] * wx[i];
		}
		sum += span * wy[j];
	}
	return sum;
}

// The same, but leaving out every texel the HUD's mark (ui.alpha) covers and scaling the weights that remain to sum
// to one. (The picture still holds HUD pixels where the mark is set; a footprint near the mark uses only scene.)
float4 bicubic_unmarked(float2 uv, uint2 own)
{
	float2 p = uv * size.xy - 0.5;
	float2 c = floor(p);
	float2 f = p - c;
	float2 f2 = f * f, f3 = f2 * f;
	float wx[4] = {-0.5 * f3.x + f2.x - 0.5 * f.x, 1.5 * f3.x - 2.5 * f2.x + 1.0, -1.5 * f3.x + 2.0 * f2.x + 0.5 * f.x, 0.5 * f3.x - 0.5 * f2.x};
	float wy[4] = {-0.5 * f3.y + f2.y - 0.5 * f.y, 1.5 * f3.y - 2.5 * f2.y + 1.0, -1.5 * f3.y + 2.0 * f2.y + 0.5 * f.y, 0.5 * f3.y - 0.5 * f2.y};
	int2 last = int2(size.xy) - 1;
	int2 base = int2(c);
	float4 sum = 0.0;
	float wsum = 0.0;
	for (int j = 0; j < 4; j++)
	{
		int y = clamp(base.y + j - 1, 0, last.y);
		for (int i = 0; i < 4; i++)
		{
			int x = clamp(base.x + i - 1, 0, last.x);
			if (ui[int2(x, y)].a > 0.5)
				continue;
			float w = wx[i] * wy[j];
			sum += colour[int2(x, y)] * w;
			wsum += w;
		}
	}
	return wsum > 1e-4 ? sum / wsum : colour[own];
}

// Where in the rendered picture the world point the target camera sees at pixel p was drawn. False when the
// warp cannot reach it (a hole): behind the camera, outside the rendered picture, or the rendered picture's depth
// at the place it looked is not the surface this ray meets (the turn revealed what was hidden behind something).
// A camera turned on the spot (flags.z) keeps every world point on the same ray whatever its depth, so the ray is
// mapped in one step, without depth.
bool reach(uint2 p, out float2 uv)
{
	float2 ndc = float2((p.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (p.y + 0.5) / size.y * 2.0);
	uv = (float2(p) + 0.5) / size.xy;
	if (flags.z > 0.5)
	{
		// The clip position of this pixel's direction: a point far along the ray, so x, y are the pixel's and
		// z, w are the projection's far terms (flags.w = clip[10] / clip[11], w 1). Mapping the direction through
		// M turns the camera by the whole rotation whatever the depth of what it hits.
		float4 cr = mul(float4(ndc, flags.w, 1.0), M);
		if (cr.w <= 1e-7)
			return false;
		uv = float2(cr.x / cr.w * 0.5 + 0.5, 0.5 - cr.y / cr.w * 0.5);
		return all(uv >= 0.0) && all(uv <= 1.0);
	}
	// Find the rendered pixel that shows the world point the target camera sees at this pixel: start at the same
	// screen position (the target depth there, read off the rendered depth as the target camera sees it), then
	// refine from the rendered depth at the place each guess lands.
	float d0 = depth[scaled(p, size, depth_size)];
	float4 c0 = mul(float4(ndc, d0, 1.0), inverseM);
	if (c0.w <= 1e-7)
		return false;
	float z = c0.z / c0.w;
	for (int i = 0; i < 3; i++)
	{
		float4 cr = mul(float4(ndc, z, 1.0), M);  // rendered clip of the world point on this ray
		if (cr.w <= 1e-7)
			return false;
		float2 suv = float2(cr.x / cr.w * 0.5 + 0.5, 0.5 - cr.y / cr.w * 0.5);
		uv = suv;
		if (any(suv < 0.0) || any(suv > 1.0))
			return false;
		float d = depth[scaled(uint2(suv * size.xy), size, depth_size)];
		// Depth of that surface in the target camera: the next guess for z.
		float4 ct = mul(float4(suv * float2(2.0, -2.0) + float2(-1.0, 1.0), d, 1.0), inverseM);
		if (ct.w <= 1e-7)
			return false;
		float zt = ct.z / ct.w;
		// The last guess must land on the surface the depth there belongs to: where the two depths still differ
		// the rendered picture shows another surface at that texel than the one this ray meets (a hole).
		if (i == 2 && abs(zt - z) > 0.02 * max(abs(zt), abs(z)) + 0.01)
			return false;
		z = zt;
	}
	return true;
}

// ---- Motion-aware reprojection (RG-MC) for extra-layer pictures ----
// Raw vector at pixel p -> pixel displacement in the picture (current to previous: adding the vector to a pixel's
// place gives where that pixel was in the previous frame, the DLSS convention), jitter removed.
bool decode_vector(uint2 p, out float2 vec)
{
	vec = 0.0;
	if (mv_extent.z < 0.5 || mv_extent.x < 1.0 || mv_extent.y < 1.0)
		return false;
	float2 raw = motion[scaled(p, size, float4(mv_extent.xy, 0.0, 0.0))].rg;
	if (!all(isfinite(raw)))
		return false;
	if (mv_pars.x != 0.0 && isfinite(mv_pars.x) && (raw.x == mv_pars.x || raw.y == mv_pars.x))
		return false;
	if (mv_extent.z < 1.5)
		vec = raw;                                                            // pixel-space buffer: pixels = raw
	else
		vec = float2(raw.x * mv_extent.x * 0.5, -raw.y * mv_extent.y * 0.5);  // normalised: y flipped to screen down
	if (mv_pars.y > 0.5)
		vec -= mv_jitter.xy;                                                  // jitter this - previous
	return all(isfinite(vec));
}

// Per-pixel camera-rotation field: where the ray through pixel centre pf in this frame's view was on screen in the
// previous frame's view (pixel-centre coordinates). False when it faces behind the previous camera.
bool camera_q(float2 pf, out float2 qcam)
{
	qcam = pf;
	if (abs(mv_proj.x) < 1e-9 || abs(mv_proj.y) < 1e-9)
		return false;
	float2 ndc = float2(pf.x / size.x * 2.0 - 1.0, 1.0 - pf.y / size.y * 2.0);
	float3 ray = float3(ndc.x / mv_proj.x, ndc.y / mv_proj.y, 1.0);
	float3 v = mul(float4(ray, 0.0), mv_rotation).xyz;
	if (v.z <= 1e-6)
		return false;
	float2 n2 = float2(v.x * mv_proj.x / v.z, v.y * mv_proj.y / v.z);
	qcam = float2((n2.x * 0.5 + 0.5) * size.x, (0.5 - n2.y * 0.5) * size.y);
	return all(isfinite(qcam));
}

// Residual at pixel p: decoded displacement minus the camera's own flow (only when camera_motion_included is set).
// r is the object-own displacement per game frame, in picture pixels, current to previous like the vectors it comes
// from: the object moves by -r per game frame, so the extra picture, alpha game frames on, looks for the object's
// content at its old place q = p + alpha * r (the opposite side from r).
bool residual_at(uint2 p, out float2 r)
{
	r = 0.0;
	float2 d;
	if (!decode_vector(p, d))
		return false;
	if (mv_pars.z > 0.5)
	{
		float2 pf = float2(p) + 0.5, qc;
		if (!camera_q(pf, qc))
			return false;
		r = d - (qc - pf);
	}
	else
		r = d;
	return all(isfinite(r));
}

// Does residual a agree with the tile residual b? Within the tolerance (length) and within the direction angle.
bool agrees(float2 a, float2 b, float tol)
{
	float2 d = a - b;
	if (dot(d, d) > tol * tol)
		return false;
	float la = length(a), lb = length(b);
	if (la > 1e-6 && lb > 1e-6 && dot(a, b) < mv_gate2.y * la * lb)
		return false;
	return true;
}

// Clamp an applied shift (alpha * residual) to the cap in target pixels: 32 px at 1920 wide, scaled by width.
float2 capped(float2 shift)
{
	float cap = mv_gate.x * size.x / 1920.0;
	float l = length(shift);
	return l > cap && l > 0.0 ? shift * (cap / l) : shift;
}

// ---- Tile-statistics pass: one 8x8 group per 16x16 tile ----
// sh_rx/sh_ry are sorted for the component-wise median; sh_ox/sh_oy keep the original pairs for the agreement count.
groupshared float sh_rx[64];
groupshared float sh_ry[64];
groupshared float sh_ox[64];
groupshared float sh_oy[64];
groupshared uint sh_valid;

[numthreads(8, 8, 1)]
void tile_main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
	uint t = tid.y * 8 + tid.x;
	uint tile_px = max(uint(mv_gate2.z), 1u);
	uint2 p = gid.xy * tile_px + uint2(tid.x * 2, tid.y * 2);  // 64 samples on a 2-px stride
	float2 r = 0.0;
	uint valid = 0;
	if (p.x < uint(size.x) && p.y < uint(size.y) && residual_at(p, r))
		valid = 1;
	sh_rx[t] = valid != 0 ? r.x : 3.4e38;
	sh_ry[t] = valid != 0 ? r.y : 3.4e38;
	sh_ox[t] = sh_rx[t];
	sh_oy[t] = sh_ry[t];
	if (t == 0)
		sh_valid = 0;
	GroupMemoryBarrierWithGroupSync();
	if (valid != 0)
		InterlockedAdd(sh_valid, 1u);
	// Bitonic sort of the 64 x and 64 y components (invalid entries at +inf sort to the end).
	for (uint k = 2; k <= 64; k <<= 1)
	{
		for (uint j = k >> 1; j > 0; j >>= 1)
		{
			uint ixj = t ^ j;
			if (ixj > t)
			{
				if ((t & k) == 0)
				{
					if (sh_rx[t] > sh_rx[ixj]) { float tmp = sh_rx[t]; sh_rx[t] = sh_rx[ixj]; sh_rx[ixj] = tmp; }
					if (sh_ry[t] > sh_ry[ixj]) { float tmp = sh_ry[t]; sh_ry[t] = sh_ry[ixj]; sh_ry[ixj] = tmp; }
				}
				else
				{
					if (sh_rx[t] < sh_rx[ixj]) { float tmp = sh_rx[t]; sh_rx[t] = sh_rx[ixj]; sh_rx[ixj] = tmp; }
					if (sh_ry[t] < sh_ry[ixj]) { float tmp = sh_ry[t]; sh_ry[t] = sh_ry[ixj]; sh_ry[ixj] = tmp; }
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}
	}
	if (t == 0)
	{
		uint n = min(sh_valid, 64u);
		float4 outv = 0.0;
		if (n > 0)
		{
			float2 rt;
			if ((n & 1u) != 0)
				rt = float2(sh_rx[n >> 1], sh_ry[n >> 1]);
			else
				rt = 0.5 * float2(sh_rx[(n >> 1) - 1] + sh_rx[n >> 1], sh_ry[(n >> 1) - 1] + sh_ry[n >> 1]);
			float tol = max(mv_gate.z, mv_gate.w * length(rt));
			uint agree = 0;
			for (uint i = 0; i < 64; i++)
			{
				if (sh_ox[i] > 1e30)  // invalid sample
					continue;
				if (agrees(float2(sh_ox[i], sh_oy[i]), rt, tol))
					agree++;
			}
			uint need_valid = uint(ceil(mv_gate2.x * 64.0 - 0.001));
			bool active = n >= need_valid && float(agree) + 0.001 >= mv_gate2.x * float(n) && length(rt) >= mv_gate.y;
			outv = float4(rt, active ? 1.0 : 0.0, float(agree) / float(n));
		}
		tile_output[gid.xy] = outv;
	}
}

// Tile prior for pixel p: its own active tile, or the nearest active tile within one tile (the halo: cardinal
// neighbour before diagonal, fixed scan order on ties). False when neither exists.
bool tile_prior(uint2 p, out float2 rt)
{
	rt = 0.0;
	uint tile_px = max(uint(mv_gate2.z), 1u);
	uint2 t = p / tile_px;
	uint2 count = (uint2(size.xy) + tile_px - 1) / tile_px;
	float4 self = tiles[t];
	if (self.z > 0.5)
	{
		rt = self.xy;
		return true;
	}
	int2 at = int2(t);
	int2 delta[8] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1), int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1)};
	for (int k = 0; k < 8; k++)
	{
		int2 q = at + delta[k];
		if (q.x < 0 || q.y < 0 || q.x >= int(count.x) || q.y >= int(count.y))
			continue;
		float4 info = tiles[uint2(q)];
		if (info.z > 0.5)
		{
			rt = info.xy;
			return true;
		}
	}
	return false;
}

// The residual at a source position q (pixel-centre coordinates) by nearest texel, for the acceptance test.
bool residual_at_q(float2 q, out float2 r)
{
	r = 0.0;
	if (any(q < 0.0) || any(q >= size.xy))
		return false;
	return residual_at(uint2(q), r);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint2 own = id.xy;
	if (own.x >= uint(size.x) || own.y >= uint(size.y))
		return;

	bool hud = flags.x > 0.5;
	bool leave = mask_size.x > 0.5 && mask[scaled(own, size, mask_size)] > 0.0;

	float2 from_uv = (float2(own) + 0.5) / size.xy;
	bool hole = false;
	if (!leave)
		hole = !reach(own, from_uv);

	// Motion-aware branch: only when decode and alpha are on, and never for masked pixels. It replaces the source
	// position with the accepted RG-MC candidate; if no candidate is accepted today's path below runs unchanged.
	bool motion_on = mv_extent.z > 0.5 && mv_extent.w > 0.0 && mv_extent.x >= 1.0 && mv_extent.y >= 1.0;
	bool mc_hit = false;
	float2 mc_uv = from_uv;
	if (!leave && motion_on)
	{
		float2 rt;
		if (tile_prior(own, rt))
		{
			float2 pf = float2(own) + 0.5;
			float2 rp = 0.0;
			bool rp_valid = residual_at(own, rp);
			float tol = max(mv_gate.z, mv_gate.w * length(rt));
			bool output_ok = rp_valid && agrees(rp, rt, tol);
			float2 q = pf + capped(mv_extent.w * rt);  // candidate q_c (r is current to previous: q lies past p)
			float2 rs;
			bool accepted = (residual_at_q(q, rs) && agrees(rs, rt, tol)) || output_ok;
			if (!accepted)
			{
				// Two damped fixed-point steps from the camera-mapped source.
				q = from_uv * size.xy;
				for (int s = 0; s < 2; s++)
				{
					float2 rq;
					if (!residual_at_q(q, rq))
						break;
					q = lerp(q, pf + capped(mv_extent.w * rq), 0.7);
					if (residual_at_q(q, rs) && agrees(rs, rt, tol))
					{
						accepted = true;
						break;
					}
				}
			}
			if (accepted)
			{
				mc_uv = q / size.xy;
				mc_hit = true;
			}
		}
	}

	// Dither the fallback near holes: two more pixels a fixed short way off (a fraction of the picture's width) in
	// random directions are asked whether they are holes; if either is, this pixel falls back to its own place too,
	// so the seam between warped and unwarped pixels is scattered rather than a hard line. (The seed, mask_size.w,
	// changes from frame to frame, so the scatter moves and does not read as a fixed pattern.)
	bool near = false;
	if (!leave && !mc_hit && !hole)
	{
		const float radius = max(1.0, size.x * 32.0 / 2160.0);
		uint h = own.x * 73856093u ^ own.y * 19349663u ^ uint(mask_size.w) * 83492791u;
		h ^= h >> 13;
		h *= 0x5bd1e995u;
		h ^= h >> 15;
		float2 r = float2(float(h & 0xFFFFu), float(h >> 16)) / 65536.0;
		int2 last = int2(size.xy) - 2;
		for (int k = 0; k < 2; k++)
		{
			float ang = 6.2831853 * frac(r.x + 0.5 * k + 0.13);
			float len = radius * (0.55 + 0.45 * frac(r.y * 1.7 + 0.37 * k));
			float2 q = float2(own) + float2(cos(ang), sin(ang)) * len;
			uint2 probe = uint2(clamp(int2(q + 0.5), int2(0, 0), last));
			float2 ignored;
			if (!reach(probe, ignored))
			{
				near = true;
				break;
			}
		}
	}

	// Sample the rendered picture (bicubic). A hole, or a pixel dithered next to one, keeps the picture's own pixel
	// at its own place: what the old picture does not hold is left as the game drew it, never stretched from the
	// edge of the old picture. An accepted RG-MC candidate is sampled instead (no hole test: the candidate was
	// accepted only where its source's or the pixel's own residual agrees with the tile).
	float2 at = clamp(mc_hit ? mc_uv : from_uv, 0.5 / size.xy, 1.0 - 0.5 / size.xy);
	float4 here = colour[own];
	float4 warped = here;
	if (mc_hit || (!leave && !hole && !near))
	{
		warped = bicubic(at);
		// The HUD-holding path (mask_size.z): the picture to warp is the game's own frame, which still holds HUD
		// pixels where the mark is set. Never sample them: a pixel whose source is marked keeps the game's own pixel
		// at its own place (one frame old, the hole NVIDIA's runtime leaves); any other is the bicubic over unmarked
		// texels only.
		if (hud && mask_size.z > 0.5)
		{
			int2 src = clamp(int2(at * size.xy), int2(0, 0), int2(size.xy) - 1);
			warped = ui[src].a > 0.5 ? here : bicubic_unmarked(at, own);
		}
	}

	float4 o = warped;
	if (hud)
	{
		float4 with_hud = backbuffer[own];
		float a = ui[own].a;
		o = float4(with_hud.rgb + (warped.rgb - here.rgb) * (1.0 - a), with_hud.a);
	}
	output[own] = o;
}
)HLSL";