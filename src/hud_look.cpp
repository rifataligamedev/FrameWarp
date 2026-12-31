#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "hud_look.h"
#include "host.h"

// The module's binding to the rest of the add-on (one binding, made once at start-up; see hud_look.h).
static HudLookHost hudlook_host;

void hudlook_bind(const HudLookHost &binding)
{
	hudlook_host = binding;
}

// One line of the add-on's log, the same formatter the add-on uses.
static void say(const char *format, ...)
{
	char text[1400];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	host::log_info(text);
}

// With a file framewarp-hud.on next to the add-on when the game starts: for 240 presents, once frames are being
// warped, every draw into a picture the size of the screen is noted, with the pipeline it is drawn with and how
// that blends, and whether it comes after the game handed over the frame without its HUD on the same list; and
// every copy from or to such a picture. Written to ReShade's log. Nothing is changed by it. It is what taking the
// HUD's real cover from the game's own blending has to be built on.
struct HudList
{
	uint64_t pipeline = 0, target = 0;
	uint32_t format = 0;
	bool full = false, after = false;
};
struct HudDraws
{
	uint64_t target = 0, pipeline = 0, draws = 0, first = 0, other = 0;
	void *list = nullptr;
	uint32_t format = 0, thread = 0;
	bool after = false, copy = false;
};
static std::mutex g_hudlook_lock;
static std::unordered_map<uint64_t, HudLookPipeline> g_hud_pipelines;
static std::unordered_map<void *, HudList> g_hud_lists;
static std::vector<HudDraws> g_hud_draws;
static std::atomic<int> g_hudlook{0}; // 0: not, 1: looking, 2: done
static bool g_hudlook_wanted = false;
static int g_hudlook_presents = 0;
static uint64_t g_hudlook_next = 0, g_hudlook_size[2] = {}, g_hudlook_tags = 0, g_hudlook_picture = 0, g_hudlook_unknown = 0;
// This thread handed over the frame without its HUD, and has not begun another list since. (The list the game
// names there is ReShade's stand-in for it and the lists seen here are the card's own: so what this thread
// does next is taken to be on that list.)
static thread_local bool t_hud_tagged = false;

void hudlook_record_pipeline(uint64_t handle, const HudLookPipeline &info)
{
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hud_pipelines[handle] = info;
}

