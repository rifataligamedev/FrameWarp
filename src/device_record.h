#pragma once
// The record of the device the add-on works on: the card's own device, the device as the game has it and the
// device the add-on's own list is made on. The rest of the add-on makes its objects on the list's device and
// reads the three through this module; framewarp.cpp's release coordinator checks a destroyed device against
// this record (device_known) and lets the record go at release stage (l) (device_forget). The pending release
// state (the device being released, whether a release is pending) stays in framewarp.cpp.
//
// The storage is private. Other code uses device_get (a snapshot), device_card, device_game and device_list
// (the three raw pointers), the slots (device_card_slot, device_game_slot, device_list_slot) and
// device_card_set to make and reset them from the modules and the offline tests, device_game_from_list and
// device_game_from_queue to capture the game's device from a list or the present's queue when it is not known
// yet, device_list_take (the add-on's list device takes the game's device), device_known and device_forget.
// The module reaches the lock through DeviceHost; framewarp.cpp binds it in AddonInit (and the offline camera
// test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

// The lock that keeps the record in step with the release routine and the present paths. The binding lasts
// for the run.
struct DeviceHost
{
	CRITICAL_SECTION *lock = nullptr;
};
void device_bind(const DeviceHost &binding);

// A snapshot of the three devices: borrowed raw pointers, null when the device is not known yet. The caller
// must not release them. The game's device is ReShade's wrapper of the card's own device (and Streamline's
// wrapper of that): ReShade wraps descriptor heaps, and only a command list made through its device takes a
// wrapped heap; NVIDIA's runtime binds heaps made through the game's device, so the list it records on must be
// made through that device too.
struct DeviceRecord
{
	ID3D12Device *card = nullptr;   // the card's own device (what the game's device wraps)
	ID3D12Device *game = nullptr;   // the game's device
	ID3D12Device *list = nullptr;   // the device the add-on's own list and the modules' objects are made on
};
DeviceRecord device_get();
ID3D12Device *device_card();
ID3D12Device *device_game();
ID3D12Device *device_list();

// The slots the other modules and the offline tests receive: the address of the module's own storage (for the
// ComPtrs, std::addressof, not &: a ComPtr's own & returns a proxy whose conversion to ComPtr* clears the
// pointer).
ID3D12Device **device_card_slot();
Microsoft::WRL::ComPtr<ID3D12Device> *device_game_slot();
Microsoft::WRL::ComPtr<ID3D12Device> *device_list_slot();
void device_card_set(ID3D12Device *card);

// Captures the game's device from the list the game evaluates DLSS on (under the lock; nothing when the game's
// device is already known).
void device_game_from_list(ID3D12CommandList *list);
// Captures the game's device from the present's queue when it is not known yet (a game that never evaluates
// DLSS does not tell the add-on its device: the present's queue does). The queue's call is made outside the
// lock; the record is filled under the lock, and only if it is still unknown.
void device_game_from_queue(ID3D12CommandQueue *queue);
// The add-on's own list device takes the game's device (under the lock).
void device_list_take();

// True when `native` is one of the three (not null).
bool device_known(ID3D12Device *native);
// Lets the record go when it is this device's (release stage (l)).
void device_forget(ID3D12Device *native);
