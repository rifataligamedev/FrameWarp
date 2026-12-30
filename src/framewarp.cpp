// Frame Warp: a ReShade add-on that warps each frame of a game that uses
// NVIDIA Streamline (DLSS) with NVIDIA's own Reflex 2 Frame Warp runtime
// (nvngx_latewarp.dll), right before the frame is presented.
//
// What it takes from the game, without changing any of it:
//   - the camera each frame was drawn with (slSetConstants),
//   - the frame's depth (the buffer tagged as depth, copied on the game's own
//     command list when the game evaluates DLSS),
//   - which frame is being presented (the PCL markers),
//   - the mouse as the game reads it (GetRawInputData).
// The game does not tell Streamline the next frame's camera before a frame is
// presented, so where the camera looks at the present is worked out from the
// mouse: the turn a mouse count makes is measured from the game's own cameras
// all the time, and a frame is only warped while those measurements predict
// the game's next camera (the game is in first person and the mouse turns it).
//
// The warp turns the picture and, with "Movement in the warp" ticked in the
// menu, moves it to where the newest camera the game has made stands (the
// way NVIDIA's plugin does it: the game's next camera, nothing guessed ahead;
// only in a game whose hand-over of the camera is known). A pixel the warp
// cannot fill is NVIDIA's to fill. There is no guard band.
//
// The add-on's own features include:
//
// Base FPS cap (off unless ticked): pace the game's frame starts, after
// Reflex has had its turn. Never sleep in the warp or a generated present.
//
// Drawing ahead (shared by all cameras, default 0.70, adjusted with Page Up / Page Down; kept in
// framewarp-ahead.txt next to the add-on; only in a game whose hand-over of
// the camera is known: Cyberpunk 2077): the one thing that is changed in the
// game. The camera the game hands to its renderer is turned on to where the
// mouse is foretold to point when the card runs the warp of the frame: by the
// reports that have come and the game has not read, and by the mouse's speed
// over the last few milliseconds for the time until then. The game's own
// camera (where it aims and shoots) is not touched. The warp then has only
// the rest to make up.
//
// Input delay (the menu's slider; 0, off, unless set): the warp is aimed where
// the mouse pointed so many milliseconds ago and not where it points now, for
// a smaller warp and a later turn. See g_input_delay_ms.
//
// Extra frames (the menu's slider; 60 unless set; 0, off): the game's newest
// finished frame is warped again to where the mouse points by then and shown
// on a window of the add-on's own over the game's, a number of times before
// the game's next frame. NVIDIA's Frame Warp in THE FINALS warps each frame
// once. See "Frames of the add-on's own, between the game's" below.
//
// Holding the game's frames back while those extra frames are shown: see
// g_layer_test.
//
// Frame generation under the warp (the menu's box; off unless ticked): the
// game's DLSS Frame Generation is let run, and every picture it shows is
// warped, the ones it made too. NVIDIA says Frame Warp is not compatible with
// Frame Generation; this is an experiment. Generating the frames is NVIDIA's
// (the game's own nvngx_dlssg.dll); which camera a made picture is warped
// from, how its aim is spaced, and its picture without the HUD are the
// add-on's. No extra frames while it runs. See g_fg_test.
//
// A look at the warp itself (the menu's Advanced part; nothing of it is kept
// from one run to the next): one frame frozen and warped at every present, a
// wider camera for the warp alone, and black where NVIDIA's runtime had
// nothing to warp. See "A look at the warp itself" below. And a record of the
// mouse and the frames, which changes nothing: see rec.
//
// F10 switches the warp on and off (a high beep: on, a low one: off).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <intrin.h>
#include <d3dcompiler.h>
#include <share.h>
#include <tlhelp32.h>
#include <xinput.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "latewarp.h"
#include "base_cap.h"
#include "pc_latency.h"
#include "sl1hook.h"
#include "spaced_2x.h"
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")

using Microsoft::WRL::ComPtr;

// --- Streamline's structures, as its headers (2.x) lay them out ------------

namespace sl
{
	struct BaseStructure
	{
		BaseStructure *next;
		GUID type;
		size_t version;
	};

	struct FrameToken
	{
		virtual operator uint32_t() const = 0;
	};

	struct ViewportHandle
	{
		BaseStructure base;
		uint32_t value;
	};

	struct Resource
	{
		BaseStructure base;
		char type;
		void *native;
		void *memory;
		void *view;
		uint32_t state;
		uint32_t width;
		uint32_t height;
		uint32_t native_format;
		uint32_t mip_levels;
		uint32_t array_layers;
		uint64_t gpu_virtual_address;
		uint32_t flags;
		uint32_t usage;
		uint16_t internal_flags;
		uint16_t reserved;
	};

	struct Extent
	{
		uint32_t top, left, width, height;
	};

	struct ResourceTag
	{
		BaseStructure base;
		Resource *resource;
		uint32_t type;
		uint32_t lifecycle;
		Extent extent;
	};

	struct Constants
	{
		BaseStructure base;
		float camera_view_to_clip[16];
		float clip_to_camera_view[16];
		float clip_to_lens_clip[16];
		float clip_to_prev_clip[16];
		float prev_clip_to_clip[16];
		float jitter_offset[2];
		float mvec_scale[2];
		float camera_pinhole_offset[2];
		float camera_pos[3];
		float camera_up[3];
		float camera_right[3];
		float camera_fwd[3];
		float camera_near;
		float camera_far;
		float camera_fov;
		float camera_aspect_ratio;
		float motion_vectors_invalid_value;
		uint8_t depth_inverted;
		uint8_t camera_motion_included;
		uint8_t motion_vectors_3d;
		uint8_t reset;
		uint8_t orthographic_projection;
		uint8_t motion_vectors_dilated;
		uint8_t motion_vectors_jittered;
		float min_relative_linear_depth_object_separation;
	};

	const uint32_t FEATURE_DLSS = 0, FEATURE_DLSS_RR = 1001;
	const uint32_t BUFFER_DEPTH = 0, BUFFER_MVEC = 1, BUFFER_HUDLESS = 2, BUFFER_UI = 23;
	const uint32_t VALID_UNTIL_PRESENT = 1;
	const uint32_t FEATURE_DLSS_G = 1000, FEATURE_REFLEX = 3;
	const uint32_t MARKER_SIMULATION_START = 0, MARKER_PRESENT_START = 4;
}

static_assert(sizeof(sl::BaseStructure) == 32, "sl::BaseStructure");
static_assert(offsetof(sl::Constants, camera_pos) == 32 + 5 * 64 + 24, "sl::Constants");
static_assert(offsetof(sl::Constants, depth_inverted) == 32 + 5 * 64 + 24 + 48 + 20, "sl::Constants");
static_assert(offsetof(sl::ResourceTag, type) == 40, "sl::ResourceTag");
static_assert(offsetof(sl::Resource, state) == 64, "sl::Resource");

// --- Streamline 1.x's structures (the 1.0 API that sl.interposer.dll 1.x exports) ---
//
// 1.x Constants are the 2.x ones in the namespace above without the BaseStructure in front and without the
// 2.x-only field at the end: 432 bytes (checked against sl.common.dll 1.5.0, which copies 0x1B0 bytes).
namespace sl1
{
	struct Constants
	{
		float camera_view_to_clip[16];      // 0x000
		float clip_to_camera_view[16];      // 0x040
		float clip_to_lens_clip[16];        // 0x080
		float clip_to_prev_clip[16];        // 0x0C0
		float prev_clip_to_clip[16];        // 0x100
		float jitter_offset[2];             // 0x140
		float mvec_scale[2];                // 0x148
		float camera_pinhole_offset[2];     // 0x150
		float camera_pos[3];                // 0x158
		float camera_up[3];                 // 0x164
		float camera_right[3];              // 0x170
		float camera_fwd[3];                // 0x17C
		float camera_near;                  // 0x188
		float camera_far;                   // 0x18C
		float camera_fov;                   // 0x190
		float camera_aspect_ratio;          // 0x194
		float motion_vectors_invalid_value; // 0x198
		uint8_t depth_inverted;             // 0x19C
		uint8_t camera_motion_included;
		uint8_t motion_vectors_3d;
		uint8_t reset;
		uint8_t not_rendering_game_frames;
		uint8_t orthographic_projection;
		uint8_t motion_vectors_dilated;
		uint8_t motion_vectors_jittered;
		uint32_t padding;
		void *ext;                          // 0x1A8
	};
}
static_assert(sizeof(sl1::Constants) == 0x1B0, "sl1::Constants");
static_assert(offsetof(sl1::Constants, camera_pos) == 0x158, "sl1::Constants");
static_assert(offsetof(sl1::Constants, camera_fov) == 0x190, "sl1::Constants");
static_assert(offsetof(sl1::Constants, depth_inverted) == 0x19C, "sl1::Constants");
static_assert(offsetof(sl1::Constants, orthographic_projection) == 0x1A1, "sl1::Constants");

// --- Time, log, trace ---------------------------------------------------------

static HMODULE g_module = nullptr, g_reshade_module = nullptr;
static LARGE_INTEGER g_frequency, g_started;
static CRITICAL_SECTION g_trace_lock;
static FILE *g_trace = nullptr;

static uint64_t now_us()
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return static_cast<uint64_t>((now.QuadPart - g_started.QuadPart) * 1000000 / g_frequency.QuadPart);
}

static void say(const char *format, ...)
{
	char text[1400];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	reshade::log::message(reshade::log::level::info, text);
}

void logf(const char *format, ...)
{
	char text[1024];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	reshade::log::message(reshade::log::level::info, text);
}

// A line of the trace (only written when a file framewarp-trace.on lies
// next to the add-on): microseconds, then what the event says.
static void row(const char *format, ...)
{
	if (g_trace == nullptr)
		return;
	char line[768];
	int head = _snprintf_s(line, sizeof(line), _TRUNCATE, "%llu,", now_us());
	va_list args;
	va_start(args, format);
	int body = _vsnprintf_s(line + head, sizeof(line) - head - 2, _TRUNCATE, format, args);
	va_end(args);
	if (body < 0)
		body = static_cast<int>(strlen(line + head));
	line[head + body] = '\n';
	EnterCriticalSection(&g_trace_lock);
	fwrite(line, 1, head + body + 1, g_trace);
	LeaveCriticalSection(&g_trace_lock);
}

static std::wstring beside(const wchar_t *name)
{
	wchar_t path[MAX_PATH] = L"";
	GetModuleFileNameW(g_module, path, MAX_PATH);
	wchar_t *slash = wcsrchr(path, L'\\');
	if (slash != nullptr)
		slash[name[0] != 0 ? 1 : 0] = 0;
	return std::wstring(path) + name;
}

// --- The mouse, as the game reads it ----------------------------------------

static std::atomic<int64_t> g_mouse_x{0}, g_mouse_y{0};
// The totals above, counted once per report: the game's own reads pass through the hook whichever module reads
// them, and the same report read twice (two readers, or one reader twice) must not turn the guessed camera twice.
// A report is its handle: the made-up handles carry the report number, and a system handle identifies the one
// report it was given for. The same handle with the same movement within a quarter second is the same report read
// again; much later Windows may have reused the handle value for a new report, which counts as it should.
static std::atomic<uintptr_t> g_counted_handle{0};
static std::atomic<uint64_t> g_counted_time{0};
static std::atomic<int64_t> g_counted_dx{0}, g_counted_dy{0};
// The totals above, kept with the time of each read: the input delay aims the warp where the mouse pointed some
// milliseconds ago, and the entries read before that time are the ones it picks from. The ring holds the newest
// reads; the count below is how many reads there have been (it orders them and is never reset).
struct MouseRead
{
	uint64_t us;
	int64_t x, y;
};
static const uint64_t MOUSE_READS = 4096;
static MouseRead g_mouse_reads[MOUSE_READS];
static std::atomic<uint64_t> g_mouse_reads_count{0};
static std::mutex g_mouse_reads_lock;

// (The mouse's totals as they were at when_us, from the reads after the read numbered floor: the oldest out[2] may
// be is floor_totals, the totals of the read floor-1 (the frame's own read). floor is the count of reads then, not
// a value: the totals can be negative. A game may read its mouse in one go once a frame, but the mouse itself moves
// all the while: a time between two reads gets the share of the move between their totals that its time is between
// theirs. After the newest read: the newest totals. Before the floor's own read: floor_totals.)
static void mouse_read_at(uint64_t when_us, uint64_t floor, const int64_t floor_totals[2], double out[2])
{
	std::lock_guard<std::mutex> hold(g_mouse_reads_lock);
	const uint64_t count = g_mouse_reads_count.load(std::memory_order_relaxed);
	const uint64_t oldest = count > MOUSE_READS ? count - MOUSE_READS : 0;
	out[0] = static_cast<double>(floor_totals[0]);
	out[1] = static_cast<double>(floor_totals[1]);
	if (count <= floor)
		return;
	const MouseRead &newest = g_mouse_reads[(count - 1) % MOUSE_READS];
	if (when_us >= newest.us)
	{
		out[0] = static_cast<double>(newest.x);
		out[1] = static_cast<double>(newest.y);
		return;
	}
	const uint64_t first = floor > oldest ? floor : oldest;
	for (uint64_t r = first; r < count; r++)
	{
		const MouseRead &next = g_mouse_reads[r % MOUSE_READS];
		if (next.us <= when_us)
			continue;
		// (when_us is before this read: between the read before it and it.)
		if (r == 0 || r - 1 < oldest)
			return;
		const MouseRead &prev = g_mouse_reads[(r - 1) % MOUSE_READS];
		// (The read before, or the floor's own totals for the first read after the floor; never farther back.)
		const double prev_x = r > floor ? static_cast<double>(prev.x) : static_cast<double>(floor_totals[0]);
		const double prev_y = r > floor ? static_cast<double>(prev.y) : static_cast<double>(floor_totals[1]);
		out[0] = prev_x;
		out[1] = prev_y;
		if (next.us <= prev.us || when_us <= prev.us)
			return;
		const double share = static_cast<double>(when_us - prev.us) / static_cast<double>(next.us - prev.us);
		out[0] = prev_x + (static_cast<double>(next.x) - prev_x) * share;
		out[1] = prev_y + (static_cast<double>(next.y) - prev_y) * share;
		return;
	}
}

static void count_mouse_once(uintptr_t handle, uint64_t time_us, int64_t dx, int64_t dy)
{
	if (g_counted_handle.load(std::memory_order_relaxed) == handle && g_counted_dx.load(std::memory_order_relaxed) == dx &&
		g_counted_dy.load(std::memory_order_relaxed) == dy)
	{
		const uint64_t seen_time = g_counted_time.load(std::memory_order_relaxed);
		if (seen_time != 0 && time_us >= seen_time && time_us - seen_time < 250000)
			return;
	}
	// (Only the first reader gets here for this report: the others see the handle stored below.)
	g_counted_handle.store(handle, std::memory_order_relaxed);
	g_counted_dx.store(dx, std::memory_order_relaxed);
	g_counted_dy.store(dy, std::memory_order_relaxed);
	g_counted_time.store(time_us, std::memory_order_relaxed);
	const int64_t x = g_mouse_x.fetch_add(dx, std::memory_order_relaxed) + dx;
	const int64_t y = g_mouse_y.fetch_add(dy, std::memory_order_relaxed) + dy;
	{
		std::lock_guard<std::mutex> hold(g_mouse_reads_lock);
		const uint64_t count = g_mouse_reads_count.load(std::memory_order_relaxed);
		g_mouse_reads[count % MOUSE_READS] = MouseRead{time_us, x, y};
		g_mouse_reads_count.store(count + 1, std::memory_order_release);
	}
}

// --- The mouse, as it arrives -------------------------------------------------
//
// With Reflex on, the game reads the mouse once a frame, right before it
// simulates: between then and the present it has read nothing new, though
// the reports are waiting in its queue. (A reader in another process does not
// do: Windows hands a background reader the mouse late and in lumps.)
//
// So the mouse's raw input is made to arrive at a window of the add-on's, on
// a thread of its own, which has each report the moment it comes. Each report
// is kept, and passed on to the game's window as the message the game would
// have had, with a made-up handle in place of the system's; when the game
// asks for that handle's data (GetRawInputData), it is given the kept report.
// The game reads the same reports in the same order as before, and the add-on
// knows exactly which of them the game has read.

struct Arrived
{
	RAWINPUTHEADER header;
	RAWMOUSE mouse;
	// The counts of every report up to and including this one.
	int64_t sum_x, sum_y;
	// When it came.
	uint64_t us;
	// Whether it is the game's to have (it came while the game had the focus, or asked for the mouse always): a report
	// the game is not to have is kept out of its batches and never handed to it.
	bool for_game;
};
static const uint64_t ARRIVED = 16384;
static Arrived g_arrived[ARRIVED];
// Input delay (the add-on's own, from the menu): the warp is aimed where the mouse pointed this many milliseconds
// ago and not where it points now. A smaller warp for a later turn. 0: off.
static std::atomic<int> g_input_delay_ms{0};
static const int INPUT_DELAY_MOST = 50;
// The newest report (they are numbered from 1), and the newest the game has read (or will never be given).
static std::atomic<uint64_t> g_arrived_count{0}, g_game_took{0};

// --- A record of the mouse and the frames (the menu's Advanced part) ---------
// Nothing is changed by it. Every mouse report, every camera the game hands over and every warp is written to
// framewarp-record.csv beside the game, for three minutes at most: ways of guessing where the mouse will point
// are then tried on it afterwards, away from the game.
//   M, report, when it came (us), the counts so far (x, y)
//   C, when (us), which hand-over, the game's heading, pitch, drawn ahead by (heading, pitch), a frame's time to the
//      screen (us), the time since the hand-over before (us), the newest report, the newest the game had read,
//      the share drawn ahead, which axes could be drawn ahead here (1: the heading, 2: the pitch, 3: both), the
//      speed the stick turned the view at (radians a second: heading, pitch)
//   W, when (us), frame, which hand-over, the newest report the game had read for it, the newest report, radians a
//      count (x, y), drawn ahead by (x, y), turned by (x, y), which picture of how many, made by frame generation,
//      frozen, the mouse known
//   A, when the card got to the warp (us), which hand-over, the report it was aimed by, turned by (x, y), an extra frame
//   L, when (us), the turn the game's look code wrote (degrees: heading, pitch), the mouse as it was told it (x, y), the
//      stick (x, y), the zoom, its step (s), the newest report the game had read, its thread, where it was called from
//   X, when (us), which pad, its packet's number, the left stick (x, y), the right stick (x, y), the triggers (left,
//      right), the buttons: an Xbox pad as the game read it (see "The pad, for the record")
//   P, the same: the pad as the add-on reads it for itself while recording, each time it has changed
static std::atomic<bool> g_rec{false};
static std::mutex g_rec_lock;
static std::string g_rec_text;
static FILE *g_rec_file = nullptr;
static uint64_t g_rec_mouse = 0;
static std::atomic<uint64_t> g_rec_began_us{0};
static const uint64_t REC_MOST_US = 180000000;

static void rec(const char *format, ...)
{
	if (!g_rec.load(std::memory_order_relaxed))
		return;
	char line[320];
	va_list args;
	va_start(args, format);
	const int length = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (length <= 0 || length >= static_cast<int>(sizeof(line)))
		return;
	std::lock_guard<std::mutex> hold(g_rec_lock);
	g_rec_text.append(line, static_cast<size_t>(length));
}
// --- The pad, for the record -----------------------------------------------------
// Cyberpunk 2077 reads an Xbox pad with XInputGetState (which it imports from xinput9_1_0.dll), and a PlayStation
// pad's reports for itself. The first passes through the add-on and is written to the record: when the game reads
// the pad, and what it is told. While recording the add-on also reads the pad for itself, about a thousand times
// a second, to see how much newer than the game's read the stick is known. Nothing is changed by either: the
// warp follows the game's look input separately from this recording.
using XInputGetStateFn = DWORD WINAPI(DWORD, XINPUT_STATE *);
static XInputGetStateFn *g_xinput_get_state = nullptr;
static std::atomic<bool> g_pad_thread{false};
static std::atomic<uint64_t> g_pad_game_reads{0}, g_pad_own_reads{0};

static void rec_pad(char whose, uint64_t now, DWORD user, const XINPUT_STATE &state)
{
	rec("%c,%llu,%lu,%lu,%d,%d,%d,%d,%u,%u,%u\n", whose, now, user, state.dwPacketNumber, static_cast<int>(state.Gamepad.sThumbLX),
		static_cast<int>(state.Gamepad.sThumbLY), static_cast<int>(state.Gamepad.sThumbRX), static_cast<int>(state.Gamepad.sThumbRY),
		static_cast<unsigned int>(state.Gamepad.bLeftTrigger), static_cast<unsigned int>(state.Gamepad.bRightTrigger),
		static_cast<unsigned int>(state.Gamepad.wButtons));
}
static DWORD WINAPI on_xinput_get_state(DWORD user, XINPUT_STATE *state)
{
	const DWORD result = g_xinput_get_state(user, state);
	if (result == ERROR_SUCCESS && state != nullptr && g_rec.load(std::memory_order_relaxed))
	{
		rec_pad('X', now_us(), user, *state);
		g_pad_game_reads.fetch_add(1, std::memory_order_relaxed);
	}
	return result;
}
// (A thread of its own, while a record is made.)
static void pad_thread()
{
	XInputGetStateFn *read = g_xinput_get_state;
	if (read == nullptr)
	{
		HMODULE xinput = LoadLibraryW(L"xinput1_4.dll");
		if (xinput == nullptr)
			xinput = LoadLibraryW(L"xinput9_1_0.dll");
		if (xinput != nullptr)
			read = reinterpret_cast<XInputGetStateFn *>(GetProcAddress(xinput, "XInputGetState"));
	}
	const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
	bool there[4] = {}, seen[4] = {};
	DWORD packet[4] = {};
	uint64_t looked = 0;
	while (read != nullptr && g_rec.load(std::memory_order_relaxed))
	{
		const uint64_t now = now_us();
		// (Asking after a pad that is not there takes long: once a second.)
		const bool look = looked == 0 || now - looked > 1000000;
		if (look)
			looked = now;
		for (DWORD user = 0; user < 4; user++)
		{
			if (!there[user] && !look)
				continue;
			XINPUT_STATE state = {};
			there[user] = read(user, &state) == ERROR_SUCCESS;
			if (there[user] && (!seen[user] || state.dwPacketNumber != packet[user]))
			{
				seen[user] = true;
				packet[user] = state.dwPacketNumber;
				rec_pad('P', now_us(), user, state);
				g_pad_own_reads.fetch_add(1, std::memory_order_relaxed);
			}
		}
		LARGE_INTEGER due;
		due.QuadPart = -10000;
		if (timer != nullptr && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
			WaitForSingleObject(timer, 5);
		else
			Sleep(1);
	}
	if (timer != nullptr)
		CloseHandle(timer);
	g_pad_thread.store(false);
}

// (The thread that presents, once a present.)
static void rec_flush()
{
	const bool want = g_rec.load(std::memory_order_relaxed);
	if (!want && g_rec_file == nullptr)
		return;
	const uint64_t now = now_us();
	if (g_rec_file == nullptr)
	{
		g_rec_file = _wfsopen(beside(L"framewarp-record.csv").c_str(), L"wb", _SH_DENYWR);
		if (g_rec_file == nullptr)
		{
			g_rec.store(false);
			say("Frame Warp: framewarp-record.csv could not be written; nothing is recorded");
			return;
		}
		setvbuf(g_rec_file, nullptr, _IOFBF, 1 << 20);
		g_rec_mouse = g_arrived_count.load(std::memory_order_acquire);
		g_rec_began_us.store(now);
		{
			std::lock_guard<std::mutex> hold(g_rec_lock);
			g_rec_text.clear();
		}
		g_pad_game_reads.store(0);
		g_pad_own_reads.store(0);
		if (!g_pad_thread.exchange(true))
			std::thread(pad_thread).detach();
		say("Frame Warp: recording the mouse, the pad and the frames (framewarp-record.csv, three minutes at most)");
	}
	const uint64_t newest = g_arrived_count.load(std::memory_order_acquire);
	if (newest - g_rec_mouse > ARRIVED - 2)
		g_rec_mouse = newest - (ARRIVED - 2);
	while (g_rec_mouse < newest)
	{
		const Arrived &one = g_arrived[++g_rec_mouse % ARRIVED];
		fprintf(g_rec_file, "M,%llu,%llu,%lld,%lld\n", g_rec_mouse, one.us, one.sum_x, one.sum_y);
	}
	std::string text;
	{
		std::lock_guard<std::mutex> hold(g_rec_lock);
		text.swap(g_rec_text);
	}
	fwrite(text.data(), 1, text.size(), g_rec_file);
	if (!want || now - g_rec_began_us.load() > REC_MOST_US)
	{
		g_rec.store(false);
		fclose(g_rec_file);
		g_rec_file = nullptr;
		g_rec_began_us.store(0);
		say("Frame Warp: the recording is done (framewarp-record.csv); of an Xbox pad, %llu reads by the game and %llu changes read by the add-on are in it",
			g_pad_game_reads.load(), g_pad_own_reads.load());
	}
}
// When the newest report came.
static std::atomic<uint64_t> g_last_report_us{0};
static std::atomic<bool> g_taken{false};
// Whether some module of the game reads the mouse's raw reports through the add-on (main exe or a helper DLL):
// only then may the add-on take the mouse's registration over, so that the game never meets a handle it cannot read.
static std::atomic<bool> g_raw_readers{false};
// A module that reads raw input in batches (GetRawInputBuffer). Its batches are hooked. If it is the only reader (its
// GetRawInputData, if it has one, passes through the add-on too), the add-on takes the mouse's registration over
// like for a reader of messages: it keeps the reports as they arrive and posts a made-up WM_INPUT for each one, as it
// does for a reader of messages. (UnityPlayer.dll reads its mouse only when its window is told a report came: the
// window's message reads that report through GetRawInputData, then empties the rest through GetRawInputBuffer, which
// is served from the kept reports here.) Otherwise the game's registration is left alone and the batches are only
// counted for the guessed camera.
static std::atomic<bool> g_raw_buffer_used{false};
static std::atomic<int> g_raw_batch_readers{0}; // (modules hooked for GetRawInputBuffer)
static std::atomic<int> g_raw_other_readers{0}; // (modules hooked for GetRawInputData alone)
static std::atomic<bool> g_batch_owned{false};  // (the add-on holds the mouse's registration for a batch reader)
static HWND g_mouse_window = nullptr;
// Where the game asked for the mouse's input (null: the window with the focus), and how.
static std::atomic<HWND> g_game_mouse_window{nullptr}, g_game_window{nullptr};
static std::atomic<DWORD> g_game_mouse_flags{0};
static std::atomic<uint64_t> g_passed_on{0}, g_kept_back{0};
static const uintptr_t MADE_UP = 0x4657000000000000ull, MADE_UP_MASK = 0xFFFF000000000000ull;

using RegisterRawInputDevicesFn = BOOL WINAPI(PCRAWINPUTDEVICE, UINT, UINT);
static RegisterRawInputDevicesFn *g_register_raw_input_devices = nullptr;

static void took(uint64_t report)
{
	uint64_t before = g_game_took.load(std::memory_order_relaxed);
	while (before < report && !g_game_took.compare_exchange_weak(before, report))
	{
	}
}

// Whether the add-on may hold the mouse's registration for this game: when the game's raw reads all pass through the
// add-on and can be served with its made-up handles. One batch reader (or one reader of single reports), and no
// other reader. Otherwise the game keeps its own registration.
static bool raw_takeover_ok()
{
	const int batch = g_raw_batch_readers.load(std::memory_order_relaxed), other = g_raw_other_readers.load(std::memory_order_relaxed);
	return batch != 0 ? batch == 1 && other == 0 : other != 0;
}

// Every time the game is handed reports (it reads one through GetRawInputData, or empties a batch through
// GetRawInputBuffer): up to which report it has been given, when, and on which thread. The guessed camera works out
// from these what the frame being presented was drawn from (see "A game without Streamline"), and the log says
// which thread reads the mouse and when. A lock of its own: the reading thread and the presenting thread both touch it.
struct Handout
{
	uint64_t report;  // (the newest report handed out by then)
	uint64_t us;
	DWORD tid;
};
static const int HANDOUTS = 32;
static Handout g_handouts[HANDOUTS];
static uint64_t g_handout_count = 0;
static std::mutex g_handout_lock;
// The thread that presents (set at each present: the log compares it with the thread that reads the mouse).
static std::atomic<DWORD> g_present_thread{0};
// For the log: how the base of the guessed camera came about in the presents since the last summary, for a batch
// reader whose registration the add-on holds. (Present thread only: written at the presents, read by line().)
static uint64_t g_owned_presents = 0, g_owned_by_prev = 0, g_owned_by_first = 0, g_owned_by_none = 0, g_owned_age_sum = 0, g_owned_between = 0;

static void handed_out(uint64_t report, uint64_t us, DWORD tid, bool batch)
{
	{
		std::lock_guard<std::mutex> hold(g_handout_lock);
		g_handouts[g_handout_count % HANDOUTS] = {report, us, tid};
		g_handout_count++;
	}
	static bool said[2] = {false, false};
	if (!said[batch ? 1 : 0])
	{
		said[batch ? 1 : 0] = true;
		say("Frame Warp: the game reads the mouse's reports on thread %lu%s (first: up to report %llu; the present is on thread %lu)", static_cast<unsigned long>(tid),
			batch ? ", in a batch" : "", report, static_cast<unsigned long>(g_present_thread.load(std::memory_order_relaxed)));
	}
}

// The harness (a plug-in of its own, for testing: it starts the game out of the way and drives it; on only in a
// game started with FRAMEWARP_HARNESS=1) hands the add-on mouse reports of its making, which go the way the
// mouse's own do; and asks for a picture of the screen.
static bool g_harness = false;
static std::atomic<int> g_shot{0};
static const UINT HARNESS_MOVE = WM_APP + 0x157, HARNESS_SHOT = WM_APP + 0x158, HARNESS_BUTTONS = WM_APP + 0x159;

static LRESULT CALLBACK mouse_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (g_harness && message == HARNESS_SHOT)
	{
		g_shot.store(1);
		return 0;
	}
	if (g_harness && (message == HARNESS_MOVE || message == HARNESS_BUTTONS))
	{
		HWND to = g_game_mouse_window.load(std::memory_order_relaxed);
		if (to == nullptr)
			to = g_game_window.load(std::memory_order_relaxed);
		const uint64_t report = g_arrived_count.load(std::memory_order_relaxed) + 1;
		const Arrived &last = g_arrived[(report - 1) % ARRIVED];
		Arrived &one = g_arrived[report % ARRIVED];
		const int64_t sum_x = last.sum_x, sum_y = last.sum_y;
		one.header = {};
		one.header.dwType = RIM_TYPEMOUSE;
		one.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
		one.header.wParam = RIM_INPUT;
		one.mouse = {};
		if (message == HARNESS_MOVE)
		{
			one.mouse.lLastX = static_cast<LONG>(static_cast<intptr_t>(wparam));
			one.mouse.lLastY = static_cast<LONG>(static_cast<intptr_t>(lparam));
		}
		else
		{
			one.mouse.usButtonFlags = static_cast<USHORT>(wparam);
			one.mouse.usButtonData = static_cast<USHORT>(static_cast<short>(lparam));
		}
		one.sum_x = sum_x + (to != nullptr ? one.mouse.lLastX : 0);
		one.sum_y = sum_y + (to != nullptr ? one.mouse.lLastY : 0);
		one.us = now_us();
		one.for_game = to != nullptr;
		g_arrived_count.store(report, std::memory_order_release);
		if (to != nullptr && PostMessageW(to, WM_INPUT, RIM_INPUT, static_cast<LPARAM>(MADE_UP | report)))
		{
			g_last_report_us.store(now_us(), std::memory_order_relaxed);
			g_passed_on++;
		}
		else
		{
			took(report);
			g_kept_back++;
		}
		return 0;
	}
	if (message == WM_INPUT)
	{
		struct
		{
			RAWINPUTHEADER header;
			RAWMOUSE mouse;
			BYTE more[128];
		} raw;
		UINT size = sizeof(raw);
		if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
			raw.header.dwType == RIM_TYPEMOUSE)
		{
			// On to the game, as it would have had it: while the game has the focus (or always, if it asked for that).
			HWND to = g_game_mouse_window.load(std::memory_order_relaxed);
			if (to == nullptr)
				to = g_game_window.load(std::memory_order_relaxed);
			bool ours = (g_game_mouse_flags.load(std::memory_order_relaxed) & RIDEV_INPUTSINK) != 0;
			bool front = false;
			if (const HWND focus = GetForegroundWindow())
			{
				DWORD process = 0;
				GetWindowThreadProcessId(focus, &process);
				front = process == GetCurrentProcessId();
			}
			// (A report the game is not to have, the mouse being another window's, does not turn its picture either.)
			const bool passed = to != nullptr && (front || ours);
			const uint64_t report = g_arrived_count.load(std::memory_order_relaxed) + 1;
			const Arrived &last = g_arrived[(report - 1) % ARRIVED];
			Arrived &one = g_arrived[report % ARRIVED];
			const bool relative = passed && (raw.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0;
			const int64_t sum_x = last.sum_x + (relative ? raw.mouse.lLastX : 0), sum_y = last.sum_y + (relative ? raw.mouse.lLastY : 0);
			one.header = raw.header;
			one.mouse = raw.mouse;
			one.sum_x = sum_x;
			one.sum_y = sum_y;
			one.us = now_us();
			one.for_game = passed;
			g_arrived_count.store(report, std::memory_order_release);
			if (passed)
				g_last_report_us.store(now_us(), std::memory_order_relaxed);

			if (passed && PostMessageW(to, WM_INPUT, front ? RIM_INPUT : RIM_INPUTSINK, static_cast<LPARAM>(MADE_UP | report)))
				g_passed_on++;
			else
			{
				// (Never to be read by the game: not news to it either.)
				took(report);
				g_kept_back++;
			}
		}
	}
	return DefWindowProcW(window, message, wparam, lparam);
}

static DWORD WINAPI mouse_thread(void *ready)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	WNDCLASSW cls = {};
	cls.lpfnWndProc = mouse_proc;
	cls.hInstance = g_module;
	cls.lpszClassName = L"FrameWarpMouse";
	RegisterClassW(&cls);
	g_mouse_window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_module, nullptr);
	SetEvent(static_cast<HANDLE>(ready));
	if (g_mouse_window == nullptr)
		return 1;
	MSG message;
	while (GetMessageW(&message, nullptr, 0, 0) > 0)
		DispatchMessageW(&message);
	return 0;
}

// The registration the game made (or is making) for the mouse, with our
// window in place of its own. Not for a registration that is not plainly the mouse's.
static bool ours_instead(RAWINPUTDEVICE &device)
{
	const DWORD kind = device.dwFlags & 0x30;
	// (Only for a game whose raw input reads can be served with the add-on's made-up handles; otherwise its own
	// registration is left exactly as it is.)
	if (g_mouse_window == nullptr || !raw_takeover_ok() || device.usUsagePage != 1 || device.usUsage != 2 || (device.dwFlags & RIDEV_REMOVE) != 0 ||
		kind == RIDEV_EXCLUDE || kind == RIDEV_PAGEONLY)
		return false;
	g_game_mouse_flags.store(device.dwFlags);
	g_game_mouse_window.store(device.hwndTarget);
	device.dwFlags |= RIDEV_INPUTSINK;
	device.hwndTarget = g_mouse_window;
	return true;
}

static BOOL WINAPI on_register_raw_input_devices(PCRAWINPUTDEVICE devices, UINT count, UINT size)
{
	if (devices == nullptr || size != sizeof(RAWINPUTDEVICE) || count == 0 || count > 64)
		return g_register_raw_input_devices(devices, count, size);
	RAWINPUTDEVICE mine[64];
	memcpy(mine, devices, count * sizeof(RAWINPUTDEVICE));
	bool taking = false, leaving = false;
	for (UINT i = 0; i < count; i++)
	{
		if (mine[i].usUsagePage == 1 && mine[i].usUsage == 2 && (mine[i].dwFlags & RIDEV_REMOVE) != 0)
			leaving = true;
		else if (ours_instead(mine[i]))
			taking = true;
	}
	const BOOL done = g_register_raw_input_devices(mine, count, size);
	if (done && (taking || leaving))
	{
		g_taken.store(taking);
		g_batch_owned.store(taking && g_raw_batch_readers.load(std::memory_order_relaxed) != 0);
		say("Frame Warp: the game %s the mouse's raw input (flags 0x%lX)%s", taking ? "registered for" : "let go of", g_game_mouse_flags.load(),
			taking ? (g_batch_owned.load(std::memory_order_relaxed) ? "; it arrives at the add-on first and is handed back in batches as the game reads it"
				: "; it arrives at the add-on first") : "");
	}
	return done;
}

// Once: the window, and the mouse if the game has registered for it already.
static void start_mouse()
{
	static bool started = false;
	if (started)
		return;
	started = true;
	const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	const HANDLE thread = ready != nullptr ? CreateThread(nullptr, 0, mouse_thread, ready, 0, nullptr) : nullptr;
	if (thread == nullptr || WaitForSingleObject(ready, 2000) != WAIT_OBJECT_0 || g_mouse_window == nullptr)
	{
		say("Frame Warp: no window for the mouse; it is taken as the game reads it");
		return;
	}
	CloseHandle(thread);
	// (Without a way to hand the game its reports, its own registration is left alone: see ours_instead.)
	if (!raw_takeover_ok())
	{
		const int batch = g_raw_batch_readers.load(std::memory_order_relaxed), other = g_raw_other_readers.load(std::memory_order_relaxed);
		say("Frame Warp: the game's mouse input is left as the game has it (%s)", batch + other == 0 ? "its raw input reads could not be followed"
			: batch != 0 && other != 0 ? "one part of it reads raw input in batches and another reads single reports" : "more than one part of it reads raw input in batches");
		return;
	}
	UINT count = 0;
	GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
	RAWINPUTDEVICE devices[64];
	if (count == 0 || count > 64 || GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1))
	{
		say("Frame Warp: the game has not registered for raw input yet; the mouse is taken over when it does");
		return;
	}
	for (UINT i = 0; i < count; i++)
	{
		const DWORD flags = devices[i].dwFlags;
		if (!ours_instead(devices[i]))
			continue;
		if (RegisterRawInputDevices(&devices[i], 1, sizeof(RAWINPUTDEVICE)))
		{
			g_taken.store(true);
			g_batch_owned.store(g_raw_batch_readers.load(std::memory_order_relaxed) != 0);
			say("Frame Warp: the game had registered for the mouse's raw input (flags 0x%lX); it arrives at the add-on first now%s", flags,
				g_batch_owned.load(std::memory_order_relaxed) ? " and is handed back in batches as the game reads it" : "");
		}
		else
			say("Frame Warp: the mouse's raw input could not be taken over (error %lu); it is taken as the game reads it", GetLastError());
		return;
	}
	say("Frame Warp: the game has not registered for the mouse's raw input yet; it is taken over when it does");
}

// --- What is known of each frame ---------------------------------------------

struct Vec3
{
	double x, y, z;
};

static Vec3 vec(const float *v)
{
	return {v[0], v[1], v[2]};
}
static double dot(const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

// A camera's three directions in the world (the world's Z is up).
struct Axes
{
	Vec3 right, up, fwd;
};

// `part` of the way from camera `a` to camera `b`, which are not far apart.
static Axes partway(const Axes &a, const Axes &b, double part)
{
	const double rest = 1.0 - part;
	const auto unit = [](const Vec3 &v) {
		const double length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
		return Vec3{v.x / length, v.y / length, v.z / length};
	};
	const auto less = [](const Vec3 &v, const Vec3 &along) {
		const double by = v.x * along.x + v.y * along.y + v.z * along.z;
		return Vec3{v.x - along.x * by, v.y - along.y * by, v.z - along.z * by};
	};
	Axes mid;
	const auto mix = [&](const Vec3 &u, const Vec3 &v) { return Vec3{u.x * rest + v.x * part, u.y * rest + v.y * part, u.z * rest + v.z * part}; };
	mid.fwd = unit(mix(a.fwd, b.fwd));
	mid.right = unit(less(mix(a.right, b.right), mid.fwd));
	mid.up = unit(less(less(mix(a.up, b.up), mid.fwd), mid.right));
	return mid;
}

// The camera turned by `heading` about the world's up and then by `pitch`
// about its own right (radians; the heading is atan2(fwd.y, fwd.x), the
// pitch asin(fwd.z)).
static Axes turned(const Axes &a, double heading, double pitch)
{
	const double c = std::cos(heading), s = std::sin(heading);
	const auto about_up = [&](const Vec3 &v) { return Vec3{v.x * c - v.y * s, v.x * s + v.y * c, v.z}; };
	const Vec3 right = about_up(a.right), up = about_up(a.up), fwd = about_up(a.fwd);
	const double cp = std::cos(pitch), sp = std::sin(pitch);
	return {right, {up.x * cp - fwd.x * sp, up.y * cp - fwd.y * sp, up.z * cp - fwd.z * sp},
		{fwd.x * cp + up.x * sp, fwd.y * cp + up.y * sp, fwd.z * cp + up.z * sp}};
}

static double heading_of(const Vec3 &fwd)
{
	return std::atan2(fwd.y, fwd.x);
}
static double pitch_of(const Vec3 &fwd)
{
	return std::asin(std::clamp(fwd.z, -1.0, 1.0));
}
static double wrapped(double angle)
{
	const double pi = 3.14159265358979323846;
	while (angle > pi)
		angle -= 2 * pi;
	while (angle < -pi)
		angle += 2 * pi;
	return angle;
}
static double between(const Vec3 &a, const Vec3 &b)
{
	return std::acos(std::clamp(dot(a, b), -1.0, 1.0));
}

// World to view for a camera at the origin (the warp turns, it does not
// move, so both cameras are put there): rows are the world's axes, columns
// the camera's right, up and forward.
static void world_to_view(const Axes &a, float out[16])
{
	const float m[16] = {
		static_cast<float>(a.right.x), static_cast<float>(a.up.x), static_cast<float>(a.fwd.x), 0,
		static_cast<float>(a.right.y), static_cast<float>(a.up.y), static_cast<float>(a.fwd.y), 0,
		static_cast<float>(a.right.z), static_cast<float>(a.up.z), static_cast<float>(a.fwd.z), 0,
		0, 0, 0, 1};
	memcpy(out, m, sizeof(m));
}

// The same for a camera that stands `at` from where the world is counted from.
static void world_to_view_at(const Axes &a, const double at[3], float out[16])
{
	world_to_view(a, out);
	out[12] = static_cast<float>(-(at[0] * a.right.x + at[1] * a.right.y + at[2] * a.right.z));
	out[13] = static_cast<float>(-(at[0] * a.up.x + at[1] * a.up.y + at[2] * a.up.z));
	out[14] = static_cast<float>(-(at[0] * a.fwd.x + at[1] * a.fwd.y + at[2] * a.fwd.z));
}

// From one place to another, if that is a step: not nothing (a tenth of a millimetre) and not a jump (a metre).
static bool stepped(const double from[3], const double to[3], double out[3])
{
	const double step[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
	const double far_off = std::sqrt(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]);
	const bool is = far_off > 1e-4 && far_off < 1.0;
	for (int i = 0; i < 3; i++)
		out[i] = is ? step[i] : 0.0;
	return is;
}

// Whether a warp can map each pixel's ray in one step, with no depth read at all (the shader's flags.z): the target
// camera stands exactly where the picture's camera stands (a pure turn). A game without Streamline turns its camera
// on the spot, so its frames take it whenever the eye does not move. Streamline 1.x frames take it as well: the mouse
// turns the picture's own camera (turned(), the place kept) and nothing moves the eye; a frame aimed at the game's
// own next camera only when both cameras' places are known and the same (a tenth of a millimetre). Never when the
// warp moves the eye (the Movement setting, a third-person arm, a frozen frame) or the camera may be on the move
// (walking). See warp_at_present and Own::rotation_only.
static bool pure_turn(bool generic, bool sl1_here, bool frozen, const double moved[3], bool walking, bool next_here, bool frame_has_pos,
	bool next_has_pos, const double frame_pos[3], const double next_pos[3])
{
	if (frozen || walking || moved[0] != 0 || moved[1] != 0 || moved[2] != 0)
		return false;
	if (generic)
		return true;
	if (!sl1_here)
		return false;
	if (!next_here)
		return true;  // (turned(): the picture's own camera, turned about its own place)
	if (!frame_has_pos || !next_has_pos)
		return false;
	const double dx = next_pos[0] - frame_pos[0], dy = next_pos[1] - frame_pos[1], dz = next_pos[2] - frame_pos[2];
	return dx * dx + dy * dy + dz * dz <= 1e-8;
}

// A check of the camera's place and of the matrices built from it: the game
// tells Streamline, with each frame, the matrix from this frame's picture to
// the one before. The same matrix is built here from the two cameras, and the
// two are compared by where they put points of the picture (in pixels of a
// picture 2560 wide), with the camera's place and without it.
struct Placed
{
	uint64_t count = 0;
	double off_sum = 0, off_most = 0, without_sum = 0, step_sum = 0;
};
static Placed g_placed;
// The camera's place goes into the warp only while that check holds: a score
// that a frame in agreement raises by one and one out of it lowers by four
// (0 to 60; in the warp from 30).
static std::atomic<int> g_place_score{0};
static const int PLACE_ON = 30, PLACE_MOST = 60;
#include "camera_profiles.h"

struct Frame
{
	views::Pose profile = {};
	uint32_t index = 0xFFFFFFFFu;
	bool has_camera = false, has_mouse = false;
	Axes axes = {};
	float view_to_clip[16] = {};
	float fov = 0;
	bool depth_inverted = false;
	// Where the camera stands in the game's world.
	double pos[3] = {};
	bool has_pos = false;
	// The mouse's sums and the time when the game began to simulate the frame.
	int64_t mouse[2] = {};
	// How many mouse reads there had been when those sums were current (a game whose mouse is read as it reads it;
	// the input delay never looks further back than this read).
	uint64_t mouse_reads = 0;
	uint64_t simulated_us = 0;
	// The newest mouse report the game had read by then (if the mouse arrives at the add-on first).
	uint64_t game_took = 0;
	bool taken = false;
	// Which of our copies holds its depth, and the part of it that counts.
	int depth = -1;
	uint32_t depth_size[2] = {};
	// Which of our copies holds its motion vectors (MVec), the part that counts, and why a copy was not made.
	int mv = -1;
	uint32_t mv_size[2] = {};
	DXGI_FORMAT mv_format = DXGI_FORMAT_UNKNOWN;
	// Streamline's motion-vector constants, stored for the RG-MC gate and log (the clip matrices are logged only).
	float mv_clip_to_prev[16] = {}, mv_prev_to_clip[16] = {}, mv_jitter[2] = {}, mv_scale[2] = {}, mv_invalid = 0, mv_near = 0, mv_far = 0;
	uint8_t mv_flags = 0, mv_fail = 0;
	// How far ahead of the game's own camera the frame was drawn (heading and pitch, radians; see "Drawing ahead").
	double lead[2] = {};
	bool has_lead = false;
	// The stick's turn summed up to the camera it was drawn with (see "The stick").
	double stick[2] = {};
	// Which of the cameras handed over it was drawn with (counted from 1; 0: not known), and where that one stands.
	uint64_t handed = 0;
	double handed_pos[3] = {};
};

// Everything below is under this lock: the game's threads write, the thread
// that presents reads.
static CRITICAL_SECTION g_lock;
static Frame g_frames[64];

static Frame &frame_for(uint32_t index)
{
	Frame &frame = g_frames[index & 63];
	if (frame.index != index)
	{
		frame = Frame{};
		frame.index = index;
	}
	return frame;
}

// The newest camera the game has handed over for a frame after `after` (the frame now being presented's own number):
// the game's real next camera, for the frame it has not presented yet (N+1, or one after that if the game is further
// ahead). False when none was handed over yet. (Under g_lock.)
static bool newest_camera_after(uint32_t after, Frame &out)
{
	bool found = false;
	for (uint32_t k = 1; k <= 8; k++)
	{
		const uint32_t index = after + k;
		const Frame &one = g_frames[index & 63];
		if (one.index != index || !one.has_camera)
			continue;
		out = one;
		found = true;
	}
	return found;
}

// --- How far a mouse count turns the camera, measured ------------------------

// One axis (0: the heading from the mouse's x, 1: the pitch from its y).
struct Axis
{
	// Radians a count, once enough frames agree on it.
	double per_count = 0;
	bool known = false;
	// What the last frames the mouse moved in gave, each on its own.
	double window[15] = {};
	int count = 0, next = 0;
	// Raised by a frame the measure foretold, cut by one it did not; the
	// axis is warped while it is high.
	int trust = 0;
	// The last frames the mouse moved in: its counts, and the turn the camera made. See SWAY.
	double said[32] = {}, did[32] = {};
	int said_count = 0, said_next = 0;
	// The view's field of view (degrees) the samples and per_count are kept at. A narrower view (a weapon's
	// sights, a scope) turns the camera by less a count, roughly in proportion to it; a real change of it starts
	// the window again at the new view (see measured).
	double fov = 0;
	// Samples at a new field of view still to go into the window before verdicts are given again. Until then the
	// verdict is left open, so the new view settles before anything is held against the mouse.
	int settle = 0;
	// Misses in a row with no foretold frame between; trust is cut on the second, not the first.
	int bad = 0;
	// What the counts have foretold and the camera has not turned yet (radians, signed): the mouse's reports and
	// the game's frames are not in step, so a fast flick's turn can arrive on frames that carry no counts, and a
	// frame whose counts arrived while the camera was still making an earlier turn shows that earlier turn the
	// other way. Each counted frame adds what it foretold less what the camera turned, the old debt halved; a
	// turn with no counts that pays the debt off (same sign, no more than the debt plus the usual allowance) is
	// not held against the mouse. A cut by no counts and a change of the field of view clear it.
	double owed = 0;
};
static Axis g_axis[2];
static const int TRUST_MOST = 24, TRUST_ON = 12, TRUST_CUT = 6;
// Samples at a new field of view before misses are held against the mouse: as many as the window needs to agree
// on a rate of its own.
static const int FOV_SETTLE = 8;
// How much of an unpaid debt (Axis::owed) carries to the next counted frame, and the most of it that is kept
// (radians, about 5 degrees): a flick's turn is paid back within a few frames, and a debt that has not been paid
// by then is not kept for long.
static const double OWED_KEEP = 0.5, OWED_MOST = 5.0 / 57.29577951308232;
// The game turns the camera a little by itself as the player walks (in Cyberpunk 2077 about twice a second; in a
// record of play, by under 0.23 degrees a frame for 95 frames in 100 and under 0.85 for 99). It comes on top of what
// the mouse does: a count went on turning the camera by the same 0.03 degrees throughout. A frame that is off by no
// more than this is therefore not held against the mouse straight away. It is, if the camera did not turn at all
// (a menu), or if over the last frames the camera has not turned by what the counts foretell: the turn fitted to
// the counts by least squares, and the fit off from one by more than 0.15 and by more than 3.5 of its own
// uncertainties. Otherwise the frame is left open: trust neither raised nor cut. Tried on the record: the axes were
// trusted on 91% and 86% of the frames the mouse moved in (82% and 69% before), and with the camera made to turn
// half as much, or not at all under the same sway, on about as few as before (5% and 19% against 3% and 14%).
static const double SWAY = 0.0087;
// The camera also turns the same way as the counts foretell but by another share of it: in Bright Memory:
// Infinite on fast turns by about 0.80 of it (0.8003 sideways and up and down alike, whether a count gave 0.09
// or 0.033 degrees), and for seconds at a time by about 0.4 of it on one axis only. A frame like that is not a
// miss to hold against the mouse: two of them in a row took 6 of 24 trust, four took it under the warp's 12,
// and the layer then showed the game's own frames in between for as long as the mouse moved fast. Such a frame
// is left open as short or long, trust neither raised nor cut, and the window no longer follows the stretch:
// its vote on a new rate is taken only while the fit says the camera turned what the counts foretold at the
// rate in use (see RATE_CLOSE). A rate far from that one (under SHORT_MOST or over LONG_MOST of it) still takes
// over through steady_recent. A frame is held against the mouse only if over the last frames the camera has
// turned by under this share of what the counts foretold or over that, which says the mouse is not what turns
// it: the fit below under 0.3 or over 1.6. Read off a record of play: of 67 large samples at a settled rate,
// 47 were short by 0.80, 11 were foretold and 9 other.
static const double SHORT_MOST = 0.3, LONG_MOST = 1.6;
// How near the fit must be to one for the window to vote a new rate: the fit ring (up to 32 samples, once it holds
// 8) must say the camera turned what the counts foretold at the rate in use, within this share of it, and every
// sample in the ring must lie within 15% of the middle being voted on (so a stretch the camera is in the middle
// of, or has just left, cannot vote its share in while the ring still holds turns at the rate in use). An axis
// still learning, or a new view whose fit ring has just been emptied, has no fit yet and votes as before. On the
// 30 Dec session at 14:32:07.9 an up/down stretch at about 0.70 of the rate in use voted the rate from -0.07847
// to -0.05392 degrees a count (fit +0.70 +/- 0.10); with this gate that vote is not taken. Without the second
// part, ten frames at 0.7 of the rate in use voted the 0.7 rate at the ninth frame (fit 0.97, 9 of 15 agree),
// and after the camera returned to the rate in use the rate stayed 0.7: the fit was 1.25, away from one, so the
// window could not vote it back, and steady takeover needs a share over 1.6 or under 0.3.
static const double RATE_CLOSE = 0.15;

struct Checks
{
	uint64_t told = 0, missed = 0, open = 0, short_of = 0, long_of = 0;
	double off_sum = 0, off_most = 0;
};
static Checks g_checks[2];

// How far the camera built from the measures (as the warp builds its own)
// was from the game's next camera.
struct Built
{
	uint64_t count = 0;
	double off_sum = 0, off_most = 0;
};
static Built g_built;

// The camera turned by `angle` while the game was handed `counts` of the mouse.
// The game's own look code passes through the add-on (Cyberpunk 2077: see Looked). It then says what the mouse turns
// and by how much, and nothing of that is worked out from the camera.
static bool g_look_hooked = false;

// Samples of the calibration log: the first CAL_LINES_FIRST of each axis, then every CAL_LINES_EVERY-th, and every
// miss, so the log says what the measure saw around a turn of the view without filling up.
static const uint64_t CAL_LINES_FIRST = 60, CAL_LINES_EVERY = 40;
static uint64_t g_cal_samples[2] = {};

// (7 of the newest 8 samples agree on a rate of their own: the newest 7 in the window ring and this frame's ratio,
// within 15% of their middle one, of the same sign as the rate in use and far from nothing. `middle` is that middle
// ratio, radians a count, and `agreed` how many of the 8 are within 15% of it. Taken before the ring is written; the
// verdict and the window update both use it.)
static bool steady_recent(const Axis &axis, double ratio, double &middle, int &agreed)
{
	agreed = 0;
	if (axis.count < 7)
		return false;
	double sorted[8];
	sorted[0] = ratio;
	for (int i = 0; i < 7; i++)
		sorted[i + 1] = axis.window[(axis.next - 1 - i + 15) % 15];
	std::sort(sorted, sorted + 8);
	middle = sorted[4];
	if (std::fabs(middle) <= 2e-5 || (middle > 0) != (axis.per_count > 0))
		return false;
	for (int i = 0; i < 8; i++)
		agreed += std::fabs(sorted[i] - middle) <= 0.15 * std::fabs(middle) ? 1 : 0;
	return agreed >= 7;
}

static void measured(int which, double counts, double angle, double fov)
{
	Axis &axis = g_axis[which];
	if (g_look_hooked)
	{
		// (Only counted: how well what the look code said foretold the game's next camera.)
		if (counts != 0 && axis.known && axis.trust >= TRUST_ON)
		{
			const double told = axis.per_count * counts, off = std::fabs(angle - told);
			Checks &checks = g_checks[which];
			checks.told++;
			checks.missed += off > 1.5 * std::fabs(axis.per_count) + 0.1 * std::fabs(told) ? 1 : 0;
			checks.off_sum += off;
			checks.off_most = std::max(checks.off_most, off);
		}
		return;
	}
	const char *name = which == 0 ? "sideways" : "up and down";
	constexpr double per_degree = 57.29577951308232;
	// The game turns the camera by less for a count while the view is narrower (a weapon's sights, a scope): in
	// Bright Memory: Infinite 0.0885 degrees a count at a field of view of 90 and 0.0523 at 57.2, near 57.2 / 90 of
	// it but not always exactly. A real change of the field of view therefore starts the window again at the new
	// view: the old samples said what a count gave at the old view and say nothing exact of the new one. The rate
	// is first guessed by the ratio of the views, then measured again from the new samples; until the window holds
	// enough of them the axis settles and no verdict is held against the mouse. (A change under 2% is only
	// followed; a game that does not scale this way, or a field of view not to be believed, is left as it was.)
	if (fov > 1.0 && fov < 179.0)
	{
		const double scale = axis.fov > 1.0 && axis.fov < 179.0 ? fov / axis.fov : 1.0;
		if (scale >= 0.25 && scale <= 4.0)
		{
			if (scale != 1.0 && std::fabs(scale - 1.0) > 0.02)
			{
				const double was = axis.per_count;
				axis.per_count *= scale;
				axis.count = axis.next = 0;
				memset(axis.window, 0, sizeof(axis.window));
				axis.said_count = axis.said_next = 0;
				memset(axis.said, 0, sizeof(axis.said));
				memset(axis.did, 0, sizeof(axis.did));
				axis.bad = 0;
				axis.owed = 0;
				axis.settle = axis.known ? FOV_SETTLE : 0;
				say("Frame Warp: the view's field of view went from %.1f to %.1f degrees: the turn a mouse count gives %s starts again from %.5f degrees (was %.5f, trust %d of %d, %d samples to settle)",
					axis.fov, fov, name, axis.per_count * 57.29577951308232, was * 57.29577951308232, axis.trust, TRUST_MOST, axis.settle);
			}
			axis.fov = fov;
		}
	}
	const bool settling = axis.settle > 0;
	if (counts == 0)
	{
		// Turned by something else (a scene, a pad, a vehicle): not the mouse's to foretell. A turn of the view
		// while it settles (a new field of view) is not held against the mouse either, nor is a turn that pays off
		// what the counts foretold and the camera had not turned yet (see Axis::owed).
		axis.bad = 0;
		if (std::fabs(angle) > 0.01)
		{
			const int was = axis.trust;
			const double allowance = 1.5 * std::fabs(axis.per_count);
			if (settling)
				say("Frame Warp trust: %s %d, kept, no counts while settling (camera turned %.3f deg with no counts, %d to settle); sample %llu, fov %.1f, rate %.5f deg a count, window %d",
					name, was, angle * per_degree, axis.settle, static_cast<unsigned long long>(g_cal_samples[which]), fov, axis.per_count * per_degree, axis.count);
			else if (axis.known && axis.owed != 0 && (angle > 0) == (axis.owed > 0) && std::fabs(angle) <= std::fabs(axis.owed) + allowance)
			{
				axis.owed -= angle;
				say("Frame Warp trust: %s %d, kept, no counts, the turn is paid out of what the counts foretold (camera turned %.3f deg, %.3f deg of the debt left); sample %llu, fov %.1f, rate %.5f deg a count, window %d",
					name, was, angle * per_degree, axis.owed * per_degree, static_cast<unsigned long long>(g_cal_samples[which]), fov, axis.per_count * per_degree, axis.count);
			}
			else
			{
				axis.owed = 0;
				axis.trust = std::max(0, was - TRUST_CUT);
				if (axis.trust != was)
					say("Frame Warp trust: %s %d -> %d, cut by no counts (camera turned %.3f deg with no counts, settled, %d to settle); sample %llu, fov %.1f, rate %.5f deg a count, window %d",
						name, was, axis.trust, angle * per_degree, axis.settle, static_cast<unsigned long long>(g_cal_samples[which]), fov, axis.per_count * per_degree, axis.count);
			}
		}
		return;
	}
	const uint64_t nth = ++g_cal_samples[which];
	const bool in_window = std::fabs(counts) >= 6 && std::fabs(counts) <= 4000;
	// (A rate of its own that the newest samples hold: see steady_recent.)
	double steady_middle = 0;
	int steady_agreed = 0;
	const bool steady = steady_recent(axis, angle / counts, steady_middle, steady_agreed);
	// 1: foretold, -1: not, 0: left open (verdict_text says why).
	int verdict = 0;
	// (When left open: 0 off by no more than the sway, or still settling; 1 short of the foretold turn; 2 long.)
	int left = 0;
	const char *verdict_text = "not known yet";
	double told = 0, off = 0, within = 0;
	// (The turn fitted to the counts over the last frames, by least squares, as a share of what the counts foretell,
	// and how unsure the fit is: see SWAY, SHORT. Only frames the window can measure and of a settled view feed it.)
	bool fitted = false;
	double fit = 1, unsure = 0;
	char fit_said[48] = "not fitted";
	if (axis.known)
	{
		told = axis.per_count * counts;
		off = std::fabs(angle - told);
		within = 1.5 * std::fabs(axis.per_count) + 0.1 * std::fabs(told);
		if (in_window && !settling)
		{
			const int kept = static_cast<int>(sizeof(axis.said) / sizeof(axis.said[0]));
			axis.said[axis.said_next] = counts;
			axis.did[axis.said_next] = angle;
			axis.said_next = (axis.said_next + 1) % kept;
			axis.said_count = std::min(kept, axis.said_count + 1);
		}
		fitted = axis.said_count >= 8;
		if (fitted)
		{
			double both = 0, square = 0;
			for (int i = 0; i < axis.said_count; i++)
			{
				const double t = axis.per_count * axis.said[i];
				both += t * axis.did[i];
				square += t * t;
			}
			fit = square > 0 ? both / square : 1;
			double spread = 0;
			for (int i = 0; i < axis.said_count; i++)
			{
				const double rest = axis.did[i] - fit * axis.per_count * axis.said[i];
				spread += rest * rest;
			}
			unsure = square > 0 ? std::sqrt(spread / ((axis.said_count - 1) * square)) : 0;
			std::snprintf(fit_said, sizeof(fit_said), "fit %+.2f +/- %.2f of 1", fit, unsure);
		}
		// (The camera turned the same way as the counts foretold, and the last frames say it is following the
		// mouse, by this share or another: see SHORT.)
		const bool same_way = angle != 0 && (angle > 0) == (told > 0);
		const bool follows = !fitted || (fit > SHORT_MOST && fit < LONG_MOST);
		const int share = std::fabs(angle) < std::fabs(told) ? 1 : 2;
		if (settling)
		{
			// (A new view: the guess may be a few percent out and the camera and mouse may not agree yet.)
			verdict = 0;
			verdict_text = "open (settling)";
		}
		else if (off <= within)
		{
			verdict = 1;
			verdict_text = "foretold";
		}
		else if (std::fabs(angle) < 1e-5)
		{
			// (The camera stood still: what came before says nothing of what the mouse is moving now.)
			axis.said_count = axis.said_next = 0;
			verdict = -1;
			verdict_text = "MISSED";
		}
		else if (off <= within + SWAY)
		{
			verdict = 0;
			verdict_text = "open (sway)";
			if (fitted && std::fabs(fit - 1) > std::max(0.15, 3.5 * unsure))
			{
				// (Over the last frames the camera has not turned by what the counts foretold, by more than
				// the fit is unsure: held against the mouse, unless it turned the same way by a steady share.)
				if (same_way && follows)
				{
					left = share;
					verdict_text = left == 1 ? "open (sway, short)" : "open (sway, long)";
				}
				else
				{
					verdict = -1;
					verdict_text = "MISSED";
				}
			}
		}
		else if (same_way && (follows || steady))
		{
			// (Same way as the mouse, by another share of what the counts foretold: short or long, not a miss. A
			// steady new rate of its own, 7 of the newest 8 agreeing, is left open too until the window takes it.)
			verdict = 0;
			left = share;
			verdict_text = left == 1 ? "open (short)" : "open (long)";
		}
		else
		{
			verdict = -1;
			verdict_text = "MISSED";
		}
		// Trust: raised by a frame that was foretold, cut when frames are missed twice in a row. A single miss
		// (the first after a view settles, or a small slip) only notes itself; a count too small to measure with
		// is still counted as missed below, but never cuts trust.
		if (verdict > 0)
		{
			const int was = axis.trust;
			axis.trust = std::min(TRUST_MOST, axis.trust + 1);
			axis.bad = 0;
			if (axis.trust != was)
				say("Frame Warp trust: %s %d -> %d, raised by a foretold frame (counts %+.0f, turn %+.4f deg, foretold %+.4f); sample %llu, fov %.1f, rate %.5f deg a count, window %d, %s",
					name, was, axis.trust, counts, angle * per_degree, told * per_degree, static_cast<unsigned long long>(nth), fov, axis.per_count * per_degree, axis.count, fit_said);
		}
		else if (verdict < 0 && in_window)
		{
			if (++axis.bad >= 2)
			{
				const int was = axis.trust;
				axis.trust = std::max(0, axis.trust - TRUST_CUT);
				axis.bad = 0;
				if (axis.trust != was)
					say("Frame Warp trust: %s %d -> %d, cut by two misses in a row (counts %+.0f, turn %+.4f deg, foretold %+.4f, %s); sample %llu, fov %.1f, rate %.5f deg a count, window %d, %s",
						name, was, axis.trust, counts, angle * per_degree, told * per_degree, share == 1 ? "short of it" : "long of it", static_cast<unsigned long long>(nth), fov, axis.per_count * per_degree, axis.count, fit_said);
			}
		}
		// (What this frame's counts foretold, less what the camera turned: the debt a turn with no counts may pay.
		// Frames of a settling view are left out, as for the fit.)
		if (!settling)
			axis.owed = std::clamp(axis.owed * OWED_KEEP + (told - angle), -OWED_MOST, OWED_MOST);
		Checks &checks = g_checks[which];
		checks.told++;
		checks.missed += verdict < 0 ? 1 : 0;
		checks.open += verdict == 0 && left == 0 ? 1 : 0;
		checks.short_of += verdict == 0 && left == 1 ? 1 : 0;
		checks.long_of += verdict == 0 && left == 2 ? 1 : 0;
		checks.off_sum += off;
		checks.off_most = std::max(checks.off_most, off);
	}
	// (Every sample the window can take counts one off the settling count: see FOV_SETTLE.)
	if (settling && in_window)
		axis.settle--;
	if (in_window)
	{
		axis.window[axis.next] = angle / counts;
		axis.next = (axis.next + 1) % 15;
		axis.count = std::min(15, axis.count + 1);
		if (axis.count >= 8)
		{
			double sorted[15];
			std::copy(axis.window, axis.window + axis.count, sorted);
			std::sort(sorted, sorted + axis.count);
			const double middle = sorted[axis.count / 2];
			int agree = 0;
			for (int i = 0; i < axis.count; i++)
				agree += std::fabs(sorted[i] - middle) <= 0.15 * std::fabs(middle) ? 1 : 0;
			// (A middle of nothing: the mouse is moving something that is not the camera, a menu's pointer. A vote
			// is taken only while the fit says the camera turns what the counts foretold at the rate in use and
			// every sample in the fit ring lies within 15% of the middle voted on, or before the fit ring holds
			// 8 samples of the axis or of the new view: see RATE_CLOSE.)
			bool may_vote = true;
			if (fitted)
			{
				may_vote = std::fabs(fit - 1) <= RATE_CLOSE;
				for (int i = 0; i < axis.said_count && may_vote; i++)
					may_vote = std::fabs(axis.did[i] / axis.said[i] - middle) <= 0.15 * std::fabs(middle);
			}
			if (std::fabs(middle) > 2e-5 && agree * 10 >= axis.count * 6 && may_vote)
			{
				const double was = axis.per_count;
				const bool was_known = axis.known;
				axis.per_count = middle;
				axis.known = true;
				if (was_known && middle != was)
					say("Frame Warp rate: %s %.5f -> %.5f deg a count, window median (%d of %d agree); %s, window %d, fov %.1f, sample %llu",
						name, was * per_degree, middle * per_degree, agree, axis.count, fit_said, axis.count, fov, static_cast<unsigned long long>(nth));
			}
		}
		// (A steady new rate far from the one in use takes over the window at once, in addition to the vote above,
		// which stays and can still change the rate back.)
		if (axis.known && steady && (std::fabs(steady_middle) > LONG_MOST * std::fabs(axis.per_count) || std::fabs(steady_middle) < SHORT_MOST * std::fabs(axis.per_count)))
		{
			const double was = axis.per_count;
			axis.per_count = steady_middle;
			say("Frame Warp rate: %s %.5f -> %.5f deg a count, steady recent samples (%d of 8 agree); %s, window %d, fov %.1f, sample %llu",
				name, was * per_degree, axis.per_count * per_degree, steady_agreed, fit_said, axis.count, fov, static_cast<unsigned long long>(nth));
		}
	}
	// One line per sample for the first CAL_LINES_FIRST of an axis, then one every CAL_LINES_EVERY, and every miss.
	if (nth <= CAL_LINES_FIRST || nth % CAL_LINES_EVERY == 0 || verdict < 0)
	{
		const uint64_t reported_at = g_last_report_us.load(std::memory_order_relaxed);
		const double report_ms = reported_at != 0 ? static_cast<double>(now_us() - reported_at) / 1000.0 : 0.0;
		say("Frame Warp calibration: %s sample %llu, fov %.1f: %+.0f counts -> %+.4f deg, foretold %+.4f, off %.4f of %.4f, %s; %s %.5f deg a count, window %d, trust %d of %d, %d to settle, %s, %s, report %.1f ms old",
			name, static_cast<unsigned long long>(nth), fov, counts, angle * per_degree, told * per_degree, off * per_degree, within * per_degree, verdict_text,
			in_window ? "counted" : "left out of the window", axis.per_count * per_degree, axis.count, axis.trust, TRUST_MOST, axis.settle,
			axis.bad != 0 ? "one miss in a row" : "no miss in a row", fit_said, report_ms);
	}
}

// --- The frame's depth, copied ------------------------------------------------

struct DepthTag
{
	ID3D12Resource *texture = nullptr;
	uint32_t state = 0;
	uint32_t size[2] = {};
};
static DepthTag g_depth_tag;

static ID3D12Device *g_device = nullptr;
// The device as the game has it: ReShade's wrapper of the one above (and
// Streamline's of that). ReShade wraps descriptor heaps, and only a command
// list made through its device takes a wrapped heap; NVIDIA's runtime binds
// heaps made through the game's device, so the list it records on must be
// made through that device too.
static ComPtr<ID3D12Device> g_game_device;
static ComPtr<ID3D12Resource> g_depth[3];
static uint64_t g_depth_like[3] = {};
// Textures no longer used, each kept until lists that may name it have run.
static std::vector<std::pair<uint64_t, ComPtr<ID3D12Resource>>> g_retired;
static std::atomic<uint64_t> g_presents{0};

static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

static D3D12_RESOURCE_BARRIER transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = resource;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = before;
	barrier.Transition.StateAfter = after;
	return barrier;
}

static ComPtr<ID3D12Resource> texture(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags)
{
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = width;
	desc.Height = height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.Flags = flags;
	ComPtr<ID3D12Resource> made;
	if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, REST, nullptr, IID_PPV_ARGS(&made))))
		return nullptr;
	return made;
}

static std::atomic<bool> g_on{true}, g_gave_up{false};
static base_cap::Limiter g_cap;
static int g_cap_choice = 8000; // Menu preference, retained when the cap is off.
// Whether the camera's going through the world (walking) is in the warp, or its turning alone.
static std::atomic<bool> g_move{false};

static std::atomic<bool> g_mv_aware{false}, g_mv_capture{false};
// The readback proof every copied frame (ExtraMotionCapture 2 or more) instead of sampled (1).
static std::atomic<bool> g_mv_proof_all{false};
// Copies made with capture on since the present copy's objects were made (the sampling phase).
static uint32_t g_mv_proof_seen = 0;

static void load_movement()
{
	bool move = false;
	g_move.store(reshade::get_config_value(nullptr, "FrameWarp", "Movement", move) && move);
}

// The motion-aware experiment (extra-layer pictures only, software warp only): both default off, read once at start.
// ExtraMotionCapture: 1 samples the readback proof (the first 16 copied frames, then every 8th); 2 or more
// proves every copied frame.
static void load_motion_aware()
{
	int aware = 0, capture = 0;
	const bool on = reshade::get_config_value(nullptr, "FrameWarp", "ExtraMotionAware", aware) && aware != 0;
	g_mv_aware.store(on, std::memory_order_relaxed);
	g_mv_capture.store(on && reshade::get_config_value(nullptr, "FrameWarp", "ExtraMotionCapture", capture) && capture != 0, std::memory_order_relaxed);
	g_mv_proof_all.store(on && capture >= 2, std::memory_order_relaxed);
}
// A check of the whole path without anyone at the mouse: with a file
// framewarp-selftest.on next to the add-on, the first frames that have a
// camera and a depth are warped by a sixth of a degree, whatever the mouse does.
static int g_selftest = 0;
static std::atomic<uint64_t> g_depth_copies{0};

// What a depth format is copied into, so that the warp and the gun's mask can read it as numbers: the number
// format of the same family (a copy stays within one format family). False for a format not known here.
static bool depth_copy_format(DXGI_FORMAT from, DXGI_FORMAT *to)
{
	switch (from)
	{
	case DXGI_FORMAT_R32_TYPELESS:
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_R32_FLOAT:
		*to = DXGI_FORMAT_R32_FLOAT;
		return true;
	case DXGI_FORMAT_R32G8X24_TYPELESS:
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
	case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
		*to = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		return true;
	case DXGI_FORMAT_R16_TYPELESS:
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_R16_UNORM:
		*to = DXGI_FORMAT_R16_UNORM;
		return true;
	default:
		return false;
	}
}

// On the game's own list, while the depth is as the game tagged it: the
// frame's depth is copied into a texture of ours, since the game draws the
// next frame's over it. (Under the lock.)
static void copy_depth(uint32_t index, ID3D12GraphicsCommandList *list)
{
	const DepthTag tag = g_depth_tag;
	if (tag.texture == nullptr || g_device == nullptr || list == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = tag.texture->GetDesc();
	if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
		return;
	// Read as plain numbers where the format allows a copy into one that is.
	DXGI_FORMAT format = desc.Format;
	D3D12_RESOURCE_FLAGS flags = desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	DXGI_FORMAT known;
	if (depth_copy_format(desc.Format, &known))
	{
		format = known;
		flags = D3D12_RESOURCE_FLAG_NONE;
	}
	const int slot = static_cast<int>(index % 3);
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_depth_like, sizeof(like)) != 0)
	{
		for (ComPtr<ID3D12Resource> &old : g_depth)
			if (old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(old));
		memcpy(g_depth_like, like, sizeof(like));
		for (Frame &frame : g_frames)
			frame.depth = -1;
	}
	if (g_depth[slot] == nullptr)
	{
		g_depth[slot] = texture(format, desc.Width, desc.Height, flags);
		if (g_depth[slot] == nullptr)
			return;
	}
	ID3D12Resource *ours = g_depth[slot].Get();
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(tag.state);
	const bool readable = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(ours, REST, D3D12_RESOURCE_STATE_COPY_DEST), transition(tag.texture, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE)};
	D3D12_RESOURCE_BARRIER from[2] = {transition(ours, D3D12_RESOURCE_STATE_COPY_DEST, REST), transition(tag.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged)};
	list->ResourceBarrier(readable ? 1 : 2, to);
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = tag.texture;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = ours;
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	list->ResourceBarrier(readable ? 1 : 2, from);
	Frame &frame = frame_for(index);
	frame.depth = slot;
	frame.depth_size[0] = tag.size[0] != 0 ? tag.size[0] : static_cast<uint32_t>(desc.Width);
	frame.depth_size[1] = tag.size[1] != 0 ? tag.size[1] : desc.Height;
	g_depth_copies.fetch_add(1, std::memory_order_relaxed);
}

// --- Motion vectors (MVec): the tag, the copy, the plan -------------------------------
//
// The extra layer's motion-aware experiment (ExtraMotionAware, default off) uses Streamline's MVec tag (1). The
// tagged part is copied into a ring of the add-on's own textures, on the add-on's command list at the present
// (mv_present_copy: the path for games whose upscaler is not DLSS) or on the game's list at the next DLSS/DLSS-RR
// evaluation (copy_mv, the way the depth buffer is copied). The decode, camera subtraction and acceptance happen
// in shaderwarp_shader.inl; the pure helpers here decide whether the copied vectors may be used, and what
// constants the shader gets.
static const uint8_t MV_FLAG_CAMERA = 1, MV_FLAG_3D = 2, MV_FLAG_RESET = 4, MV_FLAG_DILATED = 8, MV_FLAG_JITTERED = 16,
	MV_FLAG_NOT_RENDERING = 32, MV_FLAG_ORTHO = 64;

enum MvReason : uint8_t
{
	MV_OK = 0, MV_OFF, MV_NGX, MV_NO_COPY, MV_NO_PRESENT, MV_BAD_FORMAT, MV_BAD_EXTENT, MV_NO_DECODE, MV_NO_PREV, MV_NO_CAMERA,
	MV_RESET, MV_ORTHO, MV_3D, MV_NOT_RENDERING, MV_TRANSLATED, MV_FOV, MV_ALPHA, MV_NO_GAME, MV_TILE_FAIL, MV_FAILED,
	MV_REASON_COUNT
};
static const char *const MV_REASON_NAME[MV_REASON_COUNT] = {
	"ok", "off", "NVIDIA runtime in use", "no tag or no copy", "no copy at the present", "format not RG16F/RG32F",
	"extent is not the picture size", "no decode case matched", "no previous frame", "no usable camera", "reset flag",
	"orthographic projection", "3D motion vectors", "not rendering game frames", "camera translated", "field of view changed",
	"alpha off (or over 0.6 game frames)", "not a game frame", "tile buffer could not be made", "warp failed"
};

struct MvTag
{
	ID3D12Resource *texture = nullptr;
	uint32_t state = 0, size[2] = {}, id = 0, extent[4] = {};
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	// The frame slSetConstants last named when the tag came, and when it came. The present copy only copies a
	// tag whose frame is the frame being presented.
	uint32_t frame = 0xFFFFFFFFu;
	uint64_t at_us = 0;
};
static MvTag g_mv_tag;
static bool g_mv_pending = false;
static std::atomic<bool> g_mv_pending_now{false};
// The frame slSetConstants last named (the game sets the camera, then tags the frame's vectors).
static std::atomic<uint32_t> g_sl1_constants_frame{0xFFFFFFFFu};
static ComPtr<ID3D12Resource> g_mv[3];
static uint64_t g_mv_like[3] = {};
static ComPtr<ID3D12Resource> g_mv_tiles;
static uint64_t g_mv_tiles_like[3] = {};
static ComPtr<ID3D12Resource> g_cap_output;
static uint64_t g_cap_like[3] = {};
static uint32_t g_cap_pair = 0;
static uint64_t g_cap_stamp = 0;
static std::atomic<uint64_t> g_mv_copies{0}, g_mv_copies_eval{0}, g_mv_copies_present{0}, g_mv_tagged{0}, g_mv_stale{0};
static std::atomic<uint64_t> g_mv_missing{0}, g_mv_old{0}, g_mv_ahead{0}, g_mv_wait_failed{0};
// The present copy's own cost on the presenting thread: calls, their total time, the longest single call.
static std::atomic<uint64_t> g_mv_present_calls{0}, g_mv_present_us_sum{0}, g_mv_present_us_most{0};
static std::atomic<uint64_t> g_mv_reasons[MV_REASON_COUNT];
static std::atomic<uint64_t> g_mv_cap_seen{0}, g_mv_cap_pairs{0}, g_mv_cap_active_sum{0}, g_mv_cap_tiles_total{0};
static std::atomic<uint64_t> g_mv_cap_invalid{0}, g_mv_cap_samples{0};

static bool mv_format_ok(DXGI_FORMAT format)
{
	return format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT;
}

// The decode case fixed by mvec_scale and the copied extent: 1 pixel-space (1/w, 1/h), 2 normalised (1, 1), 0 neither.
static uint32_t mv_decode_case(float sx, float sy, uint32_t width, uint32_t height)
{
	if (!std::isfinite(sx) || !std::isfinite(sy) || width == 0 || height == 0)
		return 0;
	const bool pixel = std::fabs(sx - 1.0f / static_cast<float>(width)) <= 1e-4f && std::fabs(sy - 1.0f / static_cast<float>(height)) <= 1e-4f;
	const bool normal = std::fabs(sx - 1.0f) <= 1e-4f && std::fabs(sy - 1.0f) <= 1e-4f;
	return pixel != normal ? (pixel ? 1u : 2u) : 0u;
}

// alpha = dt / T_game, clamped to [0, 0.5]; negative when the path is off (no game interval, or over 0.6 game frames).
static float mv_alpha(uint64_t dt_us, uint64_t game_us)
{
	if (game_us == 0)
		return -1.0f;
	const double ratio = static_cast<double>(dt_us) / static_cast<double>(game_us);
	if (ratio > 0.6)
		return -1.0f;
	return static_cast<float>(std::min(ratio, 0.5));
}

// R_prev^T * R_cur in the row-vector convention: out[j*4+i] = dot(cur_basis[j], prev_basis[i]).
static void mv_rotation(const Axes &cur, const Axes &prev, float out[16])
{
	const Vec3 a[3] = {cur.right, cur.up, cur.fwd}, b[3] = {prev.right, prev.up, prev.fwd};
	for (int j = 0; j < 3; j++)
		for (int i = 0; i < 3; i++)
			out[j * 4 + i] = static_cast<float>(dot(a[j], b[i]));
	for (int k = 0; k < 4; k++)
		out[3 * 4 + k] = out[k * 4 + 3] = 0.0f;
	out[15] = 1.0f;
}

// --- Readback proof of the copied vectors (ExtraMotionCapture, only with ExtraMotionAware) -----------
//
// With capture on, the present copy also copies each copied frame's ring slot into a readback buffer, on the same
// list right after the ring copy, and the CPU analyses it at a later present without waiting for it. It proves
// what the copy holds: raw magnitude percentiles, the invalid share, how well the camera's own field explains
// the vectors (this frame's field against the previous frame's), and how much changed since the previous
// captured frame. It is a check only: nothing here feeds the warp or RG-MC.

static const int MV_PROOF_COLS = 64, MV_PROOF_ROWS = 36, MV_PROOF_SAMPLES = MV_PROOF_COLS * MV_PROOF_ROWS;
enum MvProofState : uint8_t
{
	MV_PROOF_NONE = 0, MV_PROOF_FRESH, MV_PROOF_STILL, MV_PROOF_STALE, MV_PROOF_BAD, MV_PROOF_STATE_COUNT
};
static const char *const MV_PROOF_NAME[MV_PROOF_STATE_COUNT] = {"none", "fresh", "still", "stale", "bad"};

// A half-precision float (R16G16_FLOAT), as a float.
static float mv_half(uint16_t h)
{
	const uint32_t sign = (h >> 15) & 1u, exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu;
	uint32_t bits = 0;
	if (exponent == 0)
	{
		if (mantissa != 0)
		{
			int e = -1;
			uint32_t m = mantissa;
			do
			{
				m <<= 1;
				e++;
			} while ((m & 0x400u) == 0);
			bits = (sign << 31) | (static_cast<uint32_t>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
		}
		else
			bits = sign << 31;
	}
	else if (exponent == 31)
		bits = (sign << 31) | 0x7F800000u | (mantissa << 13);
	else
		bits = (sign << 31) | ((exponent + (127 - 15)) << 23) | (mantissa << 13);
	float out = 0;
	memcpy(&out, &bits, sizeof(out));
	return out;
}

// The camera's own flow at pixel centre (px, py): where the ray through that pixel of this frame's view lands
// in the previous frame's view, minus the pixel's place (pixels, current to previous like the vectors). False
// when it faces behind the previous camera. The same formula as camera_q in shaderwarp_shader.inl.
static bool mv_proof_flow(const float proj[2], const float rot[16], uint32_t width, uint32_t height, float px, float py, float out[2])
{
	out[0] = out[1] = 0;
	if (width == 0 || height == 0 || std::fabs(proj[0]) < 1e-9f || std::fabs(proj[1]) < 1e-9f)
		return false;
	const float ndcx = px / static_cast<float>(width) * 2.0f - 1.0f, ndcy = 1.0f - py / static_cast<float>(height) * 2.0f;
	const float rx = ndcx / proj[0], ry = ndcy / proj[1], rz = 1.0f;
	const float vx = rx * rot[0] + ry * rot[4] + rz * rot[8];
	const float vy = rx * rot[1] + ry * rot[5] + rz * rot[9];
	const float vz = rx * rot[2] + ry * rot[6] + rz * rot[10];
	if (vz <= 1e-6f)
		return false;
	const float n2x = vx * proj[0] / vz, n2y = vy * proj[1] / vz;
	const float qx = (n2x * 0.5f + 0.5f) * static_cast<float>(width), qy = (0.5f - n2y * 0.5f) * static_cast<float>(height);
	out[0] = qx - px;
	out[1] = qy - py;
	return std::isfinite(out[0]) && std::isfinite(out[1]);
}

struct MvProofIn
{
	const uint8_t *data = nullptr;  // the copied extent: row_pitch bytes a row, w x h texels
	uint32_t row_pitch = 0, width = 0, height = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	uint8_t decode = 0, flags = 0;  // decode: 1 pixel-space, 2 normalised; flags: the frame's MV_FLAG_* bits
	float invalid = 0, jitter[2] = {};
	float proj[2] = {}, rotation[16] = {};
	float prev_proj[2] = {}, prev_rotation[16] = {};
	bool have_field = false;  // the previous frame's camera field is known (for the comparison)
	const float *prev = nullptr;  // sampled raw values of the previous analysed capture (MV_PROOF_SAMPLES * 2), or null
};
struct MvProofOut
{
	uint64_t samples = 0, invalid = 0;
	float p50 = 0, p90 = 0, p99 = 0;  // raw decoded magnitude percentiles, pixels
	float near_zero = 0;              // share of valid samples with |d| < 0.25 px (the background share when the camera is not in the vectors)
	float cam_now = 0, cam_prev = 0;  // share of valid samples within 1 px of this / the previous frame's camera field
	float moved = 0;                  // mean |this frame's field - the previous frame's field| over the samples, pixels
	float changed = 0;                // share of valid samples whose decoded value differs from the previous capture by more than 0.01 px
	uint8_t state = MV_PROOF_NONE;
};

// Analyses one copied frame's readback (pure: no GPU calls). Fills samples_out with the sampled decoded vectors
// (cols x rows pairs, row-major; cols = min(width, 64), rows = min(height, 36)) for the next call's comparison.
static void mv_proof_analyze(const MvProofIn &in, MvProofOut &out, float *samples_out, uint32_t *cols_out, uint32_t *rows_out)
{
	out = MvProofOut{};
	const uint32_t cols = std::min<uint32_t>(in.width, MV_PROOF_COLS), rows = std::min<uint32_t>(in.height, MV_PROOF_ROWS);
	if (cols_out != nullptr)
		*cols_out = cols;
	if (rows_out != nullptr)
		*rows_out = rows;
	if (samples_out != nullptr)
		memset(samples_out, 0, sizeof(float) * MV_PROOF_SAMPLES * 2);
	const bool half = in.format == DXGI_FORMAT_R16G16_FLOAT, full = in.format == DXGI_FORMAT_R32G32_FLOAT;
	if (in.data == nullptr || in.width == 0 || in.height == 0 || cols == 0 || rows == 0 || !(half || full) || (in.decode != 1 && in.decode != 2))
	{
		if (cols_out != nullptr)
			*cols_out = 0;
		if (rows_out != nullptr)
			*rows_out = 0;
		out.state = MV_PROOF_BAD;
		return;
	}
	const bool jittered = (in.flags & MV_FLAG_JITTERED) != 0, camera = (in.flags & MV_FLAG_CAMERA) != 0;
	float magnitude[MV_PROOF_SAMPLES] = {};
	size_t valid_n = 0;  // (only the valid samples' magnitudes go into the percentiles)
	uint64_t changed = 0, changed_valid = 0;
	for (uint32_t ry = 0; ry < rows; ry++)
		for (uint32_t rx = 0; rx < cols; rx++)
		{
			const uint32_t x = (2 * rx + 1) * in.width / (2 * cols), y = (2 * ry + 1) * in.height / (2 * rows);
			const size_t at = static_cast<size_t>(y) * in.row_pitch + static_cast<size_t>(x) * (half ? 4 : 8);
			float rawx, rawy;
			if (half)
			{
				uint16_t hx, hy;
				memcpy(&hx, in.data + at, 2);
				memcpy(&hy, in.data + at + 2, 2);
				rawx = mv_half(hx);
				rawy = mv_half(hy);
			}
			else
			{
				memcpy(&rawx, in.data + at, 4);
				memcpy(&rawy, in.data + at + 4, 4);
			}
			out.samples++;
			const size_t sample = static_cast<size_t>(ry) * cols + rx;
			const bool bad = !std::isfinite(rawx) || !std::isfinite(rawy) || (in.invalid != 0.0f && (rawx == in.invalid || rawy == in.invalid));
			if (bad)
			{
				out.invalid++;
				continue;
			}
			float dx, dy;
			if (in.decode == 1)
				dx = rawx, dy = rawy;
			else
				dx = rawx * static_cast<float>(in.width) * 0.5f, dy = -rawy * static_cast<float>(in.height) * 0.5f;
			if (jittered)
			{
				dx -= in.jitter[0];
				dy -= in.jitter[1];
			}
			if (!std::isfinite(dx) || !std::isfinite(dy))
			{
				out.invalid++;
				continue;
			}
			const float len = std::sqrt(dx * dx + dy * dy);
			magnitude[valid_n++] = len;
			if (len < 0.25f)
				out.near_zero += 1.0f;
			if (in.prev != nullptr)
			{
				const float px = in.prev[sample * 2], py = in.prev[sample * 2 + 1];
				changed_valid++;
				if (std::fabs(px - dx) > 0.01f || std::fabs(py - dy) > 0.01f)
					changed++;
			}
			if (samples_out != nullptr)
			{
				samples_out[sample * 2] = dx;
				samples_out[sample * 2 + 1] = dy;
			}
			const float pf[2] = {static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
			if (in.have_field)
			{
				float q[2], p[2];
				if (mv_proof_flow(in.proj, in.rotation, in.width, in.height, pf[0], pf[1], q) &&
					mv_proof_flow(in.prev_proj, in.prev_rotation, in.width, in.height, pf[0], pf[1], p))
				{
					const float ex = dx - q[0], ey = dy - q[1];
					if (ex * ex + ey * ey <= 1.0f)
						out.cam_now += 1.0f;
					const float fx = dx - p[0], fy = dy - p[1];
					if (fx * fx + fy * fy <= 1.0f)
						out.cam_prev += 1.0f;
					const float mx = q[0] - p[0], my = q[1] - p[1];
					out.moved += std::sqrt(mx * mx + my * my);
				}
			}
		}
	const uint64_t valid = valid_n;
	if (valid == 0)
	{
		out.state = MV_PROOF_BAD;
		return;
	}
	const float fvalid = static_cast<float>(valid);
	out.near_zero /= fvalid;
	out.cam_now /= fvalid;
	out.cam_prev /= fvalid;
	out.moved /= fvalid;
	out.changed = changed_valid != 0 ? static_cast<float>(changed) / static_cast<float>(changed_valid) : 0.0f;
	// The percentiles over the valid samples' magnitudes only.
	std::sort(magnitude, magnitude + valid_n);
	const uint64_t n = valid;
	out.p50 = magnitude[(n - 1) * 50 / 100];
	out.p90 = magnitude[(n - 1) * 90 / 100];
	out.p99 = magnitude[(n - 1) * 99 / 100];
	// Classification: mostly invalid is bad; the same raw values as the last capture while the camera field moved
	// (or matching the previous frame's field better than this frame's) is stale; unchanged with a still field is
	// still; anything else is fresh.
	const bool have_changed = in.prev != nullptr && changed_valid != 0;
	const bool camera_field = in.have_field && camera;
	if (static_cast<float>(valid) < 0.75f * static_cast<float>(out.samples))
		out.state = MV_PROOF_BAD;
	else if (camera_field && have_changed && out.moved > 0.25f && out.changed < 0.01f)
		out.state = MV_PROOF_STALE;
	else if (camera_field && out.cam_prev > out.cam_now + 0.20f && out.cam_now < 0.50f)
		out.state = MV_PROOF_STALE;
	else if (have_changed && out.changed < 0.01f)
		out.state = MV_PROOF_STILL;
	else
		out.state = MV_PROOF_FRESH;
}

struct MvPlan
{
	uint8_t reason = MV_OK, decode = 0, flags = 0;
	float invalid = 0, jitter[2] = {}, rotation[16] = {}, proj[2] = {};
};

// Whether a frame's copied vectors may be used, and the constants they are used with. Pure: no GPU calls, so the
// offline tests exercise the same gate as the game.
static MvPlan mv_plan(const Frame &frame, const Frame &before, uint32_t index, bool has_copy, uint32_t width, uint32_t height)
{
	MvPlan plan;
	if (!has_copy || frame.mv < 0 || frame.index != index)
	{
		plan.reason = frame.index == index && frame.mv_fail != 0 ? frame.mv_fail : static_cast<uint8_t>(MV_NO_COPY);
		return plan;
	}
	if (!mv_format_ok(frame.mv_format))
	{
		plan.reason = MV_BAD_FORMAT;
		return plan;
	}
	if (frame.mv_size[0] != width || frame.mv_size[1] != height || width == 0 || height == 0)
	{
		plan.reason = MV_BAD_EXTENT;
		return plan;
	}
	plan.decode = static_cast<uint8_t>(mv_decode_case(frame.mv_scale[0], frame.mv_scale[1], width, height));
	if (plan.decode == 0)
	{
		plan.reason = MV_NO_DECODE;
		return plan;
	}
	if (before.index != index - 1)
	{
		plan.reason = MV_NO_PREV;
		return plan;
	}
	const float p00 = frame.view_to_clip[0], p11 = frame.view_to_clip[5];
	if (!frame.has_camera || !before.has_camera || !frame.has_pos || !before.has_pos || !std::isfinite(p00) || !std::isfinite(p11) ||
		std::fabs(p00) < 1e-9f || std::fabs(p11) < 1e-9f)
	{
		plan.reason = MV_NO_CAMERA;
		return plan;
	}
	if ((frame.mv_flags & MV_FLAG_RESET) != 0)
	{
		plan.reason = MV_RESET;
		return plan;
	}
	if ((frame.mv_flags & MV_FLAG_ORTHO) != 0)
	{
		plan.reason = MV_ORTHO;
		return plan;
	}
	if ((frame.mv_flags & MV_FLAG_3D) != 0)
	{
		plan.reason = MV_3D;
		return plan;
	}
	if ((frame.mv_flags & MV_FLAG_NOT_RENDERING) != 0)
	{
		plan.reason = MV_NOT_RENDERING;
		return plan;
	}
	double moved = 0;
	for (int i = 0; i < 3; i++)
	{
		const double d = frame.pos[i] - before.pos[i];
		moved += d * d;
	}
	if (std::sqrt(moved) > 1e-4)
	{
		plan.reason = MV_TRANSLATED;
		return plan;
	}
	if (!std::isfinite(frame.fov) || !std::isfinite(before.fov) || std::fabs(static_cast<double>(frame.fov) - before.fov) > 1e-4 * 57.29577951308232)
	{
		plan.reason = MV_FOV;
		return plan;
	}
	plan.reason = MV_OK;
	plan.flags = static_cast<uint8_t>(((frame.mv_flags & MV_FLAG_JITTERED) != 0 ? 1 : 0) | ((frame.mv_flags & MV_FLAG_CAMERA) != 0 ? 2 : 0));
	plan.invalid = frame.mv_invalid;
	for (int i = 0; i < 2; i++)
		plan.jitter[i] = frame.mv_jitter[i] - before.mv_jitter[i];
	mv_rotation(frame.axes, before.axes, plan.rotation);
	plan.proj[0] = p00;
	plan.proj[1] = p11;
	return plan;
}

// The present copy's own objects (made lazily on g_device the first time a tag is copied at a present): a ring of
// three allocators, one command list and a fence. The list runs on the game's present queue, after the game's
// commands for the frame being presented and before the next frame's commands; a slot is only reset again once
// the fence shows its last copy finished, and a present whose slot is still busy copies nothing and never waits.
// (See mv_present_copy.)
static ComPtr<ID3D12GraphicsCommandList> g_mv_list;
static ID3D12CommandList *g_mv_inside = nullptr;
static thread_local bool t_making_mv = false;
static ComPtr<ID3D12CommandAllocator> g_mv_allocator[3];
static uint64_t g_mv_sent_of[3] = {}, g_mv_sent = 0, g_mv_presents = 0;
static ComPtr<ID3D12Fence> g_mv_fence;
static bool g_mv_list_open = false, g_mv_objects_failed = false;

// The proof's readback buffers (one for each allocator slot), the entry waiting for each, and the previous
// analysed capture's sampled vectors for the changed comparison. (Under g_lock, except the atomics.)
struct MvProof
{
	bool pending = false, have_field = false;
	uint64_t seq = 0, ready = 0, tag_ptr = 0, tag_at_us = 0;
	uint32_t present_frame = 0xFFFFFFFFu, ring_slot = 0, tag_frame = 0xFFFFFFFFu, tag_id = 0, tag_state = 0;
	uint32_t tag_size[2] = {}, tag_extent[4] = {}, width = 0, height = 0, row_pitch = 0, sample_cols = 0, sample_rows = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	uint8_t decode = 0, flags = 0;
	float invalid = 0, jitter[2] = {}, proj[2] = {}, rotation[16] = {}, prev_proj[2] = {}, prev_rotation[16] = {};
	uint32_t prev_frame = 0xFFFFFFFFu;
	bool cam_valid = false;  // all three cameras (this, previous, the one before) were there for the field comparison
};
static ComPtr<ID3D12Resource> g_mv_read[3];
static uint64_t g_mv_read_like[3][3] = {};  // per slot: {width, height, format}
static MvProof g_mv_proofs[3];
static uint64_t g_mv_proof_seq = 0;
static std::atomic<uint64_t> g_mv_proof_total{0};
static bool g_mv_proof_prev_valid = false;
static float g_mv_proof_prev[MV_PROOF_SAMPLES * 2] = {};
static std::atomic<uint64_t> g_mv_proof_skipped{0}, g_mv_proof_states[MV_PROOF_STATE_COUNT];

// Let go of the copied vectors, the tile buffer, the present copy's own objects and the proof readbacks. (Under
// g_lock; a frame's tag goes with them.)
static void mv_forget_objects()
{
	EnterCriticalSection(&g_lock);
	for (ComPtr<ID3D12Resource> &one : g_mv)
		one.Reset();
	memset(g_mv_like, 0, sizeof(g_mv_like));
	g_mv_tiles.Reset();
	memset(g_mv_tiles_like, 0, sizeof(g_mv_tiles_like));
	if (g_mv_list != nullptr && g_mv_list_open)
		g_mv_list->Close();
	g_mv_list_open = false;
	g_mv_list.Reset();
	g_mv_inside = nullptr;
	for (ComPtr<ID3D12CommandAllocator> &allocator : g_mv_allocator)
		allocator.Reset();
	memset(g_mv_sent_of, 0, sizeof(g_mv_sent_of));
	g_mv_sent = g_mv_presents = 0;
	g_mv_proof_seen = 0;
	g_mv_fence.Reset();
	g_mv_objects_failed = false;
	memset(g_mv_read_like, 0, sizeof(g_mv_read_like));
	for (int i = 0; i < 3; i++)
	{
		g_mv_read[i].Reset();
		g_mv_proofs[i] = MvProof{};
	}
	g_mv_proof_prev_valid = false;
	memset(g_mv_proof_prev, 0, sizeof(g_mv_proof_prev));
	g_mv_tag = MvTag{};
	g_mv_pending = false;
	g_mv_pending_now.store(false, std::memory_order_relaxed);
	for (Frame &frame : g_frames)
	{
		frame.mv = -1;
		frame.mv_fail = 0;
	}
	LeaveCriticalSection(&g_lock);
}

// Copies the tagged MVec (or the tagged part of it) into the ring texture for frame `index`, on `list`.
// Under g_lock. Returns the ring slot used, or -1 with frame.mv_fail set.
static int mv_copy_into_ring(uint32_t index, ID3D12GraphicsCommandList *list, const MvTag &tag)
{
	Frame &frame = frame_for(index);
	frame.mv = -1;
	frame.mv_fail = 0;
	frame.mv_size[0] = frame.mv_size[1] = 0;
	frame.mv_format = DXGI_FORMAT_UNKNOWN;
	if (tag.texture == nullptr || g_device == nullptr || list == nullptr)
	{
		frame.mv_fail = MV_NO_COPY;
		return -1;
	}
	const D3D12_RESOURCE_DESC desc = tag.texture->GetDesc();
	const DXGI_FORMAT format = tag.format != DXGI_FORMAT_UNKNOWN ? tag.format : desc.Format;
	if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 || !mv_format_ok(format))
	{
		frame.mv_fail = MV_BAD_FORMAT;
		return -1;
	}
	// (No extent in the tag: the whole resource. A tagged part must lie inside it.)
	const bool no_extent = tag.extent[2] == 0 || tag.extent[3] == 0;
	uint32_t x = tag.extent[1], y = tag.extent[0], w = tag.extent[2], h = tag.extent[3];
	if (no_extent)
	{
		x = y = 0;
		w = static_cast<uint32_t>(std::min<uint64_t>(desc.Width, 0xFFFFFFFFull));
		h = desc.Height;
	}
	if (w == 0 || h == 0 || static_cast<uint64_t>(x) + w > desc.Width || static_cast<uint64_t>(y) + h > desc.Height)
	{
		frame.mv_fail = MV_BAD_EXTENT;
		return -1;
	}
	const int slot = static_cast<int>(index % 3);
	// (One size and format for all three ring slots: a change retires every copy and drops the frames that used them.)
	const uint64_t like[3] = {w, h, static_cast<uint64_t>(format)};
	if (memcmp(like, g_mv_like, sizeof(like)) != 0)
	{
		for (int i = 0; i < 3; i++)
		{
			if (g_mv[i] != nullptr)
				g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(g_mv[i]));
		}
		memcpy(g_mv_like, like, sizeof(like));
		for (Frame &one : g_frames)
			if (one.mv >= 0)
				one.mv = -1;
	}
	if (g_mv[slot] == nullptr)
	{
		g_mv[slot] = texture(format, w, h, D3D12_RESOURCE_FLAG_NONE);
		if (g_mv[slot] == nullptr)
		{
			frame.mv_fail = MV_FAILED;
			return -1;
		}
	}
	ID3D12Resource *const ours = g_mv[slot].Get();
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(tag.state);
	const bool readable = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to = transition(ours, REST, D3D12_RESOURCE_STATE_COPY_DEST);
	list->ResourceBarrier(1, &to);
	if (!readable)
	{
		to = transition(tag.texture, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE);
		list->ResourceBarrier(1, &to);
	}
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = tag.texture;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = ours;
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	if (x == 0 && y == 0 && static_cast<uint64_t>(w) == desc.Width && h == desc.Height)
		list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	else
	{
		D3D12_BOX box = {};
		box.left = x;
		box.top = y;
		box.front = 0;
		box.right = x + w;
		box.bottom = y + h;
		box.back = 1;
		list->CopyTextureRegion(&target, 0, 0, 0, &source, &box);
	}
	if (!readable)
	{
		to = transition(tag.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged);
		list->ResourceBarrier(1, &to);
	}
	to = transition(ours, D3D12_RESOURCE_STATE_COPY_DEST, REST);
	list->ResourceBarrier(1, &to);
	frame.mv = slot;
	frame.mv_size[0] = w;
	frame.mv_size[1] = h;
	frame.mv_format = format;
	frame.mv_fail = MV_OK;
	g_mv_copies.fetch_add(1, std::memory_order_relaxed);
	return slot;
}

// On the game's own list, at the frame's DLSS/DLSS-RR evaluation: the pending MVec tag is copied into our
// texture for that frame. (Under g_lock. Kept beside the present copy so a game that does evaluate DLSS still
// gets its copy before the evaluation's own work; the ring is shared.)
static void copy_mv(uint32_t index, ID3D12GraphicsCommandList *list)
{
	if (!g_mv_aware.load(std::memory_order_relaxed) || !g_mv_pending)
		return;
	const MvTag tag = g_mv_tag;
	g_mv_pending = false;
	g_mv_pending_now.store(false, std::memory_order_relaxed);
	if (mv_copy_into_ring(index, list, tag) >= 0)
		g_mv_copies_eval.fetch_add(1, std::memory_order_relaxed);
}

// The present copy's own list, allocators and fence, made on g_device the first time they are needed.
static bool mv_objects()
{
	if (g_mv_list != nullptr)
		return true;
	if (g_mv_objects_failed || g_device == nullptr)
		return false;
	if (g_mv_fence == nullptr && FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_mv_fence))))
	{
		g_mv_objects_failed = true;
		return false;
	}
	for (ComPtr<ID3D12CommandAllocator> &allocator : g_mv_allocator)
		if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
		{
			g_mv_objects_failed = true;
			return false;
		}
	t_making_mv = true;
	const HRESULT made = g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_mv_allocator[0].Get(), nullptr, IID_PPV_ARGS(&g_mv_list));
	t_making_mv = false;
	if (FAILED(made) || FAILED(g_mv_list->Close()))
	{
		g_mv_list.Reset();
		g_mv_list_open = false;
		g_mv_objects_failed = true;
		return false;
	}
	g_mv_list_open = false;
	if (g_mv_inside == nullptr)
		g_mv_inside = g_mv_list.Get();
	say("Frame Warp motion: the present copy's command list was made on the add-on's device (the list %s wrapped)",
		g_mv_inside == static_cast<ID3D12CommandList *>(g_mv_list.Get()) ? "is not" : "is");
	return true;
}

// A readback buffer for a copied extent, its rows aligned to 256 bytes. Null on failure.
static ComPtr<ID3D12Resource> mv_readback(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t *pitch_out)
{
	const uint32_t row = (width * (format == DXGI_FORMAT_R32G32_FLOAT ? 8u : 4u) + 255u) & ~255u;
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = static_cast<uint64_t>(row) * height;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> made;
	if (g_device == nullptr || pitch_out == nullptr ||
		FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&made))))
		return nullptr;
	*pitch_out = row;
	return made;
}

// One line of the proof's running totals (with capture on). Under g_lock.
static void mv_proof_summary(const char *when)
{
	const uint64_t total = g_mv_proof_total.load(std::memory_order_relaxed), skipped = g_mv_proof_skipped.load(std::memory_order_relaxed);
	say("Frame Warp motion proof summary (%s): %llu analysed: fresh %llu, still %llu, stale %llu, bad %llu; readbacks skipped %llu; at the present: copied %llu, no tag %llu, tag of an earlier frame %llu, tag of a later frame %llu; replaced before a copy %llu",
		when, static_cast<unsigned long long>(total),
		static_cast<unsigned long long>(g_mv_proof_states[MV_PROOF_FRESH].load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_proof_states[MV_PROOF_STILL].load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_proof_states[MV_PROOF_STALE].load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_proof_states[MV_PROOF_BAD].load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(skipped),
		static_cast<unsigned long long>(g_mv_copies_present.load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_missing.load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_old.load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_ahead.load(std::memory_order_relaxed)),
		static_cast<unsigned long long>(g_mv_stale.load(std::memory_order_relaxed)));
}

// Analyses every proof whose readback the card has finished, oldest first; never waits. Under g_lock.
static int mv_proof_drain()
{
	if (g_mv_fence == nullptr)
		return 0;
	const uint64_t completed = g_mv_fence->GetCompletedValue();
	int analysed = 0;
	for (;;)
	{
		int pick = -1;
		for (int i = 0; i < 3; i++)
			if (g_mv_proofs[i].pending && g_mv_proofs[i].ready <= completed && (pick < 0 || g_mv_proofs[i].seq < g_mv_proofs[pick].seq))
				pick = i;
		if (pick < 0)
			break;
		MvProof &proof = g_mv_proofs[pick];
		proof.pending = false;
		analysed++;
		ID3D12Resource *const read = g_mv_read[pick].Get();
		void *map = nullptr;
		if (read == nullptr || FAILED(read->Map(0, nullptr, &map)) || map == nullptr)
		{
			g_mv_proof_skipped.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		MvProofIn in;
		in.data = static_cast<const uint8_t *>(map);
		in.row_pitch = proof.row_pitch;
		in.width = proof.width;
		in.height = proof.height;
		in.format = proof.format;
		in.decode = proof.decode;
		in.flags = proof.flags;
		in.invalid = proof.invalid;
		memcpy(in.jitter, proof.jitter, sizeof(in.jitter));
		memcpy(in.proj, proof.proj, sizeof(in.proj));
		memcpy(in.rotation, proof.rotation, sizeof(in.rotation));
		memcpy(in.prev_proj, proof.prev_proj, sizeof(in.prev_proj));
		memcpy(in.prev_rotation, proof.prev_rotation, sizeof(in.prev_rotation));
		in.have_field = proof.have_field;
		in.prev = g_mv_proof_prev_valid ? g_mv_proof_prev : nullptr;
		float fresh[MV_PROOF_SAMPLES * 2];
		MvProofOut out;
		mv_proof_analyze(in, out, fresh, &proof.sample_cols, &proof.sample_rows);
		read->Unmap(0, nullptr);
		memcpy(g_mv_proof_prev, fresh, sizeof(fresh));
		g_mv_proof_prev_valid = out.state != MV_PROOF_BAD;
		g_mv_proof_states[out.state < MV_PROOF_STATE_COUNT ? out.state : MV_PROOF_BAD].fetch_add(1, std::memory_order_relaxed);
		const uint64_t n = ++g_mv_proof_total;
		char field[220] = "";
		if (proof.have_field && (proof.flags & MV_FLAG_CAMERA) != 0)
			snprintf(field, sizeof(field), "camera field within 1 px: this frame %.1f%% (previous frame %.1f%%; the field moved %.2f px between frames)",
				100.0 * out.cam_now, 100.0 * out.cam_prev, out.moved);
		else
			snprintf(field, sizeof(field), "camera field not compared (camera not in the vectors or no previous camera); near-zero vectors %.1f%%", 100.0 * out.near_zero);
		say("Frame Warp motion proof %llu: present frame %u, tag frame %u (id %u, state 0x%X, native %p) tagged %ux%u format %u, part (%u, %u) %ux%u -> ring slot %u from %ux%u; "
			"raw magnitude p50 %.2f p90 %.2f p99 %.2f px; invalid %.2f%% of %llu samples; %s; changed %.1f%% since the last capture -> %s",
			static_cast<unsigned long long>(n), proof.present_frame, proof.tag_frame, proof.tag_id, proof.tag_state,
			reinterpret_cast<void *>(static_cast<uintptr_t>(proof.tag_ptr)), proof.tag_size[0], proof.tag_size[1], static_cast<uint32_t>(proof.format),
			proof.tag_extent[1], proof.tag_extent[0], proof.tag_extent[2], proof.tag_extent[3], proof.ring_slot, proof.width, proof.height,
			static_cast<double>(out.p50), static_cast<double>(out.p90), static_cast<double>(out.p99),
			out.samples != 0 ? 100.0 * static_cast<double>(out.invalid) / static_cast<double>(out.samples) : 0.0,
			static_cast<unsigned long long>(out.samples), field, 100.0 * static_cast<double>(out.changed),
			MV_PROOF_NAME[out.state < MV_PROOF_STATE_COUNT ? out.state : 0]);
		if (n % 120 == 0)
			mv_proof_summary("every 120 analysed");
	}
	return analysed;
}

// True when this copied frame's vectors should be read back for the proof: with ExtraMotionCapture 1 the first 16
// copied frames and then every 8th; with 2 or more every one. Under g_lock.
static bool mv_proof_due()
{
	if (!g_mv_capture.load(std::memory_order_relaxed))
		return false;
	const bool due = g_mv_proof_all.load(std::memory_order_relaxed) || g_mv_proof_seen < 16 || (g_mv_proof_seen & 7) == 0;
	g_mv_proof_seen++;
	return due;
}

// At the present: the pending MVec tag whose frame is the frame being presented is copied into the ring on the
// add-on's own list, submitted on the game's present queue after the game's commands for that frame and before
// the next frame's. Runs on every present while ExtraMotionAware is on; with ExtraMotionCapture on, the same list
// also copies the ring slot into a readback buffer for mv_proof_drain (sampled, see mv_proof_due). Under no lock
// on entry: the lock is taken only to read the tag and update the frame record. Nothing here waits for the card.
static void mv_present_copy_inner(uint32_t index, ID3D12CommandQueue *queue)
{
	if (!g_mv_aware.load(std::memory_order_relaxed) || queue == nullptr || g_device == nullptr || index == 0xFFFFFFFFu)
		return;
	EnterCriticalSection(&g_lock);
	mv_proof_drain();
	Frame &frame = frame_for(index);
	if (frame.mv >= 0 || frame.mv_fail != 0)
	{
		// (This frame was already copied or refused: a repeated present of the same frame copies nothing.)
		LeaveCriticalSection(&g_lock);
		return;
	}
	if (!g_mv_pending || g_mv_tag.texture == nullptr)
	{
		frame.mv_fail = MV_NO_PRESENT;
		LeaveCriticalSection(&g_lock);
		g_mv_missing.fetch_add(1, std::memory_order_relaxed);
		static bool said_missing = false;
		if (!said_missing)
		{
			said_missing = true;
			say("Frame Warp motion: a presented frame has no MVec tag waiting: no copy for it (counted; missing captures)");
		}
		return;
	}
	const MvTag tag = g_mv_tag;
	if (tag.frame != index)
	{
		if (tag.frame > index)
		{
			// (A tag for a later frame: kept for that frame's own present.)
			LeaveCriticalSection(&g_lock);
			g_mv_ahead.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		// (The waiting tag is older than the frame being presented: nothing is copied and the old tag is dropped.)
		g_mv_pending = false;
		g_mv_pending_now.store(false, std::memory_order_relaxed);
		frame.mv_fail = MV_NO_PRESENT;
		LeaveCriticalSection(&g_lock);
		g_mv_old.fetch_add(1, std::memory_order_relaxed);
		static bool said_old = false;
		if (!said_old)
		{
			said_old = true;
			say("Frame Warp motion: present frame %u, but the waiting MVec tag is for frame %u (an earlier frame): no copy, tag dropped (counted; stale captures)", index, tag.frame);
		}
		return;
	}
	if (!mv_objects())
	{
		frame.mv_fail = MV_FAILED;
		LeaveCriticalSection(&g_lock);
		return;
	}
	const int slot = static_cast<int>(g_mv_presents % 3);
	const uint64_t need = g_mv_sent_of[slot];
	if (need != 0 && (g_mv_fence == nullptr || g_mv_fence->GetCompletedValue() < need))
	{
		// (The card is not done with this slot's last copy: nothing is reset and nothing is waited for. The
		// tag belongs to this frame only, so it is dropped; this frame gets no copy; the next present tries
		// the next slot.)
		g_mv_pending = false;
		g_mv_pending_now.store(false, std::memory_order_relaxed);
		frame.mv_fail = MV_FAILED;
		LeaveCriticalSection(&g_lock);
		g_mv_wait_failed.fetch_add(1, std::memory_order_relaxed);
		static bool said_busy = false;
		if (!said_busy)
		{
			said_busy = true;
			say("Frame Warp motion: the card had not finished the present copy on slot %d (sent %llu, completed %llu); that frame gets no copy and its tag is dropped (counted; not waited for)",
				slot, static_cast<unsigned long long>(need),
				static_cast<unsigned long long>(g_mv_fence != nullptr ? g_mv_fence->GetCompletedValue() : 0));
		}
		return;
	}
	// (The card may have finished the slot's last copy after the drain at the top of this call: analyse that
	// slot's proof now, before its readback buffer is reused. After this the slot has no proof waiting.)
	mv_proof_drain();
	if (FAILED(g_mv_allocator[slot]->Reset()) || FAILED(g_mv_list->Reset(g_mv_allocator[slot].Get(), nullptr)))
	{
		frame.mv_fail = MV_FAILED;
		LeaveCriticalSection(&g_lock);
		return;
	}
	g_mv_list_open = true;
	ID3D12GraphicsCommandList *const list = g_mv_list.Get();
	// (The tag is taken: it is copied on this list, so it is no longer waiting for a copy.)
	g_mv_pending = false;
	g_mv_pending_now.store(false, std::memory_order_relaxed);
	const int ring = mv_copy_into_ring(index, list, tag);
	bool proof_made = false;
	MvProof proof;
	if (ring >= 0)
	{
		g_mv_copies_present.fetch_add(1, std::memory_order_relaxed);
		if (mv_proof_due())
		{
			const uint32_t w = frame.mv_size[0], h = frame.mv_size[1];
			const DXGI_FORMAT format = frame.mv_format;
			const uint64_t like[3] = {w, h, static_cast<uint64_t>(format)};
			uint32_t pitch = 0;
			if (g_mv_read[slot] == nullptr || memcmp(like, g_mv_read_like[slot], sizeof(like)) != 0)
			{
				// (Made for this slot's size and format; the slot's last copy is finished, so the old one can go.)
				g_mv_read[slot].Reset();
				memset(g_mv_read_like[slot], 0, sizeof(like));
				g_mv_read[slot] = mv_readback(format, w, h, &pitch);
				if (g_mv_read[slot] != nullptr)
					memcpy(g_mv_read_like[slot], like, sizeof(like));
			}
			else
				pitch = static_cast<uint32_t>(g_mv_read_like[slot][0] * (format == DXGI_FORMAT_R32G32_FLOAT ? 8u : 4u) + 255u) & ~255u;
			if (g_mv_read[slot] != nullptr && pitch != 0)
			{
				ID3D12Resource *const ring_tex = g_mv[ring].Get();
				D3D12_RESOURCE_BARRIER barrier = transition(ring_tex, REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
				list->ResourceBarrier(1, &barrier);
				D3D12_TEXTURE_COPY_LOCATION target = {}, source = {};
				target.pResource = g_mv_read[slot].Get();
				target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
				target.PlacedFootprint.Offset = 0;
				target.PlacedFootprint.Footprint.Format = format;
				target.PlacedFootprint.Footprint.Width = w;
				target.PlacedFootprint.Footprint.Height = h;
				target.PlacedFootprint.Footprint.Depth = 1;
				target.PlacedFootprint.Footprint.RowPitch = pitch;
				source.pResource = ring_tex;
				source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				source.SubresourceIndex = 0;
				list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
				barrier = transition(ring_tex, D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
				list->ResourceBarrier(1, &barrier);
				proof_made = true;
				proof.pending = true;
				proof.ring_slot = static_cast<uint32_t>(ring);
				proof.present_frame = index;
				proof.tag_frame = tag.frame;
				proof.tag_id = tag.id;
				proof.tag_state = tag.state;
				proof.tag_size[0] = tag.size[0];
				proof.tag_size[1] = tag.size[1];
				memcpy(proof.tag_extent, tag.extent, sizeof(proof.tag_extent));
				proof.tag_ptr = reinterpret_cast<uintptr_t>(tag.texture);
				proof.width = w;
				proof.height = h;
				proof.row_pitch = pitch;
				proof.format = format;
				proof.decode = static_cast<uint8_t>(mv_decode_case(frame.mv_scale[0], frame.mv_scale[1], w, h));
				proof.flags = frame.mv_flags;
				proof.invalid = frame.mv_invalid;
				const Frame &before = g_frames[(index - 1) & 63];
				const Frame &two = g_frames[(index - 2) & 63];
				const bool has_before = before.index == index - 1;
				if (has_before && (frame.mv_flags & MV_FLAG_JITTERED) != 0)
					for (int i = 0; i < 2; i++)
						proof.jitter[i] = frame.mv_jitter[i] - before.mv_jitter[i];
				proof.proj[0] = frame.view_to_clip[0];
				proof.proj[1] = frame.view_to_clip[5];
				proof.cam_valid = frame.has_camera && has_before && before.has_camera && two.index == index - 2 && two.has_camera;
				if (proof.cam_valid)
				{
					mv_rotation(frame.axes, before.axes, proof.rotation);
					mv_rotation(before.axes, two.axes, proof.prev_rotation);
					proof.prev_proj[0] = before.view_to_clip[0];
					proof.prev_proj[1] = before.view_to_clip[5];
				}
				proof.have_field = proof.cam_valid && before.index == index - 1;
				proof.prev_frame = has_before ? before.index : 0xFFFFFFFFu;
			}
		}
	}
	bool closed = false;
	if (SUCCEEDED(list->Close()))
	{
		g_mv_list_open = false;
		closed = true;
	}
	if (closed)
	{
		ID3D12CommandList *const lists[] = {g_mv_inside};
		queue->ExecuteCommandLists(1, lists);
		g_mv_sent++;
		g_mv_sent_of[slot] = g_mv_sent;
		queue->Signal(g_mv_fence.Get(), g_mv_sent);
		g_mv_presents++;
		if (proof_made && proof.pending)
		{
			proof.seq = ++g_mv_proof_seq;
			proof.ready = g_mv_sent;
			// (The slot's old proof was drained above: nothing waiting is replaced here.)
			g_mv_proofs[slot] = proof;
		}
		LeaveCriticalSection(&g_lock);
		return;
	}
	// (The list did not close: nothing of it was handed to the queue, so the frame gets no copy. The list is let go
	// and made again at the next tagged present.)
	LeaveCriticalSection(&g_lock);
	mv_forget_objects();
	EnterCriticalSection(&g_lock);
	frame_for(index).mv_fail = MV_FAILED;
	static bool said_close = false;
	if (!said_close)
	{
		said_close = true;
		say("Frame Warp motion: the present copy's command list did not close; that frame gets no copy and the list is made again");
	}
	LeaveCriticalSection(&g_lock);
}

// The present copy, timed: how many presents called it and how long they took on the presenting thread (reported
// with the motion vector counts). Nothing in it waits for the card.
static void mv_present_copy(uint32_t index, ID3D12CommandQueue *queue)
{
	if (!g_mv_aware.load(std::memory_order_relaxed) || queue == nullptr || g_device == nullptr || index == 0xFFFFFFFFu)
		return;
	const uint64_t from = now_us();
	mv_present_copy_inner(index, queue);
	const uint64_t took = now_us() - from;
	g_mv_present_calls.fetch_add(1, std::memory_order_relaxed);
	g_mv_present_us_sum.fetch_add(took, std::memory_order_relaxed);
	uint64_t most = g_mv_present_us_most.load(std::memory_order_relaxed);
	while (took > most && !g_mv_present_us_most.compare_exchange_weak(most, took, std::memory_order_relaxed))
		;
}

static void hudlook_tagged(void *list, ID3D12Resource *picture);

// --- The picture without the HUD, and the HUD ---------------------------------
//
// A game that can do DLSS frame generation hands Streamline, while that is
// switched on, the frame without its HUD and the HUD's own colour and alpha.
// Those are what NVIDIA's Frame Warp takes to leave the HUD where it is. Each
// is copied when the game tags it (on the game's list, if it gives one, or
// at the present if the game says it stays valid until then).

struct Layer
{
	ComPtr<ID3D12Resource> copy;
	// The two copies before this one: the frame on screen may still be warped from its own (see "Frames of the add-on's own").
	ComPtr<ID3D12Resource> spare[2];
	uint64_t like[3] = {};
	// Tagged since the last present, and copied on the game's list already.
	bool fresh = false, copied = false;
	// Not copied yet: the game's own texture, and the state it is in.
	ID3D12Resource *held = nullptr;
	uint32_t held_state = 0;
	// How many times it was tagged and copied.
	uint64_t tagged = 0;
};
static Layer g_hudless, g_ui;
// The picture without the HUD of each of the game's last frames, by the frame's number: as it stood when the game
// said it was about to present that frame. (Under frame generation the pictures of a frame are presented by
// NVIDIA's thread, while the game may have tagged the next frame's already.) (Under the lock.)
struct Scene
{
	uint32_t index = 0xFFFFFFFFu;
	ComPtr<ID3D12Resource> picture, layer;
	// The game was given this frame without its HUD to show (see "The HUD, laid on last").
	bool bare = false;
};
static Scene g_scenes[4];

// --- The HUD, laid on last (Cyberpunk 2077, under frame generation) -------------
// Frame generation and the warp both work on the frame without its HUD, and the HUD is laid on each picture after
// them: so neither touches it. The game writes the frame with the HUD and the frame without in one step (see "The
// HUD's cover, from the game's own step") and shows the first. Here the second is copied over the first, on the
// game's own list, right after the first was copied for the add-on: what the game shows, and what frame generation
// makes its pictures from, has no HUD in it. At each present, after the warp, the HUD is laid on from the copy:
//     shown = frame with HUD + (1 - the HUD's cover) x (this picture - frame without HUD)
// which is the game's own frame with its HUD exactly where the picture is that frame, and the HUD as the game drew
// it over whatever the picture is where it is not. (The add-on's own step, not NVIDIA's: its runtime is given a
// picture with no HUD in it and no HUD to leave.) Not wanted: framewarp-hudlast.off next to the add-on.
// (Under the lock: the count of the HUD's copies at the last frame shown bare.)
static uint64_t g_ui_bare_tag = 0;
// Wanted, and the present's side is ready for it: set at each present.
static std::atomic<bool> g_bare_wanted{false};
// (Looks: without frame generation too, framewarp-hudlast-test.on; the HUD not laid on, framewarp-hudlast-nolay.on.)
static std::atomic<bool> g_bare_test{false}, g_bare_nolay{false}, g_bare_off{false};
static std::atomic<uint64_t> g_bare_frames{0}, g_bare_laid{0}, g_bare_missed{0};
static std::atomic<uint64_t> g_layer_copies{0};

// A format a copy can be made in and NVIDIA's runtime can read.
static DXGI_FORMAT readable(DXGI_FORMAT format)
{
	switch (format)
	{
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:
		return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS:
		return DXGI_FORMAT_R10G10B10A2_UNORM;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS:
		return DXGI_FORMAT_R16G16B16A16_FLOAT;
	default:
		return format;
	}
}

// The game's texture into the layer's copy, on `list`. (Under the lock.)
static bool copy_layer(Layer &layer, ID3D12Resource *from, uint32_t state, ID3D12GraphicsCommandList *list)
{
	if (from == nullptr || g_device == nullptr || list == nullptr)
		return false;
	const D3D12_RESOURCE_DESC desc = from->GetDesc();
	if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
		return false;
	const DXGI_FORMAT format = readable(desc.Format);
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(format)};
	if (memcmp(like, layer.like, sizeof(like)) != 0)
		for (ComPtr<ID3D12Resource> *old : {std::addressof(layer.copy), std::addressof(layer.spare[0]), std::addressof(layer.spare[1])})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
	std::swap(layer.copy, layer.spare[0]);
	std::swap(layer.spare[0], layer.spare[1]);
	if (memcmp(like, layer.like, sizeof(like)) != 0 || layer.copy == nullptr)
	{
		// (With allow-unordered-access: the copy may be stretched into by a compute pass at the present.)
		layer.copy = texture(format, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		if (layer.copy == nullptr)
			return false;
		memcpy(layer.like, like, sizeof(like));
	}
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(state);
	const bool as_it_is = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(layer.copy.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST), transition(from, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE)};
	D3D12_RESOURCE_BARRIER back[2] = {transition(layer.copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST), transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged)};
	list->ResourceBarrier(as_it_is ? 1 : 2, to);
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = from;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = layer.copy.Get();
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	list->ResourceBarrier(as_it_is ? 1 : 2, back);
	g_layer_copies.fetch_add(1, std::memory_order_relaxed);
	return true;
}

// --- The HUD's cover, from the game's own step (Cyberpunk 2077) ----------------

// Cyberpunk 2077 hands Streamline the frame without its HUD and nothing of the HUD itself. How it lays the HUD on
// the frame, read from a record of a frame's steps and from the two compute shaders that do it:
//   - the HUD is drawn flat into a picture of its own, and blurred copies of it are made;
//   - one compute step then writes two pictures in one go, tile by tile: the frame with the HUD and the frame without
//     (the one handed over). A tile with HUD in it is run by one shader, the others by a plainer one;
//   - in the first, the HUD is bent (so it does not sit where it was drawn), and each pixel of the frame under it is
//     multiplied by (1 - the HUD's alpha there) x (1 - the HUD's shadow there), with the HUD's colour and glow added.
// So the HUD's cover of a pixel is 1 - (1 - alpha)(1 - shadow), and it is only known inside that shader. Both
// pictures are written with alpha 1, which nothing reads. The add-on gives the game the same two shaders with that
// one number written in place of the 1 in the frame with the HUD (0 where there is no HUD): nothing else in them is
// changed. They are the game's own code and are not in the add-on: each is made again from the game's own copy the
// first time the game makes a pipeline with it, by Microsoft's shader compiler (hud_rebuild.h: taken apart into
// text, the few lines changed, put together and signed). That needs dxcompiler.dll and dxil.dll next to the add-on,
// or a Windows SDK on the machine; without them nothing is swapped, and the cover is worked out as before.
// The game's shaders are known by their digests: after an update that changes them nothing is swapped either.
// Not wanted at all: framewarp-gamecover.off next to the add-on.
#include "hud_rebuild.h"
struct HudShader
{
	// Made again (once, under g_hud_rebuild_lock; `ready` says it is there to read).
	std::vector<unsigned char> patched;
	bool tried = false;
	std::atomic<bool> ready{false};
};
static HudShader g_hud_shaders[2];
static SRWLOCK g_hud_rebuild_lock = SRWLOCK_INIT;
// 0: neither shader was seen yet; 1: made again; 2: seen, and not made again (the menu says so).
static std::atomic<int> g_hud_rebuilt{0};
// Whether the shaders are swapped (set once, at the start), and whether the cover they give is used (looked at as
// the game runs).
static bool g_hud_swap = true;
static std::atomic<bool> g_ui_native{false}, g_game_cover{true};
static std::atomic<uint32_t> g_hud_swapped[2];
// The pipelines made with them (a few of each at most).
static std::atomic<uint64_t> g_hud_pipes[2][4];
static std::atomic<uint32_t> g_hud_pipes_made[2];
static std::atomic<uint32_t> g_back_width{0}, g_back_height{0};
static std::atomic<DXGI_FORMAT> g_hud_format{DXGI_FORMAT_UNKNOWN};

// --- Depth and camera from a game that does not go through Streamline -------------
//
// A game with DLSS Frame Generation hands Streamline the frame's picture, the picture without its HUD, its depth
// and the camera it was drawn with, and the add-on hears of them there. A game that does not is followed through
// ReShade's own events instead: the depth buffer it binds and clears (the largest of the swap chain's shape) is
// copied on the add-on's own list at the present, and the camera is guessed from the mouse: a count turns the view
// by so many degrees, at a guessed field of view, with a projection that matches the direction the depth runs in.
static std::atomic<bool> g_generic_on{true};      // use the guessed camera when Streamline hands over no camera
static std::atomic<float> g_generic_turn{0.03f};  // degrees the view turns for one count of mouse movement
static std::atomic<float> g_generic_fov{60.f};    // vertical field of view of the picture, degrees
static std::atomic<int> g_generic_dir{0};         // depth direction: 0 auto (from the clear value), 1 normal, 2 reversed
static std::atomic<bool> g_generic_auto{true};    // learn the turn per count from the picture (TurnAutoCalibrate)
static std::atomic<bool> g_hold_hud{true};        // keep HUD pixels still while the fallback warp turns the world (HoldHudAuto)
static std::atomic<uint64_t> g_last_sl_camera_us{0};

static void load_generic()
{
	bool on = true;
	if (reshade::get_config_value(nullptr, "FrameWarp", "GenericFallback", on))
		g_generic_on.store(on);
	float turn = 0.03f, fov = 60.f;
	if (reshade::get_config_value(nullptr, "FrameWarp", "TurnDegreesPerCount", turn))
		g_generic_turn.store(std::clamp(turn, 0.002f, 1.f));
	if (reshade::get_config_value(nullptr, "FrameWarp", "VerticalFov", fov))
		g_generic_fov.store(std::clamp(fov, 20.f, 140.f));
	int dir = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "DepthDirection", dir))
		g_generic_dir.store(std::clamp(dir, 0, 2));
	bool auto_cal = true;
	if (reshade::get_config_value(nullptr, "FrameWarp", "TurnAutoCalibrate", auto_cal))
		g_generic_auto.store(auto_cal);
	// (The old HoldHud key belonged to a parked experiment and is ignored; this new key is on by default.)
	bool hold_hud = true;
	if (reshade::get_config_value(nullptr, "FrameWarp", "HoldHudAuto", hold_hud))
		g_hold_hud.store(hold_hud);
}

// What a depth format is read as into a texture of ours: plain 32-bit float numbers, the 32-bit-float-with-stencil
// family's float plane (read through a texture of that same family, so the copy stays within one format group),
// or 16-bit numbers.
static DXGI_FORMAT depth_readable(reshade::api::format fmt)
{
	using reshade::api::format;
	switch (fmt)
	{
	case format::r32_typeless:
	case format::d32_float:
	case format::r32_float:
		return DXGI_FORMAT_R32_FLOAT;
	case format::r32_g8_typeless:
	case format::d32_float_s8_uint:
	case format::r32_float_x8_uint:
	case format::x32_float_g8_uint:
		return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	case format::r16_typeless:
	case format::d16_unorm:
	case format::r16_unorm:
		return DXGI_FORMAT_R16_UNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

struct GameDepth
{
	ComPtr<ID3D12Resource> resource;             // the game's depth buffer last chosen (a reference of ours)
	uint64_t size[2] = {};                       // pixels
	DXGI_FORMAT readable = DXGI_FORMAT_UNKNOWN;  // R32_FLOAT or R16_UNORM: how it is read
	DXGI_FORMAT made = DXGI_FORMAT_UNKNOWN;      // the format the game made it in
	D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_DEPTH_WRITE;  // as the game's barriers last left it
	bool clear_known = false, inverted = false;  // the clear value: 1 (reversed) or 0 (normal)
	uint64_t view = 0;                           // the view it was last chosen by (the same is bound over and over)
};
static GameDepth g_game_depth;
static ComPtr<ID3D12Resource> g_depth_copy;   // ours, the copy the warp reads
static uint64_t g_depth_copy_like[3] = {};
static std::atomic<bool> g_said_game_depth{false}, g_said_game_format{false};
// The newest barrier seen on each of a few resources: a depth chosen after its barrier still knows its state.
struct BarrierNote
{
	uint64_t resource;
	uint32_t state;
};
static constexpr uint32_t BARRIER_NOTES = 256;
static BarrierNote g_barrier_notes[BARRIER_NOTES];
static uint32_t g_barrier_next = 0;

// --- The HUD experiment: what counts as HUD, shown as a green tint -------------------------------
// PARKED: ULTRAKILL's two full-screen targets turned out to be the complete frame (stored upside down)
// and a blank white target, so comparing against them can never isolate the HUD. The code is kept for
// reference, but it is off: not ticked in the menu, not loaded from the ini, not called at the present.
static constexpr bool HUD_EXPERIMENT_PARKED = true;
// A pixel counts as HUD when it differs from a picture without the HUD. That picture is taken to be
// the last full-screen target the game drew into that is not one of the swap chain's own buffers:
// at the present it is copied on the add-on's own command list (never inside the game's frame),
// into a texture of ours. The slider is the difference a pixel must have (the largest of red, green
// and blue) before it starts to count: the tint fades in from the slider's value to twice it.
// Which target is the right one is up to the game; the settings hold a hidden index (HudCandidate,
// 0 = the one drawn into last) for trying the ones before it.
static std::atomic<bool> g_hud_show{true};
static std::atomic<float> g_hud_threshold{0.03f};
static std::atomic<int> g_hud_view{0};       // 0: the picture with the green tint; 1: the picture without the HUD
static std::atomic<int> g_hud_pick{0};       // which candidate, newest first (not in the menu)
static constexpr int HUD_CANDS = 16;
struct HudCand
{
	uint64_t handle = 0;
	ComPtr<ID3D12Resource> resource;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	uint32_t state = 0;
	bool state_known = false;
	uint64_t bound = 0;                      // the present count when it was last bound to draw into
	uint64_t serial = 0;                     // bind order: higher is later (binds in one frame share the present count)
};
static HudCand g_hud_cands[HUD_CANDS];
static uint64_t g_hud_bind_serial = 0;
static uint64_t g_hud_backs[16];
static uint32_t g_hud_back_count = 0;
static std::atomic<uint64_t> g_hud_seen{0}, g_hud_missed{0}, g_hud_drawn{0};
static uint64_t g_hud_told_us = 0;
// 1: the pictures are asked for (the menu's button); 2: they are on their way back from the card; 0: nothing.
static std::atomic<int> g_hud_save{0};

static bool hud_debug_wanted()
{
	return !HUD_EXPERIMENT_PARKED && (g_hud_show.load(std::memory_order_relaxed) || g_hud_view.load(std::memory_order_relaxed) != 0);
}

// (Under the lock, from the barrier event.)
static void hud_debug_note_state(uint64_t handle, uint32_t state)
{
	for (HudCand &one : g_hud_cands)
		if (one.handle == handle)
		{
			one.state = state;
			one.state_known = true;
		}
}

static void hud_debug_clear()
{
	EnterCriticalSection(&g_lock);
	for (HudCand &one : g_hud_cands)
		one = HudCand{};
	g_hud_back_count = 0;
	LeaveCriticalSection(&g_lock);
}

// A render target bound for drawing: a full-screen target of the swap chain's size and a format the
// compare reads is remembered (the swap chain's own buffers are left out at the present).
static void hud_debug_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets)
{
	if (!hud_debug_wanted() || list == nullptr || targets == nullptr || count == 0)
		return;
	reshade::api::device *const device = list->get_device();
	if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12)
		return;
	const uint32_t back_w = g_back_width.load(std::memory_order_relaxed), back_h = g_back_height.load(std::memory_order_relaxed);
	if (back_w == 0 || back_h == 0)
		return;
	for (uint32_t i = 0; i < count; i++)
	{
		if (targets[i].handle == 0)
			continue;
		const reshade::api::resource from = device->get_resource_from_view(targets[i]);
		if (from.handle == 0)
			continue;
		const uint64_t handle = from.handle;
		bool known = false;
		EnterCriticalSection(&g_lock);
		for (HudCand &one : g_hud_cands)
			if (one.handle == handle)
			{
				one.bound = g_presents.load(std::memory_order_relaxed);
				one.serial = ++g_hud_bind_serial;
				known = true;
				break;
			}
		LeaveCriticalSection(&g_lock);
		if (known)
			continue;
		const reshade::api::resource_desc desc = device->get_resource_desc(from);
		if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.samples != 1 || desc.texture.depth_or_layers != 1 ||
			desc.texture.width != back_w || desc.texture.height != back_h)
			continue;
		const DXGI_FORMAT made = readable(static_cast<DXGI_FORMAT>(static_cast<uint32_t>(desc.texture.format)));
		if (made != DXGI_FORMAT_R8G8B8A8_UNORM && made != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
			continue;
		EnterCriticalSection(&g_lock);
		int slot = -1;
		uint64_t oldest = ~0ull;
		for (int c = 0; c < HUD_CANDS; c++)
		{
			if (g_hud_cands[c].handle == handle)
			{
				slot = c;
				break;
			}
			if (g_hud_cands[c].handle == 0)
			{
				slot = c;
				break;
			}
			if (g_hud_cands[c].serial < oldest)
			{
				oldest = g_hud_cands[c].serial;
				slot = c;
			}
		}
		HudCand &one = g_hud_cands[slot];
		one = HudCand{};
		one.handle = handle;
		one.resource = reinterpret_cast<ID3D12Resource *>(handle);
		one.format = made;
		one.bound = g_presents.load(std::memory_order_relaxed);
		one.serial = ++g_hud_bind_serial;
		for (uint32_t n = 0; n < BARRIER_NOTES; n++)
		{
			const BarrierNote &note = g_barrier_notes[(g_barrier_next + BARRIER_NOTES - 1 - n) % BARRIER_NOTES];
			if (note.resource == handle)
			{
				one.state = note.state;
				one.state_known = true;
				break;
			}
		}
		g_hud_seen.fetch_add(1, std::memory_order_relaxed);
		LeaveCriticalSection(&g_lock);
	}
}

// Every transition the game puts on its resources (under the lock: the present reads the same).
static void game_depth_barrier(reshade::api::command_list *, uint32_t count, const reshade::api::resource *resources, const reshade::api::resource_usage *,
	const reshade::api::resource_usage *after)
{
	if (count == 0 || resources == nullptr || after == nullptr)
		return;
	EnterCriticalSection(&g_lock);
	for (uint32_t i = 0; i < count; i++)
	{
		const uint64_t handle = resources[i].handle;
		uint32_t state = static_cast<uint32_t>(after[i]);
		// (ReShade's special states (present, general) are not D3D12 states: for a depth buffer they are COMMON.)
		if ((state & 0x80000000u) != 0)
			state = 0;
		if (handle == 0)
			continue;
		g_barrier_notes[g_barrier_next++ % BARRIER_NOTES] = {handle, state};
		hud_debug_note_state(handle, state);
		if (g_game_depth.resource != nullptr && handle == reinterpret_cast<uint64_t>(g_game_depth.resource.Get()))
			g_game_depth.state = static_cast<D3D12_RESOURCE_STATES>(state);
	}
	LeaveCriticalSection(&g_lock);
}

// The depth buffer the game binds: of the swap chain's shape (or its aspect, if the game draws smaller and scales
// up), single-sampled, and the largest such seen for this swap chain.
static void game_depth_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets, reshade::api::resource_view dsv)
{
	hud_debug_targets(list, count, targets);
	if (list == nullptr || dsv.handle == 0)
		return;
	reshade::api::device *const device = list->get_device();
	if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12)
		return;
	const reshade::api::resource from = device->get_resource_from_view(dsv);
	if (from.handle == 0)
		return;
	EnterCriticalSection(&g_lock);
	const bool known = g_game_depth.view == dsv.handle && g_game_depth.resource != nullptr &&
		reinterpret_cast<uint64_t>(g_game_depth.resource.Get()) == from.handle;
	LeaveCriticalSection(&g_lock);
	if (known)
		return;
	const reshade::api::resource_desc desc = device->get_resource_desc(from);
	if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.samples != 1 || desc.texture.depth_or_layers != 1)
		return;
	const uint32_t width = desc.texture.width, height = desc.texture.height;
	const uint32_t back_w = g_back_width.load(std::memory_order_relaxed), back_h = g_back_height.load(std::memory_order_relaxed);
	if (width == 0 || height == 0)
		return;
	if (back_w != 0 && back_h != 0)
	{
		const double aspect = static_cast<double>(back_w) / back_h, mine = static_cast<double>(width) / height;
		if (std::fabs(mine - aspect) > 0.02 * aspect)
			return;
	}
	const DXGI_FORMAT readable = depth_readable(desc.texture.format);
	if (readable == DXGI_FORMAT_UNKNOWN)
	{
		if (!g_said_game_format.exchange(true))
			say("Frame Warp: the game's depth buffer is of format %u, which the warp does not read (it reads 32-bit float and 16-bit depth); no depth from it",
				static_cast<uint32_t>(desc.texture.format));
		return;
	}
	EnterCriticalSection(&g_lock);
	const uint64_t handle = from.handle;
	const bool same = g_game_depth.resource != nullptr && reinterpret_cast<uint64_t>(g_game_depth.resource.Get()) == handle;
	const double area = static_cast<double>(width) * height, held = static_cast<double>(g_game_depth.size[0]) * g_game_depth.size[1];
	const bool full = width == back_w && height == back_h, held_full = g_game_depth.size[0] == back_w && g_game_depth.size[1] == back_h;
	if (!same && (g_game_depth.resource == nullptr || area > held * 1.01 || (full && !held_full)))
	{
		ComPtr<ID3D12Resource> old = std::move(g_game_depth.resource);
		g_game_depth.resource = reinterpret_cast<ID3D12Resource *>(handle);
		g_game_depth.size[0] = width;
		g_game_depth.size[1] = height;
		g_game_depth.readable = readable;
		g_game_depth.made = static_cast<DXGI_FORMAT>(static_cast<uint32_t>(desc.texture.format));
		g_game_depth.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
		g_game_depth.clear_known = false;
		g_game_depth.inverted = false;
		for (uint32_t i = 0; i < BARRIER_NOTES; i++)
		{
			const BarrierNote &note = g_barrier_notes[(g_barrier_next + BARRIER_NOTES - 1 - i) % BARRIER_NOTES];
			if (note.resource == handle)
			{
				g_game_depth.state = static_cast<D3D12_RESOURCE_STATES>(note.state);
				break;
			}
		}
		if (old != nullptr)
			g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(old));
		// Once per followed depth, and again if the followed depth changes (another buffer of the game's, or this
		// swap chain's replacement): which buffer, and the back buffer it was matched against, so the log alone says
		// whether the warp is reading the right depth.
		if (!g_said_game_depth.exchange(true) || old != nullptr)
			say("Frame Warp: the game's depth buffer is followed through ReShade's events: %ux%u, format %u (read as %s; back buffer %ux%u)%s",
				width, height, static_cast<uint32_t>(g_game_depth.made),
				readable == DXGI_FORMAT_R32_FLOAT ? "32-bit float" : "16-bit", back_w, back_h,
				old != nullptr ? " (changed from the one followed before)" : "");
	}
	if (reinterpret_cast<uint64_t>(g_game_depth.resource.Get()) == handle)
		g_game_depth.view = dsv.handle;
	LeaveCriticalSection(&g_lock);
}

// The depth's clear: its state after that is depth write, and its value says which way the depth runs (1 at the
// near plane: reversed; 0 at the near plane: normal).
static bool game_depth_clear(reshade::api::command_list *list, reshade::api::resource_view dsv, const float *depth, const uint8_t *, uint32_t, const reshade::api::rect *)
{
	if (list == nullptr || dsv.handle == 0)
		return false;
	const auto note = [&]() {
		if (g_game_depth.resource != nullptr && g_game_depth.view == dsv.handle)
		{
			g_game_depth.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
			if (depth != nullptr && std::isfinite(*depth))
			{
				g_game_depth.clear_known = true;
				g_game_depth.inverted = *depth > 0.5f;
			}
		}
	};
	EnterCriticalSection(&g_lock);
	const bool known = g_game_depth.resource != nullptr && g_game_depth.view == dsv.handle;
	if (known)
		note();
	LeaveCriticalSection(&g_lock);
	if (known)
		return false;
	// (A view not looked at yet: maybe this is the depth wanted, and its first time heard of.)
	game_depth_targets(list, 0, nullptr, dsv);
	EnterCriticalSection(&g_lock);
	note();
	LeaveCriticalSection(&g_lock);
	return false;
}

// At the present, on the add-on's own list (just reset): the game's depth copied into ours, for the warp to read.
// Fills the size and the direction; returns null if there is none to copy.
static ID3D12Resource *game_depth_copy_for(ID3D12GraphicsCommandList *list, uint32_t *width, uint32_t *height, bool *inverted, bool *clear_known)
{
	ComPtr<ID3D12Resource> source;
	GameDepth read;
	EnterCriticalSection(&g_lock);
	source = g_game_depth.resource;
	read = g_game_depth;
	LeaveCriticalSection(&g_lock);
	if (source == nullptr || list == nullptr || g_device == nullptr || read.readable == DXGI_FORMAT_UNKNOWN)
		return nullptr;
	const uint64_t w = read.size[0], h = read.size[1], like[3] = {w, h, static_cast<uint64_t>(read.readable)};
	if (memcmp(like, g_depth_copy_like, sizeof(like)) != 0 || g_depth_copy == nullptr)
	{
		// The copied depth is read through a texture of the same format group as the game's buffer: the typeless
		// member is chosen for the 32-bit-float-with-stencil family (readable is that member), so the copy stays
		// within the family and the float plane is read exactly. A plain R32_FLOAT texture for a D32F_S8 buffer
		// would be a group mismatch the copy would not survive.
		const DXGI_FORMAT read_as = read.readable == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : read.readable;
		ComPtr<ID3D12Resource> fresh = texture(read_as, w, static_cast<uint32_t>(h), D3D12_RESOURCE_FLAG_NONE);
		if (fresh == nullptr)
			return nullptr;
		if (g_depth_copy != nullptr)
		{
			EnterCriticalSection(&g_lock);
			g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(g_depth_copy));
			LeaveCriticalSection(&g_lock);
		}
		g_depth_copy = fresh;
		memcpy(g_depth_copy_like, like, sizeof(like));
	}
	ID3D12Resource *const ours = g_depth_copy.Get();
	const D3D12_RESOURCE_STATES before = read.state;
	const bool already = (static_cast<uint32_t>(before) & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(ours, REST, D3D12_RESOURCE_STATE_COPY_DEST), transition(source.Get(), before, D3D12_RESOURCE_STATE_COPY_SOURCE)};
	D3D12_RESOURCE_BARRIER from[2] = {transition(ours, D3D12_RESOURCE_STATE_COPY_DEST, REST),
		transition(source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, before)};
	list->ResourceBarrier(already ? 1 : 2, to);
	D3D12_TEXTURE_COPY_LOCATION from_at = {}, to_at = {};
	from_at.pResource = source.Get();
	from_at.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	to_at.pResource = ours;
	to_at.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&to_at, 0, 0, 0, &from_at, nullptr);
	list->ResourceBarrier(already ? 1 : 2, from);
	*width = static_cast<uint32_t>(w);
	*height = static_cast<uint32_t>(h);
	*inverted = read.clear_known ? read.inverted : true;
	*clear_known = read.clear_known;
	return ours;
}

// Destination of the last pass. The intermediate scene and HUD can have a
// different storage format. scRGB output needs a different compositor.
static DXGI_FORMAT hud_format(DXGI_FORMAT back)
{
	switch (back)
	{
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_UNORM:
		return DXGI_FORMAT_R10G10B10A2_UNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}
static std::atomic<uint64_t> g_ui_copied{0}, g_ui_none{0}, g_ui_unsure{0};
// Pictures frame generation made that were given the game's cover (of its frame before), and a worked-out one.
static std::atomic<uint64_t> g_ui_made_own{0}, g_ui_made_worked{0};
static std::atomic<uint64_t> g_ui_layer_now{0}, g_scene_now{0};

// The game is about to make a pipeline: one with either of the two shaders gets ours.
static bool hud_pipeline_wanted(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count, const reshade::api::pipeline_subobject *subobjects)
{
	bool changed = false;
	for (uint32_t i = 0; g_hud_swap && i < count; i++)
	{
		if (subobjects[i].type != reshade::api::pipeline_subobject_type::compute_shader || subobjects[i].data == nullptr || subobjects[i].count == 0)
			continue;
		auto &shader = *const_cast<reshade::api::shader_desc *>(static_cast<const reshade::api::shader_desc *>(subobjects[i].data));
		const int k = HudRebuild::known(shader.code, shader.code_size);
		if (k < 0)
			continue;
		HudShader &ours = g_hud_shaders[k];
		AcquireSRWLockExclusive(&g_hud_rebuild_lock);
		if (!ours.tried)
		{
			ours.tried = true;
			static HudRebuild::Tools tools;
			static bool looked = false, found = false;
			if (!looked)
			{
				looked = true;
				found = HudRebuild::load(beside(L"") + L"\\", tools);
			}
			std::string why = "dxcompiler.dll is not next to the add-on, and no Windows SDK has one";
			if (found)
				ours.patched = HudRebuild::rebuild(tools, HudRebuild::KNOWN[k].kind, shader.code, shader.code_size, why);
			if (!ours.patched.empty())
			{
				ours.ready.store(true);
				int none = 0;
				g_hud_rebuilt.compare_exchange_strong(none, 1);
				say("Frame Warp: the game's HUD shader %c is made again with the HUD's cover as one more output (%zu bytes, with the compiler in %ls)",
					HudRebuild::KNOWN[k].kind, ours.patched.size(), tools.from.c_str());
			}
			else
			{
				g_hud_rebuilt.store(2);
				say("Frame Warp: the game's HUD shader %c was NOT made again: %s. The HUD's cover is worked out as before", HudRebuild::KNOWN[k].kind, why.c_str());
			}
		}
		ReleaseSRWLockExclusive(&g_hud_rebuild_lock);
		if (!ours.ready.load())
			continue;
		shader.code = ours.patched.data();
		shader.code_size = ours.patched.size();
		g_hud_swapped[k].fetch_add(1, std::memory_order_relaxed);
		changed = true;
	}
	return changed;
}
// It is made: noted if it has ours.
static void hud_pipeline_made(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count, const reshade::api::pipeline_subobject *subobjects, reshade::api::pipeline pipeline)
{
	for (uint32_t i = 0; i < count; i++)
	{
		if (subobjects[i].type != reshade::api::pipeline_subobject_type::compute_shader || subobjects[i].data == nullptr || subobjects[i].count == 0)
			continue;
		const auto &shader = *static_cast<const reshade::api::shader_desc *>(subobjects[i].data);
		for (int k = 0; k < 2; k++)
			if (shader.code != nullptr && g_hud_shaders[k].ready.load() && shader.code_size == g_hud_shaders[k].patched.size() &&
				memcmp(static_cast<const unsigned char *>(shader.code) + 4, g_hud_shaders[k].patched.data() + 4, 16) == 0)
				g_hud_pipes[k][g_hud_pipes_made[k].fetch_add(1, std::memory_order_relaxed) & 3].store(pipeline.handle, std::memory_order_relaxed);
	}
}

// Whether the game's own HUD layer (its colour and alpha, Streamline buffer type 23, UIColorAndAlpha) can be read
// as the HUD's cover. The warp uses only its alpha, so the alpha channel must hold a real and fine enough value
// (8 bits or more): not R10G10B10A2 (2 bits, which the tagging docs warn against: the cover would step in quarters).
static bool hud_layer_format(DXGI_FORMAT format)
{
	switch (readable(format))
	{
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_R16G16B16A16_FLOAT:
	case DXGI_FORMAT_R16G16B16A16_UNORM:
		return true;
	default:
		return false;
	}
}

// Cyberpunk 2.51 can hand Streamline FP16 surfaces (DXGI format 10) even
// when the swap chain is HDR10 PQ (24). The HUD-free copy is PQ. The other
// copy is still linear, so only its alpha can be used with the back buffer.
static bool hud_surface(DXGI_FORMAT output, DXGI_FORMAT surface)
{
	if (output == DXGI_FORMAT_R8G8B8A8_UNORM)
		return surface == DXGI_FORMAT_R8G8B8A8_TYPELESS;
	return output == DXGI_FORMAT_R10G10B10A2_UNORM &&
		(readable(surface) == DXGI_FORMAT_R16G16B16A16_FLOAT || readable(surface) == DXGI_FORMAT_R10G10B10A2_UNORM);
}

// Whether the frame without its HUD can be compared with the frame with it, pixel for pixel, to work out the HUD's
// cover (COVER_SOURCE reads both as 0..1 values; the two must be the same size, checked by the caller). Besides the
// surfaces hud_surface takes (a 16-bit float or 10-bit picture under a 10-bit back buffer), an 8-bit picture reads
// the same 0..1 values under a 10-bit back buffer: Bright Memory: Infinite tags the picture at 1920x1080 in the
// back buffer's own format (24, R10G10B10A2_TYPELESS) while FSR does its upscaling, and at 1920x1080 in 8-bit
// BGRA (90, B8G8R8A8_TYPELESS -> 87 UNORM) with FSR off (sessions 9 and 10). Only the worked-out cover takes
// these; the game's own HUD layer (hud_surface, the alpha is the cover) is gated as before.
static bool hud_cover_surface(DXGI_FORMAT output, DXGI_FORMAT surface)
{
	if (hud_surface(output, surface))
		return true;
	return output == DXGI_FORMAT_R10G10B10A2_UNORM &&
		(readable(surface) == DXGI_FORMAT_B8G8R8A8_UNORM || readable(surface) == DXGI_FORMAT_R8G8B8A8_UNORM);
}

struct UiSeen
{
	// On the list this thread is filling: the pipeline bound, and which of the two it is (1, 2; 0: neither).
	uint64_t pipeline = 0, checked = 0;
	uint32_t which = 0;
	// The last screen-sized outputs moved to compute write, and the shaders run since.
	struct Target { uint64_t handle; DXGI_FORMAT format; };
	Target written[4] = {};
	uint32_t next = 0, ran = 0;
};
static thread_local UiSeen t_ui;

static void ui_pipeline_bound(reshade::api::command_list *, reshade::api::pipeline_stage, reshade::api::pipeline pipeline)
{
	t_ui.pipeline = pipeline.handle;
}
static bool ui_draw_indirect(reshade::api::command_list *, reshade::api::indirect_command, reshade::api::resource, uint64_t, uint32_t, uint32_t)
{
	UiSeen &s = t_ui;
	if (s.pipeline != s.checked)
	{
		s.checked = s.pipeline;
		s.which = 0;
		for (int k = 0; k < 2; k++)
			for (int j = 0; j < 4; j++)
				if (s.pipeline != 0 && g_hud_pipes[k][j].load(std::memory_order_relaxed) == s.pipeline)
					s.which = 1u << k;
	}
	s.ran |= s.which;
	return false;
}
static void ui_barrier(reshade::api::command_list *, uint32_t count, const reshade::api::resource *resources, const reshade::api::resource_usage *before,
	const reshade::api::resource_usage *after)
{
	UiSeen &s = t_ui;
	for (uint32_t i = 0; i < count; i++)
	{
		if (resources[i].handle == 0)
			continue;
		if (after[i] != reshade::api::resource_usage::unordered_access)
		{
			// Discard older FP16 passes before the HUD dispatches. After them
			// the scene itself leaves UAV state just before Streamline tags it.
			if (s.ran == 0 && before && before[i] == reshade::api::resource_usage::unordered_access)
				for (auto &candidate : s.written)
					if (candidate.handle == resources[i].handle)
						candidate = {};
			continue;
		}
		const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(resources[i].handle)->GetDesc();
		if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 ||
			desc.Width != g_back_width.load(std::memory_order_relaxed) || desc.Height != g_back_height.load(std::memory_order_relaxed))
			continue;
		if (!hud_surface(g_hud_format.load(std::memory_order_relaxed), desc.Format))
			continue;
		s.written[s.next++ & 3] = {resources[i].handle, desc.Format};
		s.ran = 0;
	}
}
static void ui_list_reset(reshade::api::command_list *)
{
	t_ui = UiSeen();
}
// The frame without its HUD is handed over on this thread, on `list`. If both of our shaders have just run, the
// other picture they wrote is the frame with the HUD, and its alpha is the HUD's cover: it is copied on the same
// list. (Under the lock.)
static ID3D12Resource *ui_layer_handed(ID3D12GraphicsCommandList *list, ID3D12Resource *scene)
{
	UiSeen &s = t_ui;
	const uint32_t ran = s.ran;
	UiSeen::Target written[4];
	memcpy(written, s.written, sizeof(written));
	s.ran = 0;
	memset(s.written, 0, sizeof(s.written));
	if (list == nullptr || scene == nullptr || !g_hud_swap)
		return nullptr;
	if (ran != 3)
	{
		g_ui_none.fetch_add(1, std::memory_order_relaxed);
		return nullptr;
	}
	const DXGI_FORMAT format = scene->GetDesc().Format;
	const DXGI_FORMAT output = g_hud_format.load(std::memory_order_relaxed);
	bool with_scene = false;
	uint64_t shown = 0;
	int others = 0;
	for (const auto &candidate : written)
	{
		if (candidate.format != format)
			continue;
		const uint64_t one = candidate.handle;
		if (one == reinterpret_cast<uint64_t>(scene))
			with_scene = true;
		else if (one != 0 && one != shown)
		{
			shown = one;
			others++;
		}
	}
	if (!with_scene || others != 1 || !hud_surface(output, format))
	{
		static uint64_t last_miss = 0;
		const uint64_t now = now_us();
		if (now - last_miss > 5000000)
		{
			last_miss = now;
			say("Frame Warp: HUD pair missing: output %u, scene %u, matched %d, alternatives %d, target formats %u/%u/%u/%u",
				output, format, with_scene, others, written[0].format, written[1].format, written[2].format, written[3].format);
		}
		g_ui_unsure.fetch_add(1, std::memory_order_relaxed);
		return nullptr;
	}
	g_ui.held = nullptr;
	g_ui.fresh = g_ui.copied = copy_layer(g_ui, reinterpret_cast<ID3D12Resource *>(shown), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, list);
	if (g_ui.copied)
	{
		static DXGI_FORMAT last_format = DXGI_FORMAT_UNKNOWN;
		if (last_format != format)
		{
			last_format = format;
			say("Frame Warp: captured the game's HUD coverage, texture format %u, copy format %u, output %u", format, readable(format), output);
		}
		g_ui.tagged++;
		g_ui_native.store(true, std::memory_order_relaxed);
		g_ui_copied.fetch_add(1, std::memory_order_relaxed);
		return reinterpret_cast<ID3D12Resource *>(shown);
	}
	return nullptr;
}
// The frame without the HUD over the frame with it, on the game's list: what the game goes on to show has no HUD.
// (Both were copied for the add-on just before. Under the lock.)
static void ui_show_bare(ID3D12GraphicsCommandList *list, ID3D12Resource *shown, ID3D12Resource *scene, uint32_t scene_state)
{
	const D3D12_RESOURCE_DESC a = shown->GetDesc(), b = scene->GetDesc();
	if (a.Width != b.Width || a.Height != b.Height || a.Format != b.Format || a.SampleDesc.Count != 1 || b.SampleDesc.Count != 1 ||
		a.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || b.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D)
		return;
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(scene_state);
	const bool as_it_is = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(shown, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST),
		transition(scene, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE)};
	D3D12_RESOURCE_BARRIER back[2] = {transition(shown, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
		transition(scene, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged)};
	list->ResourceBarrier(as_it_is ? 1 : 2, to);
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = scene;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = shown;
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	list->ResourceBarrier(as_it_is ? 1 : 2, back);
	g_ui_bare_tag = g_ui.tagged;
	g_bare_frames.fetch_add(1, std::memory_order_relaxed);
}


// --- A few frames' steps, in the order they are recorded (a look, on request) ---

// Only if framewarp-hudseq.on is next to the add-on at the game's start; begins when framewarp-hudseq.go is put
// there, lasts four presents, and is written to framewarp-hudseq.txt. Nothing is changed by it.
struct SeqEvent
{
	uint32_t type, thread;
	uint64_t list, a, b, c, d;
};
static const uint32_t SEQ_MOST = 60000;
static SeqEvent *g_seq = nullptr;
static std::atomic<uint32_t> g_seq_count{0};
static std::atomic<int> g_seq_state{0};
static uint64_t g_seq_until = 0;
static thread_local uint64_t t_seq_graphics = 0, t_seq_compute = 0, t_seq_view = 0, t_seq_views = 0;
// The compute shaders of the pipelines the game makes (their code, kept to be written out for those seen at work).
static std::mutex g_seq_code_lock;
static std::unordered_map<uint64_t, std::vector<uint8_t>> g_seq_code;
static void seq_pipeline_made(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count, const reshade::api::pipeline_subobject *subobjects, reshade::api::pipeline pipeline)
{
	for (uint32_t i = 0; i < count; i++)
	{
		if (subobjects[i].type != reshade::api::pipeline_subobject_type::compute_shader || subobjects[i].data == nullptr || subobjects[i].count == 0)
			continue;
		const auto &shader = *static_cast<const reshade::api::shader_desc *>(subobjects[i].data);
		if (shader.code == nullptr || shader.code_size == 0 || shader.code_size > (8u << 20))
			continue;
		std::lock_guard<std::mutex> lock(g_seq_code_lock);
		g_seq_code[pipeline.handle].assign(static_cast<const uint8_t *>(shader.code), static_cast<const uint8_t *>(shader.code) + shader.code_size);
	}
}

static void seq(uint32_t type, void *list, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0)
{
	if (g_seq_state.load(std::memory_order_relaxed) != 1)
		return;
	const uint32_t n = g_seq_count.fetch_add(1);
	if (n < SEQ_MOST)
		g_seq[n] = {type, GetCurrentThreadId(), reinterpret_cast<uint64_t>(list), a, b, c, d};
}
// A texture the size of the screen: its format (0: not one).
static uint32_t seq_full(uint64_t resource)
{
	if (resource == 0)
		return 0;
	const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(resource)->GetDesc();
	if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width != g_back_width.load(std::memory_order_relaxed) ||
		desc.Height != g_back_height.load(std::memory_order_relaxed))
		return 0;
	return static_cast<uint32_t>(desc.Format);
}
static void seq_barrier(reshade::api::command_list *list, uint32_t count, const reshade::api::resource *resources, const reshade::api::resource_usage *before,
	const reshade::api::resource_usage *after)
{
	if (g_seq_state.load(std::memory_order_relaxed) != 1)
		return;
	for (uint32_t i = 0; i < count; i++)
		if (const uint32_t format = seq_full(resources[i].handle))
			seq(1, list, resources[i].handle, static_cast<uint32_t>(before[i]), static_cast<uint32_t>(after[i]), format);
}
static void seq_pipeline(reshade::api::command_list *, reshade::api::pipeline_stage stages, reshade::api::pipeline pipeline)
{
	// (D3D12 binds one pipeline for either: which it is, is known from whether it has a compute shader.)
	bool compute = false;
	{
		std::lock_guard<std::mutex> lock(g_seq_code_lock);
		compute = g_seq_code.count(pipeline.handle) != 0;
	}
	(void)stages;
	if (compute)
		t_seq_compute = pipeline.handle;
	else
		t_seq_graphics = pipeline.handle;
}
static void seq_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets, reshade::api::resource_view)
{
	t_seq_view = count != 0 ? targets[0].handle : 0;
	t_seq_views = count;
	if (g_seq_state.load(std::memory_order_relaxed) == 1 && count != 0 && targets[0].handle != 0)
	{
		// (Any target at all: its size and which part of it the view is.)
		reshade::api::device *const device = list->get_device();
		const uint64_t target = device->get_resource_from_view(targets[0]).handle;
		if (target != 0)
		{
			const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(target)->GetDesc();
			const reshade::api::resource_view_desc view = device->get_resource_view_desc(targets[0]);
			seq(11, list, target, (static_cast<uint64_t>(desc.Width) << 32) | desc.Height,
				(static_cast<uint64_t>(desc.DepthOrArraySize) << 48) | (static_cast<uint64_t>(desc.MipLevels) << 32) | static_cast<uint32_t>(desc.Format),
				(static_cast<uint64_t>(view.texture.first_layer) << 32) | (static_cast<uint64_t>(view.texture.first_level) << 16) | static_cast<uint32_t>(view.format));
		}
	}
}
static bool seq_pass(reshade::api::command_list *, uint32_t count, const reshade::api::render_pass_render_target_desc *targets, const reshade::api::render_pass_depth_stencil_desc *,
	reshade::api::render_pass_flags)
{
	t_seq_view = count != 0 ? targets[0].view.handle : 0;
	t_seq_views = count | 0x100;
	return false;
}
static void seq_drawn(reshade::api::command_list *list, uint64_t kind, uint64_t first, uint64_t second)
{
	if (g_seq_state.load(std::memory_order_relaxed) != 1 || t_seq_view == 0)
		return;
	const uint64_t target = list->get_device()->get_resource_from_view(reshade::api::resource_view{t_seq_view}).handle;
	seq(2, list, target, t_seq_graphics, (kind << 60) | (first << 24) | second, seq_full(target) | (t_seq_views << 16));
}
static bool seq_draw(reshade::api::command_list *list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t)
{
	seq_drawn(list, 1, vertices, instances);
	return false;
}
static bool seq_draw_indexed(reshade::api::command_list *list, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t)
{
	seq_drawn(list, 2, indices, instances);
	return false;
}
static bool seq_indirect(reshade::api::command_list *list, reshade::api::indirect_command type, reshade::api::resource, uint64_t, uint32_t, uint32_t)
{
	seq(10, list, t_seq_compute, t_seq_graphics, static_cast<uint64_t>(type));
	return false;
}
static bool seq_dispatch(reshade::api::command_list *list, uint32_t x, uint32_t y, uint32_t z)
{
	seq(3, list, t_seq_compute, x, y, z);
	return false;
}
static bool seq_copy(reshade::api::command_list *list, reshade::api::resource source, reshade::api::resource dest)
{
	if (g_seq_state.load(std::memory_order_relaxed) == 1)
	{
		const uint32_t from = seq_full(source.handle), to = seq_full(dest.handle);
		if (from != 0 || to != 0)
			seq(4, list, source.handle, dest.handle, from, to);
	}
	return false;
}
static bool seq_copy_region(reshade::api::command_list *list, reshade::api::resource source, uint32_t, const reshade::api::subresource_box *, reshade::api::resource dest,
	uint32_t, const reshade::api::subresource_box *, reshade::api::filter_mode)
{
	return seq_copy(list, source, dest);
}
static bool seq_clear(reshade::api::command_list *list, reshade::api::resource_view view, const float colour[4], uint32_t, const reshade::api::rect *)
{
	if (g_seq_state.load(std::memory_order_relaxed) == 1)
	{
		const uint64_t target = list->get_device()->get_resource_from_view(view).handle;
		if (const uint32_t format = seq_full(target))
			seq(8, list, target, static_cast<uint64_t>(colour[0] * 255) | (static_cast<uint64_t>(colour[3] * 255) << 8), 0, format);
	}
	return false;
}
static void seq_execute(reshade::api::command_queue *queue, reshade::api::command_list *list)
{
	seq(5, list, reinterpret_cast<uint64_t>(queue));
}
static void seq_reset(reshade::api::command_list *list)
{
	t_seq_graphics = t_seq_compute = t_seq_view = 0;
	seq(9, list);
}
static void seq_write()
{
	FILE *file = _wfsopen(beside(L"framewarp-hudseq.txt").c_str(), L"wb", _SH_DENYNO);
	if (file == nullptr)
		return;
	const uint32_t count = std::min(g_seq_count.load(), SEQ_MOST);
	fprintf(file, "%u steps; the frame without the HUD is %llX, the HUD's layer %llX\n", count, g_scene_now.load(), g_ui_layer_now.load());
	for (uint32_t i = 0; i < count; i++)
	{
		const SeqEvent &e = g_seq[i];
		fprintf(file, "%5u t%-6u L%012llX ", i, e.thread, e.list);
		switch (e.type)
		{
		case 1: fprintf(file, "move %llX (format %llu) from 0x%llX to 0x%llX\n", e.a, e.d, e.b, e.c); break;
		case 2: fprintf(file, "draw into %llX (format %llu, %llu targets%s) pipeline %llX kind %llu, %llu x %llu\n", e.a, e.d & 0xFFFF, (e.d >> 16) & 0xFF,
			(e.d >> 24) != 0 ? ", in a pass" : "", e.b, e.c >> 60, (e.c >> 24) & 0xFFFFFFFFFull, e.c & 0xFFFFFF); break;
		case 3: fprintf(file, "dispatch %llu x %llu x %llu pipeline %llX\n", e.b, e.c, e.d, e.a); break;
		case 4: fprintf(file, "copy %llX (format %llu) to %llX (format %llu)\n", e.a, e.c, e.b, e.d); break;
		case 5: fprintf(file, "EXECUTE on queue %llX\n", e.a); break;
		case 6: fprintf(file, "TAG the frame without the HUD: %llX\n", e.a); break;
		case 7: fprintf(file, "PRESENT\n"); break;
		case 8: fprintf(file, "clear %llX (format %llu) to %llu, alpha %llu\n", e.a, e.d, e.b & 0xFF, e.b >> 8); break;
		case 9: fprintf(file, "reset\n"); break;
		case 11: fprintf(file, "target %llX: %llux%llu, %llu layers, %llu levels, format %llu; the view: layer %llu, level %llu, format %llu\n", e.a, e.b >> 32,
			e.b & 0xFFFFFFFFu, e.c >> 48, (e.c >> 32) & 0xFFFF, e.c & 0xFFFFFFFFu, e.d >> 32, (e.d >> 16) & 0xFFFF, e.d & 0xFFFF); break;
		case 10: fprintf(file, "indirect, type %llu (1 draw, 2 indexed, 3 dispatch, 0 not known): last compute pipeline %llX, last graphics pipeline %llX\n", e.c, e.a, e.b); break;
		}
	}
	fclose(file);
	// The compute shaders seen at work, each to a file of its own.
	int shaders = 0;
	CreateDirectoryW(beside(L"framewarp-shaders").c_str(), nullptr);
	std::unordered_set<uint64_t> seen;
	for (uint32_t i = 0; i < count; i++)
		if ((g_seq[i].type == 3 || g_seq[i].type == 10) && seen.insert(g_seq[i].a).second)
		{
			std::lock_guard<std::mutex> lock(g_seq_code_lock);
			const auto code = g_seq_code.find(g_seq[i].a);
			if (code == g_seq_code.end())
				continue;
			wchar_t name[64];
			swprintf(name, 64, L"framewarp-shaders\\%llX.bin", g_seq[i].a);
			if (FILE *out = _wfsopen(beside(name).c_str(), L"wb", _SH_DENYNO))
			{
				fwrite(code->second.data(), 1, code->second.size(), out);
				fclose(out);
				shaders++;
			}
		}
	say("Frame Warp: %u steps of a few frames are written next to the add-on (framewarp-hudseq.txt), and %d compute shaders seen at work (framewarp-shaders)", count,
		shaders);
}

// --- The game's calls into Streamline ---------------------------------------

using SetConstants = uint32_t(const sl::Constants &, const sl::FrameToken &, const sl::ViewportHandle &);
using SetTag = uint32_t(const sl::ViewportHandle &, const sl::ResourceTag *, uint32_t, void *);
using EvaluateFeature = uint32_t(uint32_t, const sl::FrameToken &, const sl::BaseStructure **, uint32_t, void *);
using GetFeatureFunction = uint32_t(uint32_t, const char *, void *&);
using SetMarker = uint32_t(uint32_t, const sl::FrameToken &);
using ReflexSleep = uint32_t(const sl::FrameToken &);
static std::atomic<ReflexSleep *> g_reflex_sleep{nullptr};
using GetRawInputDataFn = UINT WINAPI(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT WINAPI(PRAWINPUT, PUINT, UINT);

static SetConstants *g_set_constants = nullptr;
static SetTag *g_set_tag = nullptr;
static EvaluateFeature *g_evaluate_feature = nullptr;
static GetFeatureFunction *g_get_feature_function = nullptr;
static SetMarker *g_reflex_set_marker = nullptr, *g_pcl_set_marker = nullptr;
static GetRawInputDataFn *g_get_raw_input_data = nullptr;
static GetRawInputBufferFn *g_get_raw_input_buffer = nullptr;

static std::atomic<uint32_t> g_presenting{0xFFFFFFFFu};
static std::atomic<uint64_t> g_cameras{0};

// --- Drawing ahead -----------------------------------------------------------

// NVIDIA's part: a frame drawn with the camera where it is foretold to be,
// by the speed it had (slReflexGetPredictedCameraData: the turn since the
// frame before, made once more), so that the warp has less to make up.
// Ours: where that is put into a game that does not ask for it, how far
// ahead (NVIDIA's goes one frame ahead; here it is a share of the time from
// the camera's hand-over to the card's warp of its frame, as measured, from
// framewarp-ahead.txt: 1 is all of it, 0 none), and what the camera is
// foretold from: the mouse itself and not the camera's turn (see
// on_set_frame_camera).
//
// Cyberpunk 2077 (2.x) hands its camera to the frame it is about to draw in
// one function, once a frame, on its main thread: f(frame, camera) copies the
// camera to frame + 0x330; the turn is a quaternion (x, y, z, w) at + 0x10
// of it, the camera's x being its right, y its forward and z its up. That
// copy is turned; the camera it was copied from is the game's own and is left.

static constexpr float AHEAD_DEFAULT = 0.70f, AHEAD_MOST = 2.f;
static constexpr const wchar_t *AHEAD_FILE = L"framewarp-ahead.txt";
static std::atomic<float> g_ahead_share{AHEAD_DEFAULT};
static std::atomic<bool> g_ahead_editing{false};
static std::atomic<uint64_t> g_game_delay_us{0}, g_able_us{0};
// How long it is from the game handing a camera over to the card running the warp of its frame (microseconds,
// smoothed over the frames; 0: not known yet). What a frame is drawn ahead by.
static std::atomic<uint64_t> g_reach_us{0};
// The mouse's speed, for drawing ahead, is taken over its reports of about this long before its newest.
static const uint64_t AHEAD_WINDOW_US = 5000;
using SetFrameCamera = void *(void *, void *);
static SetFrameCamera *g_set_frame_camera = nullptr;

// Each camera handed over: as it is drawn, and how far that is ahead of the game's own. (Under g_lock.)
struct Handed
{
	views::Pose profile = {};
	Axes drawn = {};
	double lead[2] = {};
	// The stick's turn, summed up to this camera (see "The stick").
	double stick[2] = {};
	// The game's own turn (x, y, z, w), before it was drawn ahead.
	double own[4] = {};
	// Where it stands in the game's world.
	double pos[3] = {};
	// When it was handed over.
	uint64_t us = 0;
};
static Handed g_handed[16];
static uint64_t g_handed_count = 0;
// Movement in the warp. NVIDIA's plugin's way: a frame is warped to the camera the game has made for its next frame,
// as it is, with nothing guessed ahead. So here: the camera is put where the newest camera the game has handed over
// stands (a frame or two on from the frame's own). The newest one, which it is (counted from 1), when it came and
// when a camera last stood somewhere else than the one before it. (A lock of its own, taken last.)
struct Next
{
	uint64_t serial = 0, us = 0, stepped_us = 0;
	double pos[3] = {};
};
static Next g_next;
static std::mutex g_next_lock;
// How well the cameras handed over agree with the place Streamline is told for the same frames. (Under g_lock.)
struct Stood
{
	uint64_t found = 0, lost = 0;
	double sum = 0, most = 0;
};
static Stood g_stood;
struct Ahead
{
	uint64_t handed = 0, turned = 0, alone = 0, found = 0, lost = 0;
	double sum = 0, most = 0;
};
static Ahead g_ahead;

static void spun(const double q[4], const double v[3], double out[3])
{
	const double t[3] = {2 * (q[1] * v[2] - q[2] * v[1]), 2 * (q[2] * v[0] - q[0] * v[2]), 2 * (q[0] * v[1] - q[1] * v[0])};
	out[0] = v[0] + q[3] * t[0] + (q[1] * t[2] - q[2] * t[1]);
	out[1] = v[1] + q[3] * t[1] + (q[2] * t[0] - q[0] * t[2]);
	out[2] = v[2] + q[3] * t[2] + (q[0] * t[1] - q[1] * t[0]);
}
static Axes axes_of(const double q[4])
{
	const double x[3] = {1, 0, 0}, y[3] = {0, 1, 0}, z[3] = {0, 0, 1};
	double right[3], fwd[3], up[3];
	spun(q, x, right);
	spun(q, y, fwd);
	spun(q, z, up);
	return {{right[0], right[1], right[2]}, {up[0], up[1], up[2]}, {fwd[0], fwd[1], fwd[2]}};
}
// a * b
static void times(const double a[4], const double b[4], double out[4])
{
	out[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
	out[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
	out[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
	out[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

// --- The game's own look code (Cyberpunk 2077) --------------------------------

// Cyberpunk 2077 (2.x) works out how far the player's view is to turn in one function, each time it brings its
// first-person camera up to date: f(self, out, step, zoom, something, actions). `actions` is the list of what the
// input did since the last time: 0x30 bytes each, a name's hash (FNV-1a 64 of its text) and at + 0xC how much; a
// pointer to them at + 8 of the list and their number at + 0x14. The function looks up CameraMouseX and CameraMouseY
// (the mouse) and CameraX and CameraY (the stick), sets them against the sensitivities and the weapon's zoom, and
// writes the turn to `out`: three floats, a roll that is always 0, the pitch and the heading, in degrees.
// (Found in the program's file and read there.)
// Heard in play (two minutes on foot, 13,000 runs): it runs once before each hand-over of the camera, on another
// thread; the mouse it is told is the very counts the game had read since its run before (x as it is, y the other way
// round), in every run; a count turned the view by 0.03 degrees, and by 0.03 / zoom with a weapon's sights up; and the
// camera then handed over had turned by what it wrote (0.00 to 0.01 degrees off on average, of 0.4 to 2.3).
// With no run before a hand-over (a menu that stops the game), or with counts read that it was not handed (a
// pointer on the screen), the mouse is not turning the view. Nor with two runs before one hand-over: seen in one of
// the game's full-screen menus, where it ran in pairs some 60 times a second, most hand-overs having none (what
// those pairs are is not known yet; they are counted for the log). In play there was never anything but one.
// Not covered yet: in a car the look code runs and is handed the mouse as on foot, but the camera handed over was
// 0.3 to 2.6 degrees a frame off from what it wrote (the car's own turning, and the view's limit to either side,
// which is the caller's and not hooked). The warp there goes by the look code all the same.
// So with this function in the program, what the mouse turns and how far a count turns it are taken from it, at
// each hand-over, and not worked out from the camera (g_axis is filled from here; `measured` only counts).
using LookTurn = void *(void *, float *, float *, float *, void *, void *);
static LookTurn *g_look_turn = nullptr;
static std::atomic<DWORD> g_camera_thread{0};
struct Looked
{
	// Since the camera was last handed over: how often the look code ran and the turn it wrote (degrees: the
	// heading, the pitch). And the same for the hand-over before.
	int calls = 0, calls_before = 0;
	double turn[2] = {}, turn_before[2] = {};
	// The counts of the reports the game had read at the last run, and which report was its newest.
	int64_t read[2] = {};
	bool read_known = false;
	uint64_t took = 0;
	// The game hands the mouse to the look code: the last run before which it had read counts was told those.
	bool turns = false;
	// Radians of heading and of pitch for a count of the mouse's x and y, as the look code last turned them (runs
	// without the stick), and the zoom it did so at; the zoom at the last run.
	bool rate_known[2] = {};
	double rate[2] = {}, zoom_at[2] = {}, zoom = 0;
	// Counted for the log: runs before which the game had read counts; of them, the look code was not handed them;
	// runs with the mouse's actions in the list at all, and of those not handed their counts; hand-overs at which
	// the mouse turned the view; and at which the game had read further than at the look code's run (by how much).
	uint64_t judged = 0, kept = 0, listed = 0, kept_listed = 0, turning = 0, read_on = 0;
	double read_on_counts = 0;
	// Whose runs they were (the function's first argument), the first of this hand-over's, and its step (seconds).
	void *self[4] = {}, *self_first = nullptr;
	uint64_t self_runs[4] = {}, self_differed = 0, more_turned = 0;
	double step_least = 0, step_most = 0;
	// Counted for the log. The runs: all, by where they were called from, not on the camera's thread, with the stick.
	uint64_t runs = 0, other_thread = 0, stick = 0;
	uintptr_t from[4] = {};
	uint64_t from_runs[4] = {};
	// Each axis of the mouse (x, y): runs it moved in; of them, the look code told the very counts the game had
	// read since the run before, or those the other way round; and both summed.
	uint64_t moved[2] = {}, same[2] = {}, flipped[2] = {};
	double said_sum[2] = {}, read_sum[2] = {};
	// Degrees of turn for one of what the mouse was said to have done (runs without the stick).
	uint64_t rated[2] = {};
	double rate_least[2] = {}, rate_most[2] = {};
	double zoom_least = 0, zoom_most = 0;
	// The hand-overs: all; with no run since the one before, with one, with more; the camera turned with no run.
	uint64_t handed = 0, none = 0, once = 0, more = 0, turned_without = 0;
	// Hand-overs the mouse moved before: the camera's own turn, and how far it is from the look code's: with the
	// same sign, with the other, and both again for the look code's turn of the hand-over before.
	uint64_t fits = 0;
	double camera_sum[2] = {}, off[2][4] = {};
};
static Looked g_looked;
// (Taken last, after g_lock where both are held.)
static std::mutex g_looked_lock;

// --- The stick -----------------------------------------------------------------
// A pad's stick does not say where the view points but how fast it turns, and that changes slowly: the game's own
// camera can be carried on from its newest turn. (The add-on's own step. Tried on a record of play with an Xbox
// pad, 78 seconds at 70 frames a second, 2,600 frames with the stick out, against where the game's camera then
// was when each frame came to the screen, 22 ms after its hand-over: a frame shown as it is was 2.88 degrees
// behind sideways on average; drawn ahead by the speed the look code had just turned it at, 0.60; warped to the
// newest camera handed over, carried on at its speed, 0.19.)
// So the look code's turn, whenever it is told the stick is out, is summed (radians: heading, pitch), and with
// each camera handed over the sum that is in it is kept, with when, and the speed it was then turned at. A frame
// is drawn ahead by that speed over the time to its warp; and the warp turns it by what the sum has grown by
// since its camera, the newest sum carried on at its speed to now (40 ms at most: the game may have stopped).
// Nothing of the pad itself is read for this: the game reads it 60 times a second and what it then makes of it
// (its curve, its run-up, its help with aiming) is all in the look code's turn. So the picture is where the
// game's camera is now, and not yet where the stick is now: that is at most one of the game's reads newer.
struct StickAt
{
	uint64_t us = 0;
	double sum[2] = {}, speed[2] = {};
};
static StickAt g_stick[32];
static uint64_t g_stick_count = 0;
// (Taken last, and alone.)
static std::mutex g_stick_lock;
// Since the camera was last handed over: the stick's part of the look code's turn, and its speed at the last run
// (radians a second). (Under g_looked_lock.)
static double g_stick_pending[2] = {}, g_stick_speed[2] = {};
static std::atomic<bool> g_stick_on{true};
// When the stick last turned the view; and for the log.
static std::atomic<uint64_t> g_stick_us{0}, g_stick_handed{0}, g_stick_ahead{0}, g_stick_warped{0};
static const uint64_t STICK_CARRY_US = 40000;

// The stick's turn summed up to `when`.
static void stick_at(uint64_t when, double out[2])
{
	out[0] = out[1] = 0;
	std::lock_guard<std::mutex> hold(g_stick_lock);
	if (g_stick_count == 0)
		return;
	const StickAt &newest = g_stick[(g_stick_count - 1) % 32];
	if (when >= newest.us)
	{
		const double on = static_cast<double>(std::min(when - newest.us, STICK_CARRY_US)) / 1e6;
		out[0] = newest.sum[0] + newest.speed[0] * on;
		out[1] = newest.sum[1] + newest.speed[1] * on;
		return;
	}
	for (uint64_t n = 1; n < 32 && n < g_stick_count; n++)
	{
		const StickAt &a = g_stick[(g_stick_count - 1 - n) % 32], &b = g_stick[(g_stick_count - n) % 32];
		if (when >= a.us || n + 1 == 32 || n + 1 == g_stick_count)
		{
			const double part = when > a.us && b.us > a.us ? static_cast<double>(when - a.us) / static_cast<double>(b.us - a.us) : 0.0;
			out[0] = a.sum[0] + part * (b.sum[0] - a.sum[0]);
			out[1] = a.sum[1] + part * (b.sum[1] - a.sum[1]);
			return;
		}
	}
	out[0] = newest.sum[0];
	out[1] = newest.sum[1];
}
// The time the warp aims the stick at: now, or with an input delay (and for a picture frame generation shows
// earlier) that long ago; never before `floor_us`, the time the picture's own camera is of.
static uint64_t stick_aim_us(uint64_t now, uint64_t further_us, uint64_t floor_us)
{
	const uint64_t delay = static_cast<uint64_t>(std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST)) * 1000 + further_us;
	return std::max(now > delay ? now - delay : now, floor_us);
}

static void *on_look_turn(void *self, float *out, float *step, float *zoom, void *something, void *actions)
{
	void *const result = g_look_turn(self, out, step, zoom, something, actions);
	const uintptr_t from = reinterpret_cast<uintptr_t>(_ReturnAddress()) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
	// What the input did, as the function was told it: the mouse (x, y) and the stick (x, y).
	static const uint64_t names[4] = {0xCEA226A8E3DE8737ull, 0xCEA225A8E3DE8584ull, 0x88360689A2878182ull, 0x88360789A2878335ull};
	double said[4] = {};
	bool listed = false;
	if (actions != nullptr)
	{
		const uint8_t *at = nullptr;
		uint32_t count = 0;
		memcpy(&at, static_cast<const uint8_t *>(actions) + 8, sizeof(at));
		memcpy(&count, static_cast<const uint8_t *>(actions) + 0x14, sizeof(count));
		for (uint32_t i = 0; at != nullptr && i < count && i < 1024; i++, at += 0x30)
		{
			uint64_t name;
			float value;
			memcpy(&name, at, sizeof(name));
			memcpy(&value, at + 0xC, sizeof(value));
			for (int n = 0; n < 4; n++)
				if (name == names[n])
				{
					said[n] = value;
					listed = listed || n < 2;
				}
		}
	}
	const double turn[2] = {out[2], out[1]}, zoomed = zoom != nullptr ? *zoom : 0.0;
	const uint64_t took = g_game_took.load(std::memory_order_acquire);
	int64_t read[2] = {};
	EnterCriticalSection(&g_lock);
	if (took != 0)
	{
		read[0] = g_arrived[took % ARRIVED].sum_x;
		read[1] = g_arrived[took % ARRIVED].sum_y;
	}
	LeaveCriticalSection(&g_lock);
	const DWORD thread = GetCurrentThreadId(), camera_thread = g_camera_thread.load(std::memory_order_relaxed);
	rec("L,%llu,%.6f,%.6f,%.3f,%.3f,%.3f,%.3f,%.4f,%.5f,%llu,%lu,%llX\n", now_us(), turn[0], turn[1], said[0], said[1], said[2], said[3], zoomed,
		step != nullptr ? static_cast<double>(step[0]) : 0.0, took, thread, static_cast<unsigned long long>(from));
	std::lock_guard<std::mutex> hold(g_looked_lock);
	Looked &l = g_looked;
	{
		// What the mouse did as the add-on counts it, against what the game had read since the run before. (Not
		// judged on the first run after a rest: the game read a menu's counts meanwhile.)
		const bool went_on = l.read_known && l.calls + l.calls_before != 0, sticked = said[2] != 0 || said[3] != 0;
		const double mine[2] = {said[0], -said[1]};
		const double counts[2] = {went_on ? static_cast<double>(read[0] - l.read[0]) : 0.0, went_on ? static_cast<double>(read[1] - l.read[1]) : 0.0};
		l.listed += listed ? 1 : 0;
		if (counts[0] != 0 || counts[1] != 0)
		{
			l.turns = std::fabs(mine[0] - counts[0]) < 0.01 && std::fabs(mine[1] - counts[1]) < 0.01;
			l.judged++;
			l.kept += l.turns ? 0 : 1;
			l.kept_listed += !l.turns && listed ? 1 : 0;
			for (int i = 0; i < 2 && l.turns && !sticked; i++)
				if (counts[i] != 0)
				{
					l.rate[i] = 0.017453292519943295 * turn[i] / counts[i];
					l.zoom_at[i] = zoomed;
					l.rate_known[i] = true;
				}
		}
		// The stick's part of the turn, and how fast that is (see "The stick").
		if (sticked)
		{
			const double stepped = step != nullptr ? step[0] : 0.0;
			for (int i = 0; i < 2; i++)
			{
				const double part = 0.017453292519943295 * turn[i] - (counts[i] != 0 && l.turns && l.rate_known[i] ? l.rate[i] * counts[i] : 0.0);
				g_stick_pending[i] += part;
				g_stick_speed[i] = stepped > 1e-4 ? part / stepped : 0.0;
			}
		}
		else
			g_stick_speed[0] = g_stick_speed[1] = 0;
		l.zoom = zoomed;
		l.took = took;
		for (int n = 0; n < 4; n++)
			if (l.self[n] == self || l.self[n] == nullptr)
			{
				l.self[n] = self;
				l.self_runs[n]++;
				break;
			}
		if (l.calls == 0)
			l.self_first = self;
		l.self_differed += l.calls != 0 && l.self_first != self ? 1 : 0;
		const double stepped = step != nullptr ? step[0] : 0.0;
		if (l.runs == 0)
			l.step_least = l.step_most = stepped;
		l.step_least = std::min(l.step_least, stepped);
		l.step_most = std::max(l.step_most, stepped);
	}
	l.calls++;
	l.runs++;
	l.other_thread += camera_thread != 0 && camera_thread != thread ? 1 : 0;
	const bool stick = said[2] != 0 || said[3] != 0;
	l.stick += stick ? 1 : 0;
	for (int n = 0; n < 4; n++)
		if (l.from[n] == from || l.from[n] == 0)
		{
			l.from[n] = from;
			l.from_runs[n]++;
			break;
		}
	if (l.zoom_least == 0 && l.zoom_most == 0)
		l.zoom_least = l.zoom_most = zoomed;
	l.zoom_least = std::min(l.zoom_least, zoomed);
	l.zoom_most = std::max(l.zoom_most, zoomed);
	for (int i = 0; i < 2; i++)
	{
		l.turn[i] += turn[i];
		const double counts = l.read_known ? static_cast<double>(read[i] - l.read[i]) : 0.0;
		if (l.read_known && (said[i] != 0 || counts != 0))
		{
			l.moved[i]++;
			l.same[i] += std::fabs(said[i] - counts) < 0.01 ? 1 : 0;
			l.flipped[i] += std::fabs(said[i] + counts) < 0.01 ? 1 : 0;
			l.said_sum[i] += std::fabs(said[i]);
			l.read_sum[i] += std::fabs(counts);
		}
		if (!stick && std::fabs(said[i]) >= 1)
		{
			const double rate = turn[i] / said[i];
			if (l.rated[i]++ == 0)
				l.rate_least[i] = l.rate_most[i] = rate;
			l.rate_least[i] = std::min(l.rate_least[i], rate);
			l.rate_most[i] = std::max(l.rate_most[i], rate);
		}
		l.read[i] = read[i];
	}
	l.read_known = true;
	return result;
}

static bool divert(uint8_t *, size_t, void *, void **);
#include "native_cameras.h"

static void *on_set_frame_camera(void *frame, void *camera)
{
	void *const result = g_set_frame_camera(frame, camera);
	float *const stored = reinterpret_cast<float *>(static_cast<uint8_t *>(frame) + 0x340);
	const double q[4] = {stored[0], stored[1], stored[2], stored[3]};
	const double length = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
	if (!(std::fabs(length - 1) < 0.01))
		return result;
	const uint64_t now = now_us();
	const Axes own = axes_of(q);
	const double steepest = 1.4, heading = heading_of(own.fwd), pitch = pitch_of(own.fwd);
	// (Not while it leans or looks straight up or down: the heading and the pitch are not the whole of it then.)
	const bool level = std::fabs(own.right.z) < 0.02 && std::fabs(pitch) < steepest;
	// The game's own camera at the hand-over before (this thread's alone).
	static double last_heading = 0, last_pitch = 0;
	static uint64_t last_us = 0;
	static bool last_level = false;
	auto eye = static_cast<uint8_t *>(frame)+0x330;
	views::Pose profile = views::resolve(own,eye,now);
	const auto previous_mode = views::active.exchange(profile.mode);
	if (previous_mode != profile.mode)
	{
		last_level = false;
		say("Frame Warp: camera %s, Draw Ahead %.2f",views::names[profile.mode],g_ahead_share.load());
	}
	const double share = profile.pause() ? 0 : g_ahead_share.load(), delay = static_cast<double>(g_reach_us.load(std::memory_order_relaxed));
	const double dt = static_cast<double>(now - last_us);
	double lead[2] = {}, stick_did[2] = {}, stick_speed[2] = {};
	EnterCriticalSection(&g_lock);
	g_camera_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
	if (g_look_hooked)
	{
		std::lock_guard<std::mutex> hold(g_looked_lock);
		Looked &l = g_looked;
		l.handed++;
		(l.calls == 0 ? l.none : l.calls == 1 ? l.once : l.more)++;
		// The stick's turn that is in this camera, and the speed it was turned at (only with one run of the look
		// code before the hand-over, as for the mouse).
		for (int i = 0; i < 2; i++)
		{
			stick_did[i] = l.calls == 1 ? g_stick_pending[i] : 0.0;
			stick_speed[i] = l.calls == 1 ? g_stick_speed[i] : 0.0;
			g_stick_pending[i] = 0;
		}
		const double did[2] = {wrapped(heading - last_heading), pitch - last_pitch}, radians = 0.017453292519943295;
		if (level && last_level && last_us != 0)
		{
			const bool mouse = l.turn[0] != 0 || l.turn[1] != 0 || l.turn_before[0] != 0 || l.turn_before[1] != 0;
			if (l.calls == 0 && l.calls_before == 0)
				l.turned_without += std::fabs(did[0]) > 2e-4 || std::fabs(did[1]) > 2e-4 ? 1 : 0;
			else if (l.calls != 0 && l.calls_before != 0 && mouse)
			{
				l.fits++;
				for (int i = 0; i < 2; i++)
				{
					l.camera_sum[i] += std::fabs(did[i]);
					l.off[i][0] += std::fabs(did[i] - radians * l.turn[i]);
					l.off[i][1] += std::fabs(did[i] + radians * l.turn[i]);
					l.off[i][2] += std::fabs(did[i] - radians * l.turn_before[i]);
					l.off[i][3] += std::fabs(did[i] + radians * l.turn_before[i]);
				}
			}
		}
		// What the mouse turns, for the drawing ahead below and for the warp: both axes while the look code runs and
		// is handed the mouse, each by what a count last turned it. (With a weapon's sights up the look code
		// divides by the zoom: so here, when the zoom has changed since.)
		for (int i = 0; i < 2; i++)
		{
			const bool zooms = l.rate_known[i] && l.zoom_at[i] > 1 && l.zoom > 1 && l.calls != 0;
			g_axis[i].known = l.rate_known[i];
			g_axis[i].per_count = l.rate_known[i] ? l.rate[i] * (zooms ? l.zoom_at[i] / l.zoom : 1.0) : 0.0;
			g_axis[i].trust = l.calls == 1 && l.turns && l.rate_known[i] ? TRUST_MOST : 0;
		}
		l.turning += l.calls == 1 && l.turns ? 1 : 0;
		l.more_turned += l.calls > 1 && (std::fabs(did[0]) > 2e-4 || std::fabs(did[1]) > 2e-4) ? 1 : 0;
		if (const uint64_t took_now = g_game_took.load(std::memory_order_acquire); l.calls != 0 && took_now != l.took && took_now != 0 && l.took != 0)
		{
			l.read_on++;
			l.read_on_counts += std::fabs(static_cast<double>(g_arrived[took_now % ARRIVED].sum_x - g_arrived[l.took % ARRIVED].sum_x)) +
				std::fabs(static_cast<double>(g_arrived[took_now % ARRIVED].sum_y - g_arrived[l.took % ARRIVED].sum_y));
		}
		l.calls_before = l.calls;
		l.calls = 0;
		for (int i = 0; i < 2; i++)
		{
			l.turn_before[i] = l.turn[i];
			l.turn[i] = 0;
		}
	}
	// Only while the warp is at work and knows where the mouse points: it has to make up for what is done here.
	// Each axis on its own, as the warp takes them. (Both had to be trusted once. But the game sways the camera as
	// the player walks, about twice a second, and the pitch is not trusted while it does; in a record of play that
	// stopped the drawing ahead sideways too, where nine tenths of the turning is, on a fifth of the frames.)
	const bool told[2] = {g_axis[0].known && g_axis[0].trust >= TRUST_ON, g_axis[1].known && g_axis[1].trust >= TRUST_ON};
	const uint64_t took = g_game_took.load(std::memory_order_acquire), newest = g_arrived_count.load(std::memory_order_acquire);
	if (share > 0 && level && last_level && (told[0] || told[1]) && g_on.load() && !g_gave_up.load() && now - g_able_us.load(std::memory_order_relaxed) < 250000 &&
		delay >= 1000 && delay <= 100000 && newest >= took && newest - took < ARRIVED - 2)
	{
		// Where the mouse will point when the card runs the warp of this frame, as far as can be told now, from the
		// mouse itself. The camera is the game's as of the newest report it has read. Past that there are the reports
		// that have come since, which are known; and the time from now to the warp, in which the mouse is taken to
		// keep the speed it had over the last few milliseconds. (The window and the share that leave the least to
		// warp were found by trying them on a record of play: see rec. Before, the guess was NVIDIA's way, the
		// camera's own turn over the frame before, stretched forward, which left near twice as much.)
		// (With an input delay the warp aims that much earlier: so much less far ahead, or where the mouse pointed
		// that long ago, which is known.)
		const double ahead_us = share * delay - 1000.0 * std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST), most = 0.35;
		const Arrived &read = g_arrived[took % ARRIVED];
		double counts[2] = {};
		if (ahead_us >= 0)
		{
			// The speed: the counts between the newest report and the one about the window before it, over the time
			// between those two. None once the newest is older than the window, or than one and a half times the gap
			// before it: the mouse has stopped. (By the reports' own times and not a fixed window from now: a mouse
			// that reports every 8 ms has no report or one in 5 ms, and the guess then jumps from frame to frame. On
			// the record thinned to such a mouse this left 37% to the warp where the fixed window left 65%; with a
			// report every millisecond the two are the same.)
			const Arrived &latest = g_arrived[newest % ARRIVED];
			double speed[2] = {};
			if (newest > 0)
			{
				const uint64_t gap = latest.us - std::min(latest.us, g_arrived[(newest - 1) % ARRIVED].us);
				const uint64_t hold = gap < 25000 ? std::max(AHEAD_WINDOW_US, gap + gap / 2) : AHEAD_WINDOW_US;
				if (now <= latest.us || now - latest.us <= hold)
				{
					uint64_t from = newest;
					for (int steps = 0; from > 0 && steps < 2048 && g_arrived[from % ARRIVED].us + (AHEAD_WINDOW_US - 500) > latest.us; steps++)
						from--;
					uint64_t span = latest.us - std::min(latest.us, g_arrived[from % ARRIVED].us);
					// (The first report after a rest: its own counts, over the window.)
					if (from >= newest || span == 0 || span > 4 * AHEAD_WINDOW_US)
					{
						from = newest - 1;
						span = AHEAD_WINDOW_US;
					}
					const Arrived &then = g_arrived[from % ARRIVED];
					speed[0] = static_cast<double>(latest.sum_x - then.sum_x) / static_cast<double>(span);
					speed[1] = static_cast<double>(latest.sum_y - then.sum_y) / static_cast<double>(span);
				}
			}
			counts[0] = static_cast<double>(latest.sum_x - read.sum_x) + speed[0] * ahead_us;
			counts[1] = static_cast<double>(latest.sum_y - read.sum_y) + speed[1] * ahead_us;
		}
		else
		{
			uint64_t report = newest;
			for (int steps = 0; report > took && steps < 8192 && static_cast<double>(g_arrived[report % ARRIVED].us) - ahead_us > static_cast<double>(now); steps++)
				report--;
			counts[0] = static_cast<double>(g_arrived[report % ARRIVED].sum_x - read.sum_x);
			counts[1] = static_cast<double>(g_arrived[report % ARRIVED].sum_y - read.sum_y);
		}
		lead[0] = told[0] ? std::clamp(g_axis[0].per_count * counts[0], -most, most) : 0.0;
		lead[1] = told[1] ? std::clamp(g_axis[1].per_count * counts[1], -most, most) : 0.0;
		lead[1] = std::clamp(pitch + lead[1], -steepest, steepest) - pitch;
		if (std::fabs(lead[0]) < 1e-6 && std::fabs(lead[1]) < 1e-6)
			lead[0] = lead[1] = 0;
	}
	// The stick (see "The stick"): the frame is drawn as far on as the stick turns the view in the time to its warp,
	// at the speed the look code has just turned it at. By the share the mouse is drawn ahead by (the menu's Draw
	// ahead). (On the record of play, in a steady fast turn: 0.20 degrees were left to the warp at the whole of
	// that time, 1.76 at 0.7 of it, 0.61 at 1.1. But the whole way was tried in play on 2026-12-12 and the player
	// would sooner have a strip at the edge all through a held turn than the jolt when the stick is let go, when
	// the frames already drawn too far on are turned back: so it is theirs to set, as for the mouse.)
	double stick_sum[2] = {};
	{
		const bool live = stick_speed[0] != 0 || stick_speed[1] != 0;
		if (live || stick_did[0] != 0 || stick_did[1] != 0)
		{
			g_stick_us.store(now, std::memory_order_relaxed);
			g_stick_handed.fetch_add(1, std::memory_order_relaxed);
		}
		if (live && g_stick_on.load(std::memory_order_relaxed) && share > 0 && level && last_level && g_on.load() && !g_gave_up.load() &&
			now - g_able_us.load(std::memory_order_relaxed) < 250000 && delay >= 1000 && delay <= 100000)
		{
			const double ahead_s = std::max(0.0, share * delay - 1000.0 * std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST)) / 1e6;
			// (Up to half a radian: a fast spin turns the view further in that time than the mouse's most.)
			lead[0] = std::clamp(lead[0] + stick_speed[0] * ahead_s, -0.5, 0.5);
			lead[1] = std::clamp(lead[1] + stick_speed[1] * ahead_s, -0.5, 0.5);
			lead[1] = std::clamp(pitch + lead[1], -steepest, steepest) - pitch;
			if (std::fabs(lead[0]) < 1e-6 && std::fabs(lead[1]) < 1e-6)
				lead[0] = lead[1] = 0;
			else
				g_stick_ahead.fetch_add(1, std::memory_order_relaxed);
		}
		std::lock_guard<std::mutex> hold(g_stick_lock);
		const StickAt &last = g_stick[(g_stick_count + 31) % 32];
		StickAt next;
		next.us = now;
		for (int i = 0; i < 2; i++)
		{
			next.sum[i] = last.sum[i] + stick_did[i];
			next.speed[i] = stick_speed[i];
			stick_sum[i] = next.sum[i];
		}
		g_stick[g_stick_count++ % 32] = next;
	}
	// Move the render copy and rotate it as a unit. Never change simulation state.
	if (profile.valid && (lead[0] || lead[1]))
	{
		int32_t xyz[3];
		memcpy(xyz,eye,sizeof(xyz));
		if (views::translate(profile,own,turned(own,lead[0],lead[1]),xyz))
			memcpy(eye,xyz,sizeof(xyz));
		else
		{
			profile.valid = false;
			lead[0] = lead[1] = 0;
		}
	}
	views::usable.store(!profile.pause());
	if (profile.mode != views::First)
		rec("V,%llu,%llu,%u,%d,%.6f,%.6f,%.6f,%.2f\n",now,g_handed_count+1,unsigned(profile.mode),int(profile.valid),profile.arm.x,profile.arm.y,profile.arm.z,share);
	rec("C,%llu,%llu,%.7f,%.7f,%.7f,%.7f,%.0f,%.0f,%llu,%llu,%.2f,%d,%.6f,%.6f\n", now, g_handed_count + 1, heading, pitch, lead[0], lead[1], delay, dt, newest, took, share,
		level && last_level ? (told[0] ? 1 : 0) + (told[1] ? 2 : 0) : 0, stick_speed[0], stick_speed[1]);
	Handed &handed = g_handed[g_handed_count++ % 16];
	handed.profile = profile;
	handed.drawn = own;
	memcpy(handed.own, q, sizeof(handed.own));
	handed.us = now;
	handed.lead[0] = lead[0];
	handed.lead[1] = lead[1];
	handed.stick[0] = stick_sum[0];
	handed.stick[1] = stick_sum[1];
	// Where the camera stands: before its turn, three whole numbers of 1/131072 of a metre.
	int32_t whole[3];
	memcpy(whole, static_cast<uint8_t *>(frame) + 0x330, sizeof(whole));
	for (int i = 0; i < 3; i++)
		handed.pos[i] = whole[i] / 131072.0;
	{
		std::lock_guard<std::mutex> hold(g_next_lock);
		double step[3];
		if (profile.mode == views::First && previous_mode == views::First && g_next.serial != 0 && stepped(g_next.pos, handed.pos, step))
			g_next.stepped_us = now;
		g_next.serial = profile.mode == views::First ? g_handed_count : 0;
		if (!g_next.serial) g_next.stepped_us = 0;
		g_next.us = now;
		memcpy(g_next.pos, handed.pos, sizeof(g_next.pos));
	}
	g_ahead.handed++;
	if (lead[0] != 0 || lead[1] != 0)
	{
		// About the world's up by the heading, about the camera's own right by the pitch (as `turned` does).
		const double about_up[4] = {0, 0, std::sin(lead[0] / 2), std::cos(lead[0] / 2)}, about_right[4] = {std::sin(lead[1] / 2), 0, 0, std::cos(lead[1] / 2)};
		double half[4], whole[4];
		times(about_up, q, half);
		times(half, about_right, whole);
		for (int i = 0; i < 4; i++)
			stored[i] = static_cast<float>(whole[i]);
		const double written[4] = {stored[0], stored[1], stored[2], stored[3]};
		handed.drawn = axes_of(written);
		const double by = between(own.fwd, handed.drawn.fwd);
		g_ahead.turned++;
		g_ahead.alone += told[0] != told[1] ? 1 : 0;
		g_ahead.sum += by;
		g_ahead.most = std::max(g_ahead.most, by);
	}
	LeaveCriticalSection(&g_lock);
	last_heading = heading;
	last_pitch = pitch;
	last_us = now;
	last_level = level;
	return result;
}

// --- The cameras of the game's rendering planes (Cyberpunk 2077) ---------------

// Cyberpunk 2077 draws what it shows in planes (ERenderingPlane: 0 the scene, 1 the background, 2 the weapon: the gun
// and the arms), and its renderer keeps a camera for each: at frame + 224, 992 bytes each, four of them, made once a
// frame in one function, f(something, something, frame). The scene's is made from the camera handed over, and the
// others are copies of it, each with its plane's own field of view and near and far planes put over. A pass that
// draws the weapon plane takes camera 2, the others camera 0. In a camera the turn (x, y, z, w) is at + 0x10, the
// field of view at + 32, the picture's width over its height at + 40, the zoom at + 44, the near and far planes at
// + 64 and + 68; another of the game's functions, f(camera), works
// out all its matrices again from those. At the start of the next frame the same maker keeps each plane's camera
// as that plane's camera of the frame before, which the motion vectors go by. (All read in the program's file.)
//
// The game places the gun and the arms in the world from its own camera. A frame drawn ahead has a camera turned
// on from that, so the gun is drawn pushed the other way, by as much as the frame is drawn ahead, which changes
// with every frame: it shakes while the view turns. So here the weapon plane's camera gets the game's own turn
// back, and the gun is drawn where the game put it on the screen, as it is without drawing ahead. The world is
// still drawn ahead, and the warp still leaves the gun where it is drawn. (THE FINALS has its gun fixed to the
// camera it draws ahead with, which comes to the same picture.)
using PlaneCameras = void *(void *, void *, void *);
static PlaneCameras *g_plane_cameras = nullptr;
static bool g_planes_hooked = false;
// The game's own: all of a camera's matrices again, from its turn, its place and the rest.
using CameraUpdate = void *(void *);
static CameraUpdate *g_camera_update = nullptr;
// The gun drawn with the game's own camera in a frame drawn ahead (the menu's switch).
static std::atomic<bool> g_gun_own{true};
struct Planes
{
	uint64_t calls = 0, other_thread = 0, found = 0, led = 0, lost = 0, own = 0;
	// The weapon plane's camera: given the game's own turn back; left, as it was not the scene's; left, as it has
	// cameras within it (two eyes).
	uint64_t gun = 0, gun_differs = 0, gun_within = 0;
	uint8_t flags[4] = {};
	// The last call's: each plane's turn, field of view, width over height, zoom, near and far planes, and two more
	// numbers; and whether
	// the frame had a camera of its own to go by (frame + 9072).
	float turn[4][4] = {}, fov[4] = {}, nearest[4] = {}, farthest[4] = {}, more[4][4] = {};
	bool other = false;
};
static Planes g_planes;
static std::mutex g_planes_lock;

static void *on_plane_cameras(void *a, void *b, void *frame)
{
	void *const result = g_plane_cameras(a, b, frame);
	if (frame == nullptr)
		return result;
	uint8_t *const at = static_cast<uint8_t *>(frame);
	Planes seen;
	void *other = nullptr;
	memcpy(&other, at + 9072, sizeof(other));
	seen.other = other != nullptr;
	for (int p = 0; p < 4; p++)
	{
		const uint8_t *const camera = at + 224 + 992 * p;
		memcpy(seen.turn[p], camera + 0x10, sizeof(seen.turn[p]));
		memcpy(&seen.fov[p], camera + 32, 4);
		memcpy(&seen.nearest[p], camera + 40, 4);
		memcpy(&seen.farthest[p], camera + 44, 4);
		memcpy(&seen.more[p][0], camera + 64, 8);
		memcpy(&seen.more[p][2], camera + 960, 8);
		seen.flags[p] = camera[921];
	}
	// Which hand-over the scene's camera is: the camera as drawn, or the game's own.
	const double q[4] = {seen.turn[0][0], seen.turn[0][1], seen.turn[0][2], seen.turn[0][3]};
	const Axes axes = axes_of(q);
	const auto apart = [](const Vec3 &a, const Vec3 &b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); };
	int found = 0;
	double own_turn[4] = {};
	EnterCriticalSection(&g_lock);
	for (uint64_t n = 0; found == 0 && n < 16 && n < g_handed_count; n++)
	{
		const Handed &handed = g_handed[(g_handed_count - 1 - n) % 16];
		const bool led = handed.lead[0] != 0 || handed.lead[1] != 0;
		if (apart(handed.drawn.fwd, axes.fwd) < 5e-5 && apart(handed.drawn.right, axes.right) < 5e-5)
		{
			found = led && handed.profile.mode == views::First ? 2 : 1;
			memcpy(own_turn, handed.own, sizeof(own_turn));
		}
		else if (led)
		{
			const Axes own = axes_of(handed.own);
			if (apart(own.fwd, axes.fwd) < 5e-5 && apart(own.right, axes.right) < 5e-5)
				found = 3;
		}
	}
	LeaveCriticalSection(&g_lock);
	// The gun: the weapon plane's camera with the game's own turn, in a frame drawn ahead.
	int gun = 0;
	if (found == 2 && g_camera_update != nullptr && g_gun_own.load(std::memory_order_relaxed))
	{
		uint8_t *const scene = at + 224, *const weapon = at + 224 + 992 * 2;
		if (memcmp(scene + 0x10, weapon + 0x10, 16) != 0)
			gun = 2;
		else if ((weapon[921] & 1) != 0)
			gun = 3;
		else
		{
			const float back[4] = {static_cast<float>(own_turn[0]), static_cast<float>(own_turn[1]), static_cast<float>(own_turn[2]), static_cast<float>(own_turn[3])};
			memcpy(weapon + 0x10, back, sizeof(back));
			g_camera_update(weapon);
			gun = 1;
		}
	}
	const DWORD thread = GetCurrentThreadId(), camera_thread = g_camera_thread.load(std::memory_order_relaxed);
	std::lock_guard<std::mutex> hold(g_planes_lock);
	seen.calls = g_planes.calls + 1;
	seen.other_thread = g_planes.other_thread + (camera_thread != 0 && camera_thread != thread ? 1 : 0);
	seen.found = g_planes.found + (found == 1 || found == 2 ? 1 : 0);
	seen.led = g_planes.led + (found == 2 ? 1 : 0);
	seen.own = g_planes.own + (found == 3 ? 1 : 0);
	seen.lost = g_planes.lost + (found == 0 ? 1 : 0);
	seen.gun = g_planes.gun + (gun == 1 ? 1 : 0);
	seen.gun_differs = g_planes.gun_differs + (gun == 2 ? 1 : 0);
	seen.gun_within = g_planes.gun_within + (gun == 3 ? 1 : 0);
	g_planes = seen;
	return result;
}

// Programs that hook every swap chain of the game to draw on it or to record it take the add-on's own layer for one
// of the game's: they make a D3D11-on-12 device for it (D3D11On12CreateDevice, on the layer's thread, in its present)
// and the game then crashes with a breakpoint in dxgi.dll. Seen with RivaTuner Statistics Server (MSI Afterburner's
// overlay) and with OBS's game capture. With one of them in the program there are no extra frames. (Its name, or null.)
static const char *layer_breaker()
{
	if (GetModuleHandleW(L"RTSSHooks64.dll") != nullptr)
		return "RivaTuner (MSI Afterburner's overlay)";
	if (GetModuleHandleW(L"graphics-hook64.dll") != nullptr)
		return "OBS's game capture";
	return nullptr;
}
// (`settled`: not while the menu's slider is still being dragged; the file and the log once it is let go of.)
static void set_ahead(float share, bool settled = true)
{
	if (!g_set_frame_camera || !std::isfinite(share)) return;
	share = std::round(std::clamp(share,0.f,AHEAD_MOST)*100.f)/100.f;
	g_ahead_editing.store(true);
	g_ahead_share.store(share);
	if (!settled) return;
	bool saved = false;
	if (FILE *file = _wfsopen(beside(AHEAD_FILE).c_str(), L"wb", _SH_DENYNO))
	{
		const int written = fprintf(file,"%.2f",share);
		saved = fclose(file)==0 && written>0;
	}
	g_ahead_editing.store(false);
	say("Frame Warp: Draw Ahead %.2f%s",share,saved ? "" : " (save failed)");
}
static void load_ahead()
{
	if (!g_set_frame_camera || g_ahead_editing.load()) return;
	float value = AHEAD_DEFAULT;
	if (FILE *file = _wfsopen(beside(AHEAD_FILE).c_str(),L"rb",_SH_DENYNO))
	{
		if (fscanf(file,"%f",&value)!=1 || !(value >= 0 && value <= AHEAD_MOST))
			value = AHEAD_DEFAULT;
		fclose(file);
	}
	if (!g_ahead_editing.load()) g_ahead_share.store(value);
}
static void step_ahead(float step)
{
	set_ahead(std::round((g_ahead_share.load()+step)*10)/10);
}

// A function of the game's is made to begin with a jump to one of the add-on's: its first `moved` bytes (whole
// instructions that run the same anywhere, 14 to 16 of them) are copied, with a jump back to the rest behind them,
// and `*copy` is that copy, for the add-on's function to call. False: the game's function is as it was.
static bool divert(uint8_t *target, size_t moved, void *ours, void **copy)
{
	auto *const kept = static_cast<uint8_t *>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (kept == nullptr || moved < 14 || moved > 16)
		return false;
	const uint8_t jump[6] = {0xFF, 0x25, 0, 0, 0, 0};
	const void *const back = target + moved;
	memcpy(kept, target, moved);
	memcpy(kept + moved, jump, 6);
	memcpy(kept + moved + 6, &back, 8);
	*copy = kept;
	uint8_t begins[16];
	memset(begins, 0x90, sizeof(begins));
	memcpy(begins, jump, 6);
	memcpy(begins + 6, &ours, 8);
	// The other threads stand still meanwhile, and none of them is inside those instructions.
	static HANDLE threads[1024];
	int count = 0;
	const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (all != INVALID_HANDLE_VALUE)
	{
		THREADENTRY32 entry = {sizeof(entry)};
		for (BOOL more = Thread32First(all, &entry); more && count < 1024; more = Thread32Next(all, &entry))
			if (entry.th32OwnerProcessID == GetCurrentProcessId() && entry.th32ThreadID != GetCurrentThreadId())
				if (const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID))
					threads[count++] = thread;
		CloseHandle(all);
	}
	bool clear = true, written = false;
	for (int i = 0; i < count; i++)
		SuspendThread(threads[i]);
	for (int i = 0; i < count && clear; i++)
	{
		CONTEXT context;
		context.ContextFlags = CONTEXT_CONTROL;
		if (GetThreadContext(threads[i], &context))
			clear = !(context.Rip >= reinterpret_cast<uintptr_t>(target) && context.Rip < reinterpret_cast<uintptr_t>(target) + moved);
	}
	DWORD protection = 0;
	if (clear && VirtualProtect(target, moved, PAGE_EXECUTE_READWRITE, &protection))
	{
		memcpy(target, begins, moved);
		VirtualProtect(target, moved, protection, &protection);
		FlushInstructionCache(GetCurrentProcess(), target, moved);
		written = true;
	}
	for (int i = 0; i < count; i++)
	{
		ResumeThread(threads[i]);
		CloseHandle(threads[i]);
	}
	return written;
}

// The game's function is found by its first instructions (once in the whole
// program, or it is left alone), and made to begin with a jump to ours; ours
// calls a copy of those instructions that jumps back into the rest.
static void hook_frame_camera()
{
	static bool tried = false;
	if (tried)
		return;
	tried = true;
	static const uint8_t first[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xD9, 0x48, 0x81, 0xC1, 0x30, 0x03, 0x00, 0x00, 0xE8};
	static const uint8_t after[] = {0x48, 0x8B, 0x93, 0xB8, 0x06, 0x00, 0x00, 0x48, 0x85, 0xD2};
	const size_t whole = sizeof(first) + 4 + sizeof(after), moved = 16;
	const auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return;
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
	uint8_t *target = nullptr;
	int found = 0;
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
	{
		if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section->Misc.VirtualSize < whole)
			continue;
		uint8_t *const begin = base + section->VirtualAddress, *const end = begin + section->Misc.VirtualSize - whole;
		for (uint8_t *at = begin; at <= end; at++)
		{
			at = static_cast<uint8_t *>(memchr(at, first[0], end - at + 1));
			if (at == nullptr)
				break;
			if (memcmp(at, first, sizeof(first)) == 0 && memcmp(at + sizeof(first) + 4, after, sizeof(after)) == 0)
			{
				target = at;
				found++;
			}
		}
	}
	if (found != 1)
	{
		say("Frame Warp: this game's hand-over of its camera is not known (%d places like Cyberpunk 2077's): no drawing ahead", found);
		return;
	}
	const bool written = divert(target, moved, reinterpret_cast<void *>(&on_set_frame_camera), reinterpret_cast<void **>(&g_set_frame_camera));
	say("Frame Warp: the game's hand-over of its camera to the frame it draws (Cyberpunk 2077's, at +0x%llX) %s", static_cast<unsigned long long>(target - base),
		written ? "now passes through the add-on: frames can be drawn ahead (framewarp-ahead.txt)" : "could not be changed: no drawing ahead");
}

// The look code is found the same way, by how it begins (up to its first call), and listened to.
static void hook_look_turn()
{
	static bool tried = false;
	if (tried)
		return;
	tried = true;
	static const uint8_t first[] = {
		0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D,
		0x6C, 0x24, 0x98, 0x48, 0x81, 0xEC, 0x68, 0x01, 0x00, 0x00, 0x44, 0x0F, 0x29, 0x9C, 0x24, 0x00, 0x01, 0x00, 0x00, 0x4C, 0x8B, 0xE2,
		0x44, 0x0F, 0x29, 0xA4, 0x24, 0xF0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF1, 0x44, 0x0F, 0x29, 0xAC, 0x24, 0xE0, 0x00, 0x00, 0x00, 0xE8};
	const size_t moved = 16;
	const auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return;
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
	uint8_t *target = nullptr;
	int found = 0;
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
	{
		if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section->Misc.VirtualSize < sizeof(first))
			continue;
		uint8_t *const begin = base + section->VirtualAddress, *const end = begin + section->Misc.VirtualSize - sizeof(first);
		for (uint8_t *at = begin; at <= end; at++)
		{
			at = static_cast<uint8_t *>(memchr(at, first[0], end - at + 1));
			if (at == nullptr)
				break;
			if (memcmp(at, first, sizeof(first)) == 0)
			{
				target = at;
				found++;
			}
		}
	}
	if (found != 1)
	{
		say("Frame Warp: this game's look code is not known (%d places like Cyberpunk 2077's): what the mouse turns is worked out from the camera", found);
		return;
	}
	g_look_hooked = divert(target, moved, reinterpret_cast<void *>(&on_look_turn), reinterpret_cast<void **>(&g_look_turn));
	say("Frame Warp: the game's look code (Cyberpunk 2077's, at +0x%llX) %s", static_cast<unsigned long long>(target - base),
		g_look_hooked ? "now passes through the add-on: what the mouse turns, and by how much, is taken from it" : "could not be changed: that is worked out from the camera");
}

// Where in the program something that begins like this is, and in how many places.
static uint8_t *find_code(const uint8_t *first, size_t size, int &found)
{
	found = 0;
	const auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return nullptr;
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
	uint8_t *target = nullptr;
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
	{
		if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section->Misc.VirtualSize < size)
			continue;
		uint8_t *const begin = base + section->VirtualAddress, *const end = begin + section->Misc.VirtualSize - size;
		for (uint8_t *at = begin; at <= end; at++)
		{
			at = static_cast<uint8_t *>(memchr(at, first[0], end - at + 1));
			if (at == nullptr)
				break;
			if (memcmp(at, first, size) == 0)
			{
				target = at;
				found++;
			}
		}
	}
	return target;
}

// The maker of the planes' cameras and the camera's own update, found by how they begin: the first passes through
// the add-on from here on, the second is only called.
static void hook_plane_cameras()
{
	static bool tried = false;
	if (tried)
		return;
	tried = true;
	static const uint8_t maker[] = {
		0x48, 0x8B, 0xC4, 0x48, 0x89, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48,
		0x8D, 0xA8, 0xF8, 0xF6, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xC8, 0x09, 0x00, 0x00, 0x0F, 0x29, 0x70, 0xA8, 0x4D, 0x8D, 0xA0, 0xE0, 0x00, 0x00, 0x00};
	static const uint8_t update[] = {
		0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x10, 0x57, 0x48, 0x81, 0xEC, 0xF0, 0x00, 0x00, 0x00, 0x41, 0x0F, 0x29, 0x73, 0xE8, 0x4C, 0x8D, 0x49, 0x40,
		0x41, 0x0F, 0x29, 0x7B, 0xD8, 0x4C, 0x8D, 0x41, 0x44, 0x45, 0x0F, 0x29, 0x43, 0xC8, 0x49, 0x8D, 0x43, 0x08, 0x45, 0x0F, 0x29, 0x4B, 0xB8, 0x48};
	const auto base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	int found = 0, found_update = 0;
	uint8_t *const target = find_code(maker, sizeof(maker), found), *const camera_update = find_code(update, sizeof(update), found_update);
	if (found != 1)
	{
		say("Frame Warp: this game's maker of its planes' cameras is not known (%d places like Cyberpunk 2077's)", found);
		return;
	}
	if (found_update == 1)
		g_camera_update = reinterpret_cast<CameraUpdate *>(camera_update);
	g_planes_hooked = divert(target, 15, reinterpret_cast<void *>(&on_plane_cameras), reinterpret_cast<void **>(&g_plane_cameras));
	if (!g_planes_hooked)
		g_camera_update = nullptr;
	say("Frame Warp: the maker of the game's planes' cameras (Cyberpunk 2077's, at +0x%llX) %s; the camera's own update (at +0x%llX) %s", static_cast<unsigned long long>(target - base),
		g_planes_hooked ? "now passes through the add-on" : "could not be changed",
		static_cast<unsigned long long>(found_update == 1 ? camera_update - base : 0),
		g_camera_update != nullptr ? "is known: the gun is drawn with the game's own camera in a frame drawn ahead" :
			"is not known: the gun is left as it is");
}

static uint32_t on_set_constants(const sl::Constants &c, const sl::FrameToken &token, const sl::ViewportHandle &viewport)
{
	const uint32_t index = static_cast<uint32_t>(token);
	bool sound = true;
	for (int i = 0; i < 3; i++)
		sound = sound && std::isfinite(c.camera_right[i]) && std::isfinite(c.camera_up[i]) && std::isfinite(c.camera_fwd[i]);
	const Axes axes = {vec(c.camera_right), vec(c.camera_up), vec(c.camera_fwd)};
	sound = sound && std::fabs(dot(axes.fwd, axes.fwd) - 1) < 0.01 && std::fabs(dot(axes.right, axes.right) - 1) < 0.01 && c.orthographic_projection != 1;
	EnterCriticalSection(&g_lock);
	Frame &frame = frame_for(index);
	frame.has_camera = sound;
	if (sound)
		g_last_sl_camera_us.store(now_us(), std::memory_order_relaxed);
	frame.axes = axes;
	memcpy(frame.view_to_clip, c.camera_view_to_clip, sizeof(frame.view_to_clip));
	frame.fov = c.camera_fov;
	frame.depth_inverted = c.depth_inverted == 1;
	frame.has_pos = sound;
	for (int i = 0; i < 3; i++)
	{
		frame.pos[i] = c.camera_pos[i];
		frame.has_pos = frame.has_pos && std::isfinite(c.camera_pos[i]);
	}
	{
		const Frame &last = g_frames[(index - 1) & 63];
		const double step[3] = {last.pos[0] - frame.pos[0], last.pos[1] - frame.pos[1], last.pos[2] - frame.pos[2]};
		const double far_off = std::sqrt(step[0] * step[0] + step[1] * step[1] + step[2] * step[2]);
		if (frame.has_pos && last.index == index - 1 && last.has_camera && last.has_pos && far_off > 0.01 && far_off < 3 && c.camera_view_to_clip[11] == 1)
		{
			const double none[3] = {};
			float here[16], there[16], there_without[16], with[32], without[32];
			world_to_view(axes, here);
			world_to_view_at(last.axes, step, there);
			world_to_view_at(last.axes, none, there_without);
			Latewarp::buildMatrixBuffer(with, here, c.camera_view_to_clip, there, last.view_to_clip);
			Latewarp::buildMatrixBuffer(without, here, c.camera_view_to_clip, there_without, last.view_to_clip);
			double off = 0, off_without = 0;
			for (int n = 0; n < 8; n++)
			{
				// Four points of the picture, 2 and 20 metres away.
				const double z = n < 4 ? 2.0 : 20.0;
				const double point[4] = {(n & 1) ? 0.7 : -0.7, (n & 2) ? 0.7 : -0.7, c.camera_view_to_clip[10] + c.camera_view_to_clip[14] / z, 1.0};
				double put[3][2];
				const float *const by[3] = {c.clip_to_prev_clip, with, without};
				for (int m = 0; m < 3; m++)
				{
					double out[4];
					for (int k = 0; k < 4; k++)
						out[k] = point[0] * by[m][k] + point[1] * by[m][4 + k] + point[2] * by[m][8 + k] + point[3] * by[m][12 + k];
					put[m][0] = out[0] / out[3] * 1280.0;
					put[m][1] = out[1] / out[3] * 1280.0;
				}
				off = std::max(off, std::hypot(put[1][0] - put[0][0], put[1][1] - put[0][1]));
				off_without = std::max(off_without, std::hypot(put[2][0] - put[0][0], put[2][1] - put[0][1]));
			}
			if (std::isfinite(off) && std::isfinite(off_without))
			{
				g_placed.count++;
				g_placed.off_sum += off;
				g_placed.off_most = std::max(g_placed.off_most, off);
				g_placed.without_sum += off_without;
				g_placed.step_sum += far_off;
				// (In agreement: within two pixels and a third of what the camera's place makes.)
				if (off_without > 3.0)
					g_place_score.store(std::clamp(g_place_score.load() + (off < 2.0 + 0.3 * off_without ? 1 : -4), 0, PLACE_MOST));
			}
		}
	}
	// Which hand-over this camera is: how far ahead of the game's own it was drawn.
	frame.profile = {};
	frame.has_lead = false;
	frame.lead[0] = frame.lead[1] = 0;
	frame.stick[0] = frame.stick[1] = 0;
	frame.handed = 0;
	// (Of the cameras that point the same way, the one that stands nearest to where Streamline is told this frame's
	// stands, if that is within 2 millimetres: Streamline's numbers are less fine than the game's own.)
	double nearest = 2e-3;
	for (uint64_t n = 0; sound && n < 16 && n < g_handed_count; n++)
	{
		const Handed &handed = g_handed[(g_handed_count - 1 - n) % 16];
		const auto apart = [](const Vec3 &a, const Vec3 &b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); };
		if (apart(handed.drawn.fwd, axes.fwd) < 5e-5 && apart(handed.drawn.right, axes.right) < 5e-5)
		{
			if (!frame.has_lead)
			{
				frame.profile = handed.profile;
				frame.has_lead = true;
				frame.lead[0] = handed.lead[0];
				frame.lead[1] = handed.lead[1];
				frame.stick[0] = handed.stick[0];
				frame.stick[1] = handed.stick[1];
			}
			if (!frame.has_pos)
				break;
			const double off = std::sqrt((handed.pos[0] - frame.pos[0]) * (handed.pos[0] - frame.pos[0]) + (handed.pos[1] - frame.pos[1]) * (handed.pos[1] - frame.pos[1]) +
				(handed.pos[2] - frame.pos[2]) * (handed.pos[2] - frame.pos[2]));
			if (off < nearest)
			{
				nearest = off;
				if (frame.profile.mode != views::First || handed.profile.mode != views::First)
				{
					frame.profile = handed.profile;
					memcpy(frame.lead,handed.lead,sizeof(frame.lead));
					memcpy(frame.stick,handed.stick,sizeof(frame.stick));
				}
				frame.handed = g_handed_count - n;
				memcpy(frame.handed_pos, handed.pos, sizeof(frame.handed_pos));
			}
		}
	}
	if ((!frame.has_lead || !frame.handed) && (frame.profile.mode != views::First ||
		(g_handed_count && g_handed[(g_handed_count-1)%16].profile.mode != views::First))) frame.profile = {views::Hold};
	if (sound && frame.has_lead && frame.has_pos)
	{
		if (frame.handed != 0)
		{
			g_stood.found++;
			g_stood.sum += nearest;
			g_stood.most = std::max(g_stood.most, nearest);
		}
		else
			g_stood.lost++;
	}
	if (sound && g_handed_count != 0)
		(frame.has_lead ? g_ahead.found : g_ahead.lost)++;
	// What the mouse did between the frame before and this one, against what the camera did.
	const Frame &before = g_frames[(index - 1) & 63];
	if (sound && before.index == index - 1 && before.has_camera && before.has_mouse && frame.has_mouse && before.fov == frame.fov)
	{
		const double counts[2] = {static_cast<double>(frame.mouse[0] - before.mouse[0]), static_cast<double>(frame.mouse[1] - before.mouse[1])};
		// (The game's own cameras: without what the two frames were drawn ahead by.)
		const double led[2] = {frame.lead[0] - before.lead[0], frame.lead[1] - before.lead[1]};
		measured(0, counts[0], wrapped(heading_of(axes.fwd) - heading_of(before.axes.fwd) - led[0]), frame.fov);
		measured(1, counts[1], pitch_of(axes.fwd) - pitch_of(before.axes.fwd) - led[1], frame.fov);
		if (g_axis[0].known && g_axis[1].known && (counts[0] != 0 || counts[1] != 0))
		{
			const Axes told = turned(before.axes, g_axis[0].per_count * counts[0] + led[0], g_axis[1].per_count * counts[1] + led[1]);
			const double off = std::max(between(told.fwd, axes.fwd), between(told.right, axes.right));
			g_built.count++;
			g_built.off_sum += off;
			g_built.off_most = std::max(g_built.off_most, off);
		}
	}
	LeaveCriticalSection(&g_lock);
	g_cameras.fetch_add(1, std::memory_order_relaxed);
	row("camera,%u,%.7f,%.7f,%.7f,%.5f,%lld,%lld", index, c.camera_fwd[0], c.camera_fwd[1], c.camera_fwd[2], c.camera_fov, g_mouse_x.load(), g_mouse_y.load());
	return g_set_constants(c, token, viewport);
}

static uint32_t on_set_tag(const sl::ViewportHandle &viewport, const sl::ResourceTag *tags, uint32_t count, void *list)
{
	for (uint32_t i = 0; tags != nullptr && i < count; i++)
	{
		const sl::ResourceTag &one = tags[i];
		ID3D12Resource *const native = one.resource != nullptr ? static_cast<ID3D12Resource *>(one.resource->native) : nullptr;
		// What the game tags, for the log: each kind once, and again when it changes how.
		static uint32_t said[64] = {};
		const uint32_t how = 1 + (native != nullptr ? 2 : 0) + (list != nullptr ? 4 : 0) + one.lifecycle * 8;
		if (one.type < 64 && said[one.type] != how)
		{
			said[one.type] = how;
			if (native != nullptr)
			{
				const D3D12_RESOURCE_DESC desc = native->GetDesc();
				say("Frame Warp: the game tags buffer type %u: %llux%u format %u, state 0x%X, part %ux%u, lifecycle %u, %s", one.type, desc.Width, desc.Height,
					static_cast<uint32_t>(desc.Format), one.resource->state, one.extent.width, one.extent.height, one.lifecycle,
					list != nullptr ? "with a command list" : "without a command list");
			}
			else
				say("Frame Warp: the game tags buffer type %u as nothing", one.type);
		}
		if (one.type == sl::BUFFER_HUDLESS)
			hudlook_tagged(list, native);
		if (one.type == sl::BUFFER_HUDLESS || one.type == sl::BUFFER_UI)
		{
			EnterCriticalSection(&g_lock);
			// (The game's own HUD layer, from a game that tags none: copied with the frame without the HUD.)
			ID3D12Resource *with_hud = nullptr;
			if (one.type == sl::BUFFER_HUDLESS && native != nullptr)
			{
				seq(6, list, reinterpret_cast<uint64_t>(native));
				g_scene_now.store(reinterpret_cast<uint64_t>(native), std::memory_order_relaxed);
				with_hud = ui_layer_handed(static_cast<ID3D12GraphicsCommandList *>(list), native);
			}
			else if (one.type == sl::BUFFER_UI)
				g_ui_native.store(false, std::memory_order_relaxed);
			Layer &layer = one.type == sl::BUFFER_HUDLESS ? g_hudless : g_ui;
			layer.fresh = layer.copied = false;
			layer.held = nullptr;
			// (Kept by the game until the present: copied then, when it surely holds the frame. Otherwise now.)
			if (native != nullptr && one.lifecycle != sl::VALID_UNTIL_PRESENT && list != nullptr)
			{
				layer.fresh = layer.copied = copy_layer(layer, native, one.resource->state, static_cast<ID3D12GraphicsCommandList *>(list));
				if (layer.copied)
					layer.tagged++;
				// SDR only. In HDR the two outputs have different transfer functions.
				// Leave both in place for the game's own colour transform and DLSS-G.
				if (layer.copied && with_hud != nullptr && g_bare_wanted.load(std::memory_order_relaxed) &&
					readable(native->GetDesc().Format) == DXGI_FORMAT_R8G8B8A8_UNORM)
					ui_show_bare(static_cast<ID3D12GraphicsCommandList *>(list), with_hud, native, one.resource->state);
			}
			else if (native != nullptr && one.lifecycle == sl::VALID_UNTIL_PRESENT)
			{
				layer.fresh = true;
				layer.held = native;
				layer.held_state = one.resource->state;
			}
			LeaveCriticalSection(&g_lock);
		}
		if (tags[i].type != sl::BUFFER_DEPTH)
			continue;
		DepthTag tag;
		if (tags[i].resource != nullptr && tags[i].resource->native != nullptr)
		{
			tag.texture = static_cast<ID3D12Resource *>(tags[i].resource->native);
			tag.state = tags[i].resource->state;
			tag.size[0] = tags[i].extent.width;
			tag.size[1] = tags[i].extent.height;
		}
		EnterCriticalSection(&g_lock);
		g_depth_tag = tag;
		LeaveCriticalSection(&g_lock);
	}
	return g_set_tag(viewport, tags, count, list);
}

static uint32_t on_evaluate_feature(uint32_t feature, const sl::FrameToken &token, const sl::BaseStructure **inputs, uint32_t count, void *list)
{
	if ((feature == sl::FEATURE_DLSS || feature == sl::FEATURE_DLSS_RR) && list != nullptr && g_on.load() && !g_gave_up.load())
	{
		const uint32_t index = static_cast<uint32_t>(token);
		EnterCriticalSection(&g_lock);
		if (g_game_device == nullptr)
			static_cast<ID3D12GraphicsCommandList *>(list)->GetDevice(IID_PPV_ARGS(&g_game_device));
		if (frame_for(index).depth < 0)
			copy_depth(index, static_cast<ID3D12GraphicsCommandList *>(list));
		LeaveCriticalSection(&g_lock);
	}
	return g_evaluate_feature(feature, token, inputs, count, list);
}

// When Streamline last told the add-on a frame is starting (Reflex sleep or a marker): its games are paced there.
// A game that never does is paced at its presents instead (see on_present_inner); never both.
static std::atomic<uint64_t> g_sl_frame_us{0};

static uint32_t on_reflex_sleep(const sl::FrameToken &token)
{
	// Credit any time Reflex already waited. Leave its queue management,
	// settings and return value intact, including when the cap is disabled.
	const uint32_t result = g_reflex_sleep.load()(token);
	g_sl_frame_us.store(now_us(), std::memory_order_relaxed);
	g_cap.pace(static_cast<uint32_t>(token), true, g_frequency.QuadPart);
	return result;
}

static void marked_index(uint32_t marker, uint32_t index)
{
	g_sl_frame_us.store(now_us(), std::memory_order_relaxed);
	if (marker == sl::MARKER_SIMULATION_START)
	{
		g_cap.pace(index, false, g_frequency.QuadPart);
		const uint64_t now = now_us();
		EnterCriticalSection(&g_lock);
		Frame &frame = frame_for(index);
		// (A 1.x camera that came before its marker already took the frame's mouse sums; see sl1_set_constants.)
		if (!frame.has_mouse)
		{
			frame.mouse[0] = g_mouse_x.load(std::memory_order_relaxed);
			frame.mouse[1] = g_mouse_y.load(std::memory_order_relaxed);
			frame.game_took = g_game_took.load(std::memory_order_acquire);
			frame.taken = g_taken.load(std::memory_order_relaxed);
			frame.simulated_us = now;
			frame.has_mouse = true;
		}
		LeaveCriticalSection(&g_lock);
	}
	else if (marker == sl::MARKER_PRESENT_START)
	{
		g_presenting.store(index, std::memory_order_relaxed);
		static uint64_t counted = 0;
		EnterCriticalSection(&g_lock);
		Scene &scene = g_scenes[index & 3];
		scene.index = index;
		scene.picture = g_hudless.tagged != counted ? g_hudless.copy : nullptr;
		counted = g_hudless.tagged;
		static uint64_t counted_layer = 0;
		scene.layer = g_ui.tagged != counted_layer ? g_ui.copy : nullptr;
		scene.bare = scene.layer != nullptr && scene.picture != nullptr && g_ui_bare_tag == g_ui.tagged;
		counted_layer = g_ui.tagged;
		LeaveCriticalSection(&g_lock);
	}
}

static void marked(uint32_t marker, const sl::FrameToken &token)
{
	marked_index(marker, static_cast<uint32_t>(token));
}

static uint32_t on_reflex_set_marker(uint32_t marker, const sl::FrameToken &token)
{
	marked(marker, token);
	return g_reflex_set_marker(marker, token);
}

static uint32_t on_pcl_set_marker(uint32_t marker, const sl::FrameToken &token)
{
	marked(marker, token);
	return g_pcl_set_marker(marker, token);
}

// --- Streamline 1.x (the 1.0 API): what the add-on's hooks in sl1hook.cpp hand over -------------------------
//
// A 1.x game hands Streamline the same things a 2.x game does, in the same frame order, through the 1.0
// functions: slSetTag (depth), slSetConstants (the camera), slEvaluateFeature (the upscaler's work on the
// frame's command list; and Reflex's markers, with no command list, the marker in `id`). The frame's camera,
// its mouse sums and its depth are put into g_frames the way the 2.x calls do it, and from there on the present
// is the same path: the warp of the frame the game is presenting, by how far the mouse has turned since.

static std::atomic<uint64_t> g_sl1_present_marked_us{0};
static std::atomic<uint64_t> g_sl1_cameras{0}, g_sl1_evals{0};

void sl1_set_constants(const void *values, uint32_t index, uint32_t id)
{
	if (values == nullptr)
		return;
	// (The frame the game is setting up: an MVec tag that follows belongs to it.)
	g_sl1_constants_frame.store(index, std::memory_order_relaxed);
	const sl1::Constants &c = *static_cast<const sl1::Constants *>(values);
	bool sound = true;
	for (int i = 0; i < 3; i++)
		sound = sound && std::isfinite(c.camera_right[i]) && std::isfinite(c.camera_up[i]) && std::isfinite(c.camera_fwd[i]);
	const Axes axes = {vec(c.camera_right), vec(c.camera_up), vec(c.camera_fwd)};
	sound = sound && std::fabs(dot(axes.fwd, axes.fwd) - 1) < 0.01 && std::fabs(dot(axes.right, axes.right) - 1) < 0.01 && c.orthographic_projection != 1;
	EnterCriticalSection(&g_lock);
	Frame &frame = frame_for(index);
	frame.has_camera = sound;
	if (sound)
		g_last_sl_camera_us.store(now_us(), std::memory_order_relaxed);
	frame.axes = axes;
	memcpy(frame.view_to_clip, c.camera_view_to_clip, sizeof(frame.view_to_clip));
	frame.fov = c.camera_fov;
	frame.depth_inverted = c.depth_inverted == 1;
	frame.has_pos = sound;
	for (int i = 0; i < 3; i++)
	{
		frame.pos[i] = c.camera_pos[i];
		frame.has_pos = frame.has_pos && std::isfinite(c.camera_pos[i]);
	}
	// (Streamline's motion-vector constants: stored for the RG-MC gate and the log. The clip matrices are kept for
	// the log only and are not used to subtract the camera in this batch.)
	memcpy(frame.mv_clip_to_prev, c.clip_to_prev_clip, sizeof(frame.mv_clip_to_prev));
	memcpy(frame.mv_prev_to_clip, c.prev_clip_to_clip, sizeof(frame.mv_prev_to_clip));
	memcpy(frame.mv_jitter, c.jitter_offset, sizeof(frame.mv_jitter));
	memcpy(frame.mv_scale, c.mvec_scale, sizeof(frame.mv_scale));
	frame.mv_invalid = c.motion_vectors_invalid_value;
	frame.mv_near = c.camera_near;
	frame.mv_far = c.camera_far;
	frame.mv_flags = static_cast<uint8_t>((c.camera_motion_included != 0 ? MV_FLAG_CAMERA : 0) | (c.motion_vectors_3d != 0 ? MV_FLAG_3D : 0) |
		(c.reset != 0 ? MV_FLAG_RESET : 0) | (c.motion_vectors_dilated != 0 ? MV_FLAG_DILATED : 0) |
		(c.motion_vectors_jittered != 0 ? MV_FLAG_JITTERED : 0) | (c.not_rendering_game_frames != 0 ? MV_FLAG_NOT_RENDERING : 0) |
		(c.orthographic_projection != 0 ? MV_FLAG_ORTHO : 0));
	// (A 1.x game sends its Reflex simulation-start marker before it reads the mouse and sets its camera for the
	// frame (Bright Memory: Infinite does). The mouse the camera was made with is the mouse at this call, so the
	// frame's own sums are taken here, not at the marker: the counts between two cameras then match the turn
	// between them, and the warp at the present counts only reports newer than the camera.)
	if (sound)
	{
		frame.mouse[0] = g_mouse_x.load(std::memory_order_relaxed);
		frame.mouse[1] = g_mouse_y.load(std::memory_order_relaxed);
		frame.game_took = g_game_took.load(std::memory_order_acquire);
		frame.taken = g_taken.load(std::memory_order_relaxed);
		frame.simulated_us = now_us();
		frame.has_mouse = true;
	}
	// What the mouse did between the frame before and this one, against what the camera did (the same measure
	// as in on_set_constants: radians a count, agreed on by the frames the mouse moved in).
	const Frame &before = g_frames[(index - 1) & 63];
	const bool compared = sound && before.index == index - 1 && before.has_camera && before.has_mouse && frame.has_mouse && before.fov == frame.fov;
	double sample[2] = {}, turn[2] = {};
	bool sampled = false;
	if (compared)
	{
		sample[0] = static_cast<double>(frame.mouse[0] - before.mouse[0]);
		sample[1] = static_cast<double>(frame.mouse[1] - before.mouse[1]);
		turn[0] = wrapped(heading_of(axes.fwd) - heading_of(before.axes.fwd));
		turn[1] = pitch_of(axes.fwd) - pitch_of(before.axes.fwd);
		measured(0, sample[0], turn[0], frame.fov);
		measured(1, sample[1], turn[1], frame.fov);
		sampled = std::fabs(sample[0]) >= 6 || std::fabs(sample[1]) >= 6;
	}
	double per_count[2] = {};
	bool known[2] = {}, trusted[2] = {};
	for (int i = 0; i < 2; i++)
	{
		known[i] = g_axis[i].known;
		trusted[i] = g_axis[i].trust >= TRUST_ON;
		per_count[i] = known[i] && trusted[i] ? g_axis[i].per_count : 0.0;
	}
	double ratio[2] = {};
	for (int i = 0; i < 2; i++)
		ratio[i] = sample[i] != 0 ? turn[i] / sample[i] : 0.0;
	const int known_count[2] = {g_axis[0].count, g_axis[1].count};
	const int trust_now[2] = {g_axis[0].trust, g_axis[1].trust};
	const int64_t sums[2] = {frame.mouse[0], frame.mouse[1]};
	const bool inverted = frame.depth_inverted;
	LeaveCriticalSection(&g_lock);
	static std::atomic<uint32_t> g_sample_said{0};
	if (sampled && g_sample_said.fetch_add(1, std::memory_order_relaxed) < 24)
		say("Frame Warp [SL1]: sample frame %u: sideways %+.0f counts -> %+.3f rad (%.6f rad a count), up/down %+.0f counts -> %+.3f rad (%.6f rad a count); window %d/%d, known %d/%d, trust %d/%d",
			index, sample[0], turn[0], ratio[0], sample[1], turn[1], ratio[1], known_count[0], known_count[1], known[0] ? 1 : 0, known[1] ? 1 : 0,
			trust_now[0], trust_now[1]);
	if (sound)
		g_cameras.fetch_add(1, std::memory_order_relaxed);
	const uint64_t n = g_sl1_cameras.fetch_add(1, std::memory_order_relaxed) + 1;
	if (n <= 3 || n % 600 == 0)
		say("Frame Warp [SL1]: camera #%llu frame %u id %u: %s, fov %.1f, depth %s, mouse sums (%lld, %lld)%s; turn per count %.6f / %.6f rad (known %d/%d, trusted %d/%d)",
			static_cast<unsigned long long>(n), index, id, sound ? "good" : "unusable", c.camera_fov, inverted ? "reversed" : "normal",
			static_cast<long long>(sums[0]), static_cast<long long>(sums[1]), compared ? ", turn measured" : ", not compared with the frame before",
			per_count[0], per_count[1], known[0] ? 1 : 0, known[1] ? 1 : 0, trusted[0] ? 1 : 0, trusted[1] ? 1 : 0);
	row("sl1camera,%u,%.7f,%.7f,%.7f,%.5f,%lld,%lld", index, c.camera_fwd[0], c.camera_fwd[1], c.camera_fwd[2], c.camera_fov,
		static_cast<long long>(sums[0]), static_cast<long long>(sums[1]));
}

// A Streamline 1.x tag of a layer the game keeps until the present (the picture without the HUD, or its HUD layer:
// colour and alpha): it is held and copied at the present, then used by the warp (see the present loop and the
// warp). The count of copies stays the present's.
static void sl1_layer_tag(Layer &layer, ID3D12Resource *native, uint32_t state)
{
	layer.fresh = native != nullptr;
	layer.copied = false;
	layer.held = native;
	layer.held_state = state;
}

void sl1_set_tag(void *native, uint32_t state, uint32_t tag, uint32_t id, const uint32_t extent[4])
{
	if (tag == sl::BUFFER_MVEC)
	{
		// (Motion vectors: a pending tag only, copied for its own frame either at the present (mv_present_copy,
		// the path without DLSS) or at the frame's next DLSS/DLSS-RR evaluation (copy_mv). Nothing is touched while
		// ExtraMotionAware is off.)
		if (!g_mv_aware.load(std::memory_order_relaxed))
			return;
		ID3D12Resource *const texture_native = static_cast<ID3D12Resource *>(native);
		MvTag next;
		if (texture_native != nullptr)
		{
			const D3D12_RESOURCE_DESC desc = texture_native->GetDesc();
			next.texture = texture_native;
			next.state = state;
			next.id = id;
			next.format = desc.Format;
			next.size[0] = static_cast<uint32_t>(std::min<uint64_t>(desc.Width, 0xFFFFFFFFull));
			next.size[1] = desc.Height;
			for (int i = 0; i < 4; i++)
				next.extent[i] = extent != nullptr ? extent[i] : 0;
			next.frame = g_sl1_constants_frame.load(std::memory_order_relaxed);
			next.at_us = now_us();
		}
		bool stale = false;
		EnterCriticalSection(&g_lock);
		stale = g_mv_pending && texture_native != nullptr;
		g_mv_tag = next;
		g_mv_pending = texture_native != nullptr;
		g_mv_pending_now.store(texture_native != nullptr, std::memory_order_relaxed);
		LeaveCriticalSection(&g_lock);
		if (stale)
			g_mv_stale.fetch_add(1, std::memory_order_relaxed);
		if (texture_native != nullptr)
			g_mv_tagged.fetch_add(1, std::memory_order_relaxed);
		// (The tag's shape is said once and on change; the resource's own pointer varies from frame to frame,
		// so distinct pointers are listed separately, up to a bound.)
		static MvTag said;
		static bool said_any = false, said_stale = false;
		const bool changed = !said_any || said.state != next.state || said.format != next.format ||
			said.size[0] != next.size[0] || said.size[1] != next.size[1] || memcmp(said.extent, next.extent, sizeof(said.extent)) != 0;
		if (changed)
		{
			said = next;
			said_any = true;
			if (texture_native != nullptr)
				say("Frame Warp [SL1]: the game tags its motion vectors (MVec): %ux%u format %u, state 0x%X, part at (%u, %u) %ux%u (id %u)",
					next.size[0], next.size[1], static_cast<uint32_t>(next.format), state, next.extent[1], next.extent[0], next.extent[2], next.extent[3], id);
			else
				say("Frame Warp [SL1]: the game tags its motion vectors (MVec) as nothing");
		}
		if (texture_native != nullptr)
		{
			static ID3D12Resource *said_ptr[8] = {};
			static int said_count = 0;
			static bool said_many = false;
			bool known = false;
			for (int i = 0; i < said_count; i++)
				known = known || said_ptr[i] == next.texture;
			if (!known && said_count < 8)
			{
				said_ptr[said_count++] = next.texture;
				say("Frame Warp [SL1]: MVec tag resource #%d: native %p, %ux%u format %u, tagged for frame %u (id %u)",
					said_count, static_cast<void *>(texture_native), next.size[0], next.size[1], static_cast<uint32_t>(next.format), next.frame, id);
			}
			else if (!known && !said_many)
			{
				said_many = true;
				say("Frame Warp [SL1]: more than 8 MVec tag resources seen; further new ones are not listed");
			}
		}
		if (stale && !said_stale)
		{
			said_stale = true;
			say("Frame Warp [SL1]: a motion-vector tag was replaced before it was copied; such frames have no vectors (counted)");
		}
		return;
	}
	if (tag == sl::BUFFER_HUDLESS)
	{
		ID3D12Resource *const texture_native = static_cast<ID3D12Resource *>(native);
		EnterCriticalSection(&g_lock);
		sl1_layer_tag(g_hudless, texture_native, state);
		LeaveCriticalSection(&g_lock);
		// (Said once for each format it is tagged in, and if it is tagged as nothing.)
		const D3D12_RESOURCE_DESC desc = texture_native != nullptr ? texture_native->GetDesc() : D3D12_RESOURCE_DESC{};
		const uint32_t how = texture_native != nullptr ? static_cast<uint32_t>(desc.Format) + 2u : 0u;
		static uint32_t said = 0xFFFFFFFFu;
		if (said != how)
		{
			said = how;
			if (texture_native != nullptr)
				say("Frame Warp [SL1]: the game tags its frame without the HUD: %llux%u format %u, state 0x%X, part %ux%u (id %u)", desc.Width, desc.Height,
					static_cast<uint32_t>(desc.Format), state, extent != nullptr ? extent[2] : 0, extent != nullptr ? extent[3] : 0, id);
			else
				say("Frame Warp [SL1]: the game tags its frame without the HUD as nothing");
		}
		return;
	}
	if (tag == sl::BUFFER_UI)
	{
		// (The game's own HUD layer, Streamline's UIColorAndAlpha, buffer type 23: handed over the way the picture
		// without the HUD is, kept until the present and copied then. As the HUD's cover it is what Reflex 2's
		// late warp takes (uiColorAlpha): the game's own alpha, at the frame's size, instead of a cover worked out
		// here from the two pictures.)
		ID3D12Resource *const texture_native = static_cast<ID3D12Resource *>(native);
		const D3D12_RESOURCE_DESC desc = texture_native != nullptr ? texture_native->GetDesc() : D3D12_RESOURCE_DESC{};
		const bool usable = texture_native != nullptr && hud_layer_format(desc.Format);
		const uint32_t how = texture_native != nullptr ? (static_cast<uint32_t>(desc.Format) + 2u) | (usable ? 0x10000u : 0u) : 0u;
		static uint32_t said = 0xFFFFFFFFu;
		if (said != how)
		{
			said = how;
			if (texture_native != nullptr)
				say("Frame Warp [SL1]: the game tags its HUD layer (colour and alpha): %llux%u format %u, state 0x%X, part %ux%u (id %u)%s", desc.Width, desc.Height,
					static_cast<uint32_t>(desc.Format), state, extent != nullptr ? extent[2] : 0, extent != nullptr ? extent[3] : 0, id,
					usable ? ": used as the HUD's cover" : ": not used, its alpha cannot be read as the HUD's cover; the cover is worked out instead");
			else
				say("Frame Warp [SL1]: the game tags its HUD layer as nothing");
		}
		EnterCriticalSection(&g_lock);
		sl1_layer_tag(g_ui, usable ? texture_native : nullptr, state);
		LeaveCriticalSection(&g_lock);
		return;
	}
	if (tag != sl::BUFFER_DEPTH)
		return;
	DepthTag depth_tag;
	if (native != nullptr)
	{
		depth_tag.texture = static_cast<ID3D12Resource *>(native);
		depth_tag.state = state;
		depth_tag.size[0] = extent != nullptr ? extent[2] : 0;
		depth_tag.size[1] = extent != nullptr ? extent[3] : 0;
	}
	EnterCriticalSection(&g_lock);
	g_depth_tag = depth_tag;
	LeaveCriticalSection(&g_lock);
	static uint32_t said = 0xFFFFFFFFu;
	const uint32_t how = native != nullptr ? 1u : 0u;
	if (said != how)
	{
		said = how;
		if (native != nullptr)
		{
			const D3D12_RESOURCE_DESC desc = depth_tag.texture->GetDesc();
			say("Frame Warp [SL1]: the game tags its depth buffer: %llux%u format %u, state 0x%X, part %ux%u (id %u)", desc.Width, desc.Height,
				static_cast<uint32_t>(desc.Format), state, depth_tag.size[0], depth_tag.size[1], id);
		}
		else
			say("Frame Warp [SL1]: the game tags its depth buffer as nothing");
	}
}

void sl1_evaluate(void *cmdBuffer, uint32_t feature, uint32_t frameIndex, uint32_t id)
{
	if (feature == sl::FEATURE_REFLEX)
	{
		// (Reflex's markers in 1.x: no command buffer, the marker in `id`.)
		if (id == sl::MARKER_SIMULATION_START)
			marked_index(id, frameIndex);
		else if (id == sl::MARKER_PRESENT_START)
		{
			g_sl1_present_marked_us.store(now_us(), std::memory_order_relaxed);
			marked_index(id, frameIndex);
		}
		return;
	}
	if ((feature != sl::FEATURE_DLSS && feature != sl::FEATURE_DLSS_RR) || cmdBuffer == nullptr || !g_on.load() || g_gave_up.load())
		return;
	EnterCriticalSection(&g_lock);
	if (g_game_device == nullptr)
		static_cast<ID3D12GraphicsCommandList *>(cmdBuffer)->GetDevice(IID_PPV_ARGS(&g_game_device));
	ID3D12GraphicsCommandList *const game_list = static_cast<ID3D12GraphicsCommandList *>(cmdBuffer);
	if (frame_for(frameIndex).depth < 0)
		copy_depth(frameIndex, game_list);
	copy_mv(frameIndex, game_list);
	const Frame &frame = g_frames[frameIndex & 63];
	const bool has_depth = frame.index == frameIndex && frame.depth >= 0;
	const bool has_tag = g_depth_tag.texture != nullptr;
	LeaveCriticalSection(&g_lock);
	// (The frame the game is finishing with this call is the one its next present shows; a Reflex present
	// marker, when the game sends them, names it again just before the present.)
	const uint64_t now = now_us(), marked_us = g_sl1_present_marked_us.load(std::memory_order_relaxed);
	if (marked_us == 0 || now - marked_us > 2000000)
		g_presenting.store(frameIndex, std::memory_order_relaxed);
	const uint64_t n = g_sl1_evals.fetch_add(1, std::memory_order_relaxed) + 1;
	if (n <= 3 || n % 600 == 0)
		say("Frame Warp [SL1]: slEvaluateFeature #%llu %s frame %u on its command list: depth %s%s", static_cast<unsigned long long>(n),
			feature == sl::FEATURE_DLSS ? "DLSS" : "DLSS-RR", frameIndex, has_depth ? "copied" : "not copied",
			has_depth ? "" : (has_tag ? " (tagged, the copy did not go through)" : " (no depth tagged yet)"));
}

// The game hands over the frame without its HUD only while its DLSS frame
// generation is switched on. Frame generation itself is not wanted (the warp
// is of the frames the game draws): what the game asks for is passed on to
// Streamline as "off", and the game goes on tagging.
using DlssgSetOptions = uint32_t(const sl::ViewportHandle &, const sl::BaseStructure &);
static DlssgSetOptions *g_dlssg_set_options = nullptr;
static std::atomic<uint32_t> g_dlssg_asked{0};
// Frame generation under the warp (the menu's box): NVIDIA's frame generation left to run. 0: not (as above). 3: it
// runs and every picture it shows is warped, the ones it made too. (1 and 2 are tests, set in ReShade.ini only: 1
// warps nothing and counts what reaches the screen, 2 gives every picture of a frame the same aim.) The pictures it
// made of a frame are shown first and the game's own last; a made picture is taken as drawn that share of the way
// from the camera of the frame before to this frame's. It has the HUD in it and no depth of its own: it is turned
// and not moved, and its picture without the HUD is worked out (see APART_SOURCE).
static std::atomic<int> g_fg_test{0};
struct Generated
{
	std::atomic<uint64_t> first{0}, again{0}, gap_sum_us{0}, gap_most_us{0}, warped{0}, warped_real{0}, unhud{0}, unsure{0};
	std::atomic<uint32_t> first_thread{0}, again_thread{0};
};
static Generated g_fg;
// This present: the same frame of the game's as the present before (under frame generation: the game's own picture,
// after the one made for it). And whether the frame before this one was shown twice (frame generation is at work).
static bool g_present_again = false;
// How many pictures the frame before this one was shown as (1: no frame generation at work), and which of this
// frame's pictures this present is (0 the first). The pictures frame generation made come first, the game's own last.
static uint32_t g_fg_size = 1, g_fg_place = 0;
// How many of the game's frames in a row have been shown as the same number of pictures as the one before. Which
// picture of a frame's is the game's own is told by counting (it is the last), from the frame before's count: so it
// is only known while that count holds. Frame generation drops pictures when the card cannot keep up, and the count
// then changes from frame to frame.
static uint32_t g_fg_steady = 0;
// The time from one of the game's frames to the next, as they are presented (microseconds, smoothed). The pictures
// of a frame usually arrive together and the card shows them evenly apart: in experiment 3
// each picture frame generation made is aimed where the mouse pointed as long ago as it is shown before the game's
// own, so that the aims are as far apart as the pictures.
static uint64_t g_fg_frame_us = 0;
static std::atomic<uint32_t> g_fg_sizes[8];
// How many pictures to a frame are asked of frame generation in the experiment (2 to 6; 0: what the game asks), and
// the most frames it says it can make between two of the game's (0: not said yet).
static const int FG_MULT_MOST = 6;
static std::atomic<int> g_fg_mult{0};
static std::atomic<uint32_t> g_fg_most{0};
static std::atomic<bool> g_spaced{false};
// Actual number of generated pictures requested after the card's limit and
// Streamline fallback. Only one interpolated picture uses the 2x pair tracker.
static std::atomic<uint32_t> g_fg_requested{0};
static std::atomic<unsigned> g_swapchain_generation{0};

static void load_fg_timing()
{
	int timing = 0;
	g_spaced.store(reshade::get_config_value(nullptr, "FrameWarp", "FrameGenTiming", timing) && timing == 1);
}

// How much earlier than now the mouse is read for this present's picture (experiment 3).
static uint64_t fg_earlier_us()
{
	if (g_fg_test.load(std::memory_order_relaxed) != 3 || g_fg_size < 2 || g_fg_place + 1 >= g_fg_size)
		return 0;
	return g_fg_frame_us * (g_fg_size - 1 - g_fg_place) / g_fg_size;
}

// What frame generation says of itself, as the game asks it (sl::DLSSGState: from version 2 on, the most frames it
// can make between two of the game's is its fourth 32-bit number after the 64-bit one).
using DlssgGetState = uint32_t(const sl::ViewportHandle &, sl::BaseStructure &, const sl::BaseStructure *);
static DlssgGetState *g_dlssg_get_state = nullptr;

static uint32_t on_dlssg_get_state(const sl::ViewportHandle &viewport, sl::BaseStructure &state, const sl::BaseStructure *options)
{
	const uint32_t result = g_dlssg_get_state(viewport, state, options);
	if (result == 0 && state.version >= 2)
	{
		const uint32_t most = *reinterpret_cast<const uint32_t *>(reinterpret_cast<const char *>(&state) + sizeof(sl::BaseStructure) + 20);
		if (most < 16 && g_fg_most.exchange(most) != most)
			say("Frame Warp: frame generation says it can make at most %u frames between two of the game's (%ux)", most, most + 1);
	}
	return result;
}

static uint32_t on_dlssg_set_options(const sl::ViewportHandle &viewport, const sl::BaseStructure &options)
{
	// (sl::DLSSGOptions: its mode comes first, 0 off, 1 on, 2 auto.)
	uint32_t *const mode = reinterpret_cast<uint32_t *>(const_cast<char *>(reinterpret_cast<const char *>(&options)) + sizeof(sl::BaseStructure));
	const uint32_t asked = *mode;
	const bool news = g_dlssg_asked.exchange(asked) != asked;
	static std::atomic<int> passed{-1};
	const int test = g_fg_test.load(std::memory_order_relaxed);
	if (test != 0 && asked != 0)
	{
		// (Its count of frames to make between two of the game's comes after the mode.)
		uint32_t *const count = mode + 1;
		const uint32_t own = *count, most = g_fg_most.load();
		const int mult = g_fg_mult.load(std::memory_order_relaxed);
		uint32_t want = mult >= 2 ? static_cast<uint32_t>(mult - 1) : own;
		if (most != 0 && want > most)
			want = most;
		MEMORY_BASIC_INFORMATION where = {};
		if (want != own && (VirtualQuery(count, &where, sizeof(where)) == 0 || (where.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)) == 0))
			want = own;
		static std::atomic<uint32_t> refused{0};
		if (want == refused.load())
			want = own;
		const int what = test * 100 + static_cast<int>(want);
		if (passed.exchange(what) != what || news)
			say("Frame Warp: experiment %d: the game's DLSS frame generation (mode %u, %u frames between two of its own) is passed on to Streamline "
				"asking for %u (%ux): frames are generated", test, asked, own, want, want + 1);
		if (want == own)
		{
			const uint32_t result = g_dlssg_set_options(viewport, options);
			g_fg_requested.store(result == 0 ? own : 0);
			return result;
		}
		*count = want;
		uint32_t result = g_dlssg_set_options(viewport, options);
		*count = own;
		if (result != 0)
		{
			say("Frame Warp: Streamline refused %u frames between two of the game's (result %u); the game's own %u is asked for instead", want, result, own);
			refused.store(want);
			result = g_dlssg_set_options(viewport, options);
			want = own;
		}
		g_fg_requested.store(result == 0 ? want : 0);
		return result;
	}
	g_fg_requested.store(0);
	if (passed.exchange(0) > 0)
		say("Frame Warp: the experiment with frame generation is over: passed on to Streamline as off again");
	if (asked == 0)
	{
		if (news)
			say("Frame Warp: the game switched its DLSS frame generation off; it no longer hands over the frame without the HUD");
		return g_dlssg_set_options(viewport, options);
	}
	MEMORY_BASIC_INFORMATION memory = {};
	if (VirtualQuery(mode, &memory, sizeof(memory)) == 0 || (memory.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE)) == 0)
	{
		if (news)
			say("Frame Warp: the game switched its DLSS frame generation on (mode %u) and that could not be passed on as off: frames are generated", asked);
		return g_dlssg_set_options(viewport, options);
	}
	if (news)
		say("Frame Warp: the game switched its DLSS frame generation on (mode %u); passed on to Streamline as off, no frames are generated", asked);
	*mode = 0;
	const uint32_t result = g_dlssg_set_options(viewport, options);
	*mode = asked;
	return result;
}

// What the game asks Streamline about its features, for the log (each answer once, and again when it changes).
using IsFeatureSupported = uint32_t(uint32_t, const void *);
using IsFeatureLoaded = uint32_t(uint32_t, bool &);
using SetFeatureLoaded = uint32_t(uint32_t, bool);
static IsFeatureSupported *g_is_feature_supported = nullptr;
static IsFeatureLoaded *g_is_feature_loaded = nullptr;
static SetFeatureLoaded *g_set_feature_loaded = nullptr;

static bool news_of(uint32_t feature, int what, uint32_t answer)
{
	static std::atomic<uint32_t> last[3][8];
	const uint32_t features[8] = {0, 1, 3, 4, 1000, 1001, 1002, 1003};
	for (int i = 0; i < 8; i++)
		if (features[i] == feature)
			return last[what][i].exchange(answer + 1) != answer + 1;
	return false;
}

static uint32_t on_is_feature_supported(uint32_t feature, const void *adapter)
{
	const uint32_t result = g_is_feature_supported(feature, adapter);
	if (news_of(feature, 0, result))
		say("Frame Warp: the game asked whether feature %u is supported: result %u (0 is yes)", feature, result);
	return result;
}

static uint32_t on_is_feature_loaded(uint32_t feature, bool &loaded)
{
	const uint32_t result = g_is_feature_loaded(feature, loaded);
	if (news_of(feature, 1, result * 2 + (loaded ? 1 : 0)))
		say("Frame Warp: the game asked whether feature %u is loaded: %s (result %u)", feature, loaded ? "yes" : "no", result);
	return result;
}

static uint32_t on_set_feature_loaded(uint32_t feature, bool loaded)
{
	const uint32_t result = g_set_feature_loaded(feature, loaded);
	if (news_of(feature, 2, result * 2 + (loaded ? 1 : 0)))
		say("Frame Warp: the game %s feature %u (result %u)", loaded ? "loaded" : "unloaded", feature, result);
	return result;
}

static uint32_t on_get_feature_function(uint32_t feature, const char *name, void *&function)
{
	const uint32_t result = g_get_feature_function(feature, name, function);
	if (name != nullptr && (feature == sl::FEATURE_DLSS_G || result != 0))
	{
		// (Each of a feature's functions once per answer.)
		static char said[32][48];
		static uint32_t said_result[32];
		static std::atomic<int> count{0};
		bool told = false;
		const int known = count.load();
		for (int i = 0; i < known && !told; i++)
			told = strncmp(said[i], name, 47) == 0 && said_result[i] == result;
		if (!told && known < 32)
		{
			strncpy_s(said[known], name, 47);
			said_result[known] = result;
			count.store(known + 1);
			say("Frame Warp: the game asked for function %s of feature %u: result %u (0 is given, 31 is feature missing)", name, feature, result);
		}
	}
	if (result != 0 || name == nullptr || function == nullptr)
		return result;
	if (feature == sl::FEATURE_REFLEX && strcmp(name, "slReflexSleep") == 0)
	{
		if (function != reinterpret_cast<void *>(&on_reflex_sleep))
			g_reflex_sleep.store(reinterpret_cast<ReflexSleep *>(function));
		function = reinterpret_cast<void *>(&on_reflex_sleep);
		return result;
	}
	if (feature == sl::FEATURE_DLSS_G && strcmp(name, "slDLSSGGetState") == 0)
	{
		if (function != reinterpret_cast<void *>(&on_dlssg_get_state))
			g_dlssg_get_state = reinterpret_cast<DlssgGetState *>(function);
		function = reinterpret_cast<void *>(&on_dlssg_get_state);
		return result;
	}
	if (feature == sl::FEATURE_DLSS_G && strcmp(name, "slDLSSGSetOptions") == 0)
	{
		if (function != reinterpret_cast<void *>(&on_dlssg_set_options))
			g_dlssg_set_options = reinterpret_cast<DlssgSetOptions *>(function);
		function = reinterpret_cast<void *>(&on_dlssg_set_options);
		return result;
	}
	const struct
	{
		const char *name;
		SetMarker **real;
		SetMarker *ours;
	} wrapped[] = {{"slReflexSetMarker", &g_reflex_set_marker, &on_reflex_set_marker}, {"slPCLSetMarker", &g_pcl_set_marker, &on_pcl_set_marker}};
	for (const auto &one : wrapped)
	{
		if (strcmp(name, one.name) != 0)
			continue;
		if (function != reinterpret_cast<void *>(one.ours))
			*one.real = reinterpret_cast<SetMarker *>(function);
		function = reinterpret_cast<void *>(one.ours);
	}
	return result;
}

static UINT WINAPI on_get_raw_input_data(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT header_size)
{
	// A report of ours, passed on to the game under a made-up handle.
	if ((reinterpret_cast<uintptr_t>(input) & MADE_UP_MASK) == MADE_UP)
	{
		const uint64_t report = reinterpret_cast<uintptr_t>(input) & ~MADE_UP_MASK, newest = g_arrived_count.load(std::memory_order_acquire);
		const UINT whole = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
		if (report == 0 || report > newest || newest - report >= ARRIVED - 2 || size == nullptr || header_size != sizeof(RAWINPUTHEADER) ||
			(command != RID_INPUT && command != RID_HEADER))
		{
			SetLastError(ERROR_INVALID_HANDLE);
			return static_cast<UINT>(-1);
		}
		if (data == nullptr)
		{
			*size = whole;
			return 0;
		}
		if (*size < whole)
		{
			*size = whole;
			SetLastError(ERROR_INSUFFICIENT_BUFFER);
			return static_cast<UINT>(-1);
		}
		const Arrived &one = g_arrived[report % ARRIVED];
		memcpy(data, &one, whole);
		if (command == RID_INPUT && report > g_game_took.load(std::memory_order_relaxed) && one.for_game)
		{
			if ((one.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
				count_mouse_once(reinterpret_cast<uintptr_t>(input), one.us, one.mouse.lLastX, one.mouse.lLastY);
			took(report);
			handed_out(report, now_us(), GetCurrentThreadId(), false);
		}
		return whole;
	}
	const UINT result = g_get_raw_input_data(input, command, data, size, header_size);
	if (command == RID_INPUT && data != nullptr && result != static_cast<UINT>(-1) && result >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE))
	{
		const RAWINPUT *raw = static_cast<const RAWINPUT *>(data);
		if (raw->header.dwType == RIM_TYPEMOUSE && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
			count_mouse_once(reinterpret_cast<uintptr_t>(input), now_us(), raw->data.mouse.lLastX, raw->data.mouse.lLastY);
	}
	return result;
}

// A game that reads raw input in batches (GetRawInputBuffer: UnityPlayer.dll does), while the add-on holds its
// registration: the reports kept since the game last read are put into the game's buffer here, as RAWINPUT records
// (the mouse's only: the only kind the add-on's window is registered for), each under a made-up handle as the
// reports of a game that reads one at a time are (see mouse_proc). The window's message for the first report of a
// batch has that report read through GetRawInputData; the rest of the batch is emptied here. A report is handed
// out once and counted into the totals once, in order. What does not fit stays for the next read.
// (Semantics of the system's call: no size or a wrong header size is an invalid parameter; no data asks for the
// size the pending reports need (48 bytes for one mouse record) or 0; no pending report is 0 with size 0; too
// small for even one record is ERROR_INSUFFICIENT_BUFFER, nothing taken. On success size is left as the caller's.)
static UINT served_batch(PRAWINPUT data, PUINT size)
{
	const uint64_t newest = g_arrived_count.load(std::memory_order_acquire), took_before = g_game_took.load(std::memory_order_acquire);
	uint64_t oldest = took_before + 1;
	if (newest >= ARRIVED - 2 && oldest < newest - (ARRIVED - 2) + 1)
		oldest = newest - (ARRIVED - 2) + 1;
	auto pending = [&](uint64_t report) { return report >= oldest && report <= newest && g_arrived[report % ARRIVED].for_game; };
	if (data == nullptr)
	{
		*size = 0;
		for (uint64_t r = oldest; r <= newest; r++)
			if (pending(r))
			{
				*size = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
				break;
			}
		return 0;
	}
	// (As the system counts the window as foreground or not for each record: the same as the posted message's wParam.)
	bool front = false;
	if (const HWND focus = GetForegroundWindow())
	{
		DWORD process = 0;
		GetWindowThreadProcessId(focus, &process);
		front = process == GetCurrentProcessId();
	}
	const UINT capacity = *size;
	UINT used = 0, count = 0;
	uint64_t last = 0;
	BYTE *const out = reinterpret_cast<BYTE *>(data);
	for (uint64_t r = oldest; r <= newest; r++)
	{
		if (!pending(r))
			continue;
		if (used + sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) > capacity)
			break;
		const Arrived &one = g_arrived[r % ARRIVED];
		RAWINPUT *const raw = reinterpret_cast<RAWINPUT *>(out + used);
		memset(raw, 0, sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE));
		// (The device is the mouse the report came from, as in the system's own batches: the game may know its
		// devices. A batch carries its reports' data itself; no handle of the add-on's is needed here.)
		raw->header = one.header;
		raw->header.dwType = RIM_TYPEMOUSE;
		raw->header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
		raw->header.wParam = front ? RIM_INPUT : RIM_INPUTSINK;
		raw->data.mouse = one.mouse;
		// (Keyed on the made-up handle the window's message for this report carries: each report counts once.)
		if ((one.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
			count_mouse_once(MADE_UP | r, one.us, one.mouse.lLastX, one.mouse.lLastY);
		used = (used + raw->header.dwSize + static_cast<UINT>(sizeof(ULONG_PTR)) - 1) & ~(static_cast<UINT>(sizeof(ULONG_PTR)) - 1);
		last = r;
		count++;
	}
	if (count != 0)
	{
		took(last);
		g_passed_on += count;
		const uint64_t now = now_us();
		g_last_report_us.store(now, std::memory_order_relaxed);
		handed_out(last, now, GetCurrentThreadId(), true);
		return count;
	}
	// (Nothing written: none pending, or not room for even one record, which is the system's insufficient buffer.)
	*size = 0;
	if (capacity < sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE))
		for (uint64_t r = oldest; r <= newest; r++)
			if (pending(r))
			{
				*size = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
				SetLastError(ERROR_INSUFFICIENT_BUFFER);
				return static_cast<UINT>(-1);
			}
	return 0;
}

// A game that reads raw input in batches, while the add-on does not hold its registration: every report in the
// game's own batch is counted into the totals once, in order, so the guessed camera still follows the mouse. The
// batch is passed through unchanged. Counts are keyed on the batch's own handle-less order: consecutive reports of
// one batch are distinct reports and each counts; the same batch read twice would double-count, which no reader does.
static UINT WINAPI on_get_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header_size)
{
	if (g_batch_owned.load(std::memory_order_relaxed))
	{
		if (size == nullptr || header_size != sizeof(RAWINPUTHEADER))
		{
			SetLastError(ERROR_INVALID_PARAMETER);
			return static_cast<UINT>(-1);
		}
		return served_batch(data, size);
	}
	const UINT result = g_get_raw_input_buffer(data, size, header_size);
	if (result != static_cast<UINT>(-1) && data != nullptr && size != nullptr && header_size == sizeof(RAWINPUTHEADER))
	{
		uint32_t count = 0;
		for (BYTE *at = reinterpret_cast<BYTE *>(data); count < result;)
		{
			const RAWINPUT *raw = reinterpret_cast<const RAWINPUT *>(at);
			if (raw->header.dwSize == 0)
				break;
			if (raw->header.dwType == RIM_TYPEMOUSE && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
			{
				// (Keyed on the first report's address plus its index: the same report in the same batch buffer
				// read again within the guard window is not counted twice; a fresh batch elsewhere counts.)
				count_mouse_once(reinterpret_cast<uintptr_t>(at), now_us(), raw->data.mouse.lLastX, raw->data.mouse.lLastY);
			}
			at += raw->header.dwSize;
			count++;
		}
		if (count != 0)
			g_raw_readers.store(true);
	}
	return result;
}

// Another module in the game that reads the game's raw input for itself (Cyber Engine Tweaks does, for its keys):
// it meets the made-up handles too, and the system knows nothing of them. It is given the kept report, and is not
// counted as the game reading it.
static GetRawInputDataFn *g_others_get_raw_input_data = nullptr;
static UINT WINAPI on_others_get_raw_input_data(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT header_size)
{
	if ((reinterpret_cast<uintptr_t>(input) & MADE_UP_MASK) != MADE_UP)
		return g_others_get_raw_input_data(input, command, data, size, header_size);
	const uint64_t report = reinterpret_cast<uintptr_t>(input) & ~MADE_UP_MASK, newest = g_arrived_count.load(std::memory_order_acquire);
	const UINT whole = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
	if (report == 0 || report > newest || newest - report >= ARRIVED - 2 || size == nullptr || header_size != sizeof(RAWINPUTHEADER) ||
		(command != RID_INPUT && command != RID_HEADER))
	{
		SetLastError(ERROR_INVALID_HANDLE);
		return static_cast<UINT>(-1);
	}
	if (data == nullptr)
	{
		*size = whole;
		return 0;
	}
	if (*size < whole)
	{
		*size = whole;
		SetLastError(ERROR_INSUFFICIENT_BUFFER);
		return static_cast<UINT>(-1);
	}
	memcpy(data, &g_arrived[report % ARRIVED], whole);
	return whole;
}

// --- Import table entries ----------------------------------------------------

// Points `module`'s import of `name` from `dll` at `ours` (null: at nothing
// new); what it pointed at before, or null if there is no such import.
static void *redirect(HMODULE module, const char *dll, const char *name, void *ours)
{
	const auto base = reinterpret_cast<uint8_t *>(module);
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return nullptr;
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	const IMAGE_DATA_DIRECTORY &directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (directory.VirtualAddress == 0)
		return nullptr;
	for (auto imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + directory.VirtualAddress); imports->Name != 0; imports++)
	{
		if (_stricmp(reinterpret_cast<const char *>(base + imports->Name), dll) != 0 || imports->OriginalFirstThunk == 0)
			continue;
		auto names = reinterpret_cast<const IMAGE_THUNK_DATA *>(base + imports->OriginalFirstThunk);
		auto slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imports->FirstThunk);
		for (; names->u1.AddressOfData != 0; names++, slots++)
		{
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
				continue;
			const auto by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
			if (strcmp(by_name->Name, name) != 0)
				continue;
			void *before = reinterpret_cast<void *>(slots->u1.Function);
			if (ours == nullptr)
				return before;
			DWORD protection = 0;
			if (!VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &protection))
				return nullptr;
			slots->u1.Function = reinterpret_cast<ULONG_PTR>(ours);
			VirtualProtect(&slots->u1.Function, sizeof(void *), protection, &protection);
			return before;
		}
	}
	return nullptr;
}

static bool g_redirected = false;

// Raw input read by a helper DLL of the game (SDL2.dll, UnityPlayer.dll, an engine's input DLL ...): its calls
// through USER32 are pointed at the add-on too, so that a mouse registration taken over for the add-on's window
// still hands the game its reports, and so that what the game reads is what the guessed camera counts.
// Streamline games (Cyberpunk 2077) are not touched: there the main exe's imports are all that is needed.
// Called again from the present now and then for DLLs loaded after the add-on.
static void redirect_input_of_helpers()
{
	if (GetModuleHandleW(L"sl.interposer.dll") != nullptr)
		return;
	if (g_get_raw_input_data == nullptr || g_register_raw_input_devices == nullptr)
		return;
	HMODULE modules[1024];
	DWORD needed = 0;
	if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed))
		return;
	if (needed > sizeof(modules))
		needed = sizeof(modules);
	wchar_t exe[MAX_PATH] = {};
	const DWORD exe_len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
	if (exe_len == 0 || exe_len >= MAX_PATH)
		return;
	std::wstring folder(exe, exe_len);
	const size_t slash = folder.find_last_of(L"\\/");
	if (slash == std::wstring::npos)
		return;
	folder.resize(slash + 1);
	const HMODULE game = GetModuleHandleW(nullptr);
	for (DWORD i = 0; i < needed / sizeof(HMODULE); i++)
	{
		const HMODULE module = modules[i];
		if (module == nullptr || module == game || module == g_module || module == g_reshade_module)
			continue;
		if (GetProcAddress(module, "ReShadeRegisterAddon") != nullptr)
			continue;
		wchar_t path[MAX_PATH] = {};
		const DWORD len = GetModuleFileNameW(module, path, MAX_PATH);
		if (len == 0 || len >= MAX_PATH || len <= folder.size() || _wcsnicmp(path, folder.c_str(), folder.size()) != 0)
			continue;
		const wchar_t *name = path + folder.size();
		if (_wcsicmp(name, L"cyber_engine_tweaks.asi") == 0)
			continue;
		// (Batched reads are hooked too: the batches are served from the kept reports while the add-on holds the
		// registration (see served_batch), and counted otherwise. A hook counts as a reader once: later passes see
		// the entry pointing at the add-on already. The real function is known before any thread can reach ours.)
		void *const buffer_before = redirect(module, "USER32.dll", "GetRawInputBuffer", nullptr);
		const bool buffer = buffer_before != nullptr;
		bool touched = false;
		if (buffer)
		{
			if (g_get_raw_input_buffer == nullptr)
				g_get_raw_input_buffer = reinterpret_cast<GetRawInputBufferFn *>(buffer_before);
			if (buffer_before != reinterpret_cast<void *>(&on_get_raw_input_buffer))
			{
				redirect(module, "USER32.dll", "GetRawInputBuffer", reinterpret_cast<void *>(&on_get_raw_input_buffer));
				g_raw_buffer_used.store(true);
				g_raw_batch_readers.fetch_add(1);
				g_raw_readers.store(true);
				touched = true;
			}
		}
		void *before = redirect(module, "USER32.dll", "GetRawInputData", nullptr);
		if (before != nullptr && before != reinterpret_cast<void *>(&on_get_raw_input_data))
		{
			// (The real function is known before the entry points at ours: another thread may be calling.)
			if (g_get_raw_input_data == nullptr)
				g_get_raw_input_data = reinterpret_cast<GetRawInputDataFn *>(before);
			redirect(module, "USER32.dll", "GetRawInputData", reinterpret_cast<void *>(&on_get_raw_input_data));
			// (A module that reads in batches reads its window's own report with this too: part of that one reader.
			// Only a module that reads single reports alone is another reader.)
			if (!buffer)
				g_raw_other_readers.fetch_add(1);
			g_raw_readers.store(true);
			touched = true;
		}
		before = redirect(module, "USER32.dll", "RegisterRawInputDevices", nullptr);
		if (before != nullptr && before != reinterpret_cast<void *>(&on_register_raw_input_devices))
		{
			if (g_register_raw_input_devices == nullptr)
				g_register_raw_input_devices = reinterpret_cast<RegisterRawInputDevicesFn *>(before);
			redirect(module, "USER32.dll", "RegisterRawInputDevices", reinterpret_cast<void *>(&on_register_raw_input_devices));
			touched = true;
		}
		if (touched)
			say("Frame Warp: %ls is part of the game's input: its mouse's raw input calls pass through the add-on%s", name,
				buffer ? " (it reads raw input in batches: they are counted for the guessed camera, or served from the add-on's kept reports once it holds the mouse's registration)" : "");
	}
}

static void redirect_all()
{
	if (g_redirected)
		return;
	g_redirected = true;
	const HMODULE game = GetModuleHandleW(nullptr);
	// (The real functions even when the game's own exe does not import them: a helper DLL may.)
	if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"))
	{
		if (g_get_raw_input_data == nullptr)
			g_get_raw_input_data = reinterpret_cast<GetRawInputDataFn *>(GetProcAddress(user32, "GetRawInputData"));
		if (g_register_raw_input_devices == nullptr)
			g_register_raw_input_devices = reinterpret_cast<RegisterRawInputDevicesFn *>(GetProcAddress(user32, "RegisterRawInputDevices"));
		if (g_get_raw_input_buffer == nullptr)
			g_get_raw_input_buffer = reinterpret_cast<GetRawInputBufferFn *>(GetProcAddress(user32, "GetRawInputBuffer"));
	}
	if (void *const buffer_before = redirect(game, "USER32.dll", "GetRawInputBuffer", nullptr))
	{
		// (The game's own batched reads: its registration is taken over when these are the only reads that pass
		// through the add-on, and the batches are then served from the kept reports; see start_mouse.)
		g_raw_buffer_used.store(true);
		g_raw_batch_readers.fetch_add(1);
		g_raw_readers.store(true);
		redirect(game, "USER32.dll", "GetRawInputBuffer", reinterpret_cast<void *>(&on_get_raw_input_buffer));
		say("Frame Warp: the game reads the mouse's raw input in batches (GetRawInputBuffer): they are counted for the guessed camera, or served from the add-on's kept reports once it holds the mouse's registration");
	}
	const struct
	{
		const char *dll, *name;
		void **real;
		void *ours;
	} imports[] = {
		{"sl.interposer.dll", "slSetConstants", reinterpret_cast<void **>(&g_set_constants), reinterpret_cast<void *>(&on_set_constants)},
		{"sl.interposer.dll", "slSetTag", reinterpret_cast<void **>(&g_set_tag), reinterpret_cast<void *>(&on_set_tag)},
		{"sl.interposer.dll", "slEvaluateFeature", reinterpret_cast<void **>(&g_evaluate_feature), reinterpret_cast<void *>(&on_evaluate_feature)},
		{"sl.interposer.dll", "slGetFeatureFunction", reinterpret_cast<void **>(&g_get_feature_function), reinterpret_cast<void *>(&on_get_feature_function)},
		{"sl.interposer.dll", "slIsFeatureSupported", reinterpret_cast<void **>(&g_is_feature_supported), reinterpret_cast<void *>(&on_is_feature_supported)},
		{"sl.interposer.dll", "slIsFeatureLoaded", reinterpret_cast<void **>(&g_is_feature_loaded), reinterpret_cast<void *>(&on_is_feature_loaded)},
		{"sl.interposer.dll", "slSetFeatureLoaded", reinterpret_cast<void **>(&g_set_feature_loaded), reinterpret_cast<void *>(&on_set_feature_loaded)},
		{"USER32.dll", "GetRawInputData", reinterpret_cast<void **>(&g_get_raw_input_data), reinterpret_cast<void *>(&on_get_raw_input_data)},
		{"USER32.dll", "RegisterRawInputDevices", reinterpret_cast<void **>(&g_register_raw_input_devices),
			reinterpret_cast<void *>(&on_register_raw_input_devices)},
	};
	char found[512] = "", missing[512] = "";
	for (const auto &import : imports)
	{
		// (The real function is known before the entry points at ours: another thread may be calling.)
		void *before = redirect(game, import.dll, import.name, nullptr);
		if (before != nullptr)
		{
			*import.real = before;
			redirect(game, import.dll, import.name, import.ours);
			if (strcmp(import.name, "GetRawInputData") == 0)
			{
				g_raw_readers.store(true);
				// (An exe that reads in batches and reads a window's report singly is still one reader: the batch
				// reader, counted above. Only an exe without the batch import is a reader of single reports.)
				if (g_raw_batch_readers.load(std::memory_order_relaxed) == 0)
					g_raw_other_readers.fetch_add(1);
			}
		}
		char *list = before != nullptr ? found : missing;
		strcat_s(list, 512, list[0] != 0 ? ", " : "");
		strcat_s(list, 512, import.name);
	}
	say("Frame Warp: the game's calls now pass through the add-on: %s%s%s", found[0] != 0 ? found : "none",
		missing[0] != 0 ? "; not imported by the game itself: " : "", missing);
	// (For the record only: the game's reads of an Xbox pad.)
	for (const char *dll : {"xinput9_1_0.dll", "xinput1_4.dll", "xinput1_3.dll"})
	{
		void *before = g_xinput_get_state == nullptr ? redirect(game, dll, "XInputGetState", nullptr) : nullptr;
		if (before != nullptr)
		{
			g_xinput_get_state = reinterpret_cast<XInputGetStateFn *>(before);
			redirect(game, dll, "XInputGetState", reinterpret_cast<void *>(&on_xinput_get_state));
			say("Frame Warp: the game's reads of an Xbox pad pass through the add-on too (%s), for the record", dll);
		}
	}
	if (const HMODULE tweaks = GetModuleHandleW(L"cyber_engine_tweaks.asi"))
	{
		void *before = redirect(tweaks, "USER32.dll", "GetRawInputData", nullptr);
		if (before != nullptr)
		{
			g_others_get_raw_input_data = reinterpret_cast<GetRawInputDataFn *>(before);
			redirect(tweaks, "USER32.dll", "GetRawInputData", reinterpret_cast<void *>(&on_others_get_raw_input_data));
			say("Frame Warp: Cyber Engine Tweaks reads the mouse's reports too: it is given the add-on's as well");
		}
	}
	// (Before the mouse is started: a helper DLL that already registered for the mouse is then safe to take over.)
	redirect_input_of_helpers();
}

// --- The warp, at the present --------------------------------------------------

// One warp's own things: there are four, used in turn.
struct Own
{
	views::Pose profile = {};
	ComPtr<ID3D12CommandAllocator> allocator;
	uint64_t sent = 0;
	// The two cameras as NVIDIA's runtime reads them when the card runs the
	// warp (Latewarp.MatrixBuffer), and what it takes to write them once more
	// at that moment, with the mouse as it is then. (Under g_late_lock.)
	ComPtr<ID3D12Resource> buffer;
	float *map = nullptr;
	Axes axes = {};
	float view_to_clip[16] = {};
	double per_count[2] = {};
	int64_t base[2] = {};
	// The camera the picture was drawn with, if that is not `axes` (a picture frame generation made: see g_fg_test),
	// and how much earlier than now the mouse is read for it.
	Axes rendered = {};
	uint64_t earlier_us = 0, floor_us = 0;
	// The aimed camera's projection (wider than the drawn one's when the view is zoomed out), and whether the
	// picture is a frozen one: its camera may then stand any distance from where it was drawn.
	float clip_aimed[16] = {};
	bool any_distance = false;
	// The report the game drew the frame from.
	uint64_t took = 0;
	// (again_reads: a game that hands over no camera whose mouse is read as the game reads it; the aim again at the
	// gate compares the newest count read with base, the count the frame was drawn from.)
	bool again = false, again_mouse = false, again_reads = false, moving = false;
	// (again_reads: the number of mouse reads the frame's own sums are of: the input delay never looks further back.)
	uint64_t again_floor = 0;
	// The stick: whether it is read again when the card gets to the warp; the sum in the frame's camera; what it
	// had turned by at the present; and the time the picture's camera is of.
	bool stick = false;
	double stick_base[2] = {}, stick_was[2] = {};
	uint64_t stick_floor_us = 0;
	uint64_t handed_us = 0, aimed_us = 0;
	// When the game handed over the camera of the frame (0: not known, or not a frame of the game's own).
	uint64_t camera_us = 0;
	// The turn as it was at the present, and when its frame was simulated.
	double turn[2] = {};
	uint64_t simulated_us = 0;
	// Movement in the warp: which camera handed over the frame was drawn with, and where that one stands.
	bool place = false;
	uint64_t handed = 0;
	double pos[3] = {};
	// The game's own next camera (Streamline 1.x; see aim_next_camera): whether the present aims at it, the number of
	// the frame its camera is looked for after, the one last used (0: none), and where the picture's camera stands.
	bool aim_next = false, next_has_pos = false;
	uint32_t next_after = 0, next_used = 0;
	double next_pos[3] = {};
	// The warp maps each pixel's ray in one step, with no depth read: the target camera stands where the picture's
	// camera stands (see pure_turn). The gate may then only re-aim at cameras that stay in that place.
	bool rotation_only = false;
	// How far ahead of the game's own camera the frame was drawn.
	double lead[2] = {};
	// (The stop log: the camera the latest aim points the picture at, the turn it was made by, and how far ahead of
	// the game's own camera that is. Written with the aim; not copied by copy_aim.)
	Axes aim_target = {};
	double aim_turn[2] = {};
	double aim_ahead = 0;
	double aim_shift[3] = {};
	// One of the add-on's own frames between the game's (not counted with the warps of the game's frames).
	bool extra = false;
	// The three pictures of the pass that works out the HUD's cover, as the card is shown them.
	ComPtr<ID3D12DescriptorHeap> views;
};
static Own g_own[4];
static uint64_t g_warps = 0;
// NVIDIA's own plugin has the card wait, right before the warp, on a fence
// that is signalled once the newest camera is in the buffer. So here: the
// card waits at a gate before each warp, and the thread that watches the
// card writes the buffer again and opens the gate the moment the card gets
// there. A gate that is not opened in a quarter of a second is opened anyway.
static CRITICAL_SECTION g_late_lock;
static ComPtr<ID3D12Fence> g_gate;
static uint64_t g_gates = 0, g_gate_at_us[64] = {};
static std::atomic<uint64_t> g_late_count{0}, g_late_sum_us{0}, g_gates_forced{0};
static ComPtr<ID3D12GraphicsCommandList> g_list;
// (True between a successful Reset and a successful Close: a list already closed is not closed again, which the
// debug layer reports as an error.)
static bool g_list_open = false;
// The list above as the card's queue takes it: what ReShade's wrapper holds.
static ID3D12CommandList *g_list_inside = nullptr;
static thread_local bool t_making_list = false;
static ComPtr<ID3D12Device> g_list_device;
static ComPtr<ID3D12Fence> g_fence;
static uint64_t g_sent = 0;
static HANDLE g_done = nullptr;

static ComPtr<ID3D12Resource> g_colour, g_output;
static uint64_t g_picture_like[3] = {};
static Latewarp g_warp;
static int g_failures = 0;
static bool g_said_format = false, g_said_first = false;
// (Once each: a step before the warp that let the present go by without a word.)
static bool g_said_back = false, g_said_queue = false, g_said_own = false, g_said_output = false, g_said_frozen = false, g_said_colour = false,
	g_said_reset = false, g_said_wait = false, g_said_close = false, g_said_bridge = false, g_said_plain_wait = false, g_said_forget_wait = false;

// Since the last line in the log.
struct Stats
{
	uint64_t warped = 0, still = 0, off = 0, untold = 0, no_camera = 0, no_depth = 0, cut = 0, failed = 0, fresh = 0, fresh_reports = 0, hud = 0;
	uint64_t walked = 0, masked = 0, led = 0, turn_only = 0;
	uint64_t no_back = 0, no_queue = 0, no_own = 0, no_output = 0, no_frozen = 0, no_colour = 0, no_reset = 0, no_wait = 0, no_close = 0, remakes = 0;
	// (The game's own next camera as the target: of the warped frames, and the presents that waited at the gate for one.)
	uint64_t nxt = 0, nxt_wait = 0;
	double lead_sum = 0;
	double angle_sum = 0, angle_most = 0, age_sum_ms = 0, walk_sum = 0, walk_most = 0;
	double nxt_angle_sum = 0, nxt_angle_most = 0;
};
static Stats g_stats;
static uint64_t g_last_line_us = 0, g_last_presents = 0;

// How long after a warp was aimed (the mouse read, the list handed to the
// queue) the card had finished it: a thread waits on the fence for each.
static std::atomic<uint64_t> g_sent_known{0}, g_sent_at_us[64];
// For the counter on screen: of each present, when the game began to simulate
// its frame (0: not known) and whether it was warped. From those and the time
// the card was done: how old the mouse in the picture is when the card has
// finished it, as the game made it and as shown.
static std::atomic<uint64_t> g_sent_simulated_us[64], g_sent_gate[64];
// What each signal on the fence marks: 0 a frame as the game made it, 1 the
// card about to run a warp (it waits at the gate), 2 a warp done. And whose.
static std::atomic<uint8_t> g_sent_kind[64], g_sent_slot[64];
static std::atomic<float> g_osd_game_ms{0}, g_osd_warp_ms{0};
// Indexed by the final fence signal for a picture. The GPU gate may replace
// the initial mouse selection right up until it releases the warp.
static std::atomic<uint64_t> g_completed_us[64]{}, g_warp_report[64]{};
static std::atomic<pc_latency::Reading> g_latency{};
static std::atomic<uint64_t> g_latency_at{0};
static std::atomic<bool> g_latency_reset{true};

static pc_latency::Reading latency_now()
{
	const uint64_t stamp = g_latency_at.load();
	return stamp && now_us() - stamp < 1500000 ? g_latency.load() : pc_latency::Reading{};
}
static std::atomic<bool> g_osd_trusted{false};
// Whether the fallback (a game without Streamline) is holding its warp back because the turn per count has not been
// measured and trusted yet: the layer's own extra frames wait for the same thing (see cal_trusted).
static std::atomic<bool> g_fallback_untrusted{false};
// The frame being presented: without its HUD, and the HUD (null: the game did not hand them over).
static ComPtr<ID3D12Resource> g_present_hudless, g_present_ui;
static ID3D12Resource *g_present_held[2] = {};
static uint32_t g_present_held_state[2] = {};
static bool g_said_hud = false, g_said_no_hud = false;
static bool g_signalled = false;

// The HUD's cover, worked out. (This step is the add-on's, not NVIDIA's.)
// NVIDIA's runtime leaves the HUD where it is given three pictures: the frame
// with the HUD, the frame without it, and how much the HUD covers each pixel.
// This game hands over the second only. The third is worked out from the
// other two, per pixel: where the two differ the HUD covers the pixel (1),
// where they are the same it does not (0). Not the least alpha that would
// turn one into the other: that left translucent and anti-aliased HUD
// pixels only partly covered, and the warp dragged them with the picture.
static const char COVER_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"RWTexture2D<float4> cover : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 b = saturate(shown[id.xy].rgb), h = saturate(scene[id.xy].rgb);\n"
	"	float3 apart = abs(b - h);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	float a = smoothstep(1.5 / 255.0, 4.0 / 255.0, gap);\n"
	"	cover[id.xy] = float4(0.0, 0.0, 0.0, a);\n"
	"}\n";
// What the camera holds: the gun and the arms. (Filling the mask is the
// add-on's; the mask is NVIDIA's: Latewarp.NoWarpMask, a pixel marked in it
// is left where it is.) The game hands over no such mask. What the camera
// holds is drawn nearer than the rest of the world, so the mask is filled
// from the frame's depth: everything nearer than a distance that is set per
// game, in metres, in framewarp-gun.txt next to the add-on (default 0.75, 0 disables).
static const char MASK_SOURCE[] =
	"Texture2D<float> depth : register(t0);\n"
	"RWTexture2D<float> mask : register(u0);\n"
	"cbuffer how : register(b0) { float nearest; float inverted; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float d = depth[id.xy];\n"
	"	bool held = inverted > 0.5 ? d > nearest : d < nearest;\n"
	"	mask[id.xy] = held ? 1.0 : 0.0;\n"
	"}\n";
// The HUD on a picture frame generation made. (These two steps are the add-on's, not NVIDIA's.) Such a picture has
// the HUD in it and the game hands over none without. What the HUD added to the game's last frame (that frame with
// the HUD less that frame without it) is kept, and taken off the made picture: that is its picture without the HUD,
// as near as it can be had. NVIDIA's runtime is then given the same three pictures as for a frame of the game's.
static const char APART_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"RWTexture2D<float4> apart : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 d = shown[id.xy].rgb - scene[id.xy].rgb;\n"
	"	float gap = max(abs(d.r), max(abs(d.g), abs(d.b)));\n"
	"	apart[id.xy] = float4(d * smoothstep(1.5 / 255.0, 4.0 / 255.0, gap), 1.0);\n"
	"}\n";
static const char UNHUD_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> apart : register(t1);\n"
	"RWTexture2D<float4> scene : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	scene[id.xy] = float4(max(made[id.xy].rgb - apart[id.xy].rgb, 0.0), 1.0);\n"
	"}\n";
// The game's picture without the HUD (or its HUD layer) stretched into the layer's copy, the back buffer's size. For a
// game that hands the picture over at another size than the buffer it is shown in (drawn at another scale): NVIDIA's
// runtime and the cover read the picture as the frame's size. Bilinear, by texel centres, edges held at the last texel.
static const char STRETCH_SOURCE[] =
	"Texture2D<float4> from : register(t0);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"cbuffer how : register(b0) { float from_w; float from_h; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	into.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	float2 at = (float2(id.xy) + 0.5) * float2(from_w / float(w), from_h / float(h)) - 0.5;\n"
	"	float2 lo = floor(at);\n"
	"	float2 f = at - lo;\n"
	"	int2 last = int2(from_w, from_h) - 1;\n"
	"	int2 a = clamp(int2(lo), int2(0, 0), last);\n"
	"	int2 b = clamp(int2(lo) + 1, int2(0, 0), last);\n"
	"	float4 c00 = from[uint2(a.x, a.y)];\n"
	"	float4 c10 = from[uint2(b.x, a.y)];\n"
	"	float4 c01 = from[uint2(a.x, b.y)];\n"
	"	float4 c11 = from[uint2(b.x, b.y)];\n"
	"	into[id.xy] = lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);\n"
	"}\n";
// The HUD's cover when the frame without the HUD is a picture of another size than the frame (the game drew the
// scene at another scale, see STRETCH_SOURCE). Compared texel for texel at the frame's size, the stretched picture
// differs from the frame at every scene edge (the game's upscale is not the add-on's bilinear one), and that
// difference is not the HUD. So the two are first compared at the small picture's size, a cell of the frame at a
// time: the frame's cell averaged, against the small picture's texel. An upscaled scene still differs from the small
// picture at its own edges, by a share of their contrast; only a difference beyond that share, or beyond a floor,
// counts (as "gate", 0..1, in alpha, at the small picture's size).
static const char GATE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> held : register(t1);\n"
	"RWTexture2D<float4> gate : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint hw, hh;\n"
	"	held.GetDimensions(hw, hh);\n"
	"	if (id.x >= hw || id.y >= hh)\n"
	"		return;\n"
	"	uint w, h;\n"
	"	shown.GetDimensions(w, h);\n"
	"	uint x0 = min(id.x * w / hw, w - 1);\n"
	"	uint x1 = max(x0 + 1, min((id.x + 1) * w / hw, w));\n"
	"	uint y0 = min(id.y * h / hh, h - 1);\n"
	"	uint y1 = max(y0 + 1, min((id.y + 1) * h / hh, h));\n"
	"	float3 sum = 0.0;\n"
	"	for (uint y = y0; y < y1; y++)\n"
	"		for (uint x = x0; x < x1; x++)\n"
	"			sum += shown.Load(int3(x, y, 0)).rgb;\n"
	"	float3 avg = sum / float((x1 - x0) * (y1 - y0));\n"
	"	float3 here = held.Load(int3(id.xy, 0)).rgb;\n"
	"	float3 apart = abs(avg - here);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	float3 least = here, most = here;\n"
	"	int2 last = int2(hw, hh) - 1;\n"
	"	for (int dy = -1; dy <= 1; dy++)\n"
	"		for (int dx = -1; dx <= 1; dx++)\n"
	"		{\n"
	"			float3 v = held.Load(int3(clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), last), 0)).rgb;\n"
	"			least = min(least, v);\n"
	"			most = max(most, v);\n"
	"		}\n"
	"	float3 spans = most - least;\n"
	"	float range = max(spans.r, max(spans.g, spans.b));\n"
	"	float excess = gap - max(8.0 / 255.0, 0.4 * range);\n"
	"	gate[id.xy] = float4(0.0, 0.0, 0.0, saturate(excess / (8.0 / 255.0)));\n"
	"}\n";
// The cover for that case, at the frame's size: the gate's cell (the one the frame's pixel was averaged in) times
// the frame's own difference from the stretched picture (sharp, so the HUD's edges stay sharp). The cell's value is
// taken as it is, not pulled up smoothly between cells: pulled up bilinearly it never reached one at a cell's edge
// (three quarters at best), and the HUD's edge pixels (and all of a HUD line one or two pixels thin, which only has
// edge pixels) kept a quarter of the warp and trailed a ghost. A cell of the frame's that holds any HUD pixel is
// covered whole wherever the frame differs from the stretched picture there.
static const char GATE_COVER_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> gate : register(t2);\n"
	"RWTexture2D<float4> cover : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	cover.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	uint gw, gh;\n"
	"	gate.GetDimensions(gw, gh);\n"
	"	// (The gate's cell this pixel of the frame was averaged in, as GATE_SOURCE took it: x0 = cell * w / gw.)\n"
	"	int2 cell = int2(min(id.x * gw / w, gw - 1), min(id.y * gh / h, gh - 1));\n"
	"	float g = gate.Load(int3(cell, 0)).a;\n"
	"	float3 apart = abs(shown.Load(int3(id.xy, 0)).rgb - scene.Load(int3(id.xy, 0)).rgb);\n"
	"	float gap = max(apart.r, max(apart.g, apart.b));\n"
	"	cover[id.xy] = float4(0.0, 0.0, 0.0, saturate(smoothstep(1.5 / 255.0, 4.0 / 255.0, gap) * g));\n"
	"}\n";
// What the warp is given as its picture to warp, in that case: the game's own frame everywhere the cover is 0 (so
// outside the HUD the picture to warp and the picture shown are the same, and the warp moves the game's own sharp
// pixels as in the frame's own size), and the game's picture without the HUD under the HUD.
static const char FULL_SCENE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> cover : register(t2);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 s = shown.Load(int3(id.xy, 0));\n"
	"	float a = cover.Load(int3(id.xy, 0)).a;\n"
	"	into[id.xy] = float4(lerp(s.rgb, scene.Load(int3(id.xy, 0)).rgb, a), s.a);\n"
	"}\n";
// The same picture to warp when the game's own HUD layer is there as well (work_out_stretched's `layer`): the
// frame's own pixels wherever neither the layer nor the gate marks the pixel; the stretched picture wherever the
// layer has any alpha at all (a partial alpha is a mix of HUD and scene: the warp takes the scene from here and
// blends the HUD back in with that alpha, so the scene under a translucent HUD moves as it should), and wherever
// the gate says the layer missed a HUD pixel (the game's world-space objective marker, the soft edges of its HUD).
// The layer's own alpha stays the warp's cover (WarpInputs::uiColorAlpha).
static const char LAYER_FULL_SCENE_SOURCE[] =
	"Texture2D<float4> shown : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> gate : register(t2);\n"
	"Texture2D<float4> layer : register(t3);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 s = shown.Load(int3(id.xy, 0));\n"
	"	float marked = layer.Load(int3(id.xy, 0)).a > 0.0 ? 1.0 : 0.0;\n"
	"	float over = max(gate.Load(int3(id.xy, 0)).a, marked);\n"
	"	into[id.xy] = float4(lerp(s.rgb, scene.Load(int3(id.xy, 0)).rgb, over), s.a);\n"
	"}\n";
// Where the game's own cover of the HUD is had (Cyberpunk 2077), nothing is taken off the made picture: what the HUD
// added to one frame is not what it adds to the next (the minimap turns with the player), and what was left of it in
// the picture "without the HUD" was dragged along by the warp, as a ghost of the map beside the map. Under the HUD
// the picture without it is the game's own frame's, which has no HUD in it at all; everywhere else it is the made
// picture itself. (For the game's own picture of a frame this is that frame without its HUD, exactly: so no picture
// has to be told from another for it.) Where the HUD covers next to nothing it still adds light (the glow around
// its parts, which has no cover at all): there, what the HUD added to the game's frame is taken off the made
// picture. That glow is soft, so it comes off cleanly; left in, it moved with the camera on every made picture and
// stood still on the game's own. This step too is the add-on's, not NVIDIA's.
static const char SWAP_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> layer : register(t2);\n"
	"RWTexture2D<float4> under : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 with = layer[id.xy];\n"
	"	float3 without = scene[id.xy].rgb;\n"
	"	float3 off = max(made[id.xy].rgb - (with.rgb - without), 0.0);\n"
	"	under[id.xy] = float4(lerp(off, without, saturate(with.a * 16.0)), 1.0);\n"
	"}\n";
// HDR10: DLSS-G presents a complete picture, without a separate interpolated
// HUD-free texture. Supply the game's clean PQ scene under the UI and keep
// interpolated scenery elsewhere. This is the input to the warp, not its
// output. Latewarp gets the full fractional alpha separately on every frame.
static const char PQ_SCENE_SOURCE[] =
	"Texture2D<float4> made : register(t0);\n"
	"Texture2D<float4> scene : register(t1);\n"
	"Texture2D<float4> layer : register(t2);\n"
	"RWTexture2D<float4> under : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float3 rgb = layer[id.xy].a > 0.0 ? scene[id.xy].rgb : made[id.xy].rgb;\n"
	"	under[id.xy] = float4(rgb, 1.0);\n"
	"}\n";
// The HUD laid on a picture that has none in it (see "The HUD, laid on last").
static const char LAST_SOURCE[] =
	"Texture2D<float4> picture : register(t0);\n"
	"Texture2D<float4> layer : register(t1);\n"
	"Texture2D<float4> scene : register(t2);\n"
	"RWTexture2D<float4> shown : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 with = layer[id.xy];\n"
	"	shown[id.xy] = float4(saturate(with.rgb + (1.0 - with.a) * (picture[id.xy].rgb - scene[id.xy].rgb)), 1.0);\n"
	"}\n";
// A smear over the edge the warp had to make up. (The add-on's own, not NVIDIA's; asked for on 2026-12-12 to hide
// that edge better. Off at 0 in the menu.) When the picture is turned, the strip that comes into view at the
// screen's edge was never drawn: NVIDIA's runtime fills it in. Which pixels those are is worked out from the same
// two cameras its warp runs with (the card reads them from the same buffer, written as late as the warp's own):
// a pixel is made up where the place it came from lies outside the picture that was drawn. Those pixels, and a few
// next to them so that no line shows where they begin, are smeared along the way the picture moved, with what is
// drawn further in. Nothing else of the picture is touched, and the HUD is left out of it.
static const char SMEAR_SOURCE[] =
	"Texture2D<float4> picture : register(t0);\n"
	"Texture2D<float4> cover : register(t1);\n"
	"RWTexture2D<float4> smeared : register(u0);\n"
	"cbuffer cameras : register(b0) { row_major float4x4 to_drawn; row_major float4x4 from_drawn; };\n"
	"cbuffer how : register(b1) { float2 size; float far_z; float strength; float covered; float3 unused; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 here = picture[id.xy];\n"
	"	float2 at = float2(id.xy) + 0.5;\n"
	"	float2 ndc = float2(at.x / size.x * 2.0 - 1.0, 1.0 - at.y / size.y * 2.0);\n"
	"	float4 from = mul(float4(ndc, far_z, 1.0), to_drawn);\n"
	"	float2 came = from.w > 1e-6 ? from.xy / from.w : ndc * 4.0;\n"
	"	float2 moved = float2(came.x - ndc.x, ndc.y - came.y) * size * 0.5;\n"
	"	float shift = length(moved);\n"
	"	float over = max((abs(came.x) - 1.0) * size.x, (abs(came.y) - 1.0) * size.y) * 0.5;\n"
	"	float soft = max(3.0, shift * 0.2);\n"
	"	float made_up = smoothstep(-soft, soft, over) * (1.0 - covered * cover[id.xy].a);\n"
	"	if (made_up <= 0.001 || shift < 0.5)\n"
	"	{\n"
	"		smeared[id.xy] = here;\n"
	"		return;\n"
	"	}\n"
	"	float2 inward = -moved / shift;\n"
	"	float reach = min(max(shift, over) * (0.5 + strength), 240.0);\n"
	"	float noise = frac(52.9829189 * frac(dot(at, float2(0.06711056, 0.00583715))));\n"
	"	float3 sum = 0.0;\n"
	"	float weight = 0.0;\n"
	"	for (int i = 0; i < 16; i++)\n"
	"	{\n"
	"		float2 p = at + inward * reach * ((i + noise) / 16.0 * 1.5 - 0.5);\n"
	"		int2 q = clamp(int2(p), int2(0, 0), int2(size) - 1);\n"
	"		float w = 1.0 - covered * cover[q].a;\n"
	"		sum += picture[q].rgb * w;\n"
	"		weight += w;\n"
	"	}\n"
	"	float3 smear = weight > 0.01 ? sum / weight : here.rgb;\n"
	"	smeared[id.xy] = float4(lerp(here.rgb, smear, made_up), here.a);\n"
	"}\n";
static ComPtr<ID3D12RootSignature> g_smear_signature;
static ComPtr<ID3D12PipelineState> g_smear_pipeline;
static ComPtr<ID3D12Resource> g_smeared;
static uint64_t g_smeared_like[3] = {};
static bool g_smear_tried = false;
// How strong (the menu's "Edge blur"): 0 off.
static std::atomic<float> g_smear{0.0f};
static std::atomic<uint64_t> g_smears{0};
static ComPtr<ID3D12RootSignature> g_cover_signature, g_mask_signature, g_apart_signature, g_unhud_signature, g_swap_signature, g_last_signature;
static ComPtr<ID3D12PipelineState> g_cover_pipeline, g_mask_pipeline, g_apart_pipeline, g_unhud_pipeline, g_swap_pipeline, g_last_pipeline;
static ComPtr<ID3D12RootSignature> g_stretch_signature;
static ComPtr<ID3D12PipelineState> g_stretch_pipeline;
static ComPtr<ID3D12RootSignature> g_gate_signature, g_gate_cover_signature, g_full_scene_signature, g_layer_full_scene_signature;
static ComPtr<ID3D12PipelineState> g_gate_pipeline, g_gate_cover_pipeline, g_full_scene_pipeline, g_layer_full_scene_pipeline;
// (The cover's gate at the small picture's size, the picture to warp made whole at the frame's size, and the two
// before each: see turn_pictures.)
static ComPtr<ID3D12Resource> g_cover_gate, g_cover_gate_before[2], g_scene_full, g_scene_full_before[2];
static uint64_t g_cover_gate_like[3] = {}, g_full_like[3] = {};
static ComPtr<ID3D12RootSignature> g_pq_scene_signature;
static ComPtr<ID3D12PipelineState> g_pq_scene_pipeline;
// (A look at that step without frame generation: framewarp-swap-test.on next to the add-on.)
static std::atomic<bool> g_swap_test{false};
// What the HUD added to the game's last frame that was warped, and its cover; the frame's number; and the picture
// without the HUD of the picture being warped now.
static ComPtr<ID3D12Resource> g_fg_apart, g_fg_cover, g_fg_scene;
// The game's own HUD layer of that frame, where its alpha is the cover (and not one worked out).
static ComPtr<ID3D12Resource> g_fg_layer;
static uint64_t g_fg_like[3] = {};
static uint32_t g_fg_apart_of = 0xFFFFFFFFu;
static ComPtr<ID3D12Resource> g_cover, g_mask;
// (The two before each, and before the frame's own picture: see turn_pictures.)
static ComPtr<ID3D12Resource> g_colour_before[2], g_cover_before[2], g_mask_before[2];
static uint64_t g_mask_like[2] = {};
static bool g_passes_tried = false, g_passes = false;
static constexpr float DEFAULT_VIEWMODEL_METRES = 0.75f;
static constexpr const wchar_t *VIEWMODEL_FILE = L"framewarp-gun.txt";
static std::atomic<float> g_gun_metres{DEFAULT_VIEWMODEL_METRES};

static void load_viewmodel_distance(bool startup = false)
{
	const auto path = beside(VIEWMODEL_FILE);
	float metres = DEFAULT_VIEWMODEL_METRES;
	if (FILE *file = _wfsopen(path.c_str(), L"rb", _SH_DENYNO))
	{
		// Keep the previous behaviour for explicit zero and invalid overrides.
		if (fscanf(file, "%f", &metres) != 1 || !(metres > 0 && metres < 100))
			metres = 0;
		fclose(file);
	}
	else if (errno != ENOENT)
		return; // A temporarily locked file is not a request to reset the distance.
	if (g_gun_metres.exchange(metres) != metres || startup)
		say("Frame Warp: what is nearer than %.3f metres is left out of the warp (framewarp-gun.txt; 0: nothing)", metres);
}

// A compute pass that reads `reads` textures and writes one (and takes two numbers, if `numbers`).
static bool one_pass(const char *source, size_t size, const char *name, uint32_t reads, bool numbers, ComPtr<ID3D12RootSignature> &signature,
	ComPtr<ID3D12PipelineState> &pipeline)
{
	ID3D12Device *device = g_list_device.Get();
	ComPtr<ID3DBlob> code, errors, blob;
	if (FAILED(D3DCompile(source, size, name, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass '%s' did not compile: %s", name, errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	D3D12_DESCRIPTOR_RANGE ranges[2] = {};
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = reads;
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = reads;
	D3D12_ROOT_PARAMETER parameters[2] = {};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[0].DescriptorTable.NumDescriptorRanges = 2;
	parameters[0].DescriptorTable.pDescriptorRanges = ranges;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[1].Constants.ShaderRegister = 0;
	parameters[1].Constants.Num32BitValues = 2;
	D3D12_ROOT_SIGNATURE_DESC desc = {};
	desc.NumParameters = numbers ? 2 : 1;
	desc.pParameters = parameters;
	if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
		FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature))))
		return false;
	D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
	state.pRootSignature = signature.Get();
	state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	return SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&pipeline)));
}

// The shader-visible descriptor heaps of the add-on's own lists, one for each of the four slots. (Made again when
// the lists are remade, without touching the passes.)
static bool pass_heaps()
{
	for (Own &own : g_own)
	{
		// (Three for the cover's pass, two for the mask's, and three each for the three passes of frame generation's HUD.)
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		// (And for the black view: three for the picture of places, seven for the picture shown. Then four for the
		// step that puts the game's frame under the HUD of a made picture, and three for the edge's smear.)
		// (Then three at 20 for the gate, four at 32 for the gate's cover, four at 36 for the picture to warp, and
		// five at 40 for the picture to warp with the game's own HUD layer.)
		heap.NumDescriptors = 48;
		heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		if (FAILED(g_list_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&own.views))))
			return false;
	}
	return true;
}

static bool pass_objects()
{
	if (g_passes_tried)
		return g_passes;
	g_passes_tried = true;
	if (!one_pass(COVER_SOURCE, sizeof(COVER_SOURCE) - 1, "cover", 2, false, g_cover_signature, g_cover_pipeline) ||
		!one_pass(MASK_SOURCE, sizeof(MASK_SOURCE) - 1, "mask", 1, true, g_mask_signature, g_mask_pipeline) ||
		!one_pass(APART_SOURCE, sizeof(APART_SOURCE) - 1, "apart", 2, false, g_apart_signature, g_apart_pipeline) ||
		!one_pass(UNHUD_SOURCE, sizeof(UNHUD_SOURCE) - 1, "unhud", 2, false, g_unhud_signature, g_unhud_pipeline) ||
		!one_pass(STRETCH_SOURCE, sizeof(STRETCH_SOURCE) - 1, "stretch", 1, true, g_stretch_signature, g_stretch_pipeline) ||
		!one_pass(GATE_SOURCE, sizeof(GATE_SOURCE) - 1, "gate", 2, false, g_gate_signature, g_gate_pipeline) ||
		!one_pass(GATE_COVER_SOURCE, sizeof(GATE_COVER_SOURCE) - 1, "gate cover", 3, false, g_gate_cover_signature, g_gate_cover_pipeline) ||
		!one_pass(FULL_SCENE_SOURCE, sizeof(FULL_SCENE_SOURCE) - 1, "full scene", 3, false, g_full_scene_signature, g_full_scene_pipeline) ||
		!one_pass(LAYER_FULL_SCENE_SOURCE, sizeof(LAYER_FULL_SCENE_SOURCE) - 1, "layer full scene", 4, false, g_layer_full_scene_signature, g_layer_full_scene_pipeline) ||
		!one_pass(SWAP_SOURCE, sizeof(SWAP_SOURCE) - 1, "swap", 3, false, g_swap_signature, g_swap_pipeline) ||
		!one_pass(PQ_SCENE_SOURCE, sizeof(PQ_SCENE_SOURCE) - 1, "PQ scene", 3, false, g_pq_scene_signature, g_pq_scene_pipeline) ||
		!one_pass(LAST_SOURCE, sizeof(LAST_SOURCE) - 1, "last", 3, false, g_last_signature, g_last_pipeline))
		return false;
	if (!pass_heaps())
		return false;
	g_passes = true;
	say("Frame Warp: the add-on's own passes (the HUD's cover, the gun's mask) are ready");
	return true;
}

static bool cover_objects(uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	if (g_cover == nullptr)
		g_cover = texture(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	return g_cover != nullptr;
}

// On `list`: the cover from the frame with the HUD and the frame without it.
static void work_out_cover(ID3D12GraphicsCommandList *list, Own &own, ID3D12Resource *shown, ID3D12Resource *scene, uint32_t width, uint32_t height)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	device->CreateShaderResourceView(shown, nullptr, at);
	at.ptr += step;
	device->CreateShaderResourceView(scene, nullptr, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(g_cover.Get(), nullptr, nullptr, at);
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_cover_signature.Get());
	list->SetPipelineState(g_cover_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, own.views->GetGPUDescriptorHandleForHeapStart());
	D3D12_RESOURCE_BARRIER barrier = transition(g_cover.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	barrier = transition(g_cover.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
}

// On `list`: a pass that reads two pictures and writes a third, its views at `slot` of the heap.
static void two_into_one(ID3D12GraphicsCommandList *list, Own &own, uint32_t slot, ID3D12RootSignature *signature, ID3D12PipelineState *pipeline,
	ID3D12Resource *first, ID3D12Resource *second, ID3D12Resource *into, uint32_t width, uint32_t height)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += static_cast<uint64_t>(slot) * step;
	device->CreateShaderResourceView(first, nullptr, at);
	at.ptr += step;
	device->CreateShaderResourceView(second, nullptr, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(into, nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += static_cast<uint64_t>(slot) * step;
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(signature);
	list->SetPipelineState(pipeline);
	list->SetComputeRootDescriptorTable(0, table);
	D3D12_RESOURCE_BARRIER barrier = transition(into, REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	barrier = transition(into, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
}

// On `list`: a pass that reads three pictures and writes a fourth, its views at `slot` of the heap.
static void three_into_one(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, uint32_t slot, ID3D12RootSignature *signature, ID3D12PipelineState *pipeline,
	ID3D12Resource *first, ID3D12Resource *second, ID3D12Resource *third, ID3D12Resource *into, uint32_t width, uint32_t height)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += static_cast<uint64_t>(slot) * step;
	for (ID3D12Resource *read : {first, second, third})
	{
		device->CreateShaderResourceView(read, nullptr, at);
		at.ptr += step;
	}
	device->CreateUnorderedAccessView(into, nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += static_cast<uint64_t>(slot) * step;
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(signature);
	list->SetPipelineState(pipeline);
	list->SetComputeRootDescriptorTable(0, table);
	D3D12_RESOURCE_BARRIER barrier = transition(into, REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	barrier = transition(into, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
}

// On `list`: the game's picture (`from`, format `fmt`) stretched into `into` (a picture the back buffer's size).
// For a game that hands the picture without its HUD over at another size than the buffer it is shown in. The
// game's picture is in the state the game said (`state`), and is left in it. Its views at slot 29 of the heap.
static bool stretch_into(ID3D12GraphicsCommandList *list, Own &own, ID3D12Resource *into, ID3D12Resource *from, DXGI_FORMAT fmt,
	float from_width, float from_height, uint32_t state)
{
	if (!pass_objects())
		return false;
	const D3D12_RESOURCE_DESC dest = into->GetDesc();
	if (dest.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || dest.SampleDesc.Count != 1)
		return false;
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += 29ull * step;
	// (The game's picture may be typeless: the view names the format it is read as.)
	D3D12_SHADER_RESOURCE_VIEW_DESC read = {};
	read.Format = fmt;
	read.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	read.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	read.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(from, &read, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(into, nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += 29ull * step;
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_stretch_signature.Get());
	list->SetPipelineState(g_stretch_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, table);
	const float how[2] = {from_width, from_height};
	list->SetComputeRoot32BitConstants(1, 2, how, 0);
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(state);
	const bool as_it_is = (tagged & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(into, REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), transition(from, tagged, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
	D3D12_RESOURCE_BARRIER back[2] = {transition(into, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST), transition(from, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, tagged)};
	list->ResourceBarrier(as_it_is ? 1 : 2, to);
	list->Dispatch(static_cast<uint32_t>((dest.Width + 7) / 8), (dest.Height + 7) / 8, 1);
	list->ResourceBarrier(as_it_is ? 1 : 2, back);
	return true;
}

// --- The bridge to a BGRA back buffer -------------------------------------------------------------
// A BGRA buffer is not a format the warp's passes hold: our own pictures are RGBA. A BGRA back buffer is therefore
// copied into our picture by a compute pass, and our picture into the buffer by a small graphics pass, texel for
// texel, through views made with the buffer's own channel order. An sRGB buffer's views are made as plain UNORM,
// so its stored values come across unchanged (no sRGB decode/encode in between).
static bool bgra_format(DXGI_FORMAT format)
{
	return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

// The format the add-on's own pictures are kept in for a game's back buffer: RGBA for any 8-bit buffer (a BGRA buffer
// comes across through the bridge's passes, see back_to_colour and put_on_back), the same format for a 10-bit or a
// half-float picture; UNKNOWN for a buffer none of these can carry. The layer's own swap chain is made in this format
// as well (see screen_make), so a BGRA game needs nothing of its own on the layer.
static DXGI_FORMAT picture_format(DXGI_FORMAT back)
{
	switch (back)
	{
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_UNORM:
	case DXGI_FORMAT_R16G16B16A16_FLOAT:
		return back;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

static const char BACK_READ_SOURCE[] =
	"Texture2D<float4> from : register(t0);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	from.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	into[id.xy] = from.Load(int3(id.xy, 0));\n"
	"}\n";
// (The full-screen triangle: three vertices at its corners, no vertex buffer.)
static const char BACK_WRITE_VS[] =
	"void main(uint id : SV_VertexID, out float4 at : SV_Position)\n"
	"{\n"
	"	at = float4(float((id << 1) & 2) * 2.0 - 1.0, 1.0 - float(id & 2) * 2.0, 0.0, 1.0);\n"
	"}\n";
static const char BACK_WRITE_PS[] =
	"Texture2D<float4> picture : register(t0);\n"
	"float4 main(float4 at : SV_Position) : SV_Target0\n"
	"{\n"
	"	return picture.Load(int3(int2(at.xy), 0));\n"
	"}\n";

// The bridge's own passes and views: the compute pass that reads a BGRA buffer into our picture, and the graphics
// pass that writes our picture into a BGRA buffer. Never remade (the card's device is made once per game here, as
// with pass_objects).
struct BackBridge
{
	bool tried = false, ready = false;
	ComPtr<ID3D12RootSignature> read_signature, write_signature;
	ComPtr<ID3D12PipelineState> read_pipeline, write_pipeline;
	ComPtr<ID3D12DescriptorHeap> views[4];  // two each: an SRV then a UAV (taken in turn, as Own's slots)
	ComPtr<ID3D12DescriptorHeap> targets;   // four render targets (one for each bundle)
};
static BackBridge g_back_bridge;

static bool back_objects()
{
	if (g_back_bridge.tried)
		return g_back_bridge.ready;
	g_back_bridge.tried = true;
	ID3D12Device *device = g_list_device.Get();
	if (device == nullptr)
		return false;
	ComPtr<ID3DBlob> code, errors, blob, vs_code, ps_code;
	if (FAILED(D3DCompile(BACK_READ_SOURCE, sizeof(BACK_READ_SOURCE) - 1, "back read", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass 'back read' did not compile: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	if (FAILED(D3DCompile(BACK_WRITE_VS, sizeof(BACK_WRITE_VS) - 1, "back write", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vs_code, &errors)) ||
		FAILED(D3DCompile(BACK_WRITE_PS, sizeof(BACK_WRITE_PS) - 1, "back write", nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_code, &errors)))
	{
		say("Frame Warp: the pass 'back write' did not compile: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	{
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 1;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		ranges[1].NumDescriptors = 1;
		ranges[1].OffsetInDescriptorsFromTableStart = 1;
		D3D12_ROOT_PARAMETER parameter = {};
		parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = 2;
		parameter.DescriptorTable.pDescriptorRanges = ranges;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 1;
		desc.pParameters = &parameter;
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_back_bridge.read_signature))))
			return false;
	}
	{
		D3D12_DESCRIPTOR_RANGE range = {};
		range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		range.NumDescriptors = 1;
		D3D12_ROOT_PARAMETER parameter = {};
		parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = 1;
		parameter.DescriptorTable.pDescriptorRanges = &range;
		parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 1;
		desc.pParameters = &parameter;
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_back_bridge.write_signature))))
			return false;
	}
	{
		D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
		state.pRootSignature = g_back_bridge.read_signature.Get();
		state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
		if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_back_bridge.read_pipeline))))
			return false;
	}
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC state = {};
		state.pRootSignature = g_back_bridge.write_signature.Get();
		state.VS = {vs_code->GetBufferPointer(), vs_code->GetBufferSize()};
		state.PS = {ps_code->GetBufferPointer(), ps_code->GetBufferSize()};
		state.BlendState.RenderTarget[0].BlendEnable = FALSE;
		state.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
		state.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
		state.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
		state.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
		state.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
		state.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
		state.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		state.SampleMask = UINT_MAX;
		state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		state.RasterizerState.DepthClipEnable = TRUE;
		state.DepthStencilState.DepthEnable = FALSE;
		state.DepthStencilState.StencilEnable = FALSE;
		state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
		state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		state.NumRenderTargets = 1;
		state.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
		state.SampleDesc.Count = 1;
		if (FAILED(device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&g_back_bridge.write_pipeline))))
			return false;
	}
	for (ComPtr<ID3D12DescriptorHeap> &views : g_back_bridge.views)
	{
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		heap.NumDescriptors = 2;
		heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views))))
			return false;
	}
	{
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
		heap.NumDescriptors = 4;
		if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_back_bridge.targets))))
			return false;
	}
	g_back_bridge.ready = true;
	return true;
}

// On `list`: `back` (in `back_state`) copied into `colour` (in REST), texel for texel, by the compute pass. The
// view on the buffer names the buffer's own channel order as plain UNORM, so its stored values come across as they
// are. Leaves `colour` in REST and `back` back in `back_state`.
static void back_to_colour(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *colour, ID3D12Resource *back,
	uint64_t width, uint32_t height, D3D12_RESOURCE_STATES back_state)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	D3D12_SHADER_RESOURCE_VIEW_DESC read = {};
	read.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	read.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	read.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	read.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(back, &read, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(colour, nullptr, nullptr, at);
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_back_bridge.read_signature.Get());
	list->SetPipelineState(g_back_bridge.read_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
	D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, back_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
		transition(colour, REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
	list->ResourceBarrier(2, barriers);
	list->Dispatch(static_cast<uint32_t>((width + 7) / 8), (height + 7) / 8, 1);
	barriers[0] = transition(colour, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	barriers[1] = transition(back, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, back_state);
	list->ResourceBarrier(2, barriers);
}

// On `list`: `picture` (in PIXEL_SHADER_RESOURCE) drawn into `back` (in RENDER_TARGET), texel for texel, by the
// graphics pass, with the bridge's views at `slot`.
static void colour_to_back(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, uint32_t slot, ID3D12Resource *picture, ID3D12Resource *back,
	uint64_t width, uint32_t height)
{
	ID3D12Device *device = g_list_device.Get();
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	device->CreateShaderResourceView(picture, nullptr, at);
	D3D12_CPU_DESCRIPTOR_HANDLE target = g_back_bridge.targets->GetCPUDescriptorHandleForHeapStart();
	target.ptr += static_cast<uint64_t>(slot & 3) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	D3D12_RENDER_TARGET_VIEW_DESC rtv = {};
	rtv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
	device->CreateRenderTargetView(back, &rtv, target);
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetGraphicsRootSignature(g_back_bridge.write_signature.Get());
	list->SetPipelineState(g_back_bridge.write_pipeline.Get());
	list->SetGraphicsRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
	list->OMSetRenderTargets(1, &target, FALSE, nullptr);
	D3D12_VIEWPORT viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
	D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
	list->RSSetViewports(1, &viewport);
	list->RSSetScissorRects(1, &scissor);
	list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	list->DrawInstanced(3, 1, 0, 0);
}

// On `list`: the picture to show (in COPY_SOURCE) into the back buffer, which is in COPY_DEST for a back buffer
// of the picture's own format (copied into) and in RENDER_TARGET for a BGRA one (drawn into). Either way the
// picture is left in COPY_SOURCE.
static void put_on_back(ID3D12GraphicsCommandList *list, uint32_t slot, ID3D12Resource *picture, ID3D12Resource *back, uint64_t width, uint32_t height, bool bgra)
{
	if (!bgra)
	{
		list->CopyResource(back, picture);
		return;
	}
	D3D12_RESOURCE_BARRIER to = transition(picture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	list->ResourceBarrier(1, &to);
	colour_to_back(list, g_back_bridge.views[slot & 3].Get(), slot, picture, back, width, height);
	to = transition(picture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &to);
}

// The gate and the picture-to-warp textures for the stretched case: the gate at the small picture's size, the picture
// at the frame's size and format (as shown).
static bool stretched_cover_objects(DXGI_FORMAT shown_format, uint64_t held_w, uint32_t held_h, uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	const uint64_t gate_like[3] = {held_w, held_h, 0};
	const uint64_t full_like[3] = {width, height, static_cast<uint64_t>(shown_format)};
	if (g_cover_gate == nullptr || memcmp(gate_like, g_cover_gate_like, sizeof(gate_like)) != 0)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_cover_gate), std::addressof(g_cover_gate_before[0]), std::addressof(g_cover_gate_before[1])})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_cover_gate = texture(DXGI_FORMAT_R8G8B8A8_UNORM, held_w, held_h, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_cover_gate_like, gate_like, sizeof(gate_like));
	}
	if (g_scene_full == nullptr || memcmp(full_like, g_full_like, sizeof(full_like)) != 0)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_scene_full), std::addressof(g_scene_full_before[0]), std::addressof(g_scene_full_before[1])})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_scene_full = texture(shown_format, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_full_like, full_like, sizeof(full_like));
	}
	return g_cover_gate != nullptr && g_scene_full != nullptr;
}

// On `list`: the cover and the picture to warp when the frame without the HUD (`held`, its own size, read as `fmt`)
// was stretched into `scene` (the frame's size). Fills g_cover and g_scene_full. False if the textures could not be
// made (the caller falls back to the cover and picture used at the frame's own size).
// `layer`: the game's own HUD layer (colour and alpha) when it is there too. g_cover is then still the gate's cover
// (the HUD the layer missed: the world-space objective marker and the soft edges); the picture to warp is the frame's
// own pixels wherever neither marks the pixel and the stretched picture under the layer and under what the gate
// found (LAYER_FULL_SCENE_SOURCE). The layer's own alpha stays the warp's cover. (Not used now: the present loop passes no
// `layer`, so with the game's HUD layer there the stretched picture itself is warped, as before build 18.)
static bool work_out_stretched(ID3D12GraphicsCommandList *list, Own &own, ID3D12Resource *shown, ID3D12Resource *held, DXGI_FORMAT fmt,
	ID3D12Resource *scene, uint32_t width, uint32_t height, ID3D12Resource *layer)
{
	const D3D12_RESOURCE_DESC shown_desc = shown->GetDesc();
	const D3D12_RESOURCE_DESC held_desc = held->GetDesc();
	if (!stretched_cover_objects(shown_desc.Format, held_desc.Width, held_desc.Height, shown_desc.Width, shown_desc.Height) || !cover_objects(width, height))
		return false;
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE start = own.views->GetCPUDescriptorHandleForHeapStart();
	D3D12_GPU_DESCRIPTOR_HANDLE begin = own.views->GetGPUDescriptorHandleForHeapStart();
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	// (The gate, at the small picture's size: slot 20, reads at 20 and 21, writes at 22.)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE at = start;
		at.ptr += 20ull * step;
		device->CreateShaderResourceView(shown, nullptr, at);
		at.ptr += step;
		// (The game's picture may be typeless (format 90): the view names the format it is read as, as in stretch_into.
		// A view made without one on a typeless picture removes the device with INVALID_CALL.)
		D3D12_SHADER_RESOURCE_VIEW_DESC read = {};
		read.Format = fmt;
		read.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		read.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		read.Texture2D.MipLevels = 1;
		device->CreateShaderResourceView(held, &read, at);
		at.ptr += step;
		device->CreateUnorderedAccessView(g_cover_gate.Get(), nullptr, nullptr, at);
		D3D12_GPU_DESCRIPTOR_HANDLE table = begin;
		table.ptr += 20ull * step;
		list->SetComputeRootSignature(g_gate_signature.Get());
		list->SetPipelineState(g_gate_pipeline.Get());
		list->SetComputeRootDescriptorTable(0, table);
		D3D12_RESOURCE_BARRIER barrier = transition(g_cover_gate.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, &barrier);
		list->Dispatch(static_cast<uint32_t>((held_desc.Width + 7) / 8), (held_desc.Height + 7) / 8, 1);
		barrier = transition(g_cover_gate.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		list->ResourceBarrier(1, &barrier);
	}
	// (The cover at the frame's size: slot 32, reads at 32, 33 and 34, the cover at 35.)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE at = start;
		at.ptr += 32ull * step;
		device->CreateShaderResourceView(shown, nullptr, at);
		at.ptr += step;
		device->CreateShaderResourceView(scene, nullptr, at);
		at.ptr += step;
		device->CreateShaderResourceView(g_cover_gate.Get(), nullptr, at);
		at.ptr += step;
		device->CreateUnorderedAccessView(g_cover.Get(), nullptr, nullptr, at);
		D3D12_GPU_DESCRIPTOR_HANDLE table = begin;
		table.ptr += 32ull * step;
		list->SetComputeRootSignature(g_gate_cover_signature.Get());
		list->SetPipelineState(g_gate_cover_pipeline.Get());
		list->SetComputeRootDescriptorTable(0, table);
		D3D12_RESOURCE_BARRIER barrier = transition(g_cover.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, &barrier);
		list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		barrier = transition(g_cover.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		list->ResourceBarrier(1, &barrier);
	}
	// (The picture to warp at the frame's size: slot 36, reads at 36, 37 and 38, writes at 39. With the game's own HUD
	// layer: slot 40, reads at 40, 41, 42 and 43, writes at 44.)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE at = start;
		D3D12_GPU_DESCRIPTOR_HANDLE table = begin;
		const uint32_t slot = layer != nullptr ? 40u : 36u;
		at.ptr += static_cast<uint64_t>(slot) * step;
		table.ptr += static_cast<uint64_t>(slot) * step;
		for (ID3D12Resource *read : {shown, scene, g_cover.Get(), layer})
		{
			if (read == nullptr)
				continue;
			device->CreateShaderResourceView(read, nullptr, at);
			at.ptr += step;
		}
		device->CreateUnorderedAccessView(g_scene_full.Get(), nullptr, nullptr, at);
		list->SetComputeRootSignature(layer != nullptr ? g_layer_full_scene_signature.Get() : g_full_scene_signature.Get());
		list->SetPipelineState(layer != nullptr ? g_layer_full_scene_pipeline.Get() : g_full_scene_pipeline.Get());
		list->SetComputeRootDescriptorTable(0, table);
		D3D12_RESOURCE_BARRIER barrier = transition(g_scene_full.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, &barrier);
		list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		barrier = transition(g_scene_full.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		list->ResourceBarrier(1, &barrier);
	}
	return true;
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
static const uint32_t CAL_GX = 128, CAL_GY = 72, CAL_CELLS = CAL_GX * CAL_GY, CAL_PITCH = CAL_GX * 4;
static const int CAL_MANY = 49, CAL_SLOTS = 4, CAL_KEEP = 32;
static const double CAL_BASE_DEG = 0.30, CAL_BASE_MOST_DEG = 3.0, CAL_BASE_STEP = 0.18;
static const uint64_t CAL_GAP_US = 1200000;
static const int CAL_SAMPLES = ((CAL_GX - 4) / 2) * ((CAL_GY - 4) / 2);
static_assert(CAL_PITCH % 256 == 0, "a readback row must be a multiple of 256 bytes");
static const float CAL_NOISE2 = 0.05f * 0.05f;  // (gradient below which a cell says little about the move)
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
struct CalSlot
{
	ComPtr<ID3D12Resource> grid, readback;
	ComPtr<ID3D12DescriptorHeap> views;
	uint64_t sent = 0;  // the fence value the list writing `grid` is done at; 0: free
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
	ComPtr<ID3D12RootSignature> signature;
	ComPtr<ID3D12PipelineState> pipeline;
	CalSlot slot[CAL_SLOTS];
	CalPending pending[CAL_SLOTS];
	int pending_n = 0;
	// The last CAL_KEEP pictures, oldest first around the ring (`win_at` is the next one to overwrite).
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
static CalState g_cal;

// (Everything the calibration keeps, let go: for the tests, and for a clean start with a new card. The caller
// makes sure no capture is still on the card.)
static void cal_forget_all()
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
	ID3D12Device *device = g_list_device.Get();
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
	ID3D12Device *device = g_list_device.Get();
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
static bool cal_normalise(const float *grid, float *out)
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

// What a pair of frames' fit came to, for saying in the log why a pair measured what it did.
struct CalFit
{
	double best = 0, still = 0, seen = 0, yaw_deg = 0, pitch_deg = 0;  // (seen: share of the weight that stayed in the picture)
	bool clear = false;  // (the gates passed: the pair gave a measurement)
};

// The turn per count (degrees) that one pair of frames gives, or 0 when the pair does not give one: the turn
// found must explain the next frame clearly (a fifth better than no turn at all, and a good fit in itself), sit
// inside what is searched, and the picture must have enough in it to tell. `counts` are the mouse counts of the
// earlier frame's present (the movement its frame's camera went by). The result is held between 0.002 and 0.5
// degrees per count.
static double cal_turn_of(const float *old_grid, const float *new_grid, const double counts[2], float focal, uint32_t width, uint32_t height,
	CalFit *fit = nullptr)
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
static double cal_ring(double turn, double weight, double *low = nullptr, double *high = nullptr)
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
	if (!g_generic_auto.load(std::memory_order_relaxed))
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
	const float cur = g_generic_turn.load(std::memory_order_relaxed);
	const double next = std::clamp(cur + std::clamp(target - cur, -CAL_BASE_STEP * cur, CAL_BASE_STEP * cur), 0.002, 0.5);
	const uint64_t now = now_us();
	if (next != cur)
		g_generic_turn.store(static_cast<float>(next), std::memory_order_relaxed);
	if (!g_cal.have_saved || std::fabs(next - g_cal.saved) > 0.005 * g_cal.saved)
	{
		// (Kept for the next run, at most once a second while it settles.)
		if (!g_cal.have_saved || now - g_cal.saved_us > 1000000)
		{
			g_cal.saved = next;
			g_cal.saved_us = now;
			g_cal.have_saved = true;
			reshade::set_config_value(nullptr, "FrameWarp", "TurnDegreesPerCount", static_cast<float>(next));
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
static int cal_capture(ID3D12GraphicsCommandList *list, ID3D12Resource *picture, uint32_t width, uint32_t height,
	const double base[2], float focal, uint64_t index, uint64_t when_us)
{
	if (!g_generic_auto.load(std::memory_order_relaxed) || picture == nullptr || width == 0 || height == 0 || !(focal > 0) || !cal_objects())
		return -1;
	const int at = cal_free_slot();
	if (at < 0 || !cal_slot_objects(g_cal.slot[at]))
		return -1;
	CalSlot &s = g_cal.slot[at];
	ID3D12Device *device = g_list_device.Get();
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
	D3D12_RESOURCE_BARRIER barrier = transition(s.grid.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((CAL_GX + 7) / 8, (CAL_GY + 7) / 8, 1);
	barrier = transition(s.grid.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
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
	barrier = transition(s.grid.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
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
static void cal_signalled(int slot, uint64_t sent)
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
static void cal_poll()
{
	if (g_cal.pending_n == 0 || g_fence == nullptr)
		return;
	const uint64_t done = g_fence->GetCompletedValue();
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
		const double guess = g_generic_turn.load(std::memory_order_relaxed);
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
static bool cal_trusted()
{
	if (!g_generic_auto.load(std::memory_order_relaxed))
		return true;
	if (!g_cal.good || !(g_cal.target > 0))
		return false;
	const double cur = g_generic_turn.load(std::memory_order_relaxed);
	return std::fabs(cur - g_cal.target) <= 0.06 * g_cal.target;
}

// Whether the picture being presented, of the game's frame `index`, has no HUD in it; and that frame's copies (the
// frame's own; or, before the game has said it presents it, the frame before's).
static bool bare_picture(uint32_t index, ComPtr<ID3D12Resource> *layer, ComPtr<ID3D12Resource> *scene)
{
	bool bare = false;
	EnterCriticalSection(&g_lock);
	for (uint32_t back_by = 0; back_by < 2; back_by++)
	{
		const Scene &one = g_scenes[(index - back_by) & 3];
		if (one.index != index - back_by)
			continue;
		bare = one.bare;
		if (layer != nullptr)
			*layer = one.layer;
		if (scene != nullptr)
			*scene = one.picture;
		break;
	}
	LeaveCriticalSection(&g_lock);
	return bare;
}

// The edge's smear: its pass (two pictures read, one written, the warp's cameras, and eight numbers) and its picture.
static bool smear_objects(DXGI_FORMAT format, uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	ID3D12Device *device = g_list_device.Get();
	if (!g_smear_tried)
	{
		g_smear_tried = true;
		ComPtr<ID3DBlob> code, errors, blob;
		if (FAILED(D3DCompile(SMEAR_SOURCE, sizeof(SMEAR_SOURCE) - 1, "smear", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
		{
			say("Frame Warp: the pass '%s' did not compile: %s", "smear", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
			return false;
		}
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 2;
		ranges[0].OffsetInDescriptorsFromTableStart = 0;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		ranges[1].NumDescriptors = 1;
		ranges[1].OffsetInDescriptorsFromTableStart = 2;
		D3D12_ROOT_PARAMETER parameters[3] = {};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[0].DescriptorTable.NumDescriptorRanges = 2;
		parameters[0].DescriptorTable.pDescriptorRanges = ranges;
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[1].Descriptor.ShaderRegister = 0;
		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[2].Constants.ShaderRegister = 1;
		parameters[2].Constants.Num32BitValues = 8;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 3;
		desc.pParameters = parameters;
		D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_smear_signature))))
			return false;
		state.pRootSignature = g_smear_signature.Get();
		state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
		if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_smear_pipeline))))
			g_smear_pipeline.Reset();
	}
	if (g_smear_pipeline == nullptr)
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_smeared_like, sizeof(like)) != 0 || g_smeared == nullptr)
	{
		EnterCriticalSection(&g_lock);
		if (g_smeared != nullptr)
			g_retired.emplace_back(g_presents.load() + 600, std::move(g_smeared));
		LeaveCriticalSection(&g_lock);
		g_smeared = texture(format, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_smeared_like, like, sizeof(like));
	}
	return g_smeared != nullptr;
}

// On `list`: the warped picture into g_smeared, its made-up edge smeared. (Both rest before and after.)
static void smear_edge(ID3D12GraphicsCommandList *list, Own &own, ID3D12Resource *picture, ID3D12Resource *cover, uint32_t width, uint32_t height,
	bool depth_inverted, float strength)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	const uint32_t slot = 28;
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += static_cast<uint64_t>(slot) * step;
	device->CreateShaderResourceView(picture, nullptr, at);
	at.ptr += step;
	device->CreateShaderResourceView(cover != nullptr ? cover : picture, nullptr, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(g_smeared.Get(), nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += static_cast<uint64_t>(slot) * step;
	const float numbers[8] = {static_cast<float>(width), static_cast<float>(height), depth_inverted ? 1e-5f : 0.99999f, strength, cover != nullptr ? 1.0f : 0.0f, 0, 0, 0};
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_smear_signature.Get());
	list->SetPipelineState(g_smear_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, table);
	list->SetComputeRootConstantBufferView(1, own.buffer->GetGPUVirtualAddress());
	list->SetComputeRoot32BitConstants(2, 8, numbers, 0);
	D3D12_RESOURCE_BARRIER barrier = transition(g_smeared.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	barrier = transition(g_smeared.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
}

// The textures for the HUD of the pictures frame generation makes (the picture's size and format).
static bool fg_hud_objects(DXGI_FORMAT format, uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_fg_like, sizeof(like)) != 0)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_fg_apart), std::addressof(g_fg_cover), std::addressof(g_fg_scene)})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_fg_apart_of = 0xFFFFFFFFu;
		g_fg_apart = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		g_fg_cover = texture(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		g_fg_scene = texture(format, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_fg_like, like, sizeof(like));
	}
	return g_fg_apart != nullptr && g_fg_cover != nullptr && g_fg_scene != nullptr;
}

// --- A look at the warp itself (the menu's Advanced part) --------------------
// None of this is for play, and only the warp in it is NVIDIA's.
//   Freeze: the game's frames are no longer shown. The pictures of one frame are kept, and that frame is warped at
//     every present to where the camera looks and stands by then: how far one frame goes.
//   Zoom out: the aimed camera sees wider than the one the picture was drawn with, so the warped frame sits inside
//     the screen and its edges are seen.
//   Black: NVIDIA's runtime leaves the old pixel where it has nothing to warp, which cannot be told from picture.
//     To tell, a picture whose colours say each pixel's own place is warped in place of the frame. Each pixel that
//     comes out then names the pixel it was taken from. That one is put through the same cameras with its depth:
//     if it does not land here, nothing was warped here and the pixel is drawn black; if it does, the frame's own
//     pixel from there is drawn. (The way the pictures are told apart is reflex2-warp-lab's.)
static std::atomic<bool> g_freeze{false}, g_black{false}, g_black_auto{false};
static std::atomic<float> g_zoom_out{0};
struct Frozen
{
	bool have = false, has_pos = false, depth_inverted = false;
	Axes axes = {};
	float view_to_clip[16] = {};
	uint32_t depth_size[2] = {}, mask_size[2] = {};
	double pos[3] = {};
	// The frame without its HUD (or, from a game that hands none over, the frame); with its HUD and the HUD's cover, if there are those; its depth; the gun's mask.
	ComPtr<ID3D12Resource> picture, shown, cover, depth, mask;
};
static Frozen g_frozen;
static const char CODES_SOURCE[] =
	"RWTexture2D<float4> codes : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint2 p = id.xy;\n"
	"	codes[p] = float4((p.x & 255) / 255.0, (p.y & 255) / 255.0, ((p.x >> 8) + ((p.y >> 8) << 4)) / 255.0, 1.0);\n"
	"}\n";
static const char LOOK_SOURCE[] =
	"Texture2D<float4> codes : register(t0);\n"
	"Texture2D<float4> picture : register(t1);\n"
	"Texture2D<float4> shown : register(t2);\n"
	"Texture2D<float4> cover : register(t3);\n"
	"Texture2D<float> depth : register(t4);\n"
	"Texture2D<float> mask : register(t5);\n"
	"RWTexture2D<float4> view : register(u0);\n"
	"cbuffer how : register(b0) { float2 size; float2 depth_size; float2 mask_size; float hud; float near_enough; };\n"
	"cbuffer cameras : register(b1) { row_major float4x4 to_drawn; row_major float4x4 to_aimed; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint2 own = id.xy;\n"
	"	if (own.x >= uint(size.x) || own.y >= uint(size.y))\n"
	"		return;\n"
	"	float3 here = shown[own].rgb;\n"
	"	if (mask_size.x > 0.5 && mask[uint2((own + 0.5) * mask_size / size)] > 0.0)\n"
	"	{\n"
	"		view[own] = float4(here, 1.0);\n"
	"		return;\n"
	"	}\n"
	"	float4 e = codes[own];\n"
	"	uint r = uint(e.r * 255.0 + 0.5), g = uint(e.g * 255.0 + 0.5), b = uint(e.b * 255.0 + 0.5);\n"
	"	uint2 from = uint2(r + ((b & 15) << 8), g + ((b >> 4) << 8));\n"
	"	float3 warped = float3(0.0, 0.0, 0.0);\n"
	"	if (from.x < uint(size.x) && from.y < uint(size.y))\n"
	"	{\n"
	"		float d = depth[uint2((from + 0.5) * depth_size / size)];\n"
	"		float2 ndc = float2((from.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (from.y + 0.5) / size.y * 2.0);\n"
	"		float4 c = mul(float4(ndc, d, 1.0), to_aimed);\n"
	"		float w = max(c.w, 1e-6);\n"
	"		float2 lands = float2((c.x / w * 0.5 + 0.5) * size.x, (0.5 - c.y / w * 0.5) * size.y);\n"
	"		if (c.w > 1e-6 && abs(lands.x - (own.x + 0.5)) < near_enough && abs(lands.y - (own.y + 0.5)) < near_enough)\n"
	"			warped = picture[from].rgb;\n"
	"	}\n"
	"	float3 o = hud > 0.5 ? here + (warped - picture[own].rgb) * (1.0 - cover[own].a) : warped;\n"
	"	view[own] = float4(max(o, 0.0), 1.0);\n"
	"}\n";
static ComPtr<ID3D12RootSignature> g_codes_signature, g_look_signature;
static ComPtr<ID3D12PipelineState> g_codes_pipeline, g_look_pipeline;
// The picture of places, and the picture that is shown in the end.
static ComPtr<ID3D12Resource> g_codes, g_look;
static uint64_t g_look_like[3] = {};
static bool g_codes_filled = false, g_look_tried = false, g_look_ready = false;

static bool look_pass()
{
	ID3D12Device *device = g_list_device.Get();
	ComPtr<ID3DBlob> code, errors, blob;
	if (FAILED(D3DCompile(LOOK_SOURCE, sizeof(LOOK_SOURCE) - 1, "look", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass 'look' did not compile: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	D3D12_DESCRIPTOR_RANGE ranges[2] = {};
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = 6;
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = 6;
	D3D12_ROOT_PARAMETER parameters[3] = {};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[0].DescriptorTable.NumDescriptorRanges = 2;
	parameters[0].DescriptorTable.pDescriptorRanges = ranges;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[1].Constants.ShaderRegister = 0;
	parameters[1].Constants.Num32BitValues = 8;
	// (The two cameras: read by the card from the buffer NVIDIA's runtime reads them from, when it gets there.)
	parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[2].Descriptor.ShaderRegister = 1;
	D3D12_ROOT_SIGNATURE_DESC desc = {};
	desc.NumParameters = 3;
	desc.pParameters = parameters;
	if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
		FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_look_signature))))
		return false;
	D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
	state.pRootSignature = g_look_signature.Get();
	state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
	return SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_look_pipeline)));
}

// The passes and textures for the black view (the picture's size and format).
static bool look_objects(DXGI_FORMAT format, uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	if (!g_look_tried)
	{
		g_look_tried = true;
		g_look_ready = one_pass(CODES_SOURCE, sizeof(CODES_SOURCE) - 1, "codes", 2, false, g_codes_signature, g_codes_pipeline) && look_pass();
	}
	if (!g_look_ready)
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_look_like, sizeof(like)) != 0)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_codes), std::addressof(g_look)})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_codes = texture(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		g_look = texture(format, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		g_codes_filled = false;
		memcpy(g_look_like, like, sizeof(like));
	}
	return g_codes != nullptr && g_look != nullptr;
}

// On `list`: the picture that is shown, from the places NVIDIA's runtime wrote to `in.output`. Left to be copied from.
static void rebuild(ID3D12GraphicsCommandList *list, Own &own, const WarpInputs &in, ID3D12Resource *picture, ID3D12Resource *shown, ID3D12Resource *cover)
{
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	const bool hud = shown != nullptr && cover != nullptr;
	ID3D12Resource *const reads[6] = {in.output, picture, hud ? shown : picture, hud ? cover : picture, in.depth, in.noWarpMask != nullptr ? in.noWarpMask : in.depth};
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += 17ull * step;
	for (ID3D12Resource *one : reads)
	{
		device->CreateShaderResourceView(one, nullptr, at);
		at.ptr += step;
	}
	device->CreateUnorderedAccessView(g_look.Get(), nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += 17ull * step;
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_look_signature.Get());
	list->SetPipelineState(g_look_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, table);
	// (How near a pixel must land to count: the depth is coarser than the picture in most DLSS modes.)
	const float how[8] = {static_cast<float>(in.width), static_cast<float>(in.height), static_cast<float>(in.depthWidth), static_cast<float>(in.depthHeight),
		in.noWarpMask != nullptr ? static_cast<float>(in.maskWidth) : 0.0f, static_cast<float>(in.maskHeight), hud ? 1.0f : 0.0f,
		1.5f + static_cast<float>(in.width) / static_cast<float>(std::max<uint32_t>(in.depthWidth, 1))};
	list->SetComputeRoot32BitConstants(1, 8, how, 0);
	list->SetComputeRootConstantBufferView(2, in.matrixBuffer->GetGPUVirtualAddress());
	D3D12_RESOURCE_BARRIER barrier = transition(g_look.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
	barrier = transition(g_look.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &barrier);
}

// On `list`: a copy of a picture, to keep.
static ComPtr<ID3D12Resource> kept(ID3D12GraphicsCommandList *list, ID3D12Resource *from)
{
	if (from == nullptr)
		return nullptr;
	const D3D12_RESOURCE_DESC desc = from->GetDesc();
	ComPtr<ID3D12Resource> copy = texture(desc.Format, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_NONE);
	if (copy == nullptr)
		return nullptr;
	D3D12_RESOURCE_BARRIER to[2] = {transition(from, REST, D3D12_RESOURCE_STATE_COPY_SOURCE), transition(copy.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	D3D12_RESOURCE_BARRIER back[2] = {transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, REST), transition(copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST)};
	list->ResourceBarrier(2, to);
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = from;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = copy.Get();
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	list->ResourceBarrier(2, back);
	return copy;
}

// The frozen frame is let go of (the card may still be reading it).
static void unfreeze()
{
	EnterCriticalSection(&g_lock);
	for (ComPtr<ID3D12Resource> *old : {std::addressof(g_frozen.picture), std::addressof(g_frozen.shown), std::addressof(g_frozen.cover),
			 std::addressof(g_frozen.depth), std::addressof(g_frozen.mask)})
		if (*old != nullptr)
			g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
	LeaveCriticalSection(&g_lock);
	g_frozen = Frozen{};
	say("Frame Warp: the frame is no longer frozen");
}

// The formats the gun's mask is filled from: the depth copies read as numbers (32-bit float, the
// 32-bit-float-with-stencil family's float plane, 16-bit), which a view can be made on as they are.
static bool mask_depth_format(DXGI_FORMAT format)
{
	return format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS || format == DXGI_FORMAT_R16_UNORM;
}

// Whether the gun's mask is worked out for this frame: a first-person picture from a game that hands over no mask
// of its own (Streamline 1.x), the camera still, a distance set (in metres), and a projection whose clip w is the
// camera's distance in metres (clip[11] == 1; clip[14] != 0), so that a distance can be turned into a depth value.
static bool gun_mask_wanted(bool generic, views::Mode mode, bool frozen, float gun, const float *view_to_clip)
{
	return !generic && mode == views::First && !frozen && gun > 0 && view_to_clip != nullptr && view_to_clip[11] == 1 && view_to_clip[14] != 0;
}

// On `list`: the mask from the frame's depth (a texture the depth's size).
static bool work_out_mask(ID3D12GraphicsCommandList *list, Own &own, ID3D12Resource *depth, float nearest, bool inverted)
{
	if (!pass_objects())
		return false;
	const D3D12_RESOURCE_DESC desc = depth->GetDesc();
	if (!mask_depth_format(desc.Format))
		return false;
	if (g_mask_like[0] != desc.Width || g_mask_like[1] != desc.Height)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_mask), std::addressof(g_mask_before[0]), std::addressof(g_mask_before[1])})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_mask_like[0] = g_mask_like[1] = 0;
	}
	if (g_mask == nullptr)
	{
		g_mask = texture(DXGI_FORMAT_R8_UNORM, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		if (g_mask == nullptr)
			return false;
		g_mask_like[0] = desc.Width;
		g_mask_like[1] = desc.Height;
	}
	ID3D12Device *device = g_list_device.Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += 3ull * step;
	device->CreateShaderResourceView(depth, nullptr, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(g_mask.Get(), nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += 3ull * step;
	ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_mask_signature.Get());
	list->SetPipelineState(g_mask_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, table);
	const float how[2] = {nearest, inverted ? 1.0f : 0.0f};
	list->SetComputeRoot32BitConstants(1, 2, how, 0);
	D3D12_RESOURCE_BARRIER barrier = transition(g_mask.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch(static_cast<uint32_t>((desc.Width + 7) / 8), (desc.Height + 7) / 8, 1);
	barrier = transition(g_mask.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
	return true;
}

// A look at one warp: with a file framewarp-dump.on next to the add-on (or
// in the self-test), the pictures of one warp are written next to it as
// framewarp-dump-shown.bmp (the frame as the game made it, HUD and all),
// -scene.bmp (without its HUD), -cover.bmp (the HUD's cover, white is all),
// -warped.bmp (what went to the screen) and -depth.bin (the frame's depth,
// row after row of 32-bit floats).
static int g_dump = 0; // 1 wanted, 2 on its way back from the card
// (With framewarp-dump-made.on: of a picture frame generation made. Its pictures: that picture, the picture without
// the HUD worked out for it, the cover it is given, and what went to the screen.)
static bool g_dump_made = false;
static uint64_t g_dump_sent = 0;
static ComPtr<ID3D12Resource> g_dump_buffer[6];
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_dump_print[6];
static double g_dump_angle = 0;
static float g_dump_projection[2] = {};

// A look at a run of pictures as they go to the screen (framewarp-burst.on next to the add-on): a part of each (the
// top right of the screen, where Cyberpunk 2077's minimap is) before its warp and after, and what kind of picture
// it was. Written as framewarp-burst.bin (each picture's two parts, 4 bytes a pixel) and framewarp-burst.txt.
static const uint32_t BURST_SIDE = 384, BURST_COUNT = 80;
struct BurstOne
{
	ComPtr<ID3D12Resource> buffer[2];
	char note[240];
};
static std::mutex g_burst_lock;
static std::vector<BurstOne> g_burst;
static int g_burst_state = 0; // 1 recording, 2 on its way back from the card
static uint64_t g_burst_sent = 0;
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_burst_print;

// (`after` is a copy's source as it is; `before` is at rest.)
static bool burst_record(ID3D12GraphicsCommandList *list, ID3D12Resource *before, ID3D12Resource *after, const char *note)
{
	const D3D12_RESOURCE_DESC desc = after->GetDesc();
	if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || before->GetDesc().Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.Width < BURST_SIDE + 64 ||
		desc.Height < BURST_SIDE + 32 || before->GetDesc().Width != desc.Width)
		return false;
	D3D12_RESOURCE_DESC part = {};
	part.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	part.Width = BURST_SIDE;
	part.Height = BURST_SIDE;
	part.DepthOrArraySize = 1;
	part.MipLevels = 1;
	part.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	part.SampleDesc.Count = 1;
	uint64_t bytes = 0;
	g_device->GetCopyableFootprints(&part, 0, 1, 0, &g_burst_print, nullptr, nullptr, &bytes);
	BurstOne one;
	for (int i = 0; i < 2; i++)
	{
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = bytes;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&one.buffer[i]))))
			return false;
	}
	D3D12_BOX box = {};
	box.left = static_cast<UINT>(desc.Width) - BURST_SIDE - 64;
	box.top = 32;
	box.right = box.left + BURST_SIDE;
	box.bottom = box.top + BURST_SIDE;
	box.back = 1;
	for (int i = 0; i < 2; i++)
	{
		ID3D12Resource *const from = i == 0 ? before : after;
		D3D12_RESOURCE_BARRIER barrier = transition(from, REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		if (i == 0)
			list->ResourceBarrier(1, &barrier);
		D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
		source.pResource = from;
		source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		target.pResource = one.buffer[i].Get();
		target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		target.PlacedFootprint = g_burst_print;
		list->CopyTextureRegion(&target, 0, 0, 0, &source, &box);
		barrier = transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		if (i == 0)
			list->ResourceBarrier(1, &barrier);
	}
	strncpy(one.note, note, sizeof(one.note) - 1);
	one.note[sizeof(one.note) - 1] = 0;
	std::lock_guard<std::mutex> hold(g_burst_lock);
	g_burst.push_back(std::move(one));
	return true;
}
static void burst_write()
{
	std::lock_guard<std::mutex> hold(g_burst_lock);
	FILE *const pictures = _wfsopen(beside(L"framewarp-burst.bin").c_str(), L"wb", _SH_DENYWR);
	FILE *const notes = _wfsopen(beside(L"framewarp-burst.txt").c_str(), L"wb", _SH_DENYNO);
	uint32_t written = 0;
	if (pictures != nullptr && notes != nullptr)
	{
		fprintf(notes, "%u pictures, each twice (before its warp, after), %u x %u, 4 bytes a pixel\n", static_cast<uint32_t>(g_burst.size()), BURST_SIDE, BURST_SIDE);
		for (BurstOne &one : g_burst)
		{
			for (int i = 0; i < 2; i++)
			{
				void *map = nullptr;
				std::vector<uint8_t> none(BURST_SIDE * 4);
				const bool have = SUCCEEDED(one.buffer[i]->Map(0, nullptr, &map)) && map != nullptr;
				for (uint32_t y = 0; y < BURST_SIDE; y++)
					fwrite(have ? static_cast<const uint8_t *>(map) + g_burst_print.Offset + static_cast<size_t>(y) * g_burst_print.Footprint.RowPitch : none.data(), 4,
						BURST_SIDE, pictures);
				if (have)
					one.buffer[i]->Unmap(0, nullptr);
			}
			fprintf(notes, "%s\n", one.note);
			written++;
		}
	}
	if (pictures != nullptr)
		fclose(pictures);
	if (notes != nullptr)
		fclose(notes);
	g_burst.clear();
	DeleteFileW(beside(L"framewarp-burst.on").c_str());
	say("Frame Warp: a run of %u pictures as they went to the screen is written next to the add-on (framewarp-burst.bin, framewarp-burst.txt)", written);
}

static bool dump_record(ID3D12GraphicsCommandList *list, ID3D12Resource *const pictures[6])
{
	ID3D12Resource *use[6] = {};
	for (int i = 0; i < 6; i++)
	{
		g_dump_buffer[i].Reset();
		if (pictures[i] == nullptr)
			continue;
		const D3D12_RESOURCE_DESC desc = pictures[i]->GetDesc();
		if (desc.Format != (i == 4 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM) && !(i == 5 && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
		{
			if (i >= 4)
				continue;
			return false;
		}
		uint64_t bytes = 0;
		g_device->GetCopyableFootprints(&desc, 0, 1, 0, &g_dump_print[i], nullptr, nullptr, &bytes);
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = bytes;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_dump_buffer[i]))))
			return false;
		use[i] = pictures[i];
	}
	for (int i = 0; i < 6; i++)
	{
		if (use[i] == nullptr)
			continue;
		// (The fourth is the warped picture, which is a copy's source as it is.)
		D3D12_RESOURCE_BARRIER barrier = transition(use[i], REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		if (i != 3)
			list->ResourceBarrier(1, &barrier);
		D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
		source.pResource = use[i];
		source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		target.pResource = g_dump_buffer[i].Get();
		target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		target.PlacedFootprint = g_dump_print[i];
		list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
		barrier = transition(use[i], D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		if (i != 3)
			list->ResourceBarrier(1, &barrier);
	}
	return true;
}

static void dump_write()
{
	// Each file: which of the five pictures, and what of it (0 its colour; 1 its alpha, as grey; 2 the depth as it is).
	// (The alpha of the frame with the HUD and of the frame without: to see whether the game leaves the HUD's own
	// cover there.)
	static const struct { int of; int what; const wchar_t *name; } files[10] = {{2, 0, L"framewarp-dump-cover-colour.bmp"}, {0, 0, L"framewarp-dump-shown.bmp"}, {1, 0, L"framewarp-dump-scene.bmp"},
		{2, 1, L"framewarp-dump-cover.bmp"}, {3, 0, L"framewarp-dump-warped.bmp"}, {4, 2, L"framewarp-dump-depth.bin"}, {0, 1, L"framewarp-dump-shown-alpha.bmp"},
		{1, 1, L"framewarp-dump-scene-alpha.bmp"}, {5, 0, L"framewarp-dump-layer.bmp"}, {5, 1, L"framewarp-dump-layer-alpha.bmp"}};
	int written = 0;
	uint32_t depth_size[2] = {};
	void *maps[6] = {};
	for (int i = 0; i < 6; i++)
		if (g_dump_buffer[i] == nullptr || FAILED(g_dump_buffer[i]->Map(0, nullptr, &maps[i])))
			maps[i] = nullptr;
	// The alpha of the first two: the least, the most and the mean (of 255).
	uint32_t alpha_least[2] = {255, 255}, alpha_most[2] = {}, alpha_sizes[2][2] = {};
	double alpha_mean[2] = {};
	for (int i = 0; i < 2; i++)
	{
		if (maps[i] == nullptr)
			continue;
		const uint32_t width = g_dump_print[i].Footprint.Width, height = g_dump_print[i].Footprint.Height, pitch = g_dump_print[i].Footprint.RowPitch;
		uint64_t sum = 0;
		for (uint32_t y = 0; y < height; y++)
		{
			const uint8_t *from = static_cast<const uint8_t *>(maps[i]) + g_dump_print[i].Offset + static_cast<size_t>(y) * pitch;
			for (uint32_t x = 0; x < width; x++)
			{
				const uint32_t alpha = from[x * 4 + 3];
				alpha_least[i] = std::min(alpha_least[i], alpha);
				alpha_most[i] = std::max(alpha_most[i], alpha);
				sum += alpha;
			}
		}
		alpha_mean[i] = width != 0 && height != 0 ? static_cast<double>(sum) / width / height : 0.0;
		alpha_sizes[i][0] = static_cast<uint32_t>(g_dump_print[i].Footprint.Format);
		alpha_sizes[i][1] = width;
	}
	for (const auto &one : files)
	{
		const int i = one.of;
		const uint32_t width = g_dump_print[i].Footprint.Width, height = g_dump_print[i].Footprint.Height, pitch = g_dump_print[i].Footprint.RowPitch;
		void *const map = maps[i];
		if (map == nullptr)
			continue;
		if (FILE *file = _wfsopen(beside(one.name).c_str(), L"wb", _SH_DENYWR))
		{
			if (one.what == 2)
			{
				for (uint32_t y = 0; y < height; y++)
					fwrite(static_cast<const uint8_t *>(map) + g_dump_print[i].Offset + static_cast<size_t>(y) * pitch, 4, width, file);
				depth_size[0] = width;
				depth_size[1] = height;
			}
			else
			{
				BITMAPFILEHEADER head = {};
				BITMAPINFOHEADER info = {};
				head.bfType = 0x4D42;
				head.bfOffBits = sizeof(head) + sizeof(info);
				head.bfSize = head.bfOffBits + width * height * 3;
				info.biSize = sizeof(info);
				info.biWidth = static_cast<LONG>(width);
				info.biHeight = -static_cast<LONG>(height);
				info.biPlanes = 1;
				info.biBitCount = 24;
				fwrite(&head, sizeof(head), 1, file);
				fwrite(&info, sizeof(info), 1, file);
				std::vector<uint8_t> line((width * 3 + 3) & ~3u);
				for (uint32_t y = 0; y < height; y++)
				{
					const uint8_t *from = static_cast<const uint8_t *>(map) + g_dump_print[i].Offset + static_cast<size_t>(y) * pitch;
					for (uint32_t x = 0; x < width; x++)
					{
						const bool grey = one.what == 1;
						line[x * 3 + 0] = from[x * 4 + (grey ? 3 : 2)];
						line[x * 3 + 1] = from[x * 4 + (grey ? 3 : 1)];
						line[x * 3 + 2] = from[x * 4 + (grey ? 3 : 0)];
					}
					fwrite(line.data(), 1, line.size(), file);
				}
			}
			fclose(file);
			written++;
		}
	}
	for (int i = 0; i < 6; i++)
	{
		if (maps[i] != nullptr)
			g_dump_buffer[i]->Unmap(0, nullptr);
		g_dump_buffer[i].Reset();
	}
	say("Frame Warp: the alpha of the frame with its HUD (format %u): %u to %u of 255, mean %.2f; of the frame without (format %u): %u to %u, mean %.2f",
		alpha_sizes[0][0], alpha_least[0], alpha_most[0], alpha_mean[0], alpha_sizes[1][0], alpha_least[1], alpha_most[1], alpha_mean[1]);
	DeleteFileW(beside(L"framewarp-dump.on").c_str());
	// (The same, under a name only builds that write the alpha go by.)
	DeleteFileW(beside(L"framewarp-dump-alpha.on").c_str());
	DeleteFileW(beside(L"framewarp-dump-made.on").c_str());
	if (g_dump_made)
		say("Frame Warp: those pictures are of a picture frame generation made");
	g_dump_made = false;
	say("Frame Warp: the pictures of one warp (by %.3f degrees) are written next to the add-on: %d of 10 (the last two: the game's own HUD layer and its alpha, if there is one); depth %ux%u, a point z metres away has depth %.9g + %.9g / z",
		g_dump_angle * 57.29577951308232, written, depth_size[0], depth_size[1], g_dump_projection[0], g_dump_projection[1]);
}
// A look at one warp of the stretched case (the game's picture without the HUD of another size than the frame): with
// a file framewarp-dump-stretched.on next to the add-on, the pictures of one such warp are written next to it:
// -shown.bmp (the frame as the game made it, HUD and all, 10-bit read as 8), -picture.bmp (the game's picture without
// the HUD, stretched into the frame's size), -cover.bmp (the HUD's cover: the game's own HUD layer's alpha when it is
// there, else the cover worked out here; white is all), -warped.bmp (what went to the screen), -scene-full.bmp (the
// picture the warp is given: the frame's own pixels outside the HUD, the stretched picture under it) and -gate.bmp
// (the gate at the small picture's size, white is all: where the frame has something the small picture has not; with
// the game's HUD layer, the HUD that layer missed).
static bool g_dump_stretched = false;
static ComPtr<ID3D12Resource> g_sdump_buffer[6];
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_sdump_print[6];
// What one is written as: 1 R10G10B10A2 colour, 2 B8G8R8A8 colour, 3 R8G8B8A8 colour, 4 R8G8B8A8 alpha as grey,
// 5 B8G8R8A8 alpha as grey, 6 R16G16B16A16_FLOAT alpha as grey.
static int g_sdump_kind[6] = {};

// A 16-bit float as a float (for reading the alpha of a half-float HUD layer).
static float half_float(uint16_t h)
{
	const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
	uint32_t exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu, bits;
	if (exponent == 0)
	{
		if (mantissa == 0)
			bits = sign;
		else
		{
			exponent = 127 - 15 + 1;
			while ((mantissa & 0x400u) == 0)
			{
				mantissa <<= 1;
				exponent--;
			}
			mantissa &= 0x3FFu;
			bits = sign | (exponent << 23) | (mantissa << 13);
		}
	}
	else if (exponent == 31)
		bits = sign | 0x7F800000u | (mantissa << 13);
	else
		bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
	float value;
	memcpy(&value, &bits, sizeof(value));
	return value;
}

static bool stretched_dump_record(ID3D12GraphicsCommandList *list, ID3D12Resource *const pictures[6])
{
	ID3D12Resource *use[6] = {};
	for (int i = 0; i < 6; i++)
	{
		g_sdump_buffer[i].Reset();
		g_sdump_kind[i] = 0;
		if (pictures[i] == nullptr)
			continue;
		const D3D12_RESOURCE_DESC desc = pictures[i]->GetDesc();
		int kind = 0;
		if (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
			kind = 1;
		else if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM)
			kind = i == 2 ? 5 : 2;
		else if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
			kind = (i == 2 || i == 5) ? 4 : 3;
		else if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
			kind = i == 2 ? 6 : 0;
		if (kind == 0 || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
			continue;
		uint64_t bytes = 0;
		g_device->GetCopyableFootprints(&desc, 0, 1, 0, &g_sdump_print[i], nullptr, nullptr, &bytes);
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = bytes;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_sdump_buffer[i]))))
			continue;
		g_sdump_kind[i] = kind;
		use[i] = pictures[i];
	}
	bool any = false;
	for (int i = 0; i < 6; i++)
	{
		if (use[i] == nullptr)
			continue;
		any = true;
		// (The fourth is the warped picture, which is a copy's source as it is.)
		D3D12_RESOURCE_BARRIER barrier = transition(use[i], REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		if (i != 3)
			list->ResourceBarrier(1, &barrier);
		D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
		source.pResource = use[i];
		source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		target.pResource = g_sdump_buffer[i].Get();
		target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		target.PlacedFootprint = g_sdump_print[i];
		list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
		barrier = transition(use[i], D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		if (i != 3)
			list->ResourceBarrier(1, &barrier);
	}
	return any;
}

static void stretched_dump_write()
{
	static const wchar_t *const names[6] = {L"framewarp-dump-stretched-shown.bmp", L"framewarp-dump-stretched-picture.bmp",
		L"framewarp-dump-stretched-cover.bmp", L"framewarp-dump-stretched-warped.bmp", L"framewarp-dump-stretched-scene-full.bmp",
		L"framewarp-dump-stretched-gate.bmp"};
	int written = 0;
	for (int i = 0; i < 6; i++)
	{
		if (g_sdump_buffer[i] == nullptr)
			continue;
		void *map = nullptr;
		const uint32_t width = g_sdump_print[i].Footprint.Width, height = g_sdump_print[i].Footprint.Height, pitch = g_sdump_print[i].Footprint.RowPitch;
		if (FAILED(g_sdump_buffer[i]->Map(0, nullptr, &map)) || map == nullptr)
		{
			g_sdump_buffer[i].Reset();
			continue;
		}
		if (FILE *file = _wfsopen(beside(names[i]).c_str(), L"wb", _SH_DENYWR))
		{
			BITMAPFILEHEADER head = {};
			BITMAPINFOHEADER info = {};
			head.bfType = 0x4D42;
			head.bfOffBits = sizeof(head) + sizeof(info);
			head.bfSize = head.bfOffBits + width * height * 3;
			info.biSize = sizeof(info);
			info.biWidth = static_cast<LONG>(width);
			info.biHeight = -static_cast<LONG>(height);
			info.biPlanes = 1;
			info.biBitCount = 24;
			fwrite(&head, sizeof(head), 1, file);
			fwrite(&info, sizeof(info), 1, file);
			std::vector<uint8_t> line((width * 3 + 3) & ~3u);
			for (uint32_t y = 0; y < height; y++)
			{
				const uint8_t *from = static_cast<const uint8_t *>(map) + g_sdump_print[i].Offset + static_cast<size_t>(y) * pitch;
				if (g_sdump_kind[i] == 1)
				{
					for (uint32_t x = 0; x < width; x++)
					{
						uint32_t px = 0;
						memcpy(&px, from + x * 4, 4);
						line[x * 3 + 0] = static_cast<uint8_t>(((px >> 20) & 0x3FFu) >> 2);
						line[x * 3 + 1] = static_cast<uint8_t>(((px >> 10) & 0x3FFu) >> 2);
						line[x * 3 + 2] = static_cast<uint8_t>((px & 0x3FFu) >> 2);
					}
				}
				else if (g_sdump_kind[i] == 2)
				{
					for (uint32_t x = 0; x < width; x++)
					{
						line[x * 3 + 0] = from[x * 4 + 0];
						line[x * 3 + 1] = from[x * 4 + 1];
						line[x * 3 + 2] = from[x * 4 + 2];
					}
				}
				else if (g_sdump_kind[i] == 6)
				{
					for (uint32_t x = 0; x < width; x++)
					{
						uint16_t h = 0;
						memcpy(&h, from + x * 8 + 6, 2);
						const float a = half_float(h);
						const uint8_t g = static_cast<uint8_t>((a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a) * 255.0f + 0.5f);
						line[x * 3 + 0] = line[x * 3 + 1] = line[x * 3 + 2] = g;
					}
				}
				else
				{
					const bool grey = g_sdump_kind[i] == 4 || g_sdump_kind[i] == 5;
					for (uint32_t x = 0; x < width; x++)
					{
						line[x * 3 + 0] = from[x * 4 + (grey ? 3 : 2)];
						line[x * 3 + 1] = from[x * 4 + (grey ? 3 : 1)];
						line[x * 3 + 2] = from[x * 4 + (grey ? 3 : 0)];
					}
				}
				fwrite(line.data(), 1, line.size(), file);
			}
			fclose(file);
			written++;
		}
		g_sdump_buffer[i]->Unmap(0, nullptr);
		g_sdump_buffer[i].Reset();
	}
	DeleteFileW(beside(L"framewarp-dump-stretched.on").c_str());
	g_dump_stretched = false;
	say("Frame Warp: the pictures of one warp of the stretched picture (by %.3f degrees) are written next to the add-on: %d of 6 (shown, the picture without the HUD, its cover, what went to the screen, the picture to warp, the gate; with the game's own HUD layer as the cover, the last two are left out)",
		g_dump_angle * 57.29577951308232, written);
}
static uint64_t g_present_simulated_us = 0;
static std::atomic<uint64_t> g_lag_sum_us{0}, g_lag_count{0}, g_lag_most_us{0}, g_behind_sum{0};
static HANDLE g_sent_event = nullptr;
// (The card watcher stops when this is set and its event is set; the handle is kept so that it can be joined before
// anything it reads is let go of.)
static std::atomic<bool> g_watch_stop{false};
static HANDLE g_watch_thread = nullptr;

static void open_gate(uint64_t gate)
{
	EnterCriticalSection(&g_late_lock);
	if (g_gate != nullptr && g_gate->GetCompletedValue() < gate)
		g_gate->Signal(gate);
	LeaveCriticalSection(&g_late_lock);
}

// The warps as the card ran them: by how much, and by how much they would have been had their frames not been drawn
// ahead (from the game's own camera to the same aim). (Under g_late_lock.)
struct Final
{
	uint64_t count = 0;
	double sum = 0, most = 0, bare_sum = 0, bare_most = 0;
};
static Final g_final;
// What aiming at the game's own next camera did at the gate (see aim_next_camera), for the log. (Under g_late_lock.)
struct NextStat
{
	uint64_t wrote = 0, newer = 0, kept = 0, none = 0, too_far = 0, moved_off = 0;
	double newer_sum = 0, newer_most = 0;
};
static NextStat g_next_stat;
// What the input delay did, for the log: for the warps aimed at the present, the turn the picture was warped by with
// the delay and, for comparison, the turn without it; and the same for the aim again when the card gets to the warp.
// (Under g_late_lock.)
struct DelayStat
{
	uint64_t warps = 0, again = 0;
	double warps_sum = 0, warps_soon_sum = 0, again_sum = 0, again_soon_sum = 0;
	double warps_most = 0, warps_soon_most = 0, again_most = 0, again_soon_most = 0;
};
static DelayStat g_delay;

// The report the warp is aimed by: the newest, or with an input delay the newest that had come that long ago; never
// one older than `floor`, the one the game drew the frame from (the frame is not turned back past its own camera).
// A picture frame generation made has a camera of its own, between two of the game's: for it `floor` is the report
// the game drew the frame before from, and the mouse is not looked up earlier than `floor_us`, the time its camera
// is of.
static uint64_t report_to_aim_by(uint64_t newest, uint64_t floor, uint64_t now, uint64_t further_us = 0, uint64_t floor_us = 0)
{
	const uint64_t delay = static_cast<uint64_t>(std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST)) * 1000 + further_us;
	if (delay == 0 || now < delay)
		return newest;
	const uint64_t aim_us = std::max(now - delay, floor_us);
	uint64_t report = newest;
	for (uint64_t steps = 0; report > floor && steps < ARRIVED - 2 && g_arrived[report % ARRIVED].us > aim_us; steps++)
		report--;
	return report;
}

// A frame aimed at the game's own next camera (Streamline 1.x; see warp_at_present): the cameras are written once more
// when the card gets to the warp, with the newest camera the game has handed over for a frame after this one by then
// (it may have arrived since the present). With none newer the cameras stay as the present wrote them (the same next
// camera again, or the identity when the frame was waiting for one). (Under g_late_lock.)
static bool aim_next_camera(Own &own, uint64_t now)
{
	Frame next;
	bool found = false;
	EnterCriticalSection(&g_lock);
	found = newest_camera_after(own.next_after, next);
	LeaveCriticalSection(&g_lock);
	if (!found)
	{
		g_next_stat.none++;
		return false;
	}
	const Axes drawn = own.rendered;
	const double angle = between(drawn.fwd, next.axes.fwd);
	// (Too far: the cameras stay as they were written at the present.)
	if (!(angle < 0.6))
	{
		g_next_stat.too_far++;
		return false;
	}
	double moved[3] = {};
	if (own.next_has_pos)
		stepped(own.next_pos, next.pos, moved);
	// (A warp that maps each pixel's ray in one step, with no depth, cannot move the eye: a next camera that stands
	// somewhere else is not taken at the gate. The cameras stay as the present wrote them; a frame that asked for
	// the mouse too is aimed again by it in aim_again, which keeps the eye in place.)
	if (own.rotation_only && (moved[0] != 0 || moved[1] != 0 || moved[2] != 0))
	{
		g_next_stat.moved_off++;
		return false;
	}
	float rendered[16], aimed[16], both[32];
	world_to_view(drawn, rendered);
	world_to_view_at(next.axes, moved, aimed);
	memcpy(own.clip_aimed, next.view_to_clip, sizeof(own.clip_aimed));
	Latewarp::buildMatrixBuffer(both, aimed, own.clip_aimed, rendered, own.view_to_clip);
	memcpy(own.map, both, sizeof(both));
	own.aim_target = next.axes;
	own.aim_turn[0] = own.aim_turn[1] = 0;
	own.aim_ahead = between(turned(own.axes, -own.lead[0], -own.lead[1]).fwd, next.axes.fwd);
	own.aim_shift[0] = moved[0];
	own.aim_shift[1] = moved[1];
	own.aim_shift[2] = moved[2];
	if (next.index != own.next_used)
	{
		g_next_stat.newer++;
		g_next_stat.newer_sum += angle;
		g_next_stat.newer_most = std::max(g_next_stat.newer_most, angle);
	}
	else
		g_next_stat.kept++;
	g_next_stat.wrote++;
	own.next_used = next.index;
	own.aimed_us = now;
	return true;
}

// The warp's cameras once more, with the mouse as it is now (or as it was the input delay ago). (Under g_late_lock.)
static bool aim_again(Own &own, uint64_t now, uint64_t *selected = nullptr)
{
	if (own.map == nullptr)
		return false;
	// (A frame whose target is the game's own next camera: that camera first, the newest by the gate; the mouse only
	// if none was handed over at all. The add-on's own extra pictures are not such a frame: each one is aimed at the
	// mouse as it is at its own refresh, so the turn follows the mouse between the game's frames instead of moving
	// a whole game frame at a time, whenever the game hands its next camera over.)
	if (!own.extra && own.aim_next && aim_next_camera(own, now))
		return true;
	if (!own.again && !(own.extra && (own.again_mouse || own.again_reads)))
		return false;
	double turn[2] = {own.turn[0], own.turn[1]};
	uint64_t used = 0;
	// The stick, by now (see "The stick").
	double sticked[2] = {own.stick_was[0], own.stick_was[1]};
	if (own.stick)
	{
		double at[2];
		stick_at(stick_aim_us(now, own.earlier_us, own.stick_floor_us), at);
		sticked[0] = at[0] - own.stick_base[0];
		sticked[1] = at[1] - own.stick_base[1];
		turn[0] += sticked[0] - own.stick_was[0];
		turn[1] += sticked[1] - own.stick_was[1];
	}
	// (With an input delay, a game whose mouse is read as it reads it: the turn for the mouse of then, kept to compare.)
	bool delayed_reads = false;
	double counts_soon[2] = {};
	if (own.again_mouse)
	{
		const uint64_t newest = g_arrived_count.load(std::memory_order_acquire);
		used = report_to_aim_by(newest, own.took, now, own.earlier_us, own.floor_us);
		const Arrived &latest = g_arrived[used % ARRIVED];
		const double counts[2] = {static_cast<double>(latest.sum_x - own.base[0]), static_cast<double>(latest.sum_y - own.base[1])};
		const double steepest = 1.4, pitch = pitch_of(own.axes.fwd), game_pitch = pitch - own.lead[1];
		turn[0] = own.per_count[0] * counts[0] + sticked[0] - own.lead[0];
		turn[1] = own.per_count[1] * counts[1] + sticked[1];
		turn[1] = (std::fabs(game_pitch) < steepest ? std::clamp(game_pitch + turn[1], -steepest, steepest) : game_pitch) - pitch;
	}
	else if (own.again_reads)
	{
		// (A game that hands over no camera, whose mouse is read as the game reads it: the count read as it is now, or
		// with an input delay the count as it was that long ago (between two reads, its share of the move between
		// them; never older than the frame's own), against the count its frame was drawn from. The one aim at the
		// present was the same sum a moment earlier; this keeps the add-on's own later pictures following the mouse
		// as it is now.)
		const double now_at[2] = {static_cast<double>(g_mouse_x.load(std::memory_order_relaxed)), static_cast<double>(g_mouse_y.load(std::memory_order_relaxed))};
		double at[2] = {now_at[0], now_at[1]};
		const int delay = std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST);
		if (delay > 0)
		{
			const uint64_t back = static_cast<uint64_t>(delay) * 1000;
			mouse_read_at(now > back ? now - back : 0, own.again_floor, own.base, at);
		}
		const double counts[2] = {at[0] - static_cast<double>(own.base[0]), at[1] - static_cast<double>(own.base[1])};
		counts_soon[0] = now_at[0] - static_cast<double>(own.base[0]);
		counts_soon[1] = now_at[1] - static_cast<double>(own.base[1]);
		delayed_reads = counts[0] != counts_soon[0] || counts[1] != counts_soon[1];
		const double steepest = 1.4, pitch = pitch_of(own.axes.fwd), game_pitch = pitch - own.lead[1];
		turn[0] = own.per_count[0] * counts[0] + sticked[0] - own.lead[0];
		turn[1] = own.per_count[1] * counts[1] + sticked[1];
		turn[1] = (std::fabs(game_pitch) < steepest ? std::clamp(game_pitch + turn[1], -steepest, steepest) : game_pitch) - pitch;
	}
	const Axes target = turned(own.axes, turn[0], turn[1]);
	const double angle = between(own.axes.fwd, target.fwd);
	// (Too far: the cameras stay as they were written at the present.)
	if (!(angle < 0.6))
		return false;
	double angle_soon = angle;
	if (delayed_reads)
	{
		const double steepest = 1.4, pitch = pitch_of(own.axes.fwd), game_pitch = pitch - own.lead[1];
		double soon[2];
		soon[0] = own.per_count[0] * counts_soon[0] + sticked[0] - own.lead[0];
		soon[1] = own.per_count[1] * counts_soon[1] + sticked[1];
		soon[1] = (std::fabs(game_pitch) < steepest ? std::clamp(game_pitch + soon[1], -steepest, steepest) : game_pitch) - pitch;
		angle_soon = between(own.axes.fwd, turned(own.axes, soon[0], soon[1]).fwd);
	}
	float rendered[16], aimed[16], both[32];
	// To where the newest camera the game has handed over stands by now.
	double moved[3] = {};
	if (own.place)
	{
		Next next;
		{
			std::lock_guard<std::mutex> hold(g_next_lock);
			next = g_next;
		}
		if (own.any_distance)
		{
			for (int i = 0; i < 3 && next.serial != 0; i++)
				moved[i] = next.pos[i] - own.pos[i];
		}
		else if (next.serial > own.handed)
			stepped(own.pos, next.pos, moved);
	}
	views::displacement(own.profile,own.rendered,target,moved);
	// (A one-step warp keeps the eye where the picture's camera stands: the cameras stay as the present wrote them.)
	if (own.rotation_only && (moved[0] != 0 || moved[1] != 0 || moved[2] != 0))
		return false;
	world_to_view(own.rendered, rendered);
	world_to_view_at(target, moved, aimed);
	Latewarp::buildMatrixBuffer(both, aimed, own.clip_aimed[5] != 0 ? own.clip_aimed : own.view_to_clip, rendered, own.view_to_clip);
	memcpy(own.map, both, sizeof(both));
	own.aimed_us = now;
	own.aim_target = target;
	own.aim_turn[0] = turn[0];
	own.aim_turn[1] = turn[1];
	own.aim_ahead = between(turned(own.axes, -own.lead[0], -own.lead[1]).fwd, target.fwd);
	own.aim_shift[0] = moved[0];
	own.aim_shift[1] = moved[1];
	own.aim_shift[2] = moved[2];
	if (selected && own.again_mouse)
		*selected = used;
	rec("A,%llu,%llu,%llu,%.7f,%.7f,%d\n", now, own.handed, used, turn[0], turn[1], own.extra ? 1 : 0);
	if (own.extra)
		return true;
	if (delayed_reads)
	{
		g_delay.again++;
		g_delay.again_sum += angle;
		g_delay.again_soon_sum += angle_soon;
		g_delay.again_most = std::max(g_delay.again_most, angle);
		g_delay.again_soon_most = std::max(g_delay.again_soon_most, angle_soon);
	}
	const double by = angle, bare = between(turned(own.axes, -own.lead[0], -own.lead[1]).fwd, target.fwd);
	g_final.count++;
	g_final.sum += by;
	g_final.most = std::max(g_final.most, by);
	g_final.bare_sum += bare;
	g_final.bare_most = std::max(g_final.bare_most, bare);
	own.moving = own.moving || now - g_last_report_us.load(std::memory_order_relaxed) < 30000;
	return true;
}

static DWORD WINAPI watch_the_card(void *)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	const HANDLE finished = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	uint64_t seen = 0, since = now_us(), game_sum = 0, game_count = 0, warp_sum = 0, warp_count = 0;
	for (;;)
	{
		WaitForSingleObject(g_sent_event, 500);
		if (g_watch_stop.load())
			break;
		const uint64_t sent = g_sent_known.load();
		ID3D12Fence *fence = g_fence.Get();
		if (fence == nullptr || finished == nullptr)
			continue;
		while (seen < sent)
		{
			if (g_watch_stop.load())
				break;
			const uint64_t next = seen + 1;
			// (Found done already, and not the newest: when it was done is not known.)
			bool timed = true;
			if (fence->GetCompletedValue() < next)
			{
				if (FAILED(fence->SetEventOnCompletion(next, finished)) || WaitForSingleObject(finished, 1000) != WAIT_OBJECT_0)
					break;
			}
			else if (next < sent)
				timed = false;
			seen = next;
			const uint64_t done = now_us(), simulated = g_sent_simulated_us[seen % 64].load();
			const uint8_t kind = g_sent_kind[seen % 64].load();
			Own &own = g_own[g_sent_slot[seen % 64].load() % 4];
			if (kind == 1)
			{
				// The card has the game's frame done and waits at the gate: the cameras once more, and on.
				const uint64_t gate = g_sent_gate[seen % 64].load();
				EnterCriticalSection(&g_late_lock);
				if (g_gate != nullptr && g_gate->GetCompletedValue() < gate)
				{
					uint64_t selected = 0;
					if (aim_again(own, done, &selected))
					{
						if (selected && g_sent_kind[(seen + 1) % 64].load() == 2)
							g_warp_report[(seen + 1) % 64].store(selected, std::memory_order_release);
						g_late_count++;
						g_late_sum_us += done - own.handed_us;
					}
					if (own.camera_us != 0 && done > own.camera_us && done - own.camera_us < 200000)
					{
						const uint64_t reach = done - own.camera_us, before = g_reach_us.load(std::memory_order_relaxed);
						g_reach_us.store(before == 0 ? reach : static_cast<uint64_t>(static_cast<double>(before) + (static_cast<double>(reach) - static_cast<double>(before)) * 0.05),
							std::memory_order_relaxed);
						own.camera_us = 0;
					}
					g_gate->Signal(gate);
				}
				LeaveCriticalSection(&g_late_lock);
				continue;
			}
			if (timed)
				g_completed_us[seen % 64].store(done, std::memory_order_release);
			if (kind == 2 && timed)
			{
				EnterCriticalSection(&g_late_lock);
				const uint64_t aimed = own.aimed_us;
				const bool moving = own.moving;
				LeaveCriticalSection(&g_late_lock);
				const uint64_t lag = done - aimed;
				if (done > aimed && lag < 1000000)
				{
					g_lag_sum_us += lag;
					g_lag_count++;
					if (lag > g_lag_most_us.load())
						g_lag_most_us = lag;
					if (moving)
					{
						warp_sum += lag;
						warp_count++;
					}
				}
			}
			if (timed && simulated != 0 && done > simulated && done - simulated < 1000000)
			{
				game_sum += done - simulated;
				game_count++;
			}
			if (done - since >= 500000)
			{
				if (game_count != 0)
				{
					g_osd_game_ms = static_cast<float>(game_sum / 1e3 / game_count);
					g_game_delay_us = game_sum / game_count;
				}
				if (warp_count >= 3)
				{
					g_osd_warp_ms = static_cast<float>(warp_sum / 1e3 / warp_count);
				}
				since = done;
				game_sum = game_count = warp_sum = warp_count = 0;
			}
		}
	}
	if (finished != nullptr)
		CloseHandle(finished);
	return 0;
}

// A gate the watching thread has not opened in a quarter of a second is opened here: the card is never left waiting.
static void open_stale_gates(uint64_t now)
{
	if (g_gate == nullptr)
		return;
	const uint64_t open = g_gate->GetCompletedValue();
	for (uint64_t gate = g_gates; gate > open && g_gates - gate < 60; gate--)
	{
		if (now - g_gate_at_us[gate % 64] < 250000)
			continue;
		open_gate(gate);
		g_gates_forced++;
		break;
	}
}
// Test only: makes every fence wait report a failed drain, to check that a release then lets nothing go of.
static std::atomic<bool> g_test_wait_fail{false};

// Waits until the card has finished the work marked `value` on `fence`, at most `ms`. True when it has (or
// nothing is pending); false when the wait could not be set up, timed out, or the fence does not show the work done
// yet. A false answer means resources that work may read must not be reset or let go of.
static bool fence_wait(ID3D12Fence *fence, uint64_t value, HANDLE done, DWORD ms)
{
	if (g_test_wait_fail.load(std::memory_order_relaxed))
		return false;
	if (fence == nullptr || fence->GetCompletedValue() >= value)
		return true;
	if (done == nullptr)
		return false;
	ResetEvent(done);
	if (FAILED(fence->SetEventOnCompletion(value, done)))
		return false;
	const DWORD waited = WaitForSingleObject(done, ms);
	return (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED) && fence->GetCompletedValue() >= value;
}

// Waits until the card has finished the work marked `value` on g_fence. True when it has (or nothing is pending);
// false when the wait could not be set up, timed out, or the fence does not show the work done yet. A false answer
// means the slot may still be read by the card: do not reset its allocator or list, or overwrite its pictures.
static bool wait_for(uint64_t value)
{
	return fence_wait(g_fence.Get(), value, g_done, 2000);
}

// --- Frames of the add-on's own, between the game's -----------------------------

// The game's newest finished frame is warped once more, to where the mouse
// points by then, and shown, a number of times before the game's next frame is
// finished. No new picture of the world is made: only the turn (and the walk)
// is newer. This is the add-on's own; NVIDIA's Frame Warp in THE FINALS warps
// each frame once. Each such frame is one more of NVIDIA's warps of the same
// inputs.
//
// Measured in Cyberpunk 2077: work handed to the game's own queue is done by
// the card about 11 ms later (behind the game's frame), work handed to a queue
// of the add-on's own about 1.6 ms later. And the game names the swap chain's
// next buffer a frame's work before the card fills it. So these frames go
// through a queue of the add-on's own to a swap chain of its own, in a window
// of its own that covers the game's and lets the mouse through. Every frame
// seen is then the add-on's: the game's frames that are not warped are shown
// there as the game made them.
static std::atomic<int> g_extra_fps{0};
// (The most that can be asked for by number. One more than it: no limit, each is sent as soon as the card has the one before done.)
static const int EXTRA_MOST = 1000;
static std::atomic<bool> g_menu_open{false}, g_over_showing{false};
// A test, from a file framewarp-layer-test.txt beside the add-on (looked up a few times a second), of what it is about
// these frames that makes the game's own frames older: 1: the frames between the game's are warped on the card but not
// shown; 2: they are shown but not warped (the warp of the game's frame, again); 3: there are none; 5: the layer is a
// small square in the corner of the game's window; 6: the layer is presented to but hidden; 7: the game's frames are not
// held back. (Measured with 1: the game's frames as fresh as without the layer; with 2: as old as with all of it. So it
// is the showing, not the warps' work on the card.)
//
// While the layer is shown, the game's frame is not handed on before the card has the one before done (the add-on's
// own; not NVIDIA's). Measured at 2560x1440, 56 to 58 frames a second, 250 to 290 a second shown: without it the card
// had each of the game's frames whole 46 to 49 ms after its present, with 4 earlier steps unfinished at the hand-over,
// and the warps were by 3.2 to 4.2 degrees on average; with it 18.7 ms, none unfinished, 0.75 to 1.2 degrees, and the
// game's frames a second the same. Each frame is held 7 to 8 ms.
static std::atomic<int> g_layer_test{0};
// The layer's swap chain made waitable, from a file framewarp-layer-waitable.on beside the add-on: the swap chain is
// made with DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT at a maximum latency of 1 frame, and the layer waits on
// the swap chain's own frame-latency waitable object before it draws a picture (over_draw), so its pictures do not
// pile up ahead of the screen. Without the file the layer is timed by its refresh slots alone, as before; a system
// that refuses the waitable chain falls back to that too.
static std::atomic<bool> g_layer_waitable{false};
// How long the layer waits on that object before the slot is passed over, ms.
static const DWORD LATENCY_WAIT_MS = 4;
// The game's frames a second and the frames a second shown (the layer's, while it is over the game), for the counters,
// over a second. A time the layer had nothing new to show (the aim as it was) counts as shown: the picture on the screen
// was the one a new frame would have been. Counting only new pictures, the number went up and down with the mouse.
static std::atomic<float> g_fps_base{0}, g_fps_shown{0};
// The game's own frames a second: without the pictures frame generation makes of them.
static std::atomic<float> g_fps_game{0};
// The counters on screen (the menu's Advanced part): the small ones not shown, and a big one on black.
static std::atomic<bool> g_osd_hide{false}, g_osd_big{false};
// The presents that were the first of one of the game's frames.
static std::atomic<uint64_t> g_game_frames{0};
static std::atomic<HWND> g_over_window{nullptr};
// NVIDIA's runtime, used by one thread at a time; and a count that goes up when the picture's textures are let go.
static std::mutex g_ngx_lock;
static std::atomic<uint64_t> g_epoch{0};

// One of the game's frames as it was taken at its present: what it takes to show it, and to warp it once more.
struct Taken
{
	bool warp = false;
	bool fallback = false;  // (of a game without Streamline: its extra frames wait for cal_trusted too)
	uint64_t epoch = 0, at_us = 0, ready = 0;
	// (Its pictures are whole once the card has passed `ready` on this fence.)
	ComPtr<ID3D12Fence> fence;
	WarpInputs in;
	float both[32] = {}, rendered[16] = {}, aimed[16] = {}, view_to_clip[16] = {};
	Own aim;
	ComPtr<ID3D12Resource> colour, depth, hudless, ui, mask;
	// (The HUD-holding pass's mask, when it was used for this frame: its three textures turn with the presents, as
	// the frame's own do, so the layer keeps them alive here. The picture it goes with is `colour`.)
	ComPtr<ID3D12Resource> hold_mask;
	uint32_t width = 0, height = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	// (The frame's copied motion vectors, when ExtraMotionAware was on and the plan in mv_plan accepted them. The
	// ComPtr keeps the ring slot alive while this taken frame waits for the extra layer.)
	ComPtr<ID3D12Resource> motion;
	uint32_t motion_decode = 0, motion_flags = 0, motion_size[2] = {}, frame_index = 0;
	uint8_t motion_reason = MV_NO_COPY;
	float motion_invalid = 0, motion_jitter[2] = {}, motion_scale[2] = {}, motion_rotation[16] = {}, motion_proj[2] = {};
	uint64_t game_us = 0;
};
static std::mutex g_taken_lock;
static std::deque<Taken> g_queue_of_taken;
// (The thread that presents.)
static bool g_taken_now = false;

struct Over
{
	std::atomic<uint64_t> shown{0}, warped{0}, plain{0}, same{0}, busy{0}, failed{0}, taken{0}, dropped{0}, timed{0}, lag_sum_us{0}, lag_most_us{0}, present_most_us{0};
	// Of the pictures shown: those drawn on a new game frame, and those drawn for a newer aim between two of them. How
	// many times the layer's thread came to draw while the card was still on the one before, and how long it waited
	// there (sum, most), microseconds.
	std::atomic<uint64_t> fresh_shown{0}, aim_shown{0}, waited{0}, wait_sum_us{0}, wait_most_us{0};
	// The waitable swap chain (g_layer_waitable): pictures that waited on its frame-latency object before being drawn,
	// how long the wait took (sum, most; microseconds) and how many slots were passed over because it was not ready.
	std::atomic<uint64_t> latency_waited{0}, latency_wait_sum_us{0}, latency_wait_most_us{0}, latency_missed{0};
	// Warped but not shown, shown again but not warped (the test), and how long after its present the card had each of the game's frames whole.
	std::atomic<uint64_t> unseen{0}, again{0}, age_sum_us{0}, age_most_us{0}, held{0}, held_sum_us{0}, presents{0};
	// Where each picture the layer handed over fell in its refresh slot: from the refresh boundary the slot starts at to
	// the Present call, microseconds (least, sum, most, how many); how many were handed over a refresh or more after
	// it, how many times the layer's thread was held up past its boundary, and the period and the pause between the
	// boundaries it is pacing to (0 while it is not: the screen's refreshes not known, or the limit off).
	std::atomic<uint64_t> slot_least_us{0}, slot_sum_us{0}, slot_most_us{0}, slot_count{0}, slot_late{0}, slot_skipped{0}, slot_period_us{0}, slot_pace_us{0};
	// Where the game's own presents fell in the screen's refresh (the layer shown): microseconds after the boundary
	// before them, sum and most, how many.
	std::atomic<uint64_t> game_slot_sum_us{0}, game_slot_most_us{0}, game_slot_count{0};
};
static Over g_over;

// The aim of a warp, for one more warp of the same frame.
static void copy_aim(Own &to, const Own &from)
{
	to.profile = from.profile;
	to.axes = from.axes;
	memcpy(to.view_to_clip, from.view_to_clip, sizeof(to.view_to_clip));
	memcpy(to.per_count, from.per_count, sizeof(to.per_count));
	memcpy(to.base, from.base, sizeof(to.base));
	to.rendered = from.rendered;
	to.earlier_us = from.earlier_us;
	to.floor_us = from.floor_us;
	memcpy(to.clip_aimed, from.clip_aimed, sizeof(to.clip_aimed));
	to.any_distance = from.any_distance;
	to.took = from.took;
	memcpy(to.turn, from.turn, sizeof(to.turn));
	to.place = from.place;
	to.handed = from.handed;
	memcpy(to.pos, from.pos, sizeof(to.pos));
	to.aim_next = from.aim_next;
	to.next_has_pos = from.next_has_pos;
	to.next_after = from.next_after;
	to.next_used = from.next_used;
	memcpy(to.next_pos, from.next_pos, sizeof(to.next_pos));
	memcpy(to.lead, from.lead, sizeof(to.lead));
	to.again = from.again;
	to.again_mouse = from.again_mouse;
	to.again_reads = from.again_reads;
	to.again_floor = from.again_floor;
	to.stick = from.stick;
	memcpy(to.stick_base, from.stick_base, sizeof(to.stick_base));
	memcpy(to.stick_was, from.stick_was, sizeof(to.stick_was));
	to.stick_floor_us = from.stick_floor_us;
	to.simulated_us = from.simulated_us;
}

// Each frame's pictures are in textures of their own, three in turn: the frame being shown keeps its own while the
// game's next are written. (The thread that presents, once for each frame taken.)
static void turn_pictures()
{
	std::swap(g_colour, g_colour_before[0]);
	std::swap(g_colour_before[0], g_colour_before[1]);
	std::swap(g_cover, g_cover_before[0]);
	std::swap(g_cover_before[0], g_cover_before[1]);
	std::swap(g_cover_gate, g_cover_gate_before[0]);
	std::swap(g_cover_gate_before[0], g_cover_gate_before[1]);
	std::swap(g_scene_full, g_scene_full_before[0]);
	std::swap(g_scene_full_before[0], g_scene_full_before[1]);
	std::swap(g_mask, g_mask_before[0]);
	std::swap(g_mask_before[0], g_mask_before[1]);
}

// A frame of the game's that is not warped (the mouse still, a menu): taken as it is. (The thread that presents.)
static ComPtr<ID3D12GraphicsCommandList> g_plain_list;
static ID3D12CommandList *g_plain_inside = nullptr;
static thread_local bool t_making_plain = false;
// (And the list the HUD is laid on with.)
static ID3D12CommandList *g_bare_inside = nullptr;
static thread_local bool t_making_bare = false;
static ComPtr<ID3D12CommandAllocator> g_plain_allocator[4];
static ComPtr<ID3D12DescriptorHeap> g_plain_views[4];  // (two each: an SRV then a UAV, for the bridge's compute pass)
static uint64_t g_plain_sent_of[4] = {}, g_plain_sent = 0, g_plains = 0;
static ComPtr<ID3D12Fence> g_plain_fence;

static void take_plain(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain)
{
	if (swapchain->get_device()->get_api() != reshade::api::device_api::d3d12)
		return;
	ID3D12Resource *back = reinterpret_cast<ID3D12Resource *>(swapchain->get_current_back_buffer().handle);
	ID3D12CommandQueue *native_queue = reinterpret_cast<ID3D12CommandQueue *>(queue->get_native());
	ID3D12Device *device = g_list_device.Get();
	// (The picture's textures are made at the first warp: none taken before that.)
	if (back == nullptr || native_queue == nullptr || device == nullptr || g_output == nullptr || g_done == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = back->GetDesc();
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(desc.Format)};
	if (memcmp(like, g_picture_like, sizeof(like)) != 0)
		return;
	const bool bgra = bgra_format(desc.Format);
	if (bgra && !back_objects())
		return;
	if (g_plain_list == nullptr)
	{
		if (g_plain_fence != nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_plain_fence))))
			return;
		for (int i = 0; i < 4; i++)
		{
			D3D12_DESCRIPTOR_HEAP_DESC heap = {};
			heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap.NumDescriptors = 2;
			heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_plain_views[i]))))
				return;
		}
		for (ComPtr<ID3D12CommandAllocator> &allocator : g_plain_allocator)
			if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
				return;
		ComPtr<ID3D12GraphicsCommandList> list;
		t_making_plain = true;
		const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_plain_allocator[0].Get(), nullptr, IID_PPV_ARGS(&list));
		t_making_plain = false;
		if (FAILED(made))
			return;
		list->Close();
		if (g_plain_inside == nullptr)
			g_plain_inside = list.Get();
		g_plain_list = list;
	}
	const DXGI_FORMAT written = g_output->GetDesc().Format;
	turn_pictures();
	if (g_colour == nullptr && (g_colour = texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) == nullptr)
		return;
	const int slot = static_cast<int>(g_plains++ % 4);
	// (The card must be done with the slot before its allocator or list is reset. If the wait fails, nothing is
	// reset or handed over here: the slot is left as it is and waited for again on its next turn.)
	if (!fence_wait(g_plain_fence.Get(), g_plain_sent_of[slot], g_done, 2000))
	{
		if (!g_said_plain_wait)
		{
			g_said_plain_wait = true;
			say("Frame Warp extra: the card did not finish with the plain layer's slot %d within 2 s (sent %llu, completed %llu); the slot is left as it is and waited for again",
				slot, static_cast<unsigned long long>(g_plain_sent_of[slot]),
				static_cast<unsigned long long>(g_plain_fence != nullptr ? g_plain_fence->GetCompletedValue() : 0));
		}
		return;
	}
	if (FAILED(g_plain_allocator[slot]->Reset()) || FAILED(g_plain_list->Reset(g_plain_allocator[slot].Get(), nullptr)))
		return;
	ID3D12GraphicsCommandList *list = g_plain_list.Get();
	if (bgra)
	{
		// (A BGRA buffer is read into our RGBA picture by the bridge's compute pass; the still frame is then
		// warped on the add-on's own layer as it is.)
		back_to_colour(list, g_plain_views[slot].Get(), g_colour.Get(), back, desc.Width, desc.Height, D3D12_RESOURCE_STATE_PRESENT);
	}
	else
	{
		D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
			transition(g_colour.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
		list->ResourceBarrier(2, barriers);
		list->CopyResource(g_colour.Get(), back);
		barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
		barriers[1] = transition(g_colour.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST);
		list->ResourceBarrier(2, barriers);
	}
	if (FAILED(list->Close()))
		return;
	ID3D12CommandList *lists[] = {g_plain_inside};
	native_queue->ExecuteCommandLists(1, lists);
	g_plain_sent_of[slot] = ++g_plain_sent;
	native_queue->Signal(g_plain_fence.Get(), g_plain_sent);
	Taken taken;
	taken.epoch = g_epoch.load();
	taken.at_us = now_us();
	taken.fence = g_plain_fence;
	taken.ready = g_plain_sent;
	taken.colour = g_colour;
	taken.width = static_cast<uint32_t>(desc.Width);
	taken.height = desc.Height;
	taken.format = written;
	std::lock_guard<std::mutex> hold(g_taken_lock);
	g_queue_of_taken.push_back(std::move(taken));
	g_taken_now = true;
}

// The add-on's own thread, queue, window and swap chain.
static ComPtr<ID3D12GraphicsCommandList> g_extra_list;
// (True between a successful Reset and a successful Close, as for g_list.)
static bool g_extra_open = false;
static ID3D12CommandList *g_extra_inside = nullptr;
static thread_local bool t_making_extra = false;
static ComPtr<ID3D12CommandAllocator> g_extra_allocator;
static Own *g_extra_own = nullptr;
static ComPtr<ID3D12CommandQueue> g_over_queue;
static ComPtr<ID3D12Fence> g_over_fence;
static std::atomic<uint64_t> g_over_sent{0};
// The thread that shows the layer's pictures, and the event that asks it to leave. The handle is kept so that a
// device's release can stop the thread and wait for it to have left before anything it uses is let go of.
static HANDLE g_over_thread = nullptr, g_over_stop_event = nullptr;
static std::atomic<bool> g_over_stop{false};
// (How long a device's release waits for that thread to leave: longer than its longest wait on the card, 2 s.)
static const DWORD OVER_STOP_MS = 5000;
// (Set when a device's release could not finish: the layer's thread has not left, the card watcher has not left,
// or the card has not finished with the device's work. Something of that device is still held then. No new device
// makes its objects while this is set: the release is tried again first, with the device kept here. A stopped
// thread that has since ended is reaped by the next try.)
static std::atomic<bool> g_release_pending{false};
static ComPtr<ID3D12Device> g_release_device;
// (Which step last said in the log why the release could not finish: 0 none, 1 the layer's thread, 2 the card
// watcher, 3 the card's work. One line for each step, reset when a release finishes, so a retry that gets further
// says what it now waits for.)
static std::atomic<int> g_release_said_stage{0};
// (True once the layer's held window and swap chain have been told in the log; reset when its thread starts.)
static std::atomic<bool> g_over_drain_said{false};
// (Tried once for each device: over_objects is not tried again after a failure until the device is released.)
static bool g_over_tried = false;
// Tests and only tests turn this on (tests/device_lifecycle_tests.h): the layer's thread then shows a picture the
// test hands it, with no game window and no game frames, so that its start, stop and making again on a new device
// can be checked offline. Off in the game.
static std::atomic<bool> g_over_test{false};
// Test only: counts the layer's own objects made (1 for the first device, 2 for the second), for names of the
// test's screen textures and the layer's queue and list that the D3D12 debug layer reports errors with.
static int g_over_test_gen = 0;
static std::atomic<bool> g_over_screen_up{false};
static ComPtr<ID3D12Resource> g_over_test_colour;
static uint32_t g_over_test_width = 0, g_over_test_height = 0;
static DXGI_FORMAT g_over_test_format = DXGI_FORMAT_UNKNOWN;
static std::atomic<IDXGISwapChain3 *> g_over_test_chain{nullptr};
// Test only: keeps the layer's thread in its leaving wait until cleared, and shortens the release's join wait, so
// that a timed-out shutdown and its retry can be checked without a five-second pause.
static std::atomic<bool> g_over_test_exit_hold{false};
static std::atomic<DWORD> g_over_test_stop_ms{0};

// (Lets go of the layer's own queue, fence, list, allocator and upload buffer, and the state that says they were
// made. The thread that uses them must have left first, and the card must be done with its last picture.)
static void over_forget_objects()
{
	if (g_extra_list != nullptr && g_extra_open)
		g_extra_list->Close();
	g_extra_open = false;
	g_extra_inside = nullptr;
	g_extra_list.Reset();
	g_extra_allocator.Reset();
	if (g_extra_own != nullptr)
	{
		if (g_extra_own->map != nullptr && g_extra_own->buffer != nullptr)
			g_extra_own->buffer->Unmap(0, nullptr);
		g_extra_own->map = nullptr;
		g_extra_own->buffer.Reset();
		delete g_extra_own;
		g_extra_own = nullptr;
	}
	g_over_queue.Reset();
	g_over_fence.Reset();
	g_over_sent.store(0);
	// (The optional motion-vector copies and tile buffer belong to this device and its sizes; the capture picture too.)
	mv_forget_objects();
	g_cap_output.Reset();
	memset(g_cap_like, 0, sizeof(g_cap_like));
	g_over_tried = false;
}

static bool over_objects()
{
	if (g_extra_list != nullptr)
		return true;
	ID3D12Device *device = g_list_device.Get();
	// (Nothing new while the layer is being asked to leave, or while an old device's release is unfinished.)
	if (g_release_pending.load(std::memory_order_relaxed) || g_over_stop.load(std::memory_order_relaxed) || g_over_tried || device == nullptr || g_device == nullptr)
		return false;
	g_over_tried = true;
	g_extra_own = new Own;
	D3D12_COMMAND_QUEUE_DESC queue = {};
	queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	queue.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_UPLOAD;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = 256;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	void *map = nullptr;
	if (FAILED(g_device->CreateCommandQueue(&queue, IID_PPV_ARGS(&g_over_queue))) ||
		FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_over_fence))) ||
		FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_extra_allocator))) ||
		FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
			IID_PPV_ARGS(&g_extra_own->buffer))) ||
		FAILED(g_extra_own->buffer->Map(0, nullptr, &map)))
	{
		say("Frame Warp extra: the add-on's own queue could not be made");
		over_forget_objects();
		g_over_tried = true;
		return false;
	}
	g_extra_own->map = static_cast<float *>(map);
	g_extra_own->extra = true;
	t_making_extra = true;
	ComPtr<ID3D12GraphicsCommandList> list;
	const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_extra_allocator.Get(), nullptr, IID_PPV_ARGS(&list));
	t_making_extra = false;
	if (FAILED(made))
	{
		over_forget_objects();
		g_over_tried = true;
		return false;
	}
	g_extra_open = true;
	if (SUCCEEDED(list->Close()))
		g_extra_open = false;
	if (g_extra_inside == nullptr)
		g_extra_inside = list.Get();
	g_extra_list = list;
	if (g_over_test.load(std::memory_order_relaxed))
	{
		// (The offline test: names for the debug layer, so that its errors say which object they are about.)
		const int gen = ++g_over_test_gen;
		wchar_t name[32];
		swprintf_s(name, L"layer queue %d", gen);
		g_over_queue->SetName(name);
		g_over_fence->SetName(L"layer fence");
		g_extra_list->SetName(L"layer list");
		g_extra_own->buffer->SetName(L"layer upload");
	}
	say("Frame Warp extra: the add-on has a queue of its own on the card");
	return true;
}

// The game's frames a second and the frames a second shown, written on the layer (ReShade's own counter is drawn on the
// game's frames, which are under it). (The buffer is the big counter's size; the small one is written in a corner of it.)
static const UINT LABEL_WIDTH = 768, LABEL_HEIGHT = 320, LABEL_SMALL_WIDTH = 320, LABEL_SMALL_HEIGHT = 92;

// The big counter (the menu's Advanced part). Its words and digits are painted once, by GDI, into one picture. What
// it shows is then put together out of pieces of that picture: by ReShade on the game's own frames, and copied piece
// by piece into the layer's label while the layer is shown.
struct Piece
{
	int x = 0, y = 0, w = 0, h = 0;
};
enum
{
	NAME_FPS,
	NAME_BASE,
	NAME_GEN,
	NAME_SHOWN,
	NAME_PC,
	NAME_GPU,
	NAMES
};
static const UINT ATLAS_WIDTH = 640, ATLAS_HEIGHT = 448;
static const int BIG_PAD_X = 32, BIG_PAD_Y = 18, BIG_GAP = 44, BIG_UNIT_GAP = 11;
static const int BIG_HEADER = 32;

// The setting is part of the age of the selected mouse report. Display it
// separately so it stays visible at idle without adding it to latency twice.
static int overlay_delay()
{
	return g_on.load() && !g_gave_up.load() ? std::clamp(g_input_delay_ms.load(), 0, INPUT_DELAY_MOST) : -1;
}
struct Big
{
	bool ready = false;
	// (Red, green, blue and all of alpha, a byte each.)
	std::vector<uint32_t> pixels;
	Piece digit[10], dash, point, names[NAMES], ms;
	Piece status[2], delay, inactive, small_ms, small_digit[10];
	// A digit's width, a row's height, the whole width; where the letters stand in a piece.
	int cell = 0, row = 0, width = 0, value_ascent = 0, name_ascent = 0;
};
static Big g_big;
static std::once_flag g_big_once;

static bool big_ready()
{
	std::call_once(g_big_once, [] {
		const HDC dc = CreateCompatibleDC(nullptr);
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = ATLAS_WIDTH;
		info.bmiHeader.biHeight = -static_cast<LONG>(ATLAS_HEIGHT);
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		void *memory = nullptr;
		const HBITMAP bitmap = dc != nullptr ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0) : nullptr;
		const HFONT value = CreateFontW(-58, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
			DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		const HFONT name = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
			DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		const HFONT header = CreateFontW(-19, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
			DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		if (bitmap != nullptr && memory != nullptr && value != nullptr && name != nullptr && header != nullptr)
		{
			const HGDIOBJ bitmap_before = SelectObject(dc, bitmap);
			memset(memory, 0, ATLAS_WIDTH * ATLAS_HEIGHT * 4);
			SetBkMode(dc, TRANSPARENT);
			// The digits (and a dash, for a number not known yet), each in a cell of the widest's width: white.
			const HGDIOBJ font_before = SelectObject(dc, value);
			TEXTMETRICW metrics = {};
			GetTextMetricsW(dc, &metrics);
			const int value_height = metrics.tmHeight;
			g_big.value_ascent = metrics.tmAscent;
			SetTextColor(dc, RGB(255, 255, 255));
			int cell = 0;
			for (wchar_t c = L'0'; c <= L'9'; c++)
			{
				SIZE size = {};
				GetTextExtentPoint32W(dc, &c, 1, &size);
				cell = std::max(cell, static_cast<int>(size.cx));
			}
			cell += 2;
			int x = 2, y = 2;
			for (int i = 0; i <= 11; i++)
			{
				const wchar_t c = i < 10 ? static_cast<wchar_t>(L'0' + i) : i == 10 ? L'-' : L'.';
				SIZE size = {};
				GetTextExtentPoint32W(dc, &c, 1, &size);
				const int width = i == 11 ? static_cast<int>(size.cx) : cell;
				TextOutW(dc, x + (width - static_cast<int>(size.cx)) / 2, y, &c, 1);
				(i < 10 ? g_big.digit[i] : i == 10 ? g_big.dash : g_big.point) = {x, y, width, value_height};
				x += width + 2;
			}
			// The words, one under the other: grey, smaller, a little apart.
			SelectObject(dc, name);
			GetTextMetricsW(dc, &metrics);
			g_big.name_ascent = metrics.tmAscent;
			SetTextColor(dc, RGB(150, 158, 172));
			SetTextCharacterExtra(dc, 1);
			static const wchar_t *const WORDS[NAMES + 1] = {L"FPS", L"BASE FPS", L"FRAME GEN FPS", L"SHOWN FPS", L"TURN LATENCY", L"TURN TO GPU", L"ms"};
			y += value_height + 4;
			int widest = 0;
			for (int i = 0; i <= NAMES; i++)
			{
				const int length = static_cast<int>(wcslen(WORDS[i]));
				SIZE size = {};
				GetTextExtentPoint32W(dc, WORDS[i], length, &size);
				TextOutW(dc, 2, y, WORDS[i], length);
				(i < NAMES ? g_big.names[i] : g_big.ms) = {2, y, static_cast<int>(size.cx) + 2, static_cast<int>(metrics.tmHeight)};
				if (i < NAMES)
					widest = std::max(widest, static_cast<int>(size.cx) + 2);
				y += metrics.tmHeight + 2;
			}
			SelectObject(dc, header);
			GetTextMetricsW(dc, &metrics);
			int left = 2;
			const auto part = [&](const wchar_t *word) {
				const int length = static_cast<int>(wcslen(word));
				SIZE size = {};
				GetTextExtentPoint32W(dc, word, length, &size);
				TextOutW(dc, left, y, word, length);
				const Piece piece{left, y, static_cast<int>(size.cx), static_cast<int>(metrics.tmHeight)};
				left += piece.w + 4;
				return piece;
			};
			SetTextColor(dc, RGB(102, 230, 174));
			g_big.status[1] = part(L"FRAME WARP ON");
			SetTextColor(dc, RGB(255, 178, 115));
			g_big.status[0] = part(L"FRAME WARP OFF");
			y += metrics.tmHeight + 2;
			left = 2;
			SetTextColor(dc, RGB(178, 188, 204));
			g_big.delay = part(L"INPUT DELAY");
			g_big.inactive = part(L"DELAY INACTIVE");
			g_big.small_ms = part(L"ms");
			for (int i = 0; i < 10; ++i)
			{
				const wchar_t digit[] = {static_cast<wchar_t>(L'0' + i), 0};
				g_big.small_digit[i] = part(digit);
			}
			y += metrics.tmHeight + 2;
			GdiFlush();
			g_big.cell = cell;
			g_big.row = value_height - 4;
			g_big.width = BIG_PAD_X + widest + BIG_GAP + 4 * cell + BIG_UNIT_GAP + g_big.ms.w + BIG_PAD_X;
			const uint32_t *const bits = static_cast<const uint32_t *>(memory);
			g_big.pixels.resize(ATLAS_WIDTH * ATLAS_HEIGHT);
			for (UINT i = 0; i < ATLAS_WIDTH * ATLAS_HEIGHT; i++)
				g_big.pixels[i] = ((bits[i] >> 16) & 255) | (bits[i] & 0xFF00) | ((bits[i] & 255) << 16) | 0xFF000000u;
			g_big.ready = x <= static_cast<int>(ATLAS_WIDTH) && y <= static_cast<int>(ATLAS_HEIGHT) && g_big.width <= static_cast<int>(LABEL_WIDTH) &&
				left <= static_cast<int>(ATLAS_WIDTH) && BIG_PAD_Y * 2 + BIG_HEADER + 3 * g_big.row + 4 <= static_cast<int>(LABEL_HEIGHT);
			SelectObject(dc, font_before);
			SelectObject(dc, bitmap_before);
		}
		if (value != nullptr)
			DeleteObject(value);
		if (name != nullptr)
			DeleteObject(name);
		if (header != nullptr)
			DeleteObject(header);
		if (bitmap != nullptr)
			DeleteObject(bitmap);
		if (dc != nullptr)
			DeleteDC(dc);
		if (!g_big.ready)
			say("Frame Warp: the big counter could not be painted; it is not shown");
	});
	return g_big.ready;
}

// What the big counter says: the frames a second (the game's own and the pictures shown apart, where frame generation
// or the extra frames make more of them), and latency in tenths of a millisecond.
struct BigRow
{
	int name = 0, value = -1;
	bool unit = false;
};
static int big_rows(BigRow rows[3])
{
	const bool on = g_on.load() && !g_gave_up.load();
	const auto whole = [](float number) { return number > 0 ? static_cast<int>(number + 0.5f) : 0; };
	const int presents = whole(g_fps_base.load());
	int count = 0;
	// (While the menu's frame generation runs: the two rows always, so that they do not come and go.)
	if (g_fg_test.load(std::memory_order_relaxed) != 0 && g_dlssg_asked.load() != 0)
	{
		rows[count++] = {NAME_BASE, whole(g_fps_game.load()), false};
		rows[count++] = {NAME_GEN, presents, false};
	}
	else if (on && g_extra_fps.load() > 0 && g_over_showing.load())
	{
		rows[count++] = {NAME_BASE, presents, false};
		rows[count++] = {NAME_SHOWN, whole(g_fps_shown.load()), false};
	}
	else
		rows[count++] = {NAME_FPS, presents, false};
	const auto latency = latency_now();
	rows[count++] = {latency.us && !latency.flip ? NAME_GPU : NAME_PC, latency.us ? static_cast<int>((latency.us + 50) / 100) : -1, true};
	return count;
}
static int big_height(int count)
{
	return BIG_PAD_Y * 2 + BIG_HEADER + count * g_big.row + 4;
}
// Each piece and where its top left corner goes: the word on the left, the number's digits up to a line on the right,
// "ms" after that line.
template <class Put>
static void big_compose(const BigRow *rows, int count, int delay, Put &&put)
{
	put(g_big.status[delay >= 0], BIG_PAD_X, BIG_PAD_Y);
	int end = g_big.width - BIG_PAD_X;
	const auto header_right = [&](const Piece &piece) {
		end -= piece.w;
		put(piece, end, BIG_PAD_Y);
	};
	if (delay < 0)
		header_right(g_big.inactive);
	else
	{
		header_right(g_big.small_ms);
		end -= 4;
		header_right(g_big.small_digit[delay % 10]);
		if (delay >= 10)
			header_right(g_big.small_digit[delay / 10]);
		end -= 8;
		header_right(g_big.delay);
	}
	const int right = g_big.width - BIG_PAD_X - g_big.ms.w - BIG_UNIT_GAP;
	for (int i = 0; i < count; i++)
	{
		const int y = BIG_PAD_Y + BIG_HEADER + i * g_big.row, word_y = y + g_big.value_ascent - g_big.name_ascent;
		put(g_big.names[rows[i].name], BIG_PAD_X, word_y);
		if (rows[i].value < 0)
		{
			put(g_big.dash, right - 2 * g_big.cell, y);
			put(g_big.dash, right - g_big.cell, y);
		}
		else
		{
			int value = std::min(rows[i].value, 9999), x = right;
			if (rows[i].unit)
			{
				x -= g_big.cell;
				put(g_big.digit[value % 10], x, y);
				value /= 10;
				x -= g_big.point.w;
				put(g_big.point, x, y);
			}
			do
			{
				x -= g_big.cell;
				put(g_big.digit[value % 10], x, y);
				value /= 10;
			} while (value != 0);
		}
		if (rows[i].unit)
			put(g_big.ms, right + BIG_UNIT_GAP, word_y);
	}
}

struct Screen
{
	HWND window = nullptr;
	ComPtr<IDXGISwapChain3> chain;
	ComPtr<ID3D12Resource> buffers[3], output, label;
	uint32_t *label_map = nullptr;
	// What is written in it, and how much of it that takes (none: nothing is shown).
	wchar_t label_text[160] = {};
	UINT label_size[2] = {};
	bool label_big = false;
	uint32_t width = 0, height = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	bool tearing = false, visible = false, failed = false;
	// The swap chain's own frame-latency waitable object (when the chain was made waitable: see g_layer_waitable), and
	// whether the chain that is made now was asked to be waitable.
	HANDLE latency = nullptr;
	bool waitable = false, waitable_asked = false;
	// (The waitable object's signal was used up without a picture presented: the swap chain is made anew next time.)
	bool remake = false;
	RECT at = {};
	~Screen()
	{
		if (latency != nullptr)
			CloseHandle(latency);
	}
};

static LRESULT CALLBACK over_proc(HWND window, UINT message, WPARAM first, LPARAM second)
{
	// (Never the window the mouse or the keys go to.)
	if (message == WM_NCHITTEST)
		return HTTRANSPARENT;
	if (message == WM_MOUSEACTIVATE)
		return MA_NOACTIVATE;
	return DefWindowProcW(window, message, first, second);
}

// Windows' own DXGI (the game's folder has ReShade under that name).
static ComPtr<IDXGIFactory2> windows_factory()
{
	wchar_t path[MAX_PATH + 16] = {};
	const UINT length = GetSystemDirectoryW(path, MAX_PATH);
	if (length == 0 || length >= MAX_PATH)
		return nullptr;
	wcscat_s(path, L"\\dxgi.dll");
	const HMODULE dxgi = LoadLibraryW(path);
	const auto make = dxgi != nullptr ? reinterpret_cast<HRESULT(WINAPI *)(UINT, REFIID, void **)>(GetProcAddress(dxgi, "CreateDXGIFactory2")) : nullptr;
	ComPtr<IDXGIFactory2> factory;
	if (make == nullptr || FAILED(make(0, IID_PPV_ARGS(&factory))))
		return nullptr;
	return factory;
}

// (Only while the card has nothing of the layer's in hand: it copies from this buffer.)
static void label_write(Screen &screen, int base, int shown)
{
	if (screen.label_map == nullptr)
		return;
	const bool ten = screen.format == DXGI_FORMAT_R10G10B10A2_UNORM;
	const auto stored = [ten](uint32_t red, uint32_t green, uint32_t blue) {
		return ten ? (red * 720 / 255) | ((green * 720 / 255) << 10) | ((blue * 720 / 255) << 20) | 0xC0000000u : red | (green << 8) | (blue << 16) | 0xFF000000u;
	};
	wchar_t all[160];
	const int delay = overlay_delay();
	if (g_osd_big.load(std::memory_order_relaxed) && big_ready())
	{
		BigRow rows[3];
		const int count = big_rows(rows);
		swprintf_s(all, L"B|%d|%d|%d:%d|%d:%d|%d:%d", delay, count, rows[0].name, rows[0].value, rows[1].name, rows[1].value, rows[2].name, rows[2].value);
		if (wcscmp(all, screen.label_text) == 0)
			return;
		static std::vector<uint32_t> canvas(LABEL_WIDTH * LABEL_HEIGHT);
		std::fill(canvas.begin(), canvas.end(), 0xFF000000u);
		big_compose(rows, count, delay, [](const Piece &piece, int x, int y) {
			const int wide = std::min(piece.w, static_cast<int>(LABEL_WIDTH) - x);
			for (int row = 0; row < piece.h && x >= 0 && wide > 0; row++)
				if (y + row >= 0 && y + row < static_cast<int>(LABEL_HEIGHT))
					memcpy(&canvas[(y + row) * LABEL_WIDTH + x], &g_big.pixels[(piece.y + row) * ATLAS_WIDTH + piece.x], static_cast<size_t>(wide) * 4);
		});
		for (UINT i = 0; i < LABEL_WIDTH * LABEL_HEIGHT; i++)
			screen.label_map[i] = stored(canvas[i] & 255, (canvas[i] >> 8) & 255, (canvas[i] >> 16) & 255);
		wcscpy_s(screen.label_text, all);
		screen.label_big = true;
		screen.label_size[0] = static_cast<UINT>(g_big.width);
		screen.label_size[1] = std::min<UINT>(LABEL_HEIGHT, static_cast<UINT>(big_height(count)));
		return;
	}
	const bool hidden = g_osd_hide.load(std::memory_order_relaxed);
	const auto latency = latency_now();
	swprintf_s(all, L"S|%d|%d|%d|%d|%u|%d", delay, hidden ? 1 : 0, base, shown, (latency.us + 50) / 100, latency.flip ? 1 : 0);
	if (wcscmp(all, screen.label_text) == 0)
		return;
	static HDC dc = nullptr;
	static uint32_t *bits = nullptr;
	static bool tried = false;
	if (!tried)
	{
		tried = true;
		dc = CreateCompatibleDC(nullptr);
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = LABEL_SMALL_WIDTH;
		info.bmiHeader.biHeight = -static_cast<LONG>(LABEL_SMALL_HEIGHT);
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		void *memory = nullptr;
		const HBITMAP bitmap = dc != nullptr ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0) : nullptr;
		if (bitmap != nullptr)
		{
			bits = static_cast<uint32_t *>(memory);
			SelectObject(dc, bitmap);
			if (const HFONT font = CreateFontW(-19, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
					ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas"))
				SelectObject(dc, font);
			SetBkMode(dc, TRANSPARENT);
			SetTextColor(dc, RGB(255, 255, 255));
		}
	}
	if (bits == nullptr)
		return;
	wcscpy_s(screen.label_text, all);
	screen.label_big = false;
	screen.label_size[0] = hidden ? 0 : LABEL_SMALL_WIDTH;
	screen.label_size[1] = hidden ? 0 : LABEL_SMALL_HEIGHT;
	if (hidden)
		return;
	memset(bits, 0, LABEL_SMALL_WIDTH * LABEL_SMALL_HEIGHT * 4);
	wchar_t text[48];
	int length = swprintf_s(text, L"Base fps   %4d", base);
	TextOutW(dc, 10, 3, text, length);
	length = swprintf_s(text, L"Shown fps  %4d", shown);
	TextOutW(dc, 10, 25, text, length);
	length = latency.us ? swprintf_s(text, L"%s ~%.1f ms", latency.flip ? L"Turn latency" : L"Turn to GPU", latency.us / 1000.0)
		: swprintf_s(text, L"Turn latency --");
	TextOutW(dc, 10, 47, text, length);
	length = delay < 0 ? swprintf_s(text, L"Warp OFF  Delay inactive") : swprintf_s(text, L"Warp ON   Input delay %d ms", delay);
	TextOutW(dc, 10, 69, text, length);
	GdiFlush();
	for (UINT y = 0; y < LABEL_SMALL_HEIGHT; y++)
		for (UINT x = 0; x < LABEL_SMALL_WIDTH; x++)
		{
			const uint32_t one = bits[y * LABEL_SMALL_WIDTH + x];
			screen.label_map[y * LABEL_WIDTH + x] = stored((one >> 16) & 255, (one >> 8) & 255, one & 255);
		}
}

// (True when the card has finished every picture handed over on the layer's own queue, the last present among them,
// at most `ms`. False when the wait could not be set up, timed out, or the fence does not show the work done yet:
// the layer's window, swap chain and textures must then be kept. A fresh signal is put on the queue after everything
// handed over so far: the system puts each picture's Present on the queue after the layer's own signal, so the sent
// value alone does not cover the last Present, and letting go of the swap chain or its buffers while that work is
// still in flight is a D3D12 corruption (the debug layer breaks on it). The fresh value becomes the sent one, so the
// next picture counts on from it.)
static bool over_queue_drained(HANDLE done, DWORD ms)
{
	if (g_over_queue == nullptr || g_over_fence == nullptr)
		return false;
	const uint64_t sent = g_over_sent.load() + 1;
	if (FAILED(g_over_queue->Signal(g_over_fence.Get(), sent)))
		return false;
	g_over_sent.store(sent);
	return fence_wait(g_over_fence.Get(), sent, done, ms);
}

// (Lets go of a layer's swap chain, its buffers, its output and label textures, its waitable handle and its
// window. Used when the chain is made anew and when the layer's thread leaves: the caller waits for the card to be
// done with the pictures handed over on the chain first.)
static void screen_release(Screen &screen)
{
	if (screen.latency != nullptr)
	{
		CloseHandle(screen.latency);
		screen.latency = nullptr;
	}
	screen.waitable = screen.waitable_asked = false;
	screen.remake = false;
	screen.visible = false;
	for (ComPtr<ID3D12Resource> &buffer : screen.buffers)
		buffer.Reset();
	screen.chain.Reset();
	if (screen.label_map != nullptr && screen.label != nullptr)
		screen.label->Unmap(0, nullptr);
	screen.label_map = nullptr;
	screen.output.Reset();
	screen.label.Reset();
	screen.label_text[0] = 0;
	screen.label_size[0] = screen.label_size[1] = 0;
	screen.label_big = false;
	screen.tearing = false;
	screen.width = 0;
	screen.height = 0;
	screen.format = DXGI_FORMAT_UNKNOWN;
	screen.at = RECT{};
	g_over_screen_up.store(false);
	g_over_test_chain.store(nullptr);
	if (screen.window != nullptr)
	{
		if (g_over_window.load() == screen.window)
			g_over_window.store(nullptr);
		DestroyWindow(screen.window);
		screen.window = nullptr;
		const HINSTANCE instance = GetModuleHandleW(nullptr);
		if (instance != nullptr)
			UnregisterClassW(L"FrameWarpLayer", instance);
	}
	screen.failed = false;
}

// A window over the game's and a swap chain in it, for pictures of this size. (The add-on's own thread.)
// `waitable`: the swap chain made waitable (see g_layer_waitable); a chain already made the other way is made again.
static bool screen_make(Screen &screen, const Taken &like, HANDLE done, bool waitable)
{
	if (screen.failed)
		return false;
	if (screen.chain != nullptr && screen.width == like.width && screen.height == like.height && screen.format == like.format && screen.waitable_asked == waitable &&
		!screen.remake)
		return true;
	// (The pictures come in the add-on's own format (picture_format): RGBA for a game's BGRA back buffer too.)
	if (like.format != DXGI_FORMAT_R8G8B8A8_UNORM && like.format != DXGI_FORMAT_R10G10B10A2_UNORM)
	{
		say("Frame Warp extra: pictures of format %u are not shown on a layer of the add-on's own here; none", static_cast<uint32_t>(like.format));
		screen.failed = true;
		return false;
	}
	// (Nothing of the one before still with the card. If the wait fails, the old chain, its buffers and its window
	// stay as they are: screen_make returns false and the next turn of the layer's thread waits again.)
	if (!over_queue_drained(done, 2000))
	{
		if (!g_over_drain_said.exchange(true))
			say("Frame Warp extra: the card has not finished with the layer's pictures; its window and swap chain are kept and the wait is tried again");
		return false;
	}
	screen_release(screen);
	screen.failed = true;
	{
		WNDCLASSEXW kind = {sizeof(kind)};
		kind.lpfnWndProc = over_proc;
		kind.hInstance = GetModuleHandleW(nullptr);
		kind.lpszClassName = L"FrameWarpLayer";
		RegisterClassExW(&kind);
	}
	if (screen.window == nullptr)
	{
		WNDCLASSEXW kind = {sizeof(kind)};
		kind.lpfnWndProc = over_proc;
		kind.hInstance = GetModuleHandleW(nullptr);
		kind.lpszClassName = L"FrameWarpLayer";
		screen.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
			kind.lpszClassName, L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, kind.hInstance, nullptr);
		if (screen.window == nullptr)
		{
			say("Frame Warp extra: no window for the add-on's own layer (error %lu)", GetLastError());
			return false;
		}
		SetLayeredWindowAttributes(screen.window, 0, 255, LWA_ALPHA);
		g_over_window.store(screen.window);
	}
	const ComPtr<IDXGIFactory2> factory = windows_factory();
	if (factory == nullptr)
	{
		say("Frame Warp extra: Windows' DXGI could not be reached");
		return false;
	}
	BOOL tearing = FALSE;
	ComPtr<IDXGIFactory5> newer;
	screen.tearing = SUCCEEDED(factory.As(&newer)) && SUCCEEDED(newer->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
	DXGI_SWAP_CHAIN_DESC1 desc = {};
	desc.Width = like.width;
	desc.Height = like.height;
	desc.Format = like.format;
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = 3;
	desc.Scaling = DXGI_SCALING_STRETCH;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
	desc.Flags = (screen.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0) | (waitable ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0);
	// (What was asked for, kept apart from what was got: the chain is made again only when the ask changes, not on every
	// frame, when the system refused a waitable one.)
	const bool asked = waitable;
	ComPtr<IDXGISwapChain1> chain;
	HRESULT made = factory->CreateSwapChainForHwnd(g_over_queue.Get(), screen.window, &desc, nullptr, nullptr, &chain);
	if (FAILED(made) && waitable)
	{
		// (No waitable swap chain here: made without one, and the layer keeps its own timing.)
		const HRESULT first = made;
		desc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
		made = factory->CreateSwapChainForHwnd(g_over_queue.Get(), screen.window, &desc, nullptr, nullptr, &chain);
		waitable = false;
		say("Frame Warp extra: the layer's waitable swap chain could not be made (0x%08lX); it is made without one and keeps its own timing", static_cast<unsigned long>(first));
	}
	if (FAILED(made) || FAILED(chain.As(&screen.chain)))
	{
		say("Frame Warp extra: no swap chain for the add-on's own layer (0x%08lX)", static_cast<unsigned long>(made));
		return false;
	}
	factory->MakeWindowAssociation(screen.window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
	if (waitable)
	{
		// (At most one picture ahead of the screen, and the object the layer waits on before it draws: see over_draw.)
		ComPtr<IDXGISwapChain2> latency_chain;
		if (SUCCEEDED(screen.chain.As(&latency_chain)) && SUCCEEDED(latency_chain->SetMaximumFrameLatency(1)) &&
			(screen.latency = latency_chain->GetFrameLatencyWaitableObject()) != nullptr)
			screen.waitable = true;
		else
			say("Frame Warp extra: the layer's waitable swap chain gave no frame-latency waitable object; the layer keeps its own timing");
	}
	screen.waitable_asked = asked;
	for (UINT i = 0; i < 3; i++)
		if (FAILED(screen.chain->GetBuffer(i, IID_PPV_ARGS(&screen.buffers[i]))))
			return false;
	screen.output = texture(like.format, like.width, like.height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	if (screen.output == nullptr)
		return false;
	{
		// (The two numbers: without them the layer still works.)
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = LABEL_WIDTH * LABEL_HEIGHT * 4;
		buffer.Height = 1;
		buffer.DepthOrArraySize = 1;
		buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		void *map = nullptr;
		if (SUCCEEDED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&screen.label))) &&
			SUCCEEDED(screen.label->Map(0, nullptr, &map)))
			screen.label_map = static_cast<uint32_t *>(map);
		else
			screen.label.Reset();
	}
	if (g_over_test.load(std::memory_order_relaxed))
	{
		const int gen = g_over_test_gen;
		wchar_t name[32];
		for (UINT i = 0; i < 3; i++)
		{
			swprintf_s(name, L"screen buffer %d.%u", gen, i);
			screen.buffers[i]->SetName(name);
		}
		swprintf_s(name, L"screen output %d", gen);
		screen.output->SetName(name);
		if (screen.label != nullptr)
			screen.label->SetName(L"screen label");
	}
	screen.width = like.width;
	screen.height = like.height;
	screen.format = like.format;
	screen.failed = false;
	g_over_screen_up.store(true);
	if (g_over_test.load(std::memory_order_relaxed))
		g_over_test_chain.store(screen.chain.Get());
	say("Frame Warp extra: the add-on's own layer over the game's window: %ux%u, format %u, %s%s", like.width, like.height, static_cast<uint32_t>(like.format),
		screen.tearing ? "presented without waiting for the screen" : "tearing not allowed here",
		screen.waitable ? ", its swap chain waitable at most one picture ahead" : "");
	return true;
}

// The stop log: what the layer's pictures are aimed at around the moment the mouse stops, to see where a jump at the
// stop comes from (read once after a build; the lines are the add-on's own layer's). Opened by a new game frame
// shown with no mouse report for 15 ms (the mouse stopped); the three pictures shown before it are written out
// first, then it and each picture shown after it, with how far each moved the aim from the picture before it and
// how far ahead of the game's camera it is aimed. Ends when the mouse moves again, or after ten pictures, and waits
// for the mouse to move before it opens again. (The thread that shows the layer's pictures, under g_ngx_lock.)
struct StopLog
{
	struct Line
	{
		bool fresh = false;
		double moved = 0, ahead = 0, turn[2] = {}, lead[2] = {}, counts[2] = {}, quiet = 0;
		double roll = 0, shift[3] = {};
	};
	// (The last four pictures shown, warped to the mouse: written out when the stop is found, so that the pictures
	// between the mouse's last report and the first one seen with 15 ms of quiet are in the log too.)
	Line ring[4] = {};
	int ring_at = 0;
	bool seen = false, watching = false, parked = false;
	Axes last = {};
	uint64_t last_us = 0;
	int left = 0;
};
static StopLog g_stop_log;

// One frame of the add-on's own: the frame taken, warped to where the mouse points now (or as it is), and shown.
// False if there is nothing new to show. (The add-on's own thread.)
static bool over_draw(Screen &screen, Taken &taken, bool fresh, uint64_t now, float *last, uint64_t &sent_us, int test, uint64_t slot_at, bool *capture_frame = nullptr)
{
	if (capture_frame != nullptr)
		*capture_frame = false;
	// (The test: see g_layer_test.)
	const bool work = taken.warp && (fresh || test != 2), show = fresh || test != 1;
	std::lock_guard<std::mutex> hold(g_ngx_lock);
	if (taken.epoch != g_epoch.load())
		return false;
	Own &own = *g_extra_own;
	bool reaimed = false;
	if (taken.warp)
	{
		EnterCriticalSection(&g_late_lock);
		copy_aim(own, taken.aim);
		own.extra = true;
		memcpy(own.map, taken.both, sizeof(taken.both));
		reaimed = aim_again(own, now);
		float both[32];
		memcpy(both, own.map, sizeof(both));
		LeaveCriticalSection(&g_late_lock);
		const bool same = memcmp(both, last, sizeof(both)) == 0;
		memcpy(last, both, sizeof(both));
		if (same && !fresh)
		{
			// (The picture on the screen is the one this would have been: counted as shown for the counter, as a game counts a frame that is the same as its last.)
			g_over.same++;
			g_over.presents++;
			return false;
		}
	}
	else if (!fresh)
	{
		g_over.presents++;
		return false;
	}
	// (The swap chain's frame-latency object, when the chain has one and a picture is presented: drawn only once the
	// screen has taken the picture before, so the layer's pictures do not pile up ahead of it. Not ready in time: this
	// slot is passed over. Not waited for when nothing is presented, the wait using up the object's one signal.)
	bool latency_got = false;
	if (screen.latency != nullptr && show)
	{
		const uint64_t from = now_us();
		const DWORD got = WaitForSingleObject(screen.latency, LATENCY_WAIT_MS);
		const uint64_t waited = now_us() - from;
		g_over.latency_waited++;
		g_over.latency_wait_sum_us += waited;
		if (waited > g_over.latency_wait_most_us.load())
			g_over.latency_wait_most_us = waited;
		if (got != WAIT_OBJECT_0)
		{
			g_over.latency_missed++;
			return false;
		}
		latency_got = true;
	}
	if (FAILED(g_extra_allocator->Reset()) || FAILED(g_extra_list->Reset(g_extra_allocator.Get(), nullptr)))
	{
		g_over.failed++;
		if (latency_got)
			screen.remake = true;
		return false;
	}
	g_extra_open = true;
	ID3D12GraphicsCommandList *list = g_extra_list.Get();
	// The optional motion-aware path (extra-layer pictures, software warp only): the plan from the present, the
	// alpha from this picture's time, and the add-on-owned tile buffer. Every picture with the setting on is counted
	// under one reason, so the report says why RG-MC ran or fell back.
	bool motion_in = false, capture_this = false;
	uint8_t motion_reason = MV_OFF;
	float motion_alpha = 0.0f;
	MotionWarpConstants motion_constants;
	if (g_mv_aware.load(std::memory_order_relaxed))
	{
		if (!work)
			motion_reason = MV_OFF;
		else if (g_warp.ngx_in_use())
			motion_reason = MV_NGX;
		else if (taken.motion_reason != MV_OK)
			motion_reason = taken.motion_reason;
		else if (taken.motion == nullptr)
			motion_reason = MV_NO_COPY;
		else
		{
			motion_alpha = mv_alpha(now > taken.at_us ? now - taken.at_us : 0, taken.game_us);
			if (motion_alpha <= 0.0f)
				motion_reason = MV_ALPHA;
			else
			{
				const uint32_t tw = (taken.width + 15) / 16, th = (taken.height + 15) / 16;
				const uint64_t like[3] = {tw, th, static_cast<uint64_t>(DXGI_FORMAT_R32G32B32A32_FLOAT)};
				if (g_mv_tiles == nullptr || memcmp(like, g_mv_tiles_like, sizeof(like)) != 0)
				{
					EnterCriticalSection(&g_lock);
					if (g_mv_tiles != nullptr)
						g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(g_mv_tiles));
					memcpy(g_mv_tiles_like, like, sizeof(like));
					g_mv_tiles = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, tw, th, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
					LeaveCriticalSection(&g_lock);
				}
				if (g_mv_tiles == nullptr)
					motion_reason = MV_TILE_FAIL;
				else
				{
					motion_in = true;
					motion_reason = MV_OK;
					motion_constants.decode = taken.motion_decode;
					motion_constants.flags = taken.motion_flags;
					motion_constants.width = static_cast<float>(taken.motion_size[0]);
					motion_constants.height = static_cast<float>(taken.motion_size[1]);
					motion_constants.invalid = taken.motion_invalid;
					memcpy(motion_constants.jitterDelta, taken.motion_jitter, sizeof(motion_constants.jitterDelta));
					memcpy(motion_constants.rotation, taken.motion_rotation, sizeof(motion_constants.rotation));
					memcpy(motion_constants.proj, taken.motion_proj, sizeof(motion_constants.proj));
					motion_constants.alpha = motion_alpha;
					const uint64_t seen = g_mv_cap_seen.fetch_add(1, std::memory_order_relaxed) + 1;
					if (g_mv_capture.load(std::memory_order_relaxed) && seen % 60 == 0)
						capture_this = true;
				}
			}
		}
	}
	ID3D12Resource *const back = screen.buffers[screen.chain->GetCurrentBackBufferIndex() % 3].Get();
	label_write(screen, static_cast<int>(g_fps_base.load() + 0.5f), static_cast<int>(g_fps_shown.load() + 0.5f));
	D3D12_RESOURCE_BARRIER barriers[2];
	bool warped = false;
	if (work)
	{
		WarpInputs in = taken.in;
		in.output = screen.output.Get();
		in.renderedWorldToView = taken.rendered;
		in.targetWorldToView = taken.aimed;
		in.renderedViewToClip = in.targetViewToClip = taken.view_to_clip;
		in.matrixBuffer = own.buffer.Get();
		in.motionVectors = motion_in ? taken.motion.Get() : nullptr;
		in.motionTiles = motion_in ? g_mv_tiles.Get() : nullptr;
		in.motion = motion_in ? motion_constants : MotionWarpConstants{};
		barriers[0] = transition(screen.output.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, barriers);
		warped = g_warp.evaluate(list, in);
		barriers[0] = transition(screen.output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, warped ? D3D12_RESOURCE_STATE_COPY_SOURCE : REST);
		list->ResourceBarrier(1, barriers);
		if (!warped)
			g_over.failed++;
	}
	if (g_mv_aware.load(std::memory_order_relaxed))
	{
		if (motion_in && !warped)
		{
			motion_reason = MV_FAILED;
			capture_this = false;
		}
		g_mv_reasons[motion_reason].fetch_add(1, std::memory_order_relaxed);
		static uint8_t said_reason = 255;
		if (motion_reason != said_reason)
		{
			said_reason = motion_reason;
			if (motion_reason != MV_OK)
				say("Frame Warp motion: RG-MC off for extra pictures: %s", MV_REASON_NAME[motion_reason < MV_REASON_COUNT ? motion_reason : 0]);
		}
	}
	// (A frame that is not warped, or could not be: as the game made it. In the test: the last warp once more.)
	ID3D12Resource *const from = warped || (taken.warp && !work) ? screen.output.Get() : taken.colour.Get();
	if (show)
	{
		barriers[0] = transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
		barriers[1] = transition(from, REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		list->ResourceBarrier(warped ? 1 : 2, barriers);
		list->CopyResource(back, from);
		if (screen.label_map != nullptr && screen.label_size[0] != 0 && screen.width >= LABEL_WIDTH + 64 && screen.height >= LABEL_HEIGHT + 64)
		{
			D3D12_TEXTURE_COPY_LOCATION to = {}, source = {};
			to.pResource = back;
			to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			source.pResource = screen.label.Get();
			source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			source.PlacedFootprint.Footprint.Format = screen.format;
			source.PlacedFootprint.Footprint.Width = screen.label_size[0];
			source.PlacedFootprint.Footprint.Height = screen.label_size[1];
			source.PlacedFootprint.Footprint.Depth = 1;
			source.PlacedFootprint.Footprint.RowPitch = LABEL_WIDTH * 4;
			// (The small one in the middle of the top; the big one in the top left corner, where ReShade draws it on the game's own frames.)
			list->CopyTextureRegion(&to, screen.label_big ? 24 : (screen.width - screen.label_size[0]) / 2, screen.label_big ? 24 : 8, 0, &source, nullptr);
		}
		barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
		barriers[1] = transition(from, D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		list->ResourceBarrier(2, barriers);
	}
	else if (warped)
	{
		barriers[0] = transition(screen.output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		list->ResourceBarrier(1, barriers);
	}
	if (FAILED(list->Close()))
	{
		g_over.failed++;
		if (latency_got)
			screen.remake = true;
		return false;
	}
	g_extra_open = false;
	ID3D12CommandList *lists[] = {g_extra_inside};
	sent_us = now_us();
	g_over_queue->ExecuteCommandLists(1, lists);
	const uint64_t sent = g_over_sent.load() + 1;
	g_over_queue->Signal(g_over_fence.Get(), sent);
	g_over_sent.store(sent);
	if (!show)
	{
		g_over.unseen++;
		if (capture_frame != nullptr)
			*capture_frame = capture_this;
		return true;
	}
	if (taken.warp && !work)
		g_over.again++;
	const uint64_t shown_at = now_us();
	const HRESULT presented = screen.chain->Present(0, screen.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
	const uint64_t took = now_us() - sent_us;
	if (took > g_over.present_most_us.load())
		g_over.present_most_us = took;
	if (FAILED(presented))
	{
		say("Frame Warp extra: presenting on the add-on's own layer failed (0x%08lX); no more of it", static_cast<unsigned long>(presented));
		screen.failed = true;
		return false;
	}
	g_over.shown++;
	(fresh ? g_over.fresh_shown : g_over.aim_shown)++;
	g_over.presents++;
	(warped ? g_over.warped : g_over.plain)++;
	// (The stop log: see StopLog.)
	if (work && warped && reaimed)
	{
		const uint64_t reported_at = g_last_report_us.load(std::memory_order_relaxed);
		const double deg = 57.29577951308232;
		const uint64_t newest = g_arrived_count.load(std::memory_order_acquire);
		if (g_stop_log.seen && now - g_stop_log.last_us > 1000000)
			g_stop_log.seen = false;
		StopLog::Line line;
		line.fresh = fresh;
		line.quiet = reported_at != 0 && now > reported_at ? static_cast<double>(now - reported_at) / 1000.0 : 0.0;
		line.moved = g_stop_log.seen ? between(g_stop_log.last.fwd, own.aim_target.fwd) : 0.0;
		line.ahead = own.aim_ahead;
		line.turn[0] = own.aim_turn[0];
		line.turn[1] = own.aim_turn[1];
		line.lead[0] = own.lead[0];
		line.lead[1] = own.lead[1];
		line.counts[0] = static_cast<double>(g_arrived[newest % ARRIVED].sum_x - own.base[0]);
		line.counts[1] = static_cast<double>(g_arrived[newest % ARRIVED].sum_y - own.base[1]);
		line.roll = g_stop_log.seen ? between(g_stop_log.last.right, own.aim_target.right) : 0.0;
		line.shift[0] = own.aim_shift[0];
		line.shift[1] = own.aim_shift[1];
		line.shift[2] = own.aim_shift[2];
		const auto write = [&](const char *when, const StopLog::Line &l) {
			say("Frame Warp extra: mouse stop: %s %s: moved %.3f deg from the picture before it (rolled %.3f deg; the eye walked %.4f, %.4f, %.4f); aimed %.3f deg ahead of the game's camera (turn %.3f, %.3f deg; lead %.3f, %.3f deg; counts %+.0f %+.0f since the frame's own; its last report %.1f ms ago)",
				when, l.fresh ? "a new game frame" : "the same frame aimed again", l.moved * deg, l.roll * deg, l.shift[0], l.shift[1], l.shift[2],
				l.ahead * deg, l.turn[0] * deg, l.turn[1] * deg, l.lead[0] * deg, l.lead[1] * deg, l.counts[0], l.counts[1], l.quiet);
		};
		if (g_stop_log.watching)
		{
			if (line.quiet < 15.0)
			{
				say("Frame Warp extra: mouse stop: the mouse is moving again (its last report %.1f ms ago, the picture moved %.3f deg); the log ends", line.quiet, line.moved * deg);
				g_stop_log.watching = false;
			}
			else if (g_stop_log.left > 0)
			{
				write("after the stop,", line);
				if (--g_stop_log.left == 0)
				{
					g_stop_log.watching = false;
					g_stop_log.parked = true;
				}
			}
			else
				g_stop_log.watching = false;
		}
		else if (line.quiet < 15.0)
			g_stop_log.parked = false;
		else if (fresh && !g_stop_log.parked)
		{
			// (The pictures shown since the mouse's last report or a little before, then the one that opened this.)
			for (int i = std::max(0, g_stop_log.ring_at - 3); i < g_stop_log.ring_at; i++)
				write("before the stop,", g_stop_log.ring[i % 4]);
			write("the mouse has stopped; the next 9 pictures shown are written out too;", line);
			g_stop_log.watching = true;
			g_stop_log.left = 9;
		}
		g_stop_log.ring[g_stop_log.ring_at++ % 4] = line;
		g_stop_log.last = own.aim_target;
		g_stop_log.last_us = now;
		g_stop_log.seen = true;
	}
	if (slot_at != 0)
	{
		// (How far after the refresh boundary this picture was for it was handed over; a refresh or more after it, the
		// screen had already begun its next refresh, and the picture is seen a refresh later than it was for.)
		const uint64_t delay = shown_at > slot_at ? shown_at - slot_at : 0;
		const uint64_t period = g_over.slot_period_us.load();
		g_over.slot_sum_us += delay;
		if (g_over.slot_least_us.load() == 0 || delay < g_over.slot_least_us.load())
			g_over.slot_least_us = delay;
		if (delay > g_over.slot_most_us.load())
			g_over.slot_most_us = delay;
		g_over.slot_count++;
		if (period != 0 && delay >= period)
			g_over.slot_late++;
	}
	if (capture_frame != nullptr)
		*capture_frame = capture_this;
	return true;
}

// --- Motion capture: base and RG-MC of the same Taken, read back after both are timed ------------

static float capture_half(uint16_t h)
{
	const uint32_t sign = static_cast<uint32_t>(h >> 15) & 1u, exp = (h >> 10) & 31u, frac = h & 1023u;
	uint32_t bits;
	if (exp == 0)
	{
		if (frac == 0)
			bits = sign << 31;
		else
		{
			int e = -14;
			uint32_t f = frac;
			while ((f & 1024u) == 0)
			{
				f <<= 1;
				e--;
			}
			f &= 1023u;
			bits = (sign << 31) | (static_cast<uint32_t>(e + 127) << 23) | (f << 13);
		}
	}
	else if (exp == 31)
		bits = (sign << 31) | 0x7F800000u | (frac << 13);
	else
		bits = (sign << 31) | ((exp - 15 + 127) << 23) | (frac << 13);
	float f;
	memcpy(&f, &bits, sizeof(f));
	return f;
}

static bool capture_write_raw(const std::wstring &path, const uint8_t *base, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &print, uint32_t bpp)
{
	FILE *const file = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
	if (file == nullptr)
		return false;
	const uint32_t width = print.Footprint.Width, height = print.Footprint.Height, pitch = print.Footprint.RowPitch;
	bool ok = true;
	for (uint32_t y = 0; y < height && ok; y++)
		ok = fwrite(base + static_cast<size_t>(y) * pitch, bpp, width, file) == width;
	fclose(file);
	return ok;
}

// A top-down 24-bit BMP from the captured picture: R8G8B8A8, R10G10B10A2 or RGBA16F.
static bool capture_write_bmp(const std::wstring &path, const uint8_t *base, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &print, DXGI_FORMAT format)
{
	const uint32_t width = print.Footprint.Width, height = print.Footprint.Height, pitch = print.Footprint.RowPitch;
	const bool rgba8 = format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
	const bool rgb10 = format == DXGI_FORMAT_R10G10B10A2_UNORM;
	const bool rgba16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
	if (base == nullptr || width == 0 || height == 0 || (!rgba8 && !rgb10 && !rgba16))
		return false;
	FILE *const file = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
	if (file == nullptr)
		return false;
	BITMAPFILEHEADER head = {};
	BITMAPINFOHEADER info = {};
	const uint32_t row_bytes = (width * 3 + 3) & ~3u;
	head.bfType = 0x4D42;
	head.bfOffBits = sizeof(head) + sizeof(info);
	head.bfSize = head.bfOffBits + row_bytes * height;
	info.biSize = sizeof(info);
	info.biWidth = static_cast<LONG>(width);
	info.biHeight = -static_cast<LONG>(height);
	info.biPlanes = 1;
	info.biBitCount = 24;
	fwrite(&head, sizeof(head), 1, file);
	fwrite(&info, sizeof(info), 1, file);
	std::vector<uint8_t> line(row_bytes);
	for (uint32_t y = 0; y < height; y++)
	{
		memset(line.data(), 0, line.size());
		const uint8_t *row = base + static_cast<size_t>(y) * pitch;
		for (uint32_t x = 0; x < width; x++)
		{
			uint8_t r = 0, g = 0, b = 0;
			if (rgba8)
			{
				r = row[x * 4 + 0];
				g = row[x * 4 + 1];
				b = row[x * 4 + 2];
			}
			else if (rgb10)
			{
				uint32_t v;
				memcpy(&v, row + x * 4, 4);
				r = static_cast<uint8_t>((((v >> 0) & 1023u) * 255u + 511u) / 1023u);
				g = static_cast<uint8_t>((((v >> 10) & 1023u) * 255u + 511u) / 1023u);
				b = static_cast<uint8_t>((((v >> 20) & 1023u) * 255u + 511u) / 1023u);
			}
			else
			{
				uint16_t h[4];
				memcpy(h, row + x * 8, 8);
				const auto to8 = [](float f) { return static_cast<uint8_t>(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
				r = to8(capture_half(h[0]));
				g = to8(capture_half(h[1]));
				b = to8(capture_half(h[2]));
			}
			line[x * 3 + 0] = b;
			line[x * 3 + 1] = g;
			line[x * 3 + 2] = r;
		}
		fwrite(line.data(), 1, line.size(), file);
	}
	fclose(file);
	return true;
}

// The shader's camera_q (row view ray, row-major R_prev^T * R_cur, pixel-centre coordinates), mirrored on the CPU.
static bool capture_camera_q(float px, float py, uint32_t width, uint32_t height, const float rot[16], const float proj[2], float &qx, float &qy)
{
	qx = px;
	qy = py;
	if (std::fabs(proj[0]) < 1e-9f || std::fabs(proj[1]) < 1e-9f)
		return false;
	const float ndc_x = px / width * 2.0f - 1.0f, ndc_y = 1.0f - py / height * 2.0f;
	const float rx = ndc_x / proj[0], ry = ndc_y / proj[1], rz = 1.0f;
	const float vx = rx * rot[0] + ry * rot[4] + rz * rot[8];
	const float vy = rx * rot[1] + ry * rot[5] + rz * rot[9];
	const float vz = rx * rot[2] + ry * rot[6] + rz * rot[10];
	if (vz <= 1e-6f)
		return false;
	const float nx = vx * proj[0] / vz, ny = vy * proj[1] / vz;
	qx = (nx * 0.5f + 0.5f) * width;
	qy = (0.5f - ny * 0.5f) * height;
	return std::isfinite(qx) && std::isfinite(qy);
}

// One capture pair: the main (RG-MC) pass was just submitted and shown by over_draw. Wait on its fence and time it,
// then draw the base pass (motion off) from the same Taken, wait and time that, then read both pictures, the tile
// buffer and the copied motion vectors back and write them outside the repository. Never counted in g_over.timed.
static void capture_motion_pair(Screen &screen, Taken &taken, uint64_t target_us, uint64_t sent_us, uint64_t main_sent, HANDLE done)
{
	std::lock_guard<std::mutex> hold(g_ngx_lock);
	if (taken.epoch != g_epoch.load() || g_extra_allocator == nullptr || g_extra_list == nullptr || g_extra_own == nullptr || g_over_queue == nullptr ||
		g_over_fence == nullptr || taken.motion == nullptr || g_mv_tiles == nullptr || screen.output == nullptr)
		return;
	if (!fence_wait(g_over_fence.Get(), main_sent, done, 2000))
		return;
	const uint64_t mc_us = now_us() - sent_us;
	const uint64_t like[3] = {screen.width, screen.height, static_cast<uint64_t>(screen.format)};
	if (g_cap_output == nullptr || memcmp(like, g_cap_like, sizeof(like)) != 0)
	{
		g_cap_output.Reset();
		g_cap_output = texture(screen.format, screen.width, screen.height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_cap_like, like, sizeof(like));
	}
	if (g_cap_output == nullptr)
		return;
	// Base pass: the same Taken and camera, motion inputs off, into g_cap_output.
	if (FAILED(g_extra_allocator->Reset()) || FAILED(g_extra_list->Reset(g_extra_allocator.Get(), nullptr)))
		return;
	g_extra_open = true;
	ID3D12GraphicsCommandList *list = g_extra_list.Get();
	Own &own = *g_extra_own;
	WarpInputs in = taken.in;
	in.output = g_cap_output.Get();
	in.renderedWorldToView = taken.rendered;
	in.targetWorldToView = taken.aimed;
	in.renderedViewToClip = in.targetViewToClip = taken.view_to_clip;
	in.matrixBuffer = own.buffer.Get();
	in.motionVectors = nullptr;
	in.motionTiles = nullptr;
	in.motion = MotionWarpConstants{};
	D3D12_RESOURCE_BARRIER barrier = transition(g_cap_output.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	const bool base_warped = g_warp.evaluate(list, in);
	barrier = transition(g_cap_output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
	if (!base_warped || FAILED(list->Close()))
		return;
	g_extra_open = false;
	const uint64_t base_from = now_us();
	ID3D12CommandList *lists[] = {g_extra_inside};
	g_over_queue->ExecuteCommandLists(1, lists);
	const uint64_t base_sent = g_over_sent.load() + 1;
	g_over_queue->Signal(g_over_fence.Get(), base_sent);
	g_over_sent.store(base_sent);
	if (!fence_wait(g_over_fence.Get(), base_sent, done, 2000))
		return;
	const uint64_t base_us = now_us() - base_from;

	// Readback of the four textures in one copy list.
	ID3D12Resource *const res[4] = {g_cap_output.Get(), screen.output.Get(), g_mv_tiles.Get(), taken.motion.Get()};
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT prints[4] = {};
	uint64_t total = 0;
	for (int i = 0; i < 4; i++)
	{
		if (res[i] == nullptr)
			return;
		const D3D12_RESOURCE_DESC desc = res[i]->GetDesc();
		uint64_t bytes = 0;
		uint32_t rows = 0;
		g_device->GetCopyableFootprints(&desc, 0, 1, 0, &prints[i], &rows, nullptr, &bytes);
		prints[i].Offset = total;
		total += bytes;
	}
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = total;
	buffer.Height = 1;
	buffer.DepthOrArraySize = 1;
	buffer.MipLevels = 1;
	buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> readback;
	if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
		return;
	if (FAILED(g_extra_allocator->Reset()) || FAILED(g_extra_list->Reset(g_extra_allocator.Get(), nullptr)))
		return;
	g_extra_open = true;
	list = g_extra_list.Get();
	D3D12_RESOURCE_BARRIER to[4], from[4];
	for (int i = 0; i < 4; i++)
	{
		to[i] = transition(res[i], REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
		from[i] = transition(res[i], D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
	}
	list->ResourceBarrier(4, to);
	for (int i = 0; i < 4; i++)
	{
		D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
		source.pResource = res[i];
		source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		target.pResource = readback.Get();
		target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		target.PlacedFootprint = prints[i];
		list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	}
	list->ResourceBarrier(4, from);
	if (FAILED(list->Close()))
		return;
	g_extra_open = false;
	g_over_queue->ExecuteCommandLists(1, lists);
	const uint64_t read_sent = g_over_sent.load() + 1;
	g_over_queue->Signal(g_over_fence.Get(), read_sent);
	g_over_sent.store(read_sent);
	if (!fence_wait(g_over_fence.Get(), read_sent, done, 2000))
		return;
	void *mapped = nullptr;
	if (FAILED(readback->Map(0, nullptr, &mapped)) || mapped == nullptr)
		return;
	const uint8_t *const map = static_cast<const uint8_t *>(mapped);
	const uint8_t *const base_p = map + prints[0].Offset;
	const uint8_t *const mc_p = map + prints[1].Offset;
	const uint8_t *const tiles_p = map + prints[2].Offset;
	const uint8_t *const mv_p = map + prints[3].Offset;

	// Active tiles and their fraction (diagnostic; not a gate alone).
	const uint32_t tile_w = static_cast<uint32_t>(g_mv_tiles_like[0]), tile_h = static_cast<uint32_t>(g_mv_tiles_like[1]);
	uint32_t active_tiles = 0;
	const uint32_t tiles_pitch = prints[2].Footprint.RowPitch;
	for (uint32_t y = 0; y < tile_h; y++)
		for (uint32_t x = 0; x < tile_w; x++)
		{
			float t[4];
			memcpy(t, tiles_p + static_cast<size_t>(y) * tiles_pitch + static_cast<size_t>(x) * 16, 16);
			if (t[2] > 0.5f)
				active_tiles++;
		}
	const uint32_t total_tiles = tile_w * tile_h;
	g_mv_cap_active_sum.fetch_add(active_tiles, std::memory_order_relaxed);
	g_mv_cap_tiles_total.fetch_add(total_tiles, std::memory_order_relaxed);

	// Paths and names outside the repository, under %TEMP%\FrameWarp-motion-capture.
	wchar_t temp[MAX_PATH] = L"";
	std::wstring dir = GetTempPathW(MAX_PATH, temp) == 0 ? L"." : std::wstring(temp);
	if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
		dir += L'\\';
	dir += L"FrameWarp-motion-capture";
	CreateDirectoryW(dir.c_str(), nullptr);
	if (g_cap_stamp == 0)
		g_cap_stamp = GetTickCount64();
	const uint32_t pair = ++g_cap_pair;
	char stem[64];
	snprintf(stem, sizeof(stem), "m_%llu_%04u", static_cast<unsigned long long>(g_cap_stamp), pair);
	const std::wstring stem_w(stem, stem + strlen(stem));
	char base_file[96] = "", mc_file[96] = "", mv_file[96] = "", tiles_file[96] = "";
	const auto picture = [&](const uint8_t *ptr, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &print, const char *suffix, char *name, size_t name_size) {
		const std::wstring bmp = dir + L"\\" + stem_w + std::wstring(suffix, suffix + strlen(suffix)) + L".bmp";
		const int n = snprintf(name, name_size, "%s%s.bmp", stem, suffix);
		if (capture_write_bmp(bmp, ptr, print, screen.format))
			return;
		const std::wstring raw = dir + L"\\" + stem_w + std::wstring(suffix, suffix + strlen(suffix)) + L".raw";
		const uint32_t bpp = screen.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u;
		if (capture_write_raw(raw, ptr, print, bpp))
			snprintf(name, name_size, "%s%s.raw", stem, suffix);
		else if (n < 0)
			name[0] = 0;
	};
	picture(base_p, prints[0], "_base", base_file, sizeof(base_file));
	picture(mc_p, prints[1], "_mc", mc_file, sizeof(mc_file));
	const uint32_t mv_bpp = taken.motion_size[0] != 0 && prints[3].Footprint.Format == DXGI_FORMAT_R32G32_FLOAT ? 8u : 4u;
	if (capture_write_raw(dir + L"\\" + stem_w + L"_mv.raw", mv_p, prints[3], mv_bpp))
		snprintf(mv_file, sizeof(mv_file), "%s_mv.raw", stem);
	if (capture_write_raw(dir + L"\\" + stem_w + L"_tiles.raw", tiles_p, prints[2], 16))
		snprintf(tiles_file, sizeof(tiles_file), "%s_tiles.raw", stem);

	// Sidecar: one row per pair, header when the file is new or empty.
	const uint64_t dt_us = target_us > taken.at_us ? target_us - taken.at_us : 0;
	const float alpha = mv_alpha(dt_us, taken.game_us);
	FILE *const csv = _wfsopen((dir + L"\\motion_capture.csv").c_str(), L"ab", _SH_DENYNO);
	if (csv != nullptr)
	{
		if (_ftelli64(csv) == 0)
			fprintf(csv, "pair,stamp,frame_index,present_us,target_us,dt_us,game_us,alpha,decode,flags,active_tiles,total_tiles,active_fraction,base_us,mc_us,base_file,mc_file,mv_file,tiles_file\n");
		fprintf(csv, "%u,%llu,%u,%llu,%llu,%llu,%llu,%.4f,%u,%u,%u,%u,%.5f,%llu,%llu,%s,%s,%s,%s\n", pair,
			static_cast<unsigned long long>(g_cap_stamp), taken.frame_index, static_cast<unsigned long long>(taken.at_us),
			static_cast<unsigned long long>(target_us), static_cast<unsigned long long>(dt_us), static_cast<unsigned long long>(taken.game_us),
			alpha > 0.0f ? alpha : 0.0f, taken.motion_decode, taken.motion_flags, active_tiles, total_tiles,
			total_tiles != 0 ? static_cast<double>(active_tiles) / total_tiles : 0.0, static_cast<unsigned long long>(base_us),
			static_cast<unsigned long long>(mc_us), base_file, mc_file, mv_file, tiles_file);
		fclose(csv);
	}

	// Raw-unit summary and the coarse direction grid before/after the camera subtraction (pairs 1 and every 20th).
	const bool summarise = pair == 1 || pair % 20 == 0;
	const uint32_t mv_w = static_cast<uint32_t>(std::min<uint64_t>(prints[3].Footprint.Width, 0xFFFFFFFFull));
	const uint32_t mv_h = prints[3].Footprint.Height;
	const uint32_t mv_pitch = prints[3].Footprint.RowPitch;
	const auto raw_at = [&](uint32_t x, uint32_t y, float &rx, float &ry) -> bool {
		if (x >= mv_w || y >= mv_h)
			return false;
		const uint8_t *one = mv_p + static_cast<size_t>(y) * mv_pitch + static_cast<size_t>(x) * mv_bpp;
		if (prints[3].Footprint.Format == DXGI_FORMAT_R16G16_FLOAT)
		{
			uint16_t h[2];
			memcpy(h, one, 4);
			rx = capture_half(h[0]);
			ry = capture_half(h[1]);
		}
		else
		{
			memcpy(&rx, one, 4);
			memcpy(&ry, one + 4, 4);
		}
		if (!std::isfinite(rx) || !std::isfinite(ry))
			return false;
		if (taken.motion_invalid != 0.0f && std::isfinite(taken.motion_invalid) && (rx == taken.motion_invalid || ry == taken.motion_invalid))
			return false;
		return true;
	};
	if (summarise)
	{
		std::vector<float> mags;
		uint64_t invalid = 0, samples = 0;
		for (uint32_t y = 3; y < mv_h; y += 8)
			for (uint32_t x = 3; x < mv_w; x += 8)
			{
				samples++;
				float rx, ry;
				if (!raw_at(x, y, rx, ry))
				{
					invalid++;
					continue;
				}
				mags.push_back(std::sqrt(rx * rx + ry * ry));
			}
		std::sort(mags.begin(), mags.end());
		const auto pct = [&](double q) { return mags.empty() ? 0.0f : mags[std::min(mags.size() - 1, static_cast<size_t>(q * (mags.size() - 1) + 0.5))]; };
		g_mv_cap_invalid.fetch_add(invalid, std::memory_order_relaxed);
		g_mv_cap_samples.fetch_add(samples, std::memory_order_relaxed);
		say("Frame Warp motion capture: pair %u frame %u alpha %.3f decode %u flags 0x%X: raw magnitude p50 %.4f p90 %.4f p99 %.4f (%llu samples), invalid %.2f%%; active tiles %u of %u (%.1f%%)",
			pair, taken.frame_index, alpha > 0.0f ? alpha : 0.0f, taken.motion_decode, taken.motion_flags, pct(0.50), pct(0.90), pct(0.99),
			static_cast<unsigned long long>(samples), samples != 0 ? 100.0 * invalid / samples : 0.0, active_tiles, total_tiles,
			total_tiles != 0 ? 100.0 * active_tiles / total_tiles : 0.0);
		for (int gy = 0; gy < 4; gy++)
		{
			char line[700] = "";
			size_t used = 0;
			for (int gx = 0; gx < 4; gx++)
			{
				const uint32_t x = static_cast<uint32_t>((2 * gx + 1) * static_cast<uint64_t>(mv_w) / 8);
				const uint32_t y = static_cast<uint32_t>((2 * gy + 1) * static_cast<uint64_t>(mv_h) / 8);
				float rx, ry;
				int n = 0;
				if (!raw_at(std::min(x, mv_w - 1), std::min(y, mv_h - 1), rx, ry))
					n = snprintf(line + used, sizeof(line) - used, "%s invalid", gx != 0 ? ";" : "");
				else
				{
					float dx = taken.motion_decode == 2 ? rx * mv_w * 0.5f : rx;
					float dy = taken.motion_decode == 2 ? -ry * mv_h * 0.5f : ry;
					if ((taken.motion_flags & 1u) != 0)
					{
						dx -= taken.motion_jitter[0];
						dy -= taken.motion_jitter[1];
					}
					float ax = dx, ay = dy;
					const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f, qx = 0.0f, qy = 0.0f;
					float cx, cy;
					if ((taken.motion_flags & 2u) != 0 && capture_camera_q(px, py, mv_w, mv_h, taken.motion_rotation, taken.motion_proj, cx, cy))
					{
						ax = dx - (cx - px);
						ay = dy - (cy - py);
					}
					else if ((taken.motion_flags & 2u) != 0)
						ax = ay = 0.0f;
					(void)qx;
					(void)qy;
					n = snprintf(line + used, sizeof(line) - used, "%s b(%+.1f,%+.1f) a(%+.1f,%+.1f) |a| %.1f", gx != 0 ? ";" : "", dx, dy, ax, ay,
						std::sqrt(ax * ax + ay * ay));
				}
				if (n > 0)
					used += std::min(static_cast<size_t>(n), sizeof(line) - used - 1);
			}
			say("Frame Warp motion capture: pair %u grid row %d: %s", pair, gy, line);
		}
	}
	readback->Unmap(0, nullptr);
	const uint64_t pairs = g_mv_cap_pairs.fetch_add(1, std::memory_order_relaxed) + 1;
	if (pairs == 1)
		say("Frame Warp motion capture: base and RG-MC pairs are written outside the repository under %ls (BMP or raw per picture, raw vectors and tiles, motion_capture.csv)", dir.c_str());
}

// Where the screen's refreshes are, as the desktop compositor (DWM) keeps them: the period between two refreshes and
// a refresh boundary at or before `now`, both in our microseconds. The screen's boundaries are `at_us + k * period_us`
// for whole k (k at least 1 is the first one ahead of `now`). period_us 0: the compositor does not say, and the layer
// keeps its own timer. (DWM's timing is the desktop's, the screen the composited picture is scanned out on.)
struct RefreshSlots
{
	uint64_t period_us = 0, at_us = 0;
};
static RefreshSlots refresh_slots(uint64_t now)
{
	RefreshSlots slots;
	DWM_TIMING_INFO info = {};
	info.cbSize = sizeof(info);
	if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)))
		return slots;
	const uint64_t qpc = static_cast<uint64_t>(g_frequency.QuadPart), began = static_cast<uint64_t>(g_started.QuadPart);
	const uint64_t period = info.qpcRefreshPeriod, vblank = info.qpcVBlank;
	if (qpc == 0 || period == 0 || vblank <= began)
		return slots;
	const uint64_t period_us = period * 1000000ull / qpc;
	const uint64_t vblank_us = (vblank - began) * 1000000ull / qpc;
	// (A period no screen has (under 10 Hz, over 1000 Hz) is not trusted.)
	if (period_us < 1000 || period_us > 100000)
		return slots;
	slots.period_us = period_us;
	// (The boundary at or before `now`: the compositor's last vertical blank, and the whole periods since it woke for
	// that one when it has not woken for a later one yet. A blank the compositor puts a little ahead of our clock
	// counts as the one before it.)
	slots.at_us = vblank_us <= now ? vblank_us + (now - vblank_us) / period_us * period_us : vblank_us - period_us;
	return slots;
}

// The refresh boundary the layer's next picture is for: the boundary `from` its last picture was for (0: none yet, and
// the first boundary ahead of `now` is taken), `pace` on (whole refreshes), snapped to the screen's own boundaries so
// that a period rounded to our microseconds does not gather; or the first boundary of that rhythm still ahead of
// `now` when the thread was held up past the one it was for (`skipped`: it was, so the rhythm jumped a pause).
static uint64_t next_boundary(const RefreshSlots &slots, uint64_t pace, uint64_t from, uint64_t now, bool &skipped)
{
	skipped = false;
	if (from == 0)
		return slots.at_us + slots.period_us;
	if (now <= from)
		return from + pace;
	skipped = now >= from + pace;
	uint64_t next = from + ((now - from) / pace + 1) * pace;
	next = slots.at_us + (next - slots.at_us + slots.period_us / 2) / slots.period_us * slots.period_us;
	if (next <= now)
		next += slots.period_us;
	return next;
}

// Whole refreshes between the layer's pictures for a slider interval (microseconds): the interval rounded up to whole
// refreshes, a shortfall no wider than a fraction of a refresh (and half a millisecond) taken as rounding, not as room for
// a refresh fewer. 0 when the screen's refresh period is not known.
static uint64_t pace_refreshes(uint64_t period, uint64_t refresh)
{
	if (refresh == 0)
		return 0;
	const uint64_t slack = std::min<uint64_t>(refresh / 8, 500);
	return (std::max<uint64_t>(period, slack) - slack + refresh - 1) / refresh * refresh;
}

// (Waits up to `ms` milliseconds, or until the layer's thread is asked to leave: true when it was asked.)
static bool over_wait(DWORD ms)
{
	if (g_over_stop_event != nullptr)
		return WaitForSingleObject(g_over_stop_event, ms) == WAIT_OBJECT_0;
	Sleep(ms);
	return false;
}

static void sleep_until(HANDLE timer, uint64_t due)
{
	uint64_t now = now_us();
	if (due > now + 400 && timer != nullptr)
	{
		LARGE_INTEGER wait;
		wait.QuadPart = -static_cast<LONGLONG>((due - now - 250) * 10);
		if (SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE))
		{
			if (g_over_stop_event != nullptr)
			{
				const HANDLE either[2] = {timer, g_over_stop_event};
				WaitForMultipleObjects(2, either, FALSE, 200);
			}
			else
				WaitForSingleObject(timer, 200);
		}
	}
	while (now_us() < due && !g_over_stop.load(std::memory_order_relaxed))
		YieldProcessor();
}

static DWORD WINAPI over_thread(void *)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
	const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	Screen screen;
	Taken taken;
	bool have = false, fresh = false;
	uint64_t taken_us = 0, next = 0, placed_us = 0;
	// The refresh boundary the layer is paced to (0: none yet) and the pause between pictures, whole refreshes.
	uint64_t slot_at = 0, slot_pace = 0;
	bool said_timer = false; // the desktop does not say where the screen's refreshes are (said once)
	int placed_test = 0;
	float last[32] = {};
	const auto hide = [&]() {
		g_over_showing.store(false);
		slot_at = 0;
		slot_pace = 0;
		if (screen.visible)
			ShowWindow(screen.window, SW_HIDE);
		screen.visible = false;
	};
	for (;;)
	{
		if (g_over_stop.load(std::memory_order_relaxed))
			break;
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
			DispatchMessageW(&message);
		const bool test_run = g_over_test.load(std::memory_order_relaxed);
		const char *const breaker = !test_run && g_extra_fps.load() > 0 ? layer_breaker() : nullptr;
		static const char *said_breaker = nullptr;
		if (breaker != nullptr && breaker != said_breaker)
			say("Frame Warp extra: %s is hooked into the game: no extra frames, the game would crash", breaker);
		said_breaker = breaker;
		const bool looking = g_freeze.load(std::memory_order_relaxed) || g_zoom_out.load(std::memory_order_relaxed) > 0.5f || g_black.load(std::memory_order_relaxed);
		// (Frame generation only runs in a game that asked Streamline for it; elsewhere the ini's setting for it does
		// nothing and must not keep the extra frames from showing.)
		const bool generating = g_fg_test.load(std::memory_order_relaxed) != 0 && g_dlssg_asked.load(std::memory_order_relaxed) != 0;
		const int fps = test_run ? 60 : (breaker != nullptr || looking || generating ? 0 : g_extra_fps.load());
		const HWND game = g_game_window.load();
		// Only over the game while it is played: not off, not behind another window, not with ReShade's menu open (that is drawn on the game's own frames).
		// (The test: always, with the test's own picture in place of the game's frame.)
		const bool showable = test_run || (fps > 0 && done != nullptr && g_on.load() && !g_gave_up.load() && !g_menu_open.load() && game != nullptr &&
			GetForegroundWindow() == GetAncestor(game, GA_ROOT) && !IsIconic(game) && !screen.failed &&
			!(have && taken.fallback && g_fallback_untrusted.load(std::memory_order_relaxed)));
		if (!showable)
		{
			hide();
			{
				std::lock_guard<std::mutex> hold(g_taken_lock);
				g_queue_of_taken.clear();
			}
			if (have)
				taken = Taken{};
			have = fresh = false;
			if (over_wait(20))
				break;
			continue;
		}
		uint64_t now = now_us();
		if (test_run)
		{
			// (The test's picture: the test's own texture, fresh for each picture that wants one.)
			if (!have || !fresh)
			{
				taken = Taken{};
				taken.epoch = g_epoch.load();
				taken.at_us = now;
				taken.colour = g_over_test_colour;
				taken.width = g_over_test_width;
				taken.height = g_over_test_height;
				taken.format = g_over_test_format;
				have = fresh = true;
				taken_us = now;
				g_over.taken++;
			}
		}
		else
		{
			// The game's newest frame that the card has finished.
			{
				std::lock_guard<std::mutex> hold(g_taken_lock);
				while (!g_queue_of_taken.empty() && g_queue_of_taken.front().fence->GetCompletedValue() >= g_queue_of_taken.front().ready)
				{
					if (fresh)
						g_over.dropped++;
					taken = std::move(g_queue_of_taken.front());
					g_queue_of_taken.pop_front();
					have = fresh = true;
					taken_us = now;
					g_over.taken++;
					const uint64_t age = now - std::min(now, taken.at_us);
					g_over.age_sum_us += age;
					if (age > g_over.age_most_us.load())
						g_over.age_most_us = age;
				}
				while (g_queue_of_taken.size() > 8)
				{
					g_queue_of_taken.pop_front();
					g_over.dropped++;
				}
			}
			if (have && taken.epoch != g_epoch.load())
			{
				taken = Taken{};
				have = fresh = false;
			}
			// None for a while (the game is loading, or stopped): the game's own window is seen again.
			if (!have || now - taken_us > 150000)
			{
				hide();
				sleep_until(timer, now + 1000);
				continue;
			}
		}
		if (!over_objects() || !screen_make(screen, taken, done, test_run ? false : g_layer_waitable.load()))
		{
			hide();
			if (over_wait(50))
				break;
			continue;
		}
		const int test = g_layer_test.load();
		if (test != placed_test)
		{
			placed_test = test;
			placed_us = 0;
		}
		if (!test_run && now - placed_us > 250000)
		{
			placed_us = now;
			RECT inside = {};
			POINT corner = {};
			if (GetClientRect(game, &inside) && ClientToScreen(game, &corner) && inside.right > 0 && inside.bottom > 0)
			{
				RECT at = {corner.x, corner.y, corner.x + inside.right, corner.y + inside.bottom};
				// (The test: a small square in the corner.)
				if (test == 5)
				{
					at.right = at.left + 32;
					at.bottom = at.top + 32;
				}
				// (Leaving the bottom row of the game's window uncovered was tried: measured, it changes nothing.)
				if (memcmp(&at, &screen.at, sizeof(at)) != 0)
				{
					screen.at = at;
					SetWindowPos(screen.window, HWND_TOPMOST, at.left, at.top, at.right - at.left, at.bottom - at.top, SWP_NOACTIVATE);
				}
			}
		}
		// The card first finishes the one before: the game's own work is not held up by a pile of these.
		uint64_t sent = g_over_sent.load();
		if (g_over_fence->GetCompletedValue() < sent)
		{
			const uint64_t waited_from = now_us();
			ResetEvent(done);
			if (SUCCEEDED(g_over_fence->SetEventOnCompletion(sent, done)))
				WaitForSingleObject(done, 4);
			const uint64_t waited_for = now_us() - waited_from;
			g_over.waited++;
			g_over.wait_sum_us += waited_for;
			if (waited_for > g_over.wait_most_us.load())
				g_over.wait_most_us = waited_for;
			if (g_over_fence->GetCompletedValue() < sent)
			{
				g_over.busy++;
				continue;
			}
			now = now_us();
		}
		if (next < now)
			next = now;
		uint64_t sent_us = 0;
		bool capture = false;
		const uint64_t draw_now = now;
		const bool no_limit = fps > EXTRA_MOST;
		const uint64_t period = no_limit ? 0 : 1000000ull / static_cast<uint64_t>(fps);
		bool drew = false;
		if ((fresh || test != 3) && over_draw(screen, taken, fresh, now, last, sent_us, test, slot_at, &capture))
		{
			drew = true;
			fresh = false;
			sent = g_over_sent.load();
			ResetEvent(done);
			if (capture)
			{
				// (The capture pair: the main pass just sent is waited for and timed inside, then the base pass from
				// the same Taken. Its time is not the layer's, so it is kept out of the timed and lag counts.)
				capture_motion_pair(screen, taken, draw_now, sent_us, sent, done);
				capture = false;
			}
			else
			{
				// (Seen only once its first picture is there.)
				const DWORD patience = !screen.visible ? 100 : static_cast<DWORD>(std::max<uint64_t>(period / 1000, 1));
				if (SUCCEEDED(g_over_fence->SetEventOnCompletion(sent, done)) && WaitForSingleObject(done, patience) == WAIT_OBJECT_0)
				{
					const uint64_t lag = now_us() - sent_us;
					g_over.timed++;
					g_over.lag_sum_us += lag;
					if (lag > g_over.lag_most_us.load())
						g_over.lag_most_us = lag;
				}
			}
			if (test == 6 && screen.visible)
			{
				ShowWindow(screen.window, SW_HIDE);
				screen.visible = false;
			}
			if (!test_run && test != 6 && !screen.visible)
			{
				SetWindowPos(screen.window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
				screen.visible = true;
			}
			// (The game's own window is seen in these two tests: its frames are warped as without the layer.)
			g_over_showing.store(!test_run && test != 5 && test != 6);
		}
		if (no_limit)
		{
			// (No wait between them: the wait above, for the card to have the one before done, is the only one.)
			next = 0;
			slot_at = 0;
			g_over.slot_period_us.store(0);
			g_over.slot_pace_us.store(0);
			if (!drew)
				sleep_until(timer, now_us() + 500);
			continue;
		}
		// (The screen's refreshes, as the desktop compositor keeps them: a picture is handed over just after a refresh
		// boundary and whole refreshes apart, the slider's interval rounded up to a whole number of refreshes, so that
		// each picture is shown in a slot of its own rather than two in one refresh and none in the next.)
		const RefreshSlots slots = refresh_slots(now_us());
		const uint64_t pace = pace_refreshes(period, slots.period_us);
		if (pace == 0)
		{
			// (Not known: the layer keeps its own timer, as it did before.)
			if (!said_timer)
			{
				said_timer = true;
				say("Frame Warp extra: the desktop does not say where the screen's refreshes are; the extra frames keep their own timer");
			}
			slot_at = 0;
			slot_pace = 0;
			g_over.slot_period_us.store(0);
			g_over.slot_pace_us.store(0);
			next += period;
			sleep_until(timer, next);
			continue;
		}
		const uint64_t at = now_us();
		if (pace != slot_pace)
		{
			// (The slider or the screen changed, or the compositor's reported period moved by a microsecond: the rhythm
			// starts again at the first boundary ahead. The boundary the last picture was for still says whether the
			// thread was held up past it.)
			if (slot_at != 0 && slot_pace != 0 && at >= slot_at + slot_pace)
				g_over.slot_skipped++;
			slot_pace = pace;
			slot_at = 0;
		}
		bool passed = false;
		const uint64_t slot_next = next_boundary(slots, pace, slot_at, at, passed);
		if (passed)
			g_over.slot_skipped++;
		g_over.slot_period_us.store(slots.period_us);
		g_over.slot_pace_us.store(pace);
		slot_at = slot_next;
		sleep_until(timer, slot_next);
	}
	// (Leaving: the window, the swap chain and the textures were made for the device that is going away, so they go
	// first. The card is first waited for to have done with the last picture handed over on the queue. If that
	// wait fails, nothing of the screen is let go of and the wait is tried again: the thread does not leave while
	// its swap chain may still be read, so the release that waits for it times out and lets nothing else go of.)
	hide();
	while (g_over_test_exit_hold.load(std::memory_order_relaxed) || !over_queue_drained(done, 2000))
	{
		if (g_over_test_exit_hold.load(std::memory_order_relaxed))
		{
			Sleep(10);
			continue;
		}
		if (!g_over_drain_said.exchange(true))
			say("Frame Warp extra: the card has not finished with the layer's last picture; the layer's window and swap chain are kept until it does");
		Sleep(10);
	}
	screen_release(screen);
	if (timer != nullptr)
		CloseHandle(timer);
	if (done != nullptr)
		CloseHandle(done);
	return 0;
}

// (Starts the layer's thread for the device now in use. Does nothing while it is running; its handle is kept for
// over_thread_stop. Does not start one while a stop is pending (the thread is leaving, or has left and has not been
// reaped yet) or while an old device's release is unfinished: over_thread_stop reaps the old thread first.)
static bool over_thread_start()
{
	if (g_release_pending.load(std::memory_order_acquire))
		return false;
	if (g_over_thread != nullptr)
	{
		if (g_over_stop.load(std::memory_order_relaxed) || WaitForSingleObject(g_over_thread, 0) == WAIT_OBJECT_0)
			return false;
		return true;
	}
	if (g_over_stop_event == nullptr && (g_over_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr)) == nullptr)
		return false;
	g_over_stop.store(false);
	g_over_drain_said.store(false);
	ResetEvent(g_over_stop_event);
	const HANDLE thread = CreateThread(nullptr, 0, over_thread, nullptr, 0, nullptr);
	if (thread == nullptr)
		return false;
	g_over_thread = thread;
	return true;
}

// (Asks the layer's thread to leave and waits for it to have left, at most `wait_ms`. True when it has: its handle
// is closed and cleared, and no stop is pending any more. A stop asked for before whose thread has since ended is
// reaped here (the wait returns at once). False when it has not left in time: the thread and its handle stay, the
// stop stays pending, the caller must not let go of anything the thread uses yet, and a later call waits again.)
static bool over_thread_stop(DWORD wait_ms)
{
	if (g_over_thread == nullptr)
		return true;
	g_over_stop.store(true);
	if (g_over_stop_event != nullptr)
		SetEvent(g_over_stop_event);
	if (WaitForSingleObject(g_over_thread, wait_ms) != WAIT_OBJECT_0)
		return false;
	CloseHandle(g_over_thread);
	g_over_thread = nullptr;
	g_over_stop.store(false);
	return true;
}

// (Defined with the HUD-holding pass, further down.)
static void hold_hud_forget();

// Nothing of ours names the swap chain's buffers or the picture's textures any more. True when the card had finished
// every list that may name them (the layer's own queue, the plain layer's queue and the add-on's/game's own) and
// everything was let go of. False when one of the waits failed: nothing is let go of then, and the call is tried
// again by whoever needs the picture gone (a remake, a new picture's size, a device's release).
static bool forget_picture()
{
	// (None of the add-on's own frames under way, and none more of this picture: NVIDIA's runtime is let go of below.)
	std::lock_guard<std::mutex> hold(g_ngx_lock);
	g_epoch++;
	// (The game's work waiting at the gate is let on first, so that it can finish and the waits below can pass.)
	open_gate(g_gates);
	const bool layer_done = fence_wait(g_over_fence.Get(), g_over_sent.load(), g_done, 2000);
	const bool plain_done = fence_wait(g_plain_fence.Get(), g_plain_sent, g_done, 2000);
	const bool main_done = wait_for(g_sent);
	if (!layer_done || !plain_done || !main_done)
	{
		if (!g_said_forget_wait)
		{
			g_said_forget_wait = true;
			say("Frame Warp: the card has not finished with the picture (layer %llu of %llu, plain %llu of %llu, main %llu of %llu); nothing is let go of and the wait is tried again",
				static_cast<unsigned long long>(g_over_fence != nullptr ? g_over_fence->GetCompletedValue() : 0), static_cast<unsigned long long>(g_over_sent.load()),
				static_cast<unsigned long long>(g_plain_fence != nullptr ? g_plain_fence->GetCompletedValue() : 0), static_cast<unsigned long long>(g_plain_sent),
				static_cast<unsigned long long>(g_fence != nullptr ? g_fence->GetCompletedValue() : 0), static_cast<unsigned long long>(g_sent));
		}
		return false;
	}
	g_said_forget_wait = false;
	{
		std::lock_guard<std::mutex> also(g_taken_lock);
		g_queue_of_taken.clear();
	}
	g_warp.releaseFeature();
	g_colour.Reset();
	g_output.Reset();
	g_cover.Reset();
	g_fg_apart.Reset();
	g_fg_cover.Reset();
	g_fg_layer.Reset();
	g_fg_scene.Reset();
	g_fg_like[0] = g_fg_like[1] = g_fg_like[2] = 0;
	g_fg_apart_of = 0xFFFFFFFFu;
	g_frozen = Frozen{};
	g_depth_copy.Reset();
	memset(g_depth_copy_like, 0, sizeof(g_depth_copy_like));
	g_codes.Reset();
	g_look.Reset();
	g_look_like[0] = g_look_like[1] = g_look_like[2] = 0;
	g_codes_filled = false;
	hold_hud_forget();
	for (int i = 0; i < 2; i++)
	{
		g_colour_before[i].Reset();
		g_cover_before[i].Reset();
		g_cover_gate_before[i].Reset();
		g_scene_full_before[i].Reset();
	}
	g_cover_gate.Reset();
	g_scene_full.Reset();
	memset(g_cover_gate_like, 0, sizeof(g_cover_gate_like));
	memset(g_full_like, 0, sizeof(g_full_like));
	memset(g_picture_like, 0, sizeof(g_picture_like));
	return true;
}

// ReShade tells of each list made through its device: ours is the one made
// while the flag is up.
static void on_init_command_list(reshade::api::command_list *list)
{
	if (t_making_list)
		g_list_inside = reinterpret_cast<ID3D12CommandList *>(list->get_native());
	if (t_making_extra)
		g_extra_inside = reinterpret_cast<ID3D12CommandList *>(list->get_native());
	if (t_making_plain)
		g_plain_inside = reinterpret_cast<ID3D12CommandList *>(list->get_native());
	if (t_making_bare)
		g_bare_inside = reinterpret_cast<ID3D12CommandList *>(list->get_native());
	if (t_making_mv)
		g_mv_inside = reinterpret_cast<ID3D12CommandList *>(list->get_native());
}

static bool release_device_objects(ID3D12Device *native);

// (Marks this device's release as unfinished: its objects are still held, and no new device may make any until the
// release has finished. The device is kept alive here for the next try.)
static void release_mark_pending(ID3D12Device *native)
{
	if (native == nullptr)
		return;
	if (g_release_device.Get() == nullptr)
		g_release_device = native;
	g_release_pending.store(true, std::memory_order_release);
}

// (Tries again to finish a release that did not finish. True when nothing is pending any more. A thread that has
// left since the last try is reaped here; one that is still running is not waited for, so a retry from a present
// does not hold the frame up.)
static bool finish_release_pending()
{
	if (!g_release_pending.load(std::memory_order_acquire))
		return true;
	ID3D12Device *const device = g_release_device.Get();
	if (device == nullptr)
	{
		g_release_pending.store(false, std::memory_order_release);
		return true;
	}
	return release_device_objects(device);
}

static bool own_objects()
{
	// (An unfinished release of an earlier device comes first: no object of a new device may be made while the old
	// device's objects are still held.)
	if (!finish_release_pending())
		return false;
	EnterCriticalSection(&g_lock);
	g_list_device = g_game_device;
	LeaveCriticalSection(&g_lock);
	// (Not known before the game has evaluated DLSS once.)
	ID3D12Device *device = g_list_device.Get();
	if (device == nullptr)
		return false;
	if (g_fence == nullptr && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence))))
		return false;
	if (g_gate == nullptr && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_gate))))
		return false;
	if (g_done == nullptr && (g_done = CreateEventW(nullptr, FALSE, FALSE, nullptr)) == nullptr)
		return false;
	if (g_list != nullptr)
	{
		over_thread_start();
		return true;
	}
	for (Own &own : g_own)
	{
		if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&own.allocator))))
			return false;
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = 256;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		void *map = nullptr;
		if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
				IID_PPV_ARGS(&own.buffer))) ||
			FAILED(own.buffer->Map(0, nullptr, &map)))
			return false;
		own.map = static_cast<float *>(map);
	}
	t_making_list = true;
	const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_own[0].allocator.Get(), nullptr, IID_PPV_ARGS(&g_list));
	t_making_list = false;
	if (FAILED(made))
		return false;
	if (FAILED(g_list->Close()))
	{
		g_list.Reset();
		return false;
	}
	g_list_open = false;
	// (No word from ReShade: the list is not wrapped.)
	if (g_list_inside == nullptr)
		g_list_inside = g_list.Get();
	say("Frame Warp: its command list was made through the game's device (%s the card's own device; the list %s wrapped)",
		device == g_device ? "which is" : "a wrapper of", g_list_inside == static_cast<ID3D12CommandList *>(g_list.Get()) ? "is not" : "is");
	if (g_sent_event == nullptr)
	{
		g_sent_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (g_sent_event != nullptr)
		{
			g_watch_stop.store(false);
			g_watch_thread = CreateThread(nullptr, 0, watch_the_card, nullptr, 0, nullptr);
		}
	}
	// (The layer's thread, for the device this list was made on: it leaves when the device is released and is
	// started again on the next one.)
	over_thread_start();
	return true;
}

// (The card list was refused the use of its allocator, or would not close. The card is first let finish what it was
// given; then the list, the allocators and their buffers are let go of and made again. The fences, the watching
// thread and its event stay, so that what was handed over before is still counted and timed as it was.)
static bool remake_own_objects()
{
	if (!finish_release_pending() || !forget_picture())
		return false;
	if (g_list != nullptr && g_list_open)
		g_list->Close();
	g_list_open = false;
	EnterCriticalSection(&g_late_lock);
	g_list.Reset();
	g_list_inside = nullptr;
	for (Own &own : g_own)
	{
		own.views.Reset();
		own.buffer.Reset();
		own.map = nullptr;
		own.allocator.Reset();
		own.sent = 0;
	}
	LeaveCriticalSection(&g_late_lock);
	if (!own_objects())
		return false;
	return pass_heaps();
}

static void line(uint64_t presents)
{
	const uint64_t now = now_us();
	if (now - g_last_line_us < 5000000)
		return;
	const double seconds = (now - g_last_line_us) / 1e6;
	if (const auto latency = latency_now(); latency.us)
		say("Frame Warp turn latency: %.2f ms mouse movement to %s (warp %s)", latency.us / 1000.0, latency.flip ? "DXGI refresh" : "GPU completion", g_on.load() ? "on" : "off");
	if (const int cap = g_cap.target.load())
	{
		const int measured = g_cap.measured.load();
		if (measured > 0)
		{
			const uint64_t sl_frame = g_sl_frame_us.load(std::memory_order_relaxed);
			const char *const how = g_cap.via_reflex.load() ? "Reflex sleep" :
				sl_frame != 0 && now - sl_frame <= 500000 ? "simulation start" : "the game's presents";
			say("Frame Warp base cap: %.2f FPS via %s, %.2f base FPS, %.3f ms average added wait, %u late arrivals in the last sample",
				cap / 100.0, how, measured / 100.0, g_cap.mean_wait_us.load() / 1000.0, g_cap.late.load());
		}
		else
			say("Frame Warp base cap: %.2f FPS requested, waiting for frame start samples", cap / 100.0);
	}
	Axis axis[2];
	Checks checks[2];
	EnterCriticalSection(&g_lock);
	memcpy(axis, g_axis, sizeof(axis));
	memcpy(checks, g_checks, sizeof(checks));
	g_checks[0] = g_checks[1] = Checks{};
	const Built built = g_built;
	g_built = Built{};
	const Placed placed = g_placed;
	g_placed = Placed{};
	const Ahead ahead = g_ahead;
	g_ahead = Ahead{};
	const Stood stood = g_stood;
	g_stood = Stood{};
	if (const uint64_t stick_handed = g_stick_handed.exchange(0); stick_handed != 0)
		say("Frame Warp stick: the stick turned the view at %llu hand-overs (%llu of them drawn ahead for it); %llu pictures were warped with it", stick_handed,
			g_stick_ahead.exchange(0), g_stick_warped.exchange(0));
	Looked looked;
	{
		std::lock_guard<std::mutex> hold(g_looked_lock);
		looked = g_looked;
		Looked fresh;
		fresh.calls = looked.calls;
		fresh.calls_before = looked.calls_before;
		fresh.read_known = looked.read_known;
		fresh.took = looked.took;
		fresh.turns = looked.turns;
		fresh.zoom = looked.zoom;
		for (int i = 0; i < 2; i++)
		{
			fresh.rate_known[i] = looked.rate_known[i];
			fresh.rate[i] = looked.rate[i];
			fresh.zoom_at[i] = looked.zoom_at[i];
			fresh.turn[i] = looked.turn[i];
			fresh.turn_before[i] = looked.turn_before[i];
			fresh.read[i] = looked.read[i];
		}
		g_looked = fresh;
	}
	LeaveCriticalSection(&g_lock);
	const double deg = 57.29577951308232;
	const Stats s = g_stats;
	const uint64_t lag_count = g_lag_count.exchange(0), behind = g_behind_sum.exchange(0), late_count = g_late_count.exchange(0);
	const double late_sum = static_cast<double>(g_late_sum_us.exchange(0));
	const double lag_sum = static_cast<double>(g_lag_sum_us.exchange(0)), lag_most = static_cast<double>(g_lag_most_us.exchange(0));
	if (g_cameras.exchange(0) != 0 || s.warped != 0)
		say("Frame Warp %s: %.0f frames a second; warped %llu (by %.2f degrees on average, at most %.2f, with mouse motion %.1f ms newer than the "
			"frame's own); not warped: %llu the mouse still, %llu the mouse not trusted to turn the camera, %llu no camera or frame, %llu no depth, "
			"%llu too far, %llu failed, %llu switched off; a count turns the camera %.5f degrees sideways (%s, trust %d of %d) and %.5f up and down "
			"(%s, trust %d of %d); the game's next camera was foretold %llu times sideways (%llu missed, off by %.4f degrees on average, at most "
			"%.3f) and %llu times up and down (%llu missed, off by %.4f, at most %.3f); the camera built from the measures was %.4f degrees "
			"from the game's next on average (at most %.3f, %llu frames); %llu depth copies; the card had each warp finished %.1f ms after it was "
			"aimed (at most %.1f, %llu timed), with %.2f earlier warps still unfinished when it was handed over; the mouse was the add-on's own "
			"for %llu presents (%.1f reports newer than the game had read; %llu reports passed on to the game, %llu kept back, %s); GPU completion: "
			"%.1f ms from simulation, %.1f ms from late aim; aimed again when the card got to the warp for %llu of them, %.1f ms after the "
			"hand-over (%llu gates opened late); the HUD was left out of the warp for %llu (%llu copies of the game's layers); skipped before the warp: "
			"%llu no back buffer, %llu no queue, %llu own objects not made, %llu no picture texture, %llu frozen frame not kept, %llu no colour texture, "
			"%llu list reset refused, %llu list wait failed, %llu list close refused; the add-on remade its card objects %llu times",
			g_gave_up.load() ? "gave up" : (g_on.load() ? "on" : "off"), (presents - g_last_presents) / seconds, s.warped,
			s.warped != 0 ? s.angle_sum / s.warped * deg : 0.0, s.angle_most * deg, s.warped != 0 ? s.age_sum_ms / s.warped : 0.0, s.still, s.untold,
			s.no_camera, s.no_depth, s.cut, s.failed, s.off, axis[0].per_count * deg, axis[0].known ? "measured" : "not known yet", axis[0].trust,
			TRUST_MOST, axis[1].per_count * deg, axis[1].known ? "measured" : "not known yet", axis[1].trust, TRUST_MOST, checks[0].told,
			checks[0].missed, checks[0].told != 0 ? checks[0].off_sum / checks[0].told * deg : 0.0, checks[0].off_most * deg, checks[1].told,
			checks[1].missed, checks[1].told != 0 ? checks[1].off_sum / checks[1].told * deg : 0.0, checks[1].off_most * deg,
			built.count != 0 ? built.off_sum / built.count * deg : 0.0, built.off_most * deg, built.count, g_depth_copies.exchange(0),
			lag_count != 0 ? lag_sum / 1e3 / lag_count : 0.0, lag_most / 1e3, lag_count, s.warped != 0 ? static_cast<double>(behind) / s.warped : 0.0,
			s.fresh, s.fresh != 0 ? static_cast<double>(s.fresh_reports) / s.fresh : 0.0, g_passed_on.exchange(0), g_kept_back.exchange(0),
			g_taken.load() ? "arriving at the add-on first" : "as the game reads it", g_osd_game_ms.load(), g_osd_warp_ms.load(), late_count,
			late_count != 0 ? late_sum / 1e3 / late_count : 0.0, g_gates_forced.exchange(0), s.hud, g_layer_copies.exchange(0), s.no_back, s.no_queue,
			s.no_own, s.no_output, s.no_frozen, s.no_colour, s.no_reset, s.no_wait, s.no_close, s.remakes);
	{
		DelayStat delay_now;
		NextStat next_now;
		EnterCriticalSection(&g_late_lock);
		delay_now = g_delay;
		g_delay = DelayStat{};
		next_now = g_next_stat;
		g_next_stat = NextStat{};
		LeaveCriticalSection(&g_late_lock);
		// (The game's own next camera, Streamline 1.x: the target at the present, or picked up at the gate.)
		if (next_now.wrote != 0 || next_now.none != 0 || s.nxt != 0 || s.nxt_wait != 0)
			say("Frame Warp next camera (Streamline 1.x): the game's own camera for a frame after the one presented was the target at %llu presents "
				"(by %.2f degrees on average, at most %.2f); %llu presents waited at the gate for one; the gate aimed at the next camera at %llu "
				"presents, %llu of them newer than the present's (by %.2f degrees on average, at most %.2f; %llu the same camera again, %llu too far, "
				"%llu moved the eye, not taken by a one-step warp); no next camera was handed over at %llu",
				s.nxt, s.nxt != 0 ? s.nxt_angle_sum / s.nxt * deg : 0.0, s.nxt_angle_most * deg, s.nxt_wait, next_now.wrote, next_now.newer,
				next_now.newer != 0 ? next_now.newer_sum / next_now.newer * deg : 0.0, next_now.newer_most * deg, next_now.kept, next_now.too_far,
				next_now.moved_off, next_now.none);
		if (delay_now.warps != 0 || delay_now.again != 0)
			say("Frame Warp input delay: %d ms; the game's frames: %llu warped, %.2f degrees on average with the delay (at most %.2f) against %.2f "
				"(at most %.2f) without; aimed again: %llu, %.2f against %.2f degrees",
				g_input_delay_ms.load(), delay_now.warps, delay_now.warps != 0 ? delay_now.warps_sum / delay_now.warps * deg : 0.0,
				delay_now.warps_most * deg, delay_now.warps != 0 ? delay_now.warps_soon_sum / delay_now.warps * deg : 0.0, delay_now.warps_soon_most * deg,
				delay_now.again, delay_now.again != 0 ? delay_now.again_sum / delay_now.again * deg : 0.0,
				delay_now.again != 0 ? delay_now.again_soon_sum / delay_now.again * deg : 0.0);
	}
	if (g_owned_presents != 0)
	{
		// (A batch reader whose registration the add-on holds: what the guessed camera took each frame's mouse from,
		// and how long before the present the frame's own read was handed out. See "A game that reads in batches".)
		const uint64_t n = g_owned_presents, told = g_owned_by_prev + g_owned_by_first;
		say("Frame Warp mouse reads: a batch reader whose mouse the add-on holds, for %llu presents: the frame's own read was the one handed out by the previous "
			"present %llu times, the first handed out after it %llu times, not known %llu times; %.1f reads handed out between two presents; the frame's read "
			"was handed out %.1f ms before the present",
			n, g_owned_by_prev, g_owned_by_first, g_owned_by_none, static_cast<double>(g_owned_between) / n, told != 0 ? static_cast<double>(g_owned_age_sum) / told / 1000.0 : 0.0);
		g_owned_presents = g_owned_by_prev = g_owned_by_first = g_owned_by_none = g_owned_age_sum = g_owned_between = 0;
	}
	if (checks[0].open + checks[1].open + checks[0].short_of + checks[1].short_of + checks[0].long_of + checks[1].long_of != 0)
		say("Frame Warp left open: of the frames the measure did not foretell, %llu sideways and %llu up and down were off by no more than the game's "
			"own sway (or still settling), and %llu and %llu turned the same way as the counts but short of what they foretold and %llu and %llu long "
			"(trust neither raised nor cut)", checks[0].open, checks[1].open, checks[0].short_of, checks[1].short_of, checks[0].long_of, checks[1].long_of);
	if (s.warped != 0 || placed.count != 0)
		say("Frame Warp motion: the camera's place was in the warp for %llu frames (%.1f cm on average, at most %.1f); the gun's mask was given "
			"for %llu; the game's own matrix to the frame before against the one built here: %llu frames, %.2f pixels apart on average (at most "
			"%.2f; %.2f without the camera's place; the camera went %.1f cm a frame; agreement %d of %d, in the warp from %d); each pixel's ray "
			"was mapped in one step, with no depth read, for %llu frames",
			s.walked, s.walked != 0 ? s.walk_sum / s.walked * 100 : 0.0, s.walk_most * 100, s.masked, placed.count,
			placed.count != 0 ? placed.off_sum / placed.count : 0.0, placed.off_most, placed.count != 0 ? placed.without_sum / placed.count : 0.0,
			placed.count != 0 ? placed.step_sum / placed.count * 100 : 0.0, g_place_score.load(), PLACE_MOST, PLACE_ON, s.turn_only);
	if (g_fg_test.load() != 0 && g_dlssg_asked.load() != 0)
	{
		const uint64_t first = g_fg.first.exchange(0), again = g_fg.again.exchange(0);
		const double gap_sum = static_cast<double>(g_fg.gap_sum_us.exchange(0)), gap_most = static_cast<double>(g_fg.gap_most_us.exchange(0));
		uint32_t sizes[8];
		for (int i = 0; i < 8; i++)
			sizes[i] = g_fg_sizes[i].exchange(0);
		say("Frame Warp frame generation: of the game's frames, %u were shown as 1 picture, %u as 2, %u as 3, %u as 4, %u as 5, %u as 6 and %u as more; "
			"asked for: %d pictures to a frame (0: what the game asks), at most %u; the HUD was left where it is on %llu pictures frame generation made; "
			"%llu pictures came while that number did not hold, and none of those was taken for the game's own",
			sizes[1], sizes[2], sizes[3], sizes[4], sizes[5], sizes[6], sizes[7], g_fg_mult.load(), g_fg_most.load() + 1, g_fg.unhud.exchange(0), g_fg.unsure.exchange(0));
		say("Frame Warp frame generation: experiment %d, a frame %.2f ms (the game asks for mode %u); %llu presents were the first of one of the game's frames "
			"(thread %u) and %llu were the same frame again (thread %u), %.2f ms after the first on average (at most %.2f); warped: %llu "
			"pictures that frame generation made and %llu of the game's own; timing %s",
			g_fg_test.load(), g_fg_frame_us / 1000.0, g_dlssg_asked.load(), first, g_fg.first_thread.load(), again, g_fg.again_thread.load(),
			again != 0 ? gap_sum / again / 1000.0 : 0.0, gap_most / 1000.0, g_fg.warped.exchange(0), g_fg.warped_real.exchange(0),
			g_spaced.load() ? "Spaced" : "Original");
	}
	if (stood.found + stood.lost != 0)
		say("Frame Warp place: of the cameras the game drew with, %llu were found among those handed over by where they stand (%.2f mm from "
			"where Streamline is told on average, at most %.2f) and %llu were not; movement is %s the warp",
			stood.found, stood.found != 0 ? stood.sum / stood.found * 1000 : 0.0, stood.most * 1000, stood.lost,
			g_move.load() ? "in" : "left out of");
	EnterCriticalSection(&g_late_lock);
	const Final final = g_final;
	g_final = Final{};
	LeaveCriticalSection(&g_late_lock);
	if (final.count != 0 && g_set_frame_camera != nullptr)
		say("Frame Warp strips: as the card ran them, %llu warps were by %.2f degrees on average (at most %.2f); had their frames not been drawn "
			"ahead they would have been by %.2f degrees on average (at most %.2f); input delay %d ms",
			final.count, final.sum / final.count * deg, final.most * deg, final.bare_sum / final.count * deg, final.bare_most * deg,
			g_input_delay_ms.load());
	{
		const uint64_t copied = g_ui_copied.exchange(0), none = g_ui_none.exchange(0), unsure = g_ui_unsure.exchange(0);
		if (copied != 0 || none != 0 || unsure != 0)
			say("Frame Warp HUD cover: the game's own number for how much the HUD covers each pixel was taken at %llu frames (not at %llu: the two shaders had "
				"not both run; nor at %llu: the picture they wrote was not made out); it %s used; the game made %u and %u pipelines with the two shaders; of the "
				"pictures frame generation made, %llu were given the game's cover and %llu a worked-out one",
				copied, none, unsure, g_game_cover.load() ? "is" : "is not", g_hud_swapped[0].load(), g_hud_swapped[1].load(), g_ui_made_own.exchange(0),
				g_ui_made_worked.exchange(0));
	}
	if (g_planes_hooked)
	{
		Planes planes;
		{
			std::lock_guard<std::mutex> hold(g_planes_lock);
			planes = g_planes;
			g_planes.calls = g_planes.other_thread = g_planes.found = g_planes.led = g_planes.lost = g_planes.own = 0;
			g_planes.gun = g_planes.gun_differs = g_planes.gun_within = 0;
		}
		if (planes.calls != 0)
		{
			char each[640] = "";
			for (int p = 0, length = 0; p < 4 && length < 520; p++)
				length += snprintf(each + length, sizeof(each) - length, "; plane %d: turn %.5f %.5f %.5f %.5f, field of view %.2f, width over height %.4f, zoom %.4f, flags %02X, near %.4f, far %.1f, and %.4f %.4f",
					p, planes.turn[p][0], planes.turn[p][1], planes.turn[p][2], planes.turn[p][3], planes.fov[p], planes.nearest[p], planes.farthest[p], planes.flags[p],
					planes.more[p][0], planes.more[p][1], planes.more[p][2], planes.more[p][3]);
			say("Frame Warp planes: the game made its planes' cameras %llu times (%llu not on the thread that hands the camera over); the scene's was a "
				"camera handed over, as drawn, at %llu (%llu of them drawn ahead), the game's own of one drawn ahead at %llu, and neither at %llu; the "
				"weapon plane's camera was given the game's own turn back at %llu (left at %llu: not the scene's turn; at %llu: cameras within it; the "
				"switch is %s); at the last, the frame %s a camera of its own to go by%s",
				planes.calls, planes.other_thread, planes.found, planes.led, planes.own, planes.lost, planes.gun, planes.gun_differs, planes.gun_within,
				g_gun_own.load() ? "on" : "off", planes.other ? "had" : "had not", each);
		}
	}
	if (g_look_hooked && looked.handed != 0)
	{
		char from[160] = "";
		for (int n = 0, length = 0; n < 4 && looked.from[n] != 0 && length < 120; n++)
			length += snprintf(from + length, sizeof(from) - length, "%s%llu from +0x%llX", n != 0 ? ", " : "", looked.from_runs[n],
				static_cast<unsigned long long>(looked.from[n]));
		say("Frame Warp look: the game's look code ran %llu times (%s; %llu not on the thread that hands the camera over, %llu with the stick); of %llu "
			"hand-overs of the camera, %llu had no run since the one before, %llu one and %llu more; with no run the camera still turned at %llu",
			looked.runs, from, looked.other_thread, looked.stick, looked.handed, looked.none, looked.once, looked.more, looked.turned_without);
		if (looked.runs != 0)
			say("Frame Warp look: the mouse as the look code was told it, against the counts the game had read since its run before: sideways it moved in "
				"%llu runs, the same in %llu and the other way round in %llu (%.0f told, %.0f read); up and down in %llu, %llu and %llu (%.0f, %.0f); one "
				"of it turned the view by %.5f to %.5f degrees sideways (%llu runs) and by %.5f to %.5f up and down (%llu); zoom %.3f to %.3f",
				looked.moved[0], looked.same[0], looked.flipped[0], looked.said_sum[0], looked.read_sum[0], looked.moved[1], looked.same[1],
				looked.flipped[1], looked.said_sum[1], looked.read_sum[1], looked.rate_least[0], looked.rate_most[0], looked.rated[0],
				looked.rate_least[1], looked.rate_most[1], looked.rated[1], looked.zoom_least, looked.zoom_most);
		say("Frame Warp look: the mouse turned the view at %llu of the %llu hand-overs (the look code ran before them and had been handed the counts "
			"the game read); before %llu runs the game had read counts, and at %llu of those the look code was not handed them (the mouse's actions "
			"were in its list in %llu runs, and in %llu of those); a count turns the view by %.5f degrees sideways (%s, last at zoom %.3f) and %.5f "
			"up and down (%s, zoom %.3f); zoom now %.3f; at %llu hand-overs the game had read further than at its look code's run (%.0f counts); "
			"at %llu of the hand-overs with more than one run the camera had turned, and %llu such runs were not for the same camera as the first "
			"(runs for each: %llu, %llu, %llu, %llu); its step was %.4f to %.4f s",
			looked.turning, looked.handed, looked.judged, looked.kept, looked.listed, looked.kept_listed, looked.rate[0] * deg,
			looked.rate_known[0] ? "from the look code" : "not known yet", looked.zoom_at[0], looked.rate[1] * deg,
			looked.rate_known[1] ? "from the look code" : "not known yet", looked.zoom_at[1], looked.zoom, looked.read_on, looked.read_on_counts,
			looked.more_turned, looked.self_differed, looked.self_runs[0], looked.self_runs[1], looked.self_runs[2], looked.self_runs[3],
			looked.step_least, looked.step_most);
		if (looked.fits != 0)
			say("Frame Warp look: over %llu hand-overs the mouse moved before, the camera's own turn was %.4f degrees sideways on average and off from "
				"the look code's by %.4f (%.4f with the other sign; %.4f and %.4f against the look code's turn of the hand-over before); up and down "
				"%.4f, off by %.4f (%.4f; %.4f and %.4f)",
				looked.fits, looked.camera_sum[0] / looked.fits * deg, looked.off[0][0] / looked.fits * deg, looked.off[0][1] / looked.fits * deg,
				looked.off[0][2] / looked.fits * deg, looked.off[0][3] / looked.fits * deg, looked.camera_sum[1] / looked.fits * deg,
				looked.off[1][0] / looked.fits * deg, looked.off[1][1] / looked.fits * deg, looked.off[1][2] / looked.fits * deg,
				looked.off[1][3] / looked.fits * deg);
	}
	views::report();
	if (ahead.handed != 0 && (ahead.turned != 0 || g_ahead_share.load() > 0))
		say("Frame Warp ahead: the game handed %llu cameras to its frames; %llu were turned ahead (by %.2f degrees on average, at most %.2f; "
			"%.2f of the %.1f ms from a camera to its warp), %llu of them on one axis alone, the other not being trusted; of the cameras the game then drew with, %llu were known as handed over and %llu "
			"were not; %llu warps were of frames drawn ahead (by %.2f degrees on average), and the warps themselves were by %.2f degrees on average",
			ahead.handed, ahead.turned, ahead.turned != 0 ? ahead.sum / ahead.turned * deg : 0.0, ahead.most * deg, g_ahead_share.load(),
			g_reach_us.load() / 1e3, ahead.alone, ahead.found, ahead.lost, s.led, s.led != 0 ? s.lead_sum / s.led * deg : 0.0,
			s.warped != 0 ? s.angle_sum / s.warped * deg : 0.0);
	{
		const uint64_t shown = g_over.shown.exchange(0), warped = g_over.warped.exchange(0), plain = g_over.plain.exchange(0), same = g_over.same.exchange(0),
			busy = g_over.busy.exchange(0), failed = g_over.failed.exchange(0), taken = g_over.taken.exchange(0), dropped = g_over.dropped.exchange(0),
			timed = g_over.timed.exchange(0), sum = g_over.lag_sum_us.exchange(0), most = g_over.lag_most_us.exchange(0), present = g_over.present_most_us.exchange(0),
			unseen = g_over.unseen.exchange(0), again = g_over.again.exchange(0), age = g_over.age_sum_us.exchange(0), oldest = g_over.age_most_us.exchange(0),
			held = g_over.held.exchange(0), held_sum = g_over.held_sum_us.exchange(0),
			fresh_shown = g_over.fresh_shown.exchange(0), aim_shown = g_over.aim_shown.exchange(0), waited = g_over.waited.exchange(0),
			wait_sum = g_over.wait_sum_us.exchange(0), wait_most = g_over.wait_most_us.exchange(0),
			latency_waited = g_over.latency_waited.exchange(0), latency_sum = g_over.latency_wait_sum_us.exchange(0),
			latency_most = g_over.latency_wait_most_us.exchange(0), latency_missed = g_over.latency_missed.exchange(0);
		if (g_extra_fps.load() > 0 || shown != 0)
			say("Frame Warp extra: %.0f frames a second shown on the add-on's own layer (asked for %d; the layer is %s now) from %.0f of the game's a second "
				"(%.0f presented): %.0f warped to the mouse and %.0f as the game made them; the card had each done %.2f ms after it was handed over (at "
				"most %.2f, %llu timed); handing one over and presenting it took at most %.2f ms; not shown: %llu the aim as it was, %llu the card busy "
				"with the one before, %llu failed, %llu of the game's frames passed over; drawn: %llu on a new game frame and %llu for a newer aim "
				"between them; the card was still on the one before %llu times (%.2f ms waited on average, at most %.2f)",
				shown / seconds, g_extra_fps.load(), g_over_showing.load() ? "over the game" : "hidden", taken / seconds, (presents - g_last_presents) / seconds,
				warped / seconds, plain / seconds, timed != 0 ? sum / 1e3 / timed : 0.0, most / 1e3, timed, present / 1e3, same, busy, failed, dropped,
				fresh_shown, aim_shown, waited, waited != 0 ? wait_sum / 1e3 / waited : 0.0, wait_most / 1e3);
		if (latency_waited != 0 || (g_layer_waitable.load() && shown != 0))
			say("Frame Warp extra: the layer's waitable swap chain (framewarp-layer-waitable.on): %llu pictures waited for the screen to take the one before "
				"(%.3f ms on average, at most %.3f ms); %llu slots were passed over because it had not",
				latency_waited, latency_waited != 0 ? latency_sum / 1e3 / latency_waited : 0.0, latency_most / 1e3, latency_missed);
		if (taken != 0)
			say("Frame Warp layer: test %d; the card had each of the game's frames whole %.1f ms after its present on average (at most %.1f, %llu frames); "
				"%.0f frames a second shown, %.0f a second warped and not shown, %.0f a second shown again and not warped; "
				"%llu of the game's frames held back, %.1f ms each on average",
				g_layer_test.load(), age / 1e3 / taken, oldest / 1e3, taken, shown / seconds, unseen / seconds, again / seconds,
				held, held != 0 ? held_sum / 1e3 / held : 0.0);
		const uint64_t slot_least = g_over.slot_least_us.exchange(0), slot_sum = g_over.slot_sum_us.exchange(0), slot_most = g_over.slot_most_us.exchange(0),
			slot_count = g_over.slot_count.exchange(0), slot_late = g_over.slot_late.exchange(0), slot_skipped = g_over.slot_skipped.exchange(0);
		const uint64_t slot_period = g_over.slot_period_us.load(), slot_pace = g_over.slot_pace_us.load();
		const uint64_t game_sum = g_over.game_slot_sum_us.exchange(0), game_most = g_over.game_slot_most_us.exchange(0), game_count = g_over.game_slot_count.exchange(0);
		if (slot_period != 0 && slot_pace != 0 && (slot_count != 0 || slot_late != 0 || slot_skipped != 0 || game_count != 0 || g_over_showing.load()))
			say("Frame Warp slots: the screen refreshes every %.3f ms; the extra frames are paced %llu refreshes to a picture (%.3f ms) and handed over %llu "
				"pictures %.3f ms after their refresh boundary on average (least %.3f, most %.3f; %llu a refresh or more late); the layer's thread was held up "
				"past its boundary %llu times; the game's own presents came %.3f ms after a refresh boundary on average (most %.3f, of %llu presents)",
				slot_period / 1e3, slot_pace / slot_period, slot_pace / 1e3, slot_count,
				slot_count != 0 ? slot_sum / 1e3 / slot_count : 0.0, slot_least / 1e3, slot_most / 1e3, slot_late, slot_skipped,
				game_count != 0 ? game_sum / 1e3 / game_count : 0.0, game_most / 1e3, game_count);
		if (g_mv_aware.load(std::memory_order_relaxed))
		{
			// (The motion-aware experiment's own line: always there while the setting is on, so a run with no
			// motion-vector tag says so.)
			uint64_t reasons[MV_REASON_COUNT], any = 0;
			for (int i = 0; i < MV_REASON_COUNT; i++)
				any += reasons[i] = g_mv_reasons[i].exchange(0);
			const uint64_t copies = g_mv_copies.exchange(0), copies_eval = g_mv_copies_eval.exchange(0), copies_present = g_mv_copies_present.exchange(0);
			const uint64_t tagged = g_mv_tagged.exchange(0), stale = g_mv_stale.exchange(0);
			const uint64_t missing = g_mv_missing.exchange(0), old = g_mv_old.exchange(0), ahead = g_mv_ahead.exchange(0), wait_failed = g_mv_wait_failed.exchange(0);
			const uint64_t pairs = g_mv_cap_pairs.exchange(0), active = g_mv_cap_active_sum.exchange(0), tiles = g_mv_cap_tiles_total.exchange(0);
			const uint64_t invalid = g_mv_cap_invalid.exchange(0), samples = g_mv_cap_samples.exchange(0);
			char each[900] = "";
			for (int i = 0, length = 0; i < MV_REASON_COUNT && length < 760; i++)
				if (reasons[i] != 0)
					length += snprintf(each + length, sizeof(each) - length, "%s%s %llu", length != 0 ? ", " : "", MV_REASON_NAME[i], static_cast<unsigned long long>(reasons[i]));
			say("Frame Warp motion vectors (extra-layer pictures, software warp only): the game tagged MVec %llu times (replaced before a copy %llu), copied "
				"on DLSS evaluation %llu times and at the present %llu times; at the present: no tag %llu, tag of an earlier frame %llu, tag of a later frame %llu, slot busy %llu; "
				"extra pictures: %s; capture pairs %llu",
				tagged, stale, copies_eval, copies_present, missing, old, ahead, wait_failed, any != 0 ? each : "none counted", pairs);
			const uint64_t present_calls = g_mv_present_calls.exchange(0), present_sum = g_mv_present_us_sum.exchange(0), present_most = g_mv_present_us_most.exchange(0);
			if (present_calls != 0)
				say("Frame Warp motion present copy: %llu presents took %.3f ms on average and %.3f ms at most for the add-on to build and queue the list (the card's work is not waited for)",
					present_calls, present_sum / 1e3 / present_calls, present_most / 1e3);
			if (pairs != 0)
				say("Frame Warp motion capture: %llu pairs; active tiles %.1f%% on average (%llu of %llu); of the raw vector samples, %.2f%% were invalid or not finite",
					pairs, tiles != 0 ? 100.0 * active / tiles : 0.0, active, tiles, samples != 0 ? 100.0 * invalid / samples : 0.0);
			if (g_mv_capture.load(std::memory_order_relaxed) && (g_mv_proof_total.load(std::memory_order_relaxed) != 0 || g_mv_proof_skipped.load(std::memory_order_relaxed) != 0))
				mv_proof_summary("running totals");
			(void)copies;
		}
	}
	g_stats = Stats{};
	g_last_line_us = now;
	g_last_presents = presents;
	if (g_trace != nullptr)
	{
		EnterCriticalSection(&g_trace_lock);
		fflush(g_trace);
		LeaveCriticalSection(&g_trace_lock);
	}
}

static void beep(DWORD pitch)
{
	CloseHandle(CreateThread(
		nullptr, 0, [](LPVOID pitch) -> DWORD { Beep(static_cast<DWORD>(reinterpret_cast<uintptr_t>(pitch)), 90); return 0; },
		reinterpret_cast<LPVOID>(static_cast<uintptr_t>(pitch)), 0, nullptr));
}

// A marker can change one present early or late. Use a neighbouring camera only
// when it was actually recorded, belongs to this view and is not across a cut.
static int spaced_camera(const spaced_2x::Picture &picture, const Frame &before, const Frame &frame,
	const Frame &after, double original_part, Axes &drawn, views::Pose &orbit)
{
	const auto available = [&](int step) {
		if (step == spaced_2x::unknown || step == 1 || (step + 1) * 0.5 == original_part) return true;
		const Frame &other = step == 2 ? after : before;
		return other.has_camera && other.index == (step == 2 ? frame.index + 1 : frame.index - 1) &&
			other.profile.mode == frame.profile.mode && (!frame.profile.orbit() || views::compatible(frame.profile, other.profile)) &&
			between(other.axes.fwd, frame.axes.fwd) < 0.6;
	};
	const int step = available(picture.step) ? picture.step : picture.fallback;
	if (!available(step) || step == spaced_2x::unknown || (step + 1) * 0.5 == original_part)
		return spaced_2x::unknown;
	if (step == -1 || step == 1)
	{
		const Frame &source = step == -1 ? before : frame;
		drawn = source.axes;
		orbit = source.profile;
	}
	else
	{
		const Frame &a = step == 2 ? frame : before;
		const Frame &b = step == 2 ? after : frame;
		drawn = partway(a.axes, b.axes, 0.5);
		orbit = frame.profile.mode == views::First ? frame.profile : views::interpolate(a.profile, b.profile, 0.5);
	}
	return step;
}

// --- Holding the HUD still without the game's help (Games without Streamline) ----------------------
// No picture without the HUD is handed over in this path (and ULTRAKILL's own full-screen targets are a
// complete frame stored upside down and a blank one), so the HUD is found by what it does, not by what it
// is: while the view turns, scene pixels change (they are where the world moved to) and HUD pixels stay
// exactly the same on screen. Comparing the newest frame with the one before it at the same pixel marks
// what stayed: the whole body of the HUD (not only its leading edge), plus - harmlessly, as they are the
// places a turn does not visibly change - scene pixels that look the same in both frames (flat sky, an
// edge that runs along the motion, anything too smooth to move by a visible amount). Scene pixels with
// detail change at once, so they are not marked. The comparison is only made when the view has turned
// enough (HOLD_TURN_DEG) for the scene to have moved: a near-still frame would mark everything.
//
// The game's own frame is passed to the shader warp as both the picture to warp and the picture with the
// HUD, and the mark as the HUD's alpha (uiColorAlpha; alpha 1: this pixel is HUD, leave it as the game made
// it; alpha 0: background). WarpInputs::hudInColour tells the shader warp that the picture still holds the
// HUD's own pixels where the mark is set, so it never warps from them: output where the mark is set is the
// game's frame untouched, the bicubic resample leaves marked texels out and scales the rest to sum to one,
// and a background pixel whose source is marked keeps the game's own pixel at its own place (one frame old:
// the hole NVIDIA's runtime leaves). So no HUD colour is dragged out over the scene, and nothing behind the
// HUD is invented:
//   out = with_hud + (warped - with_hud) * (1 - alpha)
// where `warped` is the bicubic over unmarked texels only. This file's side is only the mark (the pass
// below); see WarpInputs::backbuffer / uiColorAlpha / hudInColour and the shader warp's bicubic_unmarked.
//
// Limits, on purpose stated: HUD parts that are see-through or anti-aliased over moving scene do not
// "stay", so they are not marked (one pixel around what stayed is added, which takes in the anti-aliased
// rim next to an opaque part); the mask is learned while turning (it starts after the first frame of a
// turn, is kept for a second at most while the view barely turns), and only the add-on's shader warp is
// given it (NVIDIA's own feature expects a HUD-free picture, which this path does not have). On by default
// (HoldHudAuto), but only after auto-calibration has settled: before that a wrong camera step could
// make the turn check pass when it should not.
static constexpr bool HOLD_HUD_TEST_PARKED = false;
static constexpr uint64_t HOLD_GAP_US = 150000;        // frames further apart than this are not compared
static constexpr uint64_t HOLD_KEEP_US = 1000000;      // a mark is reused this long while the view barely turns
static constexpr double HOLD_TURN_DEG = 0.20;          // below this the world has not moved enough to tell
static constexpr float HOLD_STILL = 0.01f;             // a pixel counts as stayed if no channel moved more than this (2 levels of 8 bits)
static const char HOLD_SOURCE[] = R"HLSL(
Texture2D<float4> current : register(t0);
Texture2D<float4> previous : register(t1);
RWTexture2D<float4> maskout : register(u0);
cbuffer how : register(b0) { float4 size_thresholds; float4 unused; }; // xy size, z stayed

float biggest(float3 d) { return max(d.r, max(d.g, d.b)); }
// The pixel at p is where it was in the frame before: nothing moved there on screen.
bool stayed(int2 p)
{
	p = clamp(p, int2(0, 0), int2(size_thresholds.xy) - 1);
	float4 c = current.Load(int3(p, 0));
	float4 s = previous.Load(int3(p, 0));
	return biggest(abs(c.rgb - s.rgb)) < size_thresholds.z;
}
[numthreads(8, 8, 1)]
void main(uint3 at : SV_DispatchThreadID)
{
	int2 p = int2(at.xy);
	if (p.x >= int(size_thresholds.x) || p.y >= int(size_thresholds.y))
		return;
	// One pixel of margin: the anti-aliased HUD edge next to an opaque HUD part then stays with the HUD.
	bool fixed = stayed(p) || stayed(p + int2(1, 0)) || stayed(p - int2(1, 0)) || stayed(p + int2(0, 1)) || stayed(p - int2(0, 1));
	maskout[p] = float4(0.0, 0.0, 0.0, fixed ? 1.0 : 0.0);
}
)HLSL";
static bool g_hold_tried = false, g_hold_ok = false;
static ComPtr<ID3D12RootSignature> g_hold_signature;
static ComPtr<ID3D12PipelineState> g_hold_pipeline;
// (The mask is in three textures in turn, like the frame's own: the add-on's layer can be reading the one from
// the last present while this present writes the next. g_hold_prev is the frame before, to compare with.)
static ComPtr<ID3D12Resource> g_hold_prev, g_hold_mask[3];
static int g_hold_slot = 2;
static uint64_t g_hold_like[3] = {};
static uint64_t g_hold_prev_us = 0, g_hold_mask_us = 0;
static double g_hold_step[2] = {};
static bool g_hold_prev_valid = false, g_hold_mask_valid = false, g_hold_said_used = false;

static void hold_hud_reset()
{
	g_hold_prev_valid = g_hold_mask_valid = false;
	g_hold_prev_us = g_hold_mask_us = 0;
	g_hold_step[0] = g_hold_step[1] = 0;
	g_hold_slot = 2;
	g_hold_said_used = false;
}

// (Let go of the pass's pictures: only when none of the add-on's lists is under way.)
static void hold_hud_forget()
{
	g_hold_prev.Reset();
	for (int i = 0; i < 3; i++)
		g_hold_mask[i].Reset();
	memset(g_hold_like, 0, sizeof(g_hold_like));
	hold_hud_reset();
}

static bool hold_objects(uint32_t width, uint32_t height, DXGI_FORMAT written)
{
	if (!g_hold_tried)
	{
		g_hold_tried = true;
		ID3D12Device *device = g_list_device.Get();
		ComPtr<ID3DBlob> code, errors, blob;
		if (device != nullptr && SUCCEEDED(D3DCompile(HOLD_SOURCE, sizeof(HOLD_SOURCE) - 1, "hold", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
		{
			D3D12_DESCRIPTOR_RANGE ranges[2] = {};
			ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			ranges[0].NumDescriptors = 2;
			ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
			ranges[1].NumDescriptors = 1;
			ranges[1].OffsetInDescriptorsFromTableStart = 2;
			D3D12_ROOT_PARAMETER parameters[2] = {};
			parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			parameters[0].DescriptorTable.NumDescriptorRanges = 2;
			parameters[0].DescriptorTable.pDescriptorRanges = ranges;
			parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			parameters[1].Constants.ShaderRegister = 0;
			parameters[1].Constants.Num32BitValues = 4;
			D3D12_ROOT_SIGNATURE_DESC desc = {};
			desc.NumParameters = 2;
			desc.pParameters = parameters;
			D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
			if (SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
				SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_hold_signature))))
			{
				state.pRootSignature = g_hold_signature.Get();
				state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
				g_hold_ok = SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_hold_pipeline))) && pass_objects();
			}
		}
		if (!g_hold_ok)
			say("Frame Warp: the HUD-holding pass could not be made%s%s", errors != nullptr ? ": " : "",
				errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "");
	}
	if (!g_hold_ok)
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(written)};
	if (memcmp(like, g_hold_like, sizeof(like)) != 0 || g_hold_prev == nullptr)
	{
		EnterCriticalSection(&g_lock);
		const auto retire = [&](ComPtr<ID3D12Resource> &old) {
			if (old != nullptr)
				g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(old));
		};
		retire(g_hold_prev);
		for (int i = 0; i < 3; i++)
			retire(g_hold_mask[i]);
		LeaveCriticalSection(&g_lock);
		memset(g_hold_like, 0, sizeof(g_hold_like));
		hold_hud_reset();
		g_hold_prev = texture(written, width, height, D3D12_RESOURCE_FLAG_NONE);
		bool made = g_hold_prev != nullptr;
		for (int i = 0; i < 3; i++)
		{
			g_hold_mask[i] = texture(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
			made = made && g_hold_mask[i] != nullptr;
		}
		if (!made)
			return false;
		memcpy(g_hold_like, like, sizeof(like));
	}
	return true;
}

// On `list` (the warp's own), with the frame just copied into g_colour: mark the pixels that stayed since the
// frame before (see above) and return the mask for the shader warp, or false if there is none yet. `raw_turn`
// is how far the mouse turned the view since this frame's own camera (not the input delay's): it was the turn
// from the frame before to this one when the last present saved it, and decides whether the scene moved enough
// to tell HUD from background. The picture handed to the warp is always this frame itself (g_colour).
static bool hold_hud_frame(ID3D12GraphicsCommandList *list, Own &own, const double raw_turn[2], uint32_t width, uint32_t height,
	DXGI_FORMAT written, uint64_t now, ID3D12Resource **mask)
{
	*mask = nullptr;
	if (!hold_objects(width, height, written))
		return false;
	const double turned_deg = std::sqrt(g_hold_step[0] * g_hold_step[0] + g_hold_step[1] * g_hold_step[1]) * 57.29577951308232;
	if (g_hold_prev_valid && now >= g_hold_prev_us && now - g_hold_prev_us <= HOLD_GAP_US && turned_deg >= HOLD_TURN_DEG)
	{
		const int slot = (g_hold_slot + 1) % 3;
		ID3D12Device *device = g_list_device.Get();
		const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		D3D12_CPU_DESCRIPTOR_HANDLE at = own.views->GetCPUDescriptorHandleForHeapStart();
		at.ptr += 26ull * step;
		for (ID3D12Resource *read : {g_colour.Get(), g_hold_prev.Get()})
		{
			device->CreateShaderResourceView(read, nullptr, at);
			at.ptr += step;
		}
		device->CreateUnorderedAccessView(g_hold_mask[slot].Get(), nullptr, nullptr, at);
		D3D12_GPU_DESCRIPTOR_HANDLE table = own.views->GetGPUDescriptorHandleForHeapStart();
		table.ptr += 26ull * step;
		ID3D12DescriptorHeap *heaps[] = {own.views.Get()};
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(g_hold_signature.Get());
		list->SetPipelineState(g_hold_pipeline.Get());
		list->SetComputeRootDescriptorTable(0, table);
		const float how[4] = {static_cast<float>(width), static_cast<float>(height), HOLD_STILL, 0};
		list->SetComputeRoot32BitConstants(1, 4, how, 0);
		D3D12_RESOURCE_BARRIER to = transition(g_hold_mask[slot].Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, &to);
		list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		D3D12_RESOURCE_BARRIER from = transition(g_hold_mask[slot].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		list->ResourceBarrier(1, &from);
		g_hold_slot = slot;
		g_hold_mask_valid = true;
		g_hold_mask_us = now;
	}
	// This frame becomes the one the next is compared with.
	D3D12_RESOURCE_BARRIER to[2] = {transition(g_colour.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_hold_prev.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, to);
	list->CopyResource(g_hold_prev.Get(), g_colour.Get());
	D3D12_RESOURCE_BARRIER from[2] = {transition(g_colour.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST),
		transition(g_hold_prev.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST)};
	list->ResourceBarrier(2, from);
	g_hold_prev_valid = true;
	g_hold_prev_us = now;
	g_hold_step[0] = raw_turn[0];
	g_hold_step[1] = raw_turn[1];
	if (!g_hold_mask_valid || g_hold_slot < 0 || g_hold_slot >= 3 || g_hold_mask[g_hold_slot] == nullptr ||
		now < g_hold_mask_us || now - g_hold_mask_us > HOLD_KEEP_US)
		return false;
	*mask = g_hold_mask[g_hold_slot].Get();
	if (!g_hold_said_used)
	{
		g_hold_said_used = true;
		say("Frame Warp: holding the HUD still (%s): marked by what stayed while the world moved; the game's own pixels are laid back where the mark is and the warp never samples them",
			turned_deg >= HOLD_TURN_DEG ? "fresh mark" : "mark kept, the view barely turns");
	}
	return true;
}

static void warp_at_present(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain, const spaced_2x::Picture &timing)
{
	const uint64_t presents = g_presents.fetch_add(1, std::memory_order_relaxed) + 1;
	g_present_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
	line(presents);
	// (While the layer is shown: where the game's own presents fall in the screen's refresh, for the extra frames' log.)
	if (g_over_showing.load(std::memory_order_relaxed))
	{
		const uint64_t at = now_us();
		const RefreshSlots slots = refresh_slots(at);
		if (slots.period_us != 0)
		{
			const uint64_t off = at - slots.at_us;
			g_over.game_slot_sum_us += off;
			if (off > g_over.game_slot_most_us.load())
				g_over.game_slot_most_us = off;
			g_over.game_slot_count++;
		}
	}
	// (DLLs loaded after the add-on: their mouse's raw input is pointed at the add-on too, once a second or so.)
	if ((presents & 63) == 1)
		redirect_input_of_helpers();

	// F10: on and off.
	static bool held = false;
	const bool down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
	if (down && !held)
	{
		DWORD process = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &process);
		if (process == GetCurrentProcessId())
		{
			const bool on = !g_on.load();
			g_on.store(on);
			g_latency_reset.store(true);
			g_latency_at.store(0);
			beep(on ? 1200 : 500);
			say("Frame Warp switched %s (F10)", on ? "on" : "off");
		}
	}
	held = down;
	// Page Up and Page Down: frames drawn further ahead and less far, a tenth at a time (a higher beep: further).
	static bool held_more = false, held_less = false;
	const bool more = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0, less = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
	if (((more && !held_more) || (less && !held_less)) && g_set_frame_camera != nullptr)
	{
		DWORD process = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &process);
		if (process == GetCurrentProcessId())
		{
			const float step = more && !held_more ? 0.1f : -0.1f;
			step_ahead(step);
			beep(static_cast<DWORD>(600 + 400 * g_ahead_share.load()));
		}
	}
	held_more = more;
	held_less = less;

	if (!g_on.load() || g_gave_up.load())
	{
		g_stats.off++;
		return;
	}
	// (An old device's release did not finish: try again to let it go of. Until it has, no object of this device is
	// made or used, so nothing of the old device is handed on to the new one.)
	if (g_release_pending.load(std::memory_order_acquire) && !finish_release_pending())
	{
		g_stats.no_own++;
		return;
	}
	// (The experiment with frame generation: 1, nothing is warped.)
	const int fg = g_dlssg_asked.load() != 0 ? g_fg_test.load(std::memory_order_relaxed) : 0;
	if (fg == 1)
		return;
	reshade::api::device *device = swapchain->get_device();
	if (device->get_api() != reshade::api::device_api::d3d12 || queue == nullptr)
		return;
	g_device = reinterpret_cast<ID3D12Device *>(device->get_native());
	ID3D12CommandQueue *native_queue = reinterpret_cast<ID3D12CommandQueue *>(queue->get_native());
	// (A game that never evaluates DLSS does not tell the add-on its device: the present's queue does.)
	if (native_queue != nullptr && g_game_device == nullptr)
	{
		ComPtr<ID3D12Device> from_queue;
		if (SUCCEEDED(native_queue->GetDevice(IID_PPV_ARGS(&from_queue))))
		{
			EnterCriticalSection(&g_lock);
			if (g_game_device == nullptr)
				g_game_device = from_queue;
			LeaveCriticalSection(&g_lock);
		}
	}

	// The frame being presented: its camera, its depth, and how far the mouse has gone since it was simulated.
	const bool spaced = timing.active && fg == 3 && g_spaced.load() && !g_freeze.load();
	const uint32_t index = spaced ? timing.marker : g_presenting.load(std::memory_order_relaxed);
	// (The motion-aware experiment's copy does not wait for a DLSS evaluation: with the setting on, the MVec tag
	// for the frame being presented is copied on the add-on's own list on the game's present queue, before the
	// warp's own work and before the next frame's commands are submitted. See mv_present_copy.)
	if (!spaced && g_mv_aware.load(std::memory_order_relaxed))
		mv_present_copy(index, native_queue);
	const uint64_t now = now_us();
	const int64_t mouse[2] = {g_mouse_x.load(std::memory_order_relaxed), g_mouse_y.load(std::memory_order_relaxed)};
	const bool sl1_game = sl1_process();
	Frame frame, before, after, next;
	ComPtr<ID3D12Resource> depth, motion_copy;
	double per_count[2] = {};
	bool has_next = false;
	EnterCriticalSection(&g_lock);
	frame = g_frames[index & 63];
	before = g_frames[(index - 1) & 63];
	if (spaced && (timing.step == 2 || timing.fallback == 2))
		after = g_frames[(index + 1) & 63];
	// (Streamline 1.x: the game may already have handed over the camera of its next frame by the time this one is
	// presented. That camera is this frame's real target (see below), not a guess from the mouse.)
	if (sl1_game && !spaced && frame.index == index && frame.has_camera)
		has_next = newest_camera_after(index, next);
	if (frame.index == index && frame.depth >= 0)
		depth = g_depth[frame.depth];
	if (frame.index == index && frame.mv >= 0 && frame.mv < 3 && g_mv_aware.load(std::memory_order_relaxed))
		motion_copy = g_mv[frame.mv];
	for (int i = 0; i < 2; i++)
		per_count[i] = g_axis[i].known && g_axis[i].trust >= TRUST_ON ? g_axis[i].per_count : 0.0;
	const uint64_t camera_us = frame.index == index && frame.handed != 0 && g_handed_count >= frame.handed && g_handed_count - frame.handed < 16 ?
		g_handed[(frame.handed - 1) % 16].us : 0;
	const uint64_t before_camera_us = before.handed != 0 && g_handed_count >= before.handed && g_handed_count - before.handed < 16 ?
		g_handed[(before.handed - 1) % 16].us : 0;
	g_retired.erase(std::remove_if(g_retired.begin(), g_retired.end(), [&](const auto &old) { return old.first <= presents; }), g_retired.end());
	LeaveCriticalSection(&g_lock);

	// A game that does not hand its frames to Streamline (or has not for a while): no camera comes from it, so
	// one is guessed from the mouse, and the depth is the game's own (see "Depth and camera from a game that does
	// not go through Streamline"). Brief gaps in Streamline's own frames keep using Streamline's cameras.
	bool generic = false, generic_arrived_base = false;
	if (frame.index != index || !frame.has_camera || !frame.has_mouse)
	{
		const uint64_t last_sl = g_last_sl_camera_us.load(std::memory_order_relaxed);
		const uint32_t gen_w = g_back_width.load(std::memory_order_relaxed), gen_h = g_back_height.load(std::memory_order_relaxed);
		// (The mouse at the previous present: the frame shown now was drawn from it then.)
		static int64_t gen_mouse[2] = {};
		static uint64_t gen_report = 0, gen_seen_us = 0, gen_reads = 0;
		static bool gen_arrived = false, gen_had = false;
		// (Streamline 1.x games are warped from the cameras their own slSetConstants calls hand over (see the
		// sl1_* functions above): the guessed camera stays off there. A 1.x frame that reaches the present without
		// a camera, mouse sums or depth is simply shown as it is.)
		static bool sl1_said = false;
		if (sl1_game && !sl1_said)
		{
			sl1_said = true;
			say("Frame Warp: Streamline 1.x is in this game: its camera, depth and frames come through the add-on's hooks on sl.interposer.dll (the guessed camera stays off)");
		}
		if (!sl1_game && fg == 0 && gen_w != 0 && gen_h != 0 && g_generic_on.load(std::memory_order_relaxed) && (last_sl == 0 || now - last_sl > 2000000))
		{
			generic = true;
			// (The depth's direction: as the game clears it, unless the menu says otherwise.)
			bool clear_known = false, clear_inverted = true;
			EnterCriticalSection(&g_lock);
			clear_known = g_game_depth.clear_known;
			clear_inverted = g_game_depth.inverted;
			LeaveCriticalSection(&g_lock);
			const int dir = g_generic_dir.load(std::memory_order_relaxed);
			const bool inverted = dir == 2 || (dir == 0 && (!clear_known || clear_inverted));
			frame = Frame{};
			depth.Reset();
			frame.index = index;
			frame.has_camera = frame.has_mouse = true;
			// (A frame of its own: x to the right, z up, looking towards -y. A heading turns it towards +x, a pitch
			// rises towards +z, and the projection puts the depth where the depth buffer has it.)
			frame.axes = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
			const double fov = std::clamp(static_cast<double>(g_generic_fov.load(std::memory_order_relaxed)), 20.0, 140.0);
			const double half = fov * 0.5 * 3.14159265358979323846 / 180.0, f = 1.0 / std::tan(half), aspect = static_cast<double>(gen_w) / gen_h;
			float *const m = frame.view_to_clip;
			memset(m, 0, 16 * sizeof(float));
			m[0] = static_cast<float>(f / aspect);
			m[5] = static_cast<float>(f);
			m[11] = 1.0f;
			const double near_z = 0.1, far_z = 1000.0;
			if (inverted)
				m[14] = static_cast<float>(near_z);  // reversed: 1 at the near plane, 0 far away
			else
			{
				m[10] = static_cast<float>(far_z / (far_z - near_z));
				m[14] = static_cast<float>(-near_z * far_z / (far_z - near_z));
			}
			frame.fov = static_cast<float>(fov);
			frame.depth_inverted = inverted;
			static bool gen_said = false;
			if (!gen_said)
			{
				gen_said = true;
				// One line with everything the guessed camera is working from, so one paste of the log says what the
				// warp is doing: the size it was matched to, whether the depth's clear was seen and which way it runs,
				// the turn and field of view in force, and how the mouse reaches the add-on for this game.
				const bool taken_now = g_taken.load(std::memory_order_relaxed);
				say("Frame Warp: the game hands over no Streamline camera: the camera is guessed from the mouse (turn %.3f degrees per count, vertical FOV %.0f, depth %s%s; back buffer %ux%u; mouse %s)",
					static_cast<double>(g_generic_turn.load(std::memory_order_relaxed)), static_cast<double>(g_generic_fov.load(std::memory_order_relaxed)),
					inverted ? "reversed" : "normal", clear_known ? (clear_inverted ? ", clear value seen (reversed)" : ", clear value seen (normal)") :
						", clear value not seen (assumed)",
					gen_w, gen_h, taken_now ? "arriving at the add-on first" : "taken as the game reads it");
			}
			const bool owned = g_taken.load(std::memory_order_relaxed) && g_batch_owned.load(std::memory_order_relaxed);
			if (owned)
			{
				// A batch reader whose registration the add-on holds. The game reads its mouse in its window's
				// messages as they are pumped, before it simulates the frame; the frame presented now was simulated
				// from the reports handed out by the present before, while the frame after it is already being
				// simulated from newer ones. So the base is what the game had been handed by the present before at
				// the latest, never what had only arrived by then. If nothing was handed out between the two
				// presents before (the game's reading thread was held up), the first read after the present before
				// is taken for the frame's; if there is none either, the frame's own read is not known and the
				// mouse turns it not at all this frame.
				static bool own_had = false;
				static uint64_t own_prev_us = 0, own_prevprev_us = 0, own_prev_took = 0, own_prev_count = 0, own_prev_last_us = 0;
				static DWORD own_prev_tid = 0;
				const uint64_t newest = g_arrived_count.load(std::memory_order_acquire), took_now = g_game_took.load(std::memory_order_acquire);
				uint64_t count_now = 0, last_us = 0, last_tid = 0;
				uint64_t base = 0, base_us = 0, read_tid = 0;
				bool from_prev = false;
				{
					std::lock_guard<std::mutex> hold(g_handout_lock);
					count_now = g_handout_count;
					if (count_now != 0)
					{
						last_us = g_handouts[(count_now - 1) % HANDOUTS].us;
						last_tid = g_handouts[(count_now - 1) % HANDOUTS].tid;
					}
					if (own_had)
					{
						if (own_prev_count != 0 && own_prev_last_us > own_prevprev_us)
						{
							base = own_prev_took;
							base_us = own_prev_last_us;
							read_tid = own_prev_tid;
							from_prev = true;
						}
						else
						{
							const uint64_t from = std::max(own_prev_count, count_now > HANDOUTS ? count_now - HANDOUTS : 0);
							for (uint64_t i = from; i < count_now; i++)
								if (g_handouts[i % HANDOUTS].us > own_prev_us)
								{
									base = g_handouts[i % HANDOUTS].report;
									base_us = g_handouts[i % HANDOUTS].us;
									read_tid = g_handouts[i % HANDOUTS].tid;
									break;
								}
						}
					}
				}
				if (base != 0 && (base > newest || newest - base >= ARRIVED - 2))
					base = 0;
				if (base != 0)
				{
					const Arrived &then = g_arrived[base % ARRIVED];
					frame.mouse[0] = then.sum_x;
					frame.mouse[1] = then.sum_y;
					frame.game_took = base;
					frame.taken = true;
					generic_arrived_base = true;
					(from_prev ? g_owned_by_prev : g_owned_by_first)++;
					g_owned_age_sum += now > base_us ? now - base_us : 0;
				}
				else
				{
					// (Not known which reports the frame's camera was drawn from: the mouse turns it not at all.)
					frame.mouse[0] = mouse[0];
					frame.mouse[1] = mouse[1];
					frame.taken = false;
					frame.game_took = 0;
					g_owned_by_none++;
				}
				frame.mouse_reads = g_mouse_reads_count.load(std::memory_order_acquire);
				frame.simulated_us = gen_seen_us;
				g_owned_presents++;
				if (own_had)
					g_owned_between += count_now - own_prev_count;
				// (The first presents of such a game say what was found, for the log: which thread reads the mouse,
				// when the reads fall between the presents, and which read each frame's base came to.)
				static int own_said = 0;
				if (own_said < 12)
				{
					own_said++;
					char how[160];
					if (base == 0)
						strcpy_s(how, "not known: the mouse turns this frame not at all");
					else
						sprintf_s(how, "%s, handed out %llu us before the present on thread %lu",
							from_prev ? "the one the present before had" : "the first one after the present before",
							static_cast<unsigned long long>(now > base_us ? now - base_us : 0), static_cast<unsigned long>(read_tid));
					say("Frame Warp mouse base: present %llu at %llu us (thread %lu): the game had been handed reports up to %llu; this frame's base is %llu (%s); "
						"the presents before were at %llu and %llu us; %llu read%s handed out since the last; newest report arrived %llu",
						presents, now, static_cast<unsigned long>(GetCurrentThreadId()), took_now, base, how, own_prev_us, own_prevprev_us,
						count_now - std::min(count_now, own_prev_count), count_now - std::min(count_now, own_prev_count) == 1 ? " was" : "s were", newest);
				}
				own_prevprev_us = own_prev_us;
				own_prev_us = now;
				own_prev_took = took_now;
				own_prev_count = count_now;
				own_prev_last_us = last_us;
				own_prev_tid = static_cast<DWORD>(last_tid);
				own_had = true;
				gen_seen_us = now;
				per_count[0] = static_cast<double>(g_generic_turn.load(std::memory_order_relaxed)) * 3.14159265358979323846 / 180.0;
				per_count[1] = -per_count[0];
			}
			else
			{
				// (The mouse: the reports as they arrive if they come to the add-on first, else what the game has read.)
				int64_t here[2] = {};
				uint64_t report = 0;
				bool arrived = false;
				if (g_taken.load(std::memory_order_relaxed) && (report = g_arrived_count.load(std::memory_order_acquire)) != 0)
				{
					const Arrived &one = g_arrived[report % ARRIVED];
					here[0] = one.sum_x;
					here[1] = one.sum_y;
					arrived = true;
				}
				else
				{
					here[0] = mouse[0];
					here[1] = mouse[1];
				}
				const uint64_t here_reads = g_mouse_reads_count.load(std::memory_order_acquire);
				// (After a long gap (the game paused or showed Streamline cameras for a while) an old present's mouse is
				// not compared with this frame's: this present is the one that is gone by without a turn.)
				if (gen_had && now - gen_seen_us > 250000)
					gen_had = false;
				if (gen_had && gen_arrived == arrived)
				{
					frame.mouse[0] = gen_mouse[0];
					frame.mouse[1] = gen_mouse[1];
					frame.mouse_reads = gen_reads;
					// (With the reports as they arrive the game's count of them is known, and the warp can be aimed
					// again at the card's gate; with the game's own reads it is aimed once here, at the mouse of the
					// input delay ago (never older than these sums, numbered gen_reads) when there is one.)
					frame.taken = arrived;
					frame.game_took = arrived ? gen_report : 0;
					generic_arrived_base = arrived;
				}
				else
				{
					// (Nothing to compare with yet: this present goes by without a turn.)
					frame.mouse[0] = mouse[0];
					frame.mouse[1] = mouse[1];
					frame.mouse_reads = here_reads;
					frame.taken = false;
					frame.game_took = 0;
				}
				frame.simulated_us = gen_seen_us;
				gen_reads = here_reads;
				gen_mouse[0] = here[0];
				gen_mouse[1] = here[1];
				gen_report = report;
				gen_arrived = arrived;
				gen_had = true;
				gen_seen_us = now;
				per_count[0] = static_cast<double>(g_generic_turn.load(std::memory_order_relaxed)) * 3.14159265358979323846 / 180.0;
				per_count[1] = -per_count[0];
			}
		}
		if (!generic)
		{
			g_stats.no_camera++;
			return;
		}
	}
	// (The pictures of the frames the card has finished since the last present: see cal_poll.)
	cal_poll();
	// (Auto-calibration must have measured this game's turn per count before the fallback warps by it: until the
	// value in use is trusted, the game's frames are shown as they are, while the pictures keep being taken and
	// measured. See the gate before the warp below.)
	const bool untrusted = generic && g_generic_auto.load(std::memory_order_relaxed) && !cal_trusted();
	g_fallback_untrusted.store(untrusted, std::memory_order_relaxed);
	g_osd_trusted.store(!untrusted && (per_count[0] != 0 || per_count[1] != 0), std::memory_order_relaxed);
	const bool testing = g_selftest > 0 && depth != nullptr;
	if (testing)
		g_selftest--;
	// (The experiment with frame generation: 2 and 3, this is a picture it made, on the way from the frame before to this one.)
	const bool generated = fg >= 2 && !testing && g_fg_size > 1 && g_fg_place + 1 < g_fg_size && before.index == index - 1 && before.has_camera;
	// Spaced callbacks already sample at separate times. Preserve the user's Input delay.
	const uint64_t earlier_us = generated && !spaced ? fg_earlier_us() : 0;
	const double original_part = generated ? static_cast<double>(g_fg_place + 1) / g_fg_size : 1.0;
	Axes drawn = generated ? partway(before.axes, frame.axes, original_part) : frame.axes;
	// A look at the warp itself (the menu's Advanced part): a frozen frame is warped in place of the game's, and the
	// aimed camera may see wider than the one the picture was drawn with. Black is switched on with either, and off
	// again after, unless it was set by hand.
	const bool want_frozen = !testing && g_freeze.load(std::memory_order_relaxed);
	if (!want_frozen && g_frozen.have)
		unfreeze();
	const bool frozen = want_frozen && g_frozen.have;
	const float zoom = testing ? 0.0f : g_zoom_out.load(std::memory_order_relaxed);
	const bool looking = want_frozen || zoom > 0.5f;
	{
		static bool looked = false;
		if (looking && !looked && !g_black.load())
		{
			g_black.store(true);
			g_black_auto.store(true);
		}
		if (!looking && looked && g_black_auto.exchange(false))
			g_black.store(false);
		looked = looking;
	}
	views::Pose orbit = testing || frozen ? views::Pose{} : frame.profile;
	if (!testing && !frozen && generated && (orbit.mode != views::First || before.profile.mode != views::First))
		orbit = views::interpolate(before.profile,orbit,original_part);
	if (spaced && timing.step != spaced_2x::unknown)
		spaced_camera(timing, before, frame, after, original_part, drawn, orbit);
	const Axes from = frozen ? g_frozen.axes : drawn;
	if (orbit.pause()) return;
	// (How far back the mouse is looked up at most: see report_to_aim_by.)
	uint64_t floor = frame.game_took, floor_us = 0;
	if (generated && before.has_mouse && before.taken && before.game_took <= frame.game_took && before.simulated_us != 0 &&
		frame.simulated_us >= before.simulated_us)
	{
		floor = before.game_took;
		floor_us = before.simulated_us + (frame.simulated_us - before.simulated_us) * (g_fg_place + 1) / g_fg_size;
	}
	// The mouse since the frame was simulated: as the game has read it, or,
	// from the reader, as it has arrived.
	double counts[2] = {static_cast<double>(mouse[0] - frame.mouse[0]), static_cast<double>(mouse[1] - frame.mouse[1])};
	int64_t base[2] = {};
	bool have_base = false;
	uint64_t selected_report = 0;
	if (frame.taken && g_taken.load(std::memory_order_relaxed))
	{
		const uint64_t newest = g_arrived_count.load(std::memory_order_acquire);
		if (newest >= frame.game_took && newest - floor < ARRIVED - 2)
		{
			selected_report = report_to_aim_by(newest, floor, now, earlier_us, floor_us);
			const Arrived &then = g_arrived[frame.game_took % ARRIVED], &latest = g_arrived[selected_report % ARRIVED];
			counts[0] = static_cast<double>(latest.sum_x - then.sum_x);
			counts[1] = static_cast<double>(latest.sum_y - then.sum_y);
			base[0] = then.sum_x;
			base[1] = then.sum_y;
			have_base = true;
			g_stats.fresh++;
			g_stats.fresh_reports += newest - frame.game_took;
		}
	}
	// Input delay, for a game whose mouse is read as the game reads it: the warp is aimed where the mouse pointed that
	// long ago, never before the frame's own sums (frame.mouse, the reads numbered frame.mouse_reads); the turn without
	// the delay is kept to compare (counts_soon). A game that reads its mouse in one go once a frame has only whole
	// reads to show, but the mouse moved between them: the time between two reads gets its share of that move, so the
	// turn shrinks smoothly from the whole read to the frame's own sums instead of dropping from all to nothing.
	// (The turn the mouse has made since this frame was simulated, before Input delay: the HUD-holding pass
	// compares the next frame with this one by it. See hold_hud_frame.)
	const double raw_step[2] = {per_count[0] * counts[0], per_count[1] * counts[1]};
	// (The mouse totals this picture's camera was drawn from (before Input delay), kept for the measurement of the
	// turn per count: see cal_capture. Two pictures many presents apart differ by the difference of these.)
	const double cal_base[2] = {static_cast<double>(frame.mouse[0]), static_cast<double>(frame.mouse[1])};
	bool delayed = false;
	double counts_soon[2] = {};
	if (generic && !generic_arrived_base)
	{
		const int delay = std::clamp(g_input_delay_ms.load(std::memory_order_relaxed), 0, INPUT_DELAY_MOST);
		if (delay > 0)
		{
			const uint64_t back = static_cast<uint64_t>(delay) * 1000;
			double at[2];
			mouse_read_at(now > back ? now - back : 0, frame.mouse_reads, frame.mouse, at);
			counts_soon[0] = counts[0];
			counts_soon[1] = counts[1];
			counts[0] = at[0] - static_cast<double>(frame.mouse[0]);
			counts[1] = at[1] - static_cast<double>(frame.mouse[1]);
			delayed = counts[0] != counts_soon[0] || counts[1] != counts_soon[1];
		}
	}
	// Movement in the warp: the camera is put where the newest camera the game has handed over stands (see g_next).
	// A frame is warped for it while the camera is on its way (a camera stood somewhere else than the one before it in
	// the last 150 ms): the next camera may yet come before the card runs the warp.
	double moved[3] = {};
	bool walking = false;
	if (orbit.mode == views::First && !testing && !generated && g_move.load(std::memory_order_relaxed) && g_set_frame_camera != nullptr && frame.handed != 0 &&
		g_place_score.load(std::memory_order_relaxed) >= PLACE_ON)
	{
		Next next;
		{
			std::lock_guard<std::mutex> hold(g_next_lock);
			next = g_next;
		}
		if (next.serial > frame.handed)
			stepped(frame.handed_pos, next.pos, moved);
		walking = next.stepped_us != 0 && now - next.stepped_us < 150000;
	}
	if (frozen)
	{
		// (To where the newest camera the game has handed over stands: any distance from where the frame was drawn.)
		moved[0] = moved[1] = moved[2] = 0;
		walking = false;
		Next next;
		{
			std::lock_guard<std::mutex> hold(g_next_lock);
			next = g_next;
		}
		if (g_frozen.has_pos && next.serial != 0)
		{
			for (int i = 0; i < 3; i++)
				moved[i] = next.pos[i] - g_frozen.pos[i];
			walking = true;
		}
	}
	// The mouse may yet move before the card runs the warp: a frame is warped
	// while the mouse is in motion, whether or not it has moved since the frame.
	const uint64_t reported = g_last_report_us.load(std::memory_order_relaxed);
	const bool lately = have_base && reported != 0 && now - reported < 150000;
	// A frame drawn ahead of the game's own camera is warped whatever the mouse does: back by what the mouse did not do.
	const double lead[2] = {testing ? 0.0 : frame.lead[0], testing ? 0.0 : frame.lead[1]};
	const bool ahead = lead[0] != 0 || lead[1] != 0;
	// The stick (see "The stick"): how far it has turned the view since this frame's camera, by now. A frame is
	// warped for it while the stick is turning the view (it did in the last 150 ms).
	double sticked[2] = {};
	uint64_t stick_floor_us = 0;
	bool stick_read = false, stick = false;
	if (!testing && g_stick_on.load(std::memory_order_relaxed) && g_look_hooked && frame.has_lead && camera_us != 0 && (!generated || before_camera_us != 0))
	{
		// (A picture frame generation made: not before the time its own camera is of.)
		stick_floor_us = generated ? before_camera_us + (camera_us - std::min(camera_us, before_camera_us)) * (g_fg_place + 1) / g_fg_size : camera_us;
		double at[2];
		stick_at(stick_aim_us(now, earlier_us, stick_floor_us), at);
		sticked[0] = at[0] - frame.stick[0];
		sticked[1] = at[1] - frame.stick[1];
		stick_read = true;
		const uint64_t turned_us = g_stick_us.load(std::memory_order_relaxed);
		stick = turned_us != 0 && now - std::min(now, turned_us) < 150000;
		if (stick)
		{
			g_osd_trusted.store(true, std::memory_order_relaxed);
			g_stick_warped.fetch_add(1, std::memory_order_relaxed);
		}
	}
	// The game's own next camera (Streamline 1.x): the camera of frame N+1, if the game has already handed it over
	// by the time frame N is presented, is the warp's real target and needs no mouse calibration (the way Reflex 2
	// aims at the next frame's camera). If it has not been handed over yet, the frame waits at the card's gate for
	// it: a camera that arrives before the card gets there is what the gate aims the warp at; with none, the frame
	// goes through as it is. (Only for a frame the mouse would not warp already: then the mouse's aim is used, and
	// the gate re-aims at the next camera if one has arrived by then.)
	const bool sl1_here = !testing && !frozen && !looking && sl1_game && frame.index == index && !generic;
	const double next_angle = has_next ? between(from.fwd, next.axes.fwd) : 0.0;
	const bool next_here = sl1_here && has_next && next_angle < 0.6;
	const bool mouse_now = counts[0] != 0 || counts[1] != 0 || lately || walking || ahead || stick;
	const bool wait_next = sl1_here && !has_next && !mouse_now;
	if (next_here)
	{
		// (The picture's camera to the game's next camera: the turn, and the walk if the game moved.)
		moved[0] = moved[1] = moved[2] = 0;
		walking = false;
		if (frame.has_pos && next.has_pos)
			stepped(frame.pos, next.pos, moved);
	}
	if (!testing && !next_here && !wait_next && counts[0] == 0 && counts[1] == 0 && !lately && !walking && !ahead && !looking && !stick)
	{
		g_stats.still++;
		g_able_us.store(now, std::memory_order_relaxed);
		return;
	}
	if (!testing && !next_here && !wait_next && per_count[0] == 0 && per_count[1] == 0 && !walking && !ahead && !looking && !stick)
	{
		g_stats.untold++;
		return;
	}
	// The pitch stops short of straight up and down, as the game's does.
	const double steepest = 1.4, pitch = pitch_of(frame.axes.fwd), game_pitch = pitch - lead[1];
	double turn[2] = {per_count[0] * counts[0] + sticked[0] - lead[0], per_count[1] * counts[1] + sticked[1]};
	turn[1] = (std::fabs(game_pitch) < steepest ? std::clamp(game_pitch + turn[1], -steepest, steepest) : game_pitch) - pitch;
	if (testing)
	{
		turn[0] = 0.003;
		turn[1] = 0;
	}
	if (next_here)
	{
		// (The turn the game's next camera made from this frame's own: the log's angle, and the gate's starting point.)
		turn[0] = wrapped(heading_of(next.axes.fwd) - heading_of(frame.axes.fwd));
		turn[1] = pitch_of(next.axes.fwd) - pitch_of(frame.axes.fwd);
	}
	const Axes target = next_here ? next.axes : turned(frame.axes, turn[0], turn[1]);
	const double angle = next_here ? next_angle : between(from.fwd, target.fwd);
	// (The turn without the input delay, for the log: the same sums the present aimed at a moment earlier.)
	double angle_soon = angle;
	if (!testing && delayed)
	{
		double soon[2] = {per_count[0] * counts_soon[0] + sticked[0] - lead[0], per_count[1] * counts_soon[1] + sticked[1]};
		soon[1] = (std::fabs(game_pitch) < steepest ? std::clamp(game_pitch + soon[1], -steepest, steepest) : game_pitch) - pitch;
		angle_soon = between(from.fwd, turned(frame.axes, soon[0], soon[1]).fwd);
	}
	if (!frozen && !(angle < 0.6))
	{
		g_stats.cut++;
		return;
	}

	ID3D12Resource *back = reinterpret_cast<ID3D12Resource *>(swapchain->get_current_back_buffer().handle);
	if (back == nullptr)
	{
		g_stats.no_back++;
		if (!g_said_back)
		{
			g_said_back = true;
			say("Frame Warp: no warp: the swap chain handed over no back buffer");
		}
		return;
	}
	if (native_queue == nullptr)
	{
		g_stats.no_queue++;
		if (!g_said_queue)
		{
			g_said_queue = true;
			say("Frame Warp: no warp: the game's command queue is not known yet");
		}
		return;
	}
	if (!own_objects())
	{
		g_stats.no_own++;
		if (!g_said_own)
		{
			g_said_own = true;
			say("Frame Warp: no warp: the add-on's own card objects could not be made (the game's device %s, its device %s, its list %s, its event %s)",
				g_game_device != nullptr ? "known" : "not known", g_list_device != nullptr ? "known" : "not known", g_list != nullptr ? "made" : "not made",
				g_done != nullptr ? "made" : "not made");
		}
		return;
	}
	// (Not made yet, or let go of since (a picture changed, the device was made again): made ready here. The lock
	// keeps the add-on's own layer, which warps on another thread, from using it half built.)
	if (!g_warp.ready())
	{
		std::lock_guard<std::mutex> hold(g_ngx_lock);
		g_warp.init(g_list_device.Get(), beside(L""), beside(L"framewarp-ngx-logs"));
	}
	if (!g_warp.ready())
	{
		if (!g_gave_up.exchange(true))
			say("Frame Warp: NVIDIA's runtime is not usable here (%s); the game's frames are shown as they are", g_warp.status().c_str());
		return;
	}

	const D3D12_RESOURCE_DESC desc = back->GetDesc();
	// The picture is written by a compute pass: a format one can write that way, and copy to the buffer's.
	const DXGI_FORMAT written = picture_format(desc.Format);
	if (written == DXGI_FORMAT_UNKNOWN)
	{
		if (!g_said_format)
			say("Frame Warp: the swap chain's format %u is not one the warp is written to here; no warp", static_cast<uint32_t>(desc.Format));
		g_said_format = true;
		return;
	}
	// (A BGRA buffer is read and written through the bridge's own passes: without them there is no warp, and the
	// frame is shown as it is.)
	const bool bgra = bgra_format(desc.Format);
	if (bgra && !back_objects())
	{
		if (!g_said_bridge)
		{
			g_said_bridge = true;
			say("Frame Warp: no warp: the passes that carry a BGRA back buffer across to our pictures could not be made");
		}
		return;
	}
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(desc.Format)};
	if (memcmp(like, g_picture_like, sizeof(like)) != 0 || g_output == nullptr)
	{
		// (The card must have finished with the old picture first: forget_picture says so, and lets nothing go of
		// when a wait fails. Then this frame is shown as it is and the next one tries again.)
		if (!forget_picture())
			return;
		g_output = texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		if (g_output == nullptr)
		{
			g_stats.no_output++;
			if (!g_said_output)
			{
				g_said_output = true;
				say("Frame Warp: no warp: the picture texture (%ux%u, format %u) could not be made", static_cast<uint32_t>(desc.Width), desc.Height,
					static_cast<uint32_t>(written));
			}
			return;
		}
		memcpy(g_picture_like, like, sizeof(like));
	}
	// (The picture's size changed: the frozen frame went with it.)
	if (frozen && !g_frozen.have)
	{
		g_stats.no_frozen++;
		if (!g_said_frozen)
		{
			g_said_frozen = true;
			say("Frame Warp: no warp: the frozen frame was not kept (its picture %s, its depth %s; it is tried again)",
				g_frozen.picture != nullptr ? "kept" : "none", g_frozen.depth != nullptr ? "kept" : "none");
		}
		return;
	}
	turn_pictures();
	if (g_colour == nullptr && (g_colour = texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) == nullptr)
	{
		g_stats.no_colour++;
		if (!g_said_colour)
		{
			g_said_colour = true;
			say("Frame Warp: no warp: the second picture texture (%ux%u, format %u) could not be made", static_cast<uint32_t>(desc.Width), desc.Height,
				static_cast<uint32_t>(written));
		}
		return;
	}

	const uint8_t slot = static_cast<uint8_t>(g_warps % 4);
	Own &own = g_own[slot];
	// (The card must be done with the slot before its allocator, list or pictures are touched again. If the wait
	// fails or times out, nothing is reset or remade here: this frame is shown as it is and the next frame on this
	// slot waits again. Resetting an allocator the card may still be reading was what made a slow card fail.)
	if (!wait_for(own.sent))
	{
		g_stats.no_wait++;
		if (!g_said_wait)
		{
			g_said_wait = true;
			say("Frame Warp: no warp: the card did not finish with the add-on's slot %u within 2 s (sent %llu, completed %llu); the slot is left as it is and waited for again",
				static_cast<unsigned>(slot), static_cast<unsigned long long>(own.sent),
				static_cast<unsigned long long>(g_fence != nullptr ? g_fence->GetCompletedValue() : 0));
		}
		return;
	}
	const HRESULT allocator_reset = own.allocator->Reset();
	HRESULT list_reset = S_OK;
	if (SUCCEEDED(allocator_reset))
	{
		list_reset = g_list->Reset(own.allocator.Get(), nullptr);
		if (SUCCEEDED(list_reset))
			g_list_open = true;
	}
	if (FAILED(allocator_reset) || FAILED(list_reset))
	{
		g_stats.no_reset++;
		const bool remade = remake_own_objects();
		if (remade)
			g_stats.remakes++;
		if (!g_said_reset)
		{
			g_said_reset = true;
			say("Frame Warp: no warp: the card list's reset was refused (allocator 0x%08X, list 0x%08X; slot %u, %llu warps so far, the card %s); its own card objects were %s",
				static_cast<unsigned>(allocator_reset), static_cast<unsigned>(list_reset), static_cast<unsigned>(slot),
				static_cast<unsigned long long>(g_warps), g_fence != nullptr && g_fence->GetCompletedValue() >= g_sent ? "finished" : "not finished",
				remade ? "remade" : "not remade");
		}
		return;
	}
	ID3D12GraphicsCommandList *list = g_list.Get();

	// (The software warp maps each pixel's ray in one step, with no depth read at all, when the target camera
	// stands exactly where the picture's camera stands: a game without Streamline turns its camera on the spot, and
	// a Streamline 1.x frame turned by the mouse keeps the picture's place too. Not for a frozen frame or when the
	// camera may be on the move, nor for a frame aimed at a next camera that stands somewhere else. See pure_turn;
	// the gate keeps to cameras that stay in that place (Own::rotation_only).)
	const bool rotation_only = !looking && pure_turn(generic, sl1_here, frozen, moved, walking, next_here, frame.has_pos, next.has_pos, frame.pos, next.pos);
	// A frame whose depth Streamline did not hand over (a game that does not go through Streamline has none): the
	// game's own depth buffer is copied into one of ours, on this list, for this warp to read. The copy's direction
	// is the one the game clears the depth buffer with; the menu may set it by hand instead. (Not needed for a pure
	// turn, where the shader reads no depth: the game's depth buffer is then left alone.)
	bool own_depth = false, own_inverted = false;
	uint32_t own_w = 0, own_h = 0;
	if (depth == nullptr && !frozen && !rotation_only)
	{
		bool clear_known = false;
		ID3D12Resource *const copied = game_depth_copy_for(list, &own_w, &own_h, &own_inverted, &clear_known);
		if (copied == nullptr)
		{
			g_stats.no_depth++;
			return;
		}
		depth = copied;
		own_depth = true;
		const int gdir = g_generic_dir.load(std::memory_order_relaxed);
		if (gdir == 1)
			own_inverted = false;
		else if (gdir == 2)
			own_inverted = true;
		else if (!clear_known && !generic)
			own_inverted = frame.depth_inverted; // (Streamline's own camera knows; the depth's clear was not seen)
	}

	float rendered[16], aimed[16];
	views::displacement(orbit,from,target,moved);
	world_to_view(from, rendered);
	world_to_view_at(target, moved, aimed);
	// (The projections: the one the picture was drawn with, and for the aimed camera the same seeing `zoom` degrees wider.)
	const float *const clip_drawn = frozen ? g_frozen.view_to_clip : frame.view_to_clip;
	float clip_aimed[16];
	memcpy(clip_aimed, next_here ? next.view_to_clip : clip_drawn, sizeof(clip_aimed));
	if (zoom > 0.5f && clip_drawn[5] != 0)
	{
		const double half = std::atan(1.0 / std::fabs(clip_drawn[5])), wider = std::min(half + zoom * 0.5 * 3.14159265358979 / 180.0, 1.5);
		const float by = static_cast<float>(std::tan(half) / std::tan(wider));
		for (const int i : {0, 5, 8, 9})
			clip_aimed[i] *= by;
	}
	WarpInputs in;
	in.colour = g_colour.Get();
	in.depth = depth.Get();
	in.output = g_output.Get();
	in.width = static_cast<uint32_t>(desc.Width);
	in.height = desc.Height;
	in.depthWidth = own_depth ? own_w : frame.depth_size[0];
	in.depthHeight = own_depth ? own_h : frame.depth_size[1];
	in.depthInverted = own_depth ? own_inverted : frame.depth_inverted;
	in.renderedWorldToView = rendered;
	in.renderedViewToClip = clip_drawn;
	in.targetWorldToView = aimed;
	in.targetViewToClip = clip_aimed;
	in.rotationOnly = rotation_only;
	// The cameras as they are now, in the buffer the card reads them from when it runs the warp.
	float both[32];
	Latewarp::buildMatrixBuffer(both, aimed, clip_aimed, rendered, clip_drawn);
	EnterCriticalSection(&g_late_lock);
	memcpy(own.map, both, sizeof(both));
	own.profile = orbit;
	own.axes = frame.axes;
	own.rendered = from;
	memcpy(own.clip_aimed, clip_aimed, sizeof(own.clip_aimed));
	own.any_distance = frozen;
	own.earlier_us = earlier_us;
	if (fg >= 2)
		(generated ? g_fg.warped : g_fg.warped_real)++;
	memcpy(own.view_to_clip, clip_drawn, sizeof(own.view_to_clip));
	own.per_count[0] = per_count[0];
	own.per_count[1] = per_count[1];
	own.base[0] = base[0];
	own.base[1] = base[1];
	own.took = floor;
	own.floor_us = floor_us;
	own.again_mouse = have_base && !testing && (!generic || generic_arrived_base);
	// (A game that hands over no camera and whose mouse is read as the game reads it: the frame was drawn from the
	// mouse at the present before, so that is what the newer reads are counted against when the warp is aimed again.)
	own.again_reads = generic && !generic_arrived_base && !testing;
	if (own.again_reads)
	{
		own.base[0] = frame.mouse[0];
		own.base[1] = frame.mouse[1];
		own.again_floor = frame.mouse_reads;
	}
	if (!testing && delayed)
	{
		g_delay.warps++;
		g_delay.warps_sum += angle;
		g_delay.warps_soon_sum += angle_soon;
		g_delay.warps_most = std::max(g_delay.warps_most, angle);
		g_delay.warps_soon_most = std::max(g_delay.warps_soon_most, angle_soon);
	}
	own.stick = stick_read;
	own.stick_base[0] = frame.stick[0];
	own.stick_base[1] = frame.stick[1];
	own.stick_was[0] = sticked[0];
	own.stick_was[1] = sticked[1];
	own.stick_floor_us = stick_floor_us;
	own.aim_next = sl1_here;
	own.next_after = index;
	own.next_used = next_here ? next.index : 0;
	own.next_has_pos = frame.has_pos;
	memcpy(own.next_pos, frame.pos, sizeof(own.next_pos));
	// (A frame aimed at the game's own next camera is not aimed again by the mouse at the gate: only by the next
	// camera, should a newer one have been handed over by then.)
	own.again = !testing && !next_here && (have_base || walking || stick_read || own.again_reads);
	own.moving = counts[0] != 0 || counts[1] != 0 || testing || walking || ahead || stick || next_here;
	own.lead[0] = lead[0];
	own.lead[1] = lead[1];
	own.turn[0] = turn[0];
	own.turn[1] = turn[1];
	own.place = walking;
	own.rotation_only = in.rotationOnly;
	own.handed = frozen ? 0 : frame.handed;
	own.camera_us = frozen || generated || testing ? 0 : camera_us;
	memcpy(own.pos, frozen ? g_frozen.pos : frame.handed_pos, sizeof(own.pos));
	own.simulated_us = frame.simulated_us;
	own.handed_us = own.aimed_us = now;
	LeaveCriticalSection(&g_late_lock);
	rec("W,%llu,%u,%llu,%llu,%llu,%.9g,%.9g,%.7f,%.7f,%.7f,%.7f,%u,%u,%d,%d,%d\n", now, index, frame.handed, frame.game_took,
		g_arrived_count.load(std::memory_order_relaxed), per_count[0], per_count[1], lead[0], lead[1], turn[0], turn[1], g_fg_place, g_fg_size,
		generated ? 1 : 0, frozen ? 1 : 0, have_base ? 1 : 0);
	in.matrixBuffer = own.buffer.Get();

	// The frame without its HUD, if the game handed it over for this frame and it is the picture's size: NVIDIA's
	// runtime then warps what is under the HUD and leaves the HUD. The HUD's own layer too, from a game that hands
	// that over; from one that does not, its cover is worked out here.
	// (Under frame generation: the game's own picture of a frame has that frame's picture without the HUD, by the
	// frame's number. A picture frame generation made has none: see APART_SOURCE. Nor has one more than a frame's
	// pictures were counted to be, which may be either.)
	ComPtr<ID3D12Resource> scene = g_present_hudless, hud_layer = g_present_ui;
	// (And the newest frame's the game handed both over for: this frame's, or the one before it.)
	ComPtr<ID3D12Resource> near_scene, near_layer;
	const bool beyond = fg >= 2 && g_fg_size > 1 && g_fg_place >= g_fg_size;
	if (fg >= 2)
	{
		EnterCriticalSection(&g_lock);
		scene = g_scenes[index & 3].index == index ? g_scenes[index & 3].picture : nullptr;
		hud_layer = g_scenes[index & 3].index == index ? g_scenes[index & 3].layer : nullptr;
		for (uint32_t back_by = 0; back_by < 2 && (near_scene == nullptr || near_layer == nullptr); back_by++)
		{
			const Scene &one = g_scenes[(index - back_by) & 3];
			near_scene = one.index == index - back_by ? one.picture : nullptr;
			near_layer = one.index == index - back_by ? one.layer : nullptr;
		}
		LeaveCriticalSection(&g_lock);
	}
	// (While the count of pictures to a frame does not hold, no picture is taken for the game's own: taken wrongly, a
	// picture frame generation made would be warped with another frame's picture without the HUD, and the two do not
	// agree anywhere. It is handled as one that may be either.)
	const bool unsure = fg >= 2 && g_fg_steady < 2;
	if (unsure)
		g_fg.unsure++;
	// (The HUD's layer: one the game tagged, without frame generation; one found in the game's draws, if wanted.)
	const bool native_layer = g_ui_native.load(std::memory_order_relaxed);
	bool have[2] = {scene != nullptr && !generated && !beyond && !unsure,
		hud_layer != nullptr && (native_layer ? g_game_cover.load(std::memory_order_relaxed) && !generated && !beyond && !unsure : fg < 2)};
	// (For the log when the HUD stays in the picture: the sizes behind the choice, and the step that refused the
	// picture: 0 taken, 1 not handed over for this frame, 2 the copy is not the back buffer's size, 16 the copy
	// could not be made.)
	static uint32_t have_why[2] = {};
	static uint64_t have_size[2][6] = {};
	for (int i = 0; i < 2; i++)
	{
		ID3D12Resource *const picture = i == 0 ? scene.Get() : hud_layer.Get();
		const D3D12_RESOURCE_DESC picture_desc = picture != nullptr ? picture->GetDesc() : D3D12_RESOURCE_DESC{};
		const D3D12_RESOURCE_DESC given_desc = g_present_held[i] != nullptr ? g_present_held[i]->GetDesc() : D3D12_RESOURCE_DESC{};
		have_why[i] = have[i] ? 0u : 1u;
		have_size[i][0] = desc.Width; have_size[i][1] = desc.Height;
		have_size[i][2] = picture_desc.Width; have_size[i][3] = picture_desc.Height;
		have_size[i][4] = given_desc.Width; have_size[i][5] = given_desc.Height;
	}
	// (Whether the frame's picture without the HUD was a picture of another size and had to be stretched into the
	// copy: the cover and the picture to warp are then made differently, see work_out_stretched.)
	bool stretched[2] = {false, false};
	DXGI_FORMAT stretched_fmt[2] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN};
	for (int i = 0; i < 2; i++)
	{
		if (!have[i])
			continue;
		Layer &layer = i == 0 ? g_hudless : g_ui;
		ID3D12Resource *copy = i == 0 ? scene.Get() : hud_layer.Get();
		D3D12_RESOURCE_DESC ours = copy->GetDesc();
		if (g_present_held[i] != nullptr && fg < 2)
		{
			// (Not copied when it was tagged: the game keeps it until the present, in the state it said. Copied
			// now, into a copy the back buffer's size and the picture's format. A picture of another size than
			// the back buffer (the game drew it at another scale) is stretched into the copy first: NVIDIA's
			// runtime and the cover read it as a picture of the frame's size.)
			ID3D12Resource *const held_picture = g_present_held[i];
			const D3D12_RESOURCE_DESC theirs = held_picture->GetDesc();
			const DXGI_FORMAT fmt = readable(theirs.Format);
			if (ours.Width != desc.Width || ours.Height != desc.Height || ours.Format != fmt)
			{
				// (Not the copy this step makes: made again, the back buffer's size, from the game's picture.)
				ComPtr<ID3D12Resource> made = texture(fmt, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
				if (made != nullptr)
				{
					EnterCriticalSection(&g_lock);
					if (layer.copy != nullptr)
						g_retired.emplace_back(g_presents.load() + 600, std::move(layer.copy));
					layer.copy = made;
					layer.like[0] = desc.Width; layer.like[1] = desc.Height; layer.like[2] = static_cast<uint64_t>(fmt);
					(i == 0 ? g_present_hudless : g_present_ui) = made;
					LeaveCriticalSection(&g_lock);
					(i == 0 ? scene : hud_layer) = made;
					copy = made.Get();
					ours = copy->GetDesc();
				}
			}
			if (ours.Width != desc.Width || ours.Height != desc.Height || ours.Format != fmt)
			{
				have[i] = false;
				have_why[i] = 16;
				continue;
			}
			if (theirs.Width == ours.Width && theirs.Height == ours.Height)
			{
				const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(g_present_held_state[i]);
				const bool as_it_is = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
				D3D12_RESOURCE_BARRIER to[2] = {transition(copy, REST, D3D12_RESOURCE_STATE_COPY_DEST), transition(held_picture, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE)};
				D3D12_RESOURCE_BARRIER from[2] = {transition(copy, D3D12_RESOURCE_STATE_COPY_DEST, REST), transition(held_picture, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged)};
				list->ResourceBarrier(as_it_is ? 1 : 2, to);
				list->CopyResource(copy, held_picture);
				list->ResourceBarrier(as_it_is ? 1 : 2, from);
			}
			else if (!stretch_into(list, own, copy, held_picture, fmt, static_cast<float>(theirs.Width), static_cast<float>(theirs.Height), g_present_held_state[i]))
			{
				have[i] = false;
				have_why[i] = 16;
				continue;
			}
			else
			{
				stretched[i] = true;
				stretched_fmt[i] = fmt;
			}
		}
		else
		{
			have[i] = ours.Width == desc.Width && ours.Height == desc.Height;
			if (!have[i])
			{
				have_why[i] = 2;
				continue;
			}
		}
	}
	const bool pq = written == DXGI_FORMAT_R10G10B10A2_UNORM;
	bool hud = have[0] && (!pq || hud_cover_surface(written, scene->GetDesc().Format));
	const bool worked_out = hud && !have[1];
	const bool cover_ready = !worked_out || cover_objects(desc.Width, desc.Height);
	if (worked_out && !cover_ready)
		hud = false;
	// (A look at the step below without frame generation: the frame's own picture goes through it.)
	// (The picture has no HUD in it: it is warped whole, and the HUD is laid on after. See "The HUD, laid on last".)
	const bool bare = bare_picture(index, nullptr, nullptr);
	if (bare)
		hud = false;
	const bool swap_test = fg < 2 && hud && !worked_out && native_layer && g_swap_test.load(std::memory_order_relaxed);
	if (swap_test)
	{
		near_scene = scene;
		near_layer = hud_layer;
		hud = false;
	}
	// (Any picture under frame generation the game's own frame was not taken for, where the game's own cover is had:
	// the game's frame is put under the HUD. See SWAP_SOURCE.)
	const auto fits = [&desc](ID3D12Resource *one) {
		if (one == nullptr)
			return false;
		const D3D12_RESOURCE_DESC its = one->GetDesc();
		return its.Width == desc.Width && its.Height == desc.Height;
	};
	// With staggered 2x even an apparent real picture can have an adjacent
	// frame's token. Keep the actual presented colour outside the native HUD.
	const bool current_picture = spaced && hud && pq && !worked_out && !frozen;
	const bool swap = (!hud || current_picture) && !bare && (fg >= 2 || swap_test) && native_layer && g_game_cover.load(std::memory_order_relaxed) && fits(near_scene.Get()) &&
		fits(near_layer.Get()) && (!pq || (hud_surface(written, near_scene->GetDesc().Format) &&
			near_scene->GetDesc().Format == near_layer->GetDesc().Format)) && fg_hud_objects(written, desc.Width, desc.Height);
	if (current_picture && swap) hud = false;
	// (Else, a picture frame generation made: the HUD of the game's frame before it, or of one not long before, is taken off it.)
	const bool unhud = !hud && !swap && !bare && (generated || beyond || unsure) && fg_hud_objects(written, desc.Width, desc.Height) && index - g_fg_apart_of - 1 < 4;
	const bool left = hud || swap || unhud || bare;
	if (left && !g_said_hud)
		say("Frame Warp: the game hands over the frame without its HUD: the HUD is left out of the warp (its cover %s)",
			worked_out ? "worked out from the frame with it and the frame without" : "as the game gives it");
	if (!left && g_said_hud && !g_said_no_hud)
		say("Frame Warp: the game no longer hands over the frame without its HUD: the HUD is warped with the picture");
	if (!left)
	{
		// (Once for each state of the choice: which picture was there, which format, and which step said no.)
		static uint64_t said_why = ~0ull;
		const uint32_t scene_format = scene != nullptr ? static_cast<uint32_t>(scene->GetDesc().Format) : 0u;
		const bool format_taken = scene != nullptr && (!pq || hud_cover_surface(written, scene->GetDesc().Format));
		const bool held = g_present_held[0] != nullptr;
		const D3D12_RESOURCE_DESC held_desc = held ? g_present_held[0]->GetDesc() : D3D12_RESOURCE_DESC{};
		const uint64_t why = static_cast<uint64_t>(scene != nullptr) | (static_cast<uint64_t>(have[0]) << 1) | (static_cast<uint64_t>(have[1]) << 2) |
			(static_cast<uint64_t>(format_taken) << 3) | (static_cast<uint64_t>(cover_ready) << 4) | (static_cast<uint64_t>(bare) << 5) |
			(static_cast<uint64_t>(swap) << 6) | (static_cast<uint64_t>(unhud) << 7) | (static_cast<uint64_t>(scene_format) << 8) |
			(static_cast<uint64_t>(written) << 16) | (static_cast<uint64_t>(generated) << 24) | (static_cast<uint64_t>(beyond) << 25) |
			(static_cast<uint64_t>(unsure) << 26) | (static_cast<uint64_t>(frozen) << 27) | (static_cast<uint64_t>(held) << 28) |
			(static_cast<uint64_t>(held_desc.Format) << 32) | (static_cast<uint64_t>(g_hudless.like[2]) << 40) |
			(static_cast<uint64_t>(have_why[0]) << 48);
		if (why != said_why && (scene != nullptr || held || g_said_hud))
		{
			said_why = why;
			say("Frame Warp HUD choice: the HUD stays in the picture: the picture without it %s (format %u; taken for the warp %s), the HUD layer %s, its last copy %s, the game's held picture %s "
				"(format %u, read as %u; the layer's last copy was made for format %llu); the output is format %u (%s, the warp writes format %u); the cover is %s (worked out %s); the game's own step %s, "
				"swap %s, apart %s; frame generation %s, beyond %s, unsure %s, frozen %s",
				scene != nullptr ? "is there" : "is not there", scene_format, have[0] ? "yes" : "no", have[1] ? "is there" : "is not there",
				g_hudless.copy != nullptr ? "is there" : "is not there", held ? "is there" : "is not there", static_cast<uint32_t>(held_desc.Format),
				static_cast<uint32_t>(readable(held_desc.Format)), static_cast<unsigned long long>(g_hudless.like[2]), static_cast<uint32_t>(desc.Format),
				pq ? "pq" : "not pq", static_cast<uint32_t>(written), cover_ready ? "made" : "not made", worked_out ? "yes" : "no", bare ? "yes" : "no",
				swap ? "yes" : "no", unhud ? "yes" : "no", generated ? "yes" : "no", beyond ? "yes" : "no", unsure ? "yes" : "no", frozen ? "yes" : "no");
			static const char *const step_name[] = {"taken", "not handed over for this frame", "the copy is not the back buffer's size",
				"not used", "not used", "not used", "not used", "not used", "not used", "not used", "not used", "not used", "not used", "not used",
				"not used", "not used", "the copy could not be made"};
			const uint32_t step = have_why[0] < 17 ? have_why[0] : 16;
			say("Frame Warp HUD sizes: the back buffer %llux%u, the picture without the HUD %llux%u (format %u; read as %u), the game's held picture %llux%u (format %u; read as %u); "
				"the layer's last copy was made as %llux%u format %llu; the picture was %s at step %u (%s); the format check %s",
				static_cast<unsigned long long>(have_size[0][0]), static_cast<uint32_t>(have_size[0][1]), static_cast<unsigned long long>(have_size[0][2]),
				static_cast<uint32_t>(have_size[0][3]), scene != nullptr ? static_cast<uint32_t>(scene->GetDesc().Format) : 0u,
				scene != nullptr ? static_cast<uint32_t>(readable(scene->GetDesc().Format)) : 0u, static_cast<unsigned long long>(have_size[0][4]),
				static_cast<uint32_t>(have_size[0][5]), static_cast<uint32_t>(held_desc.Format), static_cast<uint32_t>(readable(held_desc.Format)),
				static_cast<unsigned long long>(g_hudless.like[0]), static_cast<uint32_t>(g_hudless.like[1]), static_cast<unsigned long long>(g_hudless.like[2]),
				have_why[0] == 0 ? "taken" : "refused", have_why[0], step_name[step], format_taken ? "passed" : "failed");
		}
	}
	g_said_no_hud = !left && g_said_hud;
	g_said_hud = left || (g_said_hud && !g_said_no_hud);

	// The buffer's picture into ours, warped, and back into the buffer.
	D3D12_RESOURCE_BARRIER barriers[2] = {};
	if (bgra)
	{
		// (A BGRA buffer is read into our RGBA picture by the bridge's compute pass, its texels as they are.)
		back_to_colour(list, g_back_bridge.views[slot & 3].Get(), g_colour.Get(), back, desc.Width, desc.Height, D3D12_RESOURCE_STATE_PRESENT);
		barriers[0] = transition(g_output.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, barriers);
	}
	else
	{
		barriers[0] = transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
		barriers[1] = transition(g_colour.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST);
		list->ResourceBarrier(2, barriers);
		list->CopyResource(g_colour.Get(), back);
		barriers[0] = transition(g_colour.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST);
		barriers[1] = transition(g_output.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(2, barriers);
	}
	// (A measurement of how far the view turned since the last frame, from the picture just copied: see cal_capture.
	// The guessed focal length in pixels is half the picture's height in focal units: clip[5] is 1 / tan(vfov / 2).)
	const int cal_slot = generic && !frozen && !testing && !looking ?
		cal_capture(list, g_colour.Get(), static_cast<uint32_t>(desc.Width), desc.Height, cal_base, 0.5f * static_cast<float>(desc.Height) * clip_drawn[5], index, now) : -1;
	// Holding the HUD still without the game's help: the pixels that stayed while the view turned are marked, and
	// the warp leaves the game's own pixels there and never samples them (see hold_hud_frame). It waits for
	// auto-calibration to settle; it runs with or without extra frames, and the layer carries the mask
	// (Taken::hold_mask).
	ID3D12Resource *hold_mask = nullptr;
	const bool hold_on = !HOLD_HUD_TEST_PARKED && !left && generic && !frozen && !testing && fg < 2 && cal_trusted() &&
		g_hold_hud.load(std::memory_order_relaxed) && !g_warp.ngx_in_use() &&
		hold_hud_frame(list, own, raw_step, static_cast<uint32_t>(desc.Width), desc.Height, written, now, &hold_mask);
	// What the camera holds (the gun, the arms) is left where it is: NVIDIA's mask, filled from the depth.
	const float gun = g_gun_metres.load(std::memory_order_relaxed);
	if (depth != nullptr && gun_mask_wanted(generic, frame.profile.mode, frozen, gun, frame.view_to_clip) &&
		work_out_mask(list, own, depth.Get(), frame.view_to_clip[10] + frame.view_to_clip[14] / gun, frame.depth_inverted))
	{
		in.noWarpMask = g_mask.Get();
		in.maskWidth = in.depthWidth;
		in.maskHeight = in.depthHeight;
		g_stats.masked++;
	}
	// (Whether the picture to warp is the one made for the stretched case, see work_out_stretched: the dump of that
	// case is taken of it.)
	bool full_scene_used = false;
	if (hud)
	{
		// (A picture without the HUD of another size than the frame: the cover and the picture to warp are made
		// from the gate at the small picture's size and the frame's own pixels, see work_out_stretched.)
		bool full_scene = false;
		// (The game's own HUD layer there too, and the picture without the HUD of another size: the layer's alpha
		// holds the HUD and the stretched picture itself is warped, as before; see work_out_stretched.)
		if (worked_out)
		{
			full_scene = stretched[0] && g_present_held[0] != nullptr &&
				work_out_stretched(list, own, g_colour.Get(), g_present_held[0], stretched_fmt[0], scene.Get(), in.width, in.height, nullptr);
			if (!full_scene)
				work_out_cover(list, own, g_colour.Get(), scene.Get(), in.width, in.height);
			static uint32_t said_stretched = 0;
			const uint32_t stretched_how = (stretched[0] ? 1u : 0u) | (full_scene ? 2u : 0u) | ((g_present_held[0] != nullptr ? g_present_held_state[0] : 0u) << 8);
			if (stretched[0] && said_stretched != stretched_how)
			{
				said_stretched = stretched_how;
				const D3D12_RESOURCE_DESC held_desc = g_present_held[0]->GetDesc();
				say("Frame Warp: the picture without the HUD (%llux%u) is another size than the frame (%ux%u): %s", held_desc.Width, held_desc.Height,
					in.width, in.height, full_scene ? "its cover is gated at its own size and the frame's own pixels are warped" : "its cover and picture are used as before");
			}
		}
		full_scene_used = full_scene;
		in.backbuffer = g_colour.Get();
		in.colour = full_scene ? g_scene_full.Get() : scene.Get();
		in.uiColorAlpha = worked_out ? g_cover.Get() : hud_layer.Get();
		g_stats.hud++;
		// (Under frame generation: what the HUD added to this frame and its cover, for the pictures made of the next.)
		// (The cover: worked out; or the game's own layer of this frame, kept as it is.)
		if (fg >= 2 && fg_hud_objects(written, desc.Width, desc.Height))
		{
			two_into_one(list, own, 5, g_apart_signature.Get(), g_apart_pipeline.Get(), g_colour.Get(), scene.Get(), g_fg_apart.Get(), in.width, in.height);
			if (worked_out)
				two_into_one(list, own, 8, g_cover_signature.Get(), g_cover_pipeline.Get(), g_colour.Get(), scene.Get(), g_fg_cover.Get(), in.width, in.height);
			g_fg_layer = worked_out ? nullptr : hud_layer;
			g_fg_apart_of = index;
		}
	}
	else if (swap)
	{
		three_into_one(list, own.views.Get(), 24, pq ? g_pq_scene_signature.Get() : g_swap_signature.Get(),
			pq ? g_pq_scene_pipeline.Get() : g_swap_pipeline.Get(), g_colour.Get(), near_scene.Get(), near_layer.Get(), g_fg_scene.Get(), in.width, in.height);
		in.backbuffer = g_colour.Get();
		in.colour = g_fg_scene.Get();
		in.uiColorAlpha = near_layer.Get();
		g_stats.hud++;
		if (!current_picture)
		{
			g_ui_made_own.fetch_add(1, std::memory_order_relaxed);
			g_fg.unhud++;
		}
	}
	else if (unhud)
	{
		two_into_one(list, own, 11, g_unhud_signature.Get(), g_unhud_pipeline.Get(), g_colour.Get(), g_fg_apart.Get(), g_fg_scene.Get(), in.width, in.height);
		in.backbuffer = g_colour.Get();
		in.colour = g_fg_scene.Get();
		in.uiColorAlpha = g_fg_layer != nullptr ? g_fg_layer.Get() : g_fg_cover.Get();
		(g_fg_layer != nullptr ? g_ui_made_own : g_ui_made_worked).fetch_add(1, std::memory_order_relaxed);
		g_stats.hud++;
		g_fg.unhud++;
	}
	if (hold_on)
	{
		// The warp takes the game's own frame as both the scene and the picture with the HUD, the mark as the HUD's
		// alpha, and is told the picture still holds the HUD's own pixels where the mark is set (see hold_hud_frame).
		in.backbuffer = g_colour.Get();
		in.uiColorAlpha = hold_mask;
		in.hudInColour = true;
		g_stats.hud++;
	}
	if (pq && (hud || swap) && !worked_out)
	{
		static bool said = false;
		if (!said)
			say("Frame Warp: HDR10 PQ game picture and HUD-free scene, fractional HUD alpha passed to Latewarp");
		said = true;
	}
	// A look at the warp itself. Frozen: the kept pictures are warped in place of this frame's; or, at the present
	// the frame is frozen at, this frame's pictures are kept.
	if (frozen)
	{
		in.colour = g_frozen.picture.Get();
		in.backbuffer = g_frozen.shown.Get();
		in.uiColorAlpha = g_frozen.cover.Get();
		in.depth = g_frozen.depth.Get();
		in.depthWidth = g_frozen.depth_size[0];
		in.depthHeight = g_frozen.depth_size[1];
		in.depthInverted = g_frozen.depth_inverted;
		in.noWarpMask = g_frozen.mask.Get();
		in.maskWidth = g_frozen.mask_size[0];
		in.maskHeight = g_frozen.mask_size[1];
	}
	else if (want_frozen)
	{
		g_frozen.picture = kept(list, in.colour);
		g_frozen.shown = kept(list, in.backbuffer);
		g_frozen.cover = kept(list, in.uiColorAlpha);
		g_frozen.depth = kept(list, in.depth);
		g_frozen.mask = kept(list, in.noWarpMask);
		// (What is let go of here was just copied into on this list: let go of once the card is done with it.)
		const auto let_go = [](ComPtr<ID3D12Resource> &old) {
			if (old == nullptr)
				return;
			EnterCriticalSection(&g_lock);
			g_retired.emplace_back(g_presents.load() + 600, std::move(old));
			LeaveCriticalSection(&g_lock);
			old.Reset();
		};
		if (g_frozen.shown == nullptr || g_frozen.cover == nullptr)
		{
			let_go(g_frozen.shown);
			let_go(g_frozen.cover);
		}
		g_frozen.axes = drawn;
		memcpy(g_frozen.view_to_clip, frame.view_to_clip, sizeof(g_frozen.view_to_clip));
		g_frozen.depth_size[0] = in.depthWidth;
		g_frozen.depth_size[1] = in.depthHeight;
		g_frozen.depth_inverted = in.depthInverted;
		g_frozen.mask_size[0] = g_frozen.mask != nullptr ? in.maskWidth : 0;
		g_frozen.mask_size[1] = g_frozen.mask != nullptr ? in.maskHeight : 0;
		g_frozen.has_pos = g_set_frame_camera != nullptr && frame.handed != 0 && g_place_score.load(std::memory_order_relaxed) >= PLACE_ON;
		memcpy(g_frozen.pos, frame.handed_pos, sizeof(g_frozen.pos));
		g_frozen.have = g_frozen.picture != nullptr && g_frozen.depth != nullptr;
		say("Frame Warp: the frame is frozen: %s (its HUD %s, the gun's mask %s, the camera's place %s)", g_frozen.have ? "kept" : "it could not be kept",
			g_frozen.shown != nullptr ? "kept" : "none", g_frozen.mask != nullptr ? "kept" : "none", g_frozen.has_pos ? "known" : "not known");
		if (!g_frozen.have)
		{
			// (Not tried again at every present.)
			for (ComPtr<ID3D12Resource> *old : {std::addressof(g_frozen.picture), std::addressof(g_frozen.shown), std::addressof(g_frozen.cover),
					 std::addressof(g_frozen.depth), std::addressof(g_frozen.mask)})
				let_go(*old);
			g_frozen = Frozen{};
			g_freeze.store(false);
		}
	}
	// Black where nothing was warped: the picture of places is warped in place of the frame (see CODES_SOURCE).
	ID3D12Resource *const picture = in.colour, *const shown = in.backbuffer, *const cover = in.uiColorAlpha;
	// (Places are told in 12 bits each way; the depth is read as one number a pixel.)
	const DXGI_FORMAT depth_format = in.depth != nullptr ? in.depth->GetDesc().Format : DXGI_FORMAT_UNKNOWN;
	const bool black = !testing && g_dump != 1 && g_black.load(std::memory_order_relaxed) && desc.Width <= 4096 && desc.Height <= 4096 &&
		(depth_format == DXGI_FORMAT_R32_FLOAT || depth_format == DXGI_FORMAT_R16_UNORM) && look_objects(written, desc.Width, desc.Height);
	if (black)
	{
		if (!g_codes_filled)
		{
			two_into_one(list, own, 14, g_codes_signature.Get(), g_codes_pipeline.Get(), g_look.Get(), g_look.Get(), g_codes.Get(), in.width, in.height);
			g_codes_filled = true;
		}
		in.colour = g_codes.Get();
		in.backbuffer = nullptr;
		in.uiColorAlpha = nullptr;
	}
	// (The fallback, while the turn per count is not trusted: the game's frame is left as it is rather than warped by
	// a guess, and the layer's extra frames wait for the same. The list still runs, so the pictures are taken for
	// cal_poll. A frozen frame or the menu's look is the user asking for the warp itself, and is not held back.)
	const bool withheld = untrusted && !testing && !frozen && !looking;
	if (withheld)
		g_stats.untold++;
	// (While the add-on's own layer covers the game's window, the game's own frame is not warped here: it is not seen,
	// and its pictures are warped on the layer.)
	const bool covered = !withheld && g_over_showing.load() && g_extra_fps.load() > 0 && g_dump != 1 && !testing;
	bool ran = false;
	if (!covered && !withheld)
	{
		std::lock_guard<std::mutex> hold(g_ngx_lock);
		ran = g_warp.evaluate(list, in);
	}
	const bool evaluated = ran || covered;
	const bool rebuilt = ran && black;
	barriers[0] = transition(g_output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ran && !rebuilt ? D3D12_RESOURCE_STATE_COPY_SOURCE : REST);
	// (A BGRA buffer is written by the bridge's graphics pass, from RENDER_TARGET, and only when the warp ran;
	// one of the picture's own format is copied into, from COPY_DEST, and put back as it is when it did not.)
	if (bgra)
	{
		if (ran)
			barriers[1] = transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
		list->ResourceBarrier(ran ? 2 : 1, barriers);
	}
	else
	{
		barriers[1] = transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, ran ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_PRESENT);
		list->ResourceBarrier(2, barriers);
	}
	bool dumped = false;
	if (ran)
	{
		if (rebuilt)
		{
			rebuild(list, own, in, picture, shown, cover);
			put_on_back(list, slot, g_look.Get(), back, desc.Width, desc.Height, bgra);
		}
		else
		{
			// (The edge the warp made up, smeared: see SMEAR_SOURCE. The cameras are the ones the card reads for the warp.)
			const float smear = g_smear.load(std::memory_order_relaxed);
			if (smear > 0.01f && !frozen && !testing && in.matrixBuffer == own.buffer.Get() && own.buffer != nullptr && smear_objects(written, desc.Width, desc.Height))
			{
				D3D12_RESOURCE_BARRIER turn_to = transition(g_output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
				list->ResourceBarrier(1, &turn_to);
				smear_edge(list, own, g_output.Get(), in.uiColorAlpha, in.width, in.height, in.depthInverted, smear);
				D3D12_RESOURCE_BARRIER both[2] = {transition(g_output.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE),
					transition(g_smeared.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE)};
				list->ResourceBarrier(2, both);
				put_on_back(list, slot, g_smeared.Get(), back, desc.Width, desc.Height, bgra);
				both[1] = transition(g_smeared.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
				list->ResourceBarrier(1, &both[1]);
				g_smears.fetch_add(1, std::memory_order_relaxed);
			}
			else
				put_on_back(list, slot, g_output.Get(), back, desc.Width, desc.Height, bgra);
		}
		// A look at this warp, if one is wanted (in the self-test: of its 300th).
		static bool looked = false;
		// (A stretched picture to show: the gate path with its full picture made, or a stretched picture with the
		// game's own HUD layer as the cover.)
		const bool stretched_look = full_scene_used || (hud && !worked_out && have[1] && (stretched[0] || stretched[1]));
		if (g_dump_stretched ? stretched_look && !frozen && !rebuilt && angle > 0.002 && g_dump == 1 :
			(g_dump_made ? swap || unhud : hud) && !frozen && !rebuilt && angle > 0.002 && (g_dump == 1 || (testing && g_selftest <= 300 && g_dump == 0 && !looked)))
		{
			// (The stretched case: the frame as the game made it, the picture without the HUD stretched into the
			// frame's size, the cover (worked out here, or the game's own HUD layer's alpha), the warped picture,
			// the picture the warp is given, the gate.)
			ID3D12Resource *const stretched_pictures[6] = {g_colour.Get(), scene.Get(), in.uiColorAlpha, g_output.Get(),
				full_scene_used ? g_scene_full.Get() : nullptr, full_scene_used ? g_cover_gate.Get() : nullptr};
			ID3D12Resource *const pictures[6] = {g_colour.Get(), in.colour, in.uiColorAlpha, g_output.Get(), depth.Get(), hud_layer.Get()};
			g_dump_projection[0] = frame.view_to_clip[10];
			g_dump_projection[1] = frame.view_to_clip[14];
			dumped = g_dump_stretched ? stretched_dump_record(list, stretched_pictures) : dump_record(list, pictures);
			if (!g_dump_stretched)
				looked = looked || testing;
			g_dump_angle = angle;
		}
		// (And a run of pictures, if one is wanted: begun at a warp that turns the picture.)
		// (In play: begun only while frame generation makes pictures and the HUD is being left where it is.)
		if (!rebuilt && g_burst_state == 1 && ((angle > 0.004 && (g_harness || (g_fg_size > 1 && left))) || !g_burst.empty()) && g_burst.size() < BURST_COUNT)
		{
			char note[240];
			snprintf(note, sizeof(note), "present %llu at %llu us: frame %u, picture %u of %u, %s%s%s; HUD %s; cover %s; warp %.4f degrees",
				static_cast<unsigned long long>(g_presents.load()), static_cast<unsigned long long>(now), static_cast<uint32_t>(index), g_fg_place + 1, g_fg_size,
				generated ? "made by frame generation" : "the game's own", beyond ? ", beyond the count" : "", unsure ? ", count not steady" : "",
				bare ? "laid on after the warp" : hud ? "left (own frame)" : swap ? "left (the game's frame put under it)" : unhud ? "left (taken off a made picture)" : "WARPED WITH THE PICTURE",
				!left ? "none" : hud ? (worked_out ? "worked out" : "the game's") : swap ? "the game's, of the newest frame" : g_fg_layer != nullptr ? "the game's, of the frame before" : "worked out, of the frame before",
				angle * 57.29577951308232);
			burst_record(list, g_colour.Get(), g_output.Get(), note);
		}
		barriers[0] = transition(rebuilt ? g_look.Get() : g_output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
		barriers[1] = transition(back, bgra ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
		list->ResourceBarrier(2, barriers);
	}
	if (FAILED(list->Close()))
	{
		g_stats.no_close++;
		const bool remade = remake_own_objects();
		if (remade)
			g_stats.remakes++;
		if (!g_said_close)
		{
			g_said_close = true;
			say("Frame Warp: no warp: the card list would not close (slot %u, %llu warps so far, the card %s); its own card objects were %s",
				static_cast<unsigned>(slot), static_cast<unsigned long long>(g_warps),
				g_fence != nullptr && g_fence->GetCompletedValue() >= g_sent ? "finished" : "not finished", remade ? "remade" : "not remade");
		}
		return;
	}
	g_list_open = false;
	ID3D12CommandList *lists[] = {g_list_inside};
	g_behind_sum += g_sent - std::min(g_sent, g_fence->GetCompletedValue());
	// The card tells when it gets to the warp, and waits there for the gate.
	const uint64_t gate = ++g_gates;
	g_gate_at_us[gate % 64] = now;
	g_sent++;
	g_sent_at_us[g_sent % 64] = now;
	g_sent_simulated_us[g_sent % 64] = 0;
	g_sent_kind[g_sent % 64] = 1;
	g_sent_slot[g_sent % 64] = slot;
	g_sent_gate[g_sent % 64] = gate;
	native_queue->Signal(g_fence.Get(), g_sent);
	native_queue->Wait(g_gate.Get(), gate);
	native_queue->ExecuteCommandLists(1, lists);
	g_sent++;
	g_sent_at_us[g_sent % 64] = now;
	g_sent_simulated_us[g_sent % 64] = frame.simulated_us;
	g_sent_kind[g_sent % 64] = evaluated ? 2 : 0;
	g_warp_report[g_sent % 64].store(ran && !testing ? selected_report : 0, std::memory_order_release);
	g_sent_slot[g_sent % 64] = slot;
	g_signalled = true;
	native_queue->Signal(g_fence.Get(), g_sent);
	if (cal_slot >= 0)
		cal_signalled(cal_slot, g_sent);  // (From here on the grid may be read back once the card has passed this.)
	g_warps++;
	own.sent = g_sent;
	if (dumped)
	{
		g_dump = 2;
		g_dump_sent = g_sent;
	}
	if (g_burst_state == 1 && g_burst.size() >= BURST_COUNT)
	{
		g_burst_state = 2;
		g_burst_sent = g_sent;
	}
	g_sent_known = g_sent;
	if (g_sent_event != nullptr)
		SetEvent(g_sent_event);
	if (evaluated && g_extra_fps.load(std::memory_order_relaxed) > 0)
	{
		// (For the add-on's own layer: this frame, to be warped there as often as is asked for.)
		Taken taken;
		taken.warp = true;
		taken.fallback = generic;
		taken.epoch = g_epoch.load();
		taken.at_us = now;
		taken.fence = g_fence;
		taken.ready = g_sent;
		taken.in = in;
		memcpy(taken.both, both, sizeof(both));
		memcpy(taken.rendered, rendered, sizeof(rendered));
		memcpy(taken.aimed, aimed, sizeof(aimed));
		memcpy(taken.view_to_clip, frame.view_to_clip, sizeof(taken.view_to_clip));
		EnterCriticalSection(&g_late_lock);
		copy_aim(taken.aim, own);
		LeaveCriticalSection(&g_late_lock);
		taken.colour = g_colour;
		taken.depth = depth;
		taken.hudless = hud ? scene : swap || unhud ? g_fg_scene : nullptr;
		taken.ui = hud ? (worked_out ? g_cover : hud_layer) : swap ? near_layer : unhud ? (g_fg_layer != nullptr ? g_fg_layer : g_fg_cover) : nullptr;
		taken.mask = in.noWarpMask != nullptr ? g_mask : nullptr;
		taken.hold_mask = hold_mask;
		taken.width = in.width;
		taken.height = in.height;
		taken.format = written;
		// (The extra layer's motion-aware gate: the copied vectors of this frame only, paired with the previous frame's
		// camera from the ring. Nothing is used when the plan says why not.)
		const MvPlan motion_plan = mv_plan(frame, before, index, motion_copy != nullptr, in.width, in.height);
		taken.frame_index = index;
		taken.game_us = g_fg_frame_us;
		taken.motion_reason = motion_plan.reason;
		if (motion_plan.reason == MV_OK)
		{
			taken.motion = motion_copy;
			taken.motion_decode = motion_plan.decode;
			taken.motion_flags = motion_plan.flags;
			taken.motion_size[0] = frame.mv_size[0];
			taken.motion_size[1] = frame.mv_size[1];
			taken.motion_invalid = motion_plan.invalid;
			memcpy(taken.motion_jitter, motion_plan.jitter, sizeof(taken.motion_jitter));
			memcpy(taken.motion_scale, frame.mv_scale, sizeof(taken.motion_scale));
			memcpy(taken.motion_rotation, motion_plan.rotation, sizeof(taken.motion_rotation));
			memcpy(taken.motion_proj, motion_plan.proj, sizeof(taken.motion_proj));
		}
		std::lock_guard<std::mutex> hold(g_taken_lock);
		g_queue_of_taken.push_back(std::move(taken));
		g_taken_now = true;
	}

	if (evaluated)
	{
		g_failures = 0;
		g_able_us.store(now, std::memory_order_relaxed);
		if (wait_next)
		{
			// (The cameras are the identity, for the gate: a next camera handed over before the card gets there is
			// what this present is for. Not counted as a warp.)
			g_stats.nxt_wait++;
		}
		else
		{
			g_stats.warped++;
			if (in.rotationOnly)
				g_stats.turn_only++;
			views::displayed[frame.profile.mode].fetch_add(1,std::memory_order_relaxed);
			if (ahead)
			{
				g_stats.led++;
				g_stats.lead_sum += between(frame.axes.fwd, turned(frame.axes, -lead[0], -lead[1]).fwd);
			}
			if (walking)
			{
				const double far_off = std::sqrt(moved[0] * moved[0] + moved[1] * moved[1] + moved[2] * moved[2]);
				g_stats.walked++;
				g_stats.walk_sum += far_off;
				g_stats.walk_most = std::max(g_stats.walk_most, far_off);
			}
			if (next_here)
			{
				g_stats.nxt++;
				g_stats.nxt_angle_sum += angle;
				g_stats.nxt_angle_most = std::max(g_stats.nxt_angle_most, angle);
			}
			g_stats.angle_sum += angle;
			g_stats.angle_most = std::max(g_stats.angle_most, angle);
			g_stats.age_sum_ms += (now - frame.simulated_us) / 1e3;
			if (!g_said_first)
				say("Frame Warp: the first frame warped: %ux%u format %u, depth %ux%u%s, by %.3f degrees", in.width, in.height,
					static_cast<uint32_t>(desc.Format), in.depthWidth, in.depthHeight, in.depthInverted ? " inverted" : "", angle * 57.29577951308232);
			g_said_first = true;
			row("warp,%u,%.6f,%.6f,%.0f,%.0f,%.2f", index, turn[0], turn[1], counts[0], counts[1], (now - frame.simulated_us) / 1e3);
		}
	}
	else
	{
		g_stats.failed++;
		if (++g_failures >= 30 && !g_gave_up.exchange(true))
			say("Frame Warp: 30 evaluations failed in a row (%s); the game's frames are shown as they are for the rest of the run", g_warp.status().c_str());
	}
}

// --- The HUD, laid on last: at the present ---------------------------------------

static ComPtr<ID3D12GraphicsCommandList> g_bare_list;
static ComPtr<ID3D12CommandAllocator> g_bare_allocator[8];
static ComPtr<ID3D12DescriptorHeap> g_bare_views[8];
static uint64_t g_bare_sent_of[8] = {}, g_bare_sent = 0, g_bare_lists = 0;
static ComPtr<ID3D12Fence> g_bare_fence;
static HANDLE g_bare_done = nullptr;
static ComPtr<ID3D12Resource> g_bare_in, g_bare_out;
static uint64_t g_bare_like[3] = {};
static bool g_bare_failed = false;

// What it takes to lay the HUD on a picture of this size. (At the present.)
static bool bare_objects(const D3D12_RESOURCE_DESC &desc, DXGI_FORMAT written)
{
	if (g_bare_failed || !own_objects() || !pass_objects())
		return false;
	ID3D12Device *device = g_list_device.Get();
	if (g_bare_list == nullptr)
	{
		g_bare_failed = true;
		g_bare_done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (g_bare_done == nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_bare_fence))))
			return false;
		for (int i = 0; i < 8; i++)
		{
			D3D12_DESCRIPTOR_HEAP_DESC heap = {};
			heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap.NumDescriptors = 4;
			heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_bare_allocator[i]))) ||
				FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_bare_views[i]))))
				return false;
		}
		ComPtr<ID3D12GraphicsCommandList> list;
		t_making_bare = true;
		const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_bare_allocator[0].Get(), nullptr, IID_PPV_ARGS(&list));
		t_making_bare = false;
		if (FAILED(made))
			return false;
		list->Close();
		if (g_bare_inside == nullptr)
			g_bare_inside = list.Get();
		g_bare_list = list;
		g_bare_failed = false;
	}
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(written)};
	if (memcmp(like, g_bare_like, sizeof(like)) != 0 || g_bare_in == nullptr || g_bare_out == nullptr)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_bare_in), std::addressof(g_bare_out)})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load() + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_bare_in = texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_NONE);
		g_bare_out = texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_bare_like, like, sizeof(like));
	}
	return g_bare_in != nullptr && g_bare_out != nullptr;
}

// At each present, after the warp: whether the game is to show its frames without the HUD from here on, and the HUD
// laid on this picture if it has none in it.
static void hud_last(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain)
{
	if (queue == nullptr || swapchain->get_device()->get_api() != reshade::api::device_api::d3d12)
		return;
	ID3D12Resource *back = reinterpret_cast<ID3D12Resource *>(swapchain->get_current_back_buffer().handle);
	ID3D12CommandQueue *native_queue = reinterpret_cast<ID3D12CommandQueue *>(queue->get_native());
	if (back == nullptr || native_queue == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = back->GetDesc();
	const DXGI_FORMAT written = hud_format(desc.Format);
	const int fg = g_dlssg_asked.load() != 0 ? g_fg_test.load(std::memory_order_relaxed) : 0;
	const bool asked = g_on.load() && !g_gave_up.load() && !g_bare_off.load(std::memory_order_relaxed) && written == DXGI_FORMAT_R8G8B8A8_UNORM &&
		g_ui_native.load(std::memory_order_relaxed) && (fg >= 2 || g_bare_test.load(std::memory_order_relaxed));
	const uint32_t index = g_presenting.load(std::memory_order_relaxed);
	ComPtr<ID3D12Resource> layer, scene;
	const bool bare = bare_picture(index, &layer, &scene);
	if (!asked && !bare)
	{
		g_bare_wanted.store(false, std::memory_order_relaxed);
		return;
	}
	const bool able = written != DXGI_FORMAT_UNKNOWN && bare_objects(desc, written);
	if (g_bare_wanted.exchange(asked && able) != (asked && able))
		say("Frame Warp: the HUD is %s", asked && able ? "laid on last: the game shows its frames without it, and frame generation and the warp work under it" :
			"the game's to show again");
	static uint64_t said_us = 0;
	const uint64_t now = now_us();
	if (now - said_us > 5000000)
	{
		said_us = now;
		say("Frame Warp HUD last: the game showed %llu frames without the HUD; it was laid on %llu pictures after the warp, and not on %llu that had none",
			static_cast<unsigned long long>(g_bare_frames.exchange(0)), static_cast<unsigned long long>(g_bare_laid.exchange(0)),
			static_cast<unsigned long long>(g_bare_missed.exchange(0)));
	}
	if (!bare)
		return;
	const auto fits = [&desc](ID3D12Resource *one) {
		if (one == nullptr)
			return false;
		const D3D12_RESOURCE_DESC its = one->GetDesc();
		return its.Width == desc.Width && its.Height == desc.Height;
	};
	if (!able || !fits(layer.Get()) || !fits(scene.Get()) || g_bare_nolay.load(std::memory_order_relaxed))
	{
		g_bare_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	const int slot = static_cast<int>(g_bare_lists++ % 8);
	if (g_bare_fence->GetCompletedValue() < g_bare_sent_of[slot] && SUCCEEDED(g_bare_fence->SetEventOnCompletion(g_bare_sent_of[slot], g_bare_done)))
		WaitForSingleObject(g_bare_done, 2000);
	if (FAILED(g_bare_allocator[slot]->Reset()) || FAILED(g_bare_list->Reset(g_bare_allocator[slot].Get(), nullptr)))
	{
		g_bare_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	ID3D12GraphicsCommandList *list = g_bare_list.Get();
	D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_bare_in.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, barriers);
	list->CopyResource(g_bare_in.Get(), back);
	barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
	barriers[1] = transition(g_bare_in.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST);
	list->ResourceBarrier(2, barriers);
	three_into_one(list, g_bare_views[slot].Get(), 0, g_last_signature.Get(), g_last_pipeline.Get(), g_bare_in.Get(), layer.Get(), scene.Get(), g_bare_out.Get(),
		static_cast<uint32_t>(desc.Width), desc.Height);
	D3D12_RESOURCE_BARRIER out = transition(g_bare_out.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &out);
	list->CopyResource(back, g_bare_out.Get());
	barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	barriers[1] = transition(g_bare_out.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
	list->ResourceBarrier(2, barriers);
	if (FAILED(list->Close()))
	{
		g_bare_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	ID3D12CommandList *lists[] = {g_bare_inside};
	native_queue->ExecuteCommandLists(1, lists);
	g_bare_sent_of[slot] = ++g_bare_sent;
	native_queue->Signal(g_bare_fence.Get(), g_bare_sent);
	g_bare_laid.fetch_add(1, std::memory_order_relaxed);
}

// --- The HUD experiment: at the present ---------------------------------------------------------

static const char HUD_DEBUG_SOURCE[] = R"(
cbuffer Params : register(b0)
{
	float DiffThreshold;
	float Mode;
};
Texture2D<float4> Hudless : register(t0);
Texture2D<float4> PresentCopy : register(t1);
RWTexture2D<float4> Out : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 at : SV_DispatchThreadID)
{
	uint width, height;
	Out.GetDimensions(width, height);
	if (at.x >= width || at.y >= height)
		return;
	float4 present = PresentCopy.Load(int3(at.xy, 0));
	float4 hudless = Hudless.Load(int3(at.xy, 0));
	if (Mode > 0.5)
	{
		Out[at.xy] = float4(hudless.rgb, present.a);
		return;
	}
	float3 diff = abs(hudless.rgb - present.rgb);
	float delta = max(max(diff.r, diff.g), diff.b);
	float uiMask = smoothstep(DiffThreshold, DiffThreshold * 2.0, delta);
	float3 tinted = lerp(present.rgb, float3(0.1, 1.0, 0.2), uiMask * 0.4);
	Out[at.xy] = float4(tinted, present.a);
}
)";

static ComPtr<ID3D12GraphicsCommandList> g_hud_list;
static ComPtr<ID3D12CommandAllocator> g_hud_allocator[4];
static ComPtr<ID3D12DescriptorHeap> g_hud_views[4];
static uint64_t g_hud_sent_of[4] = {}, g_hud_sent = 0, g_hud_dbg_lists = 0;
static ComPtr<ID3D12Fence> g_hud_fence;
static HANDLE g_hud_done = nullptr;
static ComPtr<ID3D12Resource> g_hud_in, g_hud_cand_copy, g_hud_out;
static uint64_t g_hud_like[3] = {};
static bool g_hud_failed = false;
static ComPtr<ID3D12RootSignature> g_hud_signature;
static ComPtr<ID3D12PipelineState> g_hud_pipeline;

// What the experiment needs for pictures of this size: its own list (a few in turn), the pass and
// three textures of ours (the picture shown, the picture without the HUD, the result).
static bool hud_objects(const D3D12_RESOURCE_DESC &desc)
{
	if (g_hud_failed)
		return false;
	ID3D12Device *const device = g_device;
	if (device == nullptr)
		return false;
	if (g_list_device == nullptr)
		g_list_device = device;
	if (g_hud_list == nullptr)
	{
		g_hud_failed = true;
		if (!one_pass(HUD_DEBUG_SOURCE, sizeof(HUD_DEBUG_SOURCE) - 1, "HUD debug", 2, true, g_hud_signature, g_hud_pipeline))
			return false;
		g_hud_done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (g_hud_done == nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_hud_fence))))
			return false;
		for (int i = 0; i < 4; i++)
		{
			D3D12_DESCRIPTOR_HEAP_DESC heap = {};
			heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap.NumDescriptors = 3;
			heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_hud_allocator[i]))) ||
				FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_hud_views[i]))))
				return false;
		}
		if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_hud_allocator[0].Get(), nullptr, IID_PPV_ARGS(&g_hud_list))))
			return false;
		g_hud_list->Close();
	}
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(desc.Format)};
	if (memcmp(like, g_hud_like, sizeof(like)) != 0 || g_hud_in == nullptr || g_hud_cand_copy == nullptr || g_hud_out == nullptr)
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_hud_in), std::addressof(g_hud_cand_copy), std::addressof(g_hud_out)})
			if (*old != nullptr)
				g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(*old));
		LeaveCriticalSection(&g_lock);
		g_hud_in = texture(desc.Format, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_NONE);
		// (The candidate's copy is read as plain R8G8B8A8 like the back buffer; an sRGB target copies in as it is.)
		g_hud_cand_copy = texture(DXGI_FORMAT_R8G8B8A8_UNORM, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_NONE);
		g_hud_out = texture(desc.Format, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_hud_like, like, sizeof(like));
	}
	g_hud_failed = false;
	return g_hud_in != nullptr && g_hud_cand_copy != nullptr && g_hud_out != nullptr;
}

// (One of the HUD experiment's pictures, as the card wrote it, into a BMP next to the add-on.)
static bool hud_save_bmp(const wchar_t *name, const uint8_t *bytes, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &print)
{
	const uint32_t width = print.Footprint.Width, height = print.Footprint.Height, pitch = print.Footprint.RowPitch;
	// (The game's own pictures are often R8G8B8A8_TYPELESS: their bytes are the same as UNORM's.)
	if (bytes == nullptr || width == 0 || height == 0 ||
		(print.Footprint.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && print.Footprint.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
			print.Footprint.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
		return false;
	FILE *const file = _wfsopen(beside(name).c_str(), L"wb", _SH_DENYWR);
	if (file == nullptr)
		return false;
	BITMAPFILEHEADER head = {};
	BITMAPINFOHEADER info = {};
	head.bfType = 0x4D42;
	head.bfOffBits = sizeof(head) + sizeof(info);
	head.bfSize = head.bfOffBits + width * height * 3;
	info.biSize = sizeof(info);
	info.biWidth = static_cast<LONG>(width);
	info.biHeight = -static_cast<LONG>(height);
	info.biPlanes = 1;
	info.biBitCount = 24;
	fwrite(&head, sizeof(head), 1, file);
	fwrite(&info, sizeof(info), 1, file);
	std::vector<uint8_t> line((width * 3 + 3) & ~3u);
	for (uint32_t y = 0; y < height; y++)
	{
		const uint8_t *from = bytes + print.Offset + static_cast<size_t>(y) * pitch;
		for (uint32_t x = 0; x < width; x++)
		{
			line[x * 3 + 0] = from[x * 4 + 2];
			line[x * 3 + 1] = from[x * 4 + 1];
			line[x * 3 + 2] = from[x * 4 + 0];
		}
		fwrite(line.data(), 1, line.size(), file);
	}
	fclose(file);
	return true;
}

// At the present, before the warp: the picture about to be shown is tinted green where it differs
// from the copy of the candidate (the picture without the HUD), or that copy itself is shown (the
// view setting). The result goes back into the back buffer before the warp takes it, so the tint
// (or the picture without the HUD) is warped together with the frame and stays on the HUD's pixels.
// (Comparing after the warp compared the warped picture with the unwarped one: every moved edge
// counted as HUD.)
static void hud_debug_present(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain)
{
	if ((!hud_debug_wanted() && g_hud_save.load(std::memory_order_relaxed) != 1) || queue == nullptr || swapchain == nullptr)
		return;
	const uint64_t now = now_us();
	// (Only when the game does not hand its frames to Streamline: the Streamline path's HUD is not touched.)
	const uint64_t last_sl = g_last_sl_camera_us.load(std::memory_order_relaxed);
	if (last_sl != 0 && now - last_sl <= 2000000)
		return;
	reshade::api::device *const rdev = swapchain->get_device();
	if (rdev == nullptr || rdev->get_api() != reshade::api::device_api::d3d12)
		return;
	ID3D12Resource *const back = reinterpret_cast<ID3D12Resource *>(swapchain->get_current_back_buffer().handle);
	ID3D12CommandQueue *const native_queue = reinterpret_cast<ID3D12CommandQueue *>(queue->get_native());
	ID3D12Device *const device = reinterpret_cast<ID3D12Device *>(rdev->get_native());
	if (back == nullptr || native_queue == nullptr || device == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = back->GetDesc();
	if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
		return;
	if (g_device == nullptr)
		g_device = device;
	EnterCriticalSection(&g_lock);
	if (g_game_device == nullptr)
		g_game_device = device;
	LeaveCriticalSection(&g_lock);
	const uint32_t backs = std::min<uint32_t>(swapchain->get_back_buffer_count(), 16);
	EnterCriticalSection(&g_lock);
	g_hud_back_count = backs;
	for (uint32_t i = 0; i < backs; i++)
		g_hud_backs[i] = swapchain->get_back_buffer(i).handle;
	// (Candidates drawn into since the last few presents, newest first (by the order they were bound in:
	// binds within one frame share the present count), the swap chain's buffers left out.)
	struct Fresh
	{
		int index;
		uint64_t serial, handle;
	};
	Fresh fresh[HUD_CANDS];
	int fresh_count = 0;
	const uint64_t present_now = g_presents.load(std::memory_order_relaxed);
	for (int c = 0; c < HUD_CANDS; c++)
	{
		const HudCand &one = g_hud_cands[c];
		if (one.handle == 0 || one.resource == nullptr || one.bound + 3 < present_now)
			continue;
		bool is_back = false;
		for (uint32_t i = 0; i < g_hud_back_count; i++)
			if (g_hud_backs[i] == one.handle)
				is_back = true;
		if (!is_back)
			fresh[fresh_count++] = {c, one.serial, one.handle};
	}
	std::sort(fresh, fresh + fresh_count, [](const Fresh &a, const Fresh &b) { return a.serial != b.serial ? a.serial > b.serial : a.handle > b.handle; });
	const int pick = std::clamp(g_hud_pick.load(std::memory_order_relaxed), 0, HUD_CANDS - 1);
	HudCand chosen;
	const bool have = pick < fresh_count && g_hud_cands[fresh[pick].index].state_known;
	if (have)
		chosen = g_hud_cands[fresh[pick].index];
	// (What each fresh candidate is, for the log: number, handle, format, state and how many presents
	// ago it was last drawn into. "state -1" means its state was never seen.)
	char notes[HUD_CANDS * 48] = {};
	const bool tell = now - g_hud_told_us > 5000000;
	if (tell)
	{
		g_hud_told_us = now;
		size_t used = 0;
		for (int f = 0; f < fresh_count && f < 8; f++)
		{
			const HudCand &one = g_hud_cands[fresh[f].index];
			const int wrote = snprintf(notes + used, sizeof(notes) - used, "%s%d: %llX fmt %d state %d age %llu", f == 0 ? "" : ", ", f,
				static_cast<unsigned long long>(one.handle & 0xFFFFFF), static_cast<int>(one.format),
				one.state_known ? static_cast<int>(one.state) : -1, static_cast<unsigned long long>(present_now - one.bound));
			if (wrote > 0 && static_cast<size_t>(wrote) < sizeof(notes) - used)
				used += static_cast<size_t>(wrote);
		}
	}
	LeaveCriticalSection(&g_lock);
	if (tell)
		say("Frame Warp HUD experiment: %llu candidates seen, %llu frames tinted, %llu presents without one (%d to choose from now; pick %d; the one used: %s; %s)",
			static_cast<unsigned long long>(g_hud_seen.load(std::memory_order_relaxed)), static_cast<unsigned long long>(g_hud_drawn.load(std::memory_order_relaxed)),
			static_cast<unsigned long long>(g_hud_missed.load(std::memory_order_relaxed)), fresh_count, pick,
			have ? "its state was seen" : "none", notes);
	if (!have || !hud_objects(desc))
	{
		g_hud_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	const D3D12_RESOURCE_STATES before = static_cast<D3D12_RESOURCE_STATES>(chosen.state);
	const bool already = (chosen.state & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	const int slot = static_cast<int>(g_hud_dbg_lists++ % 4);
	if (g_hud_fence->GetCompletedValue() < g_hud_sent_of[slot] && SUCCEEDED(g_hud_fence->SetEventOnCompletion(g_hud_sent_of[slot], g_hud_done)))
		WaitForSingleObject(g_hud_done, 2000);
	if (FAILED(g_hud_allocator[slot]->Reset()) || FAILED(g_hud_list->Reset(g_hud_allocator[slot].Get(), nullptr)))
		return;
	ID3D12GraphicsCommandList *const list = g_hud_list.Get();
	// (The picture shown into ours.)
	D3D12_RESOURCE_BARRIER to[2] = {transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_hud_in.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, to);
	list->CopyResource(g_hud_in.Get(), back);
	// (The candidate into ours, then back to the state the game left it in.)
	D3D12_RESOURCE_BARRIER cand[2] = {transition(chosen.resource.Get(), before, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_hud_cand_copy.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(already ? 1 : 2, already ? &cand[1] : cand);
	list->CopyResource(g_hud_cand_copy.Get(), chosen.resource.Get());
	D3D12_RESOURCE_BARRIER undone[3] = {transition(g_hud_in.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST),
		transition(g_hud_cand_copy.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST),
		transition(chosen.resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, before)};
	list->ResourceBarrier(already ? 2 : 3, undone);
	// (The compare: the candidate is t0, the picture shown t1, the result u0.)
	ID3D12Device *const maker = g_list_device.Get();
	const uint32_t step = maker->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = g_hud_views[slot]->GetCPUDescriptorHandleForHeapStart();
	maker->CreateShaderResourceView(g_hud_cand_copy.Get(), nullptr, at);
	at.ptr += step;
	maker->CreateShaderResourceView(g_hud_in.Get(), nullptr, at);
	at.ptr += step;
	maker->CreateUnorderedAccessView(g_hud_out.Get(), nullptr, nullptr, at);
	ID3D12DescriptorHeap *const heaps[] = {g_hud_views[slot].Get()};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_hud_signature.Get());
	list->SetPipelineState(g_hud_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, g_hud_views[slot]->GetGPUDescriptorHandleForHeapStart());
	const float how[2] = {std::clamp(g_hud_threshold.load(std::memory_order_relaxed), 0.0005f, 1.0f),
		g_hud_view.load(std::memory_order_relaxed) != 0 ? 1.0f : 0.0f};
	list->SetComputeRoot32BitConstants(1, 2, how, 0);
	D3D12_RESOURCE_BARRIER out = transition(g_hud_out.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &out);
	list->Dispatch(static_cast<uint32_t>((desc.Width + 7) / 8), static_cast<uint32_t>((desc.Height + 7) / 8), 1);
	// (The result into the back buffer, which goes back as it was found.)
	D3D12_RESOURCE_BARRIER two[2] = {transition(g_hud_out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, two);
	list->CopyResource(back, g_hud_out.Get());
	D3D12_RESOURCE_BARRIER last[2] = {transition(back, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
		transition(g_hud_out.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST)};
	list->ResourceBarrier(2, last);
	// (The pictures for checking, if the menu's button was pressed: the frame as it is shown, and every picture it
	// could be compared with, copied into memory the processor reads; written next to the add-on once the card is done.)
	const bool save = g_hud_save.load(std::memory_order_relaxed) == 1;
	const int save_count = save ? std::min(fresh_count, HUD_CANDS - 1) : 0;
	struct SavedOne
	{
		ComPtr<ID3D12Resource> buffer;
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT print = {};
	};
	SavedOne saved[HUD_CANDS + 1];
	bool saved_copied[HUD_CANDS + 1] = {}, saved_ready = false;
	if (save)
	{
		ID3D12Resource *sources[HUD_CANDS + 1] = {};
		sources[0] = g_hud_in.Get();
		for (int f = 0; f < save_count; f++)
			sources[1 + f] = g_hud_cands[fresh[f].index].resource.Get();
		saved_ready = true;
		for (int f = 0; f <= save_count && saved_ready; f++)
		{
			const D3D12_RESOURCE_DESC picture = sources[f]->GetDesc();
			uint64_t bytes = 0;
			g_device->GetCopyableFootprints(&picture, 0, 1, 0, &saved[f].print, nullptr, nullptr, &bytes);
			D3D12_HEAP_PROPERTIES heap = {};
			heap.Type = D3D12_HEAP_TYPE_READBACK;
			D3D12_RESOURCE_DESC buffer = {};
			buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			buffer.Width = bytes;
			buffer.Height = 1;
			buffer.DepthOrArraySize = 1;
			buffer.MipLevels = 1;
			buffer.SampleDesc.Count = 1;
			buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
					IID_PPV_ARGS(&saved[f].buffer))))
				saved_ready = false;
		}
		if (saved_ready)
		{
			const auto keep = [&](ID3D12Resource *const source, int f, D3D12_RESOURCE_STATES was) {
				D3D12_TEXTURE_COPY_LOCATION from = {}, into = {};
				from.pResource = source;
				from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
				into.pResource = saved[f].buffer.Get();
				into.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
				into.PlacedFootprint = saved[f].print;
				D3D12_RESOURCE_BARRIER to = transition(source, was, D3D12_RESOURCE_STATE_COPY_SOURCE);
				list->ResourceBarrier(1, &to);
				list->CopyTextureRegion(&into, 0, 0, 0, &from, nullptr);
				D3D12_RESOURCE_BARRIER undone = transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, was);
				list->ResourceBarrier(1, &undone);
				saved_copied[f] = true;
			};
			keep(sources[0], 0, REST);
			for (int f = 0; f < save_count; f++)
				if (g_hud_cands[fresh[f].index].state_known)
					keep(sources[1 + f], 1 + f, static_cast<D3D12_RESOURCE_STATES>(g_hud_cands[fresh[f].index].state));
		}
	}
	if (FAILED(list->Close()))
		return;
	ID3D12CommandList *const lists[] = {list};
	native_queue->ExecuteCommandLists(1, lists);
	g_hud_sent_of[slot] = ++g_hud_sent;
	native_queue->Signal(g_hud_fence.Get(), g_hud_sent);
	g_hud_drawn.fetch_add(1, std::memory_order_relaxed);
	if (save)
	{
		if (!saved_ready)
		{
			g_hud_save.store(0, std::memory_order_relaxed);
			say("Frame Warp HUD experiment: the pictures could not be saved (no memory for them, or none of the game's to compare with)");
		}
		else
		{
			if (g_hud_fence->SetEventOnCompletion(g_hud_sent, g_hud_done) == S_OK)
				WaitForSingleObject(g_hud_done, 4000);
			int written = 0;
			// (What became of each picture that was not written, for the log: not copied, no memory to read it
			// into, Map failed, or the BMP could not be written, with its format and size.)
			char why[(HUD_CANDS + 1) * 40] = {};
			size_t why_used = 0;
			const auto note = [&](const char *what, int f) {
				if (why_used + 40 < sizeof(why))
					why_used += snprintf(why + why_used, sizeof(why) - why_used, " %d:%s", f, what);
			};
			for (int f = 0; f <= save_count; f++)
			{
				void *map = nullptr;
				if (!saved_copied[f])
				{
					note("not copied", f);
					continue;
				}
				if (saved[f].buffer == nullptr)
				{
					note("no buffer", f);
					continue;
				}
				const HRESULT mapped = saved[f].buffer->Map(0, nullptr, &map);
				if (FAILED(mapped) || map == nullptr)
				{
					char what[28];
					snprintf(what, sizeof(what), "map %08X", static_cast<unsigned>(mapped));
					note(what, f);
					continue;
				}
				wchar_t name[48];
				if (f == 0)
					wcscpy_s(name, L"framewarp-hud-present.bmp");
				else
					swprintf_s(name, L"framewarp-hud-%d.bmp", f - 1);
				if (hud_save_bmp(name, static_cast<const uint8_t *>(map), saved[f].print))
					written++;
				else
				{
					char what[36];
					snprintf(what, sizeof(what), "not written fmt %u %ux%u", static_cast<unsigned>(saved[f].print.Footprint.Format),
						saved[f].print.Footprint.Width, saved[f].print.Footprint.Height);
					note(what, f);
				}
				saved[f].buffer->Unmap(0, nullptr);
			}
			g_hud_save.store(0, std::memory_order_relaxed);
			say("Frame Warp HUD experiment: %d pictures written next to the add-on (framewarp-hud-present.bmp is the frame as it is shown; framewarp-hud-0.bmp is the picture drawn into last, then the ones before it in the order they were drawn into); the one compared is number %d; of %d asked for:%s",
				written, pick, save_count + 1, why_used != 0 ? why : " all written");
		}
	}
}

// --- A look at how the game presents ---------------------------------------------

// With a file framewarp-presents.on next to the add-on when the game starts:
// for 240 presents, once frames are being warped, every use of the swap
// chain and of its buffers is noted (when, on which thread, from where) and
// written to framewarp-presents.csv. Nothing is changed by it. It is what
// showing frames of the add-on's own between the game's has to be built on.
struct Seen
{
	uint64_t at_us = 0, a = 0, b = 0;
	uint32_t thread = 0;
	uint8_t kind = 0, inside = 0;
	void *stack[6] = {};
};
static const uint32_t SEEN = 32768;
static Seen *g_seen = nullptr;
static std::atomic<uint32_t> g_seen_count{0};
static std::atomic<int> g_looking{0}; // 0: not, 1: looking, 2: done
static bool g_look_wanted = false;
static int g_look_presents = 0;
static uint64_t g_look_buffers[16] = {};
static uint32_t g_look_buffer_count = 0;
static thread_local bool t_presenting = false;
static std::mutex g_touched_lock;
static std::vector<void *> g_touched;
static void **g_chain_table = nullptr;
static void *g_chain_real[4] = {};
static const char *const SEEN_NAMES[] = {"present (ReShade's event)", "GetCurrentBackBufferIndex", "GetBuffer", "barrier on a back buffer", "back buffer bound as target",
	"copy to a back buffer", "list that used a back buffer executed", "Present called", "present finished", "Present1 called", "copy from a back buffer"};

static void seen(uint8_t kind, uint64_t a = 0, uint64_t b = 0)
{
	if (g_looking.load(std::memory_order_relaxed) != 1)
		return;
	const uint32_t n = g_seen_count.fetch_add(1);
	if (n >= SEEN)
		return;
	Seen &one = g_seen[n];
	one.at_us = now_us();
	one.a = a;
	one.b = b;
	one.thread = GetCurrentThreadId();
	one.kind = kind;
	one.inside = t_presenting ? 1 : 0;
	RtlCaptureStackBackTrace(2, 6, one.stack, nullptr);
}
static bool is_back(reshade::api::resource resource)
{
	for (uint32_t i = 0; i < g_look_buffer_count; i++)
		if (g_look_buffers[i] == resource.handle)
			return resource.handle != 0;
	return false;
}
static void touched(void *list)
{
	std::lock_guard<std::mutex> lock(g_touched_lock);
	if (std::find(g_touched.begin(), g_touched.end(), list) == g_touched.end())
		g_touched.push_back(list);
}
static void look_barrier(reshade::api::command_list *list, uint32_t count, const reshade::api::resource *resources, const reshade::api::resource_usage *,
	const reshade::api::resource_usage *after)
{
	if (g_looking.load(std::memory_order_relaxed) != 1)
		return;
	for (uint32_t i = 0; i < count; i++)
		if (is_back(resources[i]))
		{
			seen(3, reinterpret_cast<uint64_t>(list), static_cast<uint64_t>(after[i]));
			touched(list);
		}
}
static void look_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets, reshade::api::resource_view)
{
	if (g_looking.load(std::memory_order_relaxed) != 1)
		return;
	for (uint32_t i = 0; i < count; i++)
		if (targets[i].handle != 0 && is_back(list->get_device()->get_resource_from_view(targets[i])))
		{
			seen(4, reinterpret_cast<uint64_t>(list));
			touched(list);
		}
}
static bool look_copy(reshade::api::command_list *list, reshade::api::resource from, reshade::api::resource to)
{
	if (g_looking.load(std::memory_order_relaxed) == 1 && (is_back(to) || is_back(from)))
	{
		seen(is_back(to) ? 5 : 10, reinterpret_cast<uint64_t>(list));
		touched(list);
	}
	return false;
}
static bool look_copy_region(reshade::api::command_list *list, reshade::api::resource from, uint32_t, const reshade::api::subresource_box *, reshade::api::resource to,
	uint32_t, const reshade::api::subresource_box *, reshade::api::filter_mode)
{
	return look_copy(list, from, to);
}
static void look_reset(reshade::api::command_list *list)
{
	if (g_looking.load(std::memory_order_relaxed) != 1)
		return;
	std::lock_guard<std::mutex> lock(g_touched_lock);
	g_touched.erase(std::remove(g_touched.begin(), g_touched.end(), static_cast<void *>(list)), g_touched.end());
}
static void look_execute(reshade::api::command_queue *queue, reshade::api::command_list *list)
{
	if (g_looking.load(std::memory_order_relaxed) != 1)
		return;
	bool used;
	{
		std::lock_guard<std::mutex> lock(g_touched_lock);
		used = std::find(g_touched.begin(), g_touched.end(), static_cast<void *>(list)) != g_touched.end();
	}
	if (used)
		seen(6, reinterpret_cast<uint64_t>(list), reinterpret_cast<uint64_t>(queue));
}
static void look_finished(reshade::api::command_queue *, reshade::api::swapchain *)
{
	seen(8);
}
// The card's own swap chain: four of its functions pass through here while the look lasts.
static HRESULT STDMETHODCALLTYPE look_present(IDXGISwapChain *chain, UINT interval, UINT flags)
{
	seen(7, interval, flags);
	return reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT)>(g_chain_real[0])(chain, interval, flags);
}
static HRESULT STDMETHODCALLTYPE look_get_buffer(IDXGISwapChain *chain, UINT buffer, REFIID riid, void **out)
{
	seen(2, buffer);
	return reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, REFIID, void **)>(g_chain_real[1])(chain, buffer, riid, out);
}
static HRESULT STDMETHODCALLTYPE look_present1(IDXGISwapChain1 *chain, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS *parameters)
{
	seen(9, interval, flags);
	return reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *)>(g_chain_real[2])(chain, interval, flags, parameters);
}
static UINT STDMETHODCALLTYPE look_index(IDXGISwapChain3 *chain)
{
	const UINT index = reinterpret_cast<UINT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *)>(g_chain_real[3])(chain);
	seen(1, index);
	return index;
}
static const int CHAIN_SLOTS[4] = {8, 9, 22, 36};
static void chain_table(bool ours)
{
	static void *const mine[4] = {reinterpret_cast<void *>(&look_present), reinterpret_cast<void *>(&look_get_buffer), reinterpret_cast<void *>(&look_present1),
		reinterpret_cast<void *>(&look_index)};
	for (int i = 0; i < 4 && g_chain_table != nullptr; i++)
	{
		void **const slot = g_chain_table + CHAIN_SLOTS[i];
		if (ours)
			g_chain_real[i] = *slot;
		if (g_chain_real[i] == nullptr)
			continue;
		DWORD protection = 0;
		if (VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &protection))
		{
			*slot = ours ? mine[i] : g_chain_real[i];
			VirtualProtect(slot, sizeof(void *), protection, &protection);
		}
	}
}
static void look_start(reshade::api::swapchain *swapchain)
{
	if (g_seen == nullptr)
		g_seen = new Seen[SEEN];
	g_look_buffer_count = std::min<uint32_t>(swapchain->get_back_buffer_count(), 16);
	for (uint32_t i = 0; i < g_look_buffer_count; i++)
		g_look_buffers[i] = swapchain->get_back_buffer(i).handle;
	ComPtr<IDXGISwapChain3> chain;
	IUnknown *const native = reinterpret_cast<IUnknown *>(swapchain->get_native());
	if (native == nullptr || FAILED(native->QueryInterface(IID_PPV_ARGS(&chain))))
	{
		g_looking = 2;
		return;
	}
	DXGI_SWAP_CHAIN_DESC1 desc = {};
	chain->GetDesc1(&desc);
	say("Frame Warp: a look at the game's presents begins: the swap chain has %u buffers (%u seen through ReShade), swap effect %u, flags 0x%X, usage 0x%X",
		desc.BufferCount, g_look_buffer_count, static_cast<uint32_t>(desc.SwapEffect), desc.Flags, static_cast<uint32_t>(desc.BufferUsage));
	g_chain_table = *reinterpret_cast<void ***>(chain.Get());
	g_seen_count = 0;
	g_look_presents = 0;
	chain_table(true);
	g_looking = 1;
}
static void look_write()
{
	chain_table(false);
	const uint32_t count = std::min(g_seen_count.load(), SEEN);
	FILE *file = _wfsopen(beside(L"framewarp-presents.csv").c_str(), L"wb", _SH_DENYWR);
	if (file != nullptr)
	{
		fprintf(file, "n,us,thread,what,in_addon_present,a,b,from\n");
		for (uint32_t n = 0; n < count; n++)
		{
			const Seen &one = g_seen[n];
			fprintf(file, "%u,%llu,%u,%s,%u,%llu,%llu,", n, one.at_us - g_seen[0].at_us, one.thread, SEEN_NAMES[one.kind], one.inside, one.a, one.b);
			for (void *const address : one.stack)
			{
				HMODULE module = nullptr;
				wchar_t path[MAX_PATH] = L"";
				if (address == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						static_cast<LPCWSTR>(address), &module) || GetModuleFileNameW(module, path, MAX_PATH) == 0)
					continue;
				const wchar_t *name = wcsrchr(path, L'\\');
				fprintf(file, "%ls+%llX|", name != nullptr ? name + 1 : path, static_cast<unsigned long long>(static_cast<uint8_t *>(address) - reinterpret_cast<uint8_t *>(module)));
			}
			fprintf(file, "\n");
		}
		fclose(file);
	}
	DeleteFileW(beside(L"framewarp-presents.on").c_str());
	say("Frame Warp: the look at the game's presents is done: %u things noted over %d presents (framewarp-presents.csv)", count, g_look_presents);
}

// --- A look at how the game draws its HUD ----------------------------------------

// With a file framewarp-hud.on next to the add-on when the game starts: for 240 presents, once frames are being
// warped, every draw into a picture the size of the screen is noted, with the pipeline it is drawn with and how
// that blends, and whether it comes after the game handed over the frame without its HUD on the same list; and
// every copy from or to such a picture. Written to ReShade's log. Nothing is changed by it. It is what taking the
// HUD's real cover from the game's own blending has to be built on.
struct HudPipeline
{
	bool blend = false, depth = false;
	uint8_t src = 0, dst = 0, op = 0, src_alpha = 0, dst_alpha = 0, op_alpha = 0, mask = 0;
	uint32_t targets = 0, format = 0;
};
struct HudList
{
	uint64_t pipeline = 0, target = 0;
	uint32_t format = 0;
	bool full = false, after = false;
};
struct HudDraws
{
	uint64_t target = 0, pipeline = 0, draws = 0, first = 0, other = 0;
	void *list = nullptr;
	uint32_t format = 0, thread = 0;
	bool after = false, copy = false;
};
static std::mutex g_hudlook_lock;
static std::unordered_map<uint64_t, HudPipeline> g_hud_pipelines;
static std::unordered_map<void *, HudList> g_hud_lists;
static std::vector<HudDraws> g_hud_draws;
static std::atomic<int> g_hudlook{0}; // 0: not, 1: looking, 2: done
static bool g_hudlook_wanted = false;
static int g_hudlook_presents = 0;
static uint64_t g_hudlook_next = 0, g_hudlook_size[2] = {}, g_hudlook_tags = 0, g_hudlook_picture = 0, g_hudlook_unknown = 0;
// This thread handed over the frame without its HUD, and has not begun another list since. (The list the game
// names there is ReShade's stand-in for it and the lists seen here are the card's own: so what this thread
// does next is taken to be on that list.)
static thread_local bool t_hud_tagged = false;

static void hudlook_pipeline(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count, const reshade::api::pipeline_subobject *subobjects, reshade::api::pipeline pipeline)
{
	HudPipeline info;
	bool drawn = false;
	for (uint32_t i = 0; i < count; i++)
	{
		const reshade::api::pipeline_subobject &one = subobjects[i];
		if (one.data == nullptr || one.count == 0)
			continue;
		if (one.type == reshade::api::pipeline_subobject_type::blend_state)
		{
			const auto &blend = *static_cast<const reshade::api::blend_desc *>(one.data);
			info.blend = blend.blend_enable[0];
			info.src = static_cast<uint8_t>(blend.source_color_blend_factor[0]);
			info.dst = static_cast<uint8_t>(blend.dest_color_blend_factor[0]);
			info.op = static_cast<uint8_t>(blend.color_blend_op[0]);
			info.src_alpha = static_cast<uint8_t>(blend.source_alpha_blend_factor[0]);
			info.dst_alpha = static_cast<uint8_t>(blend.dest_alpha_blend_factor[0]);
			info.op_alpha = static_cast<uint8_t>(blend.alpha_blend_op[0]);
			info.mask = blend.render_target_write_mask[0];
			drawn = true;
		}
		else if (one.type == reshade::api::pipeline_subobject_type::render_target_formats)
		{
			info.targets = one.count;
			info.format = static_cast<uint32_t>(static_cast<const reshade::api::format *>(one.data)[0]);
		}
		else if (one.type == reshade::api::pipeline_subobject_type::depth_stencil_state)
			info.depth = static_cast<const reshade::api::depth_stencil_desc *>(one.data)->depth_enable;
	}
	if (!drawn)
		return;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hud_pipelines[pipeline.handle] = info;
}
static void hudlook_bind(reshade::api::command_list *list, reshade::api::pipeline_stage, reshade::api::pipeline pipeline)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[reinterpret_cast<void *>(list->get_native())];
	state.pipeline = pipeline.handle;
	state.after = state.after || t_hud_tagged;
}
static void hudlook_target(reshade::api::command_list *list, reshade::api::resource_view view)
{
	const reshade::api::resource resource = view.handle != 0 ? list->get_device()->get_resource_from_view(view) : reshade::api::resource{0};
	HudList now;
	now.target = resource.handle;
	if (resource.handle != 0)
	{
		const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(resource.handle)->GetDesc();
		now.format = static_cast<uint32_t>(desc.Format);
		now.full = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == g_hudlook_size[0] && desc.Height == g_hudlook_size[1];
	}
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[reinterpret_cast<void *>(list->get_native())];
	state.target = now.target;
	state.format = now.format;
	state.full = now.full;
	state.after = state.after || t_hud_tagged;
}
static void hudlook_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets, reshade::api::resource_view)
{
	if (g_hudlook.load(std::memory_order_relaxed) == 1)
		hudlook_target(list, count != 0 ? targets[0] : reshade::api::resource_view{0});
}
static bool hudlook_pass(reshade::api::command_list *list, uint32_t count, const reshade::api::render_pass_render_target_desc *targets, const reshade::api::render_pass_depth_stencil_desc *,
	reshade::api::render_pass_flags)
{
	if (g_hudlook.load(std::memory_order_relaxed) == 1)
		hudlook_target(list, count != 0 ? targets[0].view : reshade::api::resource_view{0});
	return false;
}
// (Under the lock.)
static void hudlook_note(const HudList &state, void *list, uint64_t pipeline, uint64_t other, bool copy)
{
	for (HudDraws &one : g_hud_draws)
		if (one.target == state.target && one.pipeline == pipeline && one.list == list && one.after == state.after && one.copy == copy && one.other == other)
		{
			one.draws++;
			return;
		}
	if (g_hud_draws.size() >= 4096)
		return;
	HudDraws one;
	one.target = state.target;
	one.pipeline = pipeline;
	one.other = other;
	one.draws = 1;
	one.first = g_hudlook_next++;
	one.thread = GetCurrentThreadId();
	one.list = list;
	one.format = state.format;
	one.after = state.after;
	one.copy = copy;
	g_hud_draws.push_back(one);
}
static void hudlook_drawn(reshade::api::command_list *list)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	void *const native = reinterpret_cast<void *>(list->get_native());
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[native];
	state.after = state.after || t_hud_tagged;
	if (state.full)
		hudlook_note(state, native, state.pipeline, 0, false);
}
static bool hudlook_draw(reshade::api::command_list *list, uint32_t, uint32_t, uint32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_draw_indexed(reshade::api::command_list *list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_draw_indirect(reshade::api::command_list *list, reshade::api::indirect_command, reshade::api::resource, uint64_t, uint32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_copied(reshade::api::command_list *list, reshade::api::resource from, reshade::api::resource to)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1 || from.handle == 0 || to.handle == 0)
		return false;
	const D3D12_RESOURCE_DESC a = reinterpret_cast<ID3D12Resource *>(from.handle)->GetDesc(), b = reinterpret_cast<ID3D12Resource *>(to.handle)->GetDesc();
	const bool full = (a.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && a.Width == g_hudlook_size[0] && a.Height == g_hudlook_size[1]) ||
		(b.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && b.Width == g_hudlook_size[0] && b.Height == g_hudlook_size[1]);
	if (!full)
		return false;
	void *const native = reinterpret_cast<void *>(list->get_native());
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList state = g_hud_lists[native];
	state.after = state.after || t_hud_tagged;
	state.target = to.handle;
	state.format = static_cast<uint32_t>(b.Format);
	hudlook_note(state, native, 0, from.handle, true);
	return false;
}
static bool hudlook_copy(reshade::api::command_list *list, reshade::api::resource from, reshade::api::resource to)
{
	return hudlook_copied(list, from, to);
}
static bool hudlook_copy_region(reshade::api::command_list *list, reshade::api::resource from, uint32_t, const reshade::api::subresource_box *, reshade::api::resource to,
	uint32_t, const reshade::api::subresource_box *, reshade::api::filter_mode)
{
	return hudlook_copied(list, from, to);
}
static void hudlook_reset(reshade::api::command_list *list)
{
	t_hud_tagged = false;
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hud_lists[reinterpret_cast<void *>(list->get_native())] = HudList();
}
// The game hands over the frame without its HUD, on this list: what is drawn on the list from here on is after it.
static void hudlook_tagged(void *list, ID3D12Resource *picture)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	t_hud_tagged = true;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hudlook_tags++;
	g_hudlook_picture = reinterpret_cast<uint64_t>(picture);
	if (list != nullptr)
		g_hud_lists[list].after = true;
	else
		g_hudlook_unknown++;
}
static void hudlook_start(reshade::api::swapchain *swapchain)
{
	const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(swapchain->get_back_buffer(0).handle)->GetDesc();
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hudlook_size[0] = desc.Width;
	g_hudlook_size[1] = desc.Height;
	g_hud_lists.clear();
	g_hud_draws.clear();
	g_hudlook_presents = 0;
	g_hudlook = 1;
}
static void hudlook_write()
{
	static const char *const factors[] = {"0", "1", "src", "1-src", "dst", "1-dst", "src.a", "1-src.a", "dst.a", "1-dst.a", "const", "1-const", "const.a", "1-const.a", "sat",
		"src1", "1-src1", "src1.a", "1-src1.a"};
	const auto factor = [](uint8_t f) { return f < 19 ? factors[f] : "?"; };
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	std::sort(g_hud_draws.begin(), g_hud_draws.end(), [](const HudDraws &a, const HudDraws &b) { return a.first < b.first; });
	say("Frame Warp: the look at the game's HUD is done: over %d presents the game handed over the frame without its HUD %llu times (%llu without a list; "
		"the last picture %llX); %zu kinds of draws and copies on pictures of %llux%llu; %zu pipelines seen being made",
		g_hudlook_presents, g_hudlook_tags, g_hudlook_unknown, g_hudlook_picture, g_hud_draws.size(), g_hudlook_size[0], g_hudlook_size[1], g_hud_pipelines.size());
	size_t said = 0;
	for (const HudDraws &one : g_hud_draws)
	{
		if (said++ >= 160)
			break;
		if (one.copy)
		{
			say("Frame Warp HUD: %s: %llu copies from %llX to %llX (format %u), list %p, thread %u", one.after ? "AFTER" : "before", one.draws, one.other, one.target, one.format, one.list, one.thread);
			continue;
		}
		const auto found = g_hud_pipelines.find(one.pipeline);
		if (found == g_hud_pipelines.end())
		{
			say("Frame Warp HUD: %s: %llu draws into %llX (format %u), list %p, thread %u, pipeline %llX (not seen being made)", one.after ? "AFTER" : "before", one.draws,
				one.target, one.format, one.list, one.thread, one.pipeline);
			continue;
		}
		const HudPipeline &p = found->second;
		say("Frame Warp HUD: %s: %llu draws into %llX (format %u), list %p, thread %u, pipeline %llX: blend %s, colour %s*%s %u %s*%s, alpha %s*%s %u %s*%s, writes %X, depth %s, "
			"made for %u targets (the first's format %u)",
			one.after ? "AFTER" : "before", one.draws, one.target, one.format, one.list, one.thread, one.pipeline, p.blend ? "on" : "off", "src", factor(p.src), p.op, "dst", factor(p.dst),
			"src.a", factor(p.src_alpha), p.op_alpha, "dst.a", factor(p.dst_alpha), p.mask, p.depth ? "on" : "off", p.targets, p.format);
	}
	DeleteFileW(beside(L"framewarp-hud.on").c_str());
}

static std::atomic<reshade::api::effect_runtime *> g_runtime{nullptr};
static void on_init_runtime(reshade::api::effect_runtime *runtime)
{
	if (g_over_window.load() == nullptr || static_cast<HWND>(runtime->get_hwnd()) != g_over_window.load())
		g_runtime.store(runtime);
}
static void on_destroy_runtime(reshade::api::effect_runtime *runtime)
{
	reshade::api::effect_runtime *is = runtime;
	g_runtime.compare_exchange_strong(is, nullptr);
}
static bool on_set_fullscreen(reshade::api::swapchain *, bool fullscreen, void *)
{
	return g_harness && fullscreen;
}
static bool on_create_swapchain(reshade::api::device_api, reshade::api::swapchain_desc &desc, void *)
{
	if (!g_harness || !desc.fullscreen_state)
		return false;
	desc.fullscreen_state = false;
	return true;
}
// What is on the screen now, to framewarp-shot.bmp next to the add-on.
static void shot_write()
{
	reshade::api::effect_runtime *const runtime = g_runtime.load();
	uint32_t width = 0, height = 0;
	if (runtime != nullptr)
		runtime->get_screenshot_width_and_height(&width, &height);
	if (runtime == nullptr || width == 0 || height == 0 || width > 16384 || height > 16384)
	{
		say("Frame Warp: no picture of the screen: nothing to take it from");
		return;
	}
	std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
	if (!runtime->capture_screenshot(pixels.data()))
	{
		say("Frame Warp: no picture of the screen: it could not be read back");
		return;
	}
	const uint32_t row = (width * 3 + 3) & ~3u;
	std::vector<uint8_t> out(static_cast<size_t>(row) * height);
	for (uint32_t y = 0; y < height; y++)
	{
		const uint8_t *from = pixels.data() + static_cast<size_t>(y) * width * 4;
		uint8_t *to = out.data() + static_cast<size_t>(height - 1 - y) * row;
		for (uint32_t x = 0; x < width; x++, from += 4, to += 3)
		{
			to[0] = from[2];
			to[1] = from[1];
			to[2] = from[0];
		}
	}
	BITMAPFILEHEADER file = {};
	BITMAPINFOHEADER info = {};
	file.bfType = 0x4D42;
	file.bfOffBits = sizeof(file) + sizeof(info);
	file.bfSize = file.bfOffBits + static_cast<DWORD>(out.size());
	info.biSize = sizeof(info);
	info.biWidth = static_cast<LONG>(width);
	info.biHeight = static_cast<LONG>(height);
	info.biPlanes = 1;
	info.biBitCount = 24;
	const std::wstring temporary = beside(L"framewarp-shot.tmp"), final = beside(L"framewarp-shot.bmp");
	FILE *written = _wfsopen(temporary.c_str(), L"wb", _SH_DENYNO);
	if (written == nullptr)
		return;
	fwrite(&file, sizeof(file), 1, written);
	fwrite(&info, sizeof(info), 1, written);
	fwrite(out.data(), 1, out.size(), written);
	fclose(written);
	MoveFileExW(temporary.c_str(), final.c_str(), MOVEFILE_REPLACE_EXISTING);
	say("Frame Warp: a picture of the screen is written next to the add-on (framewarp-shot.bmp, %ux%u)", width, height);
}

static void on_present_inner(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain);
static void on_present(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain, const reshade::api::rect *, const reshade::api::rect *,
	uint32_t, const reshade::api::rect *)
{
	// (Streamline 1.x export table: looked for until sl.interposer.dll is there and hooked, then once.)
	sl1_poll();
	if (g_look_wanted && g_looking.load() == 0 && g_said_first && g_stats.warped > 20)
		look_start(swapchain);
	if (g_hudlook_wanted && g_hudlook.load() == 0 && g_said_hud && g_stats.warped > 20)
		hudlook_start(swapchain);
	else if (g_hudlook.load() == 1 && ++g_hudlook_presents > 240)
	{
		g_hudlook = 2;
		hudlook_write();
	}
	if (g_looking.load() == 1)
	{
		seen(0, swapchain->get_current_back_buffer_index(), reinterpret_cast<uint64_t>(queue));
		if (++g_look_presents > 240 || g_seen_count.load() >= SEEN)
		{
			g_looking = 2;
			look_write();
		}
	}
	if (g_seq_state.load(std::memory_order_relaxed) == 1)
	{
		seq(7, nullptr);
		if (g_presents.load(std::memory_order_relaxed) >= g_seq_until)
		{
			g_seq_state.store(2);
			seq_write();
		}
	}
	t_presenting = true;
	on_present_inner(queue, swapchain);
	t_presenting = false;
	if (g_shot.load(std::memory_order_relaxed) == 1 && g_shot.exchange(0) == 1)
		shot_write();
}

// --- What the screens show ----------------------------------------------------

// The monitor a window is on and its current mode (device name, size, refresh, colour depth), from Windows and the
// display settings, and the monitor's colour space from DXGI's output for it: read only, nothing is set.
struct OutputMode
{
	HMONITOR monitor = nullptr;
	bool got = false, primary = false;
	wchar_t device[32] = L"";
	long width = 0, height = 0, hz = 0, bits = 0;
	int colour_space = -1;   // DXGI_COLOR_SPACE_TYPE, -1 when DXGI did not say
	UINT colour_bits = 0;    // bits a colour
	float luminance = 0.0f;  // nits at most (on an HDR output)
};
static OutputMode output_of(HWND window)
{
	OutputMode out;
	if (window == nullptr)
		return out;
	out.monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
	MONITORINFOEXW info = {};
	info.cbSize = sizeof(info);
	if (out.monitor == nullptr || !GetMonitorInfoW(out.monitor, &info))
		return out;
	out.got = true;
	out.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
	wcscpy_s(out.device, info.szDevice);
	DEVMODEW mode = {};
	mode.dmSize = sizeof(mode);
	if (EnumDisplaySettingsW(out.device, ENUM_CURRENT_SETTINGS, &mode))
	{
		out.width = static_cast<long>(mode.dmPelsWidth);
		out.height = static_cast<long>(mode.dmPelsHeight);
		out.hz = static_cast<long>(mode.dmDisplayFrequency);
		out.bits = static_cast<long>(mode.dmBitsPerPel);
	}
	// (The monitor's colour space: the DXGI output whose monitor this is, on any adapter.)
	const ComPtr<IDXGIFactory2> factory = windows_factory();
	if (factory != nullptr)
	{
		bool found = false;
		for (UINT index = 0; !found; index++)
		{
			ComPtr<IDXGIAdapter1> adapter;
			if (FAILED(factory->EnumAdapters1(index, &adapter)))
				break;
			for (UINT at = 0; !found; at++)
			{
				ComPtr<IDXGIOutput> output;
				if (FAILED(adapter->EnumOutputs(at, &output)))
					break;
				DXGI_OUTPUT_DESC known = {};
				if (FAILED(output->GetDesc(&known)) || known.Monitor != out.monitor)
					continue;
				found = true;
				ComPtr<IDXGIOutput6> newer;
				DXGI_OUTPUT_DESC1 desc = {};
				if (SUCCEEDED(output.As(&newer)) && SUCCEEDED(newer->GetDesc1(&desc)))
				{
					out.colour_space = static_cast<int>(desc.ColorSpace);
					out.colour_bits = desc.BitsPerColor;
					out.luminance = desc.MaxLuminance;
				}
			}
		}
	}
	return out;
}

// The two outputs are the same monitor in the same mode with the same colour space (the log says its line again only
// when something of it changes).
static bool same_output(const OutputMode &a, const OutputMode &b)
{
	return a.got == b.got && a.monitor == b.monitor && a.primary == b.primary && wcscmp(a.device, b.device) == 0 &&
		a.width == b.width && a.height == b.height && a.hz == b.hz && a.bits == b.bits &&
		a.colour_space == b.colour_space && a.colour_bits == b.colour_bits && a.luminance == b.luminance;
}

// A colour space (DXGI_COLOR_SPACE_TYPE), by name for the ones a display is seen in.
static const char *colour_space_name(int space)
{
	switch (space)
	{
	case 0: return "RGB full G22 709, SDR";
	case 1: return "RGB full G10 709, linear (scRGB)";
	case 12: return "RGB full G2084 2020, HDR10 PQ";
	case 13: return "YCbCr studio G2084 left 2020, HDR10 PQ";
	case 14: return "RGB studio G2084 2020, HDR10 PQ";
	case 17: return "RGB full G22 2020";
	case 18: return "YCbCr studio GHLG top-left 2020, HLG";
	case 19: return "YCbCr full GHLG top-left 2020, HLG";
	default: return "other";
	}
}

// High dynamic range colour spaces: HDR10 (PQ) and HLG, the ones a display runs in HDR with.
static bool hdr_space(int space)
{
	return space == 12 || space == 13 || space == 14 || space == 18 || space == 19;
}

// One output in words for the log: device, size, refresh, colour depth, and the monitor's colour space (with the bits
// a colour and the most light on an HDR one).
static const char *output_text(const OutputMode &out, char *text, size_t size)
{
	if (!out.got)
	{
		_snprintf_s(text, size, _TRUNCATE, "no monitor");
		return text;
	}
	const char *role = out.primary ? "primary" : "not primary";
	if (out.colour_space < 0)
		_snprintf_s(text, size, _TRUNCATE, "%ls %ldx%ld at %ld Hz, %ld bits, %s; no colour space from DXGI", out.device, out.width, out.height, out.hz, out.bits, role);
	else if (hdr_space(out.colour_space))
		_snprintf_s(text, size, _TRUNCATE, "%ls %ldx%ld at %ld Hz, %ld bits, %s; HDR, colour space %d (%s), %u bits a colour, up to %.0f nits",
			out.device, out.width, out.height, out.hz, out.bits, role, out.colour_space, colour_space_name(out.colour_space), out.colour_bits, out.luminance);
	else
		_snprintf_s(text, size, _TRUNCATE, "%ls %ldx%ld at %ld Hz, %ld bits, %s; colour space %d (%s), %u bits a colour",
			out.device, out.width, out.height, out.hz, out.bits, role, out.colour_space, colour_space_name(out.colour_space), out.colour_bits);
	return text;
}

// What the game's window and the add-on's layer are shown on, said once each time any of it changes: the monitor, its
// mode and its colour space for each (Windows' display settings and DXGI's output for that monitor), the desktop's
// refresh period as the compositor gives it (what the layer paces to), and the game's swap chain format. DXGI has no
// getter for a swap chain's colour space (only SetColorSpace1), so the colour space said is the monitor's, which is
// what an HDR game's swap chain is set to. Only read and said: the layer's own swap chain is not given the colour
// space here. Read at most every two seconds.
static void say_outputs(HWND game_window, IDXGISwapChain *chain)
{
	struct Last
	{
		OutputMode game, layer;
		uint32_t format = 0;
		uint64_t period = ~0ull;
		bool set = false;
	} static last;
	static uint64_t checked = 0;
	const uint64_t now = now_us();
	if (checked != 0 && now - checked < 2000000)
		return;
	checked = now;
	const OutputMode game = output_of(game_window);
	const OutputMode layer = output_of(g_over_window.load(std::memory_order_relaxed));
	DXGI_SWAP_CHAIN_DESC1 desc = {};
	if (chain != nullptr)
	{
		ComPtr<IDXGISwapChain1> one;
		if (SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&one))))
			one->GetDesc1(&desc);
	}
	const uint64_t period = refresh_slots(now).period_us;
	if (last.set && same_output(game, last.game) && same_output(layer, last.layer) &&
		static_cast<uint32_t>(desc.Format) == last.format && period == last.period)
		return;
	last.game = game;
	last.layer = layer;
	last.format = static_cast<uint32_t>(desc.Format);
	last.period = period;
	last.set = true;
	char game_text[256] = "", layer_text[256] = "";
	output_text(game, game_text, sizeof(game_text));
	output_text(layer, layer_text, sizeof(layer_text));
	say("Frame Warp outputs: the game's window is on %s; the layer is on %s; the desktop's refreshes every %.3f ms, which the layer paces to; "
		"the game's swap chain is format %u (DXGI gives no colour space back for a swap chain: the monitor's is the one said)",
		game_text, layer_text, period / 1000.0, static_cast<uint32_t>(desc.Format));
}

// ReShade runs before Present. Match the preceding picture to its DXGI ID
// and fence, including intervening pictures made by frame generation.
static void track_latency(reshade::api::swapchain *swapchain, bool first, uint64_t game_report)
{
	static pc_latency::Tracker tracker;
	static uint64_t last_sent = 0;
	static UINT last_id = 0;
	if (swapchain->get_device()->get_api() != reshade::api::device_api::d3d12)
		return;
	if ((!g_osd_big.load() && g_osd_hide.load()) || g_over_showing.load() || !g_taken.load())
	{
		g_latency_reset.store(true);
		g_latency_at.store(0);
		return;
	}
	if (g_latency_reset.exchange(false))
	{
		tracker.reset(g_arrived_count.load(std::memory_order_acquire), now_us());
		last_id = 0;
		last_sent = g_sent;
		g_latency_at.store(0);
	}
	auto *chain = reinterpret_cast<IDXGISwapChain *>(swapchain->get_native());
	UINT id = 0;
	if (!chain || FAILED(chain->GetLastPresentCount(&id)) || id == last_id)
		id = 0;
	if (id)
		last_id = id;
	DXGI_FRAME_STATISTICS stats = {};
	uint64_t flip = 0;
	if (chain && chain->GetFrameStatistics(&stats) == S_OK && stats.PresentRefreshCount == stats.SyncRefreshCount &&
		stats.SyncQPCTime.QuadPart > g_started.QuadPart)
		flip = static_cast<uint64_t>((stats.SyncQPCTime.QuadPart - g_started.QuadPart) * 1000000 / g_frequency.QuadPart);
	const uint64_t now = now_us(), newest = g_arrived_count.load(std::memory_order_acquire);
	tracker.present(first, game_report, g_sent > last_sent ? g_sent : 0, id, now);
	last_sent = g_sent;
	tracker.observe(stats.PresentCount, flip, now,
		[](uint64_t signal) { return g_warp_report[signal % 64].load(std::memory_order_acquire); },
		[](uint64_t signal) { return g_completed_us[signal % 64].load(std::memory_order_acquire); },
		[newest](uint64_t report) -> uint64_t {
			if (newest - report >= ARRIVED - 2)
				return 0;
			const auto &one = g_arrived[report % ARRIVED], &prev = g_arrived[(report - 1) % ARRIVED];
			return one.sum_x != prev.sum_x || one.sum_y != prev.sum_y ? one.us : 0;
		});
	if (now - tracker.since >= 500000)
	{
		const auto reading = tracker.sample(now);
		if (reading.us)
		{
			g_latency.store(reading);
			g_latency_at.store(now);
		}
	}
}

static spaced_2x::Picture observe_spaced(uint32_t index, uint64_t at)
{
	static spaced_2x::Tracker cadence;
	static unsigned generation = 0;
	const auto count = g_fg_requested.load(std::memory_order_relaxed);
	const bool active = g_spaced.load() && g_fg_test.load() == 3 && g_dlssg_asked.load() != 0 &&
		count != 0 && g_on.load() && !g_gave_up.load() && !g_selftest && !g_freeze.load();
	if (!active || count != 1)
	{
		if (cadence.seen) cadence = {};
		return {active, index};
	}
	const unsigned current = g_swapchain_generation.load();
	if (current != generation)
	{
		cadence = {};
		generation = current;
	}
	return cadence.observe(index, at);
}

static void on_present_inner(reshade::api::command_queue *queue, reshade::api::swapchain *swapchain)
{
	// (Not the add-on's own layer.)
	if (g_over_window.load() != nullptr && static_cast<HWND>(swapchain->get_hwnd()) == g_over_window.load())
		return;
	rec_flush();
	// When the game began to simulate the frame being presented (once a frame).
	static uint32_t last = 0xFFFFFFFFu;
	const uint32_t index = g_presenting.load(std::memory_order_relaxed);
	spaced_2x::Picture picture;
	g_signalled = false;
	g_present_simulated_us = 0;
	{
		static uint64_t first_us = 0;
		const uint64_t at = now_us();
		picture = observe_spaced(index, at);
		g_present_again = index == last;
		if (!g_present_again)
		{
			const uint32_t size = first_us != 0 ? g_fg_place + 1 : 1;
			g_fg_steady = size == g_fg_size ? std::min<uint32_t>(g_fg_steady + 1, 1000) : 0;
			g_fg_size = size;
			g_fg_sizes[std::min<uint32_t>(g_fg_size, 7)]++;
			g_fg_place = 0;
			if (first_us != 0 && at - first_us > 2000 && at - first_us < 100000)
				g_fg_frame_us = g_fg_frame_us == 0 ? at - first_us : (g_fg_frame_us * 7 + (at - first_us)) / 8;
			first_us = at;
			g_fg.first++;
			g_game_frames++;
			g_fg.first_thread = GetCurrentThreadId();
		}
		else
		{
			g_fg_place++;
			g_fg.again++;
			g_fg.again_thread = GetCurrentThreadId();
			const uint64_t gap = at - first_us;
			g_fg.gap_sum_us += gap;
			if (gap > g_fg.gap_most_us.load())
				g_fg.gap_most_us = gap;
		}
	}
	uint64_t game_report = 0;
	if (index != last)
	{
		EnterCriticalSection(&g_lock);
		const Frame &frame = g_frames[index & 63];
		if (frame.index == index && frame.has_mouse)
		{
			g_present_simulated_us = frame.simulated_us;
			game_report = frame.taken ? frame.game_took : 0;
		}
		LeaveCriticalSection(&g_lock);
	}
	track_latency(swapchain, index != last, game_report);
	last = index;

	// The frame's layers, if the game tagged them since the last present. (The back buffer's size, now: the
	// layer's copy is made that size below.)
	ID3D12Resource *const back_now = reinterpret_cast<ID3D12Resource *>(swapchain->get_current_back_buffer().handle);
	const D3D12_RESOURCE_DESC back_now_desc = back_now != nullptr ? back_now->GetDesc() : D3D12_RESOURCE_DESC{};
	const uint64_t back_now_width = back_now_desc.Width != 0 ? back_now_desc.Width : g_back_width.load(std::memory_order_relaxed);
	const uint32_t back_now_height = back_now_desc.Height != 0 ? back_now_desc.Height : g_back_height.load(std::memory_order_relaxed);
	EnterCriticalSection(&g_lock);
	for (int i = 0; i < 2; i++)
	{
		Layer &layer = i == 0 ? g_hudless : g_ui;
		// (Held, not copied: its copy is made at the present, the back buffer's size, in the game's picture's
		// format. The game may hand the picture over at another size than the buffer it is shown in (drawn at
		// another scale): it is stretched into the copy at the warp, so the copy is made the frame's size here.)
		if (layer.fresh && layer.held != nullptr && g_device != nullptr)
		{
			const D3D12_RESOURCE_DESC held_desc = layer.held->GetDesc();
			const uint64_t like[3] = {back_now_width != 0 ? back_now_width : held_desc.Width, back_now_height != 0 ? back_now_height : held_desc.Height,
				static_cast<uint64_t>(readable(held_desc.Format))};
			if (layer.copy != nullptr && memcmp(like, layer.like, sizeof(like)) != 0)
				g_retired.emplace_back(g_presents.load() + 600, std::move(layer.copy));
			if (layer.copy == nullptr && held_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && held_desc.SampleDesc.Count == 1)
			{
				layer.copy = texture(readable(held_desc.Format), like[0], static_cast<uint32_t>(like[1]), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
				memcpy(layer.like, like, sizeof(like));
			}
		}
		const bool have = layer.fresh && layer.copy != nullptr;
		if (!have && layer.fresh && layer.held != nullptr)
		{
			static uint32_t said_copy_missing = 0xFFFFFFFFu;
			const D3D12_RESOURCE_DESC held_desc = layer.held->GetDesc();
			const uint32_t its = static_cast<uint32_t>(readable(held_desc.Format));
			if (said_copy_missing != its + 1u)
			{
				said_copy_missing = its + 1u;
				say("Frame Warp HUD layer: the game's %s (%llux%u format %u, read as %u) could not be copied at the present (the copy %s; the last one was made for format %llu); the HUD stays in the picture",
					i == 0 ? "picture without the HUD" : "HUD layer", held_desc.Width, held_desc.Height, static_cast<uint32_t>(held_desc.Format), its,
					layer.copy != nullptr ? "was made" : "was not made", static_cast<unsigned long long>(layer.like[2]));
			}
		}
		(i == 0 ? g_present_hudless : g_present_ui) = have ? layer.copy : nullptr;
		g_present_held[i] = have && !layer.copied ? layer.held : nullptr;
		g_present_held_state[i] = layer.held_state;
		layer.fresh = layer.copied = false;
		layer.held = nullptr;
	}
	LeaveCriticalSection(&g_lock);
	if (g_dump == 2 && g_fence != nullptr && g_fence->GetCompletedValue() >= g_dump_sent)
	{
		g_dump = 0;
		if (g_dump_stretched)
			stretched_dump_write();
		else
			dump_write();
	}
	if (g_burst_state == 2 && g_fence != nullptr && g_fence->GetCompletedValue() >= g_burst_sent)
	{
		g_burst_state = 0;
		burst_write();
	}
	else if (g_burst_state == 0 && (g_presents.load(std::memory_order_relaxed) & 63) == 0 &&
		GetFileAttributesW(beside(L"framewarp-burst.on").c_str()) != INVALID_FILE_ATTRIBUTES)
		g_burst_state = 1;
	else if (g_dump == 0 && (g_presents.load(std::memory_order_relaxed) & 63) == 0 &&
		(GetFileAttributesW(beside(L"framewarp-dump.on").c_str()) != INVALID_FILE_ATTRIBUTES ||
			GetFileAttributesW(beside(L"framewarp-dump-alpha.on").c_str()) != INVALID_FILE_ATTRIBUTES ||
			GetFileAttributesW(beside(L"framewarp-dump-made.on").c_str()) != INVALID_FILE_ATTRIBUTES ||
			GetFileAttributesW(beside(L"framewarp-dump-stretched.on").c_str()) != INVALID_FILE_ATTRIBUTES))
	{
		// (The stretched case has its own switch: it waits for a warp that took the stretched path.)
		g_dump_stretched = GetFileAttributesW(beside(L"framewarp-dump-stretched.on").c_str()) != INVALID_FILE_ATTRIBUTES;
		g_dump_made = !g_dump_stretched && GetFileAttributesW(beside(L"framewarp-dump-made.on").c_str()) != INVALID_FILE_ATTRIBUTES;
		g_dump = 1;
	}
	// How near the gun is, for this game (looked up a few times a second).
	if ((g_presents.load(std::memory_order_relaxed) & 63) == 0)
	{
		if (g_seq != nullptr && g_seq_state.load() == 0 && GetFileAttributesW(beside(L"framewarp-hudseq.go").c_str()) != INVALID_FILE_ATTRIBUTES)
		{
			DeleteFileW(beside(L"framewarp-hudseq.go").c_str());
			g_seq_count.store(0);
			g_seq_until = g_presents.load() + 4;
			g_seq_state.store(1);
		}
		g_swap_test.store(GetFileAttributesW(beside(L"framewarp-swap-test.on").c_str()) != INVALID_FILE_ATTRIBUTES);
		g_bare_test.store(GetFileAttributesW(beside(L"framewarp-hudlast-test.on").c_str()) != INVALID_FILE_ATTRIBUTES);
		g_bare_nolay.store(GetFileAttributesW(beside(L"framewarp-hudlast-nolay.on").c_str()) != INVALID_FILE_ATTRIBUTES);
		g_bare_off.store(GetFileAttributesW(beside(L"framewarp-hudlast.off").c_str()) != INVALID_FILE_ATTRIBUTES);
		// (And whether the game's own HUD layer gives the HUD's cover.)
		const bool game_cover = GetFileAttributesW(beside(L"framewarp-gamecover.off").c_str()) == INVALID_FILE_ATTRIBUTES;
		if (g_game_cover.exchange(game_cover) != game_cover)
			say("Frame Warp: the HUD's cover is %s", game_cover ? "the game's own again" : "worked out (framewarp-gamecover.off)");
		load_viewmodel_distance();
		load_ahead();
	}
	if ((g_presents.load(std::memory_order_relaxed) & 15) == 0)
	{
		int test = 0;
		if (FILE *file = _wfsopen(beside(L"framewarp-layer-test.txt").c_str(), L"rb", _SH_DENYNO))
		{
			if (fscanf(file, "%d", &test) != 1 || test < 0 || test > 7)
				test = 0;
			fclose(file);
		}
		if (g_layer_test.exchange(test) != test)
			say("Frame Warp extra: test %d (framewarp-layer-test.txt; 1: frames between the game's warped but not shown, 2: shown but not warped, 3: none, "
				"5: the layer a small square, 6: the layer hidden, 7: the game's frames not held back, 0: no test)", test);
		const bool waitable = GetFileAttributesW(beside(L"framewarp-layer-waitable.on").c_str()) != INVALID_FILE_ATTRIBUTES;
		if (g_layer_waitable.exchange(waitable) != waitable)
			say("Frame Warp extra: the layer's swap chain is %s (framewarp-layer-waitable.on)", waitable
				? "made anew waitable: it waits on the swap chain's frame-latency object for the screen to take the picture before, at most one ahead of it"
				: "made anew timed by the layer itself");
		say_outputs(static_cast<HWND>(swapchain->get_hwnd()), reinterpret_cast<IDXGISwapChain *>(swapchain->get_native()));
	}
	{
		static uint64_t since = 0, presents_then = 0, shown_then = 0, first_then = 0;
		const uint64_t now = now_us(), presents = g_presents.load(std::memory_order_relaxed), shown = g_over.presents.load(), first = g_game_frames.load();
		if (since == 0 || now - since >= 1000000)
		{
			if (since != 0)
			{
				const float base = (presents - presents_then) * 1e6f / (now - since);
				g_fps_base.store(base);
				g_fps_game.store((first - first_then) * 1e6f / (now - since));
				g_fps_shown.store(g_over_showing.load() ? (shown - shown_then) * 1e6f / (now - since) : base);
			}
			since = now;
			presents_then = presents;
			shown_then = shown;
			first_then = first;
		}
	}
	// While the layer is shown, the game's frame is not handed on before the card has the one before done (see g_layer_test).
	if (g_layer_test.load() != 7 && g_over_showing.load() && g_fence != nullptr && g_fence->GetCompletedValue() < g_sent)
	{
		static const HANDLE waited = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		const uint64_t from = now_us();
		if (waited != nullptr && SUCCEEDED(g_fence->SetEventOnCompletion(g_sent, waited)))
			WaitForSingleObject(waited, 50);
		g_over.held++;
		g_over.held_sum_us += now_us() - from;
	}
	open_stale_gates(now_us());
	g_taken_now = false;
	// (The HUD experiment compares the picture with the one without the HUD before the warp takes it,
	// so the tint (or that picture) is warped with the frame instead of being put on a moved picture.
	// Parked: see HUD_EXPERIMENT_PARKED.)
	if constexpr (!HUD_EXPERIMENT_PARKED)
		hud_debug_present(queue, swapchain);
	warp_at_present(queue, swapchain, picture);
	// (A frame that was not warped is shown on the add-on's own layer as it is.)
	if (!g_taken_now && g_extra_fps.load(std::memory_order_relaxed) > 0 && g_on.load() && !g_gave_up.load())
		take_plain(queue, swapchain);
	hud_last(queue, swapchain);
	g_present_hudless.Reset();
	g_present_ui.Reset();

	// Base FPS cap in a game whose frame starts Streamline does not tell the add-on about (no Reflex sleep, no
	// markers): nothing else calls the limiter there, so the game's presents are paced here, once each, after the
	// warp is handed to the card. (Games going through Streamline are paced at their frame starts.)
	if (g_cap.target.load(std::memory_order_relaxed) != 0)
	{
		const uint64_t started = g_sl_frame_us.load(std::memory_order_relaxed);
		if (started == 0 || now_us() - started > 500000)
		{
			static uint32_t paced = 0;
			g_cap.pace(++paced, false, g_frequency.QuadPart);
		}
	}

	// Not warped: the card is still asked when it has the frame done.
	if (g_signalled || queue == nullptr || swapchain->get_device()->get_api() != reshade::api::device_api::d3d12 || !own_objects())
		return;
	ID3D12CommandQueue *native_queue = reinterpret_cast<ID3D12CommandQueue *>(queue->get_native());
	if (native_queue == nullptr)
		return;
	g_sent++;
	g_sent_at_us[g_sent % 64] = now_us();
	g_sent_simulated_us[g_sent % 64] = g_present_simulated_us;
	g_sent_kind[g_sent % 64] = 0;
	g_warp_report[g_sent % 64].store(0, std::memory_order_release);
	native_queue->Signal(g_fence.Get(), g_sent);
	g_sent_known = g_sent;
	if (g_sent_event != nullptr)
		SetEvent(g_sent_event);
}

// (Everything the add-on made on this card's device is let go of, and every once-only flag cleared, so that the next
// device starts clean. The layer's thread is asked to leave and joined first; it lets go of its own window, swap
// chain and textures as it leaves. If it has not left in time nothing at all is let go of, and a later release tries
// again. Then the card watcher is stopped and joined: it reads the fence and the slots. A device the add-on does not
// know is left alone.)
static bool release_device_objects(ID3D12Device *native)
{
	// (An earlier device's release is unfinished: this other device is left alone until that one is done.)
	if (g_release_pending.load(std::memory_order_acquire) && native != g_release_device.Get())
	{
		say("Frame Warp device: an earlier device is still waiting to be let go of; %p is left alone for now", static_cast<const void *>(native));
		return false;
	}
	if (native == nullptr || (native != g_list_device.Get() && native != g_game_device.Get() && native != g_device && native != g_release_device.Get()))
	{
		say("Frame Warp device: a device was destroyed that the add-on does not know (%p); its objects are left alone", static_cast<const void *>(native));
		return false;
	}
	const bool retry = g_release_pending.load(std::memory_order_relaxed);
	// (0) The layer's thread: ask it to leave and wait for it to have left. It uses the layer's queue, list, upload
	// buffer and its own swap chain, all of which are let go of below. On a retry the wait is zero: a thread still
	// running has had its wait already, and one that has since ended is reaped at once.
	DWORD stop_ms = OVER_STOP_MS;
	if (g_over_test.load(std::memory_order_relaxed))
	{
		if (const DWORD test_ms = g_over_test_stop_ms.load(std::memory_order_relaxed); test_ms != 0)
			stop_ms = test_ms;
	}
	if (!over_thread_stop(retry ? 0 : stop_ms))
	{
		if (g_release_said_stage.exchange(1, std::memory_order_relaxed) != 1)
			say("Frame Warp device: the add-on's own layer thread has not left; nothing is let go of on this release (it is tried again later)");
		release_mark_pending(native);
		return false;
	}
	// (a) The card watcher: stop it and wait for it to finish what it is doing before anything it reads is let go of.
	g_watch_stop.store(true);
	if (g_sent_event != nullptr)
		SetEvent(g_sent_event);
	if (g_watch_thread != nullptr)
	{
		if (WaitForSingleObject(g_watch_thread, 3000) != WAIT_OBJECT_0)
		{
			if (g_release_said_stage.exchange(2, std::memory_order_relaxed) != 2)
				say("Frame Warp device: the card watcher has not left within 3 s; nothing is let go of on this release (it is tried again later)");
			release_mark_pending(native);
			return false;
		}
		CloseHandle(g_watch_thread);
		g_watch_thread = nullptr;
	}
	// (b) The picture's textures and the warp's own feature. It waits for the card to be done with every list handed
	// over before, the layer's last picture among them.
	if (!forget_picture())
	{
		if (g_release_said_stage.exchange(3, std::memory_order_relaxed) != 3)
			say("Frame Warp device: the card has not finished with this device's work; nothing is let go of on this release (it is tried again later)");
		release_mark_pending(native);
		return false;
	}
	// (b2) The game's depth copies, the textures retired from them, and the layer's own queue, fence, list, allocator
	// and upload buffer. forget_picture has waited for the card to be done with the lists that may name them; the
	// layer's thread has already left (0). The depth copies are kept by size and format (see copy_depth), so their
	// record goes with them: a new device must not match the old ones.
	{
		EnterCriticalSection(&g_lock);
		for (ComPtr<ID3D12Resource> &depth : g_depth)
			depth.Reset();
		memset(g_depth_like, 0, sizeof(g_depth_like));
		g_depth_tag = DepthTag{};
		g_retired.clear();
		for (Frame &frame : g_frames)
			frame.depth = -1;
		LeaveCriticalSection(&g_lock);
	}
	over_forget_objects();
	// (c) The list, the slots, the fences and the rings the watcher reads. (The list is closed at rest; it is closed
	// here only if a failed Close left it open.)
	if (g_list != nullptr && g_list_open)
		g_list->Close();
	g_list_open = false;
	EnterCriticalSection(&g_late_lock);
	g_list.Reset();
	g_list_inside = nullptr;
	for (Own &own : g_own)
	{
		own.views.Reset();
		own.buffer.Reset();
		own.map = nullptr;
		own.allocator.Reset();
		own.sent = 0;
	}
	g_fence.Reset();
	g_gate.Reset();
	LeaveCriticalSection(&g_late_lock);
	if (g_done != nullptr)
	{
		CloseHandle(g_done);
		g_done = nullptr;
	}
	if (g_sent_event != nullptr)
	{
		CloseHandle(g_sent_event);
		g_sent_event = nullptr;
	}
	g_sent = 0;
	g_sent_known.store(0);
	g_gates = 0;
	memset(g_gate_at_us, 0, sizeof(g_gate_at_us));
	for (int i = 0; i < 64; i++)
	{
		g_sent_at_us[i].store(0);
		g_sent_simulated_us[i].store(0);
		g_sent_gate[i].store(0);
		g_sent_kind[i].store(0);
		g_sent_slot[i].store(0);
	}
	memset(g_completed_us, 0, sizeof(g_completed_us));
	memset(g_warp_report, 0, sizeof(g_warp_report));
	g_watch_stop.store(false);
	// (d) The twelve passes, and the once-only flag that holds them.
	g_cover_signature.Reset();
	g_cover_pipeline.Reset();
	g_mask_signature.Reset();
	g_mask_pipeline.Reset();
	g_apart_signature.Reset();
	g_apart_pipeline.Reset();
	g_unhud_signature.Reset();
	g_unhud_pipeline.Reset();
	g_stretch_signature.Reset();
	g_stretch_pipeline.Reset();
	g_gate_signature.Reset();
	g_gate_pipeline.Reset();
	g_gate_cover_signature.Reset();
	g_gate_cover_pipeline.Reset();
	g_full_scene_signature.Reset();
	g_full_scene_pipeline.Reset();
	g_layer_full_scene_signature.Reset();
	g_layer_full_scene_pipeline.Reset();
	g_swap_signature.Reset();
	g_swap_pipeline.Reset();
	g_pq_scene_signature.Reset();
	g_pq_scene_pipeline.Reset();
	g_last_signature.Reset();
	g_last_pipeline.Reset();
	g_passes_tried = g_passes = false;
	// (e) The back bridge.
	g_back_bridge = BackBridge{};
	// (f) The edge's smear (its strength setting is not an object).
	g_smear_signature.Reset();
	g_smear_pipeline.Reset();
	g_smeared.Reset();
	memset(g_smeared_like, 0, sizeof(g_smeared_like));
	g_smear_tried = false;
	// (g) The HUD-holding fallback.
	hold_hud_forget();
	g_hold_tried = g_hold_ok = false;
	g_hold_signature.Reset();
	g_hold_pipeline.Reset();
	// (h) The plain list and fence. (The layer's queue, fence and own objects went in (b2).)
	g_plain_list.Reset();
	g_plain_inside = nullptr;
	for (int i = 0; i < 4; i++)
	{
		g_plain_allocator[i].Reset();
		g_plain_views[i].Reset();
		g_plain_sent_of[i] = 0;
	}
	g_plain_fence.Reset();
	g_plain_sent = g_plains = 0;
	// (i) The bare-HUD experiment.
	g_bare_list.Reset();
	g_bare_inside = nullptr;
	for (int i = 0; i < 8; i++)
	{
		g_bare_allocator[i].Reset();
		g_bare_views[i].Reset();
		g_bare_sent_of[i] = 0;
	}
	g_bare_sent = g_bare_lists = 0;
	g_bare_fence.Reset();
	if (g_bare_done != nullptr)
	{
		CloseHandle(g_bare_done);
		g_bare_done = nullptr;
	}
	g_bare_in.Reset();
	g_bare_out.Reset();
	memset(g_bare_like, 0, sizeof(g_bare_like));
	g_bare_failed = false;
	// (j) The HUD debug experiment.
	g_hud_list.Reset();
	for (int i = 0; i < 4; i++)
	{
		g_hud_allocator[i].Reset();
		g_hud_views[i].Reset();
		g_hud_sent_of[i] = 0;
	}
	g_hud_sent = g_hud_dbg_lists = 0;
	g_hud_fence.Reset();
	if (g_hud_done != nullptr)
	{
		CloseHandle(g_hud_done);
		g_hud_done = nullptr;
	}
	g_hud_in.Reset();
	g_hud_cand_copy.Reset();
	g_hud_out.Reset();
	memset(g_hud_like, 0, sizeof(g_hud_like));
	g_hud_failed = false;
	g_hud_signature.Reset();
	g_hud_pipeline.Reset();
	{
		std::lock_guard<std::mutex> hold(g_hudlook_lock);
		g_hud_pipelines.clear();
	}
	// (k) The picture-measured turn.
	cal_forget_all();
	// (l) The record of the device itself, when it is this one.
	if (g_list_device.Get() == native)
		g_list_device.Reset();
	if (g_game_device.Get() == native)
		g_game_device.Reset();
	if (g_device == native)
		g_device = nullptr;
	// (m) One line for the log.
	say("Frame Warp device: let go of the objects made on this device (own objects, passes, bridge, smear, hold, plain fence, layer thread and its objects, depth copies, bare HUD, HUD debug, calibration)");
	g_release_said_stage.store(0, std::memory_order_relaxed);
	g_release_pending.store(false, std::memory_order_release);
	g_release_device.Reset();
	return true;
}
// The big counter on the game's own frames: the picture of its pieces as a texture of ReShade's (made once for a
// device), and a black window of ReShade's in the top left corner with the pieces put in it.
static reshade::api::device *g_big_device = nullptr;
static reshade::api::resource g_big_texture = {};
static reshade::api::resource_view g_big_view = {};

static void on_destroy_device(reshade::api::device *device)
{
	// (An earlier device's release may still be unfinished: try that one first.)
	if (!finish_release_pending())
		return;
	// (Everything the add-on made on this device is let go of first, every once-only flag is cleared, and the
	// record of the device too, so that the next one makes them again. If the release did not finish (the layer's
	// thread has not left, the card watcher has not left, or the card has not finished the work), nothing more is
	// let go of here: a new device waits until the release has finished.)
	if (device != nullptr && !release_device_objects(reinterpret_cast<ID3D12Device *>(device->get_native())))
		return;
	// (Everything of the add-on's on this device is let go of: the pictures, the warp's own feature and pipeline,
	// and the record of the device so that the next one makes them again. forget_picture waits for the card to be
	// done with them first, and lets nothing go of when that wait fails.)
	if (!forget_picture())
		return;
	{
		std::lock_guard<std::mutex> hold(g_ngx_lock);
		g_warp.releaseDevice();
	}
	// (A new device gets a fresh try with the warp, even if this one gave up on it.)
	g_failures = 0;
	g_gave_up.store(false);
	// (Its textures go with it.)
	if (device == g_big_device)
	{
		g_big_device = nullptr;
		g_big_texture = {};
		g_big_view = {};
	}
	hud_debug_clear();
	// (The game's depth buffer and the copy of it are of this device: let go of them.)
	EnterCriticalSection(&g_lock);
	g_game_depth = GameDepth{};
	g_barrier_next = 0;
	memset(g_barrier_notes, 0, sizeof(g_barrier_notes));
	LeaveCriticalSection(&g_lock);
	g_depth_copy.Reset();
	memset(g_depth_copy_like, 0, sizeof(g_depth_copy_like));
	g_last_sl_camera_us.store(0, std::memory_order_relaxed);
}

static void draw_big(reshade::api::effect_runtime *runtime)
{
	if (runtime == nullptr || !big_ready())
		return;
	reshade::api::device *const device = runtime->get_device();
	if (device != g_big_device)
	{
		g_big_device = device;
		g_big_texture = {};
		g_big_view = {};
		reshade::api::subresource_data data = {};
		data.data = g_big.pixels.data();
		data.row_pitch = ATLAS_WIDTH * 4;
		data.slice_pitch = ATLAS_WIDTH * ATLAS_HEIGHT * 4;
		if (!device->create_resource(reshade::api::resource_desc(ATLAS_WIDTH, ATLAS_HEIGHT, 1, 1, reshade::api::format::r8g8b8a8_unorm, 1, reshade::api::memory_heap::default_,
					reshade::api::resource_usage::shader_resource),
				&data, reshade::api::resource_usage::shader_resource, &g_big_texture) ||
			!device->create_resource_view(g_big_texture, reshade::api::resource_usage::shader_resource,
				reshade::api::resource_view_desc(reshade::api::format::r8g8b8a8_unorm, 0, 1, 0, 1), &g_big_view))
		{
			g_big_view = {};
			say("Frame Warp: the big counter's picture could not be handed to ReShade; it is not shown");
		}
	}
	if (g_big_view.handle == 0)
		return;
	BigRow rows[3];
	const int count = big_rows(rows);
	ImGui::SetNextWindowPos(ImVec2(24, 24), ImGuiCond_Always, ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(static_cast<float>(g_big.width), static_cast<float>(big_height(count))), ImGuiCond_Always);
	ImGui::SetNextWindowBgAlpha(1.0f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 1));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	if (ImGui::Begin("##framewarp-big", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
			ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove))
		big_compose(rows, count, overlay_delay(), [](const Piece &piece, int x, int y) {
			ImGui::SetCursorPos(ImVec2(static_cast<float>(x), static_cast<float>(y)));
			ImGui::Image(ImTextureRef(static_cast<ImTextureID>(g_big_view.handle)), ImVec2(static_cast<float>(piece.w), static_cast<float>(piece.h)),
				ImVec2(static_cast<float>(piece.x) / ATLAS_WIDTH, static_cast<float>(piece.y) / ATLAS_HEIGHT),
				ImVec2(static_cast<float>(piece.x + piece.w) / ATLAS_WIDTH, static_cast<float>(piece.y + piece.h) / ATLAS_HEIGHT));
		});
	ImGui::End();
	ImGui::PopStyleVar(4);
	ImGui::PopStyleColor(1);
}

// The counter on screen (drawn by ReShade after the warp, so it is not warped).
static void draw_counter(reshade::api::effect_runtime *runtime)
{
	const bool on = g_on.load() && !g_gave_up.load();
	// (ReShade draws this on the game's frames, which are under the add-on's own layer while that is shown: the two numbers are written on the layer then.)
	if (on && g_extra_fps.load() > 0 && g_over_showing.load())
		return;
	if (g_osd_big.load())
		draw_big(runtime);
	if (g_osd_hide.load())
		return;
	const bool generating = g_fg_test.load() != 0 && g_dlssg_asked.load() != 0;
	ImGui::Text("Base fps: %.0f", generating ? g_fps_game.load() : g_fps_base.load());
	ImGui::Text("Shown fps: %.0f", g_fps_shown.load());
	ImGui::Text("Frame Warp %s", g_gave_up.load() ? "FAILED" : !on ? "OFF" : g_osd_trusted.load() ? "ON" : "ON (learning the mouse)");
	if (on)
		ImGui::Text("Input delay: %d ms", g_input_delay_ms.load());
	else
		ImGui::TextUnformatted("Input delay: inactive");
	if (g_set_frame_camera != nullptr)
		{
		const auto mode = views::active.load();
		ImGui::Text("Draw ahead: %.2f  %s%s",g_ahead_share.load(),views::names[mode],views::usable.load() ? "" : " (paused)");
	}
	const auto latency = latency_now();
	if (latency.us)
		ImGui::Text("%s: %.1f ms", latency.flip ? "Turn latency (est.)" : "Turn to GPU (est.)", latency.us / 1000.0);
	else
		ImGui::TextUnformatted("Turn latency: --");
}

// The add-on's own settings, in ReShade's menu (Add-ons, under Frame Warp).
static void draw_settings(reshade::api::effect_runtime *)
{
	// (What a setting does, when the mouse is on it.)
	const auto tip = [](const char *text) {
		if (ImGui::IsItemHovered(0))
			ImGui::SetTooltip("%s", text);
	};
	bool on = g_on.load();
	if (ImGui::Checkbox("Frame Warp (F10)", &on))
	{
		g_on.store(on);
		g_latency_reset.store(true);
		g_latency_at.store(0);
		say("Frame Warp switched %s (menu)", on ? "on" : "off");
	}
	if (g_set_frame_camera != nullptr)
	{
		bool move = g_move.load();
		if (ImGui::Checkbox("Movement", &move))
		{
			g_move.store(move);
			reshade::set_config_value(nullptr, "FrameWarp", "Movement", move);
			say("Frame Warp: the camera's movement is %s the warp (menu)", move ? "in" : "left out of");
		}
		tip("Walking is in the warp too: the picture is moved to the game's newest camera position.");
	}
	if (g_look_hooked)
	{
		bool pad = g_stick_on.load();
		if (ImGui::Checkbox("Controller", &pad))
		{
			g_stick_on.store(pad);
			reshade::set_config_value(nullptr, "FrameWarp", "Controller", pad);
			say("Frame Warp: a pad's stick is %s (menu)", pad ? "followed" : "not followed");
		}
		tip("The warp and draw ahead follow a controller's stick too.");
	}
	bool cap = g_cap.target.load() != 0;
	if (ImGui::Checkbox("Base FPS cap", &cap))
	{
		g_cap.target.store(cap ? g_cap_choice : 0);
		reshade::set_config_value(nullptr, "FrameWarp", "BaseFpsCap", cap);
	}
	tip("Limits how fast the game draws its own frames; extra frames or frame generation make more shown frames from them. Turn off other FPS caps. F10 only toggles the warp.");
	if (cap)
	{
		float fps = g_cap_choice / 100.0f;
		if (ImGui::InputFloat("Base FPS", &fps, 1.f, 10.f, "%.2f", ImGuiInputTextFlags_EnterReturnsTrue))
		{
			if (const int choice = base_cap::rate(std::clamp(fps, 10.f, 500.f)))
			{
				g_cap_choice = choice;
				g_cap.target.store(choice);
				reshade::set_config_value(nullptr, "FrameWarp", "BaseFpsLimit", choice / 100.0f);
			}
		}
		tip("10 to 500 FPS. Press Enter to apply. The cap is on the game's own frames; extra frames are shown on top.");
		const int measured = g_cap.measured.load();
		if (measured > 0)
			ImGui::Text("Measured %.2f base FPS, %.2f ms added wait", measured / 100.0, g_cap.mean_wait_us.load() / 1000.0);
		else
			ImGui::TextUnformatted("Waiting for frame samples...");
	}
	// (Frame generation through DLSS needs an RTX 40 or 50 card and a game that asks Streamline for it. In any other
	// game its switch does nothing, so it and its two settings are not shown there.)
	const bool dlssg = g_dlssg_asked.load(std::memory_order_relaxed) != 0;
	bool generate = dlssg && g_fg_test.load() != 0;
	if (dlssg)
	{
		if (ImGui::Checkbox("Frame generation", &generate))
		{
			const int fg = generate ? 3 : 0;
			g_fg_test.store(fg);
			g_latency_reset.store(true);
			g_latency_at.store(0);
			reshade::set_config_value(nullptr, "FrameWarp", "FrameGen", fg);
			say("Frame Warp: the experiment with frame generation is set to %d (menu)", fg);
		}
		tip("Keep DLSS Frame Generation ON in Cyberpunk. This optional switch enables generated frames under the warp. Extra frames are off while it is on.");
		if (g_hud_rebuilt.load() == 2)
			ImGui::TextUnformatted("HUD: dxcompiler.dll and dxil.dll are missing (see the README).");
		if (generate)
		{
			const int most = g_fg_most.load() != 0 ? std::clamp(static_cast<int>(g_fg_most.load()) + 1, 2, FG_MULT_MOST) : FG_MULT_MOST;
			int mult = std::clamp(g_fg_mult.load(), 2, most);
			if (ImGui::SliderInt("Multiplier", &mult, 2, most, "%dx"))
			{
				mult = std::clamp(mult, 2, most);
				g_fg_mult.store(mult);
				g_latency_reset.store(true);
				g_latency_at.store(0);
				reshade::set_config_value(nullptr, "FrameWarp", "FrameGenMult", mult);
				say("Frame Warp: frame generation is asked for %d pictures to a frame (menu; 0: what the game asks)", mult);
			}
			tip("How many pictures are shown for each frame the game draws.");
			int timing = g_spaced.load() ? 1 : 0;
			if (ImGui::Combo("Frame generation timing", &timing, "Original\0Spaced\0"))
			{
				g_spaced.store(timing == 1);
				reshade::set_config_value(nullptr, "FrameWarp", "FrameGenTiming", timing);
				g_latency_reset.store(true);
				g_latency_at.store(0);
			}
			tip("Original (default) spaces input samples for frames delivered together.\n"
				"Spaced reads input as each picture arrives. Try it for judder or outlines\n"
				"when turning, especially at 2x. Switch back if it feels less smooth.");
		}
	}
	int extra = g_extra_fps.load();
	// (The same slider under either name: what comes after ## is not shown.)
	if (ImGui::SliderInt(generate ? "Extra frames (off with frame generation)##extra" : "Extra frames (fps)##extra", &extra, 0, EXTRA_MOST + 1,
			extra > EXTRA_MOST ? "no limit" : "%d"))
	{
		extra = std::clamp(extra, 0, EXTRA_MOST + 1);
		g_extra_fps.store(extra);
		reshade::set_config_value(nullptr, "FrameWarp", "ExtraFps", extra);
	}
	tip("The game's newest frame shown again, aimed at the mouse. 0 = off, far right = no limit. Paused while this menu is open.");
	if (const char *const breaker = !generate ? layer_breaker() : nullptr)
		ImGui::Text("Extra frames are off: close %s and restart the game.", breaker);
	int delay = g_input_delay_ms.load();
	if (ImGui::SliderInt("Input delay (ms)", &delay, 0, INPUT_DELAY_MOST))
	{
		delay = std::clamp(delay, 0, INPUT_DELAY_MOST);
		g_input_delay_ms.store(delay);
		g_latency_reset.store(true);
		g_latency_at.store(0);
		reshade::set_config_value(nullptr, "FrameWarp", "InputDelay", delay);
		say("Frame Warp: input delay %d ms (menu)", delay);
	}
	tip("Aims the warp where the mouse pointed this many ms ago instead of now: a smaller warp to make up (less stretched at the edges), at the cost of that much more picture lag. 0 = off. Works with the Streamline warp and with Games without Streamline. With Games without Streamline the mouse is only known as the game read it: if the game reads it in one go once a frame, the warp shrinks smoothly over that frame's turn and reaches none at the frame's own mouse position. Turn latency includes the applied delay. The slider has no effect while Frame Warp is off.");
	if (!on || g_gave_up.load())
		ImGui::TextUnformatted("Input delay is inactive while Frame Warp is off.");
	if (g_set_frame_camera != nullptr)
	{
		float value = g_ahead_share.load();
		if (ImGui::SliderFloat("Draw ahead",&value,0.f,AHEAD_MOST,"%.2f"))
			set_ahead(value,false);
		if (ImGui::IsItemDeactivatedAfterEdit())
			set_ahead(g_ahead_share.load());
		tip("Shared by all cameras. Default 0.70. Page Up / Page Down adjust by 0.1. Set to 0 to disable prediction.");
		if (views::tracking.load())
			ImGui::Text("Camera: %s%s",views::names[views::active.load()],views::usable.load() ? "" : " (prediction paused)");
		else ImGui::TextUnformatted("Camera detection unavailable on this build.");
	}
	float smear = g_smear.load();
	if (ImGui::SliderFloat("Edge blur", &smear, 0.0f, 2.0f, smear < 0.05f ? "off" : "%.1f"))
	{
		smear = smear < 0.05f ? 0.0f : std::clamp(smear, 0.0f, 2.0f);
		g_smear.store(smear);
	}
	if (ImGui::IsItemDeactivatedAfterEdit())
	{
		reshade::set_config_value(nullptr, "FrameWarp", "EdgeBlur", g_smear.load());
		say("Frame Warp: edge blur %.1f (menu)", g_smear.load());
	}
	tip("Smears the strip at the screen's edge that the warp has to make up when you turn. 0 = off.");
	// Games that do not go through Streamline: the depth is the game's own, the camera is guessed from the mouse.
	if (ImGui::CollapsingHeader("Games without Streamline"))
	{
		bool fallback = g_generic_on.load();
		if (ImGui::Checkbox("Fallback when the game does not use Streamline", &fallback))
		{
			g_generic_on.store(fallback);
			reshade::set_config_value(nullptr, "FrameWarp", "GenericFallback", fallback);
			say("Frame Warp: the fallback for games without Streamline switched %s (menu)", fallback ? "on" : "off");
		}
		tip("When the game does not hand its camera to Streamline, the warp turns the picture by how far the mouse\n"
			"moved. It is a guess: the sliders below have to fit the game. On by default.");
		float turn = g_generic_turn.load();
		if (ImGui::SliderFloat("Turn per mouse count (deg)", &turn, 0.002f, 1.0f, "%.3f"))
		{
			turn = std::clamp(turn, 0.002f, 1.0f);
			g_generic_turn.store(turn);
			// (Set by hand: the measurement from the picture stops following it.)
			if (g_generic_auto.exchange(false))
			{
				reshade::set_config_value(nullptr, "FrameWarp", "TurnAutoCalibrate", false);
				say("Frame Warp: fallback auto-calibration switched off (the turn slider was set by hand)");
			}
		}
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			reshade::set_config_value(nullptr, "FrameWarp", "TurnDegreesPerCount", g_generic_turn.load());
			reshade::set_config_value(nullptr, "FrameWarp", "TurnAutoCalibrate", false);
			say("Frame Warp: fallback turn %.3f degrees per count (menu)", static_cast<double>(g_generic_turn.load()));
		}
		tip("How far the view turns for one count of mouse movement. Too low: the picture lags behind the mouse.\nToo high: it runs ahead.");
		bool auto_cal = g_generic_auto.load();
		if (ImGui::Checkbox("Learn the turn from the picture (auto-calibrate)", &auto_cal))
		{
			g_generic_auto.store(auto_cal);
			reshade::set_config_value(nullptr, "FrameWarp", "TurnAutoCalibrate", auto_cal);
			say("Frame Warp: fallback auto-calibration switched %s (menu)", auto_cal ? "on" : "off");
		}
		tip("Measures how far the view turns for a count of mouse movement from the game's own frames over several\nframes at once (so a rough first guess quickly settles on the measured value), and keeps the slider above\non it. Dragging the slider switches this off.");
		float fov = g_generic_fov.load();
		if (ImGui::SliderFloat("Vertical field of view (deg)", &fov, 20.0f, 140.0f, "%.0f"))
		{
			fov = std::clamp(fov, 20.0f, 140.0f);
			g_generic_fov.store(fov);
		}
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			reshade::set_config_value(nullptr, "FrameWarp", "VerticalFov", g_generic_fov.load());
			say("Frame Warp: fallback vertical field of view %.0f degrees (menu)", static_cast<double>(g_generic_fov.load()));
		}
		tip("The game's vertical field of view in the picture. Match it to the game's own setting.");
		int dir = g_generic_dir.load();
		if (ImGui::Combo("Depth direction", &dir, "Auto (from the clear)\0Normal\0Reversed\0"))
		{
			dir = std::clamp(dir, 0, 2);
			g_generic_dir.store(dir);
			reshade::set_config_value(nullptr, "FrameWarp", "DepthDirection", dir);
			say("Frame Warp: fallback depth direction %d (menu; 0 auto, 1 normal, 2 reversed)", dir);
		}
		tip("Which way the game's depth runs. Auto reads it from the value the game clears its depth buffer with;\nset it by hand if the picture warps the wrong way.");
		bool hold_hud = g_hold_hud.load();
		if (ImGui::Checkbox("Keep the HUD still while the world turns", &hold_hud))
		{
			g_hold_hud.store(hold_hud);
			reshade::set_config_value(nullptr, "FrameWarp", "HoldHudAuto", hold_hud);
			say("Frame Warp: keeping the HUD still switched %s (menu)", hold_hud ? "on" : "off");
		}
		tip("Leaves the HUD and other pixels that stay put where they are while the world behind them turns.\nStarts once the turn per count has been measured. The warp never samples the HUD: where the scene behind it was\nhidden, the game's own pixel is kept for a frame. Extra frames use the same HUD and the same mark.");
	}
	// The HUD experiment (what counts as HUD, tinted green) is parked: see HUD_EXPERIMENT_PARKED above.
	// A look at the warp itself: not for play, and not kept from one run of the game to the next.
	if (!ImGui::CollapsingHeader("Advanced", 0))
		return;
	bool freeze = g_freeze.load();
	if (ImGui::Checkbox("Freeze the frame", &freeze))
	{
		g_freeze.store(freeze);
		say("Frame Warp: freezing the frame switched %s (menu)", freeze ? "on" : "off");
	}
	tip("No new frames are shown: the last one is warped to wherever you look or walk. Close this menu to look around.");
	float zoom = g_zoom_out.load();
	if (ImGui::SliderFloat("Zoom out", &zoom, 0.0f, 70.0f, zoom < 0.5f ? "off" : "+%.0f deg"))
	{
		g_zoom_out.store(std::clamp(zoom, 0.0f, 70.0f));
		say("Frame Warp: the view is zoomed out by %.0f degrees (menu)", zoom);
	}
	tip("Only the warp's aimed camera sees wider, so the frame sits inside the screen and its edges show.");
	bool black = g_black.load();
	if (ImGui::Checkbox("Black where nothing is warped", &black))
	{
		g_black.store(black);
		g_black_auto.store(false);
		say("Frame Warp: black where nothing is warped switched %s (menu)", black ? "on" : "off");
	}
	tip("NVIDIA's warp leaves the old pixel where it has nothing to show. This draws those pixels black instead. Comes on with the two above.");
	if (g_set_frame_camera != nullptr)
	{
		if (g_camera_update != nullptr)
		{
			bool gun = g_gun_own.load();
			if (ImGui::Checkbox("Gun held still", &gun))
			{
				g_gun_own.store(gun);
				say("Frame Warp: the gun drawn with the game's own camera switched %s (menu)", gun ? "on" : "off");
			}
			tip("Draws the gun and arms where the game put them while the world is drawn ahead. Off: the gun shakes as you turn.");
		}
	}
	ImGui::TextUnformatted("No extra frames while any of the first three is on.");
	bool hide = g_osd_hide.load();
	if (ImGui::Checkbox("Hide the small counters", &hide))
	{
		g_osd_hide.store(hide);
		reshade::set_config_value(nullptr, "FrameWarp", "HideCounters", hide ? 1 : 0);
	}
	tip("Hides the fps and mouse delay lines ReShade draws, and the fps box of the extra frames.");
	bool big = g_osd_big.load();
	if (ImGui::Checkbox("Big fps and latency", &big))
	{
		g_osd_big.store(big);
		reshade::set_config_value(nullptr, "FrameWarp", "BigCounter", big ? 1 : 0);
	}
	tip("Move the mouse to measure turn latency. Tracks the input used by each warp or the game. Turn to GPU excludes presentation delay. Mouse hardware and monitor response are excluded.");
	bool record = g_rec.load();
	if (ImGui::Checkbox("Record mouse and frames (3 min)", &record))
		g_rec.store(record);
	tip("Writes framewarp-record.csv next to the game, to tune draw ahead from: the mouse, an Xbox pad and the frames. Changes nothing in the game. Unticks itself when done.");
	if (const uint64_t began = g_rec_began_us.load())
	{
		ImGui::SameLine();
		ImGui::Text("%d s left", static_cast<int>((REC_MOST_US - std::min(now_us() - began, REC_MOST_US)) / 1000000));
	}
}

static void on_init_swapchain(reshade::api::swapchain *swapchain, bool resize)
{
	if (g_over_window.load() != nullptr && static_cast<HWND>(swapchain->get_hwnd()) == g_over_window.load())
		return;
	reshade::api::device *device = swapchain->get_device();
	const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
	g_game_window.store(static_cast<HWND>(swapchain->get_hwnd()));
	++g_swapchain_generation;
	g_latency_reset.store(true);
	g_latency_at.store(0);
	g_back_width.store(desc.texture.width);
	g_back_height.store(desc.texture.height);
	// (A new or resized swap chain: the full-screen targets followed for the HUD experiment are of the old one.)
	hud_debug_clear();
	// (A new or resized swap chain: the depth buffer followed before is of the old one; look for the game's again.)
	EnterCriticalSection(&g_lock);
	if (g_game_depth.resource != nullptr)
		g_retired.emplace_back(g_presents.load(std::memory_order_relaxed) + 600, std::move(g_game_depth.resource));
	g_game_depth = GameDepth{};
	g_barrier_next = 0;
	memset(g_barrier_notes, 0, sizeof(g_barrier_notes));
	LeaveCriticalSection(&g_lock);
	g_said_game_depth.store(false);
	g_said_game_format.store(false);
	const DXGI_FORMAT format = hud_format(static_cast<DXGI_FORMAT>(desc.texture.format));
	if (g_hud_format.exchange(format) != format)
	{
		g_bare_wanted.store(false);
		g_ui_native.store(false);
	}
	say("Frame Warp: swap chain %s: %ux%u, format %u", resize ? "resized" : "made", desc.texture.width, desc.texture.height,
		static_cast<uint32_t>(desc.texture.format));
}

static bool on_open_overlay(reshade::api::effect_runtime *, bool open, reshade::api::input_source)
{
	// (ReShade draws its menu on the game's frames alone: none of the add-on's own while it is open.)
	g_menu_open.store(open);
	return false;
}

static void on_destroy_swapchain(reshade::api::swapchain *swapchain, bool)
{
	if (g_over_window.load() != nullptr && static_cast<HWND>(swapchain->get_hwnd()) == g_over_window.load())
		return;
	if (g_fence != nullptr)
		(void)forget_picture();
}

// --- The add-on ---------------------------------------------------------------

extern "C" __declspec(dllexport) const char *NAME = "Frame Warp";
extern "C" __declspec(dllexport) const char *DESCRIPTION =
	"F10 toggles the Frame Warp. Works with or without Streamline; no RTX 40/50 needed.\n"
	"In Cyberpunk 2077 keep DLSS Frame Generation and DLSS on in the game's settings; the Frame generation checkbox below is optional there.";

// ReShade calls these each time it loads and unloads its add-ons; the
// module itself stays (the game holds functions of ours).
extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon_module, HMODULE reshade_module)
{
	if (!reshade::register_addon(addon_module, reshade_module))
		return false;
	g_reshade_module = reshade_module;
	reshade::register_event<reshade::addon_event::init_swapchain>(on_init_swapchain);
	reshade::register_event<reshade::addon_event::destroy_swapchain>(on_destroy_swapchain);
	reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
	reshade::register_event<reshade::addon_event::present>(on_present);
	reshade::register_event<reshade::addon_event::init_command_list>(on_init_command_list);
	{
		wchar_t value[8] = L"";
		g_harness = GetEnvironmentVariableW(L"FRAMEWARP_HARNESS", value, 8) == 1 && value[0] == L'1';
		if (g_harness)
		{
			reshade::register_event<reshade::addon_event::init_effect_runtime>(on_init_runtime);
			reshade::register_event<reshade::addon_event::destroy_effect_runtime>(on_destroy_runtime);
			reshade::register_event<reshade::addon_event::set_fullscreen_state>(on_set_fullscreen);
			reshade::register_event<reshade::addon_event::create_swapchain>(on_create_swapchain);
			say("Frame Warp: the harness is on (FRAMEWARP_HARNESS=1): it may hand the add-on mouse reports and ask for pictures of the screen");
		}
	}
	reshade::register_overlay("OSD", draw_counter);
	reshade::register_overlay(nullptr, draw_settings);
	// (The game's depth buffer and its clear, for a game that does not hand its depth to Streamline.)
	reshade::register_event<reshade::addon_event::barrier>(game_depth_barrier);
	reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(game_depth_targets);
	reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(game_depth_clear);
	load_generic();
	load_movement();
	load_motion_aware();
	// (HoldHudAuto is read in load_generic; the HUD experiment below is still parked.)
	if constexpr (!HUD_EXPERIMENT_PARKED)
	{
		bool show = false;
		if (reshade::get_config_value(nullptr, "FrameWarp", "HudShow", show))
			g_hud_show.store(show);
		float threshold = 0.03f;
		if (reshade::get_config_value(nullptr, "FrameWarp", "HudThreshold", threshold))
			g_hud_threshold.store(std::clamp(threshold, 0.003f, 0.50f));
		int view = 0;
		if (reshade::get_config_value(nullptr, "FrameWarp", "HudView", view))
			g_hud_view.store(std::clamp(view, 0, 1));
		int pick = 0;
		if (reshade::get_config_value(nullptr, "FrameWarp", "HudCandidate", pick))
			g_hud_pick.store(std::clamp(pick, 0, HUD_CANDS - 1));
	}
	float limit = 80.f;
	reshade::get_config_value(nullptr, "FrameWarp", "BaseFpsLimit", limit);
	bool cap = false;
	reshade::get_config_value(nullptr, "FrameWarp", "BaseFpsCap", cap);
	const int choice = base_cap::rate(limit);
	g_cap_choice = choice ? choice : 8000;
	g_cap.target.store(cap ? choice : 0);
	bool pad = true;
	if (reshade::get_config_value(nullptr, "FrameWarp", "Controller", pad))
		g_stick_on.store(pad);
	int extra = 60; // (60 when ReShade.ini has no ExtraFps)
	int counters = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "HideCounters", counters))
		g_osd_hide.store(counters != 0);
	if (reshade::get_config_value(nullptr, "FrameWarp", "BigCounter", counters))
		g_osd_big.store(counters != 0);
	if (reshade::get_config_value(nullptr, "FrameWarp", "ExtraFps", extra))
		g_extra_fps.store(std::clamp(extra, 0, EXTRA_MOST + 1));
	int delay = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "InputDelay", delay))
		g_input_delay_ms.store(std::clamp(delay, 0, INPUT_DELAY_MOST));
	int fg = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "FrameGen", fg))
		g_fg_test.store(std::clamp(fg, 0, 3));
	float smear = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "EdgeBlur", smear))
		g_smear.store(smear < 0.05f ? 0.0f : std::clamp(smear, 0.0f, 2.0f));
	int mult = 0;
	if (reshade::get_config_value(nullptr, "FrameWarp", "FrameGenMult", mult))
		g_fg_mult.store(mult >= 2 && mult <= FG_MULT_MOST ? mult : 0);
	load_fg_timing();
	reshade::register_event<reshade::addon_event::reshade_open_overlay>(on_open_overlay);
	// (The layer's thread: it is started here when it is not yet running, and again with the next device's list.)
	over_thread_start();
	if (GetFileAttributesW(beside(L"framewarp-presents.on").c_str()) != INVALID_FILE_ATTRIBUTES)
	{
		g_look_wanted = true;
		reshade::register_event<reshade::addon_event::barrier>(look_barrier);
		reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(look_targets);
		reshade::register_event<reshade::addon_event::copy_resource>(look_copy);
		reshade::register_event<reshade::addon_event::copy_texture_region>(look_copy_region);
		reshade::register_event<reshade::addon_event::reset_command_list>(look_reset);
		reshade::register_event<reshade::addon_event::execute_command_list>(look_execute);
		reshade::register_event<reshade::addon_event::finish_present>(look_finished);
	}
	if (GetFileAttributesW(beside(L"framewarp-hud.on").c_str()) != INVALID_FILE_ATTRIBUTES)
	{
		g_hudlook_wanted = true;
		reshade::register_event<reshade::addon_event::init_pipeline>(hudlook_pipeline);
		reshade::register_event<reshade::addon_event::bind_pipeline>(hudlook_bind);
		reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(hudlook_targets);
		reshade::register_event<reshade::addon_event::begin_render_pass>(hudlook_pass);
		reshade::register_event<reshade::addon_event::draw>(hudlook_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(hudlook_draw_indexed);
		reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(hudlook_draw_indirect);
		reshade::register_event<reshade::addon_event::copy_resource>(hudlook_copy);
		reshade::register_event<reshade::addon_event::copy_texture_region>(hudlook_copy_region);
		reshade::register_event<reshade::addon_event::reset_command_list>(hudlook_reset);
		say("Frame Warp: a look at how the game draws its HUD is wanted (framewarp-hud.on): it begins once frames are warped");
	}
	if (GetFileAttributesW(beside(L"framewarp-hudseq.on").c_str()) != INVALID_FILE_ATTRIBUTES)
	{
		g_seq = new SeqEvent[SEQ_MOST];
		reshade::register_event<reshade::addon_event::init_pipeline>(seq_pipeline_made);
		reshade::register_event<reshade::addon_event::barrier>(seq_barrier);
		reshade::register_event<reshade::addon_event::bind_pipeline>(seq_pipeline);
		reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(seq_targets);
		reshade::register_event<reshade::addon_event::begin_render_pass>(seq_pass);
		reshade::register_event<reshade::addon_event::draw>(seq_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(seq_draw_indexed);
		reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(seq_indirect);
		reshade::register_event<reshade::addon_event::dispatch>(seq_dispatch);
		reshade::register_event<reshade::addon_event::copy_resource>(seq_copy);
		reshade::register_event<reshade::addon_event::copy_texture_region>(seq_copy_region);
		reshade::register_event<reshade::addon_event::clear_render_target_view>(seq_clear);
		reshade::register_event<reshade::addon_event::execute_command_list>(seq_execute);
		reshade::register_event<reshade::addon_event::reset_command_list>(seq_reset);
		say("Frame Warp: a record of a few frames' steps is wanted (framewarp-hudseq.on): it is made when framewarp-hudseq.go is put next to the add-on");
	}
	g_hud_swap = GetFileAttributesW(beside(L"framewarp-gamecover.off").c_str()) == INVALID_FILE_ATTRIBUTES;
	g_game_cover.store(g_hud_swap);
	reshade::register_event<reshade::addon_event::create_pipeline>(hud_pipeline_wanted);
	reshade::register_event<reshade::addon_event::init_pipeline>(hud_pipeline_made);
	reshade::register_event<reshade::addon_event::bind_pipeline>(ui_pipeline_bound);
	reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(ui_draw_indirect);
	reshade::register_event<reshade::addon_event::barrier>(ui_barrier);
	reshade::register_event<reshade::addon_event::reset_command_list>(ui_list_reset);
	redirect_all();
	sl1_poll();
	hook_frame_camera();
	load_viewmodel_distance(true);
	load_ahead();
	views::install();
	hook_look_turn();
	hook_plane_cameras();
	start_mouse();
	return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon_module, HMODULE reshade_module)
{
	g_cap.target.store(0);
	// (The hooks on sl.interposer.dll come out with the add-on; the next AddonInit's sl1_poll puts them back.)
	sl1_shutdown();
	reshade::unregister_addon(addon_module, reshade_module);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		g_module = module;
		DisableThreadLibraryCalls(module);
		InitializeCriticalSection(&g_lock);
		InitializeCriticalSection(&g_trace_lock);
		InitializeCriticalSection(&g_late_lock);
		QueryPerformanceFrequency(&g_frequency);
		QueryPerformanceCounter(&g_started);
		// Never unloaded: the game's import table and what it asked Streamline for point here.
		HMODULE pinned = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
		if (GetFileAttributesW(beside(L"framewarp-selftest.on").c_str()) != INVALID_FILE_ATTRIBUTES)
			g_selftest = 600;
		if (GetFileAttributesW(beside(L"framewarp-trace.on").c_str()) != INVALID_FILE_ATTRIBUTES)
		{
			g_trace = _wfsopen(beside(L"framewarp-trace.csv").c_str(), L"wb", _SH_DENYWR);
			if (g_trace != nullptr)
				setvbuf(g_trace, nullptr, _IOFBF, 1 << 20);
		}
	}
	return TRUE;
}
