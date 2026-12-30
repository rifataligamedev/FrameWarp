#pragma once
// Offline check of the per-device lifecycle on WARP: own objects, the pass heaps, a remake, a half-made state, the
// layer's own thread and its window and swap chain, the game's depth copies, the release routine, a second device
// on the same adapter, and a device the add-on does not know.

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

// The D3D12 debug layer sends what it finds to the debugger, not to this program's output. On a runner with the
// layer (CI) these lines put its errors and corruptions next to the program's own lines, so that a break the layer
// raises for a corruption says which object and call it is about.
static void CALLBACK lifecycle_debug_message(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
	LPCSTR description, void *)
{
	if (severity > D3D12_MESSAGE_SEVERITY_ERROR)
		return;
	fprintf(stderr, "D3D12 debug %d/%d #%d: %s\n", static_cast<int>(category), static_cast<int>(severity), static_cast<int>(id),
		description != nullptr ? description : "");
	fflush(stderr);
}

// Asks the layer (when it is there) to send this device's errors and corruptions to the callback above. Without the
// layer the query fails and nothing changes.
static void lifecycle_capture_debug(ID3D12Device *device)
{
	ComPtr<ID3D12InfoQueue1> queue;
	if (device == nullptr || FAILED(device->QueryInterface(IID_PPV_ARGS(&queue))))
		return;
	DWORD cookie = 0;
	if (FAILED(queue->RegisterMessageCallback(lifecycle_debug_message, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie)))
		fprintf(stderr, "D3D12 debug: the message callback could not be registered\n");
}

