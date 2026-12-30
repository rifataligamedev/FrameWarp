// Offline logic tests: only the add-on's pure headers (src/base_cap.h, src/pc_latency.h, src/spaced_2x.h,
// src/movement_predict.h). This program does not include or compile src/framewarp.cpp and needs no ReShade,
// Streamline, D3D12 or device. Built by tests\run.bat and build\local_test.cmd into build\logic_test.exe.
// The add-on's use of these headers is tested in tests/camera.cpp.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/base_cap.h"
#include "../src/pc_latency.h"
#include "../src/spaced_2x.h"
#include "../src/movement_predict.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "base_cap_tests.h"
#include "pc_latency_tests.h"
#include "spaced_2x_tests.h"
#include "movement_predict_tests.h"

int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	cap_tests::run();
	test_turn_latency();
	test_spaced_2x();
	movement_predict_tests::run();
	return 0;
}
