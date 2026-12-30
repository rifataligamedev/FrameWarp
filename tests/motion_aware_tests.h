#pragma once
// Offline checks for the motion-aware experiment (extra-layer pictures only, software warp only): the pure gate
// helpers and the setting's load path, and on D3D12 WARP the MVec tag and copy (pending tag, binding to the
// evaluation's frameIndex, no evaluation, replaced tag, lifetime on size/format change, forget).
// Needs the add-on source included first (test_addon.cpp), g_lock initialised, cal_tests.h and hold.h.

#include <cmath>
#include <limits>

static Frame motion_test_frame(uint32_t index)
{
	Frame f;
	f.index = index;
	f.has_camera = f.has_pos = true;
	f.fov = 75.0f;
	f.pos[0] = 1.0;
	f.pos[1] = 2.0;
	f.pos[2] = 3.0;
	f.axes = {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
	f.view_to_clip[0] = 1.2f;
	f.view_to_clip[5] = 0.9f;
	f.mv = 1;
	f.mv_size[0] = 1920;
	f.mv_size[1] = 1080;
	f.mv_format = DXGI_FORMAT_R16G16_FLOAT;
	f.mv_scale[0] = 1.0f / 1920.0f;
	f.mv_scale[1] = 1.0f / 1080.0f;
	f.mv_invalid = -65504.0f;
	f.mv_jitter[0] = 0.25f;
	f.mv_jitter[1] = -0.125f;
	f.mv_flags = MV_FLAG_CAMERA | MV_FLAG_JITTERED;
	return f;
}

static void test_motion_aware_parts()
{
	// 1. The decode case fixed by mvec_scale and the copied extent: 1 pixel-space, 2 normalised, 0 neither.
	assert(mv_decode_case(1.0f / 1920.0f, 1.0f / 1080.0f, 1920, 1080) == 1);
	assert(mv_decode_case(1.0f, 1.0f, 1920, 1080) == 2);
	assert(mv_decode_case(0.0f, 0.0f, 1920, 1080) == 0);
	assert(mv_decode_case(1.0f / 1920.0f, 1.0f / 1080.0f, 0, 1080) == 0);
	assert(mv_decode_case(1.0f / 1920.0f, 1.0f / 1080.0f, 1920, 0) == 0);
	assert(mv_decode_case(std::numeric_limits<float>::quiet_NaN(), 1.0f, 1920, 1080) == 0);
	assert(mv_decode_case(1.0f / 1920.0f + 5e-5f, 1.0f / 1080.0f - 5e-5f, 1920, 1080) == 1);
	assert(mv_decode_case(1.0f / 1920.0f + 2e-4f, 1.0f / 1080.0f, 1920, 1080) == 0);
	assert(mv_decode_case(1.0f + 2e-4f, 1.0f, 1920, 1080) == 0);
	assert(mv_decode_case(1.0f, 1.0f, 1, 1) == 0);  // (both cases at once: not exactly one)

	// 2. Alpha: dt over the game interval, clamped at 0.5 up to 0.6 game frames, off beyond or with no interval.
	assert(mv_alpha(0, 20000) == 0.0f);
	assert(std::fabs(mv_alpha(5000, 20000) - 0.25f) < 1e-6f);
	assert(std::fabs(mv_alpha(9999, 20000) - 0.49995f) < 1e-5f);
	assert(mv_alpha(10000, 20000) == 0.5f);
	assert(mv_alpha(11000, 20000) == 0.5f);
	assert(mv_alpha(12000, 20000) == 0.5f);  // (exactly 0.6 game frames is still in)
	assert(mv_alpha(12001, 20000) < 0.0f);
	assert(mv_alpha(25000, 20000) < 0.0f);
	assert(mv_alpha(5000, 0) < 0.0f);
	assert(mv_alpha(0, 0) < 0.0f);

	// 3. Rotation: R_prev^T * R_cur in the row-vector convention, out[j*4+i] = dot(cur_j, prev_i).
	const Axes cur_axes = {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
	float rot[16];
	mv_rotation(cur_axes, cur_axes, rot);
	for (int j = 0; j < 3; j++)
		for (int i = 0; i < 3; i++)
			assert(rot[j * 4 + i] == (j == i ? 1.0f : 0.0f));
	for (int i = 0; i < 3; i++)
		assert(rot[12 + i] == 0.0f && rot[i * 4 + 3] == 0.0f);
	assert(rot[15] == 1.0f);
	const double c = std::cos(0.5), s = std::sin(0.5);
	const Axes prev_axes = {Vec3{c, 0, -s}, Vec3{0, 1, 0}, Vec3{s, 0, c}};  // the previous camera yawed right
	mv_rotation(cur_axes, prev_axes, rot);
	assert(std::fabs(rot[0] - c) < 1e-6 && std::fabs(rot[2] - s) < 1e-6);
	assert(std::fabs(rot[5] - 1.0) < 1e-6 && std::fabs(rot[6]) < 1e-6 && std::fabs(rot[9]) < 1e-6);
	assert(std::fabs(rot[8] + s) < 1e-6 && std::fabs(rot[10] - c) < 1e-6);
	for (int k = 0; k < 4; k++)
	{
		const float corner = k == 3 ? 1.0f : 0.0f;
		assert(std::fabs(rot[12 + k] - corner) < 1e-6 && std::fabs(rot[k * 4 + 3] - corner) < 1e-6);
	}

	// 4. mv_plan: a good frame, then every refusal in the order the gate applies them.
	const uint32_t W = 1920, H = 1080;
	const Frame before = motion_test_frame(41);
	Frame cur = motion_test_frame(42);
	cur.mv_jitter[0] = 0.55f;
	cur.mv_jitter[1] = 0.125f;
	MvPlan plan = mv_plan(cur, before, 42, true, W, H);
	assert(plan.reason == MV_OK && plan.decode == 1 && plan.flags == 3);
	assert(plan.invalid == -65504.0f);
	assert(std::fabs(plan.jitter[0] - 0.30f) < 1e-6f && std::fabs(plan.jitter[1] - 0.25f) < 1e-6f);
	assert(plan.proj[0] == 1.2f && plan.proj[1] == 0.9f);
	assert(plan.rotation[0] == 1.0f && plan.rotation[5] == 1.0f && plan.rotation[10] == 1.0f && plan.rotation[15] == 1.0f);
	{
		Frame norm = cur;
		norm.mv_scale[0] = norm.mv_scale[1] = 1.0f;
		const MvPlan p = mv_plan(norm, before, 42, true, W, H);
		assert(p.reason == MV_OK && p.decode == 2);
	}
	// Flags: only the camera and jittered bits reach the shader; dilated is neither a refusal nor passed on.
	{
		Frame plain = cur;
		plain.mv_flags = 0;
		assert(mv_plan(plain, before, 42, true, W, H).flags == 0);
		Frame camera_only = cur;
		camera_only.mv_flags = MV_FLAG_CAMERA;
		assert(mv_plan(camera_only, before, 42, true, W, H).flags == 2);
		Frame jitter_only = cur;
		jitter_only.mv_flags = MV_FLAG_JITTERED;
		assert(mv_plan(jitter_only, before, 42, true, W, H).flags == 1);
		Frame dilated = cur;
		dilated.mv_flags = MV_FLAG_DILATED | MV_FLAG_CAMERA;
		const MvPlan p = mv_plan(dilated, before, 42, true, W, H);
		assert(p.reason == MV_OK && p.flags == 2);
		Frame moved = cur;
		moved.axes = prev_axes;
		const MvPlan pr = mv_plan(moved, before, 42, true, W, H);
		assert(pr.reason == MV_OK && std::fabs(pr.rotation[0] - c) < 1e-6 && std::fabs(pr.rotation[8] - s) < 1e-6);
	}
	// No copy: the reason recorded on the frame applies only when the copy was expected and this is the frame.
	{
		Frame no = cur;
		no.mv = -1;
		assert(mv_plan(no, before, 42, true, W, H).reason == MV_NO_COPY);
		assert(mv_plan(cur, before, 42, false, W, H).reason == MV_NO_COPY);
		no.mv = 1;
		no.mv_fail = MV_NO_EVALUATE;
		assert(mv_plan(no, before, 42, false, W, H).reason == MV_NO_EVALUATE);
		assert(mv_plan(no, before, 43, false, W, H).reason == MV_NO_COPY);
		const MvPlan copied = mv_plan(no, before, 42, true, W, H);
		assert(copied.reason == MV_OK && copied.decode == 1);
	}
	// Format: RG16F or RG32F only.
	{
		Frame bad = cur;
		bad.mv_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_FORMAT);
		bad.mv_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_FORMAT);
		bad.mv_format = DXGI_FORMAT_UNKNOWN;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_FORMAT);
		bad.mv_format = DXGI_FORMAT_R32G32_FLOAT;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_OK);
	}
	// Extent: the copied extent must be the whole picture.
	{
		Frame bad = cur;
		bad.mv_size[0] = 1280;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_EXTENT);
		bad = cur;
		bad.mv_size[1] = 720;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_EXTENT);
		assert(mv_plan(cur, before, 42, true, 0, H).reason == MV_BAD_EXTENT);
		assert(mv_plan(cur, before, 42, true, W, 0).reason == MV_BAD_EXTENT);
	}
	// Decode case: exactly one of the two cases, and the format/extent are checked before it.
	{
		Frame bad = cur;
		bad.mv_scale[0] = bad.mv_scale[1] = 0.0f;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_DECODE);
		bad = cur;
		bad.mv_scale[1] = 1.0f;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_DECODE);
		bad = cur;
		bad.mv_scale[0] = bad.mv_scale[1] = 0.0f;
		bad.mv_format = DXGI_FORMAT_R8G8B8A8_UNORM;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_BAD_FORMAT);
	}
	// Previous frame: must be the game frame just before (index - 1).
	{
		// (a copy on a frame other than the one being shown is simply not this frame's copy)
		assert(mv_plan(cur, before, 43, true, W, H).reason == MV_NO_COPY);
		Frame gap = before;
		gap.index = 40;
		assert(mv_plan(cur, gap, 42, true, W, H).reason == MV_NO_PREV);
		Frame same = before;
		same.index = 42;
		assert(mv_plan(cur, same, 42, true, W, H).reason == MV_NO_PREV);
		Frame fresh;  // (index 0xFFFFFFFF: equals 0 - 1 on wraparound, but it has no camera)
		Frame zero = cur;
		zero.index = 0;
		assert(mv_plan(zero, fresh, 0, true, W, H).reason == MV_NO_CAMERA);
	}
	// Camera: both cameras, both places, finite non-zero projection terms; checked before the flags.
	{
		Frame bad = cur;
		bad.has_camera = false;
		bad.mv_flags |= MV_FLAG_RESET;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		Frame bad_before = before;
		bad_before.has_camera = false;
		assert(mv_plan(bad, bad_before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad.has_pos = false;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad_before = before;
		bad_before.has_pos = false;
		assert(mv_plan(bad, bad_before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad.view_to_clip[0] = 0.0f;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad.view_to_clip[5] = 0.0f;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad.view_to_clip[0] = std::numeric_limits<float>::quiet_NaN();
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
		bad = cur;
		bad.view_to_clip[5] = std::numeric_limits<float>::infinity();
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NO_CAMERA);
	}
	// Refusals by flag, in order: reset, orthographic, 3D vectors, not rendering game frames.
	{
		Frame bad = cur;
		bad.mv_flags = MV_FLAG_RESET | MV_FLAG_ORTHO | MV_FLAG_3D | MV_FLAG_NOT_RENDERING | MV_FLAG_CAMERA;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_RESET);
		bad.mv_flags = MV_FLAG_ORTHO | MV_FLAG_3D | MV_FLAG_NOT_RENDERING | MV_FLAG_CAMERA;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_ORTHO);
		bad.mv_flags = MV_FLAG_3D | MV_FLAG_NOT_RENDERING | MV_FLAG_CAMERA;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_3D);
		bad.mv_flags = MV_FLAG_NOT_RENDERING | MV_FLAG_CAMERA;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NOT_RENDERING);
		// Not rendering comes before a moved camera.
		bad.pos[0] += 1.0;
		assert(mv_plan(bad, before, 42, true, W, H).reason == MV_NOT_RENDERING);
	}
	// Camera translation: off beyond a tenth of a millimetre on any axis, checked before the field of view.
	{
		Frame moved = cur;
		moved.pos[0] += 0.5e-4;
		moved.pos[1] -= 0.5e-4;
		moved.pos[2] += 0.5e-4;
		assert(mv_plan(moved, before, 42, true, W, H).reason == MV_OK);
		moved = cur;
		moved.pos[1] += 1.5e-4;
		moved.fov = 80.0f;
		assert(mv_plan(moved, before, 42, true, W, H).reason == MV_TRANSLATED);
		moved = cur;
		moved.pos[0] += 1.01e-4;
		assert(mv_plan(moved, before, 42, true, W, H).reason == MV_TRANSLATED);
		moved = cur;
		moved.pos[0] += 0.8e-4;
		moved.pos[1] += 0.8e-4;
		assert(mv_plan(moved, before, 42, true, W, H).reason == MV_TRANSLATED);
	}
	// Field of view: off when it changed by more than 1e-4 rad (0.00573 degrees) or is not finite.
	{
		Frame looked = cur;
		looked.fov = 75.005f;
		assert(mv_plan(looked, before, 42, true, W, H).reason == MV_OK);
		looked.fov = 75.006f;
		assert(mv_plan(looked, before, 42, true, W, H).reason == MV_FOV);
		looked.fov = 75.0f - 0.006f;
		assert(mv_plan(looked, before, 42, true, W, H).reason == MV_FOV);
		looked.fov = std::numeric_limits<float>::quiet_NaN();
		assert(mv_plan(looked, before, 42, true, W, H).reason == MV_FOV);
		Frame bad_before = before;
		bad_before.fov = std::numeric_limits<float>::infinity();
		assert(mv_plan(cur, bad_before, 42, true, W, H).reason == MV_FOV);
	}

	// 5. The setting's load path: both default off, capture only counts when aware is on.
	test_motion_aware = -1;
	test_motion_capture = -1;
	load_motion_aware();
	assert(!g_mv_aware.load() && !g_mv_capture.load());
	test_motion_aware = 0;
	test_motion_capture = 1;
	load_motion_aware();
	assert(!g_mv_aware.load() && !g_mv_capture.load());
	test_motion_aware = 1;
	test_motion_capture = -1;
	load_motion_aware();
	assert(g_mv_aware.load() && !g_mv_capture.load());
	test_motion_aware = 1;
	test_motion_capture = 0;
	load_motion_aware();
	assert(g_mv_aware.load() && !g_mv_capture.load());
	test_motion_aware = 1;
	test_motion_capture = 1;
	load_motion_aware();
	assert(g_mv_aware.load() && g_mv_capture.load());
	test_motion_aware = -1;
	test_motion_capture = -1;
	load_motion_aware();
	assert(!g_mv_aware.load() && !g_mv_capture.load());

	puts("PASS motion-aware parts: decode case, alpha, rotation, mv_plan gate and order, settings load path");
	fflush(stdout);
}

