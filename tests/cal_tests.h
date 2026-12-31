#pragma once
#include <d3d12sdklayers.h>
// Offline checks on D3D12 WARP for:
//   - the turn per mouse count measured from the picture (the luma pass, the fit, the ring and what is accepted),
//   - the rewritten software warp: a pure turn mapped in one step (no depth) and the bicubic resample.
// Nothing here runs the add-on's present path; the pieces are called the way it calls them.

struct CalGpu
{
	ComPtr<ID3D12Device> device;
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12Fence> fence;
	ComPtr<ID3D12CommandAllocator> alloc;
	ComPtr<ID3D12GraphicsCommandList> list;
	HANDLE done = nullptr;
	uint64_t tick = 0;

	CalGpu()
	{
		ComPtr<IDXGIFactory4> factory;
		ComPtr<IDXGIAdapter> adapter;
		assert(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
		assert(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))));
		assert(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
		D3D12_COMMAND_QUEUE_DESC q = {};
		assert(SUCCEEDED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))));
		assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
		assert(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
		assert(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))));
		done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		assert(done != nullptr);
	}
	~CalGpu()
	{
		if (done != nullptr)
			CloseHandle(done);
	}
	// Hands the recorded list to the card; the fence value it is done at.
	uint64_t submit()
	{
		const HRESULT closed = list->Close();
		if (FAILED(closed))
			printf("  command list close failed: 0x%08X\n", static_cast<unsigned>(closed)), fflush(stdout);
		assert(SUCCEEDED(closed));
		ID3D12CommandList *lists[] = {list.Get()};
		queue->ExecuteCommandLists(1, lists);
		assert(SUCCEEDED(queue->Signal(fence.Get(), ++tick)));
		return tick;
	}
	void wait(uint64_t value)
	{
		assert(SUCCEEDED(fence->SetEventOnCompletion(value, done)));
		assert(WaitForSingleObject(done, 120000) == WAIT_OBJECT_0);
	}
	void reset()
	{
		assert(SUCCEEDED(alloc->Reset()));
		assert(SUCCEEDED(list->Reset(alloc.Get(), nullptr)));
	}
	void finish()
	{
		wait(submit());
		reset();
	}
};

// `row_bytes` of each row of `rows` into `tex` (made by texture() in the rest state) through a staging buffer.
static void cal_upload(CalGpu &gpu, ID3D12Resource *tex, const void *rows, uint32_t row_bytes, uint32_t texels, uint32_t pitch, uint32_t height, DXGI_FORMAT format)
{
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_UPLOAD;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(pitch) * height;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> staging;
	assert(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging))));
	uint8_t *p = nullptr;
	assert(SUCCEEDED(staging->Map(0, nullptr, reinterpret_cast<void **>(&p))));
	for (uint32_t y = 0; y < height; y++)
		memcpy(p + static_cast<size_t>(y) * pitch, static_cast<const uint8_t *>(rows) + static_cast<size_t>(y) * row_bytes, row_bytes);
	staging->Unmap(0, nullptr);
	D3D12_RESOURCE_BARRIER barrier = transition(tex, REST, D3D12_RESOURCE_STATE_COPY_DEST);
	gpu.list->ResourceBarrier(1, &barrier);
	D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
	to.pResource = tex;
	to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	to.SubresourceIndex = 0;
	from.pResource = staging.Get();
	from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	from.PlacedFootprint = {0, {format, texels, height, 1, pitch}};
	gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	barrier = transition(tex, D3D12_RESOURCE_STATE_COPY_DEST, REST);
	gpu.list->ResourceBarrier(1, &barrier);
	gpu.finish();
}

// --- The parts of the measurement on their own ---------------------------------

static void test_cal_parts()
{
	// Normalising: a flat grid has nothing to match.
	float grid[CAL_CELLS], out[CAL_CELLS];
	for (uint32_t i = 0; i < CAL_CELLS; i++)
		grid[i] = 0.4f;
	assert(!cal_normalise(grid, out));
	for (uint32_t y = 0; y < CAL_GY; y++)
		for (uint32_t x = 0; x < CAL_GX; x++)
			grid[y * CAL_GX + x] = static_cast<float>(0.3 + 0.2 * std::sin(x * 0.2) * std::cos(y * 0.15));
	assert(cal_normalise(grid, out));
	double mean = 0, spread = 0;
	for (uint32_t i = 0; i < CAL_CELLS; i++)
		mean += out[i];
	mean /= CAL_CELLS;
	for (uint32_t i = 0; i < CAL_CELLS; i++)
		spread += (out[i] - mean) * (out[i] - mean);
	spread = std::sqrt(spread / CAL_CELLS);
	assert(std::fabs(mean) < 1e-4 && std::fabs(spread - 1.0) < 1e-3);

	// A turn of nothing, a pair with no mouse counts, a flat picture and the same picture twice give nothing.
	const double counts[2] = {40, -15};
	assert(cal_turn_of(grid, grid, counts, 90.0f, 320, 180) == 0.0);  // (no turn explains it better than none)
	const double none[2] = {0, 0};
	assert(cal_turn_of(grid, grid, none, 90.0f, 320, 180) == 0.0);
	float flat[CAL_CELLS];
	for (uint32_t i = 0; i < CAL_CELLS; i++)
		flat[i] = 0.5f;
	assert(cal_turn_of(flat, flat, counts, 90.0f, 320, 180) == 0.0);

	// The ring: nothing until it is full; then the weighted middle when the middle half is tight.
	g_cal.est_have = 0;
	g_cal.est_at = 0;
	const double want = 0.035;
	for (int i = 0; i < CAL_MANY; i++)  // (the CAL_MANY values that fill it: still nothing)
		assert(cal_ring(want * (1.0 + 0.004 * std::sin(i * 1.7)),  // (within 0.4% of the truth)
			400.0 + 200.0 * (i % 10) + (i % 7 == 0 ? 2000.0 : 0.0)) == 0.0);
	double low = 0, high = 0;
	const double got = cal_ring(want * 1.004, 1000.0, &low, &high);
	printf("  ring full: p25 %.5f middle %.5f p75 %.5f (want %.5f)\n", low, got, high, want);
	fflush(stdout);
	assert(std::fabs(got - want) < 0.0002 && high - low < 0.3 * want);
	// One wild value of little weight does not move it.
	assert(std::fabs(cal_ring(0.5, 50.0, &low, &high) - want) < 0.0002 && high - low < 0.3 * want);
	// Two camps far apart: no middle to trust.
	g_cal.est_have = 0;
	g_cal.est_at = 0;
	double camp = 0;
	for (int i = 0; i <= CAL_MANY; i++)
		camp = cal_ring(i < CAL_MANY * 3 / 5 ? 0.02 : 0.05, 1000.0);
	assert(camp == 0.0);
	// A ring of zeros has no middle above zero: refused.
	g_cal.est_have = 0;
	g_cal.est_at = 0;
	double zero = 0;
	for (int i = 0; i <= CAL_MANY; i++)
		zero = cal_ring(0.0, 1000.0);
	assert(zero == 0.0);
	g_cal.est_have = 0;
	g_cal.est_at = 0;
	puts("PASS turn-per-count parts: normalising, refusals, weighted middle of the ring and its spread checks");
}

// --- The measurement from two pictures -----------------------------------------

// A fixed scene over the directions a camera can look: brightness from the two angles (around the rest camera's
// up, and above its horizon). Features of about 15 to 40 degrees: a turn of a degree or two moves them a few cells.
static double cal_scene(double x, double y, double z)
{
	// (World: x right, y forward, z up: the rest camera looks along -y, so its right is +x and its up is +z.)
	const double az = std::atan2(x, -y), el = std::asin(std::clamp(z / std::sqrt(x * x + y * y + z * z), -1.0, 1.0));
	double v = 0.5;
	v += 0.16 * std::sin(7.0 * az + 0.4) * std::cos(4.0 * el + 0.2);
	v += 0.14 * std::sin(11.0 * az - 1.1) * std::sin(6.0 * el + 0.7);
	v += 0.11 * std::sin(15.0 * az + 2.0 + 3.0 * el);
	v += 0.09 * std::cos(5.0 * az - 0.3) * std::sin(9.0 * el - 0.9);
	v += 0.07 * std::sin(22.0 * az + 0.5 * el + 1.3);
	return std::clamp(v, 0.0, 1.0);
}

// A picture 320 by 180 as seen by `camera` (in the axes of the fallback: x right, z up, looking towards -y at
// rest) with the clip matrix of the fallback at vertical FOV 90 degrees (clip[5] = 1, focal 90 pixels).
static void cal_picture(std::vector<uint8_t> &rgba, uint32_t width, uint32_t height, const Axes &camera)
{
	const double focal = 0.5 * width * (double(height) / width);  // 0.5 * height, square pixels (clip[5] = 1)
	rgba.resize(static_cast<size_t>(width) * height * 4);
	for (uint32_t y = 0; y < height; y++)
		for (uint32_t x = 0; x < width; x++)
		{
			const double nx = (x + 0.5) / width * 2.0 - 1.0, ny = 1.0 - (y + 0.5) / height * 2.0;
			// (View ray: right = ndc.x * width / (2 focal), up = ndc.y * height / (2 focal), forward = 1.)
			const double vx = nx * 0.5 * width / focal, vy = ny * 0.5 * height / focal, vz = 1.0;
			const double wx = vx * camera.right.x + vy * camera.up.x + vz * camera.fwd.x;
			const double wy = vx * camera.right.y + vy * camera.up.y + vz * camera.fwd.y;
			const double wz = vx * camera.right.z + vy * camera.up.z + vz * camera.fwd.z;
			const uint8_t value = static_cast<uint8_t>(std::lround(cal_scene(wx, wy, wz) * 255.0));
			uint8_t *const p = &rgba[(static_cast<size_t>(y) * width + x) * 4];
			p[0] = p[1] = p[2] = value;
			p[3] = 255;
		}
}

