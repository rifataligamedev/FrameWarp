// Streamline 1.x (1.0 API) function hook: see sl1hook.cpp.
#pragma once

// Looks for sl.interposer.dll exporting the 1.x API and, once found, chains the add-on's hooks onto its
// functions (slInit, slSetConstants, slSetTag, slEvaluateFeature ...), on top of whatever hooks are already
// there (OptiScaler's). If an essential hook (slSetConstants, slSetTag, slEvaluateFeature) could not be placed,
// the missing ones are tried again about once a second; the ones already on stay on. Cheap once installed or
// while the module is not loaded. Any thread, any number of times (from AddonInit and from the present).
void sl1_poll();

// Whether this process's Streamline 1.x hooks are all in place (sl.interposer.dll loaded with the 1.0 API that
// only 1.x has, and every essential hook attached). Only then are the game's cameras, tags and evaluations seen
// through them; until then (or for good, if a hook cannot be placed) the game is treated as one without
// Streamline and its camera is guessed from the mouse. See sl1_poll.
bool sl1_process();

// Takes the add-on's hooks back out, also when only some could be placed (ReShade unloads and reloads its add-ons;
// the next sl1_poll hooks again).
void sl1_shutdown();

// --- What the wrappers in sl1hook.cpp hand to the add-on (framewarp.cpp) ---

// slSetConstants: `constants` points at Streamline 1.x's sl::Constants (432 bytes: the 2.x layout without the
// BaseStructure in front; see sl1::Constants in framewarp.cpp).
void sl1_set_constants(const void *constants, uint32_t frameIndex, uint32_t id);

// slSetTag: the resource has been unpacked. `extent` is 4 numbers (top, left, width, height), all zero when the
// game gave none.
void sl1_set_tag(void *native, uint32_t state, uint32_t tag, uint32_t id, const uint32_t extent[4]);

// slEvaluateFeature: cmdBuffer is the game's ID3D12GraphicsCommandList (null for Reflex markers); for feature
// Reflex, `id` is the sl1::ReflexMarker (0 simulation start, 4 present start).
void sl1_evaluate(void *cmdBuffer, uint32_t feature, uint32_t frameIndex, uint32_t id);
