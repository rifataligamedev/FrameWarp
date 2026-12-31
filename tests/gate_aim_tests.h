#pragma once
// Offline checks for the gate's aim decision (src/gate_aim.h): next_aim (the game's next camera at the card's gate)
// and again_aim (the mouse and stick as they are at the gate). Pure inputs and outputs; no add-on state. Needs
// framewarp.cpp included first (tests/camera.cpp) for Axes and the camera math.

static bool gate_aim_near(double a, double b)
{
	return std::fabs(a - b) <= 1e-12;
}
static bool gate_aim_vec(const Vec3 &a, const Vec3 &b)
{
	return gate_aim_near(a.x, b.x) && gate_aim_near(a.y, b.y) && gate_aim_near(a.z, b.z);
}
static bool gate_aim_axes(const Axes &a, const Axes &b)
{
	return gate_aim_vec(a.right, b.right) && gate_aim_vec(a.up, b.up) && gate_aim_vec(a.fwd, b.fwd);
}
static bool gate_aim_shift(const double a[3], const double b[3])
{
	return gate_aim_near(a[0], b[0]) && gate_aim_near(a[1], b[1]) && gate_aim_near(a[2], b[2]);
}
static bool gate_aim_zero(const double a[3])
{
	return a[0] == 0.0 && a[1] == 0.0 && a[2] == 0.0;
}

