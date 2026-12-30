#pragma once
// Offline checks for the Streamline 1.x HUD-less picture and the gun's mask on the 32-bit-float-with-stencil depth
// family: the depth copy's formats, the mask's formats and gate, the tag that holds the picture until the present,
// and on D3D12 WARP the whole layering: the game's frame is copied into a depth of the stencil family, the mask is
// filled from it, the HUD's cover is worked out, and the shader warp leaves the HUD's and the gun's pixels as the
// game drew them while everything else is the HUD-less picture warped.
// Needs the add-on source (included by tests/camera.cpp) and cal_tests.h, hold.h (CalGpu, cal_upload, cal_bicubic, hold_download).

static void test_sl1_hud_and_gun_parts()
{
	// 1. The depth copy's formats: each depth family goes to its number format (a copy stays in the family).
	DXGI_FORMAT to = DXGI_FORMAT_UNKNOWN;
	assert(depth_copy_format(DXGI_FORMAT_R32_TYPELESS, &to) && to == DXGI_FORMAT_R32_FLOAT);
	assert(depth_copy_format(DXGI_FORMAT_D32_FLOAT, &to) && to == DXGI_FORMAT_R32_FLOAT);
	assert(depth_copy_format(DXGI_FORMAT_R32_FLOAT, &to) && to == DXGI_FORMAT_R32_FLOAT);
	assert(depth_copy_format(DXGI_FORMAT_R32G8X24_TYPELESS, &to) && to == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
	assert(depth_copy_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, &to) && to == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
	assert(depth_copy_format(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, &to) && to == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);
	assert(depth_copy_format(DXGI_FORMAT_R16_TYPELESS, &to) && to == DXGI_FORMAT_R16_UNORM);
	assert(depth_copy_format(DXGI_FORMAT_D16_UNORM, &to) && to == DXGI_FORMAT_R16_UNORM);
	assert(depth_copy_format(DXGI_FORMAT_R16_UNORM, &to) && to == DXGI_FORMAT_R16_UNORM);
	to = DXGI_FORMAT_R8G8B8A8_UNORM;
	assert(!depth_copy_format(DXGI_FORMAT_R8G8B8A8_UNORM, &to) && to == DXGI_FORMAT_R8G8B8A8_UNORM);

	// 2. The formats the gun's mask is filled from: the depth copies, and the stencil family's float plane.
	assert(mask_depth_format(DXGI_FORMAT_R32_FLOAT) && mask_depth_format(DXGI_FORMAT_R16_UNORM) && mask_depth_format(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS));
	assert(!mask_depth_format(DXGI_FORMAT_R32G8X24_TYPELESS) && !mask_depth_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT) &&
		!mask_depth_format(DXGI_FORMAT_R32_TYPELESS) && !mask_depth_format(DXGI_FORMAT_R8G8B8A8_UNORM));

	// 3. The gun's mask gate: first-person, a game handing over no mask, the camera still, a distance set, and a
	// projection whose clip w is the distance in metres (clip[11] == 1, clip[14] != 0).
	const float gun = 0.75f;
	float clip[16] = {};
	clip[10] = 1000.0f / 999.9f;
	clip[11] = 1.0f;
	clip[14] = -0.1f * 1000.0f / 999.9f;
	assert(gun_mask_wanted(false, views::First, false, gun, clip));
	assert(!gun_mask_wanted(true, views::First, false, gun, clip));   // (a game with the game's own masks)
	assert(!gun_mask_wanted(false, views::Foot, false, gun, clip));
	assert(!gun_mask_wanted(false, views::Drive, false, gun, clip));
	assert(!gun_mask_wanted(false, views::Hold, false, gun, clip));
	assert(!gun_mask_wanted(false, views::First, true, gun, clip));    // (frozen)
	assert(!gun_mask_wanted(false, views::First, false, 0.0f, clip));  // (no distance)
	float oblique[16];
	memcpy(oblique, clip, sizeof(clip));
	oblique[11] = 0.7f;
	assert(!gun_mask_wanted(false, views::First, false, gun, oblique));  // (w is not z)
	float flat[16];
	memcpy(flat, clip, sizeof(clip));
	flat[14] = 0.0f;
	assert(!gun_mask_wanted(false, views::First, false, gun, flat));     // (orthographic: no distance in w)

	// 3b. Which HUD-less pictures the worked-out cover takes under a 10-bit back buffer: the ones hud_surface takes
	// (16-bit float, 10-bit), and the 8-bit picture the game tags with FSR off (90 B8G8R8A8_TYPELESS -> 87 UNORM; and
	// RGBA8 likewise). Not sRGB or 16-bit UNORM, not under an 8-bit back buffer, and hud_surface itself is unchanged
	// for the game's own HUD layer.
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_TYPELESS));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_TYPELESS));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_TYPELESS));
	assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM));
	assert(!hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB));
	assert(!hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM));
	assert(!hud_cover_surface(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_TYPELESS));
	assert(hud_cover_surface(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_TYPELESS));
	assert(!hud_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_TYPELESS));

	// 3c. Which warps take the one-step turn-only path (no depth read): the target camera stands exactly where the
	// picture's camera stands. A game without Streamline: when the eye does not move. Streamline 1.x: the mouse
	// turned the picture's own camera (next_here false) with nothing moving the eye; a frame aimed at the game's own
	// next camera only when both places are known and the same (a tenth of a millimetre).
	{
		const double zero[3] = {0, 0, 0}, step[3] = {0, 0.2, 0}, here[3] = {10, -3, 42}, same[3] = {10.00002, -3, 42}, apart[3] = {10.001, -3, 42};
		assert(pure_turn(true, false, false, zero, false, false, true, true, here, here));
		assert(!pure_turn(true, false, false, step, false, false, true, true, here, here));
		assert(!pure_turn(true, false, false, zero, true, false, true, true, here, here));
		assert(!pure_turn(true, false, true, zero, false, false, true, true, here, here));
		assert(pure_turn(false, true, false, zero, false, false, true, true, here, apart));
		assert(!pure_turn(false, true, false, step, false, false, true, true, here, here));
		assert(!pure_turn(false, true, false, zero, true, false, true, true, here, here));
		assert(!pure_turn(false, true, true, zero, false, false, true, true, here, here));
		assert(!pure_turn(false, false, false, zero, false, false, true, true, here, here));
		assert(pure_turn(false, true, false, zero, false, true, true, true, here, same));
		assert(!pure_turn(false, true, false, zero, false, true, true, true, here, apart));
		assert(!pure_turn(false, true, false, zero, false, true, false, true, here, here));
		assert(!pure_turn(false, true, false, zero, false, true, true, false, here, here));
		assert(!pure_turn(false, true, false, step, false, true, true, true, here, same));
	}

	// 4. A Streamline 1.x HUD-less tag, as the held layer: fresh, not copied, the game's texture and its state kept,
	// and no copy counted (the present's copy is counted by the present).
	Layer layer;
	alignas(16) uint8_t fake[16] = {};
	layer.tagged = 7;
	sl1_layer_tag(layer, reinterpret_cast<ID3D12Resource *>(fake), 0xC0);
	assert(layer.fresh && !layer.copied && layer.held == reinterpret_cast<ID3D12Resource *>(fake) && layer.held_state == 0xC0 && layer.tagged == 7);
	sl1_layer_tag(layer, nullptr, 0);
	assert(!layer.fresh && !layer.copied && layer.held == nullptr && layer.tagged == 7);

	// 4b. Formats the game's own HUD layer (its colour and alpha, buffer type 23) is taken as the HUD's cover in:
	// those with a real alpha channel of 8 bits or more (8-bit RGBA/BGRA, 16-bit float or UNORM, typeless forms
	// read as those). Not the 10-bit back-buffer format (2 bits of alpha), nor formats without alpha or sRGB.
	assert(hud_layer_format(DXGI_FORMAT_R8G8B8A8_UNORM) && hud_layer_format(DXGI_FORMAT_R8G8B8A8_TYPELESS));
	assert(hud_layer_format(DXGI_FORMAT_B8G8R8A8_UNORM) && hud_layer_format(DXGI_FORMAT_B8G8R8A8_TYPELESS));
	assert(hud_layer_format(DXGI_FORMAT_R16G16B16A16_FLOAT) && hud_layer_format(DXGI_FORMAT_R16G16B16A16_UNORM));
	assert(!hud_layer_format(DXGI_FORMAT_R10G10B10A2_UNORM) && !hud_layer_format(DXGI_FORMAT_R10G10B10A2_TYPELESS));
	assert(!hud_layer_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) && !hud_layer_format(DXGI_FORMAT_R16G16B16A16_UINT) && !hud_layer_format(DXGI_FORMAT_R8_UNORM));
	puts("PASS Streamline 1.x HUD-less parts: depth copy formats (stencil family), mask formats, gun-mask gate, tag as the held layer");
	fflush(stdout);
}

