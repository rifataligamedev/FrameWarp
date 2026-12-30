#pragma once
// Offline checks for aiming at the game's own next camera (Streamline 1.x): newest_camera_after, aim_next_camera (the
// write at the card's gate) and aim_again's order (the next camera first, the mouse only when there is none and the
// frame asked for it). Needs the add-on source included first (tests/camera.cpp) and g_lock initialised. No device.

#include <limits>

static sl1::Constants sl1_next_constants(const Axes &a, const float clip[16], const double pos[3])
{
	sl1::Constants c{};
	memcpy(c.camera_view_to_clip, clip, sizeof(c.camera_view_to_clip));
	const double right[3] = {a.right.x, a.right.y, a.right.z}, up[3] = {a.up.x, a.up.y, a.up.z}, fwd[3] = {a.fwd.x, a.fwd.y, a.fwd.z};
	for (int i = 0; i < 3; i++)
	{
		c.camera_pos[i] = static_cast<float>(pos[i]);
		c.camera_right[i] = static_cast<float>(right[i]);
		c.camera_up[i] = static_cast<float>(up[i]);
		c.camera_fwd[i] = static_cast<float>(fwd[i]);
	}
	c.camera_near = 0.1f;
	c.camera_far = 1000.0f;
	c.camera_fov = 1.0f;
	c.camera_aspect_ratio = 16.0f / 9.0f;
	return c;
}

// The game hands over a camera for frame `index` the way sl1_set_constants does.
static void sl1_next_hand(uint32_t index, const Axes &a, const float clip[16], const double pos[3])
{
	const sl1::Constants c = sl1_next_constants(a, clip, pos);
	sl1_set_constants(&c, index, 1);
}

static void sl1_next_forget()
{
	EnterCriticalSection(&g_lock);
	for (Frame &f : g_frames)
		f = Frame{};
	LeaveCriticalSection(&g_lock);
}

// The cameras the gate should write for a warp from `drawn` (standing at the origin) to `aimed` standing `moved` away.
static void sl1_next_expected(float both[32], const Axes &drawn, const Axes &aimed, const float clip_aimed[16], const float clip_drawn[16],
	const double moved[3])
{
	float rendered[16], target[16];
	world_to_view(drawn, rendered);
	world_to_view_at(aimed, moved, target);
	Latewarp::buildMatrixBuffer(both, target, clip_aimed, rendered, clip_drawn);
}

// The same to a small tolerance: positions handed over are floats, so a step between them is not quite the double.
static bool sl1_next_close(const float a[32], const float b[32])
{
	for (int i = 0; i < 32; i++)
		if (!(std::fabs(a[i] - b[i]) <= 1e-5f))
			return false;
	return true;
}

