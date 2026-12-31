#pragma once
// The BGRA back-buffer bridge: the compute pass that reads a BGRA back buffer into the add-on's pictures and the
// graphics pass that writes them back, with their root signatures, pipelines, descriptor heaps and RTV heap.
//
// This module owns the shader sources, the device objects, the build state, the once-only build (back_objects)
// and the release (back_forget). Other code reads the objects through back_get and the build state through
// back_build_state; the helpers that use the bridge (back_to_colour and put_on_back) are declared here. The module
// reaches the add-on through BackBridgeHost: the card's device the bridge is made on. framewarp.cpp binds it in
// AddonInit (and the offline camera test binds it in install_test_host).

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

// The pointer is to framewarp.cpp's own global; the binding lasts for the run.
struct BackBridgeHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
};
void back_bind(const BackBridgeHost &binding);

// The bridge's root signatures, pipelines, view heaps and render-target heap. The pointers are borrowed from
// the module: the caller must not release them or keep them as its own, and they are null again after
// back_forget (and before the build has made them).
struct BackBridgeObjects
{
	ID3D12RootSignature *read_signature = nullptr;
	ID3D12RootSignature *write_signature = nullptr;
	ID3D12PipelineState *read_pipeline = nullptr;
	ID3D12PipelineState *write_pipeline = nullptr;
	ID3D12DescriptorHeap *views[4] = {};
	ID3D12DescriptorHeap *targets = nullptr;
};
BackBridgeObjects back_get();

// How far the once-only build has got: not tried yet, tried and failed (back_objects will not try again; it
// may still hold what was made before the failure), or ready.
enum class BackBridgeState
{
	Untried,
	NotReady,
	Ready
};
BackBridgeState back_build_state();

// Makes the bridge once. On a failure what was already made is kept and the state is NotReady.
bool back_objects();
// Lets every bridge object go and clears the build state (release stage (e); the caller makes sure no bridge
// pass is still in use).
void back_forget();

// On `list`, using the bridge's compute pass and `views` (the bridge's own view heap or the plain layer's):
// `back` (in `back_state`) copied into `colour` (in REST), texel for texel, by the compute pass. The view on
// the buffer names the buffer's own channel order as plain UNORM, so its stored values come across as they
// are. Leaves `colour` in REST and `back` back in `back_state`.
void back_to_colour(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *colour, ID3D12Resource *back,
	uint64_t width, uint32_t height, D3D12_RESOURCE_STATES back_state);

// On `list`: the picture to show (in COPY_SOURCE) into the back buffer, which is in COPY_DEST for a back buffer
// of the picture's own format (copied into) and in RENDER_TARGET for a BGRA one (drawn into). Either way the
// picture is left in COPY_SOURCE.
void put_on_back(ID3D12GraphicsCommandList *list, uint32_t slot, ID3D12Resource *picture, ID3D12Resource *back, uint64_t width, uint32_t height, bool bgra);
