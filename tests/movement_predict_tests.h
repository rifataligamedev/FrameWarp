#pragma once
// Offline replay of the option B movement predictor (src/movement_predict.h) over the profiles measured on
// Bright Memory: Infinite (docs/research/movement-reprojection.md, section 11): a run from rest to a stop, a Shift
// dash out of a run, standing still, a diagonal run and a run that turns 10 degrees twice. For every frame the
// predictor sees the position so far and is asked where the camera will be 1 ms and 16 ms later; the true place is
// the game's next position along the frame's own step. Arithmetic only: no device, no game.

#include "../src/movement_predict.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace movement_predict_tests
{
// 30 fps (the measured session); the 1920 px wide picture with a 90 degree field of view has a focal length of 960 px.
static constexpr double FRAME_US = 1e6 / 30.0, FOCAL_PX = 960.0;

struct Replay
{
	int open = 0;
	int frames = 0;
	double worst_cm = 0, worst_px_2m = 0, worst_px_20m = 0;
};

// Positions start at the origin and step along `dir` (a unit vector) by each frame's measured step, in cm.
static Replay replay(const std::vector<double> &steps, const double dir[3], double horizon_us)
{
	Replay r;
	r.frames = static_cast<int>(steps.size());
	movepredict::Predictor p;
	double pos[3] = {};
	const double part = horizon_us / FRAME_US;
	for (size_t n = 0; n < steps.size(); n++)
	{
		p.add(pos, static_cast<double>(n) * FRAME_US);
		double pred[3];
		if (p.predict(horizon_us, pred))
		{
			r.open++;
			double e2 = 0;
			for (int k = 0; k < 3; k++)
			{
				const double truth = pos[k] + dir[k] * steps[n] * part;
				const double d = pred[k] - truth;
				e2 += d * d;
			}
			r.worst_cm = std::max(r.worst_cm, std::sqrt(e2));
		}
		for (int k = 0; k < 3; k++)
			pos[k] += dir[k] * steps[n];
	}
	r.worst_px_2m = r.worst_cm / 100.0 / 2.0 * FOCAL_PX;
	r.worst_px_20m = r.worst_cm / 100.0 / 20.0 * FOCAL_PX;
	return r;
}

static void report(const char *name, const Replay &r, double horizon_us)
{
	printf("movement predictor replay: %-9s %2.0f ms ahead: gate open on %d of %d frames, worst %.3f cm (%.2f px at 2 m, %.2f px at 20 m)\n",
		name, horizon_us / 1000.0, r.open, r.frames, r.worst_cm, r.worst_px_2m, r.worst_px_20m);
}

static bool close_to(double a, double b, double tol = 1e-3)
{
	return std::fabs(a - b) <= tol;
}

static void run()
{
	const double along_x[3] = {1, 0, 0}, diagonal[3] = {0.6, 0, 0.8};

	// W held from rest: four frames to speed, twenty at 16.65 cm (5 m/s), about eight frames to rest.
	std::vector<double> run_steps = {0, 0, 0, 0, 0, 4.55, 9.10, 13.64, 16.64};
	run_steps.insert(run_steps.end(), 20, 16.65);
	run_steps.insert(run_steps.end(), {8.92, 4.77, 2.50, 1.32, 0.76, 0.47, 0.10, 0.08, 0.04, 0.02, 0, 0, 0, 0, 0});
	assert(run_steps.size() == 44);
	const Replay run_1 = replay(run_steps, along_x, 1000.0), run_16 = replay(run_steps, along_x, 16000.0);
	report("run", run_1, 1000.0);
	report("run", run_16, 16000.0);
	// Open only over the steady part (the last two steps before each frame), closed through the ramp and the stop.
	assert(run_1.open == 20 && run_16.open == 20);
	// Worst 1 ms: the stop's first frame, where the newest guess was 16.65 cm and the true step 8.92 cm.
	assert(close_to(run_1.worst_cm, 7.73 * 0.03) && close_to(run_1.worst_px_2m, 1.113, 0.01) && close_to(run_1.worst_px_20m, 0.111, 0.01));
	assert(close_to(run_16.worst_cm, 7.73 * 0.48) && close_to(run_16.worst_px_2m, 17.81, 0.01) && close_to(run_16.worst_px_20m, 1.78, 0.01));

	// Shift dash out of a steady run: 130.2 cm in its first frame, decaying back to the run over about ten frames.
	std::vector<double> dash_steps(10, 16.65);
	dash_steps.insert(dash_steps.end(), {130.2, 98.1, 80.5, 65.6, 53.5, 43.8, 36.2, 29.1, 24.1, 19.9, 17.7, 17.7, 17.6, 16.7});
	dash_steps.insert(dash_steps.end(), 5, 16.65);
	assert(dash_steps.size() == 29);
	const Replay dash_1 = replay(dash_steps, along_x, 1000.0), dash_16 = replay(dash_steps, along_x, 16000.0);
	report("dash", dash_1, 1000.0);
	report("dash", dash_16, 16000.0);
	// Open on the nine frames of the run before the dash (the dash's own first frame is still guessed as a run step)
	// and on the seven frames where the tail has settled back to 17.7, 17.6, 16.7, 16.65; closed over the decay.
	assert(dash_1.open == 16 && dash_16.open == 16);
	// Worst 1 ms: the dash's first frame, guessed 16.65 cm but stepped 130.2 cm.
	assert(close_to(dash_1.worst_cm, 113.55 * 0.03) && close_to(dash_1.worst_px_2m, 16.35, 0.01) && close_to(dash_1.worst_px_20m, 1.64, 0.01));
	assert(close_to(dash_16.worst_cm, 113.55 * 0.48) && close_to(dash_16.worst_px_2m, 261.6, 0.05) && close_to(dash_16.worst_px_20m, 26.16, 0.01));

	// Standing still: the gate never opens.
	const std::vector<double> stand_steps(30, 0.0);
	const Replay stand = replay(stand_steps, along_x, 1000.0);
	report("stand", stand, 1000.0);
	assert(stand.open == 0 && stand.worst_cm == 0);
	// And a shut gate leaves the caller's buffer alone.
	{
		movepredict::Predictor p;
		for (int i = 0; i < 5; i++)
		{
			const double at_rest[3] = {static_cast<double>(i), 0, 0};
			p.add(at_rest, i * FRAME_US);
		}
		double out[3] = {-1, -1, -1};
		assert(!p.gate() && !p.predict(1000.0, out) && out[0] == -1 && out[1] == -1 && out[2] == -1);
	}

	// A diagonal run (all three axes are combined in the predictor): steady, so the guess is exact.
	const std::vector<double> diagonal_steps(15, 16.65);
	const Replay diag = replay(diagonal_steps, diagonal, 1000.0);
	report("diagonal", diag, 1000.0);
	assert(diag.open == 13 && diag.worst_cm < 1e-9);

	// A run that turns 10 degrees twice, five frames each: the gate closes on the frame the turn happens (its newest
	// step and the one before point 10 degrees apart, cosine 0.985 against the 0.995 needed) and opens again after.
	const double turn = 10.0 * 3.14159265358979323846 / 180.0;
	const double dir1[3] = {std::cos(turn), 0, std::sin(turn)};
	const double dir2[3] = {std::cos(2 * turn), 0, std::sin(2 * turn)};
	const int turn_frames = 20;  // 10 straight, 5 at 10 degrees, 5 at 20 degrees
	// replay() takes one direction, so walk this profile by hand.
	{
		movepredict::Predictor p;
		double pos[3] = {};
		int open = 0;
		double worst = 0;
		for (int n = 0; n < turn_frames; n++)
		{
			const double *dir = n < 10 ? along_x : n < 15 ? dir1 : dir2;
			p.add(pos, static_cast<double>(n) * FRAME_US);
			double pred[3];
			if (p.predict(1000.0, pred))
			{
				open++;
				const double part = 1000.0 / FRAME_US;
				double e2 = 0;
				for (int k = 0; k < 3; k++)
				{
					const double d = pred[k] - (pos[k] + dir[k] * 16.65 * part);
					e2 += d * d;
				}
				worst = std::max(worst, std::sqrt(e2));
			}
			for (int k = 0; k < 3; k++)
				pos[k] += dir[k] * 16.65;
		}
		printf("movement predictor replay: %-9s  1 ms ahead: gate open on %d of %d frames, worst %.3f cm (%.2f px at 2 m, %.2f px at 20 m)\n",
			"turn", open, turn_frames, worst, worst / 100.0 / 2.0 * FOCAL_PX, worst / 100.0 / 20.0 * FOCAL_PX);
		// Open n = 2..10 (9), 12..15 (4), 17..19 (3); closed n = 11 and 16, the two turn frames.
		assert(open == 16);
		// Worst 1 ms: the frame before each turn, where the game turned 10 degrees and the guess ran straight on.
		assert(close_to(worst, 2.0 * std::sin(turn / 2.0) * 16.65 * 0.03, 0.002));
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
		"worst error 1 ms and 16 ms ahead on run and dash, at 2 m and 20 m");
}
}  // namespace movement_predict_tests
