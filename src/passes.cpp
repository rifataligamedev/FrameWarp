#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "passes.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see passes.h).
static PassHost pass_host;

void pass_bind(const PassHost &binding)
{
	pass_host = binding;
}

// One line of the add-on's log, the same formatter the add-on uses.
static void say(const char *format, ...)
{
	char text[1400];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	host::log_info(text);
}

// The HUD's cover, worked out. (This step is the add-on's, not NVIDIA's.)
// NVIDIA's runtime leaves the HUD where it is given three pictures: the frame
// with the HUD, the frame without it, and how much the HUD covers each pixel.
// This game hands over the second only. The third is worked out from the
// other two, per pixel: where the two differ the HUD covers the pixel (1),
// where they are the same it does not (0). Not the least alpha that would
// turn one into the other: that left translucent and anti-aliased HUD
// pixels only partly covered, and the warp dragged them with the picture.
static const char COVER_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"RWTexture2D<float4> cover : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 b = saturate(shown[id.xy].rgb), h = saturate(scene[id.xy].rgb);\n"
	"	float3 apart = abs(b - h);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	float a = smoothstep(1.5 / 255.0, 4.0 / 255.0, gap);\n"
	"	cover[id.xy] = float4(0.0, 0.0, 0.0, a);\n"
	"}\n";
// What the camera holds: the gun and the arms. (Filling the mask is the
// add-on's; the mask is NVIDIA's: Latewarp.NoWarpMask, a pixel marked in it
// is left where it is.) The game hands over no such mask. What the camera
// holds is drawn nearer than the rest of the world, so the mask is filled
// from the frame's depth: everything nearer than a distance that is set per
// game, in metres, in framewarp-gun.txt next to the add-on (default 0.75, 0 disables).
static const char MASK_SOURCE[] =
	"Texture2D<float> depth : register(t0);\n"
	"RWTexture2D<float> mask : register(u0);\n"
	"cbuffer how : register(b0) { float nearest; float inverted; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float d = depth[id.xy];\n"
	"	bool held = inverted > 0.5 ? d > nearest : d < nearest;\n"
	"	mask[id.xy] = held ? 1.0 : 0.0;\n"
	"}\n";
// The HUD on a picture frame generation made. (These two steps are the add-on's, not NVIDIA's.) Such a picture has
// the HUD in it and the game hands over none without. What the HUD added to the game's last frame (that frame with
// the HUD less that frame without it) is kept, and taken off the made picture: that is its picture without the HUD,
// as near as it can be had. NVIDIA's runtime is then given the same three pictures as for a frame of the game's.
static const char APART_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"RWTexture2D<float4> apart : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 d = shown[id.xy].rgb - scene[id.xy].rgb;\n"
	"	float gap = max(abs(d.r), max(abs(d.g), abs(d.b)));\n"
	"	apart[id.xy] = float4(d * smoothstep(1.5 / 255.0, 4.0 / 255.0, gap), 1.0);\n"
	"}\n";
static const char UNHUD_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> apart : register(t1);\n"
	"RWTexture2D<float4> scene : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	scene[id.xy] = float4(max(made[id.xy].rgb - apart[id.xy].rgb, 0.0), 1.0);\n"
	"}\n";
