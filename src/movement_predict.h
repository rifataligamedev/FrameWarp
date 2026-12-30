#pragma once
// Option B of the movement reprojection note (docs/research/movement-reprojection.md): where the camera's place
// would be a little after the frame's own camera, guessed from the last positions the game handed over. Only a
// straight steady run is guessed: the last two steps (three samples) must agree in direction and speed and be in
// the run range (at 30 fps a run is 16.65 cm a frame, 5 m/s). Ramps, stops, dashes and turns close the gate.
// Pure arithmetic; nothing in the add-on calls it yet.

#include <algorithm>
#include <cmath>

namespace movepredict
{
struct Predictor
{
	static constexpr int KEEP = 4;
	// A run is 500 cm a second; the range keeps standing drift and the dash (3900 cm a second at its first frame) out.
	static constexpr double SLOWEST = 150.0, FASTEST = 1200.0;
	static constexpr double AGREE = 0.10;      // the two speeds may differ by this much of the faster one
	static constexpr double STRAIGHT = 0.995;  // cosine between the two step directions (about 5.7 degrees)

	double pos[KEEP][3] = {};
	double at[KEEP] = {};  // microseconds
	int count = 0;

	void add(const double p[3], double at_us)
	{
		for (int i = 0; i + 1 < KEEP; i++)
		{
			for (int k = 0; k < 3; k++)
				pos[i][k] = pos[i + 1][k];
			at[i] = at[i + 1];
		}
		for (int k = 0; k < 3; k++)
			pos[KEEP - 1][k] = p[k];
		at[KEEP - 1] = at_us;
		if (count < KEEP)
			count++;
	}

	// Open only while the last two steps agree in direction and speed and both are run speed. Gives the newest speed
	// (cm a second) when asked.
	bool gate(double speed[3] = nullptr) const
	{
		if (count < 3)
			return false;
		const double *const a = pos[KEEP - 3], *const b = pos[KEEP - 2], *const c = pos[KEEP - 1];
		const double dt_a = at[KEEP - 2] - at[KEEP - 3], dt_b = at[KEEP - 1] - at[KEEP - 2];
		if (!(dt_a > 0) || !(dt_b > 0))
			return false;
		double va[3], vb[3], la = 0, lb = 0, dot = 0;
		for (int k = 0; k < 3; k++)
		{
			va[k] = (b[k] - a[k]) / dt_a * 1e6;
			vb[k] = (c[k] - b[k]) / dt_b * 1e6;
			la += va[k] * va[k];
			lb += vb[k] * vb[k];
			dot += va[k] * vb[k];
		}
		la = std::sqrt(la);
		lb = std::sqrt(lb);
		if (la < SLOWEST || lb < SLOWEST || la > FASTEST || lb > FASTEST)
			return false;
		if (std::fabs(la - lb) > AGREE * std::max(la, lb))
			return false;
		if (dot < STRAIGHT * la * lb)
			return false;
		if (speed != nullptr)
			for (int k = 0; k < 3; k++)
				speed[k] = vb[k];
		return true;
	}

	// Where the camera's place would be horizon_us after the newest sample. False when the gate is closed.
	bool predict(double horizon_us, double out[3]) const
	{
		double v[3];
		if (!gate(v))
			return false;
		for (int k = 0; k < 3; k++)
			out[k] = pos[KEEP - 1][k] + v[k] * horizon_us * 1e-6;
		return true;
	}
};
}  // namespace movepredict
