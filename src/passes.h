#pragma once
// The add-on's twelve shared compute passes: the HUD's cover, the gun's mask, and the passes that take the
// picture apart, stretch it, gate it and put the HUD back.
//
// This module owns the shader sources, the root signatures and pipelines (the g_*_signature and g_*_pipeline
// variables), the once-only build (pass_objects) and the release (pass_forget). It reaches the add-on through
// PassHost: the card's device the passes are made on, and the add-on's own callback that makes the slot heaps.
// framewarp.cpp binds it in AddonInit (and the offline camera test binds it in install_test_host). The passes'
// dispatch and the order they run in stay in framewarp.cpp.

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

// The twelve shared passes, in the order pass_objects makes them. (Read and reset by the tests as well.)
extern Microsoft::WRL::ComPtr<ID3D12RootSignature> g_cover_signature, g_mask_signature, g_apart_signature, g_unhud_signature, g_swap_signature, g_last_signature;
extern Microsoft::WRL::ComPtr<ID3D12PipelineState> g_cover_pipeline, g_mask_pipeline, g_apart_pipeline, g_unhud_pipeline, g_swap_pipeline, g_last_pipeline;
extern Microsoft::WRL::ComPtr<ID3D12RootSignature> g_stretch_signature;
extern Microsoft::WRL::ComPtr<ID3D12PipelineState> g_stretch_pipeline;
extern Microsoft::WRL::ComPtr<ID3D12RootSignature> g_gate_signature, g_gate_cover_signature, g_full_scene_signature, g_layer_full_scene_signature;
extern Microsoft::WRL::ComPtr<ID3D12PipelineState> g_gate_pipeline, g_gate_cover_pipeline, g_full_scene_pipeline, g_layer_full_scene_pipeline;
extern Microsoft::WRL::ComPtr<ID3D12RootSignature> g_pq_scene_signature;
extern Microsoft::WRL::ComPtr<ID3D12PipelineState> g_pq_scene_pipeline;
extern bool g_passes_tried, g_passes;

// A compute pass that reads `reads` textures and writes one (and takes two numbers, if `numbers`). Also used by
// the add-on's other compute passes (the black view's codes and the HUD debug pass), which stay in framewarp.cpp.
bool pass_compile(const char *source, size_t size, const char *name, uint32_t reads, bool numbers,
	Microsoft::WRL::ComPtr<ID3D12RootSignature> &signature, Microsoft::WRL::ComPtr<ID3D12PipelineState> &pipeline);
// Makes the twelve passes once, then the slot heaps. A failure leaves what was already made and the tried flag up.
bool pass_objects();
// Lets every pass go and clears both flags (release stage (d); the caller makes sure no pass is still in use).
void pass_forget();