// The game's picture without the HUD (or its HUD layer) stretched into the layer's copy, the back buffer's size. For a
// game that hands the picture over at another size than the buffer it is shown in (drawn at another scale): NVIDIA's
// runtime and the cover read the picture as the frame's size. Bilinear, by texel centres, edges held at the last texel.
static const char STRETCH_SOURCE[] =
	"Texture2D<float4> from : register(t0);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"cbuffer how : register(b0) { float from_w; float from_h; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	into.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	float2 at = (float2(id.xy) + 0.5) * float2(from_w / float(w), from_h / float(h)) - 0.5;\n"
	"	float2 lo = floor(at);\n"
	"	float2 f = at - lo;\n"
	"	int2 last = int2(from_w, from_h) - 1;\n"
	"	int2 a = clamp(int2(lo), int2(0, 0), last);\n"
	"	int2 b = clamp(int2(lo) + 1, int2(0, 0), last);\n"
	"	float4 c00 = from[uint2(a.x, a.y)];\n"
	"	float4 c10 = from[uint2(b.x, a.y)];\n"
	"	float4 c01 = from[uint2(a.x, b.y)];\n"
	"	float4 c11 = from[uint2(b.x, b.y)];\n"
	"	into[id.xy] = lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);\n"
	"}\n";
// The HUD's cover when the frame without the HUD is a picture of another size than the frame (the game drew the
// scene at another scale, see STRETCH_SOURCE). Compared texel for texel at the frame's size, the stretched picture
// differs from the frame at every scene edge (the game's upscale is not the add-on's bilinear one), and that
// difference is not the HUD. So the two are first compared at the small picture's size, a cell of the frame at a
// time: the frame's cell averaged, against the small picture's texel. An upscaled scene still differs from the small
// picture at its own edges, by a share of their contrast; only a difference beyond that share, or beyond a floor,
// counts (as "gate", 0..1, in alpha, at the small picture's size).
static const char GATE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> held : register(t1);\n"
	"RWTexture2D<float4> gate : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint hw, hh;\n"
	"	held.GetDimensions(hw, hh);\n"
	"	if (id.x >= hw || id.y >= hh)\n"
	"		return;\n"
	"	uint w, h;\n"
	"	shown.GetDimensions(w, h);\n"
	"	uint x0 = min(id.x * w / hw, w - 1);\n"
	"	uint x1 = max(x0 + 1, min((id.x + 1) * w / hw, w));\n"
	"	uint y0 = min(id.y * h / hh, h - 1);\n"
	"	uint y1 = max(y0 + 1, min((id.y + 1) * h / hh, h));\n"
	"	float3 sum = 0.0;\n"
	"	for (uint y = y0; y < y1; y++)\n"
	"		for (uint x = x0; x < x1; x++)\n"
	"			sum += shown.Load(int3(x, y, 0)).rgb;\n"
	"	float3 avg = sum / float((x1 - x0) * (y1 - y0));\n"
	"	float3 here = held.Load(int3(id.xy, 0)).rgb;\n"
	"	float3 apart = abs(avg - here);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	float3 least = here, most = here;\n"
	"	int2 last = int2(hw, hh) - 1;\n"
	"	for (int dy = -1; dy <= 1; dy++)\n"
	"		for (int dx = -1; dx <= 1; dx++)\n"
	"		{\n"
	"			float3 v = held.Load(int3(clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), last), 0)).rgb;\n"
	"			least = min(least, v);\n"
	"			most = max(most, v);\n"
	"		}\n"
	"	float3 spans = most - least;\n"
	"	float range = max(spans.r, max(spans.g, spans.b));\n"
	"	float excess = gap - max(8.0 / 255.0, 0.4 * range);\n"
	"	gate[id.xy] = float4(0.0, 0.0, 0.0, saturate(excess / (8.0 / 255.0)));\n"
	"}\n";
// The cover for that case, at the frame's size: the gate's cell (the one the frame's pixel was averaged in) times
// the frame's own difference from the stretched picture (sharp, so the HUD's edges stay sharp). The cell's value is
// taken as it is, not pulled up smoothly between cells: pulled up bilinearly it never reached one at a cell's edge
// (three quarters at best), and the HUD's edge pixels (and all of a HUD line one or two pixels thin, which only has
// edge pixels) kept a quarter of the warp and trailed a ghost. A cell of the frame's that holds any HUD pixel is
// covered whole wherever the frame differs from the stretched picture there.
static const char GATE_COVER_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> gate : register(t2);\n"
	"RWTexture2D<float4> cover : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	cover.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	uint gw, gh;\n"
	"	gate.GetDimensions(gw, gh);\n"
	"	// (The gate's cell this pixel of the frame was averaged in, as GATE_SOURCE took it: x0 = cell * w / gw.)\n"
	"	int2 cell = int2(min(id.x * gw / w, gw - 1), min(id.y * gh / h, gh - 1));\n"
	"	float g = gate.Load(int3(cell, 0)).a;\n"
	"	float3 apart = abs(shown.Load(int3(id.xy, 0)).rgb - scene.Load(int3(id.xy, 0)).rgb);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	cover[id.xy] = float4(0.0, 0.0, 0.0, saturate(smoothstep(1.5 / 255.0, 4.0 / 255.0, gap) * g));\n"
	"}\n";
// What the warp is given as its picture to warp, in that case: the game's own frame everywhere the cover is 0 (so
// outside the HUD the picture to warp and the picture shown are the same, and the warp moves the game's own sharp
// pixels as in the frame's own size), and the game's picture without the HUD under the HUD.
static const char FULL_SCENE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> cover : register(t2);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 s = shown.Load(int3(id.xy, 0));\n"
	"	float a = cover.Load(int3(id.xy, 0)).a;\n"
	"	into[id.xy] = float4(lerp(s.rgb, scene.Load(int3(id.xy, 0)).rgb, a), s.a);\n"
	"}\n";
// The same picture to warp when the game's own HUD layer is there as well (work_out_stretched's `layer`): the
// frame's own pixels wherever neither the layer nor the gate marks the pixel; the stretched picture wherever the
// layer has any alpha at all (a partial alpha is a mix of HUD and scene: the warp takes the scene from here and
// blends the HUD back in with that alpha, so the scene under a translucent HUD moves as it should), and wherever
// the gate says the layer missed a HUD pixel (the game's world-space objective marker, the soft edges of its HUD).
// The layer's own alpha stays the warp's cover (WarpInputs::uiColorAlpha).
static const char LAYER_FULL_SCENE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> gate : register(t2);\n"
	"Texture2D<float4> layer : register(t3);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 s = shown.Load(int3(id.xy, 0));\n"
	"	float marked = layer.Load(int3(id.xy, 0)).a > 0.0 ? 1.0 : 0.0;\n"
	"	float over = max(gate.Load(int3(id.xy, 0)).a, marked);\n"
	"	into[id.xy] = float4(lerp(s.rgb, scene.Load(int3(id.xy, 0)).rgb, over), s.a);\n"
	"}\n";
// Where the game's own cover of the HUD is had (Cyberpunk 2077), nothing is taken off the made picture: what the HUD
// added to one frame is not what it adds to the next (the minimap turns with the player), and what was left of it in
// the picture "without the HUD" was dragged along by the warp, as a ghost of the map beside the map. Under the HUD
// the picture without it is the game's own frame's, which has no HUD in it at all; everywhere else it is the made
// picture itself. (For the game's own picture of a frame this is that frame without its HUD, exactly: so no picture
// has to be told from another for it.) Where the HUD covers next to nothing it still adds light (the glow around
// its parts, which has no cover at all): there, what the HUD added to the game's frame is taken off the made
// picture. That glow is soft, so it comes off cleanly; left in, it moved with the camera on every made picture and
// stood still on the game's own. This step too is the add-on's, not NVIDIA's.
static const char SWAP_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> layer : register(t2);\n"
	"RWTexture2D<float4> under : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 with = layer[id.xy];\n"
	"	float3 without = scene[id.xy].rgb;\n"
	"	float3 off = max(made[id.xy].rgb - (with.rgb - without), 0.0);\n"
	"	under[id.xy] = float4(lerp(off, without, saturate(with.a * 16.0)), 1.0);\n"
	"}\n";
// HDR10: DLSS-G presents a complete picture, without a separate interpolated
// HUD-free texture. Supply the game's clean PQ scene under the UI and keep
// interpolated scenery elsewhere. This is the input to the warp, not its
// output. Latewarp gets the full fractional alpha separately on every frame.
static const char PQ_SCENE_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> layer : register(t2);\n"
	"RWTexture2D<float4> under : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 rgb = layer[id.xy].a > 0.0 ? scene[id.xy].rgb : made[id.xy].rgb;\n"
	"	under[id.xy] = float4(rgb, 1.0);\n"
	"}\n";
// The HUD laid on a picture that has none in it (see "The HUD, laid on last").
static const char LAST_SOURCE[] =
	"Texture2D<float4> picture : register(t0);\n"
	"Texture2D<float4> layer : register(t1);\n"
	"Texture2D<float4> scene : register(t2);\n"
	"RWTexture2D<float4> shown : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 with = layer[id.xy];\n"
	"	shown[id.xy] = float4(saturate(with.rgb + (1.0 - with.a) * (picture[id.xy].rgb - scene[id.xy].rgb)), 1.0);\n"
	"}\n";

// One pass: its root signature and its pipeline state. Only this module touches them; other code reads the
// borrowed pointers through pass_get.
struct PassSlot
{
	ComPtr<ID3D12RootSignature> signature;
	ComPtr<ID3D12PipelineState> pipeline;
};
static constexpr int PASS_COUNT = static_cast<int>(PassId::Count);
static PassSlot g_passes[PASS_COUNT];
// How far the once-only build has got. NotReady covers a failure partway through, which may have left passes made.
static PassBuildState g_pass_build = PassBuildState::Untried;

// What pass_compile needs for each of the twelve passes, in the order of PassId (and of the build).
struct PassRecipe
{
	const char *name;
	const char *source;
	size_t size;
	uint32_t reads;
	bool numbers;
};
static const PassRecipe PASS_RECIPES[PASS_COUNT] = {
	{"cover", COVER_SOURCE, sizeof(COVER_SOURCE) - 1, 2, false},
	{"mask", MASK_SOURCE, sizeof(MASK_SOURCE) - 1, 1, true},
	{"apart", APART_SOURCE, sizeof(APART_SOURCE) - 1, 2, false},
	{"unhud", UNHUD_SOURCE, sizeof(UNHUD_SOURCE) - 1, 2, false},
	{"stretch", STRETCH_SOURCE, sizeof(STRETCH_SOURCE) - 1, 1, true},
	{"gate", GATE_SOURCE, sizeof(GATE_SOURCE) - 1, 2, false},
	{"gate cover", GATE_COVER_SOURCE, sizeof(GATE_COVER_SOURCE) - 1, 3, false},
	{"full scene", FULL_SCENE_SOURCE, sizeof(FULL_SCENE_SOURCE) - 1, 3, false},
	{"layer full scene", LAYER_FULL_SCENE_SOURCE, sizeof(LAYER_FULL_SCENE_SOURCE) - 1, 4, false},
	{"swap", SWAP_SOURCE, sizeof(SWAP_SOURCE) - 1, 3, false},
	{"PQ scene", PQ_SCENE_SOURCE, sizeof(PQ_SCENE_SOURCE) - 1, 3, false},
	{"last", LAST_SOURCE, sizeof(LAST_SOURCE) - 1, 3, false}};

#ifdef FRAMEWARP_TEST_HOOKS
// Test-only failure injection; see passes.h.
static const char *g_test_fail_pass = nullptr;
static PassTestFail g_test_fail_where = PassTestFail::BeforeCompile;

void pass_test_fail(const char *pass, PassTestFail where)
{
	g_test_fail_pass = pass;
	g_test_fail_where = where;
}

// True once, on the call for the named pass at the chosen point; the hook is then clear.
static bool pass_test_fires(const char *name, PassTestFail where)
{
	if (g_test_fail_pass == nullptr || g_test_fail_where != where || name == nullptr || strcmp(g_test_fail_pass, name) != 0)
		return false;
	g_test_fail_pass = nullptr;
	return true;
}
#endif

bool pass_compile(const char *source, size_t size, const char *name, uint32_t reads, bool numbers, ComPtr<ID3D12RootSignature> &signature,
	ComPtr<ID3D12PipelineState> &pipeline)
{
#ifdef FRAMEWARP_TEST_HOOKS
	if (pass_test_fires(name, PassTestFail::BeforeCompile))
		return false;
#endif
	ID3D12Device *device = pass_host.list_device->Get();
	ComPtr<ID3DBlob> code, errors, blob;
	if (FAILED(D3DCompile(source, size, name, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass '%s' did not compile: %s", name, errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	D3D12_DESCRIPTOR_RANGE ranges[2] = {};
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = reads;
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = reads;
	D3D12_ROOT_PARAMETER parameters[2] = {};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[0].DescriptorTable.NumDescriptorRanges = 2;
	parameters[0].DescriptorTable.pDescriptorRanges = ranges;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[1].Constants.ShaderRegister = 0;
	parameters[1].Constants.Num32BitValues = 2;
	D3D12_ROOT_SIGNATURE_DESC desc = {};
	desc.NumParameters = numbers ? 2 : 1;
	desc.pParameters = parameters;
	if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
		FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature))))
		return false;
#ifdef FRAMEWARP_TEST_HOOKS
	if (pass_test_fires(name, PassTestFail::AfterSignature))
		return false;
#endif
	D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
	state.pRootSignature = signature.Get();
	state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	return SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&pipeline)));
}