#if 0  // (The old one-frame-pair test; superseded by the multi-frame baseline test below.)
static void test_cal_from_picture()
{
	CalGpu gpu;
	*device_list_slot() = gpu.device;
	device_card_set(gpu.device.Get());
	*watcher_fence_slot() = gpu.fence;
	cal_forget_all();

	const uint32_t W = 320, H = 180;
	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	// Counts (right 40, up 15: down is positive for the mouse, so the view rises) at a true turn of 0.04 degrees a count.
	const double truth = 0.04, deg = 3.14159265358979323846 / 180.0;
	const double counts[2] = {40, -15};
	const float focal = 0.5f * H;  // (clip[5] = 1)
	// A picture as the camera sees it after mouse counts (right, up) at that true turn.
	const auto picture = [&](double right, double up) {
		std::vector<uint8_t> rgba;
		cal_picture(rgba, W, H, turned(rest, truth * deg * right, -truth * deg * up));
		ComPtr<ID3D12Resource> tex = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(tex != nullptr);
		cal_upload(gpu, tex.Get(), rgba.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		return tex;
	};
	// One present: capture the picture with those counts at the mouse, hand the list over, wait, poll.
	const auto send_frame = [&](ID3D12Resource *tex, const double press[2], uint64_t index) {
		const int slot = cal_capture(gpu.list.Get(), tex, W, H, press, focal, index);
		assert(slot >= 0);
		const uint64_t at = gpu.submit();
		cal_signalled(slot, at);
		gpu.wait(at);
		gpu.reset();
		cal_poll();
	};
	const double later[2] = {0, 0};
	ComPtr<ID3D12Resource> a = picture(0, 0), b = picture(counts[0], counts[1]);

	// Frame 100 being presented with those counts at the mouse, then frame 101 (drawn from the camera those counts
	// turned to): read back the way the add-on does it.
	send_frame(a.Get(), counts, 100);
	assert(g_cal.pairs == 0 && g_cal.prev_have && g_cal.prev_index == 100);
	send_frame(b.Get(), later, 101);
	assert(g_cal.pairs == 1 && g_cal.rejected == 0 && g_cal.est_have == 1);
	const double measured = g_cal.est[0];
	printf("  measured %.5f degrees per count for a 1.6 by 0.6 degree turn, truth %.5f (%.2f%% off)\n", measured, truth, (measured / truth - 1.0) * 100.0);
	fflush(stdout);
	// (A turn this large at a 90 degree field of view is a little past where rays move in step with the angle, and
	// the fit reads small by a few percent; it errs on the side of not running ahead of the game.)
	assert(measured > 0.90 * truth && measured < 1.03 * truth);
	// The menu's value is not moved by one pair (the ring takes many).
	assert(std::fabs(g_generic_turn.load() - 0.03f) < 1e-6f);

	// A cut (a frame out of order) is not paired; the pair after it is.
	send_frame(a.Get(), counts, 105);
	assert(g_cal.pairs == 1 && g_cal.rejected == 0);
	send_frame(b.Get(), later, 106);
	assert(g_cal.pairs == 2 && g_cal.rejected == 0 && g_cal.est_have == 2);
	assert(std::fabs(g_cal.est[1] - measured) < 1e-3);

	// The same picture twice (no turn to see) and a pair with no mouse counts at the earlier present are refused.
	send_frame(b.Get(), counts, 107);
	assert(g_cal.pairs == 3 && g_cal.est_have == 2 && g_cal.rejected == 1);
	// A present with no counts at the mouse leaves the next frame nothing to be measured against, even though the
	// two pictures differ (frame 109 is the camera turned by counts again).
	ComPtr<ID3D12Resource> again = picture(2 * counts[0], 2 * counts[1]);
	send_frame(b.Get(), later, 108);  // (107 -> 108: b again, refused)
	send_frame(again.Get(), later, 109);
	assert(g_cal.pairs == 5 && g_cal.est_have == 2 && g_cal.rejected == 3);

	// A small turn (0.4 by 0.16 degrees), where rays and angles move together: the fit is within a couple of percent.
	ComPtr<ID3D12Resource> c = picture(10, -4), d = picture(20, -8);
	const double gentle[2] = {10, -4};
	send_frame(c.Get(), gentle, 200);
	send_frame(d.Get(), later, 201);
	assert(g_cal.pairs == 6 && g_cal.rejected == 3 && g_cal.est_have == 3);  // (200 jumps past 109, so only 200 -> 201 pairs)
	printf("  small turn (0.4 by 0.16 degrees): %.5f, truth %.5f (%.2f%% off)\n", g_cal.est[2], truth, (g_cal.est[2] / truth - 1.0) * 100.0);
	fflush(stdout);
	assert(std::fabs(g_cal.est[2] - truth) < 0.03 * truth);
	puts("PASS turn per mouse count measured from synthetic pictures on the card: pairs, cuts, a still frame and the fit");

	// (The captures are left on the calibration state; test_hud starts from its own device and does not use it.)
	g_cal.pending_n = 0;
	g_cal.prev_have = false;
	watcher_fence_slot()->Reset();
	device_list_slot()->Reset();
	device_card_set(nullptr);
}
#endif

// The multi-frame baseline calibration on synthetic 30 fps pictures: a turn per frame too small for a one-frame
// pair to see (6 by -1.2 counts, truth 0.045 degrees per count, about 0.28 degrees a frame), convergence from the
// menu's default, recovery from a guess twice the truth, refusals, and the small-turn fit.
static void test_cal_from_picture()
{
	CalGpu gpu;
	*device_list_slot() = gpu.device;
	device_card_set(gpu.device.Get());
	*watcher_fence_slot() = gpu.fence;
	cal_forget_all();
	g_generic_auto.store(true);
	g_generic_turn.store(0.03f);

	const uint32_t W = 320, H = 180;
	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	const double truth = 0.045, deg = 3.14159265358979323846 / 180.0;
	const float focal = 0.5f * H;  // (clip[5] = 1)
	double totals[2] = {};
	uint64_t clock_us = 1000000;

	// A picture as the camera sees it after the mouse totals (right, up) at the true turn.
	const auto make = [&](double right, double up) {
		std::vector<uint8_t> rgba;
		cal_picture(rgba, W, H, turned(rest, truth * deg * right, -truth * deg * up));
		ComPtr<ID3D12Resource> tex = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(tex != nullptr);
		cal_upload(gpu, tex.Get(), rgba.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		return tex;
	};
	// One present of `tex` (drawn from the current totals), then the mouse moves by `press` counts.
	const auto send = [&](ID3D12Resource *tex, const double press[2], uint64_t index) {
		const int slot = cal_capture(gpu.list.Get(), tex, W, H, totals, focal, index, clock_us);
		assert(slot >= 0);
		const uint64_t at = gpu.submit();
		cal_signalled(slot, at);
		gpu.wait(at);
		gpu.reset();
		totals[0] += press[0];
		totals[1] += press[1];
		clock_us += 33333;
		cal_poll();
	};
	const auto reset_window = [&]() {
		g_cal.win_n = g_cal.win_at = 0;
		g_cal.first_us = clock_us;
		g_cal.heartbeat_us = clock_us;
	};
	const double later[2] = {0, 0};

	// 1. A baseline chosen by mouse totals, not frame adjacency.
	const double counts[2] = {40, -15};
	ComPtr<ID3D12Resource> a = make(0, 0);
	send(a.Get(), counts, 100);  // (base 0, then mouse totals become counts)
	ComPtr<ID3D12Resource> b = make(totals[0], totals[1]);
	send(b.Get(), later, 101);   // (base counts, picture seen from counts)
	assert(g_cal.captures == 2 && g_cal.win_n == 2 && g_cal.pairs == 1 && g_cal.rejected == 0 && g_cal.est_have == 1);
	const double measured = g_cal.est[0];
	printf("  measured %.5f degrees per count from a 1.7 degree turn, truth %.5f (%.2f%% off)\n", measured, truth, (measured / truth - 1.0) * 100.0);
	fflush(stdout);
	assert(measured > 0.88 * truth && measured < 1.03 * truth);
	assert(!g_cal.good && std::fabs(g_generic_turn.load() - 0.03f) < 1e-6f);

	// 2. Mouse counts moved but the picture did not (a still frame or a cut): refused.
	reset_window();
	const int pairs_before = static_cast<int>(g_cal.pairs), est_before = g_cal.est_have;
	send(a.Get(), counts, 200);
	send(a.Get(), later, 201);
	assert(g_cal.pairs == pairs_before + 1 && g_cal.rejected == 1 && g_cal.est_have == est_before);

	// 3. A small turn (10 by -4 counts, about 0.5 by 0.2 degrees): measured within a few percent.
	reset_window();
	const double gentle[2] = {10, -4};
	totals[0] = totals[1] = 0;  // (a fresh run of the scene, so the pictures match these totals)
	reset_window();
	ComPtr<ID3D12Resource> c = make(0, 0);
	send(c.Get(), gentle, 300);
	ComPtr<ID3D12Resource> d = make(totals[0], totals[1]);
	send(d.Get(), later, 301);
	assert(g_cal.win_n == 2 && g_cal.est_have == est_before + 1 && g_cal.rejected == 1);
	printf("  small turn: %.5f degrees per count, truth %.5f (%.2f%% off)\n", g_cal.est[(g_cal.est_at + CAL_MANY - 1) % CAL_MANY], truth,
		(g_cal.est[(g_cal.est_at + CAL_MANY - 1) % CAL_MANY] / truth - 1.0) * 100.0);
	fflush(stdout);
	assert(std::fabs(g_cal.est[(g_cal.est_at + CAL_MANY - 1) % CAL_MANY] - truth) < 0.04 * truth);

	// 4. Convergence from the menu's default at 30 fps with ordinary small turns.
	const auto run_30fps = [&](int frames, float start, double move_x, double move_y) {
		cal_forget_all();
		g_generic_turn.store(start);
		totals[0] = totals[1] = 0;
		clock_us = 5000000;
		const double step[2] = {move_x, move_y};
		int settled_at = -1, trusted_at = -1;
		double first_good = 0;
		for (int i = 0; i < frames; i++)
		{
			ComPtr<ID3D12Resource> pic = make(totals[0], totals[1]);
			send(pic.Get(), step, 1000 + static_cast<uint64_t>(i));
			if (g_cal.good && settled_at < 0)
			{
				settled_at = i;
				first_good = g_generic_turn.load();
			}
			if (i != settled_at && trusted_at < 0 && cal_trusted())
				trusted_at = i;
		}
		return std::tuple<int, double, int>(settled_at, first_good, trusted_at);
	};
	const auto normal = run_30fps(110, 0.03f, 6.0, -1.2);
	const float got = g_generic_turn.load();
	printf("  default %.3f -> %.5f after 110 frames at 30 fps (truth %.5f, %.2f%% off; ring settled at frame %d with %.5f, trusted from frame %d)\n",
		0.03, static_cast<double>(got), truth, (got / truth - 1.0) * 100.0, std::get<0>(normal), std::get<1>(normal), std::get<2>(normal));
	fflush(stdout);
	assert(g_cal.good && g_cal.est_have == CAL_MANY && std::get<0>(normal) >= 0 && std::get<0>(normal) < 80);
	assert(std::get<2>(normal) > std::get<0>(normal) && std::get<2>(normal) < std::get<0>(normal) + 6);
	assert(cal_trusted());
	assert(std::fabs(got - truth) < 0.03 * truth);

	// 5. Recovery from a guess twice the truth.
	const auto wrong = run_30fps(120, 0.09f, 6.0, -1.2);
	const float recovered = g_generic_turn.load();
	printf("  wrong guess %.3f -> %.5f after 120 frames at 30 fps (%.2f%% off; ring settled at frame %d with %.5f, trusted from frame %d)\n",
		0.09, static_cast<double>(recovered), (recovered / truth - 1.0) * 100.0, std::get<0>(wrong), std::get<1>(wrong), std::get<2>(wrong));
	fflush(stdout);
	assert(g_cal.good && std::get<0>(wrong) >= 0 && std::get<0>(wrong) < 90 && std::get<2>(wrong) >= 0);
	assert(cal_trusted());
	assert(std::fabs(recovered - truth) < 0.04 * truth);

	// 6. A game without Streamline presents every frame with the same index (0xFFFFFFFF): the pairing must not need
	//    the index to go up, or no pair is ever tried and the calibration (and the HUD hold that waits for it) never runs.
	cal_forget_all();
	g_generic_turn.store(0.03f);
	totals[0] = totals[1] = 0;
	clock_us = 5000000;
	const double steady[2] = {6.0, -1.2};
	int same_pairs = 0, same_est = 0;
	for (int i = 0; i < 110; i++)
	{
		ComPtr<ID3D12Resource> pic = make(totals[0], totals[1]);
		send(pic.Get(), steady, 0xFFFFFFFFull);
		if (i == 1)
		{
			same_pairs = static_cast<int>(g_cal.pairs);
			same_est = g_cal.est_have;
		}
	}
	const float same_got = g_generic_turn.load();
	printf("  same index on every frame: %d pair(s) tried, %d measurement(s) in the first 2 frames; %.3f -> %.5f after 110 frames (%.2f%% off, trusted %s)\n",
		same_pairs, same_est, 0.03, static_cast<double>(same_got), (same_got / truth - 1.0) * 100.0, cal_trusted() ? "yes" : "no");
	fflush(stdout);
	assert(same_pairs >= 1 && same_est >= 1);
	assert(g_cal.good && cal_trusted() && std::fabs(same_got - truth) < 0.03 * truth);

	puts("PASS multi-frame turn-per-count calibration: tiny 30 fps turns, refusals, convergence, recovery and a constant frame index");
	g_generic_turn.store(0.03f);
	g_cal.pending_n = 0;
	watcher_fence_slot()->Reset();
	device_list_slot()->Reset();
	device_card_set(nullptr);
}

// --- The rewritten software warp -------------------------------------------------

// Catmull-Rom on the 16 texels around `uv`, texels outside the picture repeating its edge, in the same arithmetic
// order as the shader's bicubic().
static void cal_bicubic(const double *tex, uint32_t W, uint32_t H, double u, double v, double out[4])
{
	u = std::clamp(u, 0.5 / W, 1.0 - 0.5 / W);
	v = std::clamp(v, 0.5 / H, 1.0 - 0.5 / H);
	const double p = u * W - 0.5, q = v * H - 0.5;
	const double cx = std::floor(p), cy = std::floor(q);
	const double fx = p - cx, fy = q - cy;
	const double fx2 = fx * fx, fx3 = fx2 * fx, fy2 = fy * fy, fy3 = fy2 * fy;
	const double wx[4] = {-0.5 * fx3 + fx2 - 0.5 * fx, 1.5 * fx3 - 2.5 * fx2 + 1.0, -1.5 * fx3 + 2.0 * fx2 + 0.5 * fx, 0.5 * fx3 - 0.5 * fx2};
	const double wy[4] = {-0.5 * fy3 + fy2 - 0.5 * fy, 1.5 * fy3 - 2.5 * fy2 + 1.0, -1.5 * fy3 + 2.0 * fy2 + 0.5 * fy, 0.5 * fy3 - 0.5 * fy2};
	const int bx = static_cast<int>(cx), by = static_cast<int>(cy);
	for (int c = 0; c < 4; c++)
		out[c] = 0;
	for (int j = 0; j < 4; j++)
	{
		const int y = std::clamp(by + j - 1, 0, static_cast<int>(H) - 1);
		for (int i = 0; i < 4; i++)
		{
			const int x = std::clamp(bx + i - 1, 0, static_cast<int>(W) - 1);
			for (int c = 0; c < 4; c++)
				out[c] += tex[(static_cast<size_t>(y) * W + x) * 4 + c] * wx[i] * wy[j];
		}
	}
}

// Runs the shader warp once on the WARP device: `colour` (RGBA8 W by H) seen by `from`, warped to `to` (same
// projection `clip`, cameras at one place), with the depth texture filled by `depth_value`. Returns the result as
// floats, 4 per pixel.
static std::vector<float> cal_run_warp(CalGpu &gpu, ShaderWarp &sw, const std::vector<uint8_t> &colour, uint32_t W, uint32_t H,
	const Axes &from, const Axes &to, const float clip[16], float depth_value, bool rotation_only)
{
	ComPtr<ID3D12Resource> picture = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
	ComPtr<ID3D12Resource> depth = texture(DXGI_FORMAT_R32_FLOAT, W, H, D3D12_RESOURCE_FLAG_NONE);
	ComPtr<ID3D12Resource> result = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(picture && depth && result);
	cal_upload(gpu, picture.Get(), colour.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	std::vector<float> d(static_cast<size_t>(W) * H, depth_value);
	cal_upload(gpu, depth.Get(), d.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R32_FLOAT);

	float view_from[16], view_to[16];
	world_to_view(from, view_from);
	world_to_view(to, view_to);
	WarpInputs in;
	in.colour = picture.Get();
	in.depth = depth.Get();
	in.output = result.Get();
	in.width = W;
	in.height = H;
	in.depthWidth = W;
	in.depthHeight = H;
	in.depthInverted = false;
	in.renderedWorldToView = view_from;
	in.renderedViewToClip = clip;
	in.targetWorldToView = view_to;
	in.targetViewToClip = clip;
	in.rotationOnly = rotation_only;

	D3D12_RESOURCE_BARRIER barrier = transition(result.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	gpu.list->ResourceBarrier(1, &barrier);
	const bool ok = sw.evaluate(gpu.list.Get(), in);
	assert(ok);
	barrier = transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	gpu.list->ResourceBarrier(1, &barrier);

	const uint32_t pitch = W * 16;  // (multiple of 256 for the sizes used here)
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(pitch) * H;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	assert(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
	D3D12_TEXTURE_COPY_LOCATION tex = {}, buf = {};
	tex.pResource = result.Get();
	tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	tex.SubresourceIndex = 0;
	buf.pResource = readback.Get();
	buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	buf.PlacedFootprint = {0, {DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, 1, pitch}};
	gpu.list->CopyTextureRegion(&buf, 0, 0, 0, &tex, nullptr);
	gpu.finish();

	void *mapped = nullptr;
	assert(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
	const float *const p = static_cast<const float *>(mapped);
	std::vector<float> out(static_cast<size_t>(W) * H * 4);
	for (uint32_t y = 0; y < H; y++)
		memcpy(&out[static_cast<size_t>(y) * W * 4], reinterpret_cast<const uint8_t *>(p) + static_cast<size_t>(y) * pitch, W * 16);
	readback->Unmap(0, nullptr);
	return out;
}

// Runs the shader warp once on the WARP device with the cameras and the depth texture given in full: `colour`
// (RGBA8 W by H) seen by the camera `view_from`/`clip_from`, warped to the camera `view_to`/`clip_to`. `depth`
// holds one float per pixel; empty means no depth texture at all. Returns the result as floats, 4 per pixel (empty
// when evaluate refused); `ok` receives what evaluate returned.
static std::vector<float> cal_run_warp_views(CalGpu &gpu, ShaderWarp &sw, const std::vector<uint8_t> &colour, uint32_t W, uint32_t H,
	const float view_from[16], const float clip_from[16], const float view_to[16], const float clip_to[16],
	const std::vector<float> &depth, bool rotation_only, bool &ok)
{
	ComPtr<ID3D12Resource> picture = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
	ComPtr<ID3D12Resource> depth_texture;
	if (!depth.empty())
	{
		depth_texture = texture(DXGI_FORMAT_R32_FLOAT, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(depth_texture);
		cal_upload(gpu, depth_texture.Get(), depth.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R32_FLOAT);
	}
	ComPtr<ID3D12Resource> result = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(picture && result);
	cal_upload(gpu, picture.Get(), colour.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);

	WarpInputs in;
	in.colour = picture.Get();
	in.depth = depth_texture.Get();
	in.output = result.Get();
	in.width = W;
	in.height = H;
	in.depthWidth = W;
	in.depthHeight = H;
	in.depthInverted = false;
	in.renderedWorldToView = view_from;
	in.renderedViewToClip = clip_from;
	in.targetWorldToView = view_to;
	in.targetViewToClip = clip_to;
	in.rotationOnly = rotation_only;

	D3D12_RESOURCE_BARRIER barrier = transition(result.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	gpu.list->ResourceBarrier(1, &barrier);
	ok = sw.evaluate(gpu.list.Get(), in);
	if (!ok)
	{
		// (The list still holds the result texture: let the card finish with it before it is released.)
		gpu.finish();
		return {};
	}
	barrier = transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	gpu.list->ResourceBarrier(1, &barrier);

	const uint32_t pitch = W * 16;  // (multiple of 256 for the sizes used here)
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(pitch) * H;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	assert(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
	D3D12_TEXTURE_COPY_LOCATION tex = {}, buf = {};
	tex.pResource = result.Get();
	tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	tex.SubresourceIndex = 0;
	buf.pResource = readback.Get();
	buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	buf.PlacedFootprint = {0, {DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, 1, pitch}};
	gpu.list->CopyTextureRegion(&buf, 0, 0, 0, &tex, nullptr);
	gpu.finish();

	void *mapped = nullptr;
	assert(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
	const float *const p = static_cast<const float *>(mapped);
	std::vector<float> out(static_cast<size_t>(W) * H * 4);
	for (uint32_t y = 0; y < H; y++)
		memcpy(&out[static_cast<size_t>(y) * W * 4], reinterpret_cast<const uint8_t *>(p) + static_cast<size_t>(y) * pitch, W * 16);
	readback->Unmap(0, nullptr);
	return out;
}

static void test_shader_warp()
{
	CalGpu gpu;
	device_card_set(gpu.device.Get());
	ShaderWarp sw;
	const bool ready = sw.init(gpu.device.Get(), L"");
	if (!ready)
		printf("  shader warp init failed: %s\n", sw.status().c_str());
	fflush(stdout);
	assert(ready);

	const uint32_t W = 64, H = 36;
	const Axes rendered = {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
	const float f = 1.5f, near_z = 0.1f, far_z = 100.0f;
	float clip[16] = {};
	clip[0] = f * static_cast<float>(H) / W;
	clip[5] = f;
	clip[10] = far_z / (far_z - near_z);
	clip[11] = 1.0f;
	clip[14] = -near_z * far_z / (far_z - near_z);

	// The picture: R is the pixel's x position, G its y position, B a pattern with more in it than a bilinear
	// resample keeps, A one. Kept as floats too (the 8-bit values the card sees), for the reference resample.
	std::vector<uint8_t> colour(static_cast<size_t>(W) * H * 4);
	std::vector<double> tex(static_cast<size_t>(W) * H * 4);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const double v[4] = {(x + 0.5) / W, (y + 0.5) / H, 0.5 + 0.45 * std::sin(x * 0.83 + y * 1.71), 1.0};
			for (int c = 0; c < 4; c++)
			{
				const uint8_t b = static_cast<uint8_t>(std::lround(std::clamp(v[c], 0.0, 1.0) * 255.0));
				colour[(static_cast<size_t>(y) * W + x) * 4 + c] = b;
				tex[(static_cast<size_t>(y) * W + x) * 4 + c] = b / 255.0;
			}
		}

	// What each pixel of the target camera should show when the warp reaches it: the direction it looks in is the
	// direction the rendered camera sees at `uv` (clamped to the middle of the edge texels, so the bicubic footprint
	// stays in the picture). Directions outside the rendered picture are holes: see `check` below.
	const auto expected = [&](const Axes &target, uint32_t x, uint32_t y, double out[4]) {
		const double nx = (x + 0.5) / W * 2.0 - 1.0, ny = 1.0 - (y + 0.5) / H * 2.0;
		const double vx = nx / clip[0], vy = ny / clip[5], vz = 1.0;
		const double wx = vx * target.right.x + vy * target.up.x + vz * target.fwd.x;
		const double wy = vx * target.right.y + vy * target.up.y + vz * target.fwd.y;
		const double wz = vx * target.right.z + vy * target.up.z + vz * target.fwd.z;
		const double rx = wx * rendered.right.x + wy * rendered.right.y + wz * rendered.right.z;
		const double ry = wx * rendered.up.x + wy * rendered.up.y + wz * rendered.up.z;
		const double rz = wx * rendered.fwd.x + wy * rendered.fwd.y + wz * rendered.fwd.z;
		assert(rz > 0);
		const double sx = rx * clip[0] / rz, sy = ry * clip[5] / rz;
		cal_bicubic(tex.data(), W, H, sx * 0.5 + 0.5, 0.5 - sy * 0.5, out);
	};

	const double deg = 3.14159265358979323846 / 180.0;
	const Axes target = turned(rendered, 2.0 * deg, 0.7 * deg);
	// (A pure turn, no depth read: depth is set to something wrong on purpose to show it is not used.)
	const std::vector<float> turned_out = cal_run_warp(gpu, sw, colour, W, H, rendered, target, clip, 0.123f, true);

	// Where each pixel of the target camera looks in the rendered camera: outside the rendered picture it is a hole.
	const auto look = [&](uint32_t x, uint32_t y, double &u, double &v) {
		const double nx = (x + 0.5) / W * 2.0 - 1.0, ny = 1.0 - (y + 0.5) / H * 2.0;
		const double vx = nx / clip[0], vy = ny / clip[5], vz = 1.0;
		const double wx = vx * target.right.x + vy * target.up.x + vz * target.fwd.x;
		const double wy = vx * target.right.y + vy * target.up.y + vz * target.fwd.y;
		const double wz = vx * target.right.z + vy * target.up.z + vz * target.fwd.z;
		const double rx = wx * rendered.right.x + wy * rendered.right.y + wz * rendered.right.z;
		const double ry = wx * rendered.up.x + wy * rendered.up.y + wz * rendered.up.z;
		const double rz = wx * rendered.fwd.x + wy * rendered.fwd.y + wz * rendered.fwd.z;
		u = (rx * clip[0] / rz) * 0.5 + 0.5;
		v = 0.5 - (ry * clip[5] / rz) * 0.5;
	};
	const auto is_hole = [&](uint32_t x, uint32_t y) {
		double u, v;
		look(x, y, u, v);
		return u < 0 || u > 1 || v < 0 || v > 1;
	};
	uint32_t holes = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
			if (is_hole(x, y))
				holes++;
	// (The shader's dither probes reach max(1, W * 32 / 2160) pixels; rounded up here for the probe's own rounding.
	// A pixel farther than this from every hole can never fall back to its own pixel.)
	const double reach_px = std::max(1.0, W * 32.0 / 2160.0) + 1.0;
	std::vector<double> nearest(static_cast<size_t>(W) * H, 1e9);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
			if (!is_hole(x, y))
				for (uint32_t hy = 0; hy < H; hy++)
					for (uint32_t hx = 0; hx < W; hx++)
						if (is_hole(hx, hy))
							nearest[static_cast<size_t>(y) * W + x] = std::min(nearest[static_cast<size_t>(y) * W + x],
								std::hypot(static_cast<double>(hx) - x, static_cast<double>(hy) - y));
	// What the shader must give: a hole keeps the picture's own pixel at its own place (not the edge of the old
	// picture); a pixel next to a hole (within the reach) either does too (dithered fallback) or is the bicubic
	// resample; anything else is the resample. Returns the number of pixels that took the dithered fallback.
	auto check = [&](const std::vector<float> &out, const char *what) {
		double worst = 0, worst_hole = 0;
		int dithered = 0;
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				const float *const got = &out[(static_cast<size_t>(y) * W + x) * 4];
				const double *const own = &tex[(static_cast<size_t>(y) * W + x) * 4];
				if (is_hole(x, y))
				{
					for (int c = 0; c < 4; c++)
						worst_hole = std::max(worst_hole, static_cast<double>(std::fabs(got[c] - own[c])));
					continue;
				}
				double want[4];
				expected(target, x, y, want);
				double err = 0, err_own = 0;
				for (int c = 0; c < 4; c++)
				{
					err = std::max(err, static_cast<double>(std::fabs(got[c] - want[c])));
					err_own = std::max(err_own, static_cast<double>(std::fabs(got[c] - own[c])));
				}
				if (nearest[static_cast<size_t>(y) * W + x] > reach_px)
					worst = std::max(worst, err);
				else if (err_own < 1e-5)
					dithered++;
				else
					worst = std::max(worst, err);
			}
		printf("  shader warp, %s: worst error %.5f away from holes, %.5f on hole pixels; %d pixels next to a hole fell back to their own pixel\n",
			what, worst, worst_hole, dithered);
		fflush(stdout);
		assert(worst < 4e-3);
		assert(worst_hole < 4e-3);
		return dithered;
	};
	printf("  shader warp, pure turn: 2.0, 0.7 deg, %u pixels outside the old picture\n", holes);
	fflush(stdout);
	assert(holes > 20);
	// (The first run's seed is fixed, so of the pixels next to the hole something must fall back: the dither runs.)
	assert(check(turned_out, "pure turn") > 0);

	// The same turn through the depth loop (rotationOnly false) with a flat depth: the cameras stand at one place,
	// so every depth on the ray gives the same pixel; this shows the loop still runs and lands in the same place
	// (away from the holes, where both runs are the plain resample).
	const std::vector<float> loop_out = cal_run_warp(gpu, sw, colour, W, H, rendered, target, clip, 0.8f, false);
	check(loop_out, "pure turn through the depth loop");
	double apart = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
			if (!is_hole(x, y) && nearest[static_cast<size_t>(y) * W + x] > reach_px)
				for (int c = 0; c < 4; c++)
				{
					const size_t i = (static_cast<size_t>(y) * W + x) * 4 + c;
					apart = std::max(apart, static_cast<double>(std::fabs(loop_out[i] - turned_out[i])));
				}
	printf("  same turn through the depth loop, away from holes: worst difference %.5f\n", apart);
	assert(apart < 4e-3);

	// No turn at all: every pixel is itself (through the resample), and there are no holes to fall back on.
	const std::vector<float> still_out = cal_run_warp(gpu, sw, colour, W, H, rendered, rendered, clip, 0.5f, true);
	double still_worst = 0;
	for (size_t i = 0; i < still_out.size(); i++)
		still_worst = std::max(still_worst, static_cast<double>(std::fabs(still_out[i] - tex[i])));
	printf("  no turn: worst error %.5f\n", still_worst);
	assert(still_worst < 4e-3);

	device_card_set(nullptr);
	puts("PASS shader warp on WARP: one-step pure turn, bicubic resample against a CPU reference, holes keep their own pixel, dithered fallback next to holes, the depth loop still agrees");
}

static void test_shader_warp_translation()
{
	CalGpu gpu;
	device_card_set(gpu.device.Get());
	ShaderWarp sw;
	const bool ready = sw.init(gpu.device.Get(), L"");
	if (!ready)
		printf("  shader warp init failed: %s\n", sw.status().c_str());
	fflush(stdout);
	assert(ready);

	const uint32_t W = 64, H = 36;
	const Axes axes = {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
	const float f = 1.5f, near_z = 0.1f, far_z = 100.0f;
	float clip[16] = {};
	clip[0] = f * static_cast<float>(H) / W;
	clip[5] = f;
	clip[10] = far_z / (far_z - near_z);
	clip[11] = 1.0f;
	clip[14] = -near_z * far_z / (far_z - near_z);

	// The picture: R is the pixel's x position, G its y position, B a pattern with more in it than a bilinear
	// resample keeps, A one. Kept as floats too (the 8-bit values the card sees), for the reference resample.
	std::vector<uint8_t> colour(static_cast<size_t>(W) * H * 4);
	std::vector<double> tex(static_cast<size_t>(W) * H * 4);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const double v[4] = {(x + 0.5) / W, (y + 0.5) / H, 0.5 + 0.45 * std::sin(x * 0.83 + y * 1.71), 1.0};
			for (int c = 0; c < 4; c++)
			{
				const uint8_t b = static_cast<uint8_t>(std::lround(std::clamp(v[c], 0.0, 1.0) * 255.0));
				colour[(static_cast<size_t>(y) * W + x) * 4 + c] = b;
				tex[(static_cast<size_t>(y) * W + x) * 4 + c] = b / 255.0;
			}
		}

	const auto ndc_of = [&](uint32_t x, uint32_t y, double &nx, double &ny) {
		nx = (x + 0.5) / W * 2.0 - 1.0;
		ny = 1.0 - (y + 0.5) / H * 2.0;
	};
	// The world, in the rendered camera's view coordinates (it stands at the origin, axes right/up/forward):
	// a slanted plane at z = 3.0 - 0.35 x + 0.2 y. Each rendered pixel's depth is where its ray meets it.
	const double plane_d = 3.0, plane_x = -0.35, plane_y = 0.2;
	std::vector<float> depth(static_cast<size_t>(W) * H);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			double nx, ny;
			ndc_of(x, y, nx, ny);
			const double vx = nx / clip[0], vy = ny / clip[5];
			const double t = plane_d / (1.0 - plane_x * vx - plane_y * vy);
			depth[static_cast<size_t>(y) * W + x] = static_cast<float>(clip[10] + clip[14] / t);
		}

	// The rendered camera stands at the origin; the target camera is the same camera moved right, down and back
	// (0.25 right, 0.08 down, 0.15 back — a big step next to the 0.1 near plane: the first probe of the old depth
	// loop, a fixed target depth of 0.5, 0.2 in front of the camera, fell outside the rendered picture for almost
	// every pixel).
	const double from_at[3] = {0.0, 0.0, 0.0}, to_at[3] = {0.25, -0.08, -0.15};
	float view_from[16], view_to[16];
	world_to_view_at(axes, from_at, view_from);
	world_to_view_at(axes, to_at, view_to);

	// Where a target pixel's ray meets the plane, as rendered screen uv; false when the plane is behind a camera
	// or the meeting point lies outside the rendered picture.
	const auto seen_in_rendered = [&](uint32_t x, uint32_t y, double &u, double &v) {
		double nx, ny;
		ndc_of(x, y, nx, ny);
		const double dx = nx / clip[0], dy = ny / clip[5];
		const double t = (plane_d + plane_x * to_at[0] + plane_y * to_at[1] - to_at[2]) / (1.0 - plane_x * dx - plane_y * dy);
		const double px = to_at[0] + t * dx, py = to_at[1] + t * dy, pz = to_at[2] + t;
		if (t <= 0.0 || pz <= 1e-6)
			return false;
		u = (px / pz * clip[0]) * 0.5 + 0.5;
		v = 0.5 - (py / pz * clip[5]) * 0.5;
		return u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
	};

	// The shader's depth loop in double, with the same matrices the shader is given: nearest depth texel at each
	// probe, three steps from the depth at the pixel's own screen position, the same test for a hole on the last
	// step. True when it reaches the pixel; `u`/`v` are where it says the pixel's source is.
	float mats[32];
	Latewarp::buildMatrixBuffer(mats, view_to, clip, view_from, clip);
	const float *const M = mats, *const inverseM = mats + 16;
	const auto clip_mul = [](const float *m, double a, double b, double c, double d, double out[4]) {
		for (int j = 0; j < 4; j++)
			out[j] = a * m[j] + b * m[4 + j] + c * m[8 + j] + d * m[12 + j];
	};
	const auto reaches = [&](uint32_t x, uint32_t y, double &u, double &v) {
		double nx, ny;
		ndc_of(x, y, nx, ny);
		u = (x + 0.5) / W;
		v = (y + 0.5) / H;
		const auto depth_at = [&](double su, double sv) {
			const uint32_t px = std::min(static_cast<uint32_t>(su * W), W - 1), py = std::min(static_cast<uint32_t>(sv * H), H - 1);
			return static_cast<double>(depth[static_cast<size_t>(py) * W + px]);
		};
		double c0[4];
		clip_mul(inverseM, nx, ny, depth_at(u, v), 1.0, c0);
		if (c0[3] <= 1e-7)
			return false;
		double z = c0[2] / c0[3];
		for (int i = 0; i < 3; i++)
		{
			double cr[4];
			clip_mul(M, nx, ny, z, 1.0, cr);
			if (cr[3] <= 1e-7)
				return false;
			const double su = cr[0] / cr[3] * 0.5 + 0.5, sv = 0.5 - cr[1] / cr[3] * 0.5;
			u = su;
			v = sv;
			if (su < 0.0 || su > 1.0 || sv < 0.0 || sv > 1.0)
				return false;
			double ct[4];
			clip_mul(inverseM, su * 2.0 - 1.0, 1.0 - sv * 2.0, depth_at(su, sv), 1.0, ct);
			if (ct[3] <= 1e-7)
				return false;
			const double zt = ct[2] / ct[3];
			if (i == 2 && std::fabs(zt - z) > 0.02 * std::max(std::fabs(zt), std::fabs(z)) + 0.01)
				return false;
			z = zt;
		}
		return true;
	};

	// Which pixels the loop reaches, and whether the rendered picture really shows what they look at (the
	// geometric answer: the plane's meeting point with the pixel's ray, projected into the rendered camera).
	std::vector<uint8_t> hole(static_cast<size_t>(W) * H, 0);
	uint32_t reached = 0, reached_outside = 0, holes_outside = 0, holes_inside = 0, truth_pixels = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			double u, v, tu, tv;
			const bool r = reaches(x, y, u, v);
			const bool tr = seen_in_rendered(x, y, tu, tv);
			hole[static_cast<size_t>(y) * W + x] = r ? 0 : 1;
			if (r)
			{
				reached++;
				if (!tr)
					reached_outside++;
			}
			else
			{
				if (tr)
					holes_inside++;
				else
					holes_outside++;
			}
			if (r && tr)
				truth_pixels++;
		}
	uint32_t holes = 0;
	for (const uint8_t h : hole)
		holes += h;
	printf("  shader warp, translation: %u pixels reached (%u of them the old picture does not show), %u holes (%u truly outside the old picture, %u on a surface it shows)\n",
		reached, reached_outside, holes, holes_outside, holes_inside);
	fflush(stdout);
	// (A step this size must be followed nearly everywhere: the depth the loop starts from is the depth at the
	// pixel's own place, so the first probe no longer flies off. Before, 2250 of 2304 pixels were holes here.)
	assert(reached >= 2000 && truth_pixels >= 2000 && holes_inside == 0);

	bool ok = false;
	const std::vector<float> out = cal_run_warp_views(gpu, sw, colour, W, H, view_from, clip, view_to, clip, depth, false, ok);
	assert(ok && out.size() == static_cast<size_t>(W) * H * 4);

	// (The shader's dither probes reach max(1, W * 32 / 2160) pixels; rounded up here for the probe's own rounding.
	// A pixel farther than this from every hole can never fall back to its own pixel.)
	const double reach_px = std::max(1.0, W * 32.0 / 2160.0) + 1.0;
	std::vector<double> nearest(static_cast<size_t>(W) * H, 1e9);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
			if (!hole[static_cast<size_t>(y) * W + x])
				for (uint32_t hy = 0; hy < H; hy++)
					for (uint32_t hx = 0; hx < W; hx++)
						if (hole[static_cast<size_t>(hy) * W + hx])
							nearest[static_cast<size_t>(y) * W + x] = std::min(nearest[static_cast<size_t>(y) * W + x],
								std::hypot(static_cast<double>(hx) - x, static_cast<double>(hy) - y));

	// What the shader must give: a hole keeps its own pixel; a pixel next to a hole either does too (dithered
	// fallback) or is the bicubic resample at the place the loop lands; anything else is the resample. The depth
	// is read at the nearest texel, so the loop lands on the rendered surface a fraction of a texel off the exact
	// meeting point: the reference resample is taken at the loop's own landing place, which is checked against the
	// plane's geometry separately.
	double worst = 0, worst_hole = 0, worst_own_away = 0, worst_geometry_px = 0;
	int dithered = 0, away = 0, away_moved = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const float *const got = &out[(static_cast<size_t>(y) * W + x) * 4];
			const double *const own = &tex[(static_cast<size_t>(y) * W + x) * 4];
			if (hole[static_cast<size_t>(y) * W + x])
			{
				for (int c = 0; c < 4; c++)
					worst_hole = std::max(worst_hole, static_cast<double>(std::fabs(got[c] - own[c])));
				continue;
			}
			double u, v, tu, tv, want[4];
			assert(reaches(x, y, u, v));
			if (seen_in_rendered(x, y, tu, tv))
				worst_geometry_px = std::max(worst_geometry_px, std::max(std::fabs(u - tu) * W, std::fabs(v - tv) * H));
			cal_bicubic(tex.data(), W, H, u, v, want);
			double err = 0, err_own = 0, move = 0;
			for (int c = 0; c < 4; c++)
			{
				err = std::max(err, static_cast<double>(std::fabs(got[c] - want[c])));
				err_own = std::max(err_own, static_cast<double>(std::fabs(got[c] - own[c])));
				move = std::max(move, static_cast<double>(std::fabs(got[c] - own[c])));
			}
			if (nearest[static_cast<size_t>(y) * W + x] > reach_px)
			{
				worst = std::max(worst, err);
				worst_own_away = std::max(worst_own_away, err_own);
				away++;
				if (move > 0.02)
					away_moved++;
			}
			else if (err_own < 1e-5)
				dithered++;
			else
				worst = std::max(worst, err);
		}
	printf("  shader warp, translation: worst error %.5f away from holes, %.5f on hole pixels; the loop's landing place is within %.3f px of the plane's geometry; %d of %d pixels away from holes differ from their own pixel; %d pixels next to a hole fell back to their own pixel\n",
		worst, worst_hole, worst_geometry_px, away_moved, away, dithered);
	fflush(stdout);
	assert(worst < 4e-3);
	assert(worst_hole < 4e-3);
	assert(worst_geometry_px < 0.15);
	// (The translation really moved the picture: most pixels away from holes are not their own pixel, and many
	// differ a lot from it.)
	assert(away_moved > away * 3 / 4 && worst_own_away > 0.3);

	// A pure turn with no depth texture at all goes through the one-step path (flags.z reads no depth): the same
	// result as with a depth texture, and the shader warp accepts it. Without rotationOnly a missing depth is
	// refused.
	const double deg = 3.14159265358979323846 / 180.0;
	const Axes turned_to = turned(axes, 2.0 * deg, 0.7 * deg);
	float view_turned[16];
	world_to_view_at(turned_to, from_at, view_turned);
	bool ok_depth = false, ok_bare = false, ok_refused = false;
	const std::vector<float> turn_depth = cal_run_warp_views(gpu, sw, colour, W, H, view_from, clip, view_turned, clip, depth, true, ok_depth);
	const std::vector<float> turn_bare = cal_run_warp_views(gpu, sw, colour, W, H, view_from, clip, view_turned, clip, {}, true, ok_bare);
	const std::vector<float> refused = cal_run_warp_views(gpu, sw, colour, W, H, view_from, clip, view_turned, clip, {}, false, ok_refused);
	assert(ok_depth && ok_bare && !ok_refused && refused.empty());
	assert(turn_depth.size() == turn_bare.size() && turn_bare.size() == static_cast<size_t>(W) * H * 4);
	// (The two runs have different dither seeds, so a pixel next to a hole may fall back to its own pixel in one
	// and not the other: compared where neither took that fallback, the two are the same.)
	double apart = 0;
	uint32_t compared = 0;
	for (size_t i = 0; i < static_cast<size_t>(W) * H; i++)
	{
		bool own_a = true, own_b = true;
		for (int c = 0; c < 4; c++)
		{
			own_a = own_a && std::fabs(turn_depth[i * 4 + c] - tex[i * 4 + c]) < 1e-5;
			own_b = own_b && std::fabs(turn_bare[i * 4 + c] - tex[i * 4 + c]) < 1e-5;
		}
		if (own_a || own_b)
			continue;
		compared++;
		for (int c = 0; c < 4; c++)
			apart = std::max(apart, static_cast<double>(std::fabs(turn_depth[i * 4 + c] - turn_bare[i * 4 + c])));
	}
	printf("  pure turn with no depth texture at all: %u warped pixels compared, worst difference from the same turn with depth %.6f; without rotationOnly: refused\n", compared, apart);
	fflush(stdout);
	assert(compared > 1800);
	assert(apart < 1e-6);

	device_card_set(nullptr);
	puts("PASS shader warp on WARP, translation: a moved camera is followed through the depth loop (bicubic resample against the plane's geometry, holes keep their own pixel), and a pure turn runs with no depth texture at all");
}

// Debug layer messages stored on `device` (if it has an info queue): printed and cleared.
static void cal_show_messages(ID3D12Device *device)
{
	ComPtr<ID3D12InfoQueue> queue;
	if (device == nullptr || FAILED(device->QueryInterface(IID_PPV_ARGS(&queue))))
		return;
	const UINT64 count = queue->GetNumStoredMessages();
	for (UINT64 i = 0; i < count; i++)
	{
		SIZE_T size = 0;
		if (FAILED(queue->GetMessage(i, nullptr, &size)) || size == 0)
			continue;
		std::vector<uint8_t> room(size);
		D3D12_MESSAGE *const message = reinterpret_cast<D3D12_MESSAGE *>(room.data());
		if (SUCCEEDED(queue->GetMessage(i, message, &size)))
			printf("  debug layer [%d]: %s\n", static_cast<int>(message->Severity), message->pDescription);
	}
	fflush(stdout);
	queue->ClearStoredMessages();
}

// Raw bytes of an 8-bit texture of size W by H (rows of W * 4 bytes, the texture's own channel order), through a
// readback buffer on `gpu`'s list. The texture must be in a state a copy can read it from; the list is submitted
// and reset before this returns.
static std::vector<uint8_t> cal_read_bytes(CalGpu &gpu, ID3D12Resource *tex, DXGI_FORMAT format, uint32_t W, uint32_t H)
{
	const uint32_t pitch = W * 4;
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(pitch) * H;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	const HRESULT made = gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
	if (FAILED(made))
		printf("  readback texture could not be made: 0x%08X (device removed reason 0x%08X)\n", static_cast<unsigned>(made),
			static_cast<unsigned>(gpu.device->GetDeviceRemovedReason())), fflush(stdout);
	assert(SUCCEEDED(made));
	D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
	to.pResource = readback.Get();
	to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	to.PlacedFootprint = {0, {format, W, H, 1, pitch}};
	from.pResource = tex;
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	from.SubresourceIndex = 0;
	gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	gpu.finish();
	void *mapped = nullptr;
	assert(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
	std::vector<uint8_t> out(static_cast<size_t>(pitch) * H);
	memcpy(out.data(), mapped, out.size());
	readback->Unmap(0, nullptr);
	return out;
}

// The BGRA back buffer bridge, on WARP with the debug layer when it is there: a BGRA_UNORM and a BGRA_SRGB buffer
// are read into an RGBA picture (back_to_colour) and written back from it (put_on_back), texel for texel, the
// stored values unchanged (an sRGB buffer's sRGB-encoded bytes are not decoded on the way through).
static void test_bgra_back_buffer()
{
	CalGpu gpu;
	device_card_set(gpu.device.Get());
	*device_list_slot() = gpu.device.Get();
	if (!back_objects())
		printf("  back bridge objects could not be made\n"), fflush(stdout);
	assert(back_objects());

	cal_show_messages(gpu.device.Get());
	const uint32_t W = 64, H = 36;
	const uint32_t pitch = W * 4;
	// (Memory order of a BGRA buffer: B, G, R, A; every byte value pattern differs per channel and pixel.)
	std::vector<uint8_t> bytes(static_cast<size_t>(pitch) * H);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			uint8_t *const p = &bytes[static_cast<size_t>(y) * pitch + x * 4];
			p[0] = static_cast<uint8_t>((x * 37 + y * 11 + 5) & 255);
			p[1] = static_cast<uint8_t>((x * 13 + y * 29 + 67) & 255);
			p[2] = static_cast<uint8_t>((x * 7 + y * 53 + 129) & 255);
			p[3] = static_cast<uint8_t>((x * 3 + y * 5 + 191) & 255);
		}
	// The same texels as our RGBA picture holds them: R, G, B, A.
	std::vector<uint8_t> rgba(static_cast<size_t>(pitch) * H);
	for (size_t i = 0; i < static_cast<size_t>(W) * H; i++)
	{
		rgba[i * 4 + 0] = bytes[i * 4 + 2];
		rgba[i * 4 + 1] = bytes[i * 4 + 1];
		rgba[i * 4 + 2] = bytes[i * 4 + 0];
		rgba[i * 4 + 3] = bytes[i * 4 + 3];
	}

	const DXGI_FORMAT formats[2] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
	for (int which = 0; which < 2; which++)
	{
		const DXGI_FORMAT fmt = formats[which];
		const char *const name = which ? "B8G8R8A8_UNORM_SRGB" : "B8G8R8A8_UNORM";
		// (As a swap chain's buffer: a render target as well as a copy source and destination.)
		ComPtr<ID3D12Resource> back = texture(fmt, W, H, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
		assert(back);
		cal_upload(gpu, back.Get(), bytes.data(), pitch, W, pitch, H, fmt);  // (leaves it in REST)
		// (The buffer stands as the game leaves it at a present.)
		D3D12_RESOURCE_BARRIER barrier = transition(back.Get(), REST, D3D12_RESOURCE_STATE_PRESENT);
		gpu.list->ResourceBarrier(1, &barrier);
		gpu.finish();

		ComPtr<ID3D12Resource> colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		assert(colour);

		// Read the BGRA buffer into the RGBA picture, then the picture out to bytes.
		back_to_colour(gpu.list.Get(), back_get().views[0], colour.Get(), back.Get(), W, H, D3D12_RESOURCE_STATE_PRESENT);
		barrier = transition(colour.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gpu.list->ResourceBarrier(1, &barrier);
		cal_show_messages(gpu.device.Get());
		const std::vector<uint8_t> got_colour = cal_read_bytes(gpu, colour.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, W, H);
		uint32_t wrong_read = 0;
		for (size_t i = 0; i < rgba.size(); i++)
			if (got_colour[i] != rgba[i])
				wrong_read++;
		printf("  bridge read (%s): %u of %zu bytes differ from the buffer's texels as RGBA\n", name, wrong_read, rgba.size());
		fflush(stdout);
		assert(wrong_read == 0);

		// Write it back through put_on_back: the picture is in COPY_SOURCE and the buffer in RENDER_TARGET before,
		// the picture is in COPY_SOURCE again after (the debug layer would report a barrier the wrong way).
		barrier = transition(back.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
		gpu.list->ResourceBarrier(1, &barrier);
		put_on_back(gpu.list.Get(), static_cast<uint32_t>(which), colour.Get(), back.Get(), W, H, true);
		cal_show_messages(gpu.device.Get());
		barrier = transition(colour.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		gpu.list->ResourceBarrier(1, &barrier);
		barrier = transition(back.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gpu.list->ResourceBarrier(1, &barrier);
		const std::vector<uint8_t> got_back = cal_read_bytes(gpu, back.Get(), fmt, W, H);
		uint32_t wrong_write = 0;
		for (size_t i = 0; i < bytes.size(); i++)
			if (got_back[i] != bytes[i])
				wrong_write++;
		printf("  bridge write (%s): %u of %zu bytes differ from the picture (stored values, sRGB not decoded)\n", name, wrong_write, bytes.size());
		fflush(stdout);
		assert(wrong_write == 0);
	}

	// The plain copy into a back buffer that already has the picture's format is unchanged.
	{
		ComPtr<ID3D12Resource> back = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		ComPtr<ID3D12Resource> picture = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(back && picture);
		cal_upload(gpu, picture.Get(), rgba.data(), pitch, W, pitch, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		D3D12_RESOURCE_BARRIER barrier = transition(picture.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gpu.list->ResourceBarrier(1, &barrier);
		barrier = transition(back.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST);
		gpu.list->ResourceBarrier(1, &barrier);
		put_on_back(gpu.list.Get(), 0, picture.Get(), back.Get(), W, H, false);
		barrier = transition(picture.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		gpu.list->ResourceBarrier(1, &barrier);
		barrier = transition(back.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gpu.list->ResourceBarrier(1, &barrier);
		const std::vector<uint8_t> got = cal_read_bytes(gpu, back.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, W, H);
		assert(got == rgba);
	}

	back_forget();
	device_list_slot()->Reset();
	device_card_set(nullptr);
	puts("PASS BGRA back buffer bridge on WARP: a BGRA_UNORM and a BGRA_SRGB buffer are read into an RGBA picture and written back texel for texel, stored values unchanged");
}

// --- The measure's state between frames: a view that turns (a scope), settling, trust ------------------------

static void test_cal_state()
{
	// (The state is put back as it was: the checks after this one call the add-on with g_axis set.)
	const Axis was_axis[2] = {g_axis[0], g_axis[1]};
	const Checks was_checks[2] = {g_checks[0], g_checks[1]};
	const uint64_t was_samples[2] = {g_cal_samples[0], g_cal_samples[1]};
	const bool was_look = g_look_hooked;
	g_look_hooked = false;
	g_axis[0] = Axis{};
	g_axis[1] = Axis{};
	g_checks[0] = Checks{};
	g_checks[1] = Checks{};
	Axis &a = g_axis[0];
	const double rad = 57.29577951308232;

	// 1. Learn the rate at a field of view of 90: 0.0885 degrees a count, a whole turn each frame.
	const double base = 0.0885 / rad, scoped = 0.0523 / rad;
	for (int i = 0; i < 14; i++)
	{
		const double counts = i % 2 ? -200.0 : 200.0;
		measured(0, counts, base * counts, 90.0);
	}
	assert(a.known && std::fabs(a.per_count - base) < 1e-12);
	assert(a.fov == 90.0 && a.count == 14 && a.settle == 0 && a.bad == 0);
	const int trust_before = a.trust;
	assert(trust_before == 6);  // (six foretold frames after the window first agreed)
	assert(g_checks[0].missed == 0);

	// 2. The view narrows to 57 (a scope): the rate is guessed by the ratio of the views (0.0885 * 57 / 90, not the
	//    0.0523 the scope really turns), the window starts again, the axis settles for FOV_SETTLE samples and trust
	//    is kept and not cut while it settles.
	const uint64_t open_before = g_checks[0].open;
	measured(0, 150, scoped * 150, 57.0);
	assert(a.fov == 57.0 && a.settle == FOV_SETTLE - 1);
	assert(std::fabs(a.per_count - base * 57.0 / 90.0) < 1e-12);
	assert(a.count == 1 && a.said_count == 0 && a.bad == 0 && a.trust == trust_before);
	assert(g_checks[0].open == open_before + 1 && g_checks[0].missed == 0);
	for (int i = 1; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, scoped * counts, 57.0);
	}
	assert(a.settle == 0 && a.count == FOV_SETTLE && a.trust == trust_before && a.bad == 0);
	assert(g_checks[0].open == open_before + FOV_SETTLE && g_checks[0].missed == 0);
	//    The eight samples at the new view are enough for the window to agree on the scope's own rate.
	assert(a.known && std::fabs(a.per_count - scoped) < 1e-12);
	printf("  view 90 -> 57: first guess %.5f, measured %.5f (true %.5f) degrees a count after %d settling samples; trust kept at %d\n",
		base * 57.0 / 90.0 * rad, a.per_count * rad, 0.0523, FOV_SETTLE, a.trust);

	// 3. Settled: a frame at the scope's rate is foretold and trust rises one (to its most).
	for (int i = 0; i < 20; i++)
		measured(0, 150, scoped * 150, 57.0);
	assert(a.trust == TRUST_MOST && a.bad == 0);
	assert(g_checks[0].missed == 0);

	// 4. Trust is cut on two misses in a row, not on one, and a foretold frame clears the row.
	measured(0, 150, -scoped * 150, 57.0);
	assert(a.trust == TRUST_MOST && a.bad == 1);
	assert(g_checks[0].missed == 1);
	measured(0, 150, -scoped * 150, 57.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0);
	assert(g_checks[0].missed == 2);
	measured(0, 150, scoped * 150, 57.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT + 1 && a.bad == 0);
	measured(0, 150, -scoped * 150, 57.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT + 1 && a.bad == 1);
	measured(0, 150, scoped * 150, 57.0);
	assert(a.bad == 0 && a.trust == TRUST_MOST - TRUST_CUT + 2);
	assert(std::fabs(a.per_count - scoped) < 1e-12);

	// 5. A count too small to measure with is counted as missed, but neither cuts trust nor starts a row of misses.
	const int trust_tiny = a.trust;
	const uint64_t missed_before = g_checks[0].missed;
	for (int i = 0; i < 3; i++)
		measured(0, 3, -scoped * 60, 57.0);
	assert(a.trust == trust_tiny && a.bad == 0 && a.count == 15);
	assert(g_checks[0].missed == missed_before + 3);
	assert(std::fabs(a.per_count - scoped) < 1e-12);

	// 6. A change of the field of view under 2% is only followed: no new window, no settling.
	measured(0, 150, scoped * 150, 57.6);
	assert(a.fov == 57.6 && a.settle == 0 && a.count == 15 && a.bad == 0);
	assert(a.trust == trust_tiny + 1);
	assert(std::fabs(a.per_count - scoped) < 1e-12);

	// 7. Back to 90: a new guess by the ratio of the views (from the followed 57.6, not the measured 57) and a new settling.
	measured(0, 150, base * 150, 90.0);
	assert(a.fov == 90.0 && a.settle == FOV_SETTLE - 1 && a.count == 1 && a.said_count == 0);
	assert(a.trust == trust_tiny + 1);
	assert(std::fabs(a.per_count - scoped * 90.0 / 57.6) < 1e-12);

	// 7b. (P0-1) A view that settles is not cut by turns with no mouse counts: at full trust, a field of view change
	//     90 -> 57, four zero-count frames with a turn (trust kept, settle still counting), then FOV_SETTLE samples
	//     at the scope's rate (all open as settling; the window takes the scope's rate). Only once settled does
	//     a zero-count turn cut; a foretold frame raises trust one; a zero-count turn of 0.01 rad or less cuts nothing.
	{
		const Axis keep_a = a;
		const Checks keep_checks = g_checks[0];
		const uint64_t keep_samples = g_cal_samples[0];
		a = Axis{};
		g_checks[0] = Checks{};
		for (int i = 0; i < 32; i++)
			measured(0, i % 2 ? -200.0 : 200.0, base * (i % 2 ? -200.0 : 200.0), 90.0);
		assert(a.known && a.trust == TRUST_MOST && a.settle == 0 && std::fabs(a.per_count - base) < 1e-12);
		measured(0, 150, scoped * 150, 57.0);
		assert(a.fov == 57.0 && a.settle == FOV_SETTLE - 1 && a.trust == TRUST_MOST);
		for (int i = 0; i < 4; i++)
			measured(0, 0, -0.5, 57.0);
		assert(a.trust == TRUST_MOST && a.settle == FOV_SETTLE - 1 && a.bad == 0);
		const uint64_t open_settle = g_checks[0].open;
		for (int i = 1; i < FOV_SETTLE; i++)
		{
			const double counts = i % 2 ? -150.0 : 150.0;
			measured(0, counts, scoped * counts, 57.0);
		}
		assert(a.settle == 0 && a.trust == TRUST_MOST && a.bad == 0 && a.count == FOV_SETTLE);
		assert(g_checks[0].open == open_settle + FOV_SETTLE - 1 && g_checks[0].missed == 0);
		assert(a.known && std::fabs(a.per_count - scoped) < 1e-12 && a.said_count == 0);
		measured(0, 0, -0.5, 57.0);
		assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0);
		measured(0, 150, scoped * 150, 57.0);
		assert(a.trust == TRUST_MOST - TRUST_CUT + 1 && a.bad == 0);
		measured(0, 0, 0.005, 57.0);
		assert(a.trust == TRUST_MOST - TRUST_CUT + 1 && a.bad == 0);
		a = keep_a;
		g_checks[0] = keep_checks;
		g_cal_samples[0] = keep_samples;
	}

	// 8. A frame turned with no mouse count is not the mouse's: trust is cut, and the row of misses cleared. (The new
	//    view is first let settle, as P0-1 holds the cut back until then: FOV_SETTLE - 1 more open samples.)
	assert(a.said_count == 0);
	for (int i = 1; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, scoped * 90.0 / 57.6 * counts, 90.0);
	}
	assert(a.settle == 0 && a.trust == trust_tiny + 1 && a.bad == 0 && a.count == FOV_SETTLE && a.said_count == 0);
	measured(0, 0, -0.5, 90.0);
	assert(a.trust == std::max(0, trust_tiny + 1 - TRUST_CUT) && a.bad == 0);

	// 9. Short and long frames. A clean axis again at a field of view of 90: 32 foretold frames take trust to its most.
	const auto learn = [&]() {
		a = Axis{};
		g_checks[0] = Checks{};
		for (int i = 0; i < 32; i++)
			measured(0, i % 2 ? -200.0 : 200.0, base * (i % 2 ? -200.0 : 200.0), 90.0);
	};
	learn();
	assert(a.known && a.trust == TRUST_MOST && a.bad == 0 && std::fabs(a.per_count - base) < 1e-12);
	//    A fast turn the camera made 0.80 of, as Bright Memory: Infinite does on fast turns: short, left open, trust
	//    kept, not counted as a miss. All fifteen are short and the rate in use stays the base rate (v1.2): the
	//    window's middle turns to the short rate at the ninth sample (9 of 15 agree), but the fit ring (full at
	//    32 samples: 23 at the base rate and 9 short at the ninth sample, 17 and 15 at the fifteenth) still holds
	//    samples at the base rate, farther than 15% from the short middle, so the window does not vote. The fit
	//    alone is 0.94 at the ninth sample and 0.91 at the fifteenth, within RATE_CLOSE of one: the ring's
	//    agreement with the middle is what holds the vote back.
	for (int i = 0; i < 15; i++)
	{
		const double counts = i % 2 ? -200.0 : 200.0;
		measured(0, counts, 0.8 * base * counts, 90.0);
	}
	assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].short_of == 15 && g_checks[0].long_of == 0);
	assert(std::fabs(a.per_count - base) < 1e-12 && a.said_count == 32);
	//    Back at the base rate the frames are foretold again (not long), trust stays at its most, and the
	//    window's middle is the base rate once more (the short middle is still voted down until then): no change.
	const int long_before = static_cast<int>(g_checks[0].long_of);
	for (int i = 0; i < 9; i++)
		measured(0, 200, base * 200, 90.0);
	assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].long_of == long_before);
	assert(g_checks[0].short_of == 15 && std::fabs(a.per_count - base) < 1e-12 && a.said_count == 32);

	// 10. A frame the camera turned the opposite way, or not at all, is still a miss, and two in a row still cut trust.
	learn();
	measured(0, 150, -base * 150, 90.0);
	assert(a.trust == TRUST_MOST && a.bad == 1 && g_checks[0].missed == 1 && g_checks[0].short_of + g_checks[0].long_of == 0);
	measured(0, 150, -base * 150, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0 && g_checks[0].missed == 2);
	learn();
	measured(0, 150, 0.0, 90.0);
	measured(0, 150, 0.0, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0 && g_checks[0].missed == 2);

	// 11. Sway is left open as before. But a camera that turned both ways round the counts foretold (5 counts, the sway
	//     only) is not following the mouse: the fit is 0. Every frame of 6 counts or more within the sway band is then
	//     held against the mouse even if it turned the same way, short or long; two in a row cut trust.
	learn();
	const double band10 = 1.5 * base + 0.1 * base * 10.0;
	measured(0, 10, base * 10.0 + band10 + 0.5 * SWAY, 90.0);
	assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].open == 1 && g_checks[0].missed == 0 && g_checks[0].short_of == 0);
	a.said_count = a.said_next = 0;
	// (P0-3: only frames the window can measure feed the fit, so the ring is filled with 8 measurable sway frames of
	// 6 counts turning both ways round the counts foretold: counts 6, a turn of +-0.0015 rad, inside the sway band
	// (within + SWAY is 0.0120 rad, the foretold turn 0.0093 rad). Until the ring holds 8 samples the sway-band
	// guard does not fire; the eighth frame fills it, the fit is 0, and that frame is the first MISSED. A tiny
	// foretold frame (5 counts, not in the window) then clears the row of misses without feeding the ring.)
	for (int i = 0; i < 7; i++)
		measured(0, 6, i % 2 ? -0.0015 : 0.0015, 90.0);
	assert(a.bad == 0 && a.trust == TRUST_MOST && a.said_count == 7);
	measured(0, 6, -0.0015, 90.0);
	assert(a.bad == 1 && a.trust == TRUST_MOST && a.said_count == 8 && g_checks[0].missed == 1);
	measured(0, 5, base * 5.0, 90.0);
	assert(a.bad == 0 && a.trust == TRUST_MOST && a.count == 15 && std::fabs(a.per_count - base) < 1e-12 && a.said_count == 8);
	const int missed_ring = static_cast<int>(g_checks[0].missed);
	const uint64_t short_ring = g_checks[0].short_of, long_ring = g_checks[0].long_of, open_ring = g_checks[0].open;
	const double band6 = 1.5 * base + 0.1 * base * 6.0;
	// (Within the sway band on the short side: the turn is the foretold one less the band and half the sway, so the
	// frame is still the same way round as the counts foretold and open as to sway; the fit near 0 says it is not
	// the mouse. With the fit at 0 each of the two is MISSED and the second cuts 6 of trust.)
	for (int i = 0; i < 2; i++)
		measured(0, 6, base * 6.0 - band6 - 0.5 * SWAY, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0 && g_checks[0].missed == missed_ring + 2);
	assert(g_checks[0].short_of == short_ring && g_checks[0].long_of == long_ring && g_checks[0].open == open_ring);

	// 12. (P0-3, and P0-2 (b)) The defect B shape: a scope toggle 90 -> 57 -> 90 empties the fit ring; the frames
	//     of a settling view and tiny frames (counts under 6) no longer feed the fit. After the toggle to 90: one
	//     settling frame with counts -32 turning the other way (+0.8 deg) and seven more settle samples at the rate
	//     in use; three tiny opposite frames (counts -2, -3, -2, turns +0.8, +1.2, +0.6 deg; all well outside the
	//     sway band the other way); then twelve fast same-way frames at 0.38 x base (counts 10..84). said_count
	//     stays 0 through all the excluded frames; the fast frames are never MISSED, trust stays at its most, the
	//     fit takes them (said_count 1..12), and none is held against the mouse: the first two are inside the
	//     sway band and left open as to sway, the next ten are short. The window's middle turns to the fast rate
	//     at the ninth frame, but the fit is 0.38 there, away from one by more than RATE_CLOSE, so the window
	//     does not vote and the rate stays the base rate (0.38 is not far enough below SHORT_MOST for the steady
	//     takeover either). Two big opposite-sign frames after that are still MISSED; two in a row cut 6.
	learn();
	g_checks[0] = Checks{};
	// (At 57: the guess by the view ratio, settled on samples at that guess; back to 90 the guess is the base again.)
	measured(0, 150, base * 57.0 / 90.0 * 150, 57.0);
	for (int i = 1; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, base * 57.0 / 90.0 * counts, 57.0);
	}
	assert(a.fov == 57.0 && a.settle == 0 && a.known && std::fabs(a.per_count - base * 57.0 / 90.0) < 1e-12 && a.said_count == 0);
	// (The settling frame of the record: counts -32, camera +0.8 deg the other way.)
	measured(0, -32, 0.8 / rad, 90.0);
	assert(a.fov == 90.0 && a.settle == FOV_SETTLE - 1 && a.trust == TRUST_MOST && a.said_count == 0);
	for (int i = 1; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, base * counts, 90.0);
	}
	assert(a.settle == 0 && a.known && std::fabs(a.per_count - base) < 1e-12 && a.said_count == 0 && a.bad == 0 && a.trust == TRUST_MOST);
	measured(0, -2, 0.8 / rad, 90.0);
	measured(0, -3, 1.2 / rad, 90.0);
	measured(0, -2, 0.6 / rad, 90.0);
	assert(a.said_count == 0 && a.bad == 0 && a.trust == TRUST_MOST && g_checks[0].missed == 3 && a.count == FOV_SETTLE);
	const uint64_t missed_b = g_checks[0].missed, short_b = g_checks[0].short_of, long_b = g_checks[0].long_of, open_b = g_checks[0].open;
	const double fast_counts[12] = {10, 12, 15, 19, 24, 30, 37, 45, 54, 64, 74, 84};
	for (int i = 0; i < 12; i++)
	{
		measured(0, fast_counts[i], 0.38 * base * fast_counts[i], 90.0);
		assert(a.said_count == i + 1);
		assert(a.bad == 0 && a.trust == TRUST_MOST && g_checks[0].missed == missed_b && g_checks[0].long_of == long_b);
		assert(std::fabs(a.per_count - base) < 1e-12);
	}
	assert(a.said_count == 12 && g_checks[0].short_of == short_b + 10 && g_checks[0].open == open_b + 2 && g_checks[0].missed == missed_b);
	assert(a.count == 15 && std::fabs(a.per_count - base) < 1e-12);
	assert(a.trust == TRUST_MOST && a.bad == 0);
	for (int i = 0; i < 2; i++)
		measured(0, 60, -base * 60, 90.0);
	assert(a.said_count == 14 && a.bad == 0 && a.trust == TRUST_MOST - TRUST_CUT && g_checks[0].missed == missed_b + 2);
	puts("PASS calibration state: a view change starts the window again and settles (8 samples open, trust kept, no cut from turns with no counts while settling), the scope rate is measured again, two misses in a row cut trust, a small count never does, a change under 2% only follows, a turn short or long of what the counts foretold is left open unless the camera is not following the mouse, settling and tiny frames no longer feed the fit, and a steady fast stretch at 0.38 x base is left open with no trust lost");

	g_axis[0] = was_axis[0];
	g_axis[1] = was_axis[1];
	g_checks[0] = was_checks[0];
	g_checks[1] = was_checks[1];
	g_cal_samples[0] = was_samples[0];
	g_cal_samples[1] = was_samples[1];
	g_look_hooked = was_look;
}


// --- v1.0: a steady new rate takes over the window ---------------------------------------------

// True when any line the add-on said since `from` holds `part` (the test program keeps every line of say() in
// test_lines; see test_log_info in tests/camera.cpp).
static bool cal_said_since(size_t from, const char *part)
{
	for (size_t i = from; i < test_lines.size(); i++)
		if (test_lines[i].find(part) != std::string::npos)
			return true;
	return false;
}

static void test_cal_rate_change()
{
	const bool was_look = g_look_hooked;
	g_look_hooked = false;
	const Axis was_axis = g_axis[0];
	const Checks was_checks = g_checks[0];
	const uint64_t was_samples = g_cal_samples[0];
	Axis &a = g_axis[0];
	const double rad = 57.29577951308232;
	const double base = 0.0885 / rad;
	const auto learn = [&]() {
		a = Axis{};
		g_checks[0] = Checks{};
		for (int i = 0; i < 32; i++)
			measured(0, i % 2 ? -200.0 : 200.0, base * (i % 2 ? -200.0 : 200.0), 90.0);
	};
	learn();
	g_checks[0] = Checks{};
	assert(a.known && a.trust == TRUST_MOST && std::fabs(a.per_count - base) < 1e-12);

	// (a) The old-rate / new-rate transition after a scope toggle (defect A): at 57 with the guess rate, then to
	//     90 with the FOV_SETTLE samples of the settling view at 0.4 x base, the short share fast turns take. The
	//     window votes that slow rate in; trust is kept at its most through the settling (P0-1).
	measured(0, 150, base * 57.0 / 90.0 * 150.0, 57.0);
	for (int i = 1; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, base * 57.0 / 90.0 * counts, 57.0);
	}
	assert(a.fov == 57.0 && a.settle == 0 && a.known && std::fabs(a.per_count - base * 57.0 / 90.0) < 1e-12);
	const size_t mark_settle = test_lines.size();
	for (int i = 0; i < FOV_SETTLE; i++)
	{
		const double counts = i % 2 ? -150.0 : 150.0;
		measured(0, counts, 0.4 * base * counts, 90.0);
	}
	assert(a.fov == 90.0 && a.settle == 0 && a.known && a.trust == TRUST_MOST && a.bad == 0);
	assert(std::fabs(a.per_count - 0.4 * base) < 1e-12 && a.count == FOV_SETTLE && a.said_count == 0);
	//     The fit ring was emptied by the view change, so the settling frames have no fit yet and the window still
	//     learns the new view's rate (v1.2: a vote is held back only once the fit ring holds 8 samples).
	assert(cal_said_since(mark_settle, "Frame Warp rate: sideways 0.08850 -> 0.03540 deg a count, window median (8 of 8 agree); not fitted"));
	//     Twelve frames at the true rate, counts -78 to -144. None is MISSED: before the window takes the rate
	//     they are left open as long, and from the seventh (7 of the newest 8 samples agree on it) the rate is the
	//     true one and the frames are foretold. The takeover says why and carries the fit, the calibration lines
	//     carry it too.
	g_checks[0] = Checks{};
	const uint64_t long_a = g_checks[0].long_of, short_a = g_checks[0].short_of, open_a = g_checks[0].open;
	size_t mark = test_lines.size();
	const double true_counts[12] = {-78, -84, -90, -96, -102, -108, -114, -120, -126, -132, -138, -144};
	for (int i = 0; i < 12; i++)
	{
		measured(0, true_counts[i], base * true_counts[i], 90.0);
		assert(a.said_count == i + 1);
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0);
		assert(g_checks[0].short_of == short_a && g_checks[0].open == open_a);
		if (i < 6)
		{
			assert(std::fabs(a.per_count - 0.4 * base) < 1e-12);
			assert(g_checks[0].long_of == long_a + i + 1);
		}
		else
		{
			assert(std::fabs(a.per_count - base) < 1e-12);
			assert(g_checks[0].long_of == long_a + 7);
		}
	}
	assert(g_checks[0].told == 12 && g_checks[0].long_of == long_a + 7 && g_checks[0].missed == 0);
	assert(cal_said_since(mark, "Frame Warp rate: sideways 0.03540 -> 0.08850 deg a count, steady recent samples (7 of 8 agree); not fitted"));
	assert(cal_said_since(mark, "Frame Warp calibration: sideways") && cal_said_since(mark, ", fit +1.00 +/- 0.00 of 1"));

	// (c) A stretch at the old slow rate (0.4 x base) no longer votes the slow rate back (v1.2): the window still
	//     holds the twelve samples of the turn back at the base rate, so its middle turns to the slow rate only
	//     at the ninth frame (9 of 15 agree); the fit over the fit ring is 0.78 there, away from one by more
	//     than RATE_CLOSE, and the ring's base-rate samples are far from the slow middle besides. Ten frames are
	//     left open as short, none is missed or long, and the rate stays the base rate.
	mark = test_lines.size();
	const uint64_t short_c = g_checks[0].short_of;
	for (int i = 0; i < 10; i++)
	{
		const double counts = i % 2 ? -100.0 : 100.0;
		measured(0, counts, 0.4 * base * counts, 90.0);
		assert(std::fabs(a.per_count - base) < 1e-12);
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].long_of == long_a + 7);
		assert(g_checks[0].short_of == short_c + i + 1);
	}
	assert(!cal_said_since(mark, "window median") && !cal_said_since(mark, "steady recent samples"));

	//     An opposite-sign frame inside a steady same-way stretch is still MISSED, and two in a row cut 6 and say so.
	mark = test_lines.size();
	measured(0, 60, -base * 60, 90.0);
	assert(a.trust == TRUST_MOST && a.bad == 1 && g_checks[0].missed == 1 && std::fabs(a.per_count - base) < 1e-12);
	measured(0, 60, -base * 60, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.bad == 0 && g_checks[0].missed == 2);
	assert(cal_said_since(mark, "Frame Warp trust: sideways 24 -> 18, cut by two misses in a row"));

	//     A foretold frame raises trust one and says so.
	mark = test_lines.size();
	measured(0, 100, base * 100, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT + 1 && a.bad == 0 && g_checks[0].missed == 2);
	assert(cal_said_since(mark, "Frame Warp trust: sideways 18 -> 19, raised by a foretold frame"));

	//     A settled frame turned with no mouse count cuts trust and says so; the same frame while the view
	//     settles after a field of view change is kept and says why instead (P0-1, P1-1).
	mark = test_lines.size();
	measured(0, 0, -0.5, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT + 1 - TRUST_CUT && a.bad == 0);
	assert(cal_said_since(mark, "Frame Warp trust: sideways 19 -> 13, cut by no counts"));
	mark = test_lines.size();
	measured(0, 150, base * 57.0 / 90.0 * 150.0, 57.0);
	assert(a.settle == FOV_SETTLE - 1 && a.trust == TRUST_MOST - TRUST_CUT + 1 - TRUST_CUT);
	measured(0, 0, -0.5, 57.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT + 1 - TRUST_CUT && a.settle == FOV_SETTLE - 1 && a.bad == 0);
	assert(cal_said_since(mark, "kept, no counts while settling"));
	puts("PASS calibration rate change: a new view's settling frames still learn its rate through the window (the fit ring is empty), a steady true rate takes the window over from a slow one at the seventh agreeing sample with no frame missed and no trust lost, a stretch at the old slow rate no longer votes it back (the fit is away from one by more than RATE_CLOSE, the rate stays the base rate and the frames are left open as short), an opposite turn inside a stretch is still missed and two cut 6, and every trust and rate change and the fit say why (steady recent samples, window median, raised by a foretold frame, cut by two misses in a row, cut by no counts, kept, no counts while settling, fit)");

	g_axis[0] = was_axis;
	g_checks[0] = was_checks;
	g_cal_samples[0] = was_samples;
	g_look_hooked = was_look;
}