static void test_sl1_next_camera()
{
	sl1_next_forget();
	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	const double deg = 3.14159265358979323846 / 180.0;
	float clip[16] = {};
	clip[0] = 0.5625f; clip[5] = 1.0f; clip[10] = 1000.0f / 999.9f; clip[11] = 1.0f; clip[14] = -100.0f / 999.9f;
	float clip_b[16];
	memcpy(clip_b, clip, sizeof(clip_b));
	clip_b[0] = 0.7f;  // (another field of view)
	const double origin[3] = {0, 0, 0}, here[3] = {1.0, 2.0, 3.0};
	const double none[3] = {};

	// --- newest_camera_after: the newest usable camera for a frame after the one presented
	Frame out;
	sl1_next_hand(40, rest, clip, origin);
	sl1_next_hand(42, turned(rest, 1.0 * deg, 0.0), clip, origin);
	sl1_next_hand(44, turned(rest, 2.0 * deg, 0.2 * deg), clip, origin);
	assert(newest_camera_after(40, out) && out.index == 44);
	assert(std::fabs(out.axes.fwd.y - turned(rest, 2.0 * deg, 0.2 * deg).fwd.y) < 1e-6);
	assert(!newest_camera_after(44, out));
	sl1_next_hand(50, turned(rest, -3.0 * deg, 0.0), clip, origin);
	assert(newest_camera_after(44, out) && out.index == 50);
	// (An unusable hand-over is not a camera: orthographic, an axis not of length one, a position that is not a number.)
	sl1::Constants bad = sl1_next_constants(rest, clip, origin);
	bad.orthographic_projection = 1;
	sl1_set_constants(&bad, 52, 1);
	bad = sl1_next_constants(rest, clip, origin);
	bad.camera_fwd[0] *= 2.0f;
	sl1_set_constants(&bad, 54, 1);
	bad = sl1_next_constants(rest, clip, origin);
	bad.camera_pos[1] = std::numeric_limits<float>::quiet_NaN();
	sl1_set_constants(&bad, 56, 1);
	// (52 has no camera; 54's axes are unusable; 56 has usable axes but no known place: still a camera to turn to.)
	assert(newest_camera_after(50, out) && out.index == 56 && !out.has_pos && out.has_camera);
	sl1_next_forget();
	// (The ring wraps at 64: a camera 64 frames on takes the old slot, and the old frame number in it is never picked.)
	sl1_next_hand(4, rest, clip, origin);
	sl1_next_hand(70, turned(rest, 1.5 * deg, 0.0), clip, origin);
	assert(newest_camera_after(63, out) && out.index == 70);
	sl1_next_hand(68, turned(rest, 0.5 * deg, 0.0), clip, origin);
	assert(newest_camera_after(60, out) && out.index == 68);
	assert(newest_camera_after(64, out) && out.index == 70);
	assert(newest_camera_after(70, out) == false);  // (68 is still in the ring, but it is not after 70)

	// --- aim_next_camera: the write when the card gets to the warp
	sl1_next_forget();
	const Axes drawn = turned(rest, 10.0 * deg, 5.0 * deg);
	const Axes n1 = turned(drawn, 2.0 * deg, 0.3 * deg);
	const Axes n2 = turned(drawn, 3.0 * deg, -0.4 * deg);
	const Axes farc = turned(drawn, 40.0 * deg, 0.0);  // (40 degrees: well past the 0.6 radian limit)
	sl1_next_hand(100, drawn, clip, here);
	Own own;
	float map[32], sentinel[32];
	own.map = map;
	memset(map, 0x5A, sizeof(map));
	memset(sentinel, 0x5A, sizeof(sentinel));
	own.rendered = drawn;
	memcpy(own.view_to_clip, clip, sizeof(own.view_to_clip));
	memcpy(own.clip_aimed, clip, sizeof(own.clip_aimed));
	own.next_after = 100;
	own.next_used = 0;
	own.next_has_pos = true;
	memcpy(own.next_pos, here, sizeof(own.next_pos));
	own.aim_next = true;
	g_next_stat = NextStat{};
	// (Nothing handed over after frame 100: nothing written, the cameras stay as the present left them.)
	assert(!aim_next_camera(own, 5000000));
	assert(memcmp(map, sentinel, sizeof(map)) == 0);
	assert(g_next_stat.none == 1 && g_next_stat.wrote == 0 && g_next_stat.newer == 0 && g_next_stat.kept == 0 && g_next_stat.too_far == 0);
	assert(own.next_used == 0);

	// Frame 102 handed over by the gate: aimed at it, with its own projection, counted as newer.
	sl1_next_hand(102, n1, clip_b, here);
	assert(aim_next_camera(own, 5001000));
	assert(own.next_used == 102 && own.aimed_us == 5001000);
	assert(memcmp(own.clip_aimed, clip_b, sizeof(own.clip_aimed)) == 0);
	float both[32];
	sl1_next_expected(both, drawn, n1, clip_b, clip, none);
	assert(memcmp(map, both, sizeof(both)) == 0);
	const double a1 = between(drawn.fwd, n1.fwd);
	assert(g_next_stat.wrote == 1 && g_next_stat.newer == 1 && g_next_stat.kept == 0 && g_next_stat.none == 1);
	// (The handed-over axes are floats, so its angle from the picture's is the same to a few 1e-5 rad.)
	assert(std::fabs(g_next_stat.newer_sum - a1) < 1e-4 && std::fabs(g_next_stat.newer_most - a1) < 1e-4);

	// The same camera again: written again, counted as the same camera.
	assert(aim_next_camera(own, 5002000));
	assert(memcmp(map, both, sizeof(both)) == 0);
	assert(g_next_stat.wrote == 2 && g_next_stat.newer == 1 && g_next_stat.kept == 1);

	// A newer camera at 104: the newest wins, counted as newer.
	sl1_next_hand(104, n2, clip_b, here);
	assert(aim_next_camera(own, 5003000));
	assert(own.next_used == 104 && own.aimed_us == 5003000);
	sl1_next_expected(both, drawn, n2, clip_b, clip, none);
	assert(memcmp(map, both, sizeof(both)) == 0);
	assert(g_next_stat.wrote == 3 && g_next_stat.newer == 2 && g_next_stat.kept == 1 &&
		std::fabs(g_next_stat.newer_sum - (a1 + between(drawn.fwd, n2.fwd))) < 2e-4 && std::fabs(g_next_stat.newer_most - std::max(a1, between(drawn.fwd, n2.fwd))) < 1e-4);

	// A camera too far from the picture's own camera (a cut, or a fast spin): refused; the cameras stay as they were.
	sl1_next_hand(106, farc, clip_b, here);
	float before_far[32];
	memcpy(before_far, map, sizeof(before_far));
	assert(!aim_next_camera(own, 5004000));
	assert(g_next_stat.too_far == 1 && g_next_stat.wrote == 3 && own.next_used == 104 && own.aimed_us == 5003000);
	assert(memcmp(map, before_far, sizeof(before_far)) == 0);

	// A frame that waited at the gate with nothing used yet (next_used 0) and gets its first camera: counted as newer.
	sl1_next_forget();
	sl1_next_hand(200, drawn, clip, here);
	sl1_next_hand(202, n1, clip, here);
	Own ownf = own;
	float mapf[32];
	ownf.map = mapf;
	memcpy(mapf, sentinel, sizeof(mapf));
	ownf.next_after = 200;
	ownf.next_used = 0;
	memcpy(ownf.clip_aimed, clip, sizeof(ownf.clip_aimed));
	g_next_stat = NextStat{};
	assert(aim_next_camera(ownf, 6000000));
	sl1_next_expected(both, drawn, n1, clip, clip, none);
	assert(memcmp(mapf, both, sizeof(both)) == 0);
	assert(g_next_stat.wrote == 1 && g_next_stat.newer == 1 && g_next_stat.kept == 0);

	// A step to where the next camera stands (23 cm): the warp moves the eye by that much as well as turning.
	sl1_next_forget();
	sl1_next_hand(200, drawn, clip, here);
	const Axes n3 = turned(drawn, 1.0 * deg, 0.0);
	const double stepped_to[3] = {here[0] + 0.20, here[1] - 0.05, here[2] + 0.10};
	sl1_next_hand(202, n3, clip, stepped_to);
	ownf.next_after = 200;
	ownf.next_used = 0;
	memcpy(ownf.next_pos, here, sizeof(ownf.next_pos));
	ownf.next_has_pos = true;
	g_next_stat = NextStat{};
	assert(aim_next_camera(ownf, 7000000));
	const double step[3] = {0.20, -0.05, 0.10};
	sl1_next_expected(both, drawn, n3, clip, clip, step);
	assert(sl1_next_close(mapf, both));
	// (It really did move the eye: the aim's translation terms are not those of a pure turn.)
	float turn_only[32];
	sl1_next_expected(turn_only, drawn, n3, clip, clip, none);
	assert(!sl1_next_close(mapf, turn_only));

	// A one-step (turn-only) warp cannot move the eye: the same stepping next camera is not taken at the gate, and
	// the cameras stay as the present wrote them. A next camera at the same place is still taken.
	{
		Own ownr = ownf;
		float mapr[32];
		ownr.map = mapr;
		memset(mapr, 0x6B, sizeof(mapr));
		float stayed_r[32];
		memcpy(stayed_r, mapr, sizeof(stayed_r));
		ownr.rotation_only = true;
		ownr.next_used = 0;
		ownr.aimed_us = 123;
		g_next_stat = NextStat{};
		assert(!aim_next_camera(ownr, 7005000));
		assert(g_next_stat.moved_off == 1 && g_next_stat.wrote == 0 && g_next_stat.kept == 0 && g_next_stat.newer == 0);
		assert(memcmp(mapr, stayed_r, sizeof(stayed_r)) == 0 && ownr.next_used == 0 && ownr.aimed_us == 123);
		sl1_next_forget();
		sl1_next_hand(200, drawn, clip, here);
		sl1_next_hand(202, n3, clip, here);
		g_next_stat = NextStat{};
		assert(aim_next_camera(ownr, 7006000));
		sl1_next_expected(both, drawn, n3, clip, clip, none);
		assert(memcmp(mapr, both, sizeof(both)) == 0);
		assert(g_next_stat.wrote == 1 && g_next_stat.moved_off == 0 && g_next_stat.newer == 1);
	}

	// A next camera's place more than a metre away is a jump, not a step: the turn only.
	sl1_next_forget();
	sl1_next_hand(200, drawn, clip, here);
	const double jumped_to[3] = {here[0] + 3.0, here[1], here[2]};
	sl1_next_hand(202, n3, clip, jumped_to);
	g_next_stat = NextStat{};
	assert(aim_next_camera(ownf, 7001000));
	sl1_next_expected(both, drawn, n3, clip, clip, none);
	assert(memcmp(mapf, both, sizeof(both)) == 0);  // (no step: the same bits as a pure turn)

	// The picture's own camera had no known place: the turn only, whatever the next camera's place is.
	sl1_next_forget();
	sl1_next_hand(200, drawn, clip, here);
	sl1_next_hand(202, n3, clip, stepped_to);
	ownf.next_has_pos = false;
	memcpy(ownf.next_pos, here, sizeof(ownf.next_pos));
	g_next_stat = NextStat{};
	assert(aim_next_camera(ownf, 7002000));
	sl1_next_expected(both, drawn, n3, clip, clip, none);
	assert(memcmp(mapf, both, sizeof(both)) == 0);

	// --- aim_again: the next camera first, the mouse only when there is none and the frame asked for it
	sl1_next_forget();
	sl1_next_hand(300, drawn, clip, here);
	sl1_next_hand(302, n3, clip, here);
	Own owna;
	float mapa[32];
	owna.map = mapa;
	owna.rendered = drawn;
	memcpy(owna.view_to_clip, clip, sizeof(owna.view_to_clip));
	memcpy(owna.clip_aimed, clip, sizeof(owna.clip_aimed));
	owna.aim_next = true;
	owna.next_after = 300;
	owna.again = true;  // (a frame with a trusted mouse calibration asks for the mouse too)
	owna.again_mouse = true;
	owna.per_count[0] = 0.001;
	owna.per_count[1] = 0.001;
	owna.base[0] = g_arrived[g_arrived_count.load() % ARRIVED].sum_x;
	owna.base[1] = g_arrived[g_arrived_count.load() % ARRIVED].sum_y;
	g_next_stat = NextStat{};
	const uint64_t final_before = g_final.count;
	uint64_t selected = 77;
	assert(aim_again(owna, 8000000, &selected));
	assert(selected == 77);  // (the mouse path was not the one that aimed)
	assert(g_final.count == final_before);
	assert(g_next_stat.wrote == 1 && g_next_stat.newer == 1);
	sl1_next_expected(both, drawn, n3, clip, clip, none);
	assert(memcmp(mapa, both, sizeof(both)) == 0);
	assert(owna.aimed_us == 8000000 && owna.next_used == 302);

	// No camera after the frame and the mouse not asked for: nothing written.
	sl1_next_forget();
	sl1_next_hand(300, drawn, clip, here);
	owna.again = false;
	owna.again_mouse = false;
	owna.next_used = 0;
	memset(mapa, 0x33, sizeof(mapa));
	float stayed[32];
	memcpy(stayed, mapa, sizeof(stayed));
	selected = 77;
	g_next_stat = NextStat{};
	assert(!aim_again(owna, 8001000, &selected));
	assert(g_next_stat.none == 1 && g_next_stat.wrote == 0 && selected == 77);
	assert(memcmp(mapa, stayed, sizeof(stayed)) == 0);

	// No camera after the frame, the mouse asked for: the mouse path runs (identity with no counts since the frame).
	owna.again = true;
	owna.again_mouse = true;
	owna.took = 0;
	owna.axes = drawn;
	owna.per_count[0] = 0;
	owna.per_count[1] = 0;
	g_next_stat = NextStat{};
	const uint64_t final_before_mouse = g_final.count;
	const double trace_was = g_final.sum;
	assert(aim_again(owna, 8002000, &selected));
	assert(g_next_stat.none == 1 && g_next_stat.wrote == 0);
	assert(g_final.count == final_before_mouse + 1 && std::fabs(g_final.sum - trace_was) < 1e-6);  // (the turn is nothing)
	assert(owna.aimed_us == 8002000);
	sl1_next_expected(both, drawn, drawn, clip, clip, none);
	assert(memcmp(mapa, both, sizeof(both)) == 0);

	// A camera too far after the frame and the mouse not asked for: nothing written either.
	sl1_next_forget();
	sl1_next_hand(300, drawn, clip, here);
	sl1_next_hand(302, farc, clip, here);
	owna.again = false;
	owna.again_mouse = false;
	owna.next_used = 0;
	memset(mapa, 0x33, sizeof(mapa));
	memcpy(stayed, mapa, sizeof(stayed));
	g_next_stat = NextStat{};
	assert(!aim_again(owna, 8003000));
	assert(g_next_stat.too_far == 1 && g_next_stat.wrote == 0 && memcmp(mapa, stayed, sizeof(stayed)) == 0);

	// A one-step warp with a trusted mouse: a next camera that steps is refused at the gate, and the mouse path aims
	// instead, a pure turn about the picture's own place (its translation terms are those of no step).
	sl1_next_forget();
	sl1_next_hand(300, drawn, clip, here);
	sl1_next_hand(302, n3, clip, stepped_to);
	{
		Own ownm;
		float mapm[32];
		ownm.map = mapm;
		ownm.rendered = drawn;
		ownm.axes = drawn;
		memcpy(ownm.view_to_clip, clip, sizeof(ownm.view_to_clip));
		memcpy(ownm.clip_aimed, clip, sizeof(ownm.clip_aimed));
		ownm.aim_next = true;
		ownm.next_after = 300;
		ownm.next_has_pos = true;
		memcpy(ownm.next_pos, here, sizeof(ownm.next_pos));
		ownm.again = true;
		ownm.again_mouse = true;
		ownm.base[0] = g_arrived[g_arrived_count.load() % ARRIVED].sum_x;
		ownm.base[1] = g_arrived[g_arrived_count.load() % ARRIVED].sum_y;
		ownm.rotation_only = true;
		g_next_stat = NextStat{};
		const uint64_t final_before_turn = g_final.count;
		assert(aim_again(ownm, 8100000));
		assert(g_next_stat.moved_off == 1 && g_next_stat.wrote == 0 && g_final.count == final_before_turn + 1);
		float turned_map[32];
		sl1_next_expected(turned_map, drawn, drawn, clip, clip, none);
		assert(memcmp(mapm, turned_map, sizeof(turned_map)) == 0);
		assert(ownm.next_used == 0 && ownm.aimed_us == 8100000);
	}

	sl1_next_forget();
	puts("PASS next camera (Streamline 1.x): newest camera after the presented frame (unusable ones skipped, ring wrap), gate write (newer/same/too far/none, projection, step and jump of the eye, a one-step warp refusing a step), next camera before mouse in aim_again");
}