static void hudlook_pipeline(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count, const reshade::api::pipeline_subobject *subobjects, reshade::api::pipeline pipeline)
{
	HudLookPipeline info;
	bool drawn = false;
	for (uint32_t i = 0; i < count; i++)
	{
		const reshade::api::pipeline_subobject &one = subobjects[i];
		if (one.data == nullptr || one.count == 0)
			continue;
		if (one.type == reshade::api::pipeline_subobject_type::blend_state)
		{
			const auto &blend = *static_cast<const reshade::api::blend_desc *>(one.data);
			info.blend = blend.blend_enable[0];
			info.src = static_cast<uint8_t>(blend.source_color_blend_factor[0]);
			info.dst = static_cast<uint8_t>(blend.dest_color_blend_factor[0]);
			info.op = static_cast<uint8_t>(blend.color_blend_op[0]);
			info.src_alpha = static_cast<uint8_t>(blend.source_alpha_blend_factor[0]);
			info.dst_alpha = static_cast<uint8_t>(blend.dest_alpha_blend_factor[0]);
			info.op_alpha = static_cast<uint8_t>(blend.alpha_blend_op[0]);
			info.mask = blend.render_target_write_mask[0];
			drawn = true;
		}
		else if (one.type == reshade::api::pipeline_subobject_type::render_target_formats)
		{
			info.targets = one.count;
			info.format = static_cast<uint32_t>(static_cast<const reshade::api::format *>(one.data)[0]);
		}
		else if (one.type == reshade::api::pipeline_subobject_type::depth_stencil_state)
			info.depth = static_cast<const reshade::api::depth_stencil_desc *>(one.data)->depth_enable;
	}
	if (!drawn)
		return;
	hudlook_record_pipeline(pipeline.handle, info);
}
static void hudlook_pipeline_bound(reshade::api::command_list *list, reshade::api::pipeline_stage, reshade::api::pipeline pipeline)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[reinterpret_cast<void *>(list->get_native())];
	state.pipeline = pipeline.handle;
	state.after = state.after || t_hud_tagged;
}
static void hudlook_target(reshade::api::command_list *list, reshade::api::resource_view view)
{
	const reshade::api::resource resource = view.handle != 0 ? list->get_device()->get_resource_from_view(view) : reshade::api::resource{0};
	HudList now;
	now.target = resource.handle;
	if (resource.handle != 0)
	{
		const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(resource.handle)->GetDesc();
		now.format = static_cast<uint32_t>(desc.Format);
		now.full = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == g_hudlook_size[0] && desc.Height == g_hudlook_size[1];
	}
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[reinterpret_cast<void *>(list->get_native())];
	state.target = now.target;
	state.format = now.format;
	state.full = now.full;
	state.after = state.after || t_hud_tagged;
}
static void hudlook_targets(reshade::api::command_list *list, uint32_t count, const reshade::api::resource_view *targets, reshade::api::resource_view)
{
	if (g_hudlook.load(std::memory_order_relaxed) == 1)
		hudlook_target(list, count != 0 ? targets[0] : reshade::api::resource_view{0});
}
static bool hudlook_pass(reshade::api::command_list *list, uint32_t count, const reshade::api::render_pass_render_target_desc *targets, const reshade::api::render_pass_depth_stencil_desc *,
	reshade::api::render_pass_flags)
{
	if (g_hudlook.load(std::memory_order_relaxed) == 1)
		hudlook_target(list, count != 0 ? targets[0].view : reshade::api::resource_view{0});
	return false;
}
// (Under the lock.)
static void hudlook_note(const HudList &state, void *list, uint64_t pipeline, uint64_t other, bool copy)
{
	for (HudDraws &one : g_hud_draws)
		if (one.target == state.target && one.pipeline == pipeline && one.list == list && one.after == state.after && one.copy == copy && one.other == other)
		{
			one.draws++;
			return;
		}
	if (g_hud_draws.size() >= 4096)
		return;
	HudDraws one;
	one.target = state.target;
	one.pipeline = pipeline;
	one.other = other;
	one.draws = 1;
	one.first = g_hudlook_next++;
	one.thread = GetCurrentThreadId();
	one.list = list;
	one.format = state.format;
	one.after = state.after;
	one.copy = copy;
	g_hud_draws.push_back(one);
}
static void hudlook_drawn(reshade::api::command_list *list)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	void *const native = reinterpret_cast<void *>(list->get_native());
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList &state = g_hud_lists[native];
	state.after = state.after || t_hud_tagged;
	if (state.full)
		hudlook_note(state, native, state.pipeline, 0, false);
}
static bool hudlook_draw(reshade::api::command_list *list, uint32_t, uint32_t, uint32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_draw_indexed(reshade::api::command_list *list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_draw_indirect(reshade::api::command_list *list, reshade::api::indirect_command, reshade::api::resource, uint64_t, uint32_t, uint32_t)
{
	hudlook_drawn(list);
	return false;
}
static bool hudlook_copied(reshade::api::command_list *list, reshade::api::resource from, reshade::api::resource to)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1 || from.handle == 0 || to.handle == 0)
		return false;
	const D3D12_RESOURCE_DESC a = reinterpret_cast<ID3D12Resource *>(from.handle)->GetDesc(), b = reinterpret_cast<ID3D12Resource *>(to.handle)->GetDesc();
	const bool full = (a.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && a.Width == g_hudlook_size[0] && a.Height == g_hudlook_size[1]) ||
		(b.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && b.Width == g_hudlook_size[0] && b.Height == g_hudlook_size[1]);
	if (!full)
		return false;
	void *const native = reinterpret_cast<void *>(list->get_native());
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	HudList state = g_hud_lists[native];
	state.after = state.after || t_hud_tagged;
	state.target = to.handle;
	state.format = static_cast<uint32_t>(b.Format);
	hudlook_note(state, native, 0, from.handle, true);
	return false;
}
static bool hudlook_copy(reshade::api::command_list *list, reshade::api::resource from, reshade::api::resource to)
{
	return hudlook_copied(list, from, to);
}
static bool hudlook_copy_region(reshade::api::command_list *list, reshade::api::resource from, uint32_t, const reshade::api::subresource_box *, reshade::api::resource to,
	uint32_t, const reshade::api::subresource_box *, reshade::api::filter_mode)
{
	return hudlook_copied(list, from, to);
}
static void hudlook_reset(reshade::api::command_list *list)
{
	t_hud_tagged = false;
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hud_lists[reinterpret_cast<void *>(list->get_native())] = HudList();
}
// The game hands over the frame without its HUD, on this list: what is drawn on the list from here on is after it.
void hudlook_tagged(void *list, ID3D12Resource *picture)
{
	if (g_hudlook.load(std::memory_order_relaxed) != 1)
		return;
	t_hud_tagged = true;
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hudlook_tags++;
	g_hudlook_picture = reinterpret_cast<uint64_t>(picture);
	if (list != nullptr)
		g_hud_lists[list].after = true;
	else
		g_hudlook_unknown++;
}
static void hudlook_start(reshade::api::swapchain *swapchain)
{
	const D3D12_RESOURCE_DESC desc = reinterpret_cast<ID3D12Resource *>(swapchain->get_back_buffer(0).handle)->GetDesc();
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	g_hudlook_size[0] = desc.Width;
	g_hudlook_size[1] = desc.Height;
	g_hud_lists.clear();
	g_hud_draws.clear();
	g_hudlook_presents = 0;
	g_hudlook = 1;
}
static void hudlook_write()
{
	static const char *const factors[] = {"0", "1", "src", "1-src", "dst", "1-dst", "src.a", "1-src.a", "dst.a", "1-dst.a", "const", "1-const", "const.a", "1-const.a", "sat",
		"src1", "1-src1", "src1.a", "1-src1.a"};
	const auto factor = [](uint8_t f) { return f < 19 ? factors[f] : "?"; };
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	std::sort(g_hud_draws.begin(), g_hud_draws.end(), [](const HudDraws &a, const HudDraws &b) { return a.first < b.first; });
	say("Frame Warp: the look at the game's HUD is done: over %d presents the game handed over the frame without its HUD %llu times (%llu without a list; "
		"the last picture %llX); %zu kinds of draws and copies on pictures of %llux%llu; %zu pipelines seen being made",
		g_hudlook_presents, g_hudlook_tags, g_hudlook_unknown, g_hudlook_picture, g_hud_draws.size(), g_hudlook_size[0], g_hudlook_size[1], g_hud_pipelines.size());
	size_t said = 0;
	for (const HudDraws &one : g_hud_draws)
	{
		if (said++ >= 160)
			break;
		if (one.copy)
		{
			say("Frame Warp HUD: %s: %llu copies from %llX to %llX (format %u), list %p, thread %u", one.after ? "AFTER" : "before", one.draws, one.other, one.target, one.format, one.list, one.thread);
			continue;
		}
		const auto found = g_hud_pipelines.find(one.pipeline);
		if (found == g_hud_pipelines.end())
		{
			say("Frame Warp HUD: %s: %llu draws into %llX (format %u), list %p, thread %u, pipeline %llX (not seen being made)", one.after ? "AFTER" : "before", one.draws,
				one.target, one.format, one.list, one.thread, one.pipeline);
			continue;
		}
		const HudLookPipeline &p = found->second;
		say("Frame Warp HUD: %s: %llu draws into %llX (format %u), list %p, thread %u, pipeline %llX: blend %s, colour %s*%s %u %s*%s, alpha %s*%s %u %s*%s, writes %X, depth %s, "
			"made for %u targets (the first's format %u)",
			one.after ? "AFTER" : "before", one.draws, one.target, one.format, one.list, one.thread, one.pipeline, p.blend ? "on" : "off", "src", factor(p.src), p.op, "dst", factor(p.dst),
			"src.a", factor(p.src_alpha), p.op_alpha, "dst.a", factor(p.dst_alpha), p.mask, p.depth ? "on" : "off", p.targets, p.format);
	}
	hudlook_host.trigger_done();
}


