#pragma once
// Holding the HUD still without the game's help (games without Streamline). The module owns the shader source,
// root signature, pipeline, the frame-before picture and the mark's three textures, the build and picture remake
// (hold_objects), the per-frame mark (hold_hud_frame), the picture release (hold_hud_forget, called by
// forget_picture) and the full release (hold_forget, release stage (g)). Other code uses hold_hud_get (borrowed
// raw pointers) and hold_hud_build_state. The module reaches the add-on through HoldHost: the card's device, the
// texture maker and the retired-picture callback; framewarp.cpp binds it in AddonInit (the offline camera test
// binds it in install_test_host). What stays in framewarp.cpp: the on/off setting (g_hold_hud, HoldHudAuto), the
// parked switch (HOLD_HUD_TEST_PARKED) and the call-site conditions (see warp_at_present).
//
// No picture without the HUD is handed over in this path (and ULTRAKILL's own full-screen targets are a
// complete frame stored upside down and a blank one), so the HUD is found by what it does, not by what it
// is: while the view turns, scene pixels change (they are where the world moved to) and HUD pixels stay
// exactly the same on screen. Comparing the newest frame with the one before it at the same pixel marks
// what stayed: the whole body of the HUD (not only its leading edge), plus - harmlessly, as they are the
// places a turn does not visibly change - scene pixels that look the same in both frames (flat sky, an
// edge that runs along the motion, anything too smooth to move by a visible amount). Scene pixels with
// detail change at once, so they are not marked. The comparison is only made when the view has turned
// enough (HOLD_TURN_DEG) for the scene to have moved: a near-still frame would mark everything.
//
// The game's own frame is passed to the shader warp as both the picture to warp and the picture with the
// HUD, and the mark as the HUD's alpha (uiColorAlpha; alpha 1: this pixel is HUD, leave it as the game made
// it; alpha 0: background). WarpInputs::hudInColour tells the shader warp that the picture still holds the
// HUD's own pixels where the mark is set, so it never warps from them: output where the mark is set is the
// game's frame untouched, the bicubic resample leaves marked texels out and scales the rest to sum to one,
// and a background pixel whose source is marked keeps the game's own pixel at its own place (one frame old:
// the hole NVIDIA's runtime leaves). So no HUD colour is dragged out over the scene, and nothing behind the
// HUD is invented:
//   out = with_hud + (warped - with_hud) * (1 - alpha)
// where `warped` is the bicubic over unmarked texels only. The module's side is only the mark (hold_hud_frame);
// see WarpInputs::backbuffer / uiColorAlpha / hudInColour and the shader warp's bicubic_unmarked.
//
// Limits, on purpose stated: HUD parts that are see-through or anti-aliased over moving scene do not
// "stay", so they are not marked (one pixel around what stayed is added, which takes in the anti-aliased
// rim next to an opaque part); the mask is learned while turning (it starts after the first frame of a
// turn, is kept for a second at most while the view barely turns), and only the add-on's shader warp is
// given it (NVIDIA's own feature expects a HUD-free picture, which this path does not have). On by default
// (HoldHudAuto), but only after auto-calibration has settled: before that a wrong camera step could
// make the turn check pass when it should not.

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

// The pass's timing constants (the tests use them to check when a mark is kept and remade).
constexpr uint64_t HOLD_GAP_US = 150000;        // frames further apart than this are not compared
constexpr uint64_t HOLD_KEEP_US = 1000000;      // a mark is reused this long while the view barely turns
constexpr double HOLD_TURN_DEG = 0.20;          // below this the world has not moved enough to tell

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct HoldHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> (*make_texture)(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) = nullptr;
	void (*retire)(Microsoft::WRL::ComPtr<ID3D12Resource> &old) = nullptr;
};
void hold_bind(const HoldHost &binding);

// The hold's root signature, pipeline and pictures. The pointers are borrowed from the module: the caller must
// not release them or keep them as its own, and they are null again after hold_forget (and before the build has
// made them, and the pictures also after hold_hud_forget).
struct HoldHudObjects
{
	ID3D12RootSignature *signature = nullptr;
	ID3D12PipelineState *pipeline = nullptr;
	ID3D12Resource *previous = nullptr;   // the frame before, to compare the newest frame with
	ID3D12Resource *masks[3] = {};        // the mark, in three textures in turn
	int slot = 2;                         // the mask last marked (2 before any)
	uint64_t mask_us = 0;                 // when that mask was marked
};
HoldHudObjects hold_hud_get();

// How far the once-only pass build has got: not tried yet; tried and failed (hold_objects will not try the pass
// again); or ready (the pass is made; the pictures are made by hold_objects for a size and let go by
// hold_hud_forget without changing this state).
enum class HoldBuildState
{
	Untried,
	NotReady,
	Ready
};
HoldBuildState hold_hud_build_state();

// Makes the hold pass once (and the shared passes it relies on, through pass_objects), then the frame-before
// picture and the three masks of the given size and format (remade, with the old ones retired through the host
// callback, when the size or format changes).
bool hold_objects(uint32_t width, uint32_t height, DXGI_FORMAT written);
// Lets the pictures and the mark's trackers go; the pass stays (forget_picture calls this).
void hold_hud_forget();
// Lets the pictures, the pass and the build state go (release stage (g); the caller makes sure no hold work is
// still in use).
void hold_forget();

// On `list` (the warp's own), with the frame just copied into `colour`: mark the pixels that stayed since the
// frame before and return the mask for the shader warp, or false if there is none yet. `views` is the add-on's
// slot heap for this warp. `raw_turn` is how far the mouse turned the view since this frame's own camera (not
// the input delay's): it was the turn from the frame before to this one when the last present saved it, and
// decides whether the scene moved enough to tell HUD from background.
bool hold_hud_frame(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *colour, const double raw_turn[2],
	uint32_t width, uint32_t height, DXGI_FORMAT written, uint64_t now, ID3D12Resource **mask);