// --- v1.1: a turn with no counts that pays off what the counts foretold -----------------------------------------

static void test_cal_fast_turn()
{
	const bool was_look = g_look_hooked;
	g_look_hooked = false;
	const Axis was_axis = g_axis[0];
	const Checks was_checks = g_checks[0];
	const uint64_t was_samples = g_cal_samples[0];
	Axis &a = g_axis[0];
	const double rad = 57.29577951308232;
	const double base = 0.0885 / rad;
	const auto learn = [&]() {
		a = Axis{};
		g_checks[0] = Checks{};
		for (int i = 0; i < 32; i++)
			measured(0, i % 2 ? -200.0 : 200.0, base * (i % 2 ? -200.0 : 200.0), 90.0);
	};
	learn();
	g_checks[0] = Checks{};
	assert(a.known && a.trust == TRUST_MOST && std::fabs(a.per_count - base) < 1e-12 && a.owed == 0);

	// 1. The shape of the 30 Dec session at 14:00:44.03-44.23: three frames whose counts are small (+6, +2, +2)
	//    while the camera is still making an earlier turn the other way (-2.20, -2.08, -1.23 deg), then a frame
	//    with no counts whose turn (+0.844 deg) is in the direction of what those counts foretold. The debt the
	//    first frames leave (Axis::owed, radians) is kept: the turn with no counts draws it down and cuts nothing,
	//    and the line says so.
	double owed = 0;
	const double lag_counts[3] = {6, 2, 2}, lag_turn[3] = {-2.1965, -2.0840, -1.2322};
	for (int i = 0; i < 3; i++)
	{
		const double counts = lag_counts[i], angle = lag_turn[i] / rad, told = a.per_count * counts;
		measured(0, counts, angle, 90.0);
		owed = std::clamp(owed * OWED_KEEP + (told - angle), -OWED_MOST, OWED_MOST);
		assert(std::fabs(a.owed - owed) < 1e-12);
	}
	assert(a.owed > 0.02 && a.trust == TRUST_MOST && a.bad == 1);
	size_t mark = test_lines.size();
	measured(0, 0, 0.844 / rad, 90.0);
	assert(a.trust == TRUST_MOST && a.bad == 0 && std::fabs(a.owed - (owed - 0.844 / rad)) < 1e-12);
	assert(cal_said_since(mark, "Frame Warp trust: sideways 24, kept, no counts, the turn is paid out of what the counts foretold (camera turned 0.844 deg"));

	// 2. The debt is finite: a further turn with no counts of 1.50 deg, inside what is left plus the usual
	//    allowance (1.5 x the rate), is kept too; the next one (1.50 deg against well under 1 deg left) is not:
	//    trust is cut 6 and the debt cleared.
	const double left1 = a.owed;
	measured(0, 0, 1.50 / rad, 90.0);
	assert(a.trust == TRUST_MOST && std::fabs(a.owed - (left1 - 1.50 / rad)) < 1e-12);
	assert(a.owed > 0 && a.owed < 1.0 / rad);
	measured(0, 0, 1.50 / rad, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.owed == 0 && a.bad == 0);

	// 3. A turn with no counts the other way from the debt is still not the mouse's: it cuts and clears the debt.
	learn();
	g_checks[0] = Checks{};
	measured(0, 6, -2.0 / rad, 90.0);
	assert(a.owed > 0 && a.trust == TRUST_MOST && a.bad == 1);
	measured(0, 0, -0.844 / rad, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.owed == 0);

	// 4. The debt is capped at about 5 degrees: a huge unpaid turn (100 counts, camera still) leaves OWED_MOST,
	//    a turn with no counts under that is kept, one over it is not.
	learn();
	g_checks[0] = Checks{};
	measured(0, 100, 0.0, 90.0);
	assert(std::fabs(a.owed - OWED_MOST) < 1e-12 && a.trust == TRUST_MOST && a.bad == 1);
	measured(0, 0, 4.9 / rad, 90.0);
	assert(a.trust == TRUST_MOST && a.owed > 0 && a.owed < 0.2 / rad);
	measured(0, 0, 6.0 / rad, 90.0);
	assert(a.trust == TRUST_MOST - TRUST_CUT && a.owed == 0);

	// 5. A change of the field of view clears the debt, and the settling frames after it do not build a new one.
	learn();
	g_checks[0] = Checks{};
	measured(0, 100, 0.0, 90.0);
	assert(std::fabs(a.owed - OWED_MOST) < 1e-12);
	measured(0, 150, 0.0, 57.0);
	assert(a.fov == 57.0 && a.settle == FOV_SETTLE - 1 && a.owed == 0);
	measured(0, 0, -0.5, 57.0);
	assert(a.trust == TRUST_MOST && a.owed == 0);

	puts("PASS calibration fast turn: a turn with no counts that pays off what the counts foretold and the camera had not turned yet (the debt in Axis::owed) is kept with no trust cut and says so, a turn beyond the debt is cut and clears it, a turn the other way still cuts, the debt is capped at about 5 degrees and halved on every counted frame, and a field of view change clears it");

	g_axis[0] = was_axis;
	g_checks[0] = was_checks;
	g_cal_samples[0] = was_samples;
	g_look_hooked = was_look;
}

