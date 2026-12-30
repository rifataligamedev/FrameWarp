#pragma once
// Pure logic tests for src/pc_latency.h: the turn latency tracker. Built into build\logic_test.exe without
// framewarp.cpp.

static void test_turn_latency()
{
	// Three pictures, each consuming one report. A later warp can use
	// older input. Its timestamp already includes the applied delay.
	pc_latency::Tracker t;
	for (bool flip : {false,true})
	for (uint64_t delay : {0ull,12000ull})
	{
		t.reset(0, 100);
		t.present(true, 1, 0, 0, 1000);
		for (unsigned n = 1; n <= 3; ++n)
		{
			const uint64_t now = n * 20000 + delay + 5000;
			t.present(true, n+1, n, n, now);
			t.observe(n, flip ? now-1000 : 0, now,
				[](uint64_t n) { return n; },
				[delay](uint64_t n) { return n*20000 + delay + 2000; },
				[](uint64_t n) { return n*20000; });
		}
		const auto r = t.sample(100000);
		assert(r.us == (flip ? 4000 : 2000)+delay && r.flip == flip);
		assert(!t.sample(600000).us);
	}
	puts("PASS turn latency includes applied delay once for GPU and refresh estimates");
}
