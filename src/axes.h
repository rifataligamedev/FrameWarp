#pragma once
// The add-on's shared camera directions and the small vector helpers around them. The warp, camera tracking
// and the watcher's own record (Own) all read the same Axes and Vec3.

struct Vec3
{
	double x, y, z;
};

static Vec3 vec(const float *v)
{
	return {v[0], v[1], v[2]};
}
static double dot(const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

// A camera's three directions in the world (the world's Z is up).
struct Axes
{
	Vec3 right, up, fwd;
};
