#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "calibration.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The state the calibration's luma grid is left in between captures (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see calibration.h).
static CalibrationHost cal_host;

void calibration_bind(const CalibrationHost &binding)
{
	cal_host = binding;
}

// One line of the add-on's log, the same formatter the add-on uses.
static void say(const char *format, ...)
{
	char text[1400];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	host::log_info(text);
}

// --- The turn per mouse count, measured from the picture (games without Streamline) ------------------
//
// The guess a game without Streamline runs on turns the view `TurnDegreesPerCount` degrees for every count of
// mouse movement. That number is different for every game and every sensitivity, so the add-on measures it: each
// frame being presented is reduced on the card to a small grid of brightness values (LUMA_SOURCE, CAL_GX by
// CAL_GY cells), the grid is read back once the card is done, and two frames in a row are compared. A camera that
// only turns moves a cell at (cx, cy) from the grid's middle (cells, x right, y up):
//   yaw   (turning right) moves it left by yaw * (fx + cx^2 / fx), and down by pitch * cx cy / fy;
//   pitch (turning up)    moves it down by pitch * (fy + cy^2 / fy), and left by yaw * cx cy / fx,
// where fx and fy are the guessed focal length in cells (focal_px * CAL_GX / width). The yaw and pitch that make
// the next grid out of this one are searched for, and their size over the mouse counts the frame was drawn for is
// one measurement of the turn per count. A frame at 30 fps often turns by only a fraction of a cell, so the
// measurement is made against the oldest recent frame (up to CAL_KEEP of them) whose mouse totals differ by a
// baseline that, at the current guess, predicts a turn of CAL_BASE_DEG to CAL_BASE_MOST_DEG. The middle half of the
// last CAL_MANY measurements is kept; when it is tight, the menu's value is moved towards its middle. Only a
// measurement that explains the two frames much better than no turn at all counts (and not one at the edge of what
// is searched), so a still picture or a cut leaves the value where it is. Switch: TurnAutoCalibrate in the ini, or
// the menu's tick box; dragging the turn slider there switches it off too.

static const char LUMA_SOURCE[] =
	"Texture2D<float4> picture : register(t0);\n"
	"RWTexture2D<float> luma : register(u0);\n"
	"SamplerState linear_clamp : register(s0);\n"
	"cbuffer how : register(b0) { float4 grid; }\n"  // xy: cells
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint2 at = id.xy;\n"
	"	if (at.x >= uint(grid.x) || at.y >= uint(grid.y))\n"
	"		return;\n"
	"	float sum = 0.0;\n"
	"	for (int j = 0; j < 8; j++)\n"
	"		for (int i = 0; i < 8; i++)\n"
	"		{\n"
	"			float2 uv = (float2(at) + (float2(i, j) + 0.5) / 8.0) / grid.xy;\n"
	"			float3 c = picture.SampleLevel(linear_clamp, uv, 0).rgb;\n"
	"			sum += dot(c, float3(0.299, 0.587, 0.114));\n"
	"		}\n"
	"	luma[at] = sum / 64.0;\n"
	"}\n";

CalState g_cal;

// (Everything the calibration keeps, let go: for the tests, and for a clean start with a new card. The caller
// makes sure no capture is still on the card.)
void cal_forget_all()
{
	g_cal.tried = g_cal.ready = g_cal.good = false;
	g_cal.signature.Reset();
	g_cal.pipeline.Reset();
	for (int i = 0; i < CAL_SLOTS; i++)
	{
		g_cal.slot[i].grid.Reset();
		g_cal.slot[i].readback.Reset();
		g_cal.slot[i].views.Reset();
		g_cal.slot[i].sent = 0;
		g_cal.pending[i] = CalPending{};
	}
	g_cal.pending_n = 0;
	for (int i = 0; i < CAL_KEEP; i++)
		g_cal.window[i] = CalSnap{};
	g_cal.win_n = g_cal.win_at = 0;
	memset(g_cal.est, 0, sizeof(g_cal.est));
	memset(g_cal.weight, 0, sizeof(g_cal.weight));
	g_cal.est_at = g_cal.est_have = 0;
	g_cal.pairs = g_cal.rejected = g_cal.captures = g_cal.measured = 0;
	g_cal.seq = 0;
	g_cal.ring_low = g_cal.ring_mid = g_cal.ring_high = 0;
	g_cal.target = 0;
	g_cal.saved = g_cal.said = 0;
	g_cal.saved_us = g_cal.said_us = g_cal.heartbeat_us = g_cal.first_us = 0;
	g_cal.have_saved = false;
}

