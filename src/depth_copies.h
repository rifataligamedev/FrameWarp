#pragma once
// The frame's depth, copied: while the game tags its depth buffer (Streamline 1.x, or the game's own tags), each
// frame's depth is copied into one of three textures of the add-on's, kept by size and format (a change of either
// retires the old pictures and forgets every frame's marker). The module owns the tagged resource and its state
// and size, the three textures and their size-and-format record, the copy counter, and the copying itself.
// framewarp.cpp tells it of each tag (depth_set_tag), asks it to copy a frame's depth under the lock (depth_copy),
// reads the current record through depth_get and takes the counter with depth_copies_taken. Release stage (b2)
// lets it all go with depth_forget (the three textures, their size-and-format record, the tag, the host's retired
// list and the frames' depth markers). The module reaches the add-on through DepthHost: the lock the release
// takes, the card's device, the texture maker, the retired-picture callback, the retired list's clear, and the two
// frame markers (one frame notes the copy made for it; every frame forgets its copy); framewarp.cpp binds it in
// AddonInit (the offline camera test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

struct DepthTag
{
	ID3D12Resource *texture = nullptr;
	uint32_t state = 0;
	uint32_t size[2] = {};
};

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct DepthHost
{
	CRITICAL_SECTION *lock = nullptr;                 // g_lock
	ID3D12Device **device = nullptr;                  // &g_device
	Microsoft::WRL::ComPtr<ID3D12Resource> (*make_texture)(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) = nullptr;
	void (*retire)(Microsoft::WRL::ComPtr<ID3D12Resource> &old) = nullptr;
	void (*clear_retired)() = nullptr;                // the retired list is cleared (under the host's lock)
	void (*note_frame)(uint32_t index, int slot, uint32_t width, uint32_t height) = nullptr; // the frame's depth marker (under the lock)
	void (*forget_frames)() = nullptr;                // every frame forgets its depth copy (under the lock)
};
void depth_bind(const DepthHost &binding);

// The three copied textures, their size-and-format record and the tagged depth. The pointers are borrowed from
// the module: the caller must not release them or keep them as its own, and they are null again after depth_forget.
struct DepthCopies
{
	ID3D12Resource *depth[3] = {};
	uint64_t like[3] = {};
	DepthTag tag;
};
DepthCopies depth_get();

// What the game tagged as its depth (the copy is made from it until the next tag).
void depth_set_tag(const DepthTag &tag);

// What a depth format is copied into (the number format of the same family); false for a format not known here.
bool depth_copy_format(DXGI_FORMAT from, DXGI_FORMAT *to);

// Copies frame `index`'s tagged depth into its slot. The game's threads call it holding g_lock; the tests call it
// directly. Does nothing without a tagged depth, a device or a list.
void depth_copy(uint32_t index, ID3D12GraphicsCommandList *list);

// How many depth copies were made since the last call, and starts the count again (the report's line).
uint64_t depth_copies_taken();

// Lets the three copies, their size-and-format record, the tag, the host's retired list and the frames' depth
// markers go (release stage (b2); forget_picture has waited for the card to be done with the lists that may name
// the copies, and the layer's thread has left).
void depth_forget();
