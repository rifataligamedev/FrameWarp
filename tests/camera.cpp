#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
// The test program puts these functions into the host seam (src/host.h) in main, before any add-on code runs.
static int test_movement = -1;
static int saved_timing = -1;
// The add-on's log lines: the last line written is kept, and every line, so that the tests can look for what the
// add-on said (see cal_said_since).
static std::string test_last_line;
static std::vector<std::string> test_lines;
static std::wstring test_beside(HMODULE, const wchar_t *name)
{
	// A fresh folder for this test run; nothing is written next to the test program.
	static const auto folder = [] {
		auto dir = std::filesystem::temp_directory_path() / (L"FrameWarpTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
		if (!std::filesystem::create_directory(dir)) std::abort();
		return dir;
	}();
	return (folder / name).wstring();
}
static void test_log_info(const char *text)
{
	test_last_line = text != nullptr ? text : "";
	test_lines.push_back(test_last_line);
}
static bool test_get_bool(const char *key, bool &value)
{
	if (strcmp(key, "Movement") != 0 || test_movement == -1) return false;
	value = test_movement != 0;
	return true;
}
static bool test_get_int(const char *key, int &value)
{
	if (strcmp(key, "FrameGenTiming") != 0 || saved_timing == -1) return false;
	value = saved_timing;
	return true;
}
// No other setting has a saved value in the test program, and saving a setting is only noted, never written.
static bool test_get_float(const char *, float &) { return false; }
static void test_set_bool(const char *, bool) {}
static void test_set_int(const char *, int) {}
static void test_set_float(const char *, float) {}
#include "../src/framewarp.cpp"
#include "hud.h"
#include "base_cap_tests.h"
#include "refresh_slot_tests.h"
#include "cal_tests.h"
#include "device_lifecycle_tests.h"
#include "hold.h"
#include "sl1_next_tests.h"
#include "gate_aim_tests.h"
#include "sl1_hud_tests.h"
#include "session_record_tests.h"
using namespace views;
static void install_test_host()
{
	host::hooks.beside = test_beside;
	host::hooks.log_info = test_log_info;
	host::hooks.get_bool = test_get_bool;
	host::hooks.get_int = test_get_int;
	host::hooks.get_float = test_get_float;
	host::hooks.set_bool = test_set_bool;
	host::hooks.set_int = test_set_int;
	host::hooks.set_float = test_set_float;
	// The device record (src/device_record.cpp) holds the card's device, the game's device and the list's device;
	// the bindings below take its slots so that every module and the release routine read the same record.
	device_bind(DeviceHost{&g_lock});
	// The warp's own working objects (src/watcher_state.cpp) hold the slots, list, fences, gate and watcher; the
	// bindings below share its fence, wait event and build, and the watcher reaches the gate's aim again through it.
	watcher_bind(WatcherHost{&g_late_lock, &now_us, device_card_slot(), &fence_wait, &aim_again, &finish_release_pending, &forget_picture, &pass_heaps, &over_thread_start, &device_list_take, device_list_slot(), &g_reach_us, &g_lag_sum_us, &g_lag_count, &g_lag_most_us, &g_game_delay_us, &g_osd_game_ms, &g_osd_warp_ms});
	// The picture-measured turn calibration (src/calibration.cpp) reads the device, fence, auto switch, turn and
	// barrier helper through this binding.
	calibration_bind(CalibrationHost{device_list_slot(), watcher_fence_slot(), &g_generic_auto, &g_generic_turn, &now_us, &transition});
	// The shared passes (src/passes.cpp) are made on this device and ask for the slot heaps through this binding.
	pass_bind(PassHost{device_list_slot(), &pass_heaps});
	// The BGRA back bridge (src/back_bridge.cpp) is made on this device.
	back_bind(BackBridgeHost{device_list_slot()});
	// The edge smear (src/smear.cpp) is made on this device and makes and retires its picture through these helpers.
	smear_bind(SmearHost{device_list_slot(), &texture, &retire_texture});
	// The HUD hold (src/hold.cpp) is made on this device and makes and retires its pictures through these helpers.
	hold_bind(HoldHost{device_list_slot(), &texture, &retire_texture});
	// The plain layer (src/plain_layer.cpp) is made on this device and copies into the picture of the day.
	plain_bind(PlainHost{device_list_slot(), std::addressof(g_output), std::addressof(g_colour), watcher_done_slot(), &g_picture_like, &texture, &turn_pictures, &plain_taken});
	// The bare-HUD experiment (src/bare_hud.cpp) is made on this device and lays the HUD on through the last pass.
	bare_bind(BareHost{device_list_slot(), &texture, &retire_texture, &watcher_objects, &three_into_one});
	// The HUD-look diagnostic (src/hud_look.cpp) only reads, and removes its trigger file through this callback when done.
	hudlook_bind(HudLookHost{&hudlook_trigger_done});
	// The game's depth copies (src/depth_copies.cpp) copy under the lock, make and retire pictures through these helpers.
	depth_bind(DepthHost{&g_lock, device_card_slot(), &texture, &retire_texture, &retire_clear, &frame_note_depth, &frames_forget_depth});
	// The layer's own device objects (src/layer_objects.cpp) are made on this device; the build waits for the
	// layer's stop flag and an unfinished release, and hands pictures over through the card wait and upload
	// buffer helpers.
	layer_bind(LayerHost{device_list_slot(), device_card_slot(), &g_release_pending, &g_over_stop, &g_over_test, &fence_wait, &layer_make_own, &layer_let_own});
}
// The add-on's use of base_cap: the limiter off by default and the Streamline Reflex lookup and sleep wrapper.
// (The pure limiter tests, tests/base_cap_tests.h, run in build\logic_test.exe.)
struct CapToken : sl::FrameToken
{
	uint32_t id = 0;
	operator uint32_t() const override { return id; }
};
static void test_base_cap_hooks()
{
	assert(!g_cap.target.load());
	// Call the actual Streamline lookup/wrapper, including failed lookups.
	static int calls = 0;
	static ReflexSleep *real = [](const sl::FrameToken &) -> uint32_t { ++calls; return 19; };
	g_get_feature_function = [](uint32_t feature, const char *, void *&fn) -> uint32_t {
		fn = reinterpret_cast<void *>(real);
		return feature == sl::FEATURE_REFLEX ? 0 : 31;
	};
	void *fn = nullptr;
	assert(on_get_feature_function(42, "slReflexSleep", fn) == 31 && fn == reinterpret_cast<void *>(real));
	assert(on_get_feature_function(sl::FEATURE_REFLEX, "slReflexSleep", fn) == 0);
	assert(fn == reinterpret_cast<void *>(&on_reflex_sleep));
	CapToken token;
	auto sleep = reinterpret_cast<ReflexSleep *>(fn);
	assert(sleep(token) == 19 && calls == 1 && g_cap.measured == 0);
	g_cap.target = 8000;
	assert(sleep(token) == 19 && calls == 2 && g_cap.measured == -1);
	g_cap.target = 0;
	assert(sleep(token) == 19 && calls == 3 && g_cap.measured == 0);
	g_reflex_sleep = nullptr;
	g_get_feature_function = nullptr;
	puts("PASS base cap hooks: off by default, Reflex feature lookup, failed lookup passes through, sleep wrapper keeps the count");
}

// The add-on's use of spaced_2x: the saved timing choice, on_dlssg_set_options' request, observe_spaced and the
// camera fallback. (The pure marker phase tests, tests/spaced_2x_tests.h, run in build\logic_test.exe.)
static void test_spaced_2x_glue()
{
	using namespace spaced_2x;
	assert(!g_spaced.load());
	for (int value : {-1,1,0,1,2,1,-1})
	{
		saved_timing = value;
		load_fg_timing();
		assert(g_spaced.load() == (value == 1));
	}
	struct Options { sl::BaseStructure base; uint32_t mode, count; } options{{},1,1};
	g_dlssg_set_options = [](const sl::ViewportHandle &, const sl::BaseStructure &) -> uint32_t { return 0; };
	g_fg_test = 3;
	g_fg_mult = 2;
	for (unsigned most : {0u, 1u, 3u, 5u})
	for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM})
	{
		g_fg_most = most;
		g_hud_format = format;
		g_ui_native = format == DXGI_FORMAT_R10G10B10A2_UNORM;
		assert(on_dlssg_set_options({},options.base) == 0 && g_fg_requested.load() == 1);
		for (int mode : {0, 1})
		{
			saved_timing = mode;
			load_fg_timing();
			for (unsigned n = 0; n < 80; ++n)
			{
				const auto p = observe_spaced(n/2,1000+n*9250);
				assert(p.active == (mode == 1));
				if (mode && n >= 4) assert(p.step == int(n%2));
			}
			// No timing pattern should override a saved choice.
			for (unsigned n = 0; n < 80; ++n)
				assert(observe_spaced(40+n/2,741000+n/2*12600+(n%2)*500).active == (mode == 1));
		}
	}
	++g_swapchain_generation;
	assert(observe_spaced(80,1245000).step == unknown);
	g_on = false;
	assert(!observe_spaced(80,1250000).active);
	g_on = true;
	assert(observe_spaced(81,1260000).active);
	g_fg_mult = 4;
	assert(!on_dlssg_set_options({}, options.base) && options.count == 1 && g_fg_requested == 3);
	for (unsigned n = 0; n < 48; ++n)
	{
		auto p = observe_spaced(82+n/4,1270000+n*5000);
		assert(p.active && p.step == unknown);
	}
	g_fg_mult = 0;
	assert(!on_dlssg_set_options({},options.base) && g_fg_requested == 1);
	options.mode = 0;
	assert(!on_dlssg_set_options({},options.base) && !observe_spaced(95,1520000).active);
	g_dlssg_set_options = nullptr;
	g_fg_test = 0;
	g_fg_most = 0;
	g_hud_format = DXGI_FORMAT_UNKNOWN;
	g_ui_native = false;
	saved_timing = -1;
	load_fg_timing();

	// A missing next camera must fall back without borrowing another view.
	const Axes a{{1,0,0},{0,0,1},{0,1,0}};
	Frame prev, cur, next;
	prev.index = 9; prev.has_camera = true; prev.axes = a;
	cur.index = 10; cur.has_camera = true; cur.axes = turned(a,.1,0);
	next.index = 11; next.axes = turned(a,.2,0);
	Axes drawn = cur.axes;
	views::Pose orbit;
	const Picture p{true,10,2,0};
	assert(spaced_camera(p,prev,cur,next,1.0,drawn,orbit) == 0);
	assert(between(drawn.fwd,turned(a,.05,0).fwd) < 1e-6);
	next.has_camera = true;
	assert(spaced_camera(p,prev,cur,next,1.0,drawn,orbit) == 2);
	assert(between(drawn.fwd,turned(a,.15,0).fwd) < 1e-6);
	next.profile.mode = views::Drive;
	assert(spaced_camera(p,prev,cur,next,1.0,drawn,orbit) == 0);
	puts("PASS manual Original and Spaced settings, SDR/HDR, 2x/4x, camera continuity, fallbacks and resets");
}