// The pass that reduces a picture to the grid (made once, on the first capture).
static bool cal_objects()
{
	if (g_cal.tried)
		return g_cal.ready;
	g_cal.tried = true;
	ID3D12Device *device = cal_host.list_device->Get();
	if (device == nullptr)
		return false;
	ComPtr<ID3DBlob> code, errors, blob;
	if (FAILED(D3DCompile(LUMA_SOURCE, sizeof(LUMA_SOURCE) - 1, "luma", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass that measures the turn from the picture did not compile: %s",
			errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	D3D12_DESCRIPTOR_RANGE ranges[2] = {};
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = 1;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = 1;
	D3D12_ROOT_PARAMETER parameters[2] = {};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[0].DescriptorTable.NumDescriptorRanges = 2;
	parameters[0].DescriptorTable.pDescriptorRanges = ranges;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[1].Constants.ShaderRegister = 0;
	parameters[1].Constants.Num32BitValues = 4;
	D3D12_STATIC_SAMPLER_DESC sampler = {};
	sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ShaderRegister = 0;
	sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	D3D12_ROOT_SIGNATURE_DESC desc = {};
	desc.NumParameters = 2;
	desc.pParameters = parameters;
	desc.NumStaticSamplers = 1;
	desc.pStaticSamplers = &sampler;
	if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
		FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_cal.signature))))
		return false;
	D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
	state.pRootSignature = g_cal.signature.Get();
	state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_cal.pipeline))))
		return false;
	g_cal.ready = true;
	return true;
}

// One slot's grid, its readback buffer and its two views (made once).
static bool cal_slot_objects(CalSlot &s)
{
	if (s.grid != nullptr)
		return true;
	ID3D12Device *device = cal_host.list_device->Get();
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = CAL_GX;
	desc.Height = CAL_GY;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.Format = DXGI_FORMAT_R32_FLOAT;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, REST, nullptr, IID_PPV_ARGS(&s.grid))))
		return false;
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = static_cast<uint64_t>(CAL_PITCH) * CAL_GY;
	buffer.Height = 1;
	buffer.DepthOrArraySize = 1;
	buffer.MipLevels = 1;
	buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s.readback))))
		return false;
	D3D12_DESCRIPTOR_HEAP_DESC views = {};
	views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	views.NumDescriptors = 2;
	views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	return SUCCEEDED(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&s.views)));
}

// A slot not on the card and not waiting to be read back, or -1.
static int cal_free_slot()
{
	for (int i = 0; i < CAL_SLOTS; i++)
	{
		bool used = g_cal.slot[i].sent != 0;
		for (int j = 0; j < g_cal.pending_n && !used; j++)
			used = g_cal.pending[j].slot == i;
		if (!used)
			return i;
	}
	return -1;
}

// A cell of the old grid that is looked at, the direction it is in (camera right, up and forward = 1) and the
// focal length in cells. A camera turned by `yaw` (right) and then `pitch` (up) sees that direction at:
//   X1 = (X cos(yaw) - sin(yaw)) / (X sin(yaw) + cos(yaw)),  Y1 = Y / (X sin(yaw) + cos(yaw));
//   X2 = X1 / (Y1 sin(pitch) + cos(pitch)),  Y2 = (Y1 cos(pitch) - sin(pitch)) / (Y1 sin(pitch) + cos(pitch));
// which is the exact projection, not the small-angle approximation (that one reads a turn of several degrees a
// little short, which would leave the measured sensitivity low).
struct CalSample
{
	float x, y, o, w, X, Y, cx, cy, fx, fy;
};

