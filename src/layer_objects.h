#pragma once
// The layer's own device objects: the queue, fence, list, allocator and upload buffer that the add-on's own
// thread draws its pictures with (the "extra" frame shown in a layer of the add-on's own), and the state that
// says they were made. (The layer's thread, its window, swap chain and pictures stay in framewarp.cpp.)
//
// This module owns the queue, the fence and its sent mark, the list (and the thread-local flag by which the list
// ReShade makes is caught), the list the card's queue takes (inside), the allocator, the upload buffer record
// (Own: the matrices the warp reads), the open flag, the tried flag and the test's count of builds. Other code
// reads the objects through layer_get, makes them with layer_objects, resets and closes the list with
// layer_reset_list and layer_close_list, hands the list over with layer_submit, waits for the card with
// layer_drain, catches the list ReShade makes with layer_made_command_list, reads the build count with
// layer_made_count and lets everything go with layer_forget (release stage (b2)). The module reaches the
// add-on through LayerHost: the card's device and the device the list is made on, the release-pending, stop and
// test flags, the card wait and the upload buffer's make and let-go; framewarp.cpp binds it in AddonInit (and
// the offline camera test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>

struct Own;

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct LayerHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;   // where the list, allocator and upload buffer are made
	ID3D12Device **device = nullptr;                               // the card's own device (the queue and fence)
	const std::atomic<bool> *release_pending = nullptr;            // an old device's release is unfinished
	const std::atomic<bool> *stop = nullptr;                       // the layer's thread has been asked to leave
	const std::atomic<bool> *test = nullptr;                       // the offline test is running (debug names, count)
	bool (*fence_wait)(ID3D12Fence *fence, uint64_t value, HANDLE done, DWORD ms) = nullptr;
	Own *(*make_own)(ID3D12Device *device, bool test_name) = nullptr;  // an Own with its upload buffer mapped and extra set
	void (*let_own)(Own *own) = nullptr;                               // unmap, let go of the buffer and delete
};
void layer_bind(const LayerHost &binding);

// The objects and the state that says they were made. The pointers are borrowed from the module: the caller
// must not release them or keep them as its own, and they are null again after layer_forget (and before the
// build has made them).
struct LayerObjects
{
	ID3D12GraphicsCommandList *list = nullptr;
	ID3D12CommandList *inside = nullptr;   // the list as the card's queue takes it: what ReShade's wrapper holds
	Own *own = nullptr;                    // the upload buffer record (the warp's matrices)
	ID3D12CommandAllocator *allocator = nullptr;
	ID3D12CommandQueue *queue = nullptr;
	ID3D12Fence *fence = nullptr;
	uint64_t sent = 0;
	bool open = false;    // between a successful reset and a successful close
	bool tried = false;   // the build was tried for this device (not tried again after a failure)
};
LayerObjects layer_get();

// Makes the queue, the fence, the allocator, the upload buffer and the list once. False when the layer's
// thread is being asked to leave, an old device's release is unfinished, the build was already tried for this
// device, or it failed (what was made before the failure is let go of); true when the list is there.
bool layer_objects();
// Resets the allocator and the list for one more picture: the list when it is open on the card, null when
// either reset failed (the open flag is then as it was).
ID3D12GraphicsCommandList *layer_reset_list(HRESULT *result = nullptr);
// Closes the list; true when it closed (the open flag is then clear). False leaves it open.
bool layer_close_list(HRESULT *result = nullptr);
// Hands the closed list to the card's queue, signals the fence with the next sent value and keeps it.
void layer_submit();
// (True when the card has finished every picture handed over on the layer's own queue, the last present among
// them, at most `ms`. False when the wait could not be set up, timed out, or the fence does not show the work done
// yet: the layer's window, swap chain and textures must then be kept. A fresh signal is put on the queue after
// everything handed over so far: the system puts each picture's Present on the queue after the layer's own
// signal, so the sent value alone does not cover the last Present, and letting go of the swap chain or its
// buffers while that work is still in flight is a D3D12 corruption (the debug layer breaks on it). The fresh
// value becomes the sent one, so the next picture counts on from it.)
bool layer_drain(HANDLE done, DWORD ms);
// ReShade tells of each list made through its device: the one made while the build has its flag up is the
// module's, and is kept as the list the card's queue takes (the wrapper ReShade holds).
void layer_made_command_list(ID3D12CommandList *native);
// Test only: how many times the layer's own objects have been made (for names the debug layer reports with).
int layer_made_count();
// Lets the queue, fence, list, allocator, upload buffer and the state go (release stage (b2); the layer's
// thread must have left first and the card must be done with its last picture).
void layer_forget();