// Waits until `done` is true or `ms` have passed; true when it became true.
template <typename F>
static bool lifecycle_wait(F done, DWORD ms)
{
	const uint64_t until = GetTickCount64() + ms;
	while (!done())
	{
		if (GetTickCount64() >= until)
			return false;
		Sleep(5);
	}
	return true;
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
	lifecycle_capture_debug(device1.Get());
	g_device = device1.Get();
	g_list_device = device1.Get();
	g_game_device = device1.Get();
	// The layer's thread runs in the test mode from here on: it shows the test's own 64x36 picture in place of a
	// game's frames, so it needs no game window. (The picture's texture is made on the device of the day.)
	g_over_test.store(true);
	assert(g_over_test_colour == nullptr);
	g_over_test_colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36, D3D12_RESOURCE_FLAG_NONE);
	assert(g_over_test_colour != nullptr && lifecycle_on(g_over_test_colour.Get(), device1.Get()));
	g_over_test_colour->SetName(L"lifecycle test colour");
	g_over_test_width = 64;
	g_over_test_height = 36;
	g_over_test_format = DXGI_FORMAT_R8G8B8A8_UNORM;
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

	puts("  device lifecycle 1: own objects, passes and watcher made on device 1");

	// 1b. The layer's thread, started with the card's list: it makes its own queue, fence, list, allocator and
	//     upload buffer on device 1, a window and a swap chain of its own, and presents a picture there.
	assert(g_over_thread != nullptr && g_over_stop_event != nullptr && !g_over_stop.load());
	const uint64_t shown1 = g_over.shown.load();
	assert(lifecycle_wait([&]() { return g_over_screen_up.load() && g_over_test_chain.load() != nullptr && g_over.shown.load() > shown1; }, 10000));
	HWND window1 = g_over_window.load();
	assert(window1 != nullptr && IsWindow(window1));
	ComPtr<IDXGISwapChain3> chain1 = g_over_test_chain.load();
	assert(chain1 != nullptr);
	assert(g_extra_list != nullptr && lifecycle_on(g_extra_list.Get(), device1.Get()));
	assert(g_extra_allocator != nullptr && lifecycle_on(g_extra_allocator.Get(), device1.Get()));
	assert(g_extra_own != nullptr && lifecycle_on(g_extra_own->buffer.Get(), device1.Get()) && g_extra_own->map != nullptr && g_extra_own->extra);
	assert(g_extra_inside != nullptr);
	assert(g_over_queue != nullptr && lifecycle_on(g_over_queue.Get(), device1.Get()));
	assert(g_over_fence != nullptr && lifecycle_on(g_over_fence.Get(), device1.Get()));
	assert(g_over_tried);
	// A handle of the test's own on the layer's thread, to see that it has really ended after the release.
	HANDLE thread1 = nullptr;
	assert(DuplicateHandle(GetCurrentProcess(), g_over_thread, GetCurrentProcess(), &thread1, 0, FALSE, DUPLICATE_SAME_ACCESS));

	puts("  device lifecycle 1b: layer thread showing on device 1");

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

	puts("  device lifecycle 2: card list remade");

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

	puts("  device lifecycle 3: half-made state in place");

	// 3b. The game's depth copies as they stand after the game's frames were copied on device 1: three textures of
	//     the ring, their size-and-format record, one texture retired from the ring, the game's tagged depth resource
	//     remembered, and a frame pointing into the ring. A new device must not find any of this.
	ComPtr<ID3D12Resource> tagged = texture(DXGI_FORMAT_R32_TYPELESS, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
	assert(tagged != nullptr && lifecycle_on(tagged.Get(), device1.Get()));
	tagged->SetName(L"lifecycle tagged depth");
	for (ComPtr<ID3D12Resource> &depth : g_depth)
	{
		depth = texture(DXGI_FORMAT_R32_TYPELESS, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
		assert(depth != nullptr && lifecycle_on(depth.Get(), device1.Get()));
		depth->SetName(L"lifecycle depth ring");
	}
	g_depth_like[0] = 64;
	g_depth_like[1] = 36;
	g_depth_like[2] = static_cast<uint64_t>(DXGI_FORMAT_R32_TYPELESS);
	g_retired.clear();
	g_retired.emplace_back(g_presents.load() + 600, texture(DXGI_FORMAT_R32_TYPELESS, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL));
	assert(g_retired.back().second != nullptr && lifecycle_on(g_retired.back().second.Get(), device1.Get()));
	g_retired.back().second->SetName(L"lifecycle retired depth");
	g_depth_tag.texture = tagged.Get();
	g_depth_tag.state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE);
	g_depth_tag.size[0] = 64;
	g_depth_tag.size[1] = 36;
	for (Frame &frame : g_frames)
		frame.depth = 0;
	// The motion-vector ring, its tile buffer, the capture picture and a pending tag: the same rule for all of them.
	ComPtr<ID3D12Resource> mv_tagged = texture(DXGI_FORMAT_R16G16_FLOAT, 64, 36, D3D12_RESOURCE_FLAG_NONE);
	assert(mv_tagged != nullptr && lifecycle_on(mv_tagged.Get(), device1.Get()));
	mv_tagged->SetName(L"lifecycle tagged motion vectors");
	for (ComPtr<ID3D12Resource> &mv : g_mv)
	{
		mv = texture(DXGI_FORMAT_R16G16_FLOAT, 64, 36, D3D12_RESOURCE_FLAG_NONE);
		assert(mv != nullptr && lifecycle_on(mv.Get(), device1.Get()));
		mv->SetName(L"lifecycle motion vector ring");
	}
	g_mv_like[0] = 64;
	g_mv_like[1] = 36;
	g_mv_like[2] = static_cast<uint64_t>(DXGI_FORMAT_R16G16_FLOAT);
	g_mv_tag.texture = mv_tagged.Get();
	g_mv_tag.state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_SOURCE);
	g_mv_tag.format = DXGI_FORMAT_R16G16_FLOAT;
	g_mv_tag.size[0] = 64;
	g_mv_tag.size[1] = 36;
	g_mv_pending = true;
	g_mv_pending_now.store(true, std::memory_order_relaxed);
	g_mv_tiles = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 3, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(g_mv_tiles != nullptr && lifecycle_on(g_mv_tiles.Get(), device1.Get()));
	g_mv_tiles_like[0] = 4;
	g_mv_tiles_like[1] = 3;
	g_mv_tiles_like[2] = static_cast<uint64_t>(DXGI_FORMAT_R32G32B32A32_FLOAT);
	g_cap_output = texture(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(g_cap_output != nullptr && lifecycle_on(g_cap_output.Get(), device1.Get()));
	g_cap_like[0] = 64;
	g_cap_like[1] = 36;
	g_cap_like[2] = static_cast<uint64_t>(DXGI_FORMAT_R8G8B8A8_UNORM);
	for (Frame &frame : g_frames)
	{
		frame.mv = 0;
		frame.mv_fail = MV_BAD_FORMAT;
	}

	puts("  device lifecycle 3b: depth copies in place");

	// The state the release routine must leave behind (all objects null, every once-only flag false).
	const auto check_released = [&]() {
		assert(!g_release_pending.load() && g_release_device == nullptr);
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
		// The layer's thread has left, and its own queue, fence, list, allocator and upload buffer are gone.
		assert(g_over_thread == nullptr && !g_over_stop.load());
		assert(g_over_queue == nullptr && g_over_fence == nullptr && g_over_sent.load() == 0 && !g_over_tried);
		assert(g_extra_list == nullptr && g_extra_inside == nullptr && g_extra_allocator == nullptr && g_extra_own == nullptr);
		assert(!g_list_open && !g_extra_open);
		assert(!g_over_screen_up.load() && g_over_test_chain.load() == nullptr && g_over_window.load() == nullptr);
		// The game's depth copies, their record, the tagged resource and the retired textures are gone, and no frame
		// points into the ring.
		for (int i = 0; i < 3; i++)
			assert(g_depth[i] == nullptr && g_depth_like[i] == 0);
		assert(g_depth_tag.texture == nullptr && g_depth_tag.state == 0 && g_depth_tag.size[0] == 0 && g_depth_tag.size[1] == 0);
		assert(g_retired.empty());
		// The motion-vector copies, the tile buffer, the capture picture and a pending tag are gone too.
		for (int i = 0; i < 3; i++)
			assert(g_mv[i] == nullptr && g_mv_like[i] == 0);
		assert(g_mv_tag.texture == nullptr && g_mv_tag.state == 0 && g_mv_tag.format == DXGI_FORMAT_UNKNOWN && !g_mv_pending && !g_mv_pending_now.load());
		for (int i = 0; i < 3; i++)
			assert(g_mv_tiles_like[i] == 0 && g_cap_like[i] == 0);
		assert(g_mv_tiles == nullptr && g_cap_output == nullptr);
		for (const Frame &frame : g_frames)
			assert(frame.depth == -1 && frame.mv == -1 && frame.mv_fail == 0);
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

	// 4. Release with device 1 while the layer's thread is showing pictures on it: the thread is asked to leave and
	//    joined first. Held at its leaving wait, it has not left in time: nothing is let go of, the release stays
	//    pending, and no new objects are made for any device until the release has finished.
	g_over_test_stop_ms.store(200);
	g_over_test_exit_hold.store(true);
	size_t mark = test_lines.size();
	assert(!release_device_objects(device1.Get()));
	assert(cal_said_since(mark, "Frame Warp device: the add-on's own layer thread has not left; nothing is let go of on this release"));
	assert(g_release_pending.load() && g_release_device.Get() == device1.Get());
	assert(g_over_thread != nullptr && g_over_stop.load() && g_over_stop_event != nullptr);
	assert(g_over_screen_up.load() && g_over_test_chain.load() == chain1.Get() && IsWindow(window1));
	assert(g_over_queue != nullptr && g_over_fence != nullptr);
	assert(g_extra_list != nullptr && g_extra_allocator != nullptr && g_extra_own != nullptr && g_extra_inside != nullptr);
	assert(g_list != nullptr && g_fence != nullptr && g_gate != nullptr && g_watch_thread != nullptr && g_done != nullptr && g_sent_event != nullptr);
	for (int i = 0; i < 4; i++)
		assert(g_own[i].views != nullptr && g_own[i].buffer != nullptr && g_own[i].allocator != nullptr && g_own[i].map != nullptr);
	for (int i = 0; i < 3; i++)
		assert(g_depth[i] != nullptr);
	assert(g_depth_like[0] == 64 && g_depth_like[1] == 36 && g_depth_like[2] == static_cast<uint64_t>(DXGI_FORMAT_R32_TYPELESS));
	assert(g_depth_tag.texture == tagged.Get() && !g_retired.empty());
	for (const Frame &frame : g_frames)
		assert(frame.depth == 0);
	// Making the add-on's objects again while the release is pending changes nothing.
	assert(!own_objects());
	assert(g_list_device.Get() == device1.Get() && g_release_pending.load() && g_release_device.Get() == device1.Get());
	assert(g_over_thread != nullptr && g_over_stop.load() && g_over_screen_up.load() && g_over_test_chain.load() == chain1.Get());

	puts("  device lifecycle 4a: first release timed out with the thread held and stayed pending");

	// The hold is cleared: the thread finishes its drain, lets go of its window, swap chain and textures, and ends.
	// Its handle stays open (the release that timed out keeps it): the next release reaps the ended thread first.
	g_over_test_exit_hold.store(false);
	assert(lifecycle_wait([&]() {
		return WaitForSingleObject(thread1, 0) == WAIT_OBJECT_0 && g_over_thread != nullptr && g_over_stop.load() &&
			!g_over_screen_up.load() && g_over_test_chain.load() == nullptr && !IsWindow(window1);
	}, 10000));
	puts("  device lifecycle 4b: the thread ended and let go of its window and swap chain");

	// A later release reaps the ended thread, joins the card watcher, and then waits for the card to be done with the
	// device's work. That wait fails here (forced): still nothing is let go of and the release stays pending.
	mark = test_lines.size();
	g_test_wait_fail.store(true);
	assert(!release_device_objects(device1.Get()));
	assert(g_over_thread == nullptr && !g_over_stop.load());
	assert(g_watch_thread == nullptr);
	assert(cal_said_since(mark, "Frame Warp device: the card has not finished with this device's work; nothing is let go of on this release"));
	assert(g_release_pending.load() && g_release_device.Get() == device1.Get());
	assert(g_over_queue != nullptr && g_over_fence != nullptr);
	assert(g_extra_list != nullptr && g_extra_allocator != nullptr && g_extra_own != nullptr);
	for (int i = 0; i < 3; i++)
		assert(g_depth[i] != nullptr);
	assert(g_depth_like[0] == 64 && g_depth_like[1] == 36 && g_depth_like[2] == static_cast<uint64_t>(DXGI_FORMAT_R32_TYPELESS));
	assert(g_depth_tag.texture == tagged.Get() && g_depth_tag.state == static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE));
	assert(g_depth_tag.size[0] == 64 && g_depth_tag.size[1] == 36 && !g_retired.empty() && g_retired.back().second != nullptr);
	for (const Frame &frame : g_frames)
		assert(frame.depth == 0);
	for (int i = 0; i < 3; i++)
		assert(g_mv[i] != nullptr);
	assert(g_mv_like[0] == 64 && g_mv_like[1] == 36 && g_mv_like[2] == static_cast<uint64_t>(DXGI_FORMAT_R16G16_FLOAT));
	assert(g_mv_tag.texture == mv_tagged.Get() && g_mv_tag.state == static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_SOURCE) && g_mv_pending && g_mv_pending_now.load());
	assert(g_mv_tiles != nullptr && g_mv_tiles_like[0] == 4 && g_mv_tiles_like[1] == 3);
	assert(g_cap_output != nullptr && g_cap_like[0] == 64 && g_cap_like[1] == 36);
	for (const Frame &frame : g_frames)
		assert(frame.mv == 0 && frame.mv_fail == MV_BAD_FORMAT);
	assert(g_list != nullptr && g_fence != nullptr && g_gate != nullptr);
	for (int i = 0; i < 4; i++)
		assert(g_own[i].views != nullptr && g_own[i].buffer != nullptr && g_own[i].allocator != nullptr && g_own[i].map != nullptr);
	assert(!own_objects());
	assert(g_release_pending.load() && g_release_device.Get() == device1.Get());

	puts("  device lifecycle 4c: the retry reaped the thread and joined the watcher, the drain failed and stayed pending");

	// The wait succeeds now: the release finishes, lets go of everything, and leaves the clean state behind.
	g_test_wait_fail.store(false);
	mark = test_lines.size();
	assert(release_device_objects(device1.Get()));
	assert(cal_said_since(mark, "Frame Warp device: let go of the objects made on this device (own objects, passes, bridge, smear, hold, plain fence, layer thread and its objects, depth copies, bare HUD, HUD debug, calibration)"));
	// The thread has really ended: the handle the test kept is signalled. Its window is destroyed, and its swap chain
	// let go of (the test's copy was the only reference left beside the thread's own).
	assert(WaitForSingleObject(thread1, 0) == WAIT_OBJECT_0);
	CloseHandle(thread1);
	assert(!IsWindow(window1));
	assert(g_over_stop_event != nullptr);
	check_released();
	puts("  device lifecycle 4d: the release finished and the state is clean");

	// The device 2 release below uses the normal join wait, not the short test one.
	g_over_test_stop_ms.store(0);
	// (The test's own copy of the old swap chain is kept until device 2's has been seen to be another object.)
	assert(chain1.Get() != nullptr);
	puts("  device lifecycle 4e: dropping the tagged depth");
	tagged.Reset();
	mv_tagged.Reset();
	puts("  device lifecycle 4f: dropping the test colour");
	g_over_test_colour.Reset();
	puts("  device lifecycle 4g: dropping device 1");
	device1.Reset();
	puts("  device lifecycle 4h: device 1 dropped");

	// 5. Device 2 on the same adapter: everything made now is device 2's, and the layer's thread runs again, with a
	//    new queue, fence, list, allocator, upload buffer, window and swap chain, none of them device 1's.
	ComPtr<ID3D12Device> device2 = lifecycle_make_device(adapter.Get());
	assert(device2 != nullptr);
	lifecycle_capture_debug(device2.Get());
	puts("  device lifecycle 5a: device 2 made");
	g_device = device2.Get();
	g_list_device = device2.Get();
	g_game_device = device2.Get();
	g_over_test_colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36, D3D12_RESOURCE_FLAG_NONE);
	assert(g_over_test_colour != nullptr && lifecycle_on(g_over_test_colour.Get(), device2.Get()));
	g_over_test_colour->SetName(L"lifecycle test colour");
	puts("  device lifecycle 5b: test colour made on device 2, making own objects");
	assert(own_objects());
	puts("  device lifecycle 5c: own objects made on device 2, making passes");
	assert(pass_objects());
	puts("  device lifecycle 5d: passes made on device 2");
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
	assert(g_over_thread != nullptr && !g_over_stop.load());
	const uint64_t shown2 = g_over.shown.load();
	assert(lifecycle_wait([&]() { return g_over_screen_up.load() && g_over_test_chain.load() != nullptr && g_over.shown.load() > shown2; }, 10000));
	puts("  device lifecycle 5e: layer thread showing on device 2");
	HWND window2 = g_over_window.load();
	assert(window2 != nullptr && IsWindow(window2));
	ComPtr<IDXGISwapChain3> chain2 = g_over_test_chain.load();
	assert(chain2 != nullptr && chain2.Get() != chain1.Get());
	puts("  device lifecycle 5f: dropping chain 1");
	chain1.Reset();
	puts("  device lifecycle 5g: chain 1 dropped");
	assert(g_extra_list != nullptr && lifecycle_on(g_extra_list.Get(), device2.Get()));
	assert(g_extra_allocator != nullptr && lifecycle_on(g_extra_allocator.Get(), device2.Get()));
	assert(g_extra_own != nullptr && lifecycle_on(g_extra_own->buffer.Get(), device2.Get()) && g_extra_own->map != nullptr && g_extra_own->extra);
	assert(g_extra_inside != nullptr);
	assert(g_over_queue != nullptr && lifecycle_on(g_over_queue.Get(), device2.Get()));
	assert(g_over_fence != nullptr && lifecycle_on(g_over_fence.Get(), device2.Get()));
	assert(g_over_tried);
	HANDLE thread2 = nullptr;
	assert(DuplicateHandle(GetCurrentProcess(), g_over_thread, GetCurrentProcess(), &thread2, 0, FALSE, DUPLICATE_SAME_ACCESS));

	puts("  device lifecycle 5: device 2 made and the layer thread showing on it");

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
	assert(g_over_thread != nullptr && g_over_queue != nullptr && g_over_test_chain.load() == chain2.Get());

	puts("  device lifecycle 6: unknown device refused and left alone");

	// Release with device 2, and the same clean state again: the layer's thread ends and its resources of device 2
	// are let go of too.
	mark = test_lines.size();
	assert(release_device_objects(device2.Get()));
	assert(cal_said_since(mark, "Frame Warp device: let go of the objects made on this device"));
	assert(WaitForSingleObject(thread2, 0) == WAIT_OBJECT_0);
	CloseHandle(thread2);
	assert(!IsWindow(window2));
	check_released();
	puts("  device lifecycle 7: device 2 released and the state is clean");
	chain2.Reset();
	g_over_test_colour.Reset();
	device2.Reset();
	g_over_test_stop_ms.store(0);
	g_over_test_exit_hold.store(false);
	g_test_wait_fail.store(false);
	g_over_test.store(false);
	puts("PASS device lifecycle: own objects and pass heaps are made on WARP, a remake makes the heaps again, a half-made state is released, the layer's thread and its window and swap chain are stopped and released with the device and made again on a second device, a thread that has not left in time makes the release wait and stay pending without letting anything go of, an ended thread is reaped and a failed card drain still lets nothing go of, the game's depth copies are released with their record, and an unknown device is left alone");
}