// How badly `new_n` (normalised: zero mean, unit spread) fits `old` turned by `yaw` and `pitch`: a weighted mean
// of the squared differences at the samples that stay in the picture, each capped at 4. A cell that moved out of
// the picture says nothing either way and is left out (counting it as a miss would make every turn look worse
// than no turn, and the fit would come out short); `seen` is the share of the weight that stayed in. The weights
// come from how much there is at the old cell to match by (its gradient), so flat areas and sky hardly count.
static double cal_cost(const CalSample *samples, int n, const float *new_n, double yaw, double pitch, double *seen = nullptr)
{
	const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
	double sum = 0, weights = 0, all = 0;
	for (int i = 0; i < n; i++)
	{
		const CalSample &s = samples[i];
		all += s.w;
		const double d1 = s.X * sy + cy;
		const double X1 = (s.X * cy - sy) / d1, Y1 = s.Y / d1;
		const double d2 = Y1 * sp + cp;
		const double X2 = X1 / d2, Y2 = (Y1 * cp - sp) / d2;
		const float px = s.x + static_cast<float>(s.fx * X2 - s.cx);
		const float py = s.y - static_cast<float>(s.fy * Y2 - s.cy);
		if (!(px >= 0.0f) || px > CAL_GX - 1.001f || !(py >= 0.0f) || py > CAL_GY - 1.001f)
			continue;
		weights += s.w;
		const int ix = static_cast<int>(px), iy = static_cast<int>(py);
		const float tx = px - ix, ty = py - iy;
		const float *const row0 = new_n + iy * CAL_GX + ix, *const row1 = row0 + CAL_GX;
		const float v = (row0[0] * (1.0f - tx) + row0[1] * tx) * (1.0f - ty) + (row1[0] * (1.0f - tx) + row1[1] * tx) * ty;
		const float r = v - s.o;
		const float r2 = r * r;
		sum += s.w * (r2 < 4.0f ? r2 : 4.0f);
	}
	if (seen != nullptr)
		*seen = all > 0 ? weights / all : 0.0;
	return weights > 0 ? sum / weights : 1e9;
}

// Zero mean and unit spread, so two frames of different brightness compare by what is in them.
bool cal_normalise(const float *grid, float *out)
{
	double sum = 0, sum2 = 0;
	for (uint32_t i = 0; i < CAL_CELLS; i++)
	{
		sum += grid[i];
		sum2 += static_cast<double>(grid[i]) * grid[i];
	}
	const double mean = sum / CAL_CELLS, variance = sum2 / CAL_CELLS - mean * mean;
	if (!(variance > 1e-4))
		return false;
	const float inv = static_cast<float>(1.0 / std::sqrt(variance));
	for (uint32_t i = 0; i < CAL_CELLS; i++)
		out[i] = static_cast<float>((grid[i] - mean) * inv);
	return true;
}