// Fills a depth texture of the stencil family the way a frame does: cleared to the far value, then a full-screen
// triangle cut to `rect` writes the near value as its depth (a pixel shader returning SV_Depth, no colour targets).
// (A buffer cannot be copied into a depth-stencil format, so the depth is drawn rather than uploaded.)
static void sl1_test_depth_draw(CalGpu &gpu, ID3D12Resource *depth, const D3D12_RECT &rect, float near_value, float far_value,
	ComPtr<ID3D12RootSignature> &signature, ComPtr<ID3D12PipelineState> &pso, ComPtr<ID3D12DescriptorHeap> &views)
{
	static const char SHADER[] =
		"cbuffer c : register(b0) { float d; };\n"
		"float4 vs(uint id : SV_VertexID) : SV_Position\n"
		"{\n"
		"	float2 q = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);\n"
		"	return float4(q, 0.0, 1.0);\n"
		"}\n"
		"void ps(out float z : SV_Depth) { z = d; }\n";
	ComPtr<ID3DBlob> vs, ps, blob, errors;
	assert(SUCCEEDED(D3DCompile(SHADER, sizeof(SHADER) - 1, "depth", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, &errors)));
	assert(SUCCEEDED(D3DCompile(SHADER, sizeof(SHADER) - 1, "depth", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, &errors)));
	D3D12_ROOT_PARAMETER param = {};
	param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	param.Constants.ShaderRegister = 0;
	param.Constants.Num32BitValues = 1;
	param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_ROOT_SIGNATURE_DESC rs = {};
	rs.NumParameters = 1;
	rs.pParameters = &param;
	rs.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	// (The root signature, the pipeline and the view's heap are the caller's to keep until the card is done.)
	assert(SUCCEEDED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)));
	assert(SUCCEEDED(gpu.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature))));
	D3D12_GRAPHICS_PIPELINE_STATE_DESC state = {};
	state.pRootSignature = signature.Get();
	state.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
	state.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
	state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	state.RasterizerState.DepthClipEnable = TRUE;
	state.DepthStencilState.DepthEnable = TRUE;
	state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	state.SampleMask = UINT_MAX;
	state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	state.NumRenderTargets = 0;
	state.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	state.SampleDesc.Count = 1;
	assert(SUCCEEDED(gpu.device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pso))));
	D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
	assert(SUCCEEDED(gpu.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views))));
	D3D12_DEPTH_STENCIL_VIEW_DESC dsv = {};
	dsv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	gpu.device->CreateDepthStencilView(depth, &dsv, views->GetCPUDescriptorHandleForHeapStart());
	D3D12_RESOURCE_BARRIER to_depth = transition(depth, REST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
	gpu.list->ResourceBarrier(1, &to_depth);
	// (A depth-stencil view's handle goes straight to the output-merger calls; it is not a shader-visible heap to set.)
	const D3D12_CPU_DESCRIPTOR_HANDLE dsv_handle = views->GetCPUDescriptorHandleForHeapStart();
	gpu.list->OMSetRenderTargets(0, nullptr, FALSE, &dsv_handle);
	gpu.list->ClearDepthStencilView(dsv_handle, D3D12_CLEAR_FLAG_DEPTH, far_value, 0, 0, nullptr);
	D3D12_VIEWPORT viewport = {0.0f, 0.0f, static_cast<float>(depth->GetDesc().Width), static_cast<float>(depth->GetDesc().Height), 0.0f, 1.0f};
	gpu.list->RSSetViewports(1, &viewport);
	gpu.list->RSSetScissorRects(1, &rect);
	gpu.list->SetGraphicsRootSignature(signature.Get());
	gpu.list->SetPipelineState(pso.Get());
	UINT bits = 0;
	memcpy(&bits, &near_value, sizeof(bits));
	gpu.list->SetGraphicsRoot32BitConstant(0, bits, 0);
	gpu.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	gpu.list->DrawInstanced(3, 1, 0, 0);
}

