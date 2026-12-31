#pragma once
// The plain layer: a frame of the game's that is not warped (the mouse still, a menu) is taken as it is, copied
// into the add-on's picture and handed to the add-on's own layer to show. When the back buffer is BGRA the copy
// goes through the back bridge's compute pass; otherwise it is a plain copy. (The thread that presents.)
//
// This module owns the list (and the thread-local flag by which the list ReShade makes is caught), its four
// slots (allocators, view heaps and sent marks), the fence they are waited on, the counters, the wait message's
// once flag and the build state. Other code reads the objects through plain_get and the build state through
// plain_build_state; the present path calls take_plain, forget_picture waits on the fence through plain_get and
// on_init_command_list tells the module of each list made. The module reaches the add-on through PlainHost: the
// card's device, the output picture (its format), the picture copied into, the wait event, the picture's size
// and format record, the texture maker, the picture turn and the hand-over to the layer's queue; framewarp.cpp
// binds it in AddonInit (and the offline camera test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct PlainHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> *output = nullptr;    // what the picture is written in (its format)
	Microsoft::WRL::ComPtr<ID3D12Resource> *colour = nullptr;    // the picture copied into
	HANDLE *done = nullptr;                                      // the event a fence wait is set on
	const uint64_t (*picture_like)[3] = nullptr;                 // the picture's size and format record
	Microsoft::WRL::ComPtr<ID3D12Resource> (*make_texture)(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) = nullptr;
	void (*turn_pictures)() = nullptr;
	void (*hand_over)(ID3D12Resource *colour, ID3D12Fence *fence, uint64_t ready, uint32_t width, uint32_t height, DXGI_FORMAT format) = nullptr;
};
void plain_bind(const PlainHost &binding);

// The list, the fence and the four slots. The pointers are borrowed from the module: the caller must not release
// them or keep them as its own, and they are null again after plain_forget (and before the build has made them).
struct PlainObjects
{
	ID3D12GraphicsCommandList *list = nullptr;
	ID3D12CommandList *inside = nullptr;   // the list as the card's queue takes it: what ReShade's wrapper holds
	ID3D12Fence *fence = nullptr;
	ID3D12CommandAllocator *allocator[4] = {};
	ID3D12DescriptorHeap *views[4] = {};   // two each: an SRV then a UAV, for the bridge's compute pass
	uint64_t sent_of[4] = {};
	uint64_t sent = 0;
	uint64_t plains = 0;
};
PlainObjects plain_get();

// How far the build has got: not tried yet; tried and failed (the fence was made but the list was not, so it is
// not tried again); or ready.
enum class PlainBuildState
{
	Untried,
	NotReady,
	Ready
};
PlainBuildState plain_build_state();

// Makes the fence, the four view heaps, the four allocators and the list once, in that order. False when it
// failed (what was made before the failure is kept); true when the list is there.
bool plain_objects();
// Lets the list, the slots, the fence and the counters go (release stage (h); the caller makes sure no plain list
// is still in use and the layer's own thread has left).
void plain_forget();

// ReShade tells of each list made through its device: the one made while the build has its flag up is the
// module's, and is kept as the list the card's queue takes (the wrapper ReShade holds).
void plain_made_command_list(ID3D12CommandList *native);

// On the card's queue `native_queue`: copy `back` (the game's current back buffer, which must have the size and
// format of the picture) into the picture (through the back bridge for a BGRA buffer), hand the list over and
// signal the fence. Reads the picture, the picture record and the wait event through the host.
void take_plain(ID3D12CommandQueue *native_queue, ID3D12Resource *back);