// The yaw and pitch (radians) that turn `old_grid` into `new_grid` the best, out of turns up to 12 degrees in
// each direction: a coarse search over the whole reach at 1.5 degrees, then five 5 by 5 grids around the winner
// down to steps of 0.006 degrees. `still` is the cost of no turn at all, `share` how much of the picture has
// something to match.
static bool cal_measure(const float *old_grid, const float *new_grid, double fx, double fy, double &yaw, double &pitch, double &best, double &still, double &share,
	double *kept = nullptr)
{
	static float a[CAL_CELLS], b[CAL_CELLS];
	if (!cal_normalise(old_grid, a) || !cal_normalise(new_grid, b))
		return false;
	static CalSample samples[CAL_SAMPLES];
	int n = 0;
	double total = 0;
	for (int gy = 2; gy <= static_cast<int>(CAL_GY) - 3; gy += 2)
		for (int gx = 2; gx <= static_cast<int>(CAL_GX) - 3; gx += 2)
		{
			const float cx = gx + 0.5f - 0.5f * CAL_GX, cy = 0.5f * CAL_GY - (gy + 0.5f);
			const float dx = 0.5f * (a[gy * CAL_GX + gx + 1] - a[gy * CAL_GX + gx - 1]);
			const float dy = 0.5f * (a[(gy + 1) * CAL_GX + gx] - a[(gy - 1) * CAL_GX + gx]);
			const float g2 = dx * dx + dy * dy;
			CalSample &s = samples[n++];
			s.x = static_cast<float>(gx);
			s.y = static_cast<float>(gy);
			s.o = a[gy * CAL_GX + gx];
			s.w = g2 / (g2 + CAL_NOISE2);
			s.X = static_cast<float>(cx / fx);
			s.Y = static_cast<float>(cy / fy);
			s.cx = cx;
			s.cy = cy;
			s.fx = static_cast<float>(fx);
			s.fy = static_cast<float>(fy);
			total += s.w;
		}
	share = n > 0 ? total / n : 0.0;
	if (share < 0.05)
		return false;
	still = best = cal_cost(samples, n, b, 0.0, 0.0);
	yaw = pitch = 0.0;
	const double deg = 3.14159265358979323846 / 180.0, reach = 12.0 * deg, coarse = 1.5 * deg;
	for (int j = -8; j <= 8; j++)
		for (int i = -8; i <= 8; i++)
		{
			if (i == 0 && j == 0)
				continue;
			const double c = cal_cost(samples, n, b, i * coarse, j * coarse);
			if (c < best)
			{
				best = c;
				yaw = i * coarse;
				pitch = j * coarse;
			}
		}
	// (From the coarse winner, five finer grids, each 5 by 5 around the one before and three times finer: yaw and
	// pitch step together, so a turn between coarse nodes or a turn smaller than half a coarse step (0.75 degrees,
	// the common case) is found without a greedy search getting caught on one axis. The last grid is 0.006 degrees.)
	static const double steps[5] = {0.5 * deg, 0.16 * deg, 0.05 * deg, 0.018 * deg, 0.006 * deg};
	for (int level = 0; level < 5; level++)
	{
		const double step = steps[level], from_yaw = yaw, from_pitch = pitch;
		for (int j = -2; j <= 2; j++)
			for (int i = -2; i <= 2; i++)
			{
				if (i == 0 && j == 0)
					continue;
				const double t = from_yaw + i * step, p = from_pitch + j * step;
				if (std::fabs(t) > reach || std::fabs(p) > reach)
					continue;
				const double c = cal_cost(samples, n, b, t, p);
				if (c < best - 1e-12)
				{
					best = c;
					yaw = t;
					pitch = p;
				}
			}
	}
	// (A turn that takes more than half of what there is to match out of the picture is not trusted.)
	double seen = 0;
	best = cal_cost(samples, n, b, yaw, pitch, &seen);
	if (kept != nullptr)
		*kept = seen;
	if (!(seen >= 0.5))
		best = 1e9;
	return true;
}

// The turn per count (degrees) that one pair of frames gives, or 0 when the pair does not give one: the turn
// found must explain the next frame clearly (a fifth better than no turn at all, and a good fit in itself), sit
// inside what is searched, and the picture must have enough in it to tell. `counts` are the mouse counts of the
// earlier frame's present (the movement its frame's camera went by). The result is held between 0.002 and 0.5
// degrees per count.
double cal_turn_of(const float *old_grid, const float *new_grid, const double counts[2], float focal, uint32_t width, uint32_t height,
	CalFit *fit)
{
	if (fit != nullptr)
		*fit = CalFit{};
	const double n2 = counts[0] * counts[0] + counts[1] * counts[1];
	if (!(n2 >= 1.0) || !(focal > 0) || width == 0 || height == 0)
		return 0.0;
	const double fx = focal * CAL_GX / width, fy = focal * CAL_GY / height;
	double yaw = 0, pitch = 0, best = 0, still = 0, share = 0, seen = 0;
	if (!cal_measure(old_grid, new_grid, fx, fy, yaw, pitch, best, still, share, fit != nullptr ? &seen : nullptr))
		return 0.0;
	const double deg = 180.0 / 3.14159265358979323846;
	if (fit != nullptr)
	{
		fit->best = best;
		fit->still = still;
		fit->seen = seen;
		fit->yaw_deg = yaw * deg;
		fit->pitch_deg = pitch * deg;
	}
	if (!(best < 0.8 * still) || !(best < 0.6) || std::fabs(yaw * deg) > 11.5 || std::fabs(pitch * deg) > 11.5)
		return 0.0;
	if (fit != nullptr)
		fit->clear = true;
	// (Turning right is a positive yaw for counts to the right; turning up is a positive pitch for counts up.)
	const double turn = (yaw * counts[0] - pitch * counts[1]) / n2 * deg;
	return std::clamp(turn, 0.002, 0.5);
}

