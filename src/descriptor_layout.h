#pragma once
// Where each dispatch on a warp slot's shader-visible heap (Own::views) keeps its descriptors. There is one heap
// per slot, and a slot is not used again until the card has finished with its command list, so ranges may repeat
// from slot to slot. Within one list every dispatch site has its own range and nothing writes that range again
// later in the same list: D3D12 descriptor tables name live heap memory, not a snapshot taken at Dispatch, so an
// overlapping later write would change what an earlier dispatch reads. When a pass needs a range, add an entry
// here; do not reuse another entry's slots. The two checks below reject a range outside the heap and any two
// declared ranges that overlap; they do not replace the one-range-per-dispatch-site rule.

#include <cstdint>

namespace warp_views
{
struct Range
{
	uint32_t first;
	uint32_t count;
};

inline constexpr Range cover = {0, 3};                 // work_out_cover: shown, scene, into
inline constexpr Range mask = {3, 2};                  // work_out_mask: depth, into
inline constexpr Range fg_apart = {5, 3};              // two_into_one: colour, scene, into
inline constexpr Range fg_cover = {8, 3};              // two_into_one: colour, scene, into
inline constexpr Range fg_unhud = {11, 3};             // two_into_one: colour, apart, scene
inline constexpr Range codes_fill = {14, 3};           // two_into_one: look, look, into
inline constexpr Range look = {17, 7};                 // rebuild: six reads, into
inline constexpr Range swap_scene = {24, 4};           // three_into_one: colour, scene, layer, into
inline constexpr Range hold = {28, 4};                 // hold_hud_frame: colour, previous, into (one spare)
inline constexpr Range smear = {32, 4};                // smear_edge: picture, cover, into (one spare)
inline constexpr Range stretch = {36, 2};              // stretch_into: picture, into
inline constexpr Range cover_gate = {38, 3};           // work_out_stretched: shown, held, into
inline constexpr Range gate_cover = {41, 4};           // work_out_stretched: shown, scene, gate cover, into
inline constexpr Range full_scene = {45, 4};           // work_out_stretched: shown, scene, cover, into
inline constexpr Range layer_full_scene = {49, 5};     // work_out_stretched: shown, scene, cover, layer, into

inline constexpr uint32_t heap_size = 64;              // descriptors in each Own::views heap

inline constexpr Range all[] = {cover, mask, fg_apart, fg_cover, fg_unhud, codes_fill, look, swap_scene, hold, smear,
	stretch, cover_gate, gate_cover, full_scene, layer_full_scene};

constexpr uint32_t end(const Range &range)
{
	return range.first + range.count;
}

constexpr bool within(const Range &range)
{
	return range.count > 0 && end(range) <= heap_size;
}

constexpr bool overlaps(const Range &a, const Range &b)
{
	return a.first < end(b) && b.first < end(a);
}

constexpr bool all_within()
{
	for (const Range &range : all)
		if (!within(range))
			return false;
	return true;
}

constexpr bool any_overlap()
{
	for (uint32_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		for (uint32_t j = i + 1; j < sizeof(all) / sizeof(all[0]); j++)
			if (overlaps(all[i], all[j]))
				return true;
	return false;
}

static_assert(all_within(), "a warp_views range is empty or reaches past warp_views::heap_size");
static_assert(!any_overlap(), "two warp_views ranges overlap; give each dispatch site its own range");
}
