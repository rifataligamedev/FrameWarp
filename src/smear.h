#pragma once
// The edge smear: one compute pass and the picture it writes. When a warp turns the picture, the strip that comes
// into view at the screen's edge was never drawn; the pass smears those made-up pixels along the way the picture
// moved, with what is drawn further in, leaving the HUD out of it. The strength is the menu's "Edge blur" and stays
// in framewarp.cpp.
//
// This module owns the shader source, its comment, the root signature, pipeline, picture, picture record, build
// state, the build (smear_objects), the release (smear_forget) and the dispatch (smear_edge). Other code reads
// the objects through smear_get and the build state through smear_build_state; the present path calls
// smear_edge and takes the written picture through smear_get. The module reaches the add-on through SmearHost:
// the card's device, the texture maker and the retired-picture callback. framewarp.cpp binds it in AddonInit (and
// the offline camera test binds it in install_test_host).

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct SmearHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> (*make_texture)(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) = nullptr;
	void (*retire)(Microsoft::WRL::ComPtr<ID3D12Resource> &old) = nullptr;
};
void smear_bind(const SmearHost &binding);

// The smear's root signature, pipeline and picture. The pointers are borrowed from the module: the caller must
// not release them or keep them as its own, and they are null again after smear_forget (and before the build has
// made them).
struct SmearObjects
{
	ID3D12RootSignature *signature = nullptr;
	ID3D12PipelineState *pipeline = nullptr;
	ID3D12Resource *picture = nullptr;
};
SmearObjects smear_get();

// How far the once-only pass build has got: not tried yet, tried and failed (smear_objects will not try the pass
// again; it may still make the picture), or ready.
enum class SmearBuildState
{
	Untried,
	NotReady,
	Ready
};
SmearBuildState smear_build_state();

// Makes the smear pass once, then the picture of the given size and format (remade when the size or format
// changes, retiring the old one through the host callback). Calls pass_objects() first.
bool smear_objects(DXGI_FORMAT format, uint64_t width, uint32_t height);
// Lets the pass and the picture go and clears the build state (release stage (f); the caller makes sure no smear
// is still in use).
void smear_forget();

// On `list`: the warped picture into the smear's picture, its made-up edge smeared. (Both rest before and
// after.) `views` and `cameras` are the add-on's slot heaps and camera buffer for this warp.
void smear_edge(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *cameras, ID3D12Resource *picture,
	ID3D12Resource *cover, uint32_t width, uint32_t height, bool depth_inverted, float strength);