// Puts one measurement (degrees per count, its weight: the mouse counts squared) into the ring. When the ring is
// full and its middle half lies within 30% of its weighted middle, that middle is returned (else 0), with the
// quartiles in `low` and `high`.
double cal_ring(double turn, double weight, double *low, double *high)
{
	g_cal.est[g_cal.est_at] = turn;
	g_cal.weight[g_cal.est_at] = weight;
	g_cal.est_at = (g_cal.est_at + 1) % CAL_MANY;
	if (g_cal.est_have < CAL_MANY)
	{
		g_cal.est_have++;
		return 0.0;
	}
	double v[CAL_MANY], w[CAL_MANY], total = 0;
	for (int i = 0; i < CAL_MANY; i++)
	{
		v[i] = g_cal.est[i];
		w[i] = g_cal.weight[i];
		total += w[i];
	}
	for (int i = 1; i < CAL_MANY; i++)  // (CAL_MANY is small: a plain insertion sort)
	{
		const double tv = v[i], tw = w[i];
		int j = i - 1;
		while (j >= 0 && v[j] > tv)
		{
			v[j + 1] = v[j];
			w[j + 1] = w[j];
			j--;
		}
		v[j + 1] = tv;
		w[j + 1] = tw;
	}
	const auto at = [&](double part) {
		double run = 0;
		for (int i = 0; i < CAL_MANY; i++)
		{
			run += w[i];
			if (run >= part * total)
				return v[i];
		}
		return v[CAL_MANY - 1];
	};
	const double p25 = at(0.25), middle = at(0.5), p75 = at(0.75);
	if (low != nullptr)
		*low = p25;
	if (high != nullptr)
		*high = p75;
	g_cal.ring_low = p25;
	g_cal.ring_mid = middle;
	g_cal.ring_high = p75;
	if (!(middle > 0) || !(total > 0) || !(p75 - p25 < 0.3 * middle))
		return 0.0;
	return middle;
}

