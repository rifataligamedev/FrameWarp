#pragma once
// The HUD-look diagnostic (framewarp-hud.on): for 240 presents, once frames are being warped, every draw into a
// picture the size of the screen is noted, with the pipeline it is drawn with and how that blends, and whether it
// comes after the game handed over the frame without its HUD on the same list; and every copy from or to such a
// picture. Written to ReShade's log. Nothing is changed by it. It is what taking the HUD's real cover from the
// game's own blending has to be built on.
//
// This module owns the pipeline map, each list's state, the draws and copies collected, the look's state (not
// started, looking, done), its settings flag, present count and size, its counters, the thread-local flag that
// says this thread handed over the frame without its HUD, and the ReShade event handlers that note all of it.
// framewarp.cpp asks hudlook_present at each present, tells the module of a handed-over HUD-free frame with
// hudlook_tagged, turns it on with hudlook_enable (called only when the file is next to the add-on) and lets the
// pipeline map go with hudlook_forget (release stage (j)). The module reaches the add-on through HudLookHost: the
// callback that removes the trigger file when the look is done; framewarp.cpp binds it in AddonInit (the offline
// camera test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <cstddef>
#include <cstdint>
#include <reshade.hpp>

// What a pipeline made for drawing was made with: its blend state, depth test, targets and format.
struct HudLookPipeline
{
	bool blend = false, depth = false;
	uint8_t src = 0, dst = 0, op = 0, src_alpha = 0, dst_alpha = 0, op_alpha = 0, mask = 0;
	uint32_t targets = 0, format = 0;
};

// The pointers are to framewarp.cpp's own helpers; the binding lasts for the run.
struct HudLookHost
{
	void (*trigger_done)() = nullptr;   // removes framewarp-hud.on when the look is done
};
void hudlook_bind(const HudLookHost &binding);

// Turns the diagnostic on: its settings flag is set and its event handlers are registered. Called once at
// start-up, only when framewarp-hud.on is next to the add-on.
void hudlook_enable();
// At each present: begins the look once 20 frames have been warped (when allowed), and after 240 presents of
// looking writes the report and marks it done.
void hudlook_present(reshade::api::swapchain *swapchain, bool warping);
// The game hands over the frame without its HUD, on this list: what is drawn on the list from here on is after it.
void hudlook_tagged(void *list, ID3D12Resource *picture);
// Notes a pipeline made for drawing under its handle (the handler above calls this under the lock once it has
// read the pipeline's subobjects).
void hudlook_record_pipeline(uint64_t handle, const HudLookPipeline &info);
// How many pipelines the map holds now.
size_t hudlook_pipeline_count();
// Lets the pipeline map go (release stage (j); the lists and draws go at the next look's start).
void hudlook_forget();
