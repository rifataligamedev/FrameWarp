#pragma once
// Offline replay of the option B movement predictor (src/movement_predict.h) over simulated profiles built from
// step sizes measured on Bright Memory: Infinite (docs/research/movement-reprojection.md, section 11): a run from
// rest to a stop, a Shift dash out of a run, standing still, a diagonal run and a run that turns 10 degrees twice.
// For every frame the predictor sees the position so far and is asked where the camera will be 15, 20 or 27 ms
// later, measured to GPU warp completion (the GPU gate's aim, 14.0-15.0 ms after the present plus the 0.7 ms turn
// warp; with the depth path's 5.8-10.2 ms added for moving the eye, 20 and 27 ms); display comes later and is not
// modelled. The "modelled place" at the horizon is the next measured step extended over the horizon, assuming the
// step in progress continues unchanged; it is an extrapolation, not a measured camera position. Each guess is also
// set against leaving the picture at the frame's own position (the stale picture): the next step times the
// horizon. Arithmetic only: no device, no game.

#include "../src/movement_predict.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace movement_predict_tests
{
// 30 fps (the measured session); the 1920 px wide picture with a 90 degree field of view has a focal length of 960 px.
static constexpr double FRAME_US = 1e6 / 30.0, FOCAL_PX = 960.0;
static constexpr double HORIZONS_US[3] = {15000.0, 20000.0, 27000.0};

struct Replay
{
	int open = 0, frames = 0, worse = 0;
	double worst_cm = 0;        // worst guess against the modelled place, on gate-open frames
	double stale_worst_cm = 0;  // worst error of leaving the picture at the frame's own position (no predictor)
	double worse_most_cm = 0;   // most a guess was further off than the stale picture would have been
	double mean_with_cm = 0, mean_without_cm = 0;  // over all frames: with the predictor (closed = stale) and without
};

using Dir = std::array<double, 3>;
using Steps = std::vector<double>;
using Dirs = std::vector<Dir>;

static Dirs all_along(const Steps &steps, const Dir &d)
{
	return Dirs(steps.size(), d);
}

// Positions start at the origin and step along each frame's unit direction by that frame's measured step, in cm.
static Replay replay(const Steps &steps, const Dirs &dirs, double horizon_us)
{
	Replay r;
	r.frames = static_cast<int>(steps.size());
	assert(dirs.size() == steps.size());
	movepredict::Predictor p;
	double pos[3] = {};
	const double part = horizon_us / FRAME_US;
	double sum_with = 0, sum_without = 0;
	for (size_t n = 0; n < steps.size(); n++)
	{
		const Dir &dir = dirs[n];
		p.add(pos, static_cast<double>(n) * FRAME_US);
		double truth[3], stale = 0;
		for (int k = 0; k < 3; k++)
		{
			truth[k] = pos[k] + dir[k] * steps[n] * part;
			stale += (truth[k] - pos[k]) * (truth[k] - pos[k]);
		}
		stale = std::sqrt(stale);
		r.stale_worst_cm = std::max(r.stale_worst_cm, stale);
		double err = stale, pred[3];
		if (p.predict(horizon_us, pred))
		{
			r.open++;
			double e2 = 0;
			for (int k = 0; k < 3; k++)
				e2 += (pred[k] - truth[k]) * (pred[k] - truth[k]);
			err = std::sqrt(e2);
			r.worst_cm = std::max(r.worst_cm, err);
			if (err > stale + 1e-12)
			{
				r.worse++;
				r.worse_most_cm = std::max(r.worse_most_cm, err - stale);
			}
		}
		sum_with += err;
		sum_without += stale;
		for (int k = 0; k < 3; k++)
			pos[k] += dir[k] * steps[n];
	}
	r.mean_with_cm = sum_with / r.frames;
	r.mean_without_cm = sum_without / r.frames;
	return r;
}

static double px_at(double cm, double metres)
{
	return cm / 100.0 / metres * FOCAL_PX;
}

static void report(const char *name, const Replay &r, double horizon_us)
{
	printf("movement predictor replay: %-8s %2.0f ms ahead: gate open %2d of %2d frames; guess worst %.3f cm (%.2f px at 2 m, %.2f px at 20 m), "
		"stale worst %.3f cm (%.2f px at 2 m, %.2f px at 20 m); mean error %.3f cm against %.3f cm without; guess worse than stale on %d frames\n",
		name, horizon_us / 1000.0, r.open, r.frames, r.worst_cm, px_at(r.worst_cm, 2.0), px_at(r.worst_cm, 20.0), r.stale_worst_cm,
		px_at(r.stale_worst_cm, 2.0), px_at(r.stale_worst_cm, 20.0), r.mean_with_cm, r.mean_without_cm, r.worse);
}

static bool close_to(double a, double b, double tol = 1e-3)
{
	return std::fabs(a - b) <= tol;
}

static void run()
{
	const Dir along_x = {1, 0, 0}, diagonal = {0.6, 0, 0.8};
	// The stale error and every guess error grow in proportion to the horizon (the horizon is a share of the frame),
	// so 20 and 27 ms are 4/3 and 9/5 of the 15 ms figures and the sums and means scale with them.
	const double scale[3] = {1.0, 20.0 / 15.0, 27.0 / 15.0};

	// W held from rest: four frames to speed, twenty at 16.65 cm (5 m/s), about eight frames to rest.
	Steps run_steps = {0, 0, 0, 0, 0, 4.55, 9.10, 13.64, 16.64};
	run_steps.insert(run_steps.end(), 20, 16.65);
	run_steps.insert(run_steps.end(), {8.92, 4.77, 2.50, 1.32, 0.76, 0.47, 0.10, 0.08, 0.04, 0.02, 0, 0, 0, 0, 0});
	assert(run_steps.size() == 44);
	const Dirs run_dirs = all_along(run_steps, along_x);
	for (int i = 0; i < 3; i++)
	{
		const Replay r = replay(run_steps, run_dirs, HORIZONS_US[i]);
		report("run", r, HORIZONS_US[i]);
		// Open only over the steady part (the last two steps before each frame), closed through the ramp and the stop.
		assert(r.open == 20 && r.worse == 0 && r.worse_most_cm == 0);
		// Worst guess: the frame before the first stop step, where the newest speed was 16.65 cm a frame and the next
		// step was 8.92 cm (7.73 cm apart, 0.45 of the step at 15 ms). Stale there and on the steady frames: 16.65 cm.
		assert(close_to(r.worst_cm, 3.4785 * scale[i]) && close_to(r.stale_worst_cm, 7.4925 * scale[i]));
		assert(close_to(px_at(r.worst_cm, 2.0), 16.70 * scale[i], 0.01) && close_to(px_at(r.worst_cm, 20.0), 1.67 * scale[i], 0.01));
		assert(close_to(px_at(r.stale_worst_cm, 2.0), 35.96 * scale[i], 0.01) && close_to(px_at(r.stale_worst_cm, 20.0), 3.60 * scale[i], 0.01));
		// Mean over all 44 frames: 0.802 cm against 4.049 cm at 15 ms.
		assert(close_to(r.mean_with_cm, 0.802 * scale[i], 0.002) && close_to(r.mean_without_cm, 4.049 * scale[i], 0.002));
	}

	// Shift dash out of a steady run: 130.2 cm in its first frame, decaying back to the run over about ten frames.
	Steps dash_steps(10, 16.65);
	dash_steps.insert(dash_steps.end(), {130.2, 98.1, 80.5, 65.6, 53.5, 43.8, 36.2, 29.1, 24.1, 19.9, 17.7, 17.7, 17.6, 16.7});
	dash_steps.insert(dash_steps.end(), 5, 16.65);
	assert(dash_steps.size() == 29);
	const Dirs dash_dirs = all_along(dash_steps, along_x);
	for (int i = 0; i < 3; i++)
	{
		const Replay r = replay(dash_steps, dash_dirs, HORIZONS_US[i]);
		report("dash", r, HORIZONS_US[i]);
		// Open on the nine frames of the run before the dash (the dash's own first frame is still guessed as a run step)
		// and on the seven frames where the tail has settled back to 17.7, 17.6, 16.7, 16.65; closed over the decay.
		assert(r.open == 16 && r.worse == 0 && r.worse_most_cm == 0);
		// Worst guess: the dash's first frame, guessed 16.65 cm and stepped 130.2 cm (113.55 cm apart, 0.45 of the step
		// at 15 ms); stale there is the full 130.2 cm step.
		assert(close_to(r.worst_cm, 51.0975 * scale[i]) && close_to(r.stale_worst_cm, 58.59 * scale[i]));
		assert(close_to(px_at(r.worst_cm, 2.0), 245.27 * scale[i], 0.05) && close_to(px_at(r.worst_cm, 20.0), 24.53 * scale[i], 0.01));
		assert(close_to(px_at(r.stale_worst_cm, 2.0), 281.23 * scale[i], 0.05) && close_to(px_at(r.stale_worst_cm, 20.0), 28.12 * scale[i], 0.01));
		// Mean over all 29 frames: 9.839 cm against 13.972 cm at 15 ms.
		assert(close_to(r.mean_with_cm, 9.839 * scale[i], 0.01) && close_to(r.mean_without_cm, 13.972 * scale[i], 0.01));
	}

	// Standing still: the gate never opens, and the errors are nothing either way.
	const Steps stand_steps(30, 0.0);
	const Dirs stand_dirs = all_along(stand_steps, along_x);
	for (int i = 0; i < 3; i++)
	{
		const Replay r = replay(stand_steps, stand_dirs, HORIZONS_US[i]);
		report("stand", r, HORIZONS_US[i]);
		assert(r.open == 0 && r.worse == 0 && r.worst_cm == 0 && r.stale_worst_cm == 0 && r.mean_with_cm == 0 && r.mean_without_cm == 0);
	}
	// A shut gate leaves the caller's buffer alone.
	{
		movepredict::Predictor p;
		for (int i = 0; i < 5; i++)
		{
			const double at_rest[3] = {static_cast<double>(i), 0, 0};
			p.add(at_rest, i * FRAME_US);
		}
		double out[3] = {-1, -1, -1};
		assert(!p.gate() && !p.predict(15000.0, out) && out[0] == -1 && out[1] == -1 && out[2] == -1);
	}

	// A diagonal run (all three axes are combined in the predictor): steady, so the guess is exact.
	const Steps diagonal_steps(15, 16.65);
	const Dirs diagonal_dirs = all_along(diagonal_steps, diagonal);
	for (int i = 0; i < 3; i++)
	{
		const Replay r = replay(diagonal_steps, diagonal_dirs, HORIZONS_US[i]);
		report("diagonal", r, HORIZONS_US[i]);
		assert(r.open == 13 && r.worse == 0 && r.worst_cm < 1e-9);
		assert(close_to(r.mean_with_cm, 0.999 * scale[i], 0.002) && close_to(r.mean_without_cm, 7.4925 * scale[i], 0.002));
	}

	// A run that turns 10 degrees twice, five frames each: the gate closes on the frame the turn happens (its newest
	// step and the one before point 10 degrees apart, cosine 0.985 against the 0.995 needed) and opens again after.
	const double turn = 10.0 * 3.14159265358979323846 / 180.0;
	const Steps turn_steps(20, 16.65);
	Dirs turn_dirs(10, along_x);
	turn_dirs.insert(turn_dirs.end(), 5, Dir{std::cos(turn), 0, std::sin(turn)});
	turn_dirs.insert(turn_dirs.end(), 5, Dir{std::cos(2 * turn), 0, std::sin(2 * turn)});
	for (int i = 0; i < 3; i++)
	{
		const Replay r = replay(turn_steps, turn_dirs, HORIZONS_US[i]);
		report("turn", r, HORIZONS_US[i]);
		// Open n = 2..10 (9), 12..15 (4), 17..19 (3); closed n = 11 and 16, the two turn frames.
		assert(r.open == 16 && r.worse == 0);
		// Worst guess: the frame before each turn, where the game turned 10 degrees and the guess ran straight on
		// (2 * sin(5 degrees) * 16.65 cm = 2.902 cm apart, 0.45 of the step at 15 ms: 1.306 cm). Stale: 16.65 cm.
		const double across = 2.0 * std::sin(turn / 2.0) * 16.65;
		assert(close_to(r.worst_cm, across * 0.45 * scale[i], 0.002) && close_to(r.stale_worst_cm, 7.4925 * scale[i]));
		assert(close_to(px_at(r.worst_cm, 2.0), 6.27 * scale[i], 0.01) && close_to(px_at(r.worst_cm, 20.0), 0.63 * scale[i], 0.01));
		assert(close_to(r.mean_with_cm, 1.629 * scale[i], 0.002) && close_to(r.mean_without_cm, 7.4925 * scale[i], 0.002));
	}

	// A frame's own camera for the guess (zero horizon) is the newest sample itself; samples with no time between them
	// close the gate.
	{
		movepredict::Predictor p;
		for (int i = 0; i < 4; i++)
		{
			const double at_pos[3] = {i * 16.65, 0, 0};
			p.add(at_pos, i * FRAME_US);
		}
		double out[3] = {};
		assert(p.predict(0.0, out) && p.gate());
		assert(out[0] == 3 * 16.65 && out[1] == 0 && out[2] == 0);
		p.add(out, 3 * FRAME_US);
		assert(!p.gate());
	}

	puts("PASS movement predictor replay: gate closed on standing, start ramp, stop, dash decay and turns; open on steady runs; "
		"guess and stale errors 15, 20 and 27 ms ahead on run and dash at 2 m and 20 m; never worse than the stale picture");
}
}  // namespace movement_predict_tests