static void test_motion_aware_copy()
{
	CalGpu gpu;
	g_device = gpu.device.Get();
	g_list_device = gpu.device;
	g_fence = gpu.fence;
	g_depth_tag = DepthTag{};
	g_mv_aware.store(false);
	g_mv_capture.store(false);
	mv_forget_objects();
	g_retired.clear();
	g_mv_copies.store(0);
	g_mv_tagged.store(0);
	g_mv_stale.store(0);
	const uint32_t presenting = g_presenting.load();
	const uint64_t evals = g_sl1_evals.load();

	const uint32_t W = 64, H = 36;
	const DXGI_FORMAT fmt = DXGI_FORMAT_R16G16_FLOAT;
	std::vector<uint16_t> pixels(static_cast<size_t>(W) * H * 2);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			pixels[(static_cast<size_t>(y) * W + x) * 2] = static_cast<uint16_t>(0x3000 + ((x * 13 + y * 7) & 0xFF));
			pixels[(static_cast<size_t>(y) * W + x) * 2 + 1] = static_cast<uint16_t>(0xB000 + ((x * 5 + y * 11) & 0xFF));
		}
	ComPtr<ID3D12Resource> tex1 = texture(fmt, W, H, D3D12_RESOURCE_FLAG_NONE);
	ComPtr<ID3D12Resource> tex2 = texture(fmt, W, H, D3D12_RESOURCE_FLAG_NONE);
	assert(tex1 != nullptr && tex2 != nullptr);
	cal_upload(gpu, tex1.Get(), pixels.data(), W * 4, W, W * 4, H, fmt);
	std::vector<uint16_t> other = pixels;
	for (uint16_t &v : other)
		v ^= 0x0455;
	cal_upload(gpu, tex2.Get(), other.data(), W * 4, W, W * 4, H, fmt);
	const D3D12_RESOURCE_STATES rest = REST;
	const uint32_t whole[4] = {};

	// 1. While ExtraMotionAware is off a MVec tag changes nothing.
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 7, whole);
	assert(!g_mv_pending && !g_mv_pending_now.load());
	assert(g_mv_tag.texture == nullptr && g_mv_tag.id == 0 && g_mv_tagged.load() == 0 && g_mv_stale.load() == 0);

	// 2. With it on, the tag is held until the frame's DLSS/DLSS-RR evaluation copies it.
	g_mv_aware.store(true);
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 7, whole);
	assert(g_mv_pending && g_mv_pending_now.load());
	assert(g_mv_tag.texture == tex1.Get() && g_mv_tag.id == 7 && g_mv_tag.state == static_cast<uint32_t>(rest));
	assert(g_mv_tag.format == fmt && g_mv_tag.size[0] == W && g_mv_tag.size[1] == H);
	assert(g_mv_tagged.load() == 1 && g_mv_stale.load() == 0 && g_mv_copies.load() == 0);

	// 3. A pending tag replaced before any evaluation is counted, and the newer tag is the one kept.
	sl1_set_tag(tex2.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 8, whole);
	assert(g_mv_pending && g_mv_tag.texture == tex2.Get() && g_mv_tag.id == 8);
	assert(g_mv_tagged.load() == 2 && g_mv_stale.load() == 1 && g_mv_copies.load() == 0);
	{
		// No evaluation has come: the frame has no vectors yet and the tag is still waiting.
		Frame &waiting = frame_for(9);
		assert(waiting.index == 9 && waiting.mv == -1 && waiting.mv_fail == 0);
		const Frame &before9 = frame_for(8);
		assert(mv_plan(waiting, before9, 9, false, W, H).reason == MV_NO_COPY);
		assert(g_mv_pending_now.load());
	}

	// 4. A tag of nothing drops the pending tag without a stale count.
	sl1_set_tag(nullptr, 0, sl::BUFFER_MVEC, 0, nullptr);
	assert(!g_mv_pending && !g_mv_pending_now.load() && g_mv_tag.texture == nullptr);
	assert(g_mv_tagged.load() == 2 && g_mv_stale.load() == 1);

	// 5. A DLSS evaluation with nothing tagged copies nothing.
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 9, 0);
	gpu.finish();
	assert(g_mv_copies.load() == 0 && frame_for(9).mv == -1 && frame_for(9).mv_fail == 0);

	// 6. Tag, then the evaluation copies the whole texture on the game's list and binds it to that frameIndex.
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 9, whole);
	assert(g_mv_pending && g_mv_pending_now.load() && g_mv_tagged.load() == 3);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 9, 0);
	gpu.finish();
	assert(!g_mv_pending && !g_mv_pending_now.load());
	{
		const Frame &f9 = frame_for(9);
		assert(f9.mv == 0 && f9.mv_fail == 0 && f9.mv_format == fmt && f9.mv_size[0] == W && f9.mv_size[1] == H);
		// (bound to frame 9 only)
		const Frame &other_frame = frame_for(8);
		assert(other_frame.index == 8 && other_frame.mv == -1 && other_frame.mv_fail == 0);
	}
	assert(g_mv[0] != nullptr && g_mv_like[0] == W && g_mv_like[1] == H && g_mv_like[2] == static_cast<uint64_t>(fmt));
	assert(g_mv_copies.load() == 1 && g_mv_stale.load() == 1);
	ID3D12Resource *const slot0 = g_mv[0].Get();
	{
		const std::vector<uint8_t> back = hold_download(gpu, g_mv[0].Get(), W, H);
		assert(back.size() == pixels.size() * 2);
		assert(memcmp(back.data(), pixels.data(), pixels.size() * 2) == 0);
	}

	// 7. A second evaluation with nothing tagged copies nothing more.
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 10, 0);
	gpu.finish();
	assert(g_mv_copies.load() == 1 && frame_for(10).mv == -1 && frame_for(10).mv_fail == 0);

	// 8. The next frame in the same ring slot (index % 3) reuses the copy when size and format match.
	sl1_set_tag(tex2.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 10, whole);
	assert(g_mv_stale.load() == 1);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS_RR, 12, 0);
	gpu.finish();
	assert(frame_for(12).mv == 0 && frame_for(12).mv_fail == 0 && g_mv[0].Get() == slot0 && g_mv_copies.load() == 2);
	assert(frame_for(9).mv == 0);  // (the earlier frame in the slot keeps its copy)
	{
		const std::vector<uint8_t> back = hold_download(gpu, g_mv[0].Get(), W, H);
		assert(memcmp(back.data(), other.data(), other.size() * 2) == 0);
	}

	// 9. Another size retires the old copies, drops the frames that pointed at them, makes a new one.
	ComPtr<ID3D12Resource> tex_small = texture(fmt, 32, 18, D3D12_RESOURCE_FLAG_NONE);
	assert(tex_small != nullptr);
	std::vector<uint16_t> tiny(static_cast<size_t>(32) * 18 * 2);
	for (size_t i = 0; i < tiny.size(); i++)
		tiny[i] = static_cast<uint16_t>(0x3800 + (i & 0x3FF));
	cal_upload(gpu, tex_small.Get(), tiny.data(), 32 * 4, 32, 256, 18, fmt);
	sl1_set_tag(tex_small.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 11, whole);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 15, 0);
	gpu.finish();
	{
		const Frame &f15 = frame_for(15);
		assert(f15.mv == 0 && f15.mv_fail == 0 && f15.mv_size[0] == 32 && f15.mv_size[1] == 18);
		assert(frame_for(9).mv == -1 && frame_for(12).mv == -1);
		assert(g_mv[0].Get() != slot0 && g_mv[1] == nullptr && g_mv[2] == nullptr);
	}
	assert(g_mv_like[0] == 32 && g_mv_like[1] == 18 && g_mv_like[2] == static_cast<uint64_t>(fmt));
	assert(g_mv[0] != nullptr && g_mv[0].Get() != slot0 && g_mv_copies.load() == 3);
	assert(!g_retired.empty());
	{
		const std::vector<uint8_t> back = hold_download(gpu, g_mv[0].Get(), 32, 18);
		assert(back.size() == tiny.size() * 2);
		assert(memcmp(back.data(), tiny.data(), tiny.size() * 2) == 0);
	}

	// 10. A part of a larger tag in a state that is already readable (the game's texture is not transitioned).
	ComPtr<ID3D12Resource> tex3 = texture(fmt, W, H, D3D12_RESOURCE_FLAG_NONE);
	assert(tex3 != nullptr);
	cal_upload(gpu, tex3.Get(), pixels.data(), W * 4, W, W * 4, H, fmt);
	{
		D3D12_RESOURCE_BARRIER barrier = transition(tex3.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		gpu.list->ResourceBarrier(1, &barrier);
		gpu.finish();
	}
	const uint32_t part[4] = {4, 8, 32, 16};  // top 4, left 8, 32 wide, 16 high
	sl1_set_tag(tex3.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_SOURCE), sl::BUFFER_MVEC, 12, part);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 16, 0);
	gpu.finish();
	{
		const Frame &f16 = frame_for(16);
		assert(f16.mv == 1 && f16.mv_fail == 0 && f16.mv_size[0] == 32 && f16.mv_size[1] == 16 && f16.mv_format == fmt);
	}
	assert(g_mv_like[0] == 32 && g_mv_like[1] == 16 && g_mv_like[2] == static_cast<uint64_t>(fmt));
	assert(g_mv[1] != nullptr && g_mv_copies.load() == 4);
	assert(frame_for(15).mv == -1);  // (the size change let go of the 32 x 18 copy)
	{
		const std::vector<uint8_t> back = hold_download(gpu, g_mv[1].Get(), 32, 16);
		for (uint32_t y = 0; y < 16; y++)
			for (uint32_t x = 0; x < 32; x++)
			{
				const size_t at = (static_cast<size_t>(y) * 32 + x) * 4;
				const size_t from = ((static_cast<size_t>(y) + 4) * W + (x + 8)) * 4;
				assert(memcmp(&back[at], reinterpret_cast<const uint8_t *>(pixels.data()) + from, 4) == 0);
			}
	}

	// 11. Refusals at copy time: format, tagged part outside the resource, and a tag with no resource or list.
	{
		ComPtr<ID3D12Resource> rgba = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(rgba != nullptr);
		sl1_set_tag(rgba.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 13, whole);
		sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 17, 0);
		gpu.finish();
		const Frame &f17 = frame_for(17);
		assert(f17.mv == -1 && f17.mv_fail == MV_BAD_FORMAT && g_mv_copies.load() == 4 && !g_mv_pending);
	}
	{
		const uint32_t outside[4] = {0, 0, W + 1, H};
		sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 15, outside);
		sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 18, 0);
		gpu.finish();
		assert(frame_for(18).mv == -1 && frame_for(18).mv_fail == MV_BAD_EXTENT && g_mv_copies.load() == 4);
		const uint32_t at_edge[4] = {1, 0, W, H};  // top 1 leaves the last row outside
		sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 16, at_edge);
		sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 18, 0);
		gpu.finish();
		assert(frame_for(18).mv == -1 && frame_for(18).mv_fail == MV_BAD_EXTENT && g_mv_copies.load() == 4);
	}
	assert(g_mv_stale.load() == 1);
	{
		// A pending tag with no resource at all copies nothing and records the reason on the frame.
		mv_forget_objects();
		g_mv_tag = MvTag{};
		g_mv_pending = true;
		g_mv_pending_now.store(true);
		const uint64_t copies_before = g_mv_copies.load();
		sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 19, 0);
		gpu.finish();
		const Frame &f19 = frame_for(19);
		assert(f19.mv == -1 && f19.mv_fail == MV_NO_COPY);
		assert(g_mv_copies.load() == copies_before && !g_mv_pending && !g_mv_pending_now.load());
	}

	// 12. A tag with DLSS events other than DLSS/DLSS-RR, or without a command list, copies nothing and keeps waiting.
	mv_forget_objects();
	g_mv_aware.store(true);
	g_mv_tagged.store(0);
	g_mv_stale.store(0);
	g_mv_copies.store(0);
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 20, whole);
	assert(g_mv_pending && g_mv_pending_now.load() && g_mv_tagged.load() == 1);
	sl1_evaluate(nullptr, sl::FEATURE_DLSS, 20, 0);
	sl1_evaluate(gpu.list.Get(), 77, 20, 0);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_REFLEX, 20, 7);
	gpu.finish();
	assert(g_mv_copies.load() == 0 && g_mv_pending && g_mv_pending_now.load());
	assert(frame_for(20).mv == -1 && frame_for(20).mv_fail == 0);
	// The tag is still the one waiting: the next DLSS evaluation copies it for that frame.
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 21, 0);
	gpu.finish();
	assert(g_mv_copies.load() == 1 && !g_mv_pending && !g_mv_pending_now.load());
	assert(frame_for(21).mv == 21 % 3 && frame_for(21).mv_fail == 0 && frame_for(21).mv_size[0] == W && frame_for(21).mv_size[1] == H);
	assert(frame_for(20).mv == -1);

	// 13. With the setting off, evaluation copies nothing and leaves a pending tag alone.
	sl1_set_tag(tex2.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 21, whole);
	g_mv_aware.store(false);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 22, 0);
	gpu.finish();
	assert(g_mv_copies.load() == 1 && frame_for(22).mv == -1 && g_mv_pending);
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 22, whole);  // (off: no change, no stale)
	assert(g_mv_tag.texture == tex2.Get() && g_mv_tag.id == 21 && g_mv_stale.load() == 0);
	g_mv_aware.store(true);
	sl1_evaluate(gpu.list.Get(), sl::FEATURE_DLSS, 22, 0);
	gpu.finish();
	assert(g_mv_copies.load() == 2 && frame_for(22).mv == 22 % 3 && !g_mv_pending);

	// 14. mv_forget_objects lets go of the ring, the tile buffer, the tag and the frames' state.
	ComPtr<ID3D12Resource> tiles = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 3, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(tiles != nullptr);
	g_mv_tiles = tiles;
	g_mv_tiles_like[0] = 4;
	g_mv_tiles_like[1] = 3;
	g_mv_tiles_like[2] = static_cast<uint64_t>(DXGI_FORMAT_R32G32B32A32_FLOAT);
	sl1_set_tag(tex1.Get(), static_cast<uint32_t>(rest), sl::BUFFER_MVEC, 23, whole);
	mv_forget_objects();
	for (int i = 0; i < 3; i++)
		assert(g_mv[i] == nullptr && g_mv_like[i] == 0 && g_mv_tiles_like[i] == 0);
	assert(g_mv_tiles == nullptr && g_mv_tag.texture == nullptr && g_mv_tag.state == 0 && g_mv_tag.id == 0);
	assert(g_mv_tag.format == DXGI_FORMAT_UNKNOWN && g_mv_tag.size[0] == 0 && g_mv_tag.size[1] == 0);
	assert(!g_mv_pending && !g_mv_pending_now.load());
	for (const Frame &frame : g_frames)
		assert(frame.mv == -1 && frame.mv_fail == 0);

	g_mv_aware.store(false);
	g_mv_capture.store(false);
	g_retired.clear();
	g_mv_copies.store(0);
	g_mv_tagged.store(0);
	g_mv_stale.store(0);
	g_presenting.store(presenting);
	g_sl1_evals.store(evals);
	g_device = nullptr;
	g_list_device.Reset();
	g_fence.Reset();
	g_game_device.Reset();

	puts("PASS motion-aware tag and copy on WARP: pending tag, evaluation binding, replaced tag, no evaluation, lifetime, forget");
	fflush(stdout);
}