// One pair of frames: measure the turn, put it in the ring, and when the ring agrees, move the menu's value a
// little towards it (at most 18% of it at a time), keep it in the ini and say so in the log now and then.
static bool cal_use(const float *old_grid, const float *new_grid, const double counts[2], float focal, uint32_t width, uint32_t height)
{
	if (!cal_host.auto_calibrate->load(std::memory_order_relaxed))
		return false;
	CalFit fit;
	const double turn = cal_turn_of(old_grid, new_grid, counts, focal, width, height, &fit);
	if (!(turn > 0))
	{
		g_cal.rejected++;
		return false;
	}
	g_cal.measured++;
	// (The first few, then every twentieth: enough for the log to show whether the measurements scatter or agree.)
	if (g_cal.measured <= 6 || g_cal.measured % 20 == 0)
		say("Frame Warp: turn measurement %llu: %.4f degrees per count from %+.1f, %+.1f counts; the picture turned %+.2f, %+.2f degrees, fit %.3f against %.3f with no turn, %.0f%% of it stayed in view",
			static_cast<unsigned long long>(g_cal.measured), turn, counts[0], counts[1], fit.yaw_deg, fit.pitch_deg, fit.best, fit.still, fit.seen * 100.0);
	const double n2 = counts[0] * counts[0] + counts[1] * counts[1];
	double low = 0, high = 0;
	const double target = cal_ring(turn, std::min(n2, 3600.0), &low, &high);
	if (!(target > 0))
		return true;
	g_cal.good = true;
	g_cal.target = target;
	const float cur = cal_host.turn_per_count->load(std::memory_order_relaxed);
	const double next = std::clamp(cur + std::clamp(target - cur, -CAL_BASE_STEP * cur, CAL_BASE_STEP * cur), 0.002, 0.5);
	const uint64_t now = cal_host.now_us();
	if (next != cur)
		cal_host.turn_per_count->store(static_cast<float>(next), std::memory_order_relaxed);
	if (!g_cal.have_saved || std::fabs(next - g_cal.saved) > 0.005 * g_cal.saved)
	{
		// (Kept for the next run, at most once a second while it settles.)
		if (!g_cal.have_saved || now - g_cal.saved_us > 1000000)
		{
			g_cal.saved = next;
			g_cal.saved_us = now;
			g_cal.have_saved = true;
			host::set_config("TurnDegreesPerCount", static_cast<float>(next));
		}
	}
	if (now - g_cal.said_us > 1000000 && std::fabs(next - g_cal.said) > 0.02 * std::max(g_cal.said, 0.001))
	{
		g_cal.said = next;
		g_cal.said_us = now;
		say("Frame Warp: turn per mouse count measured from the picture: %.4f degrees per count (the menu had %.4f; half of the last %d pairs between %.4f and %.4f, %llu measured, %llu not counted) — dragging the slider switches this off",
			next, static_cast<double>(cur), CAL_MANY, low, high, static_cast<unsigned long long>(g_cal.pairs - g_cal.rejected), static_cast<unsigned long long>(g_cal.rejected));
	}
	return true;
}