// --- v1.2: the window votes a new rate only while the camera turns what the counts foretold at the rate in use ---

static void test_cal_rate_hold()
{
	const bool was_look = g_look_hooked;
	g_look_hooked = false;
	const Axis was_axis = g_axis[0];
	const Checks was_checks = g_checks[0];
	const uint64_t was_samples = g_cal_samples[0];
	Axis &a = g_axis[0];
	// 0.07847 degrees a count: the up/down rate in use after the scope-out guess at 14:31:53.978, 0.887 of the
	// 0.0885 at which the 90-degree view had settled early in the session.
	const double held = 0.07847 / 57.29577951308232;
	const auto learn = [&](double rate) {
		a = Axis{};
		g_checks[0] = Checks{};
		for (int i = 0; i < 32; i++)
			measured(0, i % 2 ? -200.0 : 200.0, rate * (i % 2 ? -200.0 : 200.0), 90.0);
	};

	// 1. The shape of the 30 Dec session at 14:32:05.6-07.9: the camera turns what the counts foretold at the
	//    rate in use, then for ten counted frames 0.70 of it (the record at 14:32:07.9: fit +0.70 +/- 0.10). The
	//    window's middle turns to the short rate at the ninth frame and 9 of 15 agree, and the fit over the fit
	//    ring is 0.97 there (within RATE_CLOSE of one), but the ring (full at 32 samples: 22 at the rate in use
	//    and 10 short at the tenth frame) still holds the rate in use far from the short middle: no vote is
	//    taken, the rate stays, every frame is left open as
	//    short, none is missed and trust keeps its most.
	learn(held);
	g_checks[0] = Checks{};
	assert(a.known && a.trust == TRUST_MOST && std::fabs(a.per_count - held) < 1e-12 && a.said_count == 24);
	size_t mark = test_lines.size();
	for (int i = 0; i < 10; i++)
	{
		const double counts = i % 2 ? -100.0 : 100.0;
		measured(0, counts, 0.7 * held * counts, 90.0);
		assert(std::fabs(a.per_count - held) < 1e-12);
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].long_of == 0);
		assert(g_checks[0].short_of == i + 1);
	}
	assert(a.count == 15 && a.said_count == 32);
	assert(!cal_said_since(mark, "Frame Warp rate:") && !cal_said_since(mark, "Frame Warp trust:"));

	// 2. The camera returns to the rate in use (ten frames). The window still holds the ten short samples and
	//    turns its middle back to the rate in use only at the eighth frame (7 short and 8 of the rate in use);
	//    until then (the first six frames: 10 of 15 agree on the short middle at frames 1 to 5, 9 at frame 6)
	//    the short middle is not voted in because the fit ring still holds 10 short samples far from it and 22
	//    at the rate in use (fit 0.97 to 0.96, within RATE_CLOSE of one). The rate stays, every frame is
	//    foretold and trust keeps its most.
	mark = test_lines.size();
	for (int i = 0; i < 10; i++)
	{
		const double counts = i % 2 ? -100.0 : 100.0;
		measured(0, counts, held * counts, 90.0);
		assert(std::fabs(a.per_count - held) < 1e-12);
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0);
	}
	assert(g_checks[0].short_of == 10 && g_checks[0].long_of == 0 && g_checks[0].missed == 0);
	assert(!cal_said_since(mark, "Frame Warp rate:") && !cal_said_since(mark, "Frame Warp trust:"));

	// 3. A small change is still followed: 0.88 of the rate in use is within RATE_CLOSE of one (and the older
	//    samples, 0.07847 to 0.06905, within 15% of it). At the eighth frame the window votes it in and the four
	//    frames after are foretold; back at the earlier rate, eight frames are open long and the eighth votes
	//    that back in, the ninth being foretold.
	learn(held);
	g_checks[0] = Checks{};
	mark = test_lines.size();
	const double close = 0.88 * held;
	for (int i = 0; i < 12; i++)
	{
		const double counts = i % 2 ? -500.0 : 500.0;
		measured(0, counts, close * counts, 90.0);
		if (i < 7)
		{
			assert(std::fabs(a.per_count - held) < 1e-12);
			assert(g_checks[0].short_of == i + 1);
		}
		else
		{
			// (The eighth frame is left open as short, then the window votes the new rate in.)
			assert(std::fabs(a.per_count - close) < 1e-12);
			assert(g_checks[0].short_of == 8);
		}
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].long_of == 0);
	}
	assert(cal_said_since(mark, "Frame Warp rate: sideways 0.07847 -> 0.06905 deg a count, window median (15 of 15 agree); fit +0.92"));
	mark = test_lines.size();
	for (int i = 0; i < 9; i++)
	{
		const double counts = i % 2 ? -500.0 : 500.0;
		measured(0, counts, held * counts, 90.0);
		if (i < 7)
		{
			assert(std::fabs(a.per_count - close) < 1e-12);
			assert(g_checks[0].long_of == i + 1);
		}
		else
		{
			// (The eighth frame is left open as long, then the window votes the earlier rate back in.)
			assert(std::fabs(a.per_count - held) < 1e-12);
			assert(g_checks[0].long_of == 8);
		}
		assert(a.trust == TRUST_MOST && a.bad == 0 && g_checks[0].missed == 0 && g_checks[0].short_of == 8);
	}
	assert(cal_said_since(mark, "Frame Warp rate: sideways 0.06905 -> 0.07847 deg a count, window median (15 of 15 agree); fit +1.06"));
	puts("PASS calibration rate hold: a stretch of turns at 0.70 of the rate in use is left open as short and does not vote the rate down (the fit ring holds samples at the rate in use, far from the short middle), the camera's return to the rate in use does not vote the leftover short middle in either while the ring holds the short samples, the rate stays through both, and a small change within RATE_CLOSE that every ring sample lies near is still voted in and voted back");

	g_axis[0] = was_axis;
	g_checks[0] = was_checks;
	g_cal_samples[0] = was_samples;
	g_look_hooked = was_look;
}

