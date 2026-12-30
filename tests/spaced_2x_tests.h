#pragma once
// Pure logic tests for src/spaced_2x.h: the marker phase tracker. Built into build\logic_test.exe without
// framewarp.cpp. The add-on's use of it (load_fg_timing, on_dlssg_set_options, observe_spaced, spaced_camera) is
// tested in tests/camera.cpp.

static void test_spaced_2x()
{
	using namespace spaced_2x;
	// Both directions of a transient marker shift, including across token wrap.
	for (int separation = 1; separation <= 6; ++separation)
	for (int shift : {-1,1})
	{
		Tracker t;
		unsigned n = 0;
		for (int i = 0; i < 30; ++i)
		{
			const int count = 2 + (i == 12 ? shift : i == 12+separation ? -shift : 0);
			for (int j = 0; j < count; ++j, ++n)
			{
				const Picture p = t.observe(0xfffffff0u + i, 1+n*9250+(n%3)*230);
				if (n >= 16) assert(p.active && p.step != unknown && 2*i+p.step == int(n));
			}
		}
		assert(t.observe(14,900000).step == unknown);
	}
	puts("PASS spaced 2x marker phases: transient shifts both ways, token wrap, reset on a gap");
}
