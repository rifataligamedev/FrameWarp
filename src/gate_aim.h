#pragma once
// The gate's decision about a warp's aim: when the card gets to the warp, the cameras the present wrote may be
// written once more, at the game's own next camera (Streamline 1.x) or at the mouse and stick as they are when the
// card gets there. This header holds that decision alone: what goes in, what comes out, and the arithmetic between
// them. aim_next_camera and aim_again in framewarp.cpp gather the inputs through the add-on's locks and globals,
// build the two cameras' matrices from the result, and write the warp's aim and the log counters.
//
// Pure arithmetic: no locks, no add-on state, no logging. Included by framewarp.cpp after Axes and the camera math
// (turned, between, pitch_of, stepped) and after camera_profiles.h (views::displacement). Movement is decided here
// as far as it was before: the eye moves to where the newest camera the game handed over stands (stepped(), or the
// whole distance for a frozen frame), and views::displacement moves it about the profile's arm. The option B
// predictor (src/movement_predict.h) is not used here yet.

namespace gate_aim
{
// The furthest the gate's camera may be from the picture's camera, in radians: past that it is a cut or a spin, and
// the cameras stay as the present wrote them. (The present uses the same limit in warp_at_present.)
static constexpr double TOO_FAR = 0.6;
// The pitch stops short of straight up and down, as the game's does.
static constexpr double STEEPEST = 1.4;

// The newest camera the game handed over for a frame after the one presented (newest_camera_after, under g_lock).
struct NextCamera
{
	bool found = false;      // one was handed over after the frame (the fields below are then its own)
	uint32_t index = 0;
	bool has_pos = false;    // where it stands is known
	double pos[3] = {};
	Axes axes = {};
	float view_to_clip[16] = {};
};

// What aiming at the game's own next camera is decided by: the camera found, and the frame's own state.
struct NextIn
{
	NextCamera next;
	Axes rendered = {};          // the camera the picture was drawn with
	Axes axes = {};              // the frame's own camera (aim_ahead is measured from its lead)
	double lead[2] = {};         // how far ahead of the game's own camera the frame was drawn
	bool rotation_only = false;  // a one-step warp (no depth): the eye cannot move
	bool has_pos = false;        // the picture's own camera's place is known
	double pos[3] = {};          // where the picture's own camera stands
	uint32_t next_used = 0;      // the next camera last written (0: none)
};

enum NextOutcome
{
	NextNone,      // none handed over after the frame
	NextTooFar,    // too far from the picture's camera (TOO_FAR or more): the cameras stay as written
	NextMovedOff,  // it stands somewhere else and the warp cannot move the eye: the cameras stay as written
	NextWritten
};

// What the next-camera aim decides (see aim_next_camera).
struct NextOut
{
	NextOutcome outcome = NextNone;
	Axes target = {};            // the camera aimed at (NextWritten)
	float clip_aimed[16] = {};   // its projection
	double shift[3] = {};        // where it stands from the picture's camera (0 when unknown or a jump)
	double ahead = 0;            // how far ahead of the game's own camera the aim is (radians)
	double angle = 0;            // from the picture's camera to the next camera (radians)
	bool newer = false;          // it is not the next camera last written
};

// The next camera for a warp aimed at it: none handed over, too far from the picture's camera, or a step refused for
// a one-step warp, writes nothing. Otherwise the camera is the target, the eye is moved to where that camera stands
// if that is a step (stepped(); with the picture's place unknown, or for a jump, it stays), and the aim is counted as
// newer or kept (the same camera as the last write). (Was aim_next_camera.)
static NextOut next_aim(const NextIn &in)
{
	NextOut out;
	if (!in.next.found)
	{
		out.outcome = NextNone;
		return out;
	}
	const Axes drawn = in.rendered;
	const double angle = between(drawn.fwd, in.next.axes.fwd);
	out.angle = angle;
	// (Too far: the cameras stay as they were written at the present.)
	if (!(angle < TOO_FAR))
	{
		out.outcome = NextTooFar;
		return out;
	}
	double moved[3] = {};
	if (in.has_pos)
		stepped(in.pos, in.next.pos, moved);
	// (A warp that maps each pixel's ray in one step, with no depth, cannot move the eye: a next camera that stands
	// somewhere else is not taken at the gate. The cameras stay as the present wrote them; a frame that asked for
	// the mouse too is aimed again by it in aim_again, which keeps the eye in place.)
	if (in.rotation_only && (moved[0] != 0 || moved[1] != 0 || moved[2] != 0))
	{
		out.outcome = NextMovedOff;
		return out;
	}
	out.outcome = NextWritten;
	out.target = in.next.axes;
	memcpy(out.clip_aimed, in.next.view_to_clip, sizeof(out.clip_aimed));
	out.shift[0] = moved[0];
	out.shift[1] = moved[1];
	out.shift[2] = moved[2];
	out.ahead = between(turned(in.axes, -in.lead[0], -in.lead[1]).fwd, in.next.axes.fwd);
	out.newer = in.next.index != in.next_used;
	return out;
}

// What the mouse and stick aim at the gate is decided by: the frame's own camera and look, the stick and mouse counts
// since its camera, and the newest camera handed over (movement in the warp).
struct AgainIn
{
	// Which frames ask for this aim (see aim_again): the add-on's own extra pictures may always (with again_mouse
	// or again_reads); a frame of the game's only when the present did not aim it at the next camera (again).
	bool extra = false, again = false, again_mouse = false, again_reads = false;
	// The frame's camera, the camera the picture was drawn with, the view's profile, and how far the frame was
	// drawn ahead of the game's own camera.
	Axes axes = {}, rendered = {};
	views::Pose profile = {};
	double lead[2] = {};
	// The turn as it was at the present (kept when neither again_mouse nor again_reads replaces it), and the turn
	// one mouse count makes (radians a count: heading, pitch).
	double turn[2] = {};
	double per_count[2] = {};
	// The stick: whether it is read again at the gate, its sum at the aim time (stick_at(stick_aim_us(...))), the
	// sum in the frame's camera and the sum at the present.
	bool stick = false;
	double stick_at[2] = {}, stick_base[2] = {}, stick_was[2] = {};
	// The mouse counts since the frame's camera's own sums: for again_mouse the arrived report aimed by (report, its
	// number) and its counts; for again_reads the count at the aim time and soon, the count now.
	double counts[2] = {}, soon[2] = {};
	uint64_t report = 0;
	// Movement in the warp: whether the eye is moved to where the newest camera the game handed over stands, which
	// camera the frame was drawn with (handed, counted from 1; 0: not known) and where it stands, and the newest
	// camera handed over (g_next: its number, 0 when none, and where it stands).
	bool place = false, any_distance = false;
	uint64_t handed = 0;
	double pos[3] = {};
	uint64_t next_serial = 0;
	double next_pos[3] = {};
	// A one-step warp keeps the eye where the picture's camera stands.
	bool rotation_only = false;
};

enum AgainOutcome
{
	AgainNoAsk,     // the frame does not ask for this aim
	AgainTooFar,    // the target is too far from the frame's camera (TOO_FAR or more): the cameras stay as written
	AgainMovedOff,  // the target stands somewhere else and the warp cannot move the eye: the cameras stay as written
	AgainWritten
};

// What the mouse and stick aim decides (see aim_again).
struct AgainOut
{
	AgainOutcome outcome = AgainNoAsk;
	Axes target = {};         // the camera aimed at
	double turn[2] = {};      // the turn from the frame's camera to it (radians)
	double shift[3] = {};     // where the target camera stands from the picture's camera
	double ahead = 0;         // how far ahead of the game's own camera the aim is (radians)
	double angle = 0;         // from the frame's camera to the target (radians)
	bool delayed = false;     // again_reads: the counts at the aim time differ from those now
	double angle_soon = 0;    // the angle the counts now would give (angle unless delayed)
	uint64_t report = 0;      // again_mouse: the arrived report aimed by (0 otherwise)
};

// The warp's cameras once more, with the mouse and stick as they are now (or as they were the input delay ago): the
// turn from the frame's camera (the stick, the mouse counts or the turn at the present), refused if it is too far,
// with the eye moved as far as the newest camera handed over stands (see place). (Was aim_again's body.)
static AgainOut again_aim(const AgainIn &in)
{
	AgainOut out;
	if (!in.again && !(in.extra && (in.again_mouse || in.again_reads)))
	{
		out.outcome = AgainNoAsk;
		return out;
	}
	double turn[2] = {in.turn[0], in.turn[1]};
	// The stick, by now (see "The stick").
	double sticked[2] = {in.stick_was[0], in.stick_was[1]};
	if (in.stick)
	{
		sticked[0] = in.stick_at[0] - in.stick_base[0];
		sticked[1] = in.stick_at[1] - in.stick_base[1];
		turn[0] += sticked[0] - in.stick_was[0];
		turn[1] += sticked[1] - in.stick_was[1];
	}
	// (With an input delay, a game whose mouse is read as it reads it: the turn for the mouse of then, kept to compare.)
	bool delayed_reads = false;
	if (in.again_mouse)
	{
		const double counts[2] = {in.counts[0], in.counts[1]};
		const double pitch = pitch_of(in.axes.fwd), game_pitch = pitch - in.lead[1];
		turn[0] = in.per_count[0] * counts[0] + sticked[0] - in.lead[0];
		turn[1] = in.per_count[1] * counts[1] + sticked[1];
		turn[1] = (std::fabs(game_pitch) < STEEPEST ? std::clamp(game_pitch + turn[1], -STEEPEST, STEEPEST) : game_pitch) - pitch;
	}
	else if (in.again_reads)
	{
		// (A game that hands over no camera, whose mouse is read as the game reads it: the count at the aim time, or
		// with an input delay the count as it was that long ago (between two reads, its share of the move between
		// them; never older than the frame's own), against the count its frame was drawn from. The one aim at the
		// present was the same sum a moment earlier; this keeps the add-on's own later pictures following the mouse
		// as it is now.)
		const double counts[2] = {in.counts[0], in.counts[1]};
		delayed_reads = counts[0] != in.soon[0] || counts[1] != in.soon[1];
		const double pitch = pitch_of(in.axes.fwd), game_pitch = pitch - in.lead[1];
		turn[0] = in.per_count[0] * counts[0] + sticked[0] - in.lead[0];
		turn[1] = in.per_count[1] * counts[1] + sticked[1];
		turn[1] = (std::fabs(game_pitch) < STEEPEST ? std::clamp(game_pitch + turn[1], -STEEPEST, STEEPEST) : game_pitch) - pitch;
	}
	const Axes target = turned(in.axes, turn[0], turn[1]);
	const double angle = between(in.axes.fwd, target.fwd);
	out.target = target;
	out.turn[0] = turn[0];
	out.turn[1] = turn[1];
	out.angle = angle;
	out.angle_soon = angle;
	// (Too far: the cameras stay as they were written at the present.)
	if (!(angle < TOO_FAR))
	{
		out.outcome = AgainTooFar;
		return out;
	}
	if (delayed_reads)
	{
		const double pitch = pitch_of(in.axes.fwd), game_pitch = pitch - in.lead[1];
		double soon[2];
		soon[0] = in.per_count[0] * in.soon[0] + sticked[0] - in.lead[0];
		soon[1] = in.per_count[1] * in.soon[1] + sticked[1];
		soon[1] = (std::fabs(game_pitch) < STEEPEST ? std::clamp(game_pitch + soon[1], -STEEPEST, STEEPEST) : game_pitch) - pitch;
		out.angle_soon = between(in.axes.fwd, turned(in.axes, soon[0], soon[1]).fwd);
	}
	// To where the newest camera the game has handed over stands by now.
	double moved[3] = {};
	if (in.place)
	{
		if (in.any_distance)
		{
			for (int i = 0; i < 3 && in.next_serial != 0; i++)
				moved[i] = in.next_pos[i] - in.pos[i];
		}
		else if (in.next_serial > in.handed)
			stepped(in.pos, in.next_pos, moved);
	}
	views::displacement(in.profile, in.rendered, target, moved);
	// (A one-step warp keeps the eye where the picture's camera stands: the cameras stay as the present wrote them.)
	if (in.rotation_only && (moved[0] != 0 || moved[1] != 0 || moved[2] != 0))
	{
		out.outcome = AgainMovedOff;
		return out;
	}
	out.outcome = AgainWritten;
	out.shift[0] = moved[0];
	out.shift[1] = moved[1];
	out.shift[2] = moved[2];
	out.ahead = between(turned(in.axes, -in.lead[0], -in.lead[1]).fwd, target.fwd);
	out.delayed = delayed_reads;
	out.report = in.again_mouse ? in.report : 0;
	return out;
}
}
