#pragma once
// Offline check of the per-device lifecycle on WARP: own objects, the pass heaps, a remake, a half-made state, the
// release routine, a second device on the same adapter, and a device the add-on does not know.

static ComPtr<ID3D12Device> lifecycle_make_device(IDXGIAdapter *adapter)
{
	ComPtr<ID3D12Device> device;
	assert(adapter != nullptr);
	assert(SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
	return device;
}

static bool lifecycle_on(ID3D12DeviceChild *object, ID3D12Device *device)
{
	if (object == nullptr || device == nullptr)
		return false;
	ComPtr<ID3D12Device> from;
	return SUCCEEDED(object->GetDevice(IID_PPV_ARGS(&from))) && from.Get() == device;
}

struct LifecyclePasses
{
	ComPtr<ID3D12RootSignature> *signature[12];
	ComPtr<ID3D12PipelineState> *pipeline[12];
};

static LifecyclePasses lifecycle_passes()
{
	return {
		{&g_cover_signature, &g_mask_signature, &g_apart_signature, &g_unhud_signature, &g_stretch_signature, &g_gate_signature,
			&g_gate_cover_signature, &g_full_scene_signature, &g_layer_full_scene_signature, &g_swap_signature, &g_pq_scene_signature, &g_last_signature},
		{&g_cover_pipeline, &g_mask_pipeline, &g_apart_pipeline, &g_unhud_pipeline, &g_stretch_pipeline, &g_gate_pipeline,
			&g_gate_cover_pipeline, &g_full_scene_pipeline, &g_layer_full_scene_pipeline, &g_swap_pipeline, &g_pq_scene_pipeline, &g_last_pipeline}};
}

static void test_device_lifecycle()
{
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter> adapter;
	assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
	assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))));
	const LifecyclePasses passes = lifecycle_passes();

	// 1. Device 1: the add-on's own list, slots, fences, watcher and twelve passes.
	ComPtr<ID3D12Device> device1 = lifecycle_make_device(adapter.Get());
	g_device = device1.Get();
	g_list_device = device1.Get();
	g_game_device = device1.Get();
	assert(own_objects());
	assert(pass_objects());
	assert(g_passes_tried && g_passes);
	assert(g_list != nullptr && lifecycle_on(g_list.Get(), device1.Get()) && g_list_inside != nullptr);
	for (int i = 0; i < 4; i++)
	{
		assert(g_own[i].views != nullptr && lifecycle_on(g_own[i].views.Get(), device1.Get()));
		assert(g_own[i].buffer != nullptr && lifecycle_on(g_own[i].buffer.Get(), device1.Get()));
		assert(g_own[i].allocator != nullptr && lifecycle_on(g_own[i].allocator.Get(), device1.Get()));
		assert(g_own[i].map != nullptr && g_own[i].sent == 0);
	}
	assert(g_fence != nullptr && lifecycle_on(g_fence.Get(), device1.Get()));
	assert(g_gate != nullptr && lifecycle_on(g_gate.Get(), device1.Get()));
	assert(g_done != nullptr && g_sent_event != nullptr);
	assert(g_watch_thread != nullptr && !g_watch_stop.load());
	for (int i = 0; i < 12; i++)
	{
		assert(*passes.signature[i] != nullptr && lifecycle_on(passes.signature[i]->Get(), device1.Get()));
		assert(*passes.pipeline[i] != nullptr && lifecycle_on(passes.pipeline[i]->Get(), device1.Get()));
	}

	// 2. A remake of the card's list makes the descriptor heaps again and leaves the passes alone.
	assert(remake_own_objects());
	assert(g_passes_tried && g_passes && g_list != nullptr && g_list_inside != nullptr);
	assert(g_watch_thread != nullptr && g_sent_event != nullptr && g_fence != nullptr && g_gate != nullptr);
	for (int i = 0; i < 4; i++)
	{
		assert(g_own[i].views != nullptr && lifecycle_on(g_own[i].views.Get(), device1.Get()));
		assert(g_own[i].buffer != nullptr && lifecycle_on(g_own[i].buffer.Get(), device1.Get()));
		assert(g_own[i].allocator != nullptr && lifecycle_on(g_own[i].allocator.Get(), device1.Get()));
		assert(g_own[i].map != nullptr && g_own[i].sent == 0);
	}
	for (int i = 0; i < 12; i++)
		assert(*passes.signature[i] != nullptr && *passes.pipeline[i] != nullptr);

	// 3. A half-made state, as after a failure partway through start-up: one real bridge signature, one real smear
	//    signature, and only two of the twelve passes, with the passes flag down though the once-only flag is up.
	g_back_bridge = BackBridge{};
	assert(back_objects());
	g_back_bridge.write_signature.Reset();
	g_back_bridge.read_pipeline.Reset();
	g_back_bridge.write_pipeline.Reset();
	for (ComPtr<ID3D12DescriptorHeap> &views : g_back_bridge.views)
		views.Reset();
	g_back_bridge.targets.Reset();
	g_back_bridge.tried = true;
	g_back_bridge.ready = false;
	assert(g_back_bridge.read_signature != nullptr && lifecycle_on(g_back_bridge.read_signature.Get(), device1.Get()));
	g_smear_signature.Reset();
	g_smear_pipeline.Reset();
	g_smeared.Reset();
	memset(g_smeared_like, 0, sizeof(g_smeared_like));
	g_smear_tried = false;
	assert(smear_objects(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36));
	g_smear_pipeline.Reset();
	g_smeared.Reset();
	memset(g_smeared_like, 0, sizeof(g_smeared_like));
	g_smear_tried = true;
	assert(g_smear_signature != nullptr && lifecycle_on(g_smear_signature.Get(), device1.Get()));
	for (int i = 2; i < 12; i++)
	{
		passes.signature[i]->Reset();
		passes.pipeline[i]->Reset();
	}
	g_passes = false;
	assert(g_passes_tried && !g_passes && *passes.signature[0] != nullptr && *passes.signature[1] != nullptr && *passes.signature[2] == nullptr);

	// The state the release routine must leave behind (all objects null, every once-only flag false).
	const auto check_released = [&]() {
		assert(g_list == nullptr && g_list_inside == nullptr && g_list_device == nullptr && g_game_device == nullptr && g_device == nullptr);
		assert(g_fence == nullptr && g_gate == nullptr && g_done == nullptr && g_sent_event == nullptr && g_watch_thread == nullptr && !g_watch_stop.load());
		for (int i = 0; i < 4; i++)
			assert(g_own[i].views == nullptr && g_own[i].buffer == nullptr && g_own[i].allocator == nullptr && g_own[i].map == nullptr && g_own[i].sent == 0);
		for (int i = 0; i < 12; i++)
			assert(*passes.signature[i] == nullptr && *passes.pipeline[i] == nullptr);
		assert(!g_passes_tried && !g_passes);
		assert(g_back_bridge.read_signature == nullptr && g_back_bridge.write_signature == nullptr);
		assert(g_back_bridge.read_pipeline == nullptr && g_back_bridge.write_pipeline == nullptr && g_back_bridge.targets == nullptr);
		for (int i = 0; i < 4; i++)
			assert(g_back_bridge.views[i] == nullptr);
		assert(!g_back_bridge.tried && !g_back_bridge.ready);
		assert(g_smear_signature == nullptr && g_smear_pipeline == nullptr && g_smeared == nullptr && !g_smear_tried);
		for (int i = 0; i < 3; i++)
			assert(g_smeared_like[i] == 0);
		assert(g_hold_signature == nullptr && g_hold_pipeline == nullptr && !g_hold_tried && !g_hold_ok);
		assert(g_plain_list == nullptr && g_plain_inside == nullptr && g_plain_fence == nullptr && g_plain_sent == 0 && g_plains == 0);
		for (int i = 0; i < 4; i++)
			assert(g_plain_allocator[i] == nullptr && g_plain_views[i] == nullptr && g_plain_sent_of[i] == 0);
		assert(g_over_queue == nullptr && g_over_fence == nullptr && g_over_sent.load() == 0);
		assert(g_bare_list == nullptr && g_bare_inside == nullptr && g_bare_fence == nullptr && g_bare_done == nullptr);
		assert(g_bare_in == nullptr && g_bare_out == nullptr && g_bare_sent == 0 && g_bare_lists == 0 && !g_bare_failed);
		for (int i = 0; i < 8; i++)
			assert(g_bare_allocator[i] == nullptr && g_bare_views[i] == nullptr && g_bare_sent_of[i] == 0);
		for (int i = 0; i < 3; i++)
			assert(g_bare_like[i] == 0);
		assert(g_hud_list == nullptr && g_hud_fence == nullptr && g_hud_done == nullptr);
		assert(g_hud_in == nullptr && g_hud_cand_copy == nullptr && g_hud_out == nullptr && g_hud_sent == 0 && g_hud_dbg_lists == 0 && !g_hud_failed);
		for (int i = 0; i < 4; i++)
			assert(g_hud_allocator[i] == nullptr && g_hud_views[i] == nullptr && g_hud_sent_of[i] == 0);
		for (int i = 0; i < 3; i++)
			assert(g_hud_like[i] == 0);
		assert(g_hud_signature == nullptr && g_hud_pipeline == nullptr);
		{
			std::lock_guard<std::mutex> lock(g_hudlook_lock);
			assert(g_hud_pipelines.empty());
		}
		assert(!g_cal.tried && !g_cal.ready && g_cal.signature == nullptr && g_cal.pipeline == nullptr);
		assert(g_sent == 0 && g_sent_known.load() == 0 && g_gates == 0);
		for (int i = 0; i < 64; i++)
			assert(g_gate_at_us[i] == 0 && g_completed_us[i] == 0 && g_warp_report[i] == 0 && g_sent_at_us[i].load() == 0 &&
				g_sent_simulated_us[i].load() == 0 && g_sent_gate[i].load() == 0 && g_sent_kind[i].load() == 0 && g_sent_slot[i].load() == 0);
	};

	// 4. Release with device 1, and check that nothing made on it is left.
	size_t mark = test_lines.size();
	assert(release_device_objects(device1.Get()));
	assert(cal_said_since(mark, "Frame Warp device: let go of the objects made on this device (own objects, passes, bridge, smear, hold, plain fence, over queue, bare HUD, HUD debug, calibration)"));
	check_released();
	device1.Reset();

	// 5. Device 2 on the same adapter (only possible once device 1 is fully released): everything made now is
	//    device 2's. (The events g_done, g_sent_event, g_bare_done and g_hud_done are Win32 handles, not device
	//    children: they are checked non-null here and null after the second release.)
	ComPtr<ID3D12Device> device2 = lifecycle_make_device(adapter.Get());
	assert(device2 != nullptr);
	g_device = device2.Get();
	g_list_device = device2.Get();
	g_game_device = device2.Get();
	assert(own_objects());
	assert(pass_objects());
	assert(g_passes_tried && g_passes);
	assert(g_list != nullptr && lifecycle_on(g_list.Get(), device2.Get()) && g_list_inside != nullptr);
	for (int i = 0; i < 4; i++)
	{
		assert(g_own[i].views != nullptr && lifecycle_on(g_own[i].views.Get(), device2.Get()));
		assert(g_own[i].buffer != nullptr && lifecycle_on(g_own[i].buffer.Get(), device2.Get()));
		assert(g_own[i].allocator != nullptr && lifecycle_on(g_own[i].allocator.Get(), device2.Get()));
		assert(g_own[i].map != nullptr && g_own[i].sent == 0);
	}
	assert(g_fence != nullptr && lifecycle_on(g_fence.Get(), device2.Get()));
	assert(g_gate != nullptr && lifecycle_on(g_gate.Get(), device2.Get()));
	assert(g_done != nullptr && g_sent_event != nullptr && g_watch_thread != nullptr);
	for (int i = 0; i < 12; i++)
	{
		assert(*passes.signature[i] != nullptr && lifecycle_on(passes.signature[i]->Get(), device2.Get()));
		assert(*passes.pipeline[i] != nullptr && lifecycle_on(passes.pipeline[i]->Get(), device2.Get()));
	}
	assert(g_list_device.Get() == device2.Get() && g_game_device.Get() == device2.Get() && g_device == device2.Get());

	// 6. A device the add-on does not know is named in the log and left alone.
	ID3D12Device *const list_before = g_list_device.Get(), *const game_before = g_game_device.Get(), *const device_before = g_device;
	ID3D12GraphicsCommandList *const object_before = g_list.Get();
	const HANDLE thread_before = g_watch_thread, event_before = g_sent_event, done_before = g_done;
	mark = test_lines.size();
	assert(!release_device_objects(reinterpret_cast<ID3D12Device *>(static_cast<uintptr_t>(0x10))));
	assert(cal_said_since(mark, "a device was destroyed that the add-on does not know"));
	assert(g_list_device.Get() == list_before && g_game_device.Get() == game_before && g_device == device_before);
	assert(g_list.Get() == object_before && g_watch_thread == thread_before && g_sent_event == event_before && g_done == done_before);
	assert(g_fence != nullptr && g_gate != nullptr && *passes.signature[0] != nullptr && *passes.signature[11] != nullptr);
	for (int i = 0; i < 4; i++)
		assert(g_own[i].views != nullptr);

	// Release with device 2, and the same clean state again.
	mark = test_lines.size();
	assert(release_device_objects(device2.Get()));
	assert(cal_said_since(mark, "Frame Warp device: let go of the objects made on this device"));
	check_released();
	device2.Reset();
	puts("PASS device lifecycle: own objects and pass heaps are made on WARP, a remake makes the heaps again, a half-made state is released, a second device on the same adapter owns everything new, and an unknown device is left alone");
}