// On `list`, after the frame's picture is in `picture` (in the rest state): reduce it to the luma grid of
// CAL_GX by CAL_GY cells in a free slot and copy the grid to that slot's readback buffer, to be read once the
// card is done with it (see cal_poll). `base` are the mouse totals the picture's camera was drawn from (before
// Input delay), `when_us` is when it was presented, and `focal` is the guessed focal length in pixels. Returns the
// slot, or -1 when nothing was put on the list.
int cal_capture(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, uint32_t width, uint32_t height,
	const double base[2], float focal, uint64_t index, uint64_t when_us)
{
	if (!cal_host.auto_calibrate->load(std::memory_order_relaxed) || picture == nullptr || width == 0 || height == 0 || !(focal > 0) || !cal_objects())
		return -1;
	const int at = cal_free_slot();
	if (at < 0 || !cal_slot_objects(g_cal.slot[at]))
		return -1;
	CalSlot &s = g_cal.slot[at];
	ID3D12Device *device = cal_host.list_device->Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE cpu = s.views->GetCPUDescriptorHandleForHeapStart();
	device->CreateShaderResourceView(picture, nullptr, cpu);
	cpu.ptr += step;
	device->CreateUnorderedAccessView(s.grid.Get(), nullptr, nullptr, cpu);
	ID3D12DescriptorHeap *heaps[] = {s.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_cal.signature.Get());
	list->SetPipelineState(g_cal.pipeline.Get());
	list->SetComputeRootDescriptorTable(0, s.views->GetGPUDescriptorHandleForHeapStart());
	const float how[4] = {static_cast<float>(CAL_GX), static_cast<float>(CAL_GY), 0.0f, 0.0f};
	list->SetComputeRoot32BitConstants(1, 4, how, 0);
	D3D12_RESOURCE_BARRIER barrier = cal_host.transition(s.grid.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((CAL_GX + 7) / 8, (CAL_GY + 7) / 8, 1);
	barrier = cal_host.transition(s.grid.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &barrier);
	D3D12_TEXTURE_COPY_LOCATION from = {}, into = {};
	from.pResource = s.grid.Get();
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	from.SubresourceIndex = 0;
	into.pResource = s.readback.Get();
	into.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	into.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT;
	into.PlacedFootprint.Footprint.Width = CAL_GX;
	into.PlacedFootprint.Footprint.Height = CAL_GY;
	into.PlacedFootprint.Footprint.Depth = 1;
	into.PlacedFootprint.Footprint.RowPitch = CAL_PITCH;
	list->CopyTextureRegion(&into, 0, 0, 0, &from, nullptr);
	barrier = cal_host.transition(s.grid.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
	list->ResourceBarrier(1, &barrier);
	(void)index;  // (the caller's frame index can be the same for every present: order by capture count instead)
	CalPending &e = g_cal.pending[g_cal.pending_n++];
	e = CalPending{};
	e.slot = at;
	e.index = ++g_cal.seq;
	e.width = width;
	e.height = height;
	e.focal = focal;
	e.when_us = when_us;
	e.base[0] = base[0];
	e.base[1] = base[1];
	return at;
}

// The present that captured into `slot` has just handed its list to the card and signalled the fence: from now on
// the grid may be read once the fence has passed `sent`.
void cal_signalled(int slot, uint64_t sent)
{
	if (slot < 0 || slot >= CAL_SLOTS)
		return;
	g_cal.slot[slot].sent = sent;
	for (int i = g_cal.pending_n - 1; i >= 0; i--)
		if (g_cal.pending[i].slot == slot && g_cal.pending[i].sent == 0)
		{
			g_cal.pending[i].sent = sent;
			break;
		}
}

// Reads back every capture the card has finished, in the order they were taken (none too early: a capture never
// waits here). Each new grid is compared with an older one of the same picture size and focal length: the oldest
// within CAL_GAP_US whose mouse totals, at the current guess, predict a turn of CAL_BASE_DEG to CAL_BASE_MOST_DEG.
// If none is in that range, the one closest to CAL_BASE_DEG is tried (that is how a guess far from the truth
// recovers). Called at the top of each present.
void cal_poll()
{
	if (g_cal.pending_n == 0 || cal_host.fence == nullptr || cal_host.fence->Get() == nullptr)
		return;
	const uint64_t done = cal_host.fence->Get()->GetCompletedValue();
	while (g_cal.pending_n > 0)
	{
		const CalPending e = g_cal.pending[0];
		if (e.sent != 0 && done < e.sent)
			break;  // (Still on the card.)
		memmove(g_cal.pending, g_cal.pending + 1, sizeof(CalPending) * (g_cal.pending_n - 1));
		g_cal.pending_n--;
		if (e.sent == 0)
			continue;  // (The present never handed its list over: the capture is dropped.)
		CalSlot &s = g_cal.slot[e.slot];
		s.sent = 0;
		void *map = nullptr;
		if (FAILED(s.readback->Map(0, nullptr, &map)) || map == nullptr)
			continue;
		float cur[CAL_CELLS];
		const uint8_t *const rows = static_cast<const uint8_t *>(map);
		for (uint32_t y = 0; y < CAL_GY; y++)
			memcpy(cur + y * CAL_GX, rows + static_cast<size_t>(y) * CAL_PITCH, CAL_GX * sizeof(float));
		s.readback->Unmap(0, nullptr);
		if (g_cal.first_us == 0)
			g_cal.first_us = e.when_us;
		g_cal.captures++;
		const double guess = cal_host.turn_per_count->load(std::memory_order_relaxed);
		// (A long gap means a pause or a load: pictures from before it are not compared with this one.)
		if (g_cal.win_n > 0)
		{
			const CalSnap &newest = g_cal.window[(g_cal.win_at + CAL_KEEP - 1) % CAL_KEEP];
			if (e.when_us < newest.when_us || e.when_us - newest.when_us > 300000)
			{
				g_cal.win_n = g_cal.win_at = 0;
				g_cal.first_us = e.when_us;
			}
		}
		const CalSnap *cand[CAL_KEEP + 1];
		int cand_n = 0;
		const CalSnap *fallback = nullptr;
		double fallback_off = 0;
		const int first = (g_cal.win_at + CAL_KEEP - g_cal.win_n) % CAL_KEEP;
		for (int k = 0; k < g_cal.win_n; k++)
		{
			const CalSnap &old = g_cal.window[(first + k) % CAL_KEEP];
			if (old.width != e.width || old.height != e.height || old.focal != e.focal || e.index <= old.index)
				continue;
			if (e.when_us < old.when_us || e.when_us - old.when_us > CAL_GAP_US)
				continue;
			const double dx = e.base[0] - old.base[0], dy = e.base[1] - old.base[1], n = std::sqrt(dx * dx + dy * dy);
			if (!(n >= 1.0))
				continue;
			const double predicted = n * guess, off = std::fabs(predicted - CAL_BASE_DEG);
			if (fallback == nullptr || off < fallback_off)
			{
				fallback = &old;
				fallback_off = off;
			}
			if (predicted >= CAL_BASE_DEG && predicted <= CAL_BASE_MOST_DEG)
				cand[cand_n++] = &old;
		}
		// (If no stored picture is in the wanted range, the closest one is tried. A pair that does not fit (a cut, a
		// teleport) is passed over for the next, at most three measurements to a present.)
		if (cand_n == 0 && fallback != nullptr)
			cand[cand_n++] = fallback;
		for (int k = 0; k < cand_n && k < 3; k++)
		{
			const double counts[2] = {e.base[0] - cand[k]->base[0], e.base[1] - cand[k]->base[1]};
			g_cal.pairs++;
			if (cal_use(cand[k]->grid, cur, counts, e.focal, e.width, e.height))
				break;
		}
		// (A line now and then says whether the measurement is seeing usable pairs at all, even before it settles.)
		if (e.when_us >= g_cal.first_us && e.when_us - g_cal.first_us > 3000000 && e.when_us - g_cal.heartbeat_us > 5000000)
		{
			g_cal.heartbeat_us = e.when_us;
			say("Frame Warp: measuring turn per mouse count: %d recent pictures, %llu captures, %llu pairs tried, %llu not counted, %llu measured, guess %.4f degrees per count%s",
				g_cal.win_n, static_cast<unsigned long long>(g_cal.captures), static_cast<unsigned long long>(g_cal.pairs),
				static_cast<unsigned long long>(g_cal.rejected), static_cast<unsigned long long>(g_cal.measured), guess,
				g_cal.good ? " (settling)" : "");
			// (Where the ring of measurements stands, whether or not it agrees: a quarter, half and three quarters of
			// the weight below these, and the middle half's width against the middle it must agree on.)
			if (g_cal.est_have >= CAL_MANY && g_cal.ring_mid > 0)
				say("Frame Warp: the last %d measurements: a quarter below %.4f, half below %.4f, three quarters below %.4f degrees per count; the middle half is %.0f%% of the middle (must be under 30%% to agree)",
					CAL_MANY, g_cal.ring_low, g_cal.ring_mid, g_cal.ring_high,
					(g_cal.ring_high - g_cal.ring_low) / g_cal.ring_mid * 100.0);
		}
		CalSnap &snap = g_cal.window[g_cal.win_at];
		snap.index = e.index;
		snap.when_us = e.when_us;
		snap.width = e.width;
		snap.height = e.height;
		snap.focal = e.focal;
		snap.base[0] = e.base[0];
		snap.base[1] = e.base[1];
		memcpy(snap.grid, cur, sizeof(cur));
		g_cal.win_at = (g_cal.win_at + 1) % CAL_KEEP;
		if (g_cal.win_n < CAL_KEEP)
			g_cal.win_n++;
	}
}

// Whether the turn per count now in use is settled enough for the HUD-holding pass to trust its camera step: the
// ring must agree, and the value in use must have caught up with it (within 6%; it moves at most 18% a
// measurement, so the first ring agreement is not enough on its own). With auto-calibration switched off, the
// menu's value is taken as set by hand.
bool cal_trusted()
{
	if (!cal_host.auto_calibrate->load(std::memory_order_relaxed))
		return true;
	if (!g_cal.good || !(g_cal.target > 0))
		return false;
	const double cur = cal_host.turn_per_count->load(std::memory_order_relaxed);
	return std::fabs(cur - g_cal.target) <= 0.06 * g_cal.target;
}