void hudlook_enable()
{
	g_hudlook_wanted = true;
	reshade::register_event<reshade::addon_event::init_pipeline>(hudlook_pipeline);
	reshade::register_event<reshade::addon_event::bind_pipeline>(hudlook_pipeline_bound);
	reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(hudlook_targets);
	reshade::register_event<reshade::addon_event::begin_render_pass>(hudlook_pass);
	reshade::register_event<reshade::addon_event::draw>(hudlook_draw);
	reshade::register_event<reshade::addon_event::draw_indexed>(hudlook_draw_indexed);
	reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(hudlook_draw_indirect);
	reshade::register_event<reshade::addon_event::copy_resource>(hudlook_copy);
	reshade::register_event<reshade::addon_event::copy_texture_region>(hudlook_copy_region);
	reshade::register_event<reshade::addon_event::reset_command_list>(hudlook_reset);
}

void hudlook_present(reshade::api::swapchain *swapchain, bool warping)
{
	if (g_hudlook_wanted && g_hudlook.load() == 0 && warping)
		hudlook_start(swapchain);
	else if (g_hudlook.load() == 1 && ++g_hudlook_presents > 240)
	{
		g_hudlook = 2;
		hudlook_write();
	}
}

size_t hudlook_pipeline_count()
{
	std::lock_guard<std::mutex> lock(g_hudlook_lock);
	return g_hud_pipelines.size();
}

// (Release stage (j): the pipeline map only; the lists and draws go at the next start.)
void hudlook_forget()
{
	std::lock_guard<std::mutex> hold(g_hudlook_lock);
	g_hud_pipelines.clear();
}
