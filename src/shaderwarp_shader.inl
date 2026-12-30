// Embedded HLSL for shaderwarp.cpp (cs_5_0, compiled at start-up with D3DCompile like the add-on's other passes).
// Registers: t0 colour (picture to warp), t1 depth (device depth, red channel raw), t2 backbuffer (picture with HUD),
// t3 uiColorAlpha (HUD colour + alpha; in the HUD-holding path, the mask in alpha and the picture to warp is the
// game's own frame, HUD pixels still in it - marked texels are never sampled), t4 noWarpMask (red > 0: leave the
// pixel where it is), u0 output.
// Conventions as in latewarp.h: row-major matrices, row-vector maths (clip = worldPos * WorldToView * ViewToClip).
static const char WARP_SOURCE[] = R"HLSL(
Texture2D<float4> colour : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float4> backbuffer : register(t2);
Texture2D<float4> ui : register(t3);
Texture2D<float> mask : register(t4);
RWTexture2D<float4> output : register(u0);
SamplerState linear_clamp : register(s0);

cbuffer how : register(b0)
{
	float4 size;        // xy picture/output size
	float4 depth_size;  // xy depth texture size
	float4 mask_size;   // xy mask texture size (0: no mask), z: the picture to warp holds HUD pixels where the mask is set, w: dither seed
	float4 flags;       // x hud (backbuffer + ui given), y depth inverted, z pure turn (no depth), w clip z / w of a ray's direction
};
// M maps target clip to rendered clip; inverseM is its inverse (rendered clip to target clip of the same point).
// Same 128 bytes as Latewarp.MatrixBuffer: the add-on writes it again when the card gets to the warp (the gate), so
// the shader reads both matrices here and from no present-time copy.
cbuffer cameras : register(b2) { row_major float4x4 M; row_major float4x4 inverseM; };

uint2 scaled(uint2 p, float4 target, float4 from)
{
	return min(uint2((p + 0.5) * from.xy / target.xy), uint2(max(from.xy - 1.0, 0.0)));
}

// Catmull-Rom bicubic from the 16 source texels around `uv`; texels outside the picture repeat its edge, as the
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

// Where in the rendered picture the world point the target camera sees at pixel `p` was drawn. False when the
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

	// Dither the fallback near holes: two more pixels a fixed short way off (a fraction of the picture's width) in
	// random directions are asked whether they are holes; if either is, this pixel falls back to its own place too,
	// so the seam between warped and unwarped pixels is scattered rather than a hard line. (The seed, mask_size.w,
	// changes from frame to frame, so the scatter moves and does not read as a fixed pattern.)
	bool near = false;
	if (!leave && !hole)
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
	// edge of the old picture.
	float2 at = clamp(from_uv, 0.5 / size.xy, 1.0 - 0.5 / size.xy);
	float4 here = colour[own];
	float4 warped = here;
	if (!leave && !hole && !near)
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
