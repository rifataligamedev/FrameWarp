#pragma once
// The turn per mouse count, measured from the picture (games without Streamline).
//
// This module owns the fallback camera's auto-calibration: the pass that reduces each presented picture on the
// card to a small grid of brightness values, the readback and fit of two grids, the ring of recent measurements,
// the saved setting and the trust decision. The measurement itself is described at the top of calibration.cpp.
//
// It reaches the rest of the add-on only through CalibrationHost, which framewarp.cpp binds once at start-up (and
// the offline camera test binds in install_test_host). Log lines and the saved setting go through host.h.

#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>

inline constexpr uint32_t CAL_GX = 128, CAL_GY = 72, CAL_CELLS = CAL_GX * CAL_GY, CAL_PITCH = CAL_GX * 4;
inline constexpr int CAL_MANY = 49, CAL_SLOTS = 4, CAL_KEEP = 32;
inline constexpr double CAL_BASE_DEG = 0.30, CAL_BASE_MOST_DEG = 3.0, CAL_BASE_STEP = 0.18;
inline constexpr uint64_t CAL_GAP_US = 1200000;
inline constexpr int CAL_SAMPLES = ((CAL_GX - 4) / 2) * ((CAL_GY - 4) / 2);
static_assert(CAL_PITCH % 256 == 0, "a readback row must be a multiple of 256 bytes");
inline constexpr float CAL_NOISE2 = 0.05f * 0.05f;  // (gradient below which a cell says little about the move)

struct CalSlot
{
	Microsoft::WRL::ComPtr<ID3D12Resource> grid, readback;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> views;
	uint64_t sent = 0;  // the fence value the list writing the grid is done at; 0: free
};
struct CalPending
{
	int slot = -1;
	uint64_t sent = 0, index = 0, when_us = 0;
	uint32_t width = 0, height = 0;
	double base[2] = {};  // the mouse totals the picture's camera was drawn from
	float focal = 0;
};
// One earlier picture, kept to measure a later one against. Its grid is a brightness fingerprint of the world.
struct CalSnap
{
	uint64_t index = 0, when_us = 0;
	uint32_t width = 0, height = 0;
	float focal = 0;
	double base[2] = {};
	float grid[CAL_CELLS] = {};
};
struct CalState
{
	bool tried = false, ready = false, good = false;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> signature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
	CalSlot slot[CAL_SLOTS];
	CalPending pending[CAL_SLOTS];
	int pending_n = 0;
	// The last CAL_KEEP pictures, oldest first around the ring (win_at is the next one to overwrite).
	CalSnap window[CAL_KEEP];
	int win_n = 0, win_at = 0;
	// The measurements: degrees per count, and their weight (the mouse counts squared, capped).
	double est[CAL_MANY] = {}, weight[CAL_MANY] = {};
	int est_at = 0, est_have = 0;
	uint64_t pairs = 0, rejected = 0, captures = 0, measured = 0;
	// Counts captures taken, in order. The picture index is no use for ordering here: a game without Streamline
	// presents every frame with the same index (0xFFFFFFFF), so older pictures are told from newer ones by this.
	uint64_t seq = 0;
	// The quartiles of the last full ring (degrees per count), kept for the log whether or not they agree.
	double ring_low = 0, ring_mid = 0, ring_high = 0;
	// The middle the ring last agreed on (degrees per count; 0 until it has).
	double target = 0;
	// What was last kept in the ini (and when), and what was last said in the log.
	double saved = 0, said = 0;
	uint64_t saved_us = 0, said_us = 0, heartbeat_us = 0, first_us = 0;
	bool have_saved = false;
};
extern CalState g_cal;

// What the calibration reads and writes outside itself: the card's device its pass is made on, the fence that
// says when a capture may be read back, the menu's auto switch and its turn per count, the clock, and the
// barrier helper. The pointers are to framewarp.cpp's own globals; the binding lasts for the run.
struct CalibrationHost
{
	Microsoft::WRL::ComPtr<ID3D12Device> *list_device = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Fence> *fence = nullptr;
	std::atomic<bool> *auto_calibrate = nullptr;
	std::atomic<float> *turn_per_count = nullptr;
	uint64_t (*now_us)() = nullptr;
	D3D12_RESOURCE_BARRIER (*transition)(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) = nullptr;
};
void calibration_bind(const CalibrationHost &binding);

// What a pair of frames' fit came to, for saying in the log why a pair measured what it did.
struct CalFit
{
	double best = 0, still = 0, seen = 0, yaw_deg = 0, pitch_deg = 0;  // (seen: share of the weight that stayed in the picture)
	bool clear = false;  // (the gates passed: the pair gave a measurement)
};

// (Everything the calibration keeps, let go: for the tests, and for a clean start with a new card. The caller
// makes sure no capture is still on the card.)
void cal_forget_all();
// Zero mean and unit spread, so two frames of different brightness compare by what is in them.
bool cal_normalise(const float *grid, float *out);
// The turn per count (degrees) that one pair of frames gives, or 0 when the pair does not give one.
double cal_turn_of(const float *old_grid, const float *new_grid, const double counts[2], float focal, uint32_t width, uint32_t height,
	CalFit *fit = nullptr);
// Puts one measurement (degrees per count, its weight: the mouse counts squared) into the ring.
double cal_ring(double turn, double weight, double *low = nullptr, double *high = nullptr);
// Captures one presented picture to be reduced to a luma grid and read back later (returns its slot, or -1).
int cal_capture(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, uint32_t width, uint32_t height,
	const double base[2], float focal, uint64_t index, uint64_t when_us);
// The present that captured into slot has handed its list to the card and signalled the fence.
void cal_signalled(int slot, uint64_t sent);
// Reads back every capture the card has finished, in the order they were taken. Called at the top of each present.
void cal_poll();
// Whether the turn per count now in use is settled enough for the HUD-holding pass to trust its camera step.
bool cal_trusted();
