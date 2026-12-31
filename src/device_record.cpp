#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <memory>

#include "device_record.h"

using Microsoft::WRL::ComPtr;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see device_record.h).
static DeviceHost device_host;

void device_bind(const DeviceHost &binding)
{
	device_host = binding;
}

// The card's own device (the one behind ReShade's and Streamline's wrappers).
static ID3D12Device *g_device = nullptr;
// The device as the game has it (ReShade's wrapper of the card's, and Streamline's of that).
static ComPtr<ID3D12Device> g_game_device;
// The device the add-on's own list and the modules' objects are made on.
static ComPtr<ID3D12Device> g_list_device;

DeviceRecord device_get()
{
	DeviceRecord record;
	record.card = g_device;
	record.game = g_game_device.Get();
	record.list = g_list_device.Get();
	return record;
}

ID3D12Device *device_card()
{
	return g_device;
}

ID3D12Device *device_game()
{
	return g_game_device.Get();
}

ID3D12Device *device_list()
{
	return g_list_device.Get();
}

ID3D12Device **device_card_slot()
{
	return &g_device;
}

ComPtr<ID3D12Device> *device_game_slot()
{
	return std::addressof(g_game_device);
}

ComPtr<ID3D12Device> *device_list_slot()
{
	return std::addressof(g_list_device);
}

void device_card_set(ID3D12Device *card)
{
	g_device = card;
}

void device_game_from_list(ID3D12CommandList *list)
{
	EnterCriticalSection(device_host.lock);
	if (g_game_device == nullptr)
		static_cast<ID3D12GraphicsCommandList *>(list)->GetDevice(IID_PPV_ARGS(&g_game_device));
	LeaveCriticalSection(device_host.lock);
}

void device_game_from_queue(ID3D12CommandQueue *native_queue)
{
	if (native_queue == nullptr || g_game_device != nullptr)
		return;
	ComPtr<ID3D12Device> from_queue;
	if (SUCCEEDED(native_queue->GetDevice(IID_PPV_ARGS(&from_queue))))
	{
		EnterCriticalSection(device_host.lock);
		if (g_game_device == nullptr)
			g_game_device = from_queue;
		LeaveCriticalSection(device_host.lock);
	}
}

void device_list_take()
{
	EnterCriticalSection(device_host.lock);
	g_list_device = g_game_device;
	LeaveCriticalSection(device_host.lock);
}

bool device_known(ID3D12Device *native)
{
	return native != nullptr && (native == g_list_device.Get() || native == g_game_device.Get() || native == g_device);
}

// (Release stage (l): the record of the device itself, when it is this one.)
void device_forget(ID3D12Device *native)
{
	if (g_list_device.Get() == native)
		g_list_device.Reset();
	if (g_game_device.Get() == native)
		g_game_device.Reset();
	if (g_device == native)
		g_device = nullptr;
}
