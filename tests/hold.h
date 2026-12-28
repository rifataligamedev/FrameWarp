#pragma once
// Offline check on D3D12 WARP for the HUD-holding path: the mark (what stayed on screen while the world moved
// under it), and the shader warp's composite over the game's own frame: the HUD stays put, background whose source
// is marked keeps the game's own pixel (no HUD colour smeared onto the scene), and every other pixel is a bicubic
// over unmarked texels only, the weights scaled to sum to one. Also: the mark is kept while the view barely
// turns and let go after a second; and without the flag the plain formula does smear HUD colour. Needs the
// helpers of cal_tests.h (CalGpu, cal_upload, texture).

// Reads a whole 4-byte-per-texel texture back through a readback buffer, rows tightly packed.
static std::vector<uint8_t> hold_download(CalGpu &gpu, ID3D12Resource *tex, uint32_t W, uint32_t H)
{
	const uint32_t pitch = (W * 4 + 255) / 256 * 256;
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(pitch) * H;
	buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	assert(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(&readback))));
	D3D12_RESOURCE_BARRIER barrier = transition(tex, REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
	gpu.list->ResourceBarrier(1, &barrier);
	D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
	to.pResource = readback.Get();
	to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	to.PlacedFootprint = {0, {tex->GetDesc().Format, W, H, 1, pitch}};
	from.pResource = tex;
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	from.SubresourceIndex = 0;
	gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	barrier = transition(tex, D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
	gpu.list->ResourceBarrier(1, &barrier);
	gpu.finish();
	void *mapped = nullptr;
	assert(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
	std::vector<uint8_t> out(static_cast<size_t>(W) * H * 4);
	for (uint32_t y = 0; y < H; y++)
		memcpy(&out[static_cast<size_t>(y) * W * 4], static_cast<const uint8_t *>(mapped) + static_cast<size_t>(y) * pitch, static_cast<size_t>(W) * 4);
	readback->Unmap(0, nullptr);
	return out;
}

static void test_hold_hud()
{
	CalGpu gpu;
	g_device = gpu.device.Get();
	g_list_device = gpu.device;
	g_fence = gpu.fence;
	g_passes_tried = g_passes = false;  // (nothing on this device yet)

	const uint32_t W = 320, H = 180;
	const float near_z = 0.1f, far_z = 1000.0f;
	float clip[16] = {};
	clip[0] = static_cast<float>(H) / static_cast<float>(W);  // (clip[5] = 1: focal 90 pixels, as cal_picture draws)
	clip[5] = 1.0f;
	clip[10] = far_z / (far_z - near_z);
	clip[11] = 1.0f;
	clip[14] = -near_z * far_z / (far_z - near_z);

	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	const double deg = 3.14159265358979323846 / 180.0;
	// Hold step: how far the mouse turns while the next game frame is being drawn (frame 1 against frame 0).
	// Out step: how much further the extra frame is aimed beyond frame 1. Larger than the hold step so that
	// some background pixels' source really falls on marked pixels - the case that used to drag HUD colour out.
	const double hold_yaw = 2.0 * deg, hold_pitch = 0.6 * deg;
	const double out_yaw = 5.0 * deg, out_pitch = 1.0 * deg;
	const Axes cam0 = rest, cam1 = turned(rest, hold_yaw, hold_pitch), cam2 = turned(cam1, out_yaw, out_pitch);

	const int hud_x0 = 120, hud_x1 = 199, hud_y0 = 130, hud_y1 = 169;  // (inclusive: 80 by 40 pixels)
	const uint8_t hud_rgb[3] = {230, 38, 51};
	const auto in_hud = [&](int x, int y) { return x >= hud_x0 && x <= hud_x1 && y >= hud_y0 && y <= hud_y1; };
	const auto background = [&](const Axes &cam, double x, double y) {
		const double nx = (x + 0.5) / W * 2.0 - 1.0, ny = 1.0 - (y + 0.5) / H * 2.0;
		const double vx = nx / clip[0], vy = ny / clip[5], vz = 1.0;
		const double wx = vx * cam.right.x + vy * cam.up.x + vz * cam.fwd.x;
		const double wy = vx * cam.right.y + vy * cam.up.y + vz * cam.fwd.y;
		const double wz = vx * cam.right.z + vy * cam.up.z + vz * cam.fwd.z;
		return cal_scene(wx, wy, wz);
	};
	// Frame 0 and frame 1 with the HUD on them; each frame's background alone as 0..1 (the 8-bit values the card sees).
	std::vector<uint8_t> picture[2];
	std::vector<double> bare[2];
	for (int f = 0; f < 2; f++)
	{
		const Axes &cam = f == 0 ? cam0 : cam1;
		picture[f].resize(static_cast<size_t>(W) * H * 4);
		bare[f].resize(static_cast<size_t>(W) * H * 4);
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				const uint8_t g = static_cast<uint8_t>(std::lround(background(cam, x, y) * 255.0));
				uint8_t *const p = &picture[f][(static_cast<size_t>(y) * W + x) * 4];
				if (in_hud(static_cast<int>(x), static_cast<int>(y)))
				{
					p[0] = hud_rgb[0];
					p[1] = hud_rgb[1];
					p[2] = hud_rgb[2];
				}
				else
					p[0] = p[1] = p[2] = g;
				p[3] = 255;
				double *const b = &bare[f][(static_cast<size_t>(y) * W + x) * 4];
				b[0] = b[1] = b[2] = g / 255.0;
				b[3] = 1.0;
			}
	}

	g_colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
	assert(g_colour != nullptr);

	// The turn the mouse makes while the frame after frame 1 is drawn: below HOLD_TURN_DEG (0.20 degrees), so
	// the mark made at present 1 is kept for the next present rather than remade.
	const double next_turn[2] = {0.10 * deg, 0.0};

	// Present 0: frame 0 is on screen; the mouse goes on to turn by the hold step for frame 1.
	cal_upload(gpu, g_colour.Get(), picture[0].data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	ID3D12Resource *mask = nullptr;
	const double hold_turn[2] = {hold_yaw, hold_pitch};
	const uint64_t t0 = 1000000;
	assert(!hold_hud_frame(gpu.list.Get(), g_own[0], hold_turn, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t0, &mask));
	assert(mask == nullptr);
	gpu.finish();

	// Present 1: frame 1 (drawn from the turned camera) is on screen. The frame before had the HUD in the same
	// place, so a mark is possible now.
	cal_upload(gpu, g_colour.Get(), picture[1].data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	const uint64_t t1 = t0 + 33333;
	assert(hold_hud_frame(gpu.list.Get(), g_own[0], next_turn, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t1, &mask));
	gpu.finish();
	const int slot = g_hold_slot;
	assert(slot >= 0 && slot < 3 && mask == g_hold_mask[slot].Get());
	const std::vector<uint8_t> marked = hold_download(gpu, mask, W, H);
	const auto is_marked = [&](int x, int y) {
		x = std::clamp(x, 0, static_cast<int>(W) - 1);
		y = std::clamp(y, 0, static_cast<int>(H) - 1);
		return marked[(static_cast<size_t>(y) * W + x) * 4 + 3] >= 128;
	};

	// 1. The mark: the whole HUD body is marked (every pixel two in from its edge, at least). Away from the HUD the
	// mark is exactly the rule "the pixel stayed between the two frames (no channel moved more than 2 levels of
	// 255), or one of its four neighbours did" - scene pixels where a turn changed nothing visible, plus the one
	// pixel of margin around them. A scene pixel that changed is never marked.
	const size_t pixels = static_cast<size_t>(W) * H;
	// (Float slack of the comparison: in the pass a difference of 2 levels is 2 / 255 = 0.00784 < 0.01 and 3 is 0.01176 > 0.01.)
	const auto scene_stayed = [&](int x, int y) {
		x = std::clamp(x, 0, static_cast<int>(W) - 1);
		y = std::clamp(y, 0, static_cast<int>(H) - 1);
		const uint8_t *const a = &picture[0][(static_cast<size_t>(y) * W + x) * 4], *const b = &picture[1][(static_cast<size_t>(y) * W + x) * 4];
		return std::max({std::abs(int(a[0]) - int(b[0])), std::abs(int(a[1]) - int(b[1])), std::abs(int(a[2]) - int(b[2]))}) <= 2;
	};
	const auto rule = [&](int x, int y) {
		return scene_stayed(x, y) || scene_stayed(x + 1, y) || scene_stayed(x - 1, y) || scene_stayed(x, y + 1) || scene_stayed(x, y - 1);
	};
	size_t inside = 0, inside_marked = 0, outside = 0, outside_marked = 0, outside_wrong = 0, outside_changed = 0, stayed_scene = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const int ix = static_cast<int>(x), iy = static_cast<int>(y);
			if (in_hud(ix - 2, iy - 2) && in_hud(ix + 2, iy + 2))
			{
				inside++;
				inside_marked += is_marked(ix, iy);
			}
			else if (ix + 3 < hud_x0 || ix - 3 > hud_x1 || iy + 3 < hud_y0 || iy - 3 > hud_y1)
			{
				outside++;
				outside_marked += is_marked(ix, iy);
				outside_wrong += is_marked(ix, iy) != rule(ix, iy);
				outside_changed += !scene_stayed(ix, iy);
				stayed_scene += scene_stayed(ix, iy);
			}
		}
	printf("  hold mark: %zu of %zu pixels inside the HUD marked; of %zu pixels away from it %zu marked, %zu off the rule "
		"(%zu of them changed between the frames, %zu merely stayed)\n",
		inside_marked, inside, outside, outside_marked, outside_wrong, outside_changed, stayed_scene);
	fflush(stdout);
	assert(inside > 0 && inside_marked == inside);
	assert(outside > 0 && outside_changed > outside / 2);  // (the turn really did change the scene)
	assert(outside_wrong == 0);

	// 2. The composite: what the shader warp makes of the game's own frame (taken as both the picture to warp and
	// the picture with the HUD) and the mark, aimed further on (frame 1's camera turned to cam2).
	ShaderWarp sw;
	const bool ready = sw.init(gpu.device.Get(), L"");
	if (!ready)
		printf("  shader warp init failed: %s\n", sw.status().c_str());
	assert(ready);
	ComPtr<ID3D12Resource> depth = texture(DXGI_FORMAT_R32_FLOAT, W, H, D3D12_RESOURCE_FLAG_NONE);
	ComPtr<ID3D12Resource> result = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	ComPtr<ID3D12Resource> plain_out = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(depth && result && plain_out);
	{
		std::vector<float> d(static_cast<size_t>(W) * H, 0.5f);
		cal_upload(gpu, depth.Get(), d.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R32_FLOAT);
	}
	float view1[16], view2[16];
	world_to_view(cam1, view1);
	world_to_view(cam2, view2);
	WarpInputs in;
	in.colour = g_colour.Get();
	in.depth = depth.Get();
	in.output = result.Get();
	in.backbuffer = g_colour.Get();
	in.uiColorAlpha = mask;
	in.hudInColour = true;
	in.width = W;
	in.height = H;
	in.depthWidth = W;
	in.depthHeight = H;
	in.depthInverted = false;
	in.renderedWorldToView = view1;
	in.renderedViewToClip = clip;
	in.targetWorldToView = view2;
	in.targetViewToClip = clip;
	in.rotationOnly = true;
	D3D12_RESOURCE_BARRIER barrier = transition(result.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	gpu.list->ResourceBarrier(1, &barrier);
	assert(sw.evaluate(gpu.list.Get(), in));
	barrier = transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	gpu.list->ResourceBarrier(1, &barrier);
	std::vector<float> out(static_cast<size_t>(W) * H * 4);
	{
		const uint32_t pitch = W * 16;
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = static_cast<uint64_t>(pitch) * H;
		buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		ComPtr<ID3D12Resource> readback;
		assert(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
			IID_PPV_ARGS(&readback))));
		D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
		to.pResource = readback.Get();
		to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		to.PlacedFootprint = {0, {DXGI_FORMAT_R32G32B32A32_FLOAT, W, H, 1, pitch}};
		from.pResource = result.Get();
		from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		from.SubresourceIndex = 0;
		gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
		gpu.finish();
		void *mapped = nullptr;
		assert(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
		const float *const p = static_cast<const float *>(mapped);
		for (uint32_t y = 0; y < H; y++)
			memcpy(&out[static_cast<size_t>(y) * W * 4], reinterpret_cast<const uint8_t *>(p) + static_cast<size_t>(y) * pitch, W * 16);
		readback->Unmap(0, nullptr);
	}

	// Where the target camera's pixel finds its content in frame 1 (one step for a pure turn, as the shader maps
	// it): the same arithmetic as test_shader_warp's reference.
	const auto source_of = [&](uint32_t x, uint32_t y, double &u, double &v) {
		const double nx = (x + 0.5) / W * 2.0 - 1.0, ny = 1.0 - (y + 0.5) / H * 2.0;
		const double vx = nx / clip[0], vy = ny / clip[5], vz = 1.0;
		const double wx = vx * cam2.right.x + vy * cam2.up.x + vz * cam2.fwd.x;
		const double wy = vx * cam2.right.y + vy * cam2.up.y + vz * cam2.fwd.y;
		const double wz = vx * cam2.right.z + vy * cam2.up.z + vz * cam2.fwd.z;
		const double rx = wx * cam1.right.x + wy * cam1.right.y + wz * cam1.right.z;
		const double ry = wx * cam1.up.x + wy * cam1.up.y + wz * cam1.up.z;
		const double rz = wx * cam1.fwd.x + wy * cam1.fwd.y + wz * cam1.fwd.z;
		assert(rz > 0);
		u = rx * clip[0] / rz * 0.5 + 0.5;
		v = 0.5 - ry * clip[5] / rz * 0.5;
	};
	// Holes: pixels the rendered camera does not see (their direction lands outside its picture). The shader's
	// one-step reach also fails right on the picture's edge; a hair of slack marks those as "maybe", where either
	// answer from the card is accepted (double here against float there).
	const double edge_eps = 1e-4;
	const size_t pixels_n = static_cast<size_t>(W) * H;
	std::vector<uint8_t> maybe_hole(pixels_n, 0), near_hole(pixels_n, 0);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			double u = 0, v = 0;
			source_of(x, y, u, v);
			const bool out = u < -edge_eps || u > 1.0 + edge_eps || v < -edge_eps || v > 1.0 + edge_eps;
			const bool fuzzy = !out && (u < edge_eps || u > 1.0 - edge_eps || v < edge_eps || v > 1.0 - edge_eps);
			if (out || fuzzy)
				maybe_hole[static_cast<size_t>(y) * W + x] = 1;
		}
	// The dither probes two pixels up to max(1, W * 32 / 2160) away (rounded to a texel) for a hole. A pixel farther
	// than that from every hole can never fall back by dither; one within it may, so either value is accepted there.
	const double dither_reach = std::max(1.0, W * 32.0 / 2160.0) + 1.0;
	{
		const int r = static_cast<int>(std::ceil(dither_reach));
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				if (maybe_hole[static_cast<size_t>(y) * W + x])
					continue;
				for (int dy = -r; dy <= r && !near_hole[static_cast<size_t>(y) * W + x]; dy++)
					for (int dx = -r; dx <= r; dx++)
					{
						const int hx = static_cast<int>(x) + dx, hy = static_cast<int>(y) + dy;
						if (hx < 0 || hy < 0 || hx >= static_cast<int>(W) || hy >= static_cast<int>(H))
							continue;
						if (maybe_hole[static_cast<size_t>(hy) * W + hx] && std::hypot(static_cast<double>(dx), static_cast<double>(dy)) <= dither_reach)
						{
							near_hole[static_cast<size_t>(y) * W + x] = 1;
							break;
						}
					}
			}
	}
	double stay_worst = 0, smear_worst = 0, warp_worst = 0, warp_near_worst = 0, hole_worst = 0;
	size_t stay_n = 0, smear_n = 0, warp_n = 0, warp_near = 0, smear_hud = 0, hud_stay = 0;
	size_t hole_n = 0, near_n = 0, dithered = 0, near_bicubic = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const size_t at = (static_cast<size_t>(y) * W + x) * 4;
			const float *const got = &out[at];
			const uint8_t *const game = &picture[1][at];  // (what the game drew at this pixel: HUD or background)
				double u = 0, v = 0;
			source_of(x, y, u, v);
			const double cu = std::clamp(u, 0.5 / W, 1.0 - 0.5 / W), cv = std::clamp(v, 0.5 / H, 1.0 - 0.5 / H);
			const int sx = std::clamp(static_cast<int>(std::floor(cu * W)), 0, static_cast<int>(W) - 1);
			const int sy = std::clamp(static_cast<int>(std::floor(cv * H)), 0, static_cast<int>(H) - 1);
			if (is_marked(static_cast<int>(x), static_cast<int>(y)))
			{
				// Marked pixel: the game's own pixel, exactly (the HUD stays where it is; nothing warps it).
				stay_n++;
				hud_stay += in_hud(static_cast<int>(x), static_cast<int>(y));
				for (int c = 0; c < 4; c++)
					stay_worst = std::max(stay_worst, std::fabs(got[c] - game[c] / 255.0));
				continue;
			}
			// Background whose source is not marked: the bicubic over frame 1's picture with the marked texels left
			// out, the weights that remain scaled to sum to one (or the game's own pixel where the weight left is too
			// small to divide by). Footprints that reach into the mark use only the unmarked texels: never HUD colour.
			const double p = cu * W - 0.5, q = cv * H - 0.5;
			const double cx = std::floor(p), cy = std::floor(q);
			const double fx = p - cx, fy = q - cy;
			const double fx2 = fx * fx, fx3 = fx2 * fx, fy2 = fy * fy, fy3 = fy2 * fy;
			const double wx[4] = {-0.5 * fx3 + fx2 - 0.5 * fx, 1.5 * fx3 - 2.5 * fx2 + 1.0, -1.5 * fx3 + 2.0 * fx2 + 0.5 * fx, 0.5 * fx3 - 0.5 * fx2};
			const double wy[4] = {-0.5 * fy3 + fy2 - 0.5 * fy, 1.5 * fy3 - 2.5 * fy2 + 1.0, -1.5 * fy3 + 2.0 * fy2 + 0.5 * fy, 0.5 * fy3 - 0.5 * fy2};
			const int bx = static_cast<int>(cx), by = static_cast<int>(cy);
			double sum[4] = {}, wsum = 0;
			bool touches_mark = false;
			for (int j = 0; j < 4; j++)
			{
				const int ty = std::clamp(by + j - 1, 0, static_cast<int>(H) - 1);
				for (int i = 0; i < 4; i++)
				{
					const int tx = std::clamp(bx + i - 1, 0, static_cast<int>(W) - 1);
					if (is_marked(tx, ty))
					{
						touches_mark = true;
						continue;
					}
					const double w = wx[i] * wy[j];
					wsum += w;
					for (int c = 0; c < 4; c++)
						sum[c] += picture[1][(static_cast<size_t>(ty) * W + tx) * 4 + c] / 255.0 * w;
				}
			}
			double want[4];
			for (int c = 0; c < 4; c++)
				want[c] = wsum > 1e-4 ? sum[c] / wsum : game[c] / 255.0;
			double off = 0, off_own = 0;
			for (int c = 0; c < 4; c++)
			{
				off = std::max(off, std::fabs(got[c] - want[c]));
				off_own = std::max(off_own, std::fabs(got[c] - game[c] / 255.0));
			}
			const size_t here_at = static_cast<size_t>(y) * W + x;
			if (maybe_hole[here_at])
			{
				// A hole: the direction is outside the old picture, so there is nothing to warp from. The shader keeps
				// the game's own pixel where it was drawn (the fallback), never an edge stretched across the screen.
				hole_n++;
				// (Both values are the same number to the last bit; an edge pixel may land either side of the test.)
				hole_worst = std::max(hole_worst, std::min(off, off_own));
			}
			else if (near_hole[here_at])
			{
				// Within the dither's reach of a hole: the shader asks two nearby probe pixels whether they are holes and,
				// if either is, falls back the same way (the game's own pixel); otherwise it warps as below.
				near_n++;
				if (off_own < 1e-5)
					dithered++;
				else
				{
					near_bicubic++;
					warp_near_worst = std::max(warp_near_worst, off);
				}
			}
			else if (is_marked(sx, sy))
			{
				// Background whose source is marked (HUD or the margin around it): never warped from; kept as drawn.
				smear_n++;
				if (std::fabs(got[0] - hud_rgb[0] / 255.0) < 0.02 && std::fabs(got[1] - hud_rgb[1] / 255.0) < 0.02 &&
					std::fabs(got[2] - hud_rgb[2] / 255.0) < 0.02)
					smear_hud++;
				smear_worst = std::max(smear_worst, off_own);
			}
			else
			{
				// Warped: the bicubic over the unmarked texels, against the reference.
				if (touches_mark)
				{
					warp_near++;
					warp_near_worst = std::max(warp_near_worst, off);
				}
				else
					warp_worst = std::max(warp_worst, off);
				warp_n++;
			}
		}
	printf("  hold composite: %zu marked pixels (%zu of them HUD) stay as drawn, %.4f off; %zu hole pixels keep the game's own "
		"pixel, %.4f off; %zu pixels next to a hole: %zu fell back to their own pixel, %zu were warped, %.4f off the reference; "
		"%zu background pixels with a marked source kept as drawn, %.4f off, %zu HUD-coloured; %zu warped pixels over unmarked "
		"texels, %.4f off the reference (%zu of their footprints reach into the mark, %.4f off)\n",
		stay_n, hud_stay, stay_worst, hole_n, hole_worst, near_n, dithered, near_bicubic, warp_near_worst, smear_n,
		smear_worst, smear_hud, warp_n, warp_worst, warp_near, warp_near_worst);
	fflush(stdout);
	assert(hud_stay > 2000 && stay_worst < 2e-3);
	assert(hole_n > 1500 && hole_worst < 2e-3);
	assert(near_n > 500 && dithered > 0 && near_bicubic > 0 && warp_near_worst < 6e-3);
	assert(smear_n > 200 && smear_worst < 2e-3 && smear_hud == 0);
	assert(warp_n > 15000 && warp_near > 50 && warp_worst < 6e-3 && warp_near_worst < 0.05);

	// 3. Without the flag the same pictures go through the plain HUD formula: a background pixel left of the HUD
	// whose whole bicubic footprint falls in the HUD takes the picture at the source there - HUD colour, the smear.
	// (One evaluation, RGBA8.)
	{
		in.hudInColour = false;
		in.output = plain_out.Get();
		barrier = transition(plain_out.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		gpu.list->ResourceBarrier(1, &barrier);
		assert(sw.evaluate(gpu.list.Get(), in));
		// (The pass leaves its output an unordered-access resource; hold_download expects REST and goes back to it.)
		barrier = transition(plain_out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		gpu.list->ResourceBarrier(1, &barrier);
		const std::vector<uint8_t> plain = hold_download(gpu, plain_out.Get(), W, H);
		const auto picture_is_hud = [&](int x, int y) {
			if (!in_hud(x, y))
				return false;
			const uint8_t *const p = &picture[1][(static_cast<size_t>(y) * W + x) * 4];
			return std::abs(int(p[0]) - hud_rgb[0]) <= 2 && std::abs(int(p[1]) - hud_rgb[1]) <= 2 && std::abs(int(p[2]) - hud_rgb[2]) <= 2;
		};
		bool found = false;
		size_t candidates = 0;
		for (uint32_t y = 0; y < H && !found; y++)
			for (uint32_t x = 0; x < static_cast<uint32_t>(hud_x0) && !found; x++)
			{
				if (is_marked(static_cast<int>(x), static_cast<int>(y)))
					continue;
				double u = 0, v = 0;
				source_of(x, y, u, v);
				const double cu = std::clamp(u, 0.5 / W, 1.0 - 0.5 / W), cv = std::clamp(v, 0.5 / H, 1.0 - 0.5 / H);
				const int bx = static_cast<int>(std::floor(cu * W - 0.5)), by = static_cast<int>(std::floor(cv * H - 0.5));
				bool all_hud = true;
				for (int j = -1; j <= 2 && all_hud; j++)
					for (int i = -1; i <= 2 && all_hud; i++)
						all_hud = picture_is_hud(bx + i, by + j);
				if (!all_hud)
					continue;
				candidates++;
				const size_t at = (static_cast<size_t>(y) * W + x) * 4;
				// (with_hud + (picture at the source - picture here) x (1 - 0) = frame 1 + HUD - frame 1 = HUD colour.)
				assert(std::abs(int(plain[at + 0]) - hud_rgb[0]) <= 1 && std::abs(int(plain[at + 1]) - hud_rgb[1]) <= 1 &&
					std::abs(int(plain[at + 2]) - hud_rgb[2]) <= 1);
				printf("  without the flag: background pixel (%u, %u) whose source is HUD colour shows (%u, %u, %u); the game drew (%.0f, %.0f, %.0f) there\n",
					x, y, plain[at + 0], plain[at + 1], plain[at + 2], bare[1][at + 0] * 255.0, bare[1][at + 1] * 255.0, bare[1][at + 2] * 255.0);
				found = true;
			}
		printf("  without the flag: %zu such pixels; the first is shown above\n", candidates);
		fflush(stdout);
		assert(found);
	}

	// 4. The mark is kept while the view barely turns, and let go after HOLD_KEEP_US.
	{
		// (g_colour still holds frame 1. The turn saved at present 1 was next_turn, 0.10 degrees: too little to mark.)
		ID3D12Resource *kept = nullptr;
		const uint64_t t2 = t1 + 33333;
		assert(hold_hud_frame(gpu.list.Get(), g_own[0], next_turn, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t2, &kept));
		gpu.finish();
		assert(kept == mask && g_hold_slot == slot && g_hold_mask_us == t1);
		// (No new mark was made: the same texture, the same mark time.)
		// Past HOLD_KEEP_US with the view still barely turning: no mark is handed out.
		kept = mask;
		const uint64_t t3 = t1 + HOLD_KEEP_US + 1;
		assert(!hold_hud_frame(gpu.list.Get(), g_own[0], next_turn, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t3, &kept));
		gpu.finish();
		assert(kept == nullptr && g_hold_slot == slot);
		// (A turn again: the next present marks afresh, in the next of the three textures, and hands it out.)
		const double turn_again[2] = {1.5 * deg, 0.0};
		ID3D12Resource *fresh = mask;
		const uint64_t t4 = t3 + 33333;
		cal_upload(gpu, g_colour.Get(), picture[0].data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		assert(!hold_hud_frame(gpu.list.Get(), g_own[0], turn_again, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t4, &fresh));
		gpu.finish();
		assert(fresh == nullptr && g_hold_slot == slot);
		cal_upload(gpu, g_colour.Get(), picture[1].data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		const uint64_t t5 = t4 + 33333;
		assert(hold_hud_frame(gpu.list.Get(), g_own[0], turn_again, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, t5, &fresh));
		gpu.finish();
		const int next_slot = (slot + 1) % 3;
		assert(g_hold_slot == next_slot && fresh == g_hold_mask[next_slot].Get() && g_hold_mask_us == t5);
		printf("  hold keep: mark kept at +33 ms while the view barely turns; none after %.2f s; fresh mark after a turn\n",
			HOLD_KEEP_US / 1e6);
		fflush(stdout);
	}

	// (Release the pass's pictures and put the shared state back the way the HUD test that follows expects it: it
	// makes a device of its own and calls pass_objects() again.)
	hold_hud_forget();
	g_passes_tried = g_passes = false;
	for (Own &own : g_own)
		own.views.Reset();
	g_cover_signature.Reset();
	g_cover_pipeline.Reset();
	g_mask_signature.Reset();
	g_mask_pipeline.Reset();
	g_apart_signature.Reset();
	g_apart_pipeline.Reset();
	g_unhud_signature.Reset();
	g_unhud_pipeline.Reset();
	g_swap_signature.Reset();
	g_swap_pipeline.Reset();
	g_pq_scene_signature.Reset();
	g_pq_scene_pipeline.Reset();
	g_last_signature.Reset();
	g_last_pipeline.Reset();
	g_hold_tried = g_hold_ok = false;
	g_hold_signature.Reset();
	g_hold_pipeline.Reset();
	g_colour.Reset();
	g_fence.Reset();
	g_list_device.Reset();
	g_device = nullptr;
	puts("PASS HUD holding on WARP: mark by what stayed, HUD kept still, marked texels never sampled, no HUD colour smeared "
		"into the scene, mark kept then let go");
}