PassObjects pass_get(PassId pass)
{
	const int index = static_cast<int>(pass);
	if (index < 0 || index >= PASS_COUNT)
		return {};
	return PassObjects{g_passes[index].signature.Get(), g_passes[index].pipeline.Get()};
}

PassBuildState pass_build_state()
{
	return g_pass_build;
}

bool pass_objects()
{
	if (g_pass_build != PassBuildState::Untried)
		return g_pass_build == PassBuildState::Ready;
	g_pass_build = PassBuildState::NotReady;
	for (int i = 0; i < PASS_COUNT; i++)
	{
		const PassRecipe &recipe = PASS_RECIPES[i];
		PassSlot &pass = g_passes[i];
		if (!pass_compile(recipe.source, recipe.size, recipe.name, recipe.reads, recipe.numbers, pass.signature, pass.pipeline))
			return false;
	}
	if (pass_host.make_heaps == nullptr || !pass_host.make_heaps())
		return false;
	g_pass_build = PassBuildState::Ready;
	say("Frame Warp: the add-on's own passes (the HUD's cover, the gun's mask) are ready");
	return true;
}

void pass_forget()
{
	for (PassSlot &pass : g_passes)
	{
		pass.signature.Reset();
		pass.pipeline.Reset();
	}
	g_pass_build = PassBuildState::Untried;
}
