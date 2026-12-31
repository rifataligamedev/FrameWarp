#pragma once
// The bare-HUD experiment (framewarp-hudlast): the game's own frames are shown without the HUD, and the HUD is laid
// on last, over the warped picture, with the three-into-one pass. The module owns the list (and the thread-local
// flag by which the list ReShade makes is caught), its eight slots (allocators, view heaps and sent marks), the
// fence, the wait event, the two pictures the pass works in (the frame without the HUD as it came, and the
// result), their size-and-format record, the once-only-failed flag, the wanted flag, the counters and the tag of
// the HUD's copies at the last frame shown bare. Other code reads the state through bare_get, bare_wanted and
// bare_shown_tag; on_init_command_list tells the module of each list made; ui_show_bare notes a frame shown bare;
// hud_last asks whether the HUD is wanted, makes the objects lazily (bare_objects), draws (bare_draw) and takes
// the counters for its log line. The module reaches the add-on through BareHost: the card's device, the texture
// maker, the retired-picture callback, own_objects and three_into_one; framewarp.cpp binds it in AddonInit (the
// offline camera test binds it in install_test_host). What stays in framewarp.cpp: the HUD-last decision, its
// settings (framewarp-hudlast.off, -test.on, -nolay.on) and its log lines.
//
// The module shares the shared passes' build (pass_objects) and the last pass (pass_get(PassId::Last)) directly.

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct BareHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> (*make_texture)(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) = nullptr;
	void (*retire)(Microsoft::WRL::ComPtr<ID3D12Resource> &old) = nullptr;
	bool (*own_objects)() = nullptr;
	void (*three_into_one)(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, uint32_t slot, ID3D12RootSignature *signature,
		ID3D12PipelineState *pipeline, ID3D12Resource *first, ID3D12Resource *second, ID3D12Resource *third, ID3D12Resource *into,
		uint32_t width, uint32_t height) = nullptr;
};
void bare_bind(const BareHost &binding);

// The list, the fence, the wait event, the two pictures and the eight slots. The pointers are borrowed from the
// module: the caller must not release them or keep them as its own, and they are null again after bare_forget (and
// before bare_objects has made them). The tag is under framewarp.cpp's g_lock; wanted is the atomics' value.
struct BareHudObjects
{
	ID3D12GraphicsCommandList *list = nullptr;
	ID3D12CommandList *inside = nullptr;   // the list as the card's queue takes it: what ReShade's wrapper holds
	ID3D12Fence *fence = nullptr;
	HANDLE done = nullptr;
	ID3D12Resource *in = nullptr;          // the frame as the game showed it without the HUD
	ID3D12Resource *out = nullptr;         // the HUD laid on the warped picture
	ID3D12CommandAllocator *allocator[8] = {};
	ID3D12DescriptorHeap *views[8] = {};
	uint64_t sent_of[8] = {};
	uint64_t sent = 0;
	uint64_t lists = 0;
	uint64_t like[3] = {};                 // size and format the two pictures were made for
	bool failed = false;                   // the build failed: bare_objects will not try again
	bool wanted = false;                   // the HUD is wanted and the present's side is ready for it
	uint64_t tag = 0;                      // the HUD's copies at the last frame shown bare (under g_lock)
};
BareHudObjects bare_get();

// Whether the HUD is wanted and the present's side is ready for it (relaxed load); true or false is returned by
// bare_set_wanted as the value before the change.
bool bare_wanted();
bool bare_set_wanted(bool on);
// The HUD's copies at the last frame shown bare (under g_lock).
uint64_t bare_shown_tag();
// The game's list has just been copied for the add-on and shows a frame without the HUD: tagged is the HUD's
// copies at that frame now, and one more frame shown without the HUD is counted. (Under g_lock.)
void bare_note_shown(uint64_t tagged);

// Makes the wait event, the eight slots, the list and the two pictures for this size and format (the pictures are
// remade, with the old ones retired through the host callback, when the size or format changes). The list and the
// slots are made once; a failure keeps what was made and is not tried again. False when not able.
bool bare_objects(const D3D12_RESOURCE_DESC &desc, DXGI_FORMAT written);
// Lets the list, the slots, the fence, the wait event, the two pictures and their record go (release stage (i); the
// caller makes sure no bare list is still in use).
void bare_forget();

// ReShade tells of each list made through its device: the one made while the build has its flag up is the
// module's, and is kept as the list the card's queue takes (the wrapper ReShade holds).
void bare_made_command_list(ID3D12CommandList *native);

// On the card's queue native_queue: copy back (the game's current back buffer), lay the HUD on through the last
// pass with layer (the frame with the HUD) and scene (the frame without it) into the second picture and copy the
// result back into back. Waits on the slot's last use, and counts a miss when the slot cannot be reset or the list
// cannot be closed.
void bare_draw(ID3D12CommandQueue *native_queue, ID3D12Resource *back, ID3D12Resource *layer, ID3D12Resource *scene, uint64_t width, uint32_t height);
// One more picture with none of the game's frames in it to lay the HUD on.
void bare_note_missed();
// The counts for hud_last's log line, each reset to zero.
struct BareHudCounts
{
	uint64_t frames = 0;   // frames the game showed without the HUD
	uint64_t laid = 0;     // pictures the HUD was laid on after the warp
	uint64_t missed = 0;   // pictures with none of the game's frames in them
};
BareHudCounts bare_take_counts();