// A crash in the test program must say which exception it was and where, and the lines before it must already be
// in the log: CI runs this with its output sent to a file.
static LONG WINAPI test_crash(EXCEPTION_POINTERS *info)
{
	const DWORD code = info != nullptr && info->ExceptionRecord != nullptr ? info->ExceptionRecord->ExceptionCode : 0;
	const void *const where = info != nullptr && info->ExceptionRecord != nullptr ? info->ExceptionRecord->ExceptionAddress : nullptr;
	fprintf(stderr, "UNHANDLED EXCEPTION 0x%08lX at %p\n", static_cast<unsigned long>(code), where);
	fflush(stderr);
	fflush(stdout);
	return EXCEPTION_EXECUTE_HANDLER;
}

static uintptr_t passthrough(uint8_t *,uint8_t *out){return uintptr_t(out);}
static void *copy_camera(void *frame,void *cam)
{
	memcpy(static_cast<uint8_t *>(frame)+0x330,cam,32);
	return frame;
}
static void xyz(uint8_t *p, float x,float y,float z)
{
	float three[]={x,y,z};
	memcpy(p,three,12);
}
int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	setvbuf(stderr, nullptr, _IONBF, 0);
	install_test_host();
	SetUnhandledExceptionFilter(test_crash);
	// Switch the D3D12 debug layer on before any device is created. It has to come first: calling EnableDebugLayer
	// once a device exists removes that device, and the later D3D12CreateDevice on the same (WARP) adapter then
	// fails because D3D12 devices are singletons per adapter. Runners without Graphics Tools do not have the
	// layer, and D3D12GetDebugInterface fails there; the tests run the same without it.
	ComPtr<ID3D12Debug> debug;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
		debug->EnableDebugLayer();
	assert(!g_move.load());
	for (int saved : {-1, 1, -1, 1, 0})
	{
		test_movement = saved;
		load_movement();
		assert(g_move.load() == (saved == 1));
	}
	assert(strstr(DESCRIPTION, "no RTX 40/50 needed"));
	assert(strstr(DESCRIPTION, "In Cyberpunk 2077 keep DLSS Frame Generation and DLSS on"));
	assert(g_fg_test.load() == 0);
	puts("PASS Movement defaults off, honours saved choices and resets on missing key; description names the warp and the Cyberpunk DLSS settings");
	{
		// The input delay's history of the mouse totals as the game reads them.
		const int64_t bx = g_mouse_x.load(), by = g_mouse_y.load();
		const uint64_t base = g_mouse_reads_count.load();
		assert(base == 0); // (nothing before this test counts the mouse)
		count_mouse_once(0x10001, 1000, 10, -5);
		count_mouse_once(0x10002, 2000, 4, 2);
		count_mouse_once(0x10003, 3000, -20, 7);
		assert(g_mouse_reads_count.load() == base + 3);
		assert(g_mouse_x.load() == bx - 6 && g_mouse_y.load() == by + 4);
		// The same report read again (another reader, or the same one) is not counted twice.
		count_mouse_once(0x10003, 3100, -20, 7);
		assert(g_mouse_reads_count.load() == base + 3 && g_mouse_x.load() == bx - 6);
		double out[2] = {};
		const int64_t one[2] = {bx + 10, by - 5}, two[2] = {bx + 14, by - 3}, three[2] = {bx - 6, by + 4};
		const auto at = [&](uint64_t when, uint64_t floor, const int64_t floor_totals[2], double x, double y) {
			mouse_read_at(when, floor, floor_totals, out);
			if (out[0] != x || out[1] != y)
				fprintf(stderr, "mouse_read_at(%llu, %llu): got %.3f, %.3f; want %.3f, %.3f (bx %lld, by %lld)\n", static_cast<unsigned long long>(when),
					static_cast<unsigned long long>(floor), out[0], out[1], x, y, static_cast<long long>(bx), static_cast<long long>(by));
			assert(out[0] == x && out[1] == y);
		};
		// At a read: its totals. After the newest read: the newest totals.
		at(1000, base, one, bx + 10, by - 5);
		at(3000, base, one, bx - 6, by + 4);
		at(3500, base, one, bx - 6, by + 4);
		// Between two reads: the share of the move between their totals that the time is between theirs.
		// (The game read the whole move in one go at 1000, 2000 and 3000; the mouse moved all the while.)
		at(1500, base, one, bx + 12, by - 4);
		at(2500, base, one, bx + 4, by + 0.5);
		// Before the first read: the floor's totals.
		at(500, base, one, bx + 10, by - 5);
		// Never older than the floor (the frame's own read at 2000, totals `two`): read base+2 (3000) is the only
		// one after it, so 2500 is half of its move and 1500 stays at the floor's totals.
		at(2500, base + 2, two, bx + 4, by + 0.5);
		at(1500, base + 2, two, bx + 14, by - 3);
		at(3500, base + 2, two, bx - 6, by + 4);
		// Nothing read after the floor, or only later than the time asked for: the floor's totals.
		at(2500, base + 3, three, bx - 6, by + 4);
		at(1500, base + 3, three, bx - 6, by + 4);
		// The ring wraps: only the newest MOUSE_READS reads are kept, and an older time falls back to the floor.
		const uint64_t extra = MOUSE_READS + 10;
		for (uint64_t i = 0; i < extra; i++)
			count_mouse_once(0x20000 + i, 4000 + i, 1, 0);
		assert(g_mouse_reads_count.load() == base + 3 + extra);
		const uint64_t oldest_us = 4000 + (extra - MOUSE_READS);
		at(oldest_us, 0, three, bx + 5, by + 4);
		at(oldest_us + 1, 0, three, bx + 6, by + 4);
		at(oldest_us - 1, 0, three, bx - 6, by + 4);
		puts("PASS input delay history: reads, even share between reads, floor clamp, negative totals and ring wrap");
	}
	InitializeCriticalSection(&g_lock);
	InitializeCriticalSection(&g_late_lock);
	QueryPerformanceFrequency(&g_frequency);
	QueryPerformanceCounter(&g_started);
	g_started.QuadPart-=g_frequency.QuadPart;
	test_base_cap_hooks();
	test_spaced_2x_glue();
	if (argc == 2 && strcmp(argv[1], "--bench") == 0)
		cap_tests::bench(g_frequency.QuadPart);
	g_set_frame_camera=copy_camera;
	// The test build redirects beside() into its own fresh settings directory.
	const auto distance_file = beside(VIEWMODEL_FILE);
	assert(!std::filesystem::exists(distance_file) && g_gun_metres.load() == .75f);
	load_viewmodel_distance(true);
	load_viewmodel_distance();
	assert(g_gun_metres.load() == .75f && !std::filesystem::exists(distance_file));
	const auto set_distance = [&](const char *value, float expected) {
		FILE *file = _wfopen(distance_file.c_str(), L"wb");
		assert(file);
		fputs(value, file);
		fclose(file);
		load_viewmodel_distance(true);
		assert(g_gun_metres.load() == expected);
		load_viewmodel_distance();
		assert(g_gun_metres.load() == expected);
	};
	set_distance("0", 0.f);
	set_distance("1.25\n", 1.25f);
	set_distance("invalid", 0.f);
	set_distance("-1", 0.f);
	set_distance("100", 0.f);
	set_distance("0.53", .53f);
	FILE *locked_file = _wfsopen(distance_file.c_str(), L"rb", _SH_DENYRW);
	assert(locked_file);
	load_viewmodel_distance();
	assert(g_gun_metres.load() == .53f);
	fclose(locked_file);
	assert(std::filesystem::remove(distance_file));
	load_viewmodel_distance();
	assert(g_gun_metres.load() == .75f);
	puts("PASS first-person viewmodel default, custom distance, opt-out, invalid, locked and removed overrides");
	assert(!std::filesystem::exists(beside(AHEAD_FILE)));
	assert(g_ahead_share.load()==.70f);
	for (auto path : {L"framewarp-ahead-driving.txt", L"framewarp-ahead-third.txt"})
	{
		auto file = _wfopen(beside(path).c_str(),L"wb");
		assert(file); fputs("1.00",file); fclose(file);
	}
	load_ahead();
	assert(g_ahead_share.load()==.70f);
	set_ahead(.53f,false);
	load_ahead();
	assert(g_ahead_share.load()==.53f);
	set_ahead(.53f);
	g_ahead_share.store(0);
	load_ahead();
	assert(g_ahead_share.load()==.53f);
	set_ahead(2.2f);
	assert(g_ahead_share.load()==2.f);
	set_ahead(-.2f);
	load_ahead();
	assert(g_ahead_share.load()==0);
	set_ahead(.70f);
	active=Drive;
	step_ahead(.1f);
	active=Foot;
	load_ahead();
	assert(g_ahead_share.load()==.80f);
	active=First;
	step_ahead(-.1f);
	assert(g_ahead_share.load()==.70f);
	puts("PASS shared default, ignored legacy files, reload, drag, bounds, zero and cross-camera hotkeys");
	const Axes a{{1,0,0},{0,0,1},{0,1,0}};
	const Pose vehicle{Drive,7,{.53,-4.3,1.1},true};
	const Pose walk{Foot,3,{-.27,-2.3,.35},true};
	Matcher m;
	auto choose=[&](Pose p){m.record({p,{},a,50});return m.select(a,{},51);};
	assert(choose(walk).pause());
	assert(choose(walk).valid);
	assert(m.select(a,{},52).pause());
	assert(choose(walk).pause());
	assert(choose(walk).valid);
	m.record({vehicle,{},a,50});
	assert(choose(walk).mode==Hold);
	assert(choose({First,1}).mode==First);
	assert(choose(vehicle).pause());
	assert(choose(vehicle).valid);
	m.record({vehicle,{},a,1});
	assert(m.select(a,{},150000).pause());
	m.record({vehicle,{0.1,0,0},a,150001});
	assert(m.select(a,{},150002).pause());
	m.record({vehicle,{},turned(a,.01,0),150003});
	assert(m.select(a,{},150004).pause());
	assert(interpolate(walk,vehicle,.5).pause());
	assert(!compatible(vehicle,Pose{Drive,2,{},true}));
	puts("PASS mode changes, missing poses, conflicting matches and cuts");
	double peak=0;
	unsigned n=0;
	for (auto p:{vehicle,walk}) for(int mult=1;mult<=6;mult++) for(int k=1;k<=mult;k++)
	for(int j=-30;j<=30;j++)
	{
		const auto from=turned(a,.17*j,.011*j),to=turned(from,-.008*j,.003*j);
		const auto intermediate=partway(from,to,double(k)/mult);
		const auto sample=interpolate(p,p,double(k)/mult);
		int32_t eye[3]={100000,-230000,17000};
		auto pos=position((uint8_t*)eye);
		auto anchor=sub(pos,world(from,p.arm));
		assert(translate(sample,from,intermediate,eye));
		auto drawn=position((uint8_t*)eye);
		double moved[3]{};
		displacement(sample,intermediate,to,moved);
		const auto aimed=add(drawn,{moved[0],moved[1],moved[2]});
		const auto err=norm(sub(local(to,sub(aimed,anchor)),p.arm));
		assert(err<.000007);
		peak=std::max(peak,err);
		n++;
	}
	printf("PASS %u pose cases, 1x-6x, max %.6f mm simulation error\n",n,peak*1000);
	int32_t outside[3]={INT32_MAX,0,0};
	assert(!translate(vehicle,a,turned(a,.4,0),outside));
	assert(outside[0]==INT32_MAX && outside[1]==0);
	uint8_t obj[0x800]{},cam[0x100]{},frame[0x800]{},args[0x100]{},matrix[64]{};
	float identity=1;
	memcpy(cam+28,&identity,4);
	foot_matrix=vehicle_solve=passthrough;
	for(auto &fn:original) fn=passthrough;
	tracking=true;
	g_reach_us=20000;
	g_axis[0].trust=TRUST_MOST;
	g_axis[0].known=true;
	g_axis[0].per_count=.001;
	g_arrived_count=1;
	g_arrived[1].sum_x=10;
	xyz(obj+0x3a0,1,0,0);xyz(obj+0x3b0,0,1,0);xyz(obj+0x3c0,0,0,1);
	xyz(obj+0x3d0,.1f,-3,1.25f);xyz(matrix+48,.1f,0,1.25f);
	xyz(args+48,0,5,0);float radius=5;memcpy(obj+0x4d4,&radius,4);
	for(float selected : {.7f,1.2f})
    for(auto mode:{First,Foot,Drive,First})
	{
		if (mode==First && g_ahead_share.load()!=selected) set_ahead(selected);
		load_ahead();
		assert(g_ahead_share.load()==selected);
		for(int pass=0;pass<2;pass++)
		{
			if(mode==Foot)read_matrix(obj,matrix);
			if(mode==Drive)read_vehicle(obj,args);
			if(mode==Foot)read_pose<Foot>(obj+0x120,cam);
			if(mode==Drive)read_pose<Drive>(obj+0x120,cam);
			if(mode==First)read_pose<First>(obj+0x120,cam);
			g_able_us=now_us();
			g_arrived[1].us=now_us()+100;
			g_arrived[0].us=g_arrived[1].us-5000;
			on_set_frame_camera(frame,cam);
		}
		const auto &h=g_handed[(g_handed_count-1)%16];
		const auto expected=.001*(10+40*g_ahead_share.load());
		assert(h.profile.mode==mode && !h.profile.pause());
		assert(fabs(h.lead[0]-expected)<1e-7);
		assert(!position(cam).x);
		if(mode==First)assert(h.pos[0]==0 && h.pos[1]==0 && h.pos[2]==0);
		else assert(fabs(h.pos[0]-sin(expected)*(mode==Foot?3:5))<.000005);
		printf("PASS %s actual render callback share %.2f yaw %.6f eye X %.6f\n",names[mode],g_ahead_share.load(),h.lead[0],h.pos[0]);
	}
	set_ahead(0.f);
	for(int i=0;i<3;i++)
	{
		read_vehicle(obj,args);
		read_pose<Drive>(obj+0x120,cam);
		on_set_frame_camera(frame,cam);
	}
	assert(active==Drive && g_ahead_share.load()==0 && !memcmp(frame+0x330,cam,32));
	radius=4.5f;
	memcpy(obj+0x4d4,&radius,4);
	read_vehicle(obj,args);
	read_pose<Drive>(obj+0x120,cam);
	on_set_frame_camera(frame,cam);
	assert(!usable && active==Drive);
	puts("PASS zero lead, rejected vehicle radius, shared off setting");
	Own own;
	float result[32]{};
	own.map=result; own.again=true; own.extra=true; own.axes=a; own.rendered=a;
	own.view_to_clip[0]=own.view_to_clip[5]=own.view_to_clip[10]=own.view_to_clip[15]=1;
	own.turn[0]=.2;own.profile=vehicle;
	assert(aim_again(own,now_us()));
	const double pivot[]={-vehicle.arm.x,-vehicle.arm.z,-vehicle.arm.y,1};
	for(int i=0;i<4;i++){
		double out=0;
		for(int j=0;j<4;j++) out+=pivot[j]*result[4*j+i];
		assert(fabs(out-pivot[i])<.00001);
	}
	puts("PASS late matrix update preserves off-centre anchor");
	test_cal_parts();
	test_cal_state();
	test_cal_rate_change();
	test_cal_fast_turn();
	test_cal_rate_hold();
	test_cal_from_picture();
	test_shader_warp();
	test_shader_warp_translation();
	test_bgra_back_buffer();
	puts("RUN device lifecycle");
	test_device_lifecycle();
	test_picture_outputs();
	refresh_slot_tests::run();
	test_hold_hud();
	test_sl1_hud_and_gun_parts();
	test_sl1_hud_and_gun_warp();
	test_hud();
	test_sl1_next_camera();
	test_gate_aim();
	session_record_tests::run();
}
