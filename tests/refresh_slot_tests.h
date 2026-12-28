#pragma once

// Offline checks on the extra-frames refresh-slot arithmetic: the pause a slider interval comes to on a screen's refresh,
// and the boundary sequence (snapped to the screen's own grid, never in the past, and how a held-up thread is counted).
// No screen or compositor is involved; the timing the compositor would report is the numbers given here.

namespace refresh_slot_tests
{
static void run()
{
	// 60 on a 60 Hz screen is one refresh: the period's rounding to whole microseconds is not room for another.
	assert(pace_refreshes(16667, 16666) == 16666);
	assert(pace_refreshes(16667, 16667) == 16667);
	assert(pace_refreshes(16667, 16683) == 16683); // 59.94 Hz: one refresh, 59.94 a second
	assert(pace_refreshes(16667, 8333) == 16666);  // 120 Hz: two refreshes, 60 a second (not three)
	assert(pace_refreshes(16667, 11111) == 22222); // 90 Hz: two, 45 a second
	// 60 on 144 Hz is three refreshes (48 a second); two would be 72, over the slider.
	assert(pace_refreshes(16667, 6944) == 20832);
	assert(pace_refreshes(33333, 16666) == 33332); // 30 on 60 Hz: two
	assert(pace_refreshes(33333, 6944) == 34720);  // 30 on 144 Hz: five (28.8 a second)
	assert(pace_refreshes(6944, 6944) == 6944);    // 144 on 144 Hz: one
	assert(pace_refreshes(6944, 6943) == 6943);    // (the period's rounding the other way)
	assert(pace_refreshes(6060, 6061) == 6061);    // 165 on 165 Hz: one
	assert(pace_refreshes(4166, 4167) == 4167);    // 240 on 240 Hz: one
	assert(pace_refreshes(13888, 6944) == 13888);  // 72 on 144 Hz: two
	assert(pace_refreshes(20833, 6944) == 20832);  // 48 on 144 Hz: three (four would be 36 a second)
	assert(pace_refreshes(10000, 6944) == 13888);  // 100 on 144 Hz: two (72 a second)
	assert(pace_refreshes(7142, 6944) == 6944);    // 140 on 144 Hz: one (a shortfall under the slack)
	assert(pace_refreshes(13888, 6944) == 13888 && pace_refreshes(1, 0) == 0);
	assert(pace_refreshes(16667, 1000) == 17000);  // 1000 Hz: whole refreshes up
	assert(pace_refreshes(2777, 1000) == 3000);    // 360 on 1000 Hz: three
	// Boundaries, 60 Hz with one at 1.0 s.
	RefreshSlots slots{16667, 1000000};
	bool skipped = true;
	// (None yet: the first boundary ahead.)
	assert(next_boundary(slots, 16667, 0, 1000000 + 16666, skipped) == 1000000 + 16667 && !skipped);
	const uint64_t from = 1000000 + 16667;
	// (The rhythm from the last picture's boundary.)
	assert(next_boundary(slots, 16667, from, from, skipped) == from + 16667 && !skipped);
	assert(next_boundary(slots, 16667, from, from + 500, skipped) == from + 16667 && !skipped);
	assert(next_boundary(slots, 33334, from, from + 20000, skipped) == from + 33334 && !skipped);
	// (Held up a millisecond past the boundary it was for: counted, and the next boundary ahead is taken.)
	assert(next_boundary(slots, 16667, from, from + 16667 + 1000, skipped) == from + 2 * 16667 && skipped);
	// (A moment short of it: not held up, and the same boundary is still ahead.)
	skipped = true;
	assert(next_boundary(slots, 16667, from, from + 16667 - 1, skipped) == from + 16667 && !skipped);
	// (The compositor's grid a little off the rhythm's own: the boundary ahead is the screen's.)
	slots.at_us += 3;
	assert(next_boundary(slots, 16667, from, from + 500, skipped) == from + 16667 + 3 && !skipped);
	// (A long hold-up: still counted, and the next boundary ahead, never one in the past.)
	const uint64_t next = next_boundary(slots, 16667, from, from + 100000, skipped);
	assert(skipped && next > from + 100000 && next == 1000003 + (next - 1000003) / 16667 * 16667);
	puts("PASS extra frames refresh slots: slider interval to whole refreshes, boundary rhythm, hold-ups, grid snapping");
}
}