// --- The add-on's picture formats and what the screens say ------------------------------------------------------

static void test_picture_outputs()
{
	// The add-on's own pictures take RGBA for any 8-bit back buffer (a BGRA one across the bridge's passes), their own
	// format for 10-bit and half-float, nothing for any other; the layer's swap chain is made in this same format, so a
	// BGRA game needs nothing of its own on the layer.
	assert(picture_format(DXGI_FORMAT_R8G8B8A8_UNORM) == DXGI_FORMAT_R8G8B8A8_UNORM);
	assert(picture_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) == DXGI_FORMAT_R8G8B8A8_UNORM);
	assert(picture_format(DXGI_FORMAT_B8G8R8A8_UNORM) == DXGI_FORMAT_R8G8B8A8_UNORM);
	assert(picture_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) == DXGI_FORMAT_R8G8B8A8_UNORM);
	assert(bgra_format(DXGI_FORMAT_B8G8R8A8_UNORM) && bgra_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB));
	assert(!bgra_format(DXGI_FORMAT_R8G8B8A8_UNORM) && !bgra_format(DXGI_FORMAT_R10G10B10A2_UNORM));
	assert(picture_format(DXGI_FORMAT_R10G10B10A2_UNORM) == DXGI_FORMAT_R10G10B10A2_UNORM);
	assert(picture_format(DXGI_FORMAT_R16G16B16A16_FLOAT) == DXGI_FORMAT_R16G16B16A16_FLOAT);
	assert(picture_format(DXGI_FORMAT_NV12) == DXGI_FORMAT_UNKNOWN && picture_format(DXGI_FORMAT_R16G16B16A16_UNORM) == DXGI_FORMAT_UNKNOWN);
	// What the layer takes (screen_make): the picture formats above, never a BGRA one directly.
	for (DXGI_FORMAT back : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
		DXGI_FORMAT_R10G10B10A2_UNORM})
	{
		const DXGI_FORMAT picture = picture_format(back);
		assert(picture == DXGI_FORMAT_R8G8B8A8_UNORM || picture == DXGI_FORMAT_R10G10B10A2_UNORM);
	}
	// (The output report reads the monitors and the swap chain; with neither it still says its line without failing.)
	assert(output_of(nullptr).got == false && output_of(nullptr).monitor == nullptr);
	assert(colour_space_name(0) != nullptr && colour_space_name(12) != nullptr && colour_space_name(999) != nullptr);
	say_outputs(nullptr, nullptr);
	say_outputs(nullptr, nullptr);  // (the same again: nothing to say the second time)
	puts("PASS picture formats: a BGRA back buffer's pictures (and so the layer's) are RGBA, 10-bit and half-float stay as they are, any other refused; the output report runs with no monitor or swap chain");
}