static void test_sl1_hud_and_gun_warp()
{
	CalGpu gpu;
	g_device = gpu.device.Get();
	g_list_device = gpu.device;
	g_fence = gpu.fence;
	g_passes_tried = g_passes = false;
	g_mask_like[0] = g_mask_like[1] = 0;

	const uint32_t W = 96, H = 56;
	const float near_z = 0.1f, far_z = 1000.0f, gun = 0.75f;
	float clip[16] = {};
	clip[0] = static_cast<float>(H) / static_cast<float>(W);
	clip[5] = 1.0f;
	clip[10] = far_z / (far_z - near_z);
	clip[11] = 1.0f;
	clip[14] = -near_z * far_z / (far_z - near_z);
	const auto depth_at = [&](float metres) { return clip[10] + clip[14] / metres; };
	const float nearest = clip[10] + clip[14] / gun;
	assert(depth_at(0.3f) < nearest && nearest < depth_at(8.0f));

	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	const double deg = 3.14159265358979323846 / 180.0;
	const Axes cam1 = rest, cam2 = turned(rest, 5.0 * deg, 1.5 * deg);

	const auto in_hud = [](uint32_t x, uint32_t y) { return x < 10 && y < 10; };
	const uint32_t gun_x0 = W / 2 - 8, gun_x1 = W / 2 + 8, gun_y0 = H - 14, gun_y1 = H - 4;
	const auto in_gun = [&](uint32_t x, uint32_t y) { return x >= gun_x0 && x < gun_x1 && y >= gun_y0 && y < gun_y1; };
	const auto background = [](uint32_t x, uint32_t y, uint8_t rgb[3]) {
		rgb[0] = static_cast<uint8_t>(40 + (x * 7) % 160);
		rgb[1] = static_cast<uint8_t>(40 + (y * 9) % 160);
		rgb[2] = static_cast<uint8_t>(30 + ((x + y) * 3) % 100);
	};
	const size_t pixels_n = static_cast<size_t>(W) * H;
	std::vector<uint8_t> picture(pixels_n * 4), scene8(pixels_n * 4);
	std::vector<double> scene_tex(pixels_n * 4);
	size_t hud_n = 0, gun_n = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const size_t i = static_cast<size_t>(y) * W + x;
			uint8_t rgb[3];
			background(x, y, rgb);
			for (int c = 0; c < 3; c++)
			{
				// The picture without the HUD is the background everywhere.
				scene8[i * 4 + c] = rgb[c];
				scene_tex[i * 4 + c] = rgb[c] / 255.0;
				// The game's picture has the HUD over it: pure white, so its cover works out to exactly one.
				picture[i * 4 + c] = in_hud(x, y) ? 255 : rgb[c];
			}
			scene8[i * 4 + 3] = picture[i * 4 + 3] = 255;
			scene_tex[i * 4 + 3] = 1.0;
			hud_n += in_hud(x, y);
			gun_n += in_gun(x, y);
		}
	// The game's depth as a game makes it: the stencil family, with a depth view. (A buffer cannot be copied into a
	// depth-stencil format, so it is made the way a frame makes it: cleared to the far value, then the gun's region
	// drawn over with the near value.)
	ComPtr<ID3D12Resource> game_depth = texture(DXGI_FORMAT_R32G8X24_TYPELESS, W, H, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
	ComPtr<ID3D12Resource> scene = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
	g_colour = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
	assert(game_depth && scene && g_colour);
	cal_upload(gpu, scene.Get(), scene8.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	cal_upload(gpu, g_colour.Get(), picture.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	const D3D12_RECT gun_rect = {static_cast<LONG>(gun_x0), static_cast<LONG>(gun_y0), static_cast<LONG>(gun_x1), static_cast<LONG>(gun_y1)};
	ComPtr<ID3D12RootSignature> draw_signature;
	ComPtr<ID3D12PipelineState> draw_pso;
	ComPtr<ID3D12DescriptorHeap> draw_views;
	sl1_test_depth_draw(gpu, game_depth.Get(), gun_rect, depth_at(0.3f), depth_at(8.0f), draw_signature, draw_pso, draw_views);
	gpu.finish();
	draw_views.Reset();
	draw_pso.Reset();
	draw_signature.Reset();

	// 1. The depth copied into the add-on's own, as Streamline 1.x's tag leads to it; the copy is read as its float plane.
	for (ComPtr<ID3D12Resource> &old : g_depth)
		old.Reset();
	memset(g_depth_like, 0, sizeof(g_depth_like));
	for (Frame &frame : g_frames)
		frame.depth = -1;
	g_depth_tag = DepthTag{};
	g_depth_tag.texture = game_depth.Get();
	g_depth_tag.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
	g_depth_tag.size[0] = W;
	g_depth_tag.size[1] = H;
	copy_depth(5, gpu.list.Get());
	gpu.finish();
	g_depth_tag = DepthTag{};
	Frame &frame = frame_for(5);
	assert(frame.index == 5 && frame.depth >= 0 && frame.depth_size[0] == W && frame.depth_size[1] == H);
	ID3D12Resource *const copied_depth = g_depth[frame.depth].Get();
	assert(copied_depth->GetDesc().Format == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS);

	// 2. The gun's mask from that depth: every pixel of the gun's region (nearer than the distance) marked, no other.
	assert(pass_objects());
	assert(work_out_mask(gpu.list.Get(), g_own[0], copied_depth, nearest, false));
	gpu.finish();
	const std::vector<uint8_t> mask = hold_download(gpu, g_mask.Get(), W, H);
	size_t marked = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			// (hold_download returns each row as W * 4 bytes read from the row's start: a one-byte texel at x is byte x.)
			const uint8_t v = mask[static_cast<size_t>(y) * W * 4 + x];
			assert(v == (in_gun(x, y) ? 255 : 0));
			marked += v == 255;
		}
	assert(marked == gun_n && gun_n > 0);

	// 3. The HUD's cover from the picture with the HUD against the picture without it: one under the HUD, none elsewhere.
	assert(cover_objects(W, H));
	work_out_cover(gpu.list.Get(), g_own[0], g_colour.Get(), scene.Get(), W, H);
	gpu.finish();
	const std::vector<uint8_t> cover = hold_download(gpu, g_cover.Get(), W, H);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const uint8_t a = cover[(static_cast<size_t>(y) * W + x) * 4 + 3];
			if (in_hud(x, y))
				assert(a >= 254);
			else
				assert(a == 0);
		}

	// 3b. The cover from an 8-bit HUD-less picture the way the game tags it with FSR off (B8G8R8A8, readable 87)
	// against the frame with the HUD in the back buffer's format (R10G10B10A2, 10-bit): one picture at two
	// precisions. The HUD (white in the 10-bit frame) is covered; the background, equal to within one 8-bit step
	// (0.5/1023 + 0.5/255 = 0.0025 < 1.5/255), is not.
	{
		std::vector<uint32_t> shown10(pixels_n);
		std::vector<uint8_t> bgra(pixels_n * 4);
		for (size_t i = 0; i < pixels_n; i++)
		{
			const uint32_t r = (picture[i * 4 + 0] * 1023u + 127u) / 255u, g = (picture[i * 4 + 1] * 1023u + 127u) / 255u,
				b = (picture[i * 4 + 2] * 1023u + 127u) / 255u;
			shown10[i] = r | (g << 10) | (b << 20) | (1023u << 30);
			bgra[i * 4 + 0] = scene8[i * 4 + 2];
			bgra[i * 4 + 1] = scene8[i * 4 + 1];
			bgra[i * 4 + 2] = scene8[i * 4 + 0];
			bgra[i * 4 + 3] = 255;
		}
		assert(hud_cover_surface(DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B8G8R8A8_TYPELESS));
		ComPtr<ID3D12Resource> shown_tex = texture(DXGI_FORMAT_R10G10B10A2_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		ComPtr<ID3D12Resource> scene_bgra = texture(DXGI_FORMAT_B8G8R8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(shown_tex && scene_bgra);
		cal_upload(gpu, shown_tex.Get(), shown10.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R10G10B10A2_UNORM);
		cal_upload(gpu, scene_bgra.Get(), bgra.data(), W * 4, W, W * 4, H, DXGI_FORMAT_B8G8R8A8_UNORM);
		assert(cover_objects(W, H));
		work_out_cover(gpu.list.Get(), g_own[0], shown_tex.Get(), scene_bgra.Get(), W, H);
		gpu.finish();
		const std::vector<uint8_t> cover8 = hold_download(gpu, g_cover.Get(), W, H);
		size_t covered8 = 0;
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				const uint8_t a = cover8[(static_cast<size_t>(y) * W + x) * 4 + 3];
				assert(a == (in_hud(x, y) ? 255 : 0));
				covered8 += a == 255;
			}
		assert(covered8 == hud_n);
	}

	// 4. The composite: the picture without the HUD warped by a pure turn, the HUD's cover and the gun's mask read
	// beside it; the depth is the stencil family's float plane (a view on it has to be valid for the warp to run).
	ShaderWarp sw;
	const bool ready = sw.init(gpu.device.Get(), L"");
	if (!ready)
		printf("  shader warp init failed: %s\n", sw.status().c_str());
	assert(ready);
	ComPtr<ID3D12Resource> out = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	assert(out);
	float view1[16], view2[16];
	world_to_view(cam1, view1);
	world_to_view(cam2, view2);
	WarpInputs in;
	in.colour = scene.Get();
	in.depth = copied_depth;
	in.output = out.Get();
	in.backbuffer = g_colour.Get();
	in.uiColorAlpha = g_cover.Get();
	in.noWarpMask = g_mask.Get();
	in.width = W;
	in.height = H;
	in.depthWidth = W;
	in.depthHeight = H;
	in.depthInverted = false;
	in.maskWidth = W;
	in.maskHeight = H;
	in.renderedWorldToView = view1;
	in.renderedViewToClip = clip;
	in.targetWorldToView = view2;
	in.targetViewToClip = clip;
	in.rotationOnly = true;
	D3D12_RESOURCE_BARRIER barrier = transition(out.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	gpu.list->ResourceBarrier(1, &barrier);
	assert(sw.evaluate(gpu.list.Get(), in));
	barrier = transition(out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	gpu.list->ResourceBarrier(1, &barrier);
	const std::vector<uint8_t> got = hold_download(gpu, out.Get(), W, H);

	// Where the target camera's pixel finds its content in frame 1 (one step for a pure turn, as the shader maps it).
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
	const double slack = 2.0 / 255.0, differs = 4.0 / 255.0, edge_eps = 1e-4;
	const double dither_reach = std::max(1.0, W * 32.0 / 2160.0) + 1.0;
	std::vector<uint8_t> hole(pixels_n, 0), fuzzy(pixels_n, 0);
	std::vector<double> ref(pixels_n * 4);
	const auto own_of = [&](size_t i, double o[4]) {
		for (int c = 0; c < 4; c++)
			o[c] = picture[i * 4 + c] / 255.0;
	};
	// What each pixel would be with neither the HUD's cover nor the gun's mask: the HUD-less picture at its source
	// (the CPU reference of the bicubic), or the game's own pixel where the turn reaches outside the picture.
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const size_t i = static_cast<size_t>(y) * W + x;
			double u = 0, v = 0;
			source_of(x, y, u, v);
			const bool outside = u < -edge_eps || u > 1.0 + edge_eps || v < -edge_eps || v > 1.0 + edge_eps;
			if (outside || u < edge_eps || u > 1.0 - edge_eps || v < edge_eps || v > 1.0 - edge_eps)
			{
				hole[i] = outside;
				fuzzy[i] = 1;
			}
			if (outside)
				own_of(i, &ref[i * 4]);
			else
				cal_bicubic(scene_tex.data(), W, H, u, v, &ref[i * 4]);
		}
	const double rceil = std::ceil(dither_reach);
	std::vector<uint8_t> near_hole(pixels_n, 0);
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			if (hole[static_cast<size_t>(y) * W + x])
				continue;
			for (int dy = -static_cast<int>(rceil); dy <= static_cast<int>(rceil) && !near_hole[static_cast<size_t>(y) * W + x]; dy++)
				for (int dx = -static_cast<int>(rceil); dx <= static_cast<int>(rceil); dx++)
				{
					const int hx = static_cast<int>(x) + dx, hy = static_cast<int>(y) + dy;
					if (hx < 0 || hy < 0 || hx >= static_cast<int>(W) || hy >= static_cast<int>(H))
						continue;
					if (hole[static_cast<size_t>(hy) * W + hx] && std::hypot(static_cast<double>(dx), static_cast<double>(dy)) <= dither_reach)
					{
						near_hole[static_cast<size_t>(y) * W + x] = 1;
						break;
					}
				}
		}
	const auto near_to = [&](const uint8_t *a, const double b[4]) {
		double worst = 0;
		for (int c = 0; c < 4; c++)
			worst = std::max(worst, std::fabs(a[c] / 255.0 - b[c]));
		return worst;
	};
	size_t warped = 0, warped_moved = 0, held_hud = 0, held_gun = 0, fell_back = 0, hud_exact = 0, gun_exact = 0;
	double worst_warped = 0, worst_own = 0;
	for (uint32_t y = 0; y < H; y++)
		for (uint32_t x = 0; x < W; x++)
		{
			const size_t i = static_cast<size_t>(y) * W + x;
			const uint8_t *const g = &got[i * 4];
			double own[4];
			own_of(i, own);
			assert(g[3] == 255);
			const bool moved = near_to(&picture[i * 4], &ref[i * 4]) > differs;
			if (in_hud(x, y))
			{
				// The HUD's pixel: the game's own, exactly.
				for (int c = 0; c < 4; c++)
					assert(g[c] == picture[i * 4 + c]);
				hud_exact++;
				held_hud += moved;
				continue;
			}
			if (in_gun(x, y))
			{
				// The gun's pixel: the game's own frame there, exactly, where the warp would have moved it.
				for (int c = 0; c < 4; c++)
					assert(g[c] == picture[i * 4 + c]);
				gun_exact++;
				held_gun += moved;
				continue;
			}
			// The rest: the HUD-less picture warped, or (at a hole, or within the dither's reach of one) the own pixel.
			const bool maybe = hole[i] || fuzzy[i] || near_hole[i];
			if (maybe)
			{
				const double to_ref = near_to(g, &ref[i * 4]), to_own = near_to(g, own);
				assert(to_ref <= slack || to_own <= slack);
				if (to_ref <= slack)
				{
					warped++;
					worst_warped = std::max(worst_warped, to_ref);
					warped_moved += moved;
				}
				else
				{
					fell_back++;
					worst_own = std::max(worst_own, to_own);
				}
				continue;
			}
			const double d = near_to(g, &ref[i * 4]);
			assert(d <= slack);
			warped++;
			worst_warped = std::max(worst_warped, d);
			warped_moved += moved;
		}
	printf("  SL1 HUD + gun on WARP: HUD %zu of %zu exact (%zu held where the warp would move them), gun %zu of %zu exact (%zu held), "
		"warped %zu (%zu moved, worst %.4f), fell back %zu (worst %.4f)\n",
		hud_exact, hud_n, held_hud, gun_exact, gun_n, held_gun, warped, warped_moved, worst_warped, fell_back, worst_own);
	fflush(stdout);
	assert(hud_exact == hud_n && gun_exact == gun_n);
	assert(held_gun > gun_n / 2);   // (the gun's region is one the warp would have moved: the mask is what holds it)
	assert(held_hud > 0);           // (and the HUD's too: the cover is what holds it)
	assert(warped_moved > pixels_n / 2);
	// (Show the masked pixels matter: without the mask those gun pixels would have warped.)
	{
		size_t would_move = 0;
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
				if (in_gun(x, y))
				{
					const size_t i = static_cast<size_t>(y) * W + x;
					would_move += near_to(&picture[i * 4], &ref[i * 4]) > differs;
				}
		assert(would_move > gun_n / 2);
	}

	// 5. A Streamline 1.x tag of the game's HUD layer (buffer type 23, UIColorAndAlpha): an 8-bit texture is taken
	// as the HUD layer and held until the present; a 10-bit back-buffer texture is refused (its alpha has 2 bits
	// only), so the cover is worked out as before.
	{
		const Layer saved = g_ui;
		ComPtr<ID3D12Resource> ui_rgba8 = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		ComPtr<ID3D12Resource> ui_r10 = texture(DXGI_FORMAT_R10G10B10A2_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(ui_rgba8 && ui_r10);
		const uint32_t extent[4] = {0, 0, W, H};
		sl1_set_tag(ui_rgba8.Get(), 0xC0, sl::BUFFER_UI, 0, extent);
		assert(g_ui.fresh && !g_ui.copied && g_ui.held == ui_rgba8.Get() && g_ui.held_state == 0xC0 && g_ui.tagged == saved.tagged);
		sl1_set_tag(ui_r10.Get(), 0xC0, sl::BUFFER_UI, 0, extent);
		assert(!g_ui.fresh && !g_ui.copied && g_ui.held == nullptr && g_ui.tagged == saved.tagged);
		g_ui = saved;
	}

	// 6. The stretched HUD-less picture with the game's own HUD layer (the game tags both): the layer's alpha and the
	// gate cover the HUD, and the picture to warp (g_scene_full) is the frame's own pixels wherever neither marks
	// the pixel and the stretched picture where the layer has any alpha (opaque or partial: the scene under it) or
	// the gate found HUD the layer missed (a marker that is in the frame only). The gate's cover (g_cover) marks
	// that marker too, so the warp holds it with the layer's alpha, which is 0 there.
	{
		const uint32_t SW = W / 2, SH = H / 2;
		const auto in_a = [](uint32_t x, uint32_t y) { return x >= 4 && x < 20 && y >= 4 && y < 20; };      // (opaque, in the layer)
		const auto in_b = [](uint32_t x, uint32_t y) { return x >= 24 && x < 40 && y >= 4 && y < 20; };    // (alpha 85 in the layer)
		const auto in_c = [](uint32_t x, uint32_t y) { return x >= 62 && x < 72 && y >= 30 && y < 40; };   // (in the frame only)
		const auto ground = [](uint32_t sx, uint32_t sy, uint8_t rgb[3]) {
			rgb[0] = static_cast<uint8_t>(40 + (sx * 3) % 90);
			rgb[1] = static_cast<uint8_t>(50 + (sy * 5) % 80);
			rgb[2] = static_cast<uint8_t>(30 + ((sx + sy) * 2) % 80);
		};
		std::vector<uint8_t> small8(static_cast<size_t>(SW) * SH * 4), frame8(pixels_n * 4), layer8(pixels_n * 4);
		for (uint32_t sy = 0; sy < SH; sy++)
			for (uint32_t sx = 0; sx < SW; sx++)
			{
				uint8_t rgb[3];
				ground(sx, sy, rgb);
				const size_t i = static_cast<size_t>(sy) * SW + sx;
				for (int c = 0; c < 3; c++)
					small8[i * 4 + c] = rgb[c];
				small8[i * 4 + 3] = 255;
			}
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				uint8_t rgb[3];
				ground(x / 2, y / 2, rgb);
				const size_t i = static_cast<size_t>(y) * W + x;
				for (int c = 0; c < 3; c++)
				{
					// (The frame: plain ground, the HUD over it in A and C (white), in B at alpha 85 - a third of it.)
					frame8[i * 4 + c] = in_a(x, y) || in_c(x, y) ? 255 : in_b(x, y) ? static_cast<uint8_t>((255 + 2 * rgb[c]) / 3) : rgb[c];
					layer8[i * 4 + c] = in_a(x, y) ? 255 : in_b(x, y) ? 85 : 0;
				}
				frame8[i * 4 + 3] = 255;
				layer8[i * 4 + 3] = in_a(x, y) ? 255 : in_b(x, y) ? 85 : 0;
			}
		ComPtr<ID3D12Resource> held_small = texture(DXGI_FORMAT_R8G8B8A8_UNORM, SW, SH, D3D12_RESOURCE_FLAG_NONE);
		ComPtr<ID3D12Resource> frame_tex = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		ComPtr<ID3D12Resource> layer_tex = texture(DXGI_FORMAT_R8G8B8A8_UNORM, W, H, D3D12_RESOURCE_FLAG_NONE);
		assert(held_small && frame_tex && layer_tex);
		cal_upload(gpu, held_small.Get(), small8.data(), SW * 4, SW, SW * 4, SH, DXGI_FORMAT_R8G8B8A8_UNORM);
		cal_upload(gpu, frame_tex.Get(), frame8.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		cal_upload(gpu, layer_tex.Get(), layer8.data(), W * 4, W, W * 4, H, DXGI_FORMAT_R8G8B8A8_UNORM);
		// (The picture without the HUD, stretched into the frame's size: `scene` still holds section 3's background.)
		assert(work_out_stretched(gpu.list.Get(), g_own[0], frame_tex.Get(), held_small.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, scene.Get(), W, H, layer_tex.Get()));
		gpu.finish();
		const std::vector<uint8_t> grown = hold_download(gpu, g_scene_full.Get(), W, H);
		const std::vector<uint8_t> gate_small = hold_download(gpu, g_cover_gate.Get(), SW, SH);
		const std::vector<uint8_t> gate_full = hold_download(gpu, g_cover.Get(), W, H);
		const auto diff = [](int p, int q) { return p > q ? p - q : q - p; };
		size_t own_px = 0, a_n = 0, b_n = 0, c_n = 0, stretched_a = 0, stretched_b = 0, stretched_c = 0, marker_cover = 0, gate_cells = 0;
		for (uint32_t y = 0; y < H; y++)
			for (uint32_t x = 0; x < W; x++)
			{
				const size_t i = static_cast<size_t>(y) * W + x;
				bool is_small = true, is_frame = true;
				for (int c = 0; c < 3; c++)
				{
					is_small = is_small && diff(grown[i * 4 + c], scene8[i * 4 + c]) <= 1;
					is_frame = is_frame && diff(grown[i * 4 + c], frame8[i * 4 + c]) <= 1;
				}
				if (in_a(x, y)) { a_n++; stretched_a += is_small; }
				else if (in_b(x, y)) { b_n++; stretched_b += is_small; }
				else if (in_c(x, y)) { c_n++; stretched_c += is_small; }
				else
				{
					// (Neither the layer nor the gate marks it: the frame's own pixel, as the frame has it.)
					assert(is_frame && diff(grown[i * 4 + 3], 255) <= 1);
					own_px++;
				}
			}
		for (uint32_t sy = 0; sy < SH; sy++)
			for (uint32_t sx = 0; sx < SW; sx++)
			{
				// (The gate at the small size: set in the cells where the frame has the HUD (A, B) or the marker (C),
				// clear everywhere else. Its cells are in the frame's own HUD too; the layer's alpha is what holds those.)
				const bool hud_cell = (sx >= 2 && sx < 10 && sy >= 2 && sy < 10) || (sx >= 12 && sx < 20 && sy >= 2 && sy < 10) ||
					(sx >= 31 && sx < 36 && sy >= 15 && sy < 20);
				const uint8_t g = gate_small[(static_cast<size_t>(sy) * SW + sx) * 4 + 3];
				if (hud_cell) { assert(g > 230); gate_cells++; }
				else assert(g == 0);
			}
		for (uint32_t y = 30; y < 40; y++)
			for (uint32_t x = 62; x < 72; x++)
				marker_cover += gate_full[(static_cast<size_t>(y) * W + x) * 4 + 3] > 230;
		printf("  SL1 stretched picture with the game's HUD layer: frame's own pixels %zu as shown; stretched under opaque HUD %zu of %zu, under partial (alpha 85) %zu of %zu, under the marker the layer missed %zu of %zu; gate cells %zu, marker pixels in the gate's cover %zu\n",
			own_px, stretched_a, a_n, stretched_b, b_n, stretched_c, c_n, gate_cells, marker_cover);
		fflush(stdout);
		assert(own_px > pixels_n / 2);
		assert(a_n > 0 && stretched_a == a_n);
		assert(b_n > 0 && stretched_b == b_n);
		assert(c_n > 0 && stretched_c == c_n && gate_cells == 153 && marker_cover == 100);
	}

	// (Put the shared state back for the tests that follow, as test_hold_hud does.)
	g_depth_tag = DepthTag{};
	for (ComPtr<ID3D12Resource> &old : g_depth)
		old.Reset();
	memset(g_depth_like, 0, sizeof(g_depth_like));
	for (Frame &f : g_frames)
		f.depth = -1;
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
	g_cover.Reset();
	g_mask.Reset();
	g_mask_like[0] = g_mask_like[1] = 0;
	g_colour.Reset();
	g_fence.Reset();
	g_list_device.Reset();
	g_device = nullptr;
	puts("PASS Streamline 1.x HUD + gun on WARP: stencil-family depth copied and read, gun masked, HUD covered, both pixels the game's own, rest warped");
}
