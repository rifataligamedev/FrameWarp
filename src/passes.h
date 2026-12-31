#pragma once
// The add-on's twelve shared compute passes: the HUD's cover, the gun's mask, and the passes that take the
// picture apart, stretch it, gate it and put the HUD back.
//
// This module owns the shader sources, the root signatures and pipelines, the build state, the once-only build
// (pass_objects) and the release (pass_forget). Other code reads the passes through pass_get and the build
// state through pass_build_state; the module reaches the add-on through PassHost: the card's device the passes
// are made on, and the add-on's own callback that makes the slot heaps. framewarp.cpp binds it in AddonInit (and
// the offline camera test binds it in install_test_host). The passes' dispatch and the order they run in stay in
// framewarp.cpp.

#include <d3d12.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstdint>

// The pointers are to framewarp.cpp's own globals; the binding lasts for the run.
struct PassHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	bool (*make_heaps)() = nullptr;
};
void pass_bind(const PassHost &binding);

// The twelve shared passes, in the order pass_objects makes them. (Count is not a pass: it is how many there
// are, for loops.)
enum class PassId : int
{
	Cover,
	Mask,
	Apart,
	Unhud,
	Stretch,
	Gate,
	GateCover,
	FullScene,
	LayerFullScene,
	Swap,
	PqScene,
	Last,
	Count
};

// A pass's root signature and pipeline state. The pointers are borrowed from the module: the caller must not
// release them or keep them as its own, and they are null again after pass_forget (and before the build has
// reached that pass).
struct PassObjects
{
	ID3D12RootSignature *signature = nullptr;
	ID3D12PipelineState *pipeline = nullptr;
};
PassObjects pass_get(PassId pass);

// How far the once-only build has got: not tried yet, tried and failed (pass_objects will not try again), or
// ready. NotReady may still hold the passes made before the failure; see pass_objects.
enum class PassBuildState
{
	Untried,
	NotReady,
	Ready
};
PassBuildState pass_build_state();

// A compute pass that reads `reads` textures and writes one (and takes two numbers, if `numbers`). Also used by
// the add-on's other compute passes (the black view's codes and the HUD debug pass), which stay in framewarp.cpp.
bool pass_compile(const char *source, size_t size, const char *name, uint32_t reads, bool numbers,
	Microsoft::WRL::ComPtr<ID3D12RootSignature> &signature, Microsoft::WRL::ComPtr<ID3D12PipelineState> &pipeline);
// Makes the twelve passes once, then the slot heaps. A failure leaves what was already made and the state NotReady.
bool pass_objects();
// Lets every pass go and clears the build state (release stage (d); the caller makes sure no pass is still in use).
void pass_forget();

#ifdef FRAMEWARP_TEST_HOOKS
// Test-only failure injection, compiled only into the offline camera test (never into the add-on): the next
// pass_compile call for the named pass fails at the chosen point, once, and the hook is then clear. A null name
// clears the hook. This lets the lifecycle test make the real pass_objects fail partway through without reaching
// into the module's state.
enum class PassTestFail
{
	BeforeCompile,  // fails before the pass is compiled or anything is made for it
	AfterSignature  // makes the pass's root signature, then fails before the pipeline is made
};
void pass_test_fail(const char *pass, PassTestFail where);
#endif
