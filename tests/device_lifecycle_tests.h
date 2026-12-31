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

// The twelve shared passes are read through the module's borrowed pointers (see passes.h) and pass_build_state;
// the test never touches their storage. Index i is the i-th in PassId order.
static PassObjects lifecycle_pass(int index)
{
	return pass_get(static_cast<PassId>(index));
}

static bool lifecycle_pass_on(ID3D12Device *device, int index)
{
	const PassObjects pass = lifecycle_pass(index);
	return pass.signature != nullptr && pass.pipeline != nullptr && lifecycle_on(pass.signature, device) && lifecycle_on(pass.pipeline, device);
}

static bool lifecycle_passes_on(ID3D12Device *device, int count)
{
	for (int i = 0; i < count; i++)
		if (!lifecycle_pass_on(device, i))
			return false;
	return true;
}

static bool lifecycle_passes_absent(int from, int to)
{
	for (int i = from; i < to; i++)
	{
		const PassObjects pass = lifecycle_pass(i);
		if (pass.signature != nullptr || pass.pipeline != nullptr)
			return false;
	}
	return true;
}

// A host callback for the slot heaps that fails, so pass_objects can be made to fail after all twelve passes.
static bool lifecycle_heaps_fail()
{
	return false;
}

static void test_device_lifecycle()
{
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter> adapter;
	assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
	assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))));

	// 1. Device 1: the add-on's own list, slots, fences, watcher and twelve passes.
	ComPtr<ID3D12Device> device1 = lifecycle_make_device(adapter.Get());
	lifecycle_capture_debug(device1.Get());
	device_card_set(device1.Get());
	*device_list_slot() = device1.Get();
	*device_game_slot() = device1.Get();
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
	assert(watcher_objects());
	assert(pass_objects());
	assert(pass_build_state() == PassBuildState::Ready);
	{
		const WatcherObjects watcher = watcher_get();
		assert(watcher.list != nullptr && lifecycle_on(watcher.list, device1.Get()) && watcher.inside != nullptr);
		assert(watcher.fence != nullptr && lifecycle_on(watcher.fence, device1.Get()));
		assert(watcher.gate != nullptr && lifecycle_on(watcher.gate, device1.Get()));
		assert(watcher.done != nullptr && watcher.sent_event != nullptr);
		assert(watcher.watch_thread != nullptr && !watcher.watch_stop);
	}
	for (int i = 0; i < 4; i++)
	{
		Own *own = watcher_own(i);
		assert(own->views != nullptr && lifecycle_on(own->views.Get(), device1.Get()));
		assert(own->buffer != nullptr && lifecycle_on(own->buffer.Get(), device1.Get()));
		assert(own->allocator != nullptr && lifecycle_on(own->allocator.Get(), device1.Get()));
		assert(own->map != nullptr && own->sent == 0);
	}
	for (int i = 0; i < 12; i++)
		assert(lifecycle_pass_on(device1.Get(), i));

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
	{
		const LayerObjects layer = layer_get();
		assert(layer.list != nullptr && lifecycle_on(layer.list, device1.Get()));
		assert(layer.allocator != nullptr && lifecycle_on(layer.allocator, device1.Get()));
		assert(layer.own != nullptr && lifecycle_on(layer.own->buffer.Get(), device1.Get()) && layer.own->map != nullptr && layer.own->extra);
		assert(layer.inside != nullptr);
		assert(layer.queue != nullptr && lifecycle_on(layer.queue, device1.Get()));
		assert(layer.fence != nullptr && lifecycle_on(layer.fence, device1.Get()));
		assert(layer.tried);
	}
	// A handle of the test's own on the layer's thread, to see that it has really ended after the release.
	HANDLE thread1 = nullptr;
	assert(DuplicateHandle(GetCurrentProcess(), g_over_thread, GetCurrentProcess(), &thread1, 0, FALSE, DUPLICATE_SAME_ACCESS));

	puts("  device lifecycle 1b: layer thread showing on device 1");

	// 2. A remake of the card's list makes the descriptor heaps again and leaves the passes alone.
	assert(watcher_remake());
	{
		const WatcherObjects watcher = watcher_get();
		assert(pass_build_state() == PassBuildState::Ready && watcher.list != nullptr && watcher.inside != nullptr);
		assert(watcher.watch_thread != nullptr && watcher.sent_event != nullptr && watcher.fence != nullptr && watcher.gate != nullptr);
	}
	for (int i = 0; i < 4; i++)
	{
		Own *own = watcher_own(i);
		assert(own->views != nullptr && lifecycle_on(own->views.Get(), device1.Get()));
		assert(own->buffer != nullptr && lifecycle_on(own->buffer.Get(), device1.Get()));
		assert(own->allocator != nullptr && lifecycle_on(own->allocator.Get(), device1.Get()));
		assert(own->map != nullptr && own->sent == 0);
	}
	for (int i = 0; i < 12; i++)
		assert(lifecycle_pass_on(device1.Get(), i));

	puts("  device lifecycle 2: card list remade");

	// 3. A half-made state, as after failures partway through start-up: a real bridge, a real edge smear, a real
	//    HUD hold, the plain layer's list and fence and the bare HUD's list, slots and pictures on device 1, and the
	//    shared passes left by real partial builds. (The passes are let go of first,
	//    then made to fail on purpose: before a pass is made, after a pass has its root signature but no pipeline,
	//    and after all twelve are made when the slot heaps cannot be. The last build is left for the release below
	//    to clear.)
	back_forget();
	assert(back_objects());
	assert(back_build_state() == BackBridgeState::Ready);
	{
		const BackBridgeObjects bridge = back_get();
		assert(bridge.read_signature != nullptr && lifecycle_on(bridge.read_signature, device1.Get()));
		assert(bridge.write_signature != nullptr && lifecycle_on(bridge.write_signature, device1.Get()));
		assert(bridge.read_pipeline != nullptr && bridge.write_pipeline != nullptr && bridge.targets != nullptr);
		for (int i = 0; i < 4; i++)
			assert(bridge.views[i] != nullptr && lifecycle_on(bridge.views[i], device1.Get()));
	}
	smear_forget();
	assert(smear_objects(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36));
	assert(smear_build_state() == SmearBuildState::Ready);
	{
		const SmearObjects smear = smear_get();
		assert(smear.signature != nullptr && lifecycle_on(smear.signature, device1.Get()));
		assert(smear.pipeline != nullptr && lifecycle_on(smear.pipeline, device1.Get()));
		assert(smear.picture != nullptr && lifecycle_on(smear.picture, device1.Get()));
		// A new size remakes the picture, keeps the pass, and retires the old picture through the host callback
		// (it stays on the retired list; it is not destroyed while a list that may name it could still run).
		ComPtr<ID3D12Resource> old_picture = smear.picture;
		const size_t retired_before = g_retired.size();
		assert(smear_objects(DXGI_FORMAT_R8G8B8A8_UNORM, 96, 54));
		const SmearObjects resized = smear_get();
		assert(smear_build_state() == SmearBuildState::Ready);
		assert(resized.signature == smear.signature && resized.pipeline == smear.pipeline);
		assert(resized.picture != nullptr && resized.picture != old_picture.Get() && lifecycle_on(resized.picture, device1.Get()));
		{
			const D3D12_RESOURCE_DESC desc = resized.picture->GetDesc();
			assert(desc.Width == 96 && desc.Height == 54 && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
			assert((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0);
		}
		assert(g_retired.size() == retired_before + 1);
		assert(g_retired.back().first == g_presents.load() + 600);
		assert(g_retired.back().second.Get() == old_picture.Get() && lifecycle_on(g_retired.back().second.Get(), device1.Get()));
		// The same size and format is the picture already there: nothing is remade or retired.
		ComPtr<ID3D12Resource> kept_picture = resized.picture;
		assert(smear_objects(DXGI_FORMAT_R8G8B8A8_UNORM, 96, 54));
		const SmearObjects same = smear_get();
		assert(same.signature == smear.signature && same.pipeline == smear.pipeline && same.picture == kept_picture.Get());
		assert(g_retired.size() == retired_before + 1);
	}
	hold_forget();
	assert(hold_objects(64, 36, DXGI_FORMAT_R8G8B8A8_UNORM));
	assert(hold_hud_build_state() == HoldBuildState::Ready);
	{
		const HoldHudObjects hold = hold_hud_get();
		assert(hold.signature != nullptr && lifecycle_on(hold.signature, device1.Get()));
		assert(hold.pipeline != nullptr && lifecycle_on(hold.pipeline, device1.Get()));
		assert(hold.previous != nullptr && lifecycle_on(hold.previous, device1.Get()));
		for (int i = 0; i < 3; i++)
			assert(hold.masks[i] != nullptr && lifecycle_on(hold.masks[i], device1.Get()));
	}
	plain_forget();
	assert(plain_objects());
	assert(plain_build_state() == PlainBuildState::Ready);
	{
		const PlainObjects plain = plain_get();
		assert(plain.list != nullptr && lifecycle_on(plain.list, device1.Get()));
		assert(plain.inside != nullptr && lifecycle_on(plain.inside, device1.Get()));
		assert(plain.fence != nullptr && lifecycle_on(plain.fence, device1.Get()));
		for (int i = 0; i < 4; i++)
		{
			assert(plain.allocator[i] != nullptr && lifecycle_on(plain.allocator[i], device1.Get()));
			assert(plain.views[i] != nullptr && lifecycle_on(plain.views[i], device1.Get()) && plain.sent_of[i] == 0);
		}
		assert(plain.sent == 0 && plain.plains == 0);
	}
	// The bare HUD: the real build on device 1 for the test colour's size and format.
	bare_forget();
	assert(bare_objects(g_over_test_colour->GetDesc(), DXGI_FORMAT_R8G8B8A8_UNORM));
	assert(!bare_wanted() && bare_shown_tag() == 0);
	{
		const BareHudObjects barehud = bare_get();
		assert(barehud.list != nullptr && lifecycle_on(barehud.list, device1.Get()));
		assert(barehud.inside != nullptr && lifecycle_on(barehud.inside, device1.Get()));
		assert(barehud.fence != nullptr && lifecycle_on(barehud.fence, device1.Get()));
		assert(barehud.done != nullptr);
		assert(barehud.in != nullptr && lifecycle_on(barehud.in, device1.Get()));
		assert(barehud.out != nullptr && lifecycle_on(barehud.out, device1.Get()));
		for (int i = 0; i < 8; i++)
		{
			assert(barehud.allocator[i] != nullptr && lifecycle_on(barehud.allocator[i], device1.Get()));
			assert(barehud.views[i] != nullptr && lifecycle_on(barehud.views[i], device1.Get()) && barehud.sent_of[i] == 0);
		}
		assert(barehud.sent == 0 && barehud.lists == 0 && !barehud.failed && !barehud.wanted);
		assert(barehud.like[0] == 64 && barehud.like[1] == 36 && barehud.like[2] == static_cast<uint64_t>(DXGI_FORMAT_R8G8B8A8_UNORM));
	}
	// The passes: let the complete set go, then make the real build fail at each of its points in turn.
	pass_forget();
	assert(pass_build_state() == PassBuildState::Untried && lifecycle_passes_absent(0, 12));
	// (a) Before a pass is made: the passes before it remain complete, the rest were never made.
	pass_test_fail("mask", PassTestFail::BeforeCompile);
	assert(!pass_objects());
	assert(pass_build_state() == PassBuildState::NotReady && lifecycle_passes_on(device1.Get(), 1) && lifecycle_passes_absent(1, 12));
	// (The once-only build does not try again after a failure.)
	assert(!pass_objects() && pass_build_state() == PassBuildState::NotReady && lifecycle_passes_on(device1.Get(), 1) && lifecycle_passes_absent(1, 12));
	pass_forget();
	assert(pass_build_state() == PassBuildState::Untried && lifecycle_passes_absent(0, 12));
	// (b) After a pass's root signature is made but before its pipeline: the half-made pair is kept.
	pass_test_fail("apart", PassTestFail::AfterSignature);
	assert(!pass_objects());
	assert(pass_build_state() == PassBuildState::NotReady && lifecycle_passes_on(device1.Get(), 2));
	{
		const PassObjects apart = pass_get(PassId::Apart);
		assert(apart.signature != nullptr && lifecycle_on(apart.signature, device1.Get()) && apart.pipeline == nullptr);
	}
	assert(lifecycle_passes_absent(3, 12));
	pass_forget();
	assert(pass_build_state() == PassBuildState::Untried && lifecycle_passes_absent(0, 12));
	// (c) After all twelve are made, when the slot heaps cannot be made: every pass remains, the state is not ready.
	pass_bind(PassHost{device_list_slot(), lifecycle_heaps_fail});
	assert(!pass_objects());
	pass_bind(PassHost{device_list_slot(), &pass_heaps});
	assert(pass_build_state() == PassBuildState::NotReady && lifecycle_passes_on(device1.Get(), 12));
	pass_forget();
	assert(pass_build_state() == PassBuildState::Untried && lifecycle_passes_absent(0, 12));
	// The last build fails after the gate's root signature and is left for the release to clear.
	pass_test_fail("gate", PassTestFail::AfterSignature);
	assert(!pass_objects());
	assert(pass_build_state() == PassBuildState::NotReady && lifecycle_passes_on(device1.Get(), 5) && lifecycle_passes_absent(6, 12));
	{
		const PassObjects gate = pass_get(PassId::Gate);
		assert(gate.signature != nullptr && lifecycle_on(gate.signature, device1.Get()) && gate.pipeline == nullptr);
	}
	// Two pipelines seen by the HUD look diagnostic: release stage (j) must clear its map.
	hudlook_record_pipeline(1, HudLookPipeline{});
	hudlook_record_pipeline(2, HudLookPipeline{});
	assert(hudlook_pipeline_count() == 2);

	puts("  device lifecycle 3: half-made state in place");

	// 3b. The game's depth copies as they stand after the game's frames were copied on device 1: three textures of
	//     the ring, their size-and-format record, one texture retired from the ring, the game's tagged depth resource
	//     remembered, and a frame pointing into the ring. A new device must not find any of this. (The three copies
	//     are made the real way, through depth_copy on a list of this device.)
	ComPtr<ID3D12Resource> tagged = texture(DXGI_FORMAT_R32_TYPELESS, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
	assert(tagged != nullptr && lifecycle_on(tagged.Get(), device1.Get()));
	tagged->SetName(L"lifecycle tagged depth");
	ComPtr<ID3D12CommandAllocator> depth_allocator;
	ComPtr<ID3D12GraphicsCommandList> depth_list;
	assert(SUCCEEDED(device1->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&depth_allocator))));
	assert(SUCCEEDED(device1->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, depth_allocator.Get(), nullptr, IID_PPV_ARGS(&depth_list))));
	DepthTag depth_tag;
	depth_tag.texture = tagged.Get();
	depth_tag.state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE);
	depth_tag.size[0] = 64;
	depth_tag.size[1] = 36;
	depth_set_tag(depth_tag);
	for (uint32_t i = 0; i < 3; i++)
		depth_copy(i, depth_list.Get());
	assert(SUCCEEDED(depth_list->Close()));
	depth_list.Reset();
	depth_allocator.Reset();
	g_retired.clear();
	g_retired.emplace_back(g_presents.load() + 600, texture(DXGI_FORMAT_R32_TYPELESS, 64, 36, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL));
	assert(g_retired.back().second != nullptr && lifecycle_on(g_retired.back().second.Get(), device1.Get()));
	g_retired.back().second->SetName(L"lifecycle retired depth");
	{
		const DepthCopies depths = depth_get();
		for (int i = 0; i < 3; i++)
			assert(depths.depth[i] != nullptr && lifecycle_on(depths.depth[i], device1.Get()));
		assert(depths.like[0] == 64 && depths.like[1] == 36 && depths.like[2] == static_cast<uint64_t>(DXGI_FORMAT_R32_FLOAT));
		assert(depths.tag.texture == tagged.Get() && depths.tag.state == static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE));
	}
	assert(frame_for(0).depth == 0 && frame_for(1).depth == 1 && frame_for(2).depth == 2);

	puts("  device lifecycle 3b: depth copies in place");

	// The state the release routine must leave behind (all objects null, every once-only flag false).
	const auto check_released = [&]() {
		assert(!g_release_pending.load() && g_release_device == nullptr);
		{
			const DeviceRecord record = device_get();
			assert(record.list == nullptr && record.game == nullptr && record.card == nullptr);
		}
		const WatcherObjects watcher = watcher_get();
		assert(watcher.list == nullptr && watcher.inside == nullptr);
		assert(watcher.fence == nullptr && watcher.gate == nullptr && watcher.done == nullptr && watcher.sent_event == nullptr && watcher.watch_thread == nullptr && !watcher.watch_stop);
		assert(!watcher.list_open);
		for (int i = 0; i < 4; i++)
		{
			const Own *own = watcher_own(i);
			assert(own->views == nullptr && own->buffer == nullptr && own->allocator == nullptr && own->map == nullptr && own->sent == 0);
		}
		assert(lifecycle_passes_absent(0, 12));
		assert(pass_build_state() == PassBuildState::Untried);
		{
			const BackBridgeObjects bridge = back_get();
			assert(bridge.read_signature == nullptr && bridge.write_signature == nullptr);
			assert(bridge.read_pipeline == nullptr && bridge.write_pipeline == nullptr && bridge.targets == nullptr);
			for (int i = 0; i < 4; i++)
				assert(bridge.views[i] == nullptr);
		}
		assert(back_build_state() == BackBridgeState::Untried);
		{
			const SmearObjects smear = smear_get();
			assert(smear.signature == nullptr && smear.pipeline == nullptr && smear.picture == nullptr);
		}
		assert(smear_build_state() == SmearBuildState::Untried);
		{
			const HoldHudObjects hold = hold_hud_get();
			assert(hold.signature == nullptr && hold.pipeline == nullptr && hold.previous == nullptr);
			for (int i = 0; i < 3; i++)
				assert(hold.masks[i] == nullptr);
			assert(hold.slot == 2 && hold.mask_us == 0);
		}
		assert(hold_hud_build_state() == HoldBuildState::Untried);
		{
			const PlainObjects plain = plain_get();
			assert(plain.list == nullptr && plain.inside == nullptr && plain.fence == nullptr && plain.sent == 0 && plain.plains == 0);
			for (int i = 0; i < 4; i++)
				assert(plain.allocator[i] == nullptr && plain.views[i] == nullptr && plain.sent_of[i] == 0);
		}
		assert(plain_build_state() == PlainBuildState::Untried);
		// The layer's thread has left, and its own queue, fence, list, allocator and upload buffer are gone.
		assert(g_over_thread == nullptr && !g_over_stop.load());
		{
			const LayerObjects layer = layer_get();
			assert(layer.queue == nullptr && layer.fence == nullptr && layer.sent == 0 && !layer.tried);
			assert(layer.list == nullptr && layer.inside == nullptr && layer.allocator == nullptr && layer.own == nullptr && !layer.open);
		}
		assert(!g_over_screen_up.load() && g_over_test_chain.load() == nullptr && g_over_window.load() == nullptr);
		// The game's depth copies, their record, the tagged resource and the retired textures are gone, and no frame
		// points into the ring.
		{
			const DepthCopies depths = depth_get();
			for (int i = 0; i < 3; i++)
				assert(depths.depth[i] == nullptr && depths.like[i] == 0);
			assert(depths.tag.texture == nullptr && depths.tag.state == 0 && depths.tag.size[0] == 0 && depths.tag.size[1] == 0);
		}
		assert(g_retired.empty());
		for (const Frame &frame : g_frames)
			assert(frame.depth == -1);
		{
			const BareHudObjects barehud = bare_get();
			assert(barehud.list == nullptr && barehud.inside == nullptr && barehud.fence == nullptr && barehud.done == nullptr);
			assert(barehud.in == nullptr && barehud.out == nullptr && barehud.sent == 0 && barehud.lists == 0 && !barehud.failed);
			for (int i = 0; i < 8; i++)
				assert(barehud.allocator[i] == nullptr && barehud.views[i] == nullptr && barehud.sent_of[i] == 0);
			for (int i = 0; i < 3; i++)
				assert(barehud.like[i] == 0);
			assert(!barehud.wanted && !bare_wanted());
		}
		assert(hudlook_pipeline_count() == 0);
		assert(!g_cal.tried && !g_cal.ready && g_cal.signature == nullptr && g_cal.pipeline == nullptr);
		const WatcherRings rings = watcher_rings();
		assert(watcher.sent == 0 && rings.sent_known == 0 && watcher.gates == 0);
		for (int i = 0; i < 64; i++)
			assert(rings.gate_at_us[i] == 0 && rings.completed_us[i] == 0 && rings.warp_report[i] == 0 && rings.sent_at_us[i] == 0 &&
				rings.sent_simulated_us[i] == 0 && rings.sent_gate[i] == 0 && rings.sent_kind[i] == 0 && rings.sent_slot[i] == 0);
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
	{
		const LayerObjects layer = layer_get();
		assert(layer.queue != nullptr && layer.fence != nullptr);
		assert(layer.list != nullptr && layer.allocator != nullptr && layer.own != nullptr && layer.inside != nullptr);
	}
	{
		const WatcherObjects watcher = watcher_get();
		assert(watcher.list != nullptr && watcher.fence != nullptr && watcher.gate != nullptr && watcher.watch_thread != nullptr && watcher.done != nullptr && watcher.sent_event != nullptr);
	}
	for (int i = 0; i < 4; i++)
	{
		const Own *own = watcher_own(i);
		assert(own->views != nullptr && own->buffer != nullptr && own->allocator != nullptr && own->map != nullptr);
	}
	{
		const DepthCopies depths = depth_get();
		for (int i = 0; i < 3; i++)
			assert(depths.depth[i] != nullptr);
		assert(depths.like[0] == 64 && depths.like[1] == 36 && depths.like[2] == static_cast<uint64_t>(DXGI_FORMAT_R32_FLOAT));
		assert(depths.tag.texture == tagged.Get());
	}
	assert(!g_retired.empty());
	assert(frame_for(0).depth == 0 && frame_for(1).depth == 1 && frame_for(2).depth == 2);
	// Making the add-on's objects again while the release is pending changes nothing.
	assert(!watcher_objects());
	assert(device_list() == device1.Get() && g_release_pending.load() && g_release_device.Get() == device1.Get());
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
	assert(watcher_get().watch_thread == nullptr);
	assert(cal_said_since(mark, "Frame Warp device: the card has not finished with this device's work; nothing is let go of on this release"));
	assert(g_release_pending.load() && g_release_device.Get() == device1.Get());
	{
		const LayerObjects layer = layer_get();
		assert(layer.queue != nullptr && layer.fence != nullptr);
		assert(layer.list != nullptr && layer.allocator != nullptr && layer.own != nullptr);
	}
	{
		const DepthCopies depths = depth_get();
		for (int i = 0; i < 3; i++)
			assert(depths.depth[i] != nullptr);
		assert(depths.like[0] == 64 && depths.like[1] == 36 && depths.like[2] == static_cast<uint64_t>(DXGI_FORMAT_R32_FLOAT));
		assert(depths.tag.texture == tagged.Get() && depths.tag.state == static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_WRITE));
		assert(depths.tag.size[0] == 64 && depths.tag.size[1] == 36);
	}
	assert(!g_retired.empty() && g_retired.back().second != nullptr);
	assert(frame_for(0).depth == 0 && frame_for(1).depth == 1 && frame_for(2).depth == 2);
	{
		const WatcherObjects watcher = watcher_get();
		assert(watcher.list != nullptr && watcher.fence != nullptr && watcher.gate != nullptr);
	}
	for (int i = 0; i < 4; i++)
	{
		const Own *own = watcher_own(i);
		assert(own->views != nullptr && own->buffer != nullptr && own->allocator != nullptr && own->map != nullptr);
	}
	assert(!watcher_objects());
	assert(g_release_pending.load() && g_release_device.Get() == device1.Get());

	puts("  device lifecycle 4c: the retry reaped the thread and joined the watcher, the drain failed and stayed pending");

	// The wait succeeds now: the release finishes, lets go of everything, and leaves the clean state behind.
	g_test_wait_fail.store(false);
	mark = test_lines.size();
	assert(release_device_objects(device1.Get()));
	assert(cal_said_since(mark, "Frame Warp device: let go of the objects made on this device (own objects, passes, bridge, smear, hold, plain fence, layer thread and its objects, depth copies, bare HUD, HUD look, calibration)"));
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
	device_card_set(device2.Get());
	*device_list_slot() = device2.Get();
	*device_game_slot() = device2.Get();
	g_over_test_colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 36, D3D12_RESOURCE_FLAG_NONE);
	assert(g_over_test_colour != nullptr && lifecycle_on(g_over_test_colour.Get(), device2.Get()));
	g_over_test_colour->SetName(L"lifecycle test colour");
	puts("  device lifecycle 5b: test colour made on device 2, making own objects");
	assert(watcher_objects());
	puts("  device lifecycle 5c: own objects made on device 2, making passes");
	assert(pass_objects());
	puts("  device lifecycle 5d: passes made on device 2");
	assert(pass_build_state() == PassBuildState::Ready);
	{
		const WatcherObjects watcher = watcher_get();
		assert(watcher.list != nullptr && lifecycle_on(watcher.list, device2.Get()) && watcher.inside != nullptr);
		assert(watcher.fence != nullptr && lifecycle_on(watcher.fence, device2.Get()));
		assert(watcher.gate != nullptr && lifecycle_on(watcher.gate, device2.Get()));
		assert(watcher.done != nullptr && watcher.sent_event != nullptr && watcher.watch_thread != nullptr);
	}
	for (int i = 0; i < 4; i++)
	{
		Own *own = watcher_own(i);
		assert(own->views != nullptr && lifecycle_on(own->views.Get(), device2.Get()));
		assert(own->buffer != nullptr && lifecycle_on(own->buffer.Get(), device2.Get()));
		assert(own->allocator != nullptr && lifecycle_on(own->allocator.Get(), device2.Get()));
		assert(own->map != nullptr && own->sent == 0);
	}
	for (int i = 0; i < 12; i++)
		assert(lifecycle_pass_on(device2.Get(), i));
	assert(device_list() == device2.Get() && device_game() == device2.Get() && device_card() == device2.Get());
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
	{
		const LayerObjects layer = layer_get();
		assert(layer.list != nullptr && lifecycle_on(layer.list, device2.Get()));
		assert(layer.allocator != nullptr && lifecycle_on(layer.allocator, device2.Get()));
		assert(layer.own != nullptr && lifecycle_on(layer.own->buffer.Get(), device2.Get()) && layer.own->map != nullptr && layer.own->extra);
		assert(layer.inside != nullptr);
		assert(layer.queue != nullptr && lifecycle_on(layer.queue, device2.Get()));
		assert(layer.fence != nullptr && lifecycle_on(layer.fence, device2.Get()));
		assert(layer.tried);
	}
	HANDLE thread2 = nullptr;
	assert(DuplicateHandle(GetCurrentProcess(), g_over_thread, GetCurrentProcess(), &thread2, 0, FALSE, DUPLICATE_SAME_ACCESS));

	puts("  device lifecycle 5: device 2 made and the layer thread showing on it");

	// 6. A device the add-on does not know is named in the log and left alone.
	ID3D12Device *const list_before = device_list(), *const game_before = device_game(), *const device_before = device_card();
	const WatcherObjects watcher_before = watcher_get();
	mark = test_lines.size();
	assert(!release_device_objects(reinterpret_cast<ID3D12Device *>(static_cast<uintptr_t>(0x10))));
	assert(cal_said_since(mark, "a device was destroyed that the add-on does not know"));
	assert(device_list() == list_before && device_game() == game_before && device_card() == device_before);
	{
		const WatcherObjects watcher_after = watcher_get();
		assert(watcher_after.list == watcher_before.list && watcher_after.watch_thread == watcher_before.watch_thread && watcher_after.sent_event == watcher_before.sent_event && watcher_after.done == watcher_before.done);
		assert(watcher_after.fence != nullptr && watcher_after.gate != nullptr && lifecycle_pass(0).signature != nullptr && lifecycle_pass(11).signature != nullptr);
	}
	for (int i = 0; i < 4; i++)
		assert(watcher_own(i)->views != nullptr);
	assert(g_over_thread != nullptr && layer_get().queue != nullptr && g_over_test_chain.load() == chain2.Get());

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
	puts("PASS device lifecycle: own objects and pass heaps are made on WARP, a remake makes the heaps again, a half-made state is released, the layer's thread and its window and swap chain are stopped and released with the device and made again on a second device, a thread that has not left in time makes the release wait and stay pending without letting anything go of, an ended thread is reaped and a failed card drain still lets nothing go of, the game's depth copies are released with their record, the smear's old picture is retired through the host when its size changes, and an unknown device is left alone");
}