static void test_gate_aim()
{
	using namespace gate_aim;
	const Axes rest = {Vec3{1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, -1, 0}};
	const double deg = 3.14159265358979323846 / 180.0;
	float clip[16] = {};
	clip[0] = 0.5625f; clip[5] = 1.0f; clip[10] = 1000.0f / 999.9f; clip[11] = 1.0f; clip[14] = -100.0f / 999.9f;
	float clip_b[16];
	memcpy(clip_b, clip, sizeof(clip_b));
	clip_b[0] = 0.7f;
	const double here[3] = {1.0, 2.0, 3.0};
	const double stepped_to[3] = {here[0] + 0.20, here[1] - 0.05, here[2] + 0.10};
	const double jumped_to[3] = {here[0] + 3.0, here[1], here[2]};
	const Axes drawn = turned(rest, 10.0 * deg, 5.0 * deg);
	const Axes n1 = turned(drawn, 2.0 * deg, 0.3 * deg);
	const Axes n2 = turned(drawn, 3.0 * deg, -0.4 * deg);

	// --- next_aim: the game's next camera for a warp aimed at it
	NextIn ni;
	ni.rendered = drawn;
	ni.axes = drawn;
	ni.lead[0] = 0.02;
	ni.lead[1] = -0.01;
	// (Nothing handed over after the frame.)
	NextOut no = next_aim(ni);
	assert(no.outcome == NextNone && !no.newer && gate_aim_zero(no.shift));
	// (A camera handed over: its projection is the aim's, the eye steps to where it stands, and it is newer.)
	ni.next.found = true;
	ni.next.index = 102;
	ni.next.has_pos = true;
	memcpy(ni.next.pos, stepped_to, sizeof(ni.next.pos));
	ni.next.axes = n1;
	memcpy(ni.next.view_to_clip, clip_b, sizeof(ni.next.view_to_clip));
	ni.has_pos = true;
	memcpy(ni.pos, here, sizeof(ni.pos));
	ni.next_used = 0;
	NextOut o = next_aim(ni);
	assert(o.outcome == NextWritten && gate_aim_axes(o.target, n1) && gate_aim_axes(o.target, ni.next.axes));
	assert(memcmp(o.clip_aimed, clip_b, sizeof(clip_b)) == 0);
	const double step[3] = {0.20, -0.05, 0.10};
	assert(gate_aim_shift(o.shift, step));
	assert(gate_aim_near(o.angle, between(drawn.fwd, n1.fwd)));
	assert(gate_aim_near(o.ahead, between(turned(ni.axes, -ni.lead[0], -ni.lead[1]).fwd, n1.fwd)));
	assert(o.newer);
	// (The same camera as the last write is kept, not counted as newer.)
	ni.next_used = 102;
	o = next_aim(ni);
	assert(o.outcome == NextWritten && !o.newer && gate_aim_axes(o.target, n1));
	// (A newer camera: newer again.)
	ni.next.index = 104;
	ni.next.axes = n2;
	o = next_aim(ni);
	assert(o.outcome == NextWritten && o.newer && gate_aim_axes(o.target, n2));
	// (Too far from the picture's camera: neither written nor moved.)
	ni.next.axes = turned(drawn, 0.61, 0.0);
	o = next_aim(ni);
	assert(o.outcome == NextTooFar);
	ni.next.axes = turned(drawn, 40.0 * deg, 0.0);
	o = next_aim(ni);
	assert(o.outcome == NextTooFar && o.angle > TOO_FAR);
	// (A jump is no step: the camera is aimed at where it turns, the eye stays; the same with no known place.)
	ni.next.axes = n1;
	memcpy(ni.next.pos, jumped_to, sizeof(ni.next.pos));
	o = next_aim(ni);
	assert(o.outcome == NextWritten && gate_aim_zero(o.shift) && gate_aim_axes(o.target, n1));
	memcpy(ni.next.pos, stepped_to, sizeof(ni.next.pos));
	ni.has_pos = false;
	o = next_aim(ni);
	assert(o.outcome == NextWritten && gate_aim_zero(o.shift));
	// (The step is decided by the picture camera's own place flag, not the next camera's: with the picture's place
	// known, a handed-over position still steps as before.)
	ni.has_pos = true;
	ni.next.has_pos = false;
	o = next_aim(ni);
	assert(o.outcome == NextWritten && gate_aim_shift(o.shift, step));
	ni.next.has_pos = true;
	// (A one-step warp cannot move the eye: a step is refused, the same place is still taken.)
	ni.rotation_only = true;
	o = next_aim(ni);
	assert(o.outcome == NextMovedOff && gate_aim_zero(o.shift));
	memcpy(ni.next.pos, here, sizeof(ni.next.pos));
	o = next_aim(ni);
	assert(o.outcome == NextWritten && gate_aim_zero(o.shift) && gate_aim_axes(o.target, n1));
	ni.rotation_only = false;

	// --- again_aim: the mouse and stick as they are at the gate
	AgainIn ai;
	ai.axes = drawn;
	ai.rendered = drawn;
	ai.per_count[0] = 0.001;
	ai.per_count[1] = 0.001;
	// (A frame that does not ask, and an add-on extra picture with neither mouse nor reads asked for.)
	assert(again_aim(ai).outcome == AgainNoAsk);
	ai.extra = true;
	assert(again_aim(ai).outcome == AgainNoAsk);
	ai.extra = false;
	// (A plain turn: the frame's own turn, measured from its camera; ahead against the game's camera.)
	ai.again = true;
	ai.turn[0] = 0.05;
	ai.turn[1] = -0.02;
	AgainOut a = again_aim(ai);
	const Axes plain_target = turned(ai.axes, ai.turn[0], ai.turn[1]);
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, plain_target));
	assert(a.turn[0] == 0.05 && a.turn[1] == -0.02);
	assert(gate_aim_zero(a.shift) && !a.delayed && a.report == 0);
	assert(gate_aim_near(a.angle, between(ai.axes.fwd, plain_target.fwd)));
	assert(gate_aim_near(a.angle_soon, a.angle));
	assert(gate_aim_near(a.ahead, between(turned(ai.axes, -ai.lead[0], -ai.lead[1]).fwd, plain_target.fwd)));
	// (The lead is measured into ahead, not turned into the target.)
	ai.lead[0] = 0.01;
	ai.lead[1] = 0.005;
	a = again_aim(ai);
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, plain_target));
	assert(gate_aim_near(a.ahead, between(turned(ai.axes, -ai.lead[0], -ai.lead[1]).fwd, plain_target.fwd)));
	assert(!gate_aim_near(a.ahead, between(ai.axes.fwd, plain_target.fwd)));
	// (Too far: the cameras stay as the present wrote them.)
	ai.turn[0] = 0.7;
	ai.turn[1] = 0.0;
	a = again_aim(ai);
	assert(a.outcome == AgainTooFar && gate_aim_axes(a.target, turned(ai.axes, 0.7, 0.0)));
	// (The stick at the gate replaces the stick's turn with its own counts since the frame's camera.)
	ai = AgainIn{};
	ai.axes = drawn;
	ai.rendered = drawn;
	ai.again = true;
	ai.turn[0] = 0.05;
	ai.turn[1] = -0.02;
	ai.stick = true;
	ai.stick_at[0] = 0.16; ai.stick_at[1] = 0.00;
	ai.stick_base[0] = 0.05; ai.stick_base[1] = -0.01;
	ai.stick_was[0] = 0.04; ai.stick_was[1] = -0.005;
	a = again_aim(ai);
	const double stick_turn[2] = {0.05 + (0.16 - 0.05) - 0.04, -0.02 + (0.00 - -0.01) - -0.005};
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, turned(ai.axes, stick_turn[0], stick_turn[1])));
	assert(gate_aim_near(a.turn[0], stick_turn[0]) && gate_aim_near(a.turn[1], stick_turn[1]));

	// (The mouse: the arrived report's counts, with the pitch kept short of straight up and down, and the report
	// echoed for the caller.)
	AgainIn mouse;
	mouse.axes = turned(rest, 0.0, 1.3);
	mouse.rendered = mouse.axes;
	mouse.again = true;
	mouse.again_mouse = true;
	mouse.lead[0] = 0.01;
	mouse.lead[1] = 0.05;
	mouse.per_count[0] = 0.001;
	mouse.per_count[1] = 0.01;
	mouse.counts[0] = 30.0;
	mouse.counts[1] = 20.0;
	mouse.report = 42;
	a = again_aim(mouse);
	const double mouse_turn[2] = {0.001 * 30.0 - 0.01, 1.4 - 1.3};
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, turned(mouse.axes, mouse_turn[0], mouse_turn[1])));
	assert(gate_aim_near(a.turn[0], mouse_turn[0]) && gate_aim_near(a.turn[1], mouse_turn[1]));
	assert(a.report == 42 && !a.delayed && a.report == mouse.report);
	// (The stick's counts add to the mouse's turn as well.)
	mouse.stick = true;
	mouse.stick_at[0] = 1.2; mouse.stick_at[1] = 0.0;
	mouse.stick_base[0] = 1.0; mouse.stick_base[1] = 0.0;
	mouse.stick_was[0] = 0.5; mouse.stick_was[1] = 0.0;
	a = again_aim(mouse);
	const double mouse_stick_turn[2] = {0.001 * 30.0 + (1.2 - 1.0) - 0.01, 1.4 - 1.3};
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, turned(mouse.axes, mouse_stick_turn[0], mouse_stick_turn[1])));
	// (A camera already past the steepest is not clamped back: its pitch is left at the frame camera's.)
	AgainIn past;
	past.axes = turned(rest, 0.0, 1.45);
	past.rendered = past.axes;
	past.again = true;
	past.again_mouse = true;
	past.per_count[1] = 0.01;
	past.counts[1] = 5.0;
	a = again_aim(past);
	assert(a.outcome == AgainWritten);
	assert(gate_aim_near(a.turn[0], 0.0) && gate_aim_near(a.turn[1], 0.0));
	assert(gate_aim_axes(a.target, past.axes));
	// (A mouse turn past the limit is refused.)
	AgainIn mouse_far;
	mouse_far.axes = drawn;
	mouse_far.rendered = drawn;
	mouse_far.again = true;
	mouse_far.again_mouse = true;
	mouse_far.per_count[0] = 0.05;
	mouse_far.counts[0] = 30.0;
	mouse_far.report = 42;
	a = again_aim(mouse_far);
	assert(a.outcome == AgainTooFar && a.report == 0 && !a.delayed);

	// (Read-as-game-reads: the count at the aim time, and the count now for angle_soon when an input delay makes
	// them differ; the report field is not echoed here.)
	AgainIn reads;
	reads.axes = turned(rest, 0.02, 0.01);
	reads.rendered = reads.axes;
	reads.again = true;
	reads.again_reads = true;
	reads.lead[0] = 0.005;
	reads.lead[1] = 0.002;
	reads.per_count[0] = 0.1;
	reads.per_count[1] = 0.1;
	reads.counts[0] = 0.03; reads.counts[1] = 0.02;
	reads.soon[0] = 0.05; reads.soon[1] = 0.01;
	reads.report = 9;
	a = again_aim(reads);
	const double reads_pitch = pitch_of(reads.axes.fwd);
	const double reads_turn[2] = {0.1 * 0.03 - 0.005, (std::fabs(reads_pitch - 0.002) < STEEPEST ? std::clamp(reads_pitch - 0.002 + 0.1 * 0.02, -STEEPEST, STEEPEST) : reads_pitch - 0.002) - reads_pitch};
	const double soon_turn[2] = {0.1 * 0.05 - 0.005, (std::fabs(reads_pitch - 0.002) < STEEPEST ? std::clamp(reads_pitch - 0.002 + 0.1 * 0.01, -STEEPEST, STEEPEST) : reads_pitch - 0.002) - reads_pitch};
	const Axes reads_target = turned(reads.axes, reads_turn[0], reads_turn[1]);
	assert(a.outcome == AgainWritten && gate_aim_axes(a.target, reads_target));
	assert(gate_aim_near(a.turn[0], reads_turn[0]) && gate_aim_near(a.turn[1], reads_turn[1]));
	assert(a.delayed && a.report == 0);
	assert(gate_aim_near(a.angle_soon, between(reads.axes.fwd, turned(reads.axes, soon_turn[0], soon_turn[1]).fwd)));
	assert(!gate_aim_near(a.angle_soon, a.angle));
	// (Counts equal to those now: no delay, angle_soon is angle.)
	reads.soon[0] = reads.counts[0];
	reads.soon[1] = reads.counts[1];
	a = again_aim(reads);
	assert(a.outcome == AgainWritten && !a.delayed && gate_aim_near(a.angle_soon, a.angle));
	// (The same clamp as the mouse path, with the counts now pushing the pitch short of the steepest.)
	AgainIn reads_clamp;
	reads_clamp.axes = turned(rest, 0.0, 1.3);
	reads_clamp.rendered = reads_clamp.axes;
	reads_clamp.again = true;
	reads_clamp.again_reads = true;
	reads_clamp.per_count[1] = 0.1;
	reads_clamp.counts[0] = 0.0; reads_clamp.counts[1] = 2.0;
	reads_clamp.soon[0] = 0.0; reads_clamp.soon[1] = 3.0;
	a = again_aim(reads_clamp);
	assert(a.outcome == AgainWritten && a.delayed);
	assert(gate_aim_near(a.turn[0], 0.0) && gate_aim_near(a.turn[1], 1.4 - 1.3));
	assert(gate_aim_near(a.angle_soon, a.angle));

	// (Movement in the warp: a step to the newest camera handed over, same or older camera number, a jump, and a
	// frozen frame's any distance.)
	AgainIn place;
	place.axes = drawn;
	place.rendered = drawn;
	place.again = true;
	place.turn[0] = 0.05;
	place.turn[1] = -0.02;
	place.place = true;
	place.handed = 7;
	memcpy(place.pos, here, sizeof(place.pos));
	const Axes place_target = turned(place.axes, place.turn[0], place.turn[1]);
	// (No newest camera handed over: the eye stays.)
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	place.next_serial = 8;
	memcpy(place.next_pos, stepped_to, sizeof(place.next_pos));
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_shift(a.shift, step));
	// (The frame was drawn with the same camera number or a newer one: no step.)
	place.next_serial = 7;
	place.next_pos[0] += 0.5;
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	place.next_serial = 6;
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	// (A jump is no step; any distance takes the whole jump; no next camera number moves nothing.)
	place.next_serial = 8;
	memcpy(place.next_pos, jumped_to, sizeof(place.next_pos));
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	place.any_distance = true;
	a = again_aim(place);
	const double jumped[3] = {3.0, 0.0, 0.0};
	assert(a.outcome == AgainWritten && gate_aim_shift(a.shift, jumped));
	place.next_serial = 0;
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	place.any_distance = false;
	// (A one-step warp refuses a movement; a pure turn is still taken.)
	place.next_serial = 8;
	memcpy(place.next_pos, stepped_to, sizeof(place.next_pos));
	place.rotation_only = true;
	a = again_aim(place);
	assert(a.outcome == AgainMovedOff && gate_aim_zero(a.shift) && gate_aim_axes(a.target, place_target));
	place.place = false;
	a = again_aim(place);
	assert(a.outcome == AgainWritten && gate_aim_zero(a.shift));
	place.rotation_only = false;
	// (A view with an arm moves the eye about its anchor, as views::displacement says.)
	place.place = true;
	place.profile.mode = views::Foot;
	place.profile.valid = true;
	place.profile.arm = Vec3{0.5, 1.2, 0.3};
	a = again_aim(place);
	double armed[3] = {};
	views::displacement(place.profile, place.rendered, place_target, armed);
	assert(armed[0] != 0.0 || armed[1] != 0.0 || armed[2] != 0.0);
	assert(a.outcome == AgainWritten && gate_aim_shift(a.shift, armed));
	// (Ahead is measured against the game's camera, whatever moved the eye.)
	assert(gate_aim_near(a.ahead, between(turned(place.axes, -place.lead[0], -place.lead[1]).fwd, place_target.fwd)));
	// (The arm's movement is refused by a one-step warp too.)
	place.rotation_only = true;
	a = again_aim(place);
	assert(a.outcome == AgainMovedOff && gate_aim_zero(a.shift));
	place.rotation_only = false;

	puts("PASS gate aim: next camera (none, too far, one-step refusal, kept/newer, step, jump, unknown place) and mouse/stick again (not asked, plain, stick, mouse pitch clamp, reads delay and angle soon, movement step/jump/any distance, arm, one-step refusal, report echo)");
}
