// Streamline 1.x (the 1.0 API: slInit, slSetConstants, slSetTag, slEvaluateFeature, ...) function hook.
//
// Bright Memory: Infinite carries sl.interposer.dll 1.5.0, which exports the 1.0 API. Games load it at run
// time and cache the functions' addresses, and another mod (OptiScaler) hooks the same functions by patching
// their first bytes. Pointing the export address table at the add-on is therefore too late for the game's
// cached pointers, so this file patches the functions themselves instead, with Detours (the same library
// OptiScaler uses: third_party\detours, MIT):
//
//   game (cached address) -> sl.interposer function entry -> [OptiScaler's hook, if it hooked this one]
//        -> ... -> the add-on's wrapper (takes what the add-on needs, then calls what was there before)
//        -> Streamline's own function.
//
// What was there before is whatever the entry pointed at when the add-on hooked it: the real function, or the
// jump another mod put at its start. Detours keeps that as our "original" (its trampoline), so OptiScaler goes
// on seeing every call and Streamline goes on getting it. A hook another mod puts in place later lands on top
// of ours and calls through ours, so the order of installing does not matter.
//
// No file is changed: the hooks live in memory only, and are taken out again in sl1_shutdown (ReShade reloads
// its add-ons) and put back by the next sl1_poll.
//
// The wrappers only record; what the add-on does with the camera, depth and frames is in framewarp.cpp.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "detours.h"

#include <atomic>
#include <cstdint>
#include <cstring>

#include "sl1hook.h"

extern void logf(const char *format, ...);

namespace
{

// --- The functions as sl.interposer.dll exports them (our trampolines once hooked) ----------------------------

using InitFn = bool(const void *preferences, int applicationId);
using SetConstantsFn = bool(const void *values, uint32_t frameIndex, uint32_t id);
using SetTagFn = bool(const void *resource, uint32_t tag, uint32_t id, const void *extent);
using EvaluateFeatureFn = bool(void *cmdBuffer, uint32_t feature, uint32_t frameIndex, uint32_t id);
using IsFeatureSupportedFn = bool(uint32_t feature, uint32_t *adapterBitMask);
using IsFeatureEnabledFn = bool(uint32_t feature);
using SetFeatureEnabledFn = bool(uint32_t feature, bool enabled);
using SetFeatureConstantsFn = bool(uint32_t feature, const void *consts, uint32_t frameIndex, uint32_t id);
using GetFeatureSettingsFn = bool(uint32_t feature, const void *consts, void *settings);

InitFn *g_init = nullptr;
SetConstantsFn *g_set_constants = nullptr;
SetTagFn *g_set_tag = nullptr;
EvaluateFeatureFn *g_evaluate_feature = nullptr;
IsFeatureSupportedFn *g_is_feature_supported = nullptr;
IsFeatureEnabledFn *g_is_feature_enabled = nullptr;
SetFeatureEnabledFn *g_set_feature_enabled = nullptr;
SetFeatureConstantsFn *g_set_feature_constants = nullptr;
GetFeatureSettingsFn *g_get_feature_settings = nullptr;

std::atomic<uint64_t> g_calls_init{0}, g_calls_constants{0}, g_calls_tag{0}, g_calls_evaluate{0}, g_calls_supported{0},
	g_calls_enabled{0}, g_calls_set_enabled{0}, g_calls_feature_constants{0}, g_calls_feature_settings{0};

// Streamline 1.x Resource (48 bytes): char type; void *native; void *memory; void *view; uint32 state; void *ext.
// slSetTag (1.x) takes the resource, the tag, an id and an Extent (top, left, width, height).
constexpr size_t kResourceNative = 8, kResourceMemory = 16, kResourceView = 24, kResourceState = 32;

static const char *tag_name(uint32_t tag)
{
	switch (tag)
	{
	case 0: return "Depth";
	case 1: return "MVec";
	case 2: return "HUDLessColor";
	case 3: return "ScalingInputColor";
	case 4: return "ScalingOutputColor";
	case 23: return "UIColorAndAlpha";
	case 32: return "Position";
	default: return "?";
	}
}

static const char *feature_name(uint32_t feature)
{
	switch (feature)
	{
	case 0: return "DLSS";
	case 1: return "NRD";
	case 2: return "NIS";
	case 3: return "Reflex";
	case 1000: return "DLSS-G";
	case 1001: return "DLSS-RR";
	default: return "?";
	}
}

static const char *marker_name(uint32_t marker)
{
	switch (marker)
	{
	case 0: return "SimulationStart";
	case 1: return "SimulationEnd";
	case 2: return "RenderSubmitStart";
	case 3: return "RenderSubmitEnd";
	case 4: return "PresentStart";
	case 5: return "PresentEnd";
	case 6: return "InputSample";
	case 7: return "TriggerFlash";
	case 8: return "PCLatencyPing";
	case 0x1000: return "Sleep";
	default: return "?";
	}
}

// --- The wrappers: record, then pass the call on to whatever was there before --------------------------------

bool on_init(const void *preferences, int applicationId)
{
	const uint64_t n = g_calls_init.fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_init(preferences, applicationId);
	if (n <= 3)
		logf("Frame Warp [SL1]: slInit #%llu (preferences %p, appId %i) -> %s", static_cast<unsigned long long>(n), preferences,
			applicationId, result ? "true" : "false");
	return result;
}

bool on_set_constants(const void *values, uint32_t frameIndex, uint32_t id)
{
	const uint64_t n = g_calls_constants.fetch_add(1, std::memory_order_relaxed) + 1;
	if (values != nullptr)
		sl1_set_constants(values, frameIndex, id);
	if (values != nullptr && (n <= 2 || n % 600 == 0))
	{
		const auto *b = static_cast<const uint8_t *>(values);
		float pos[3], fwd[3], fov, aspect;
		memcpy(pos, b + 0x158, sizeof(pos));
		memcpy(fwd, b + 0x17C, sizeof(fwd));
		memcpy(&fov, b + 0x190, sizeof(fov));
		memcpy(&aspect, b + 0x194, sizeof(aspect));
		logf("Frame Warp [SL1]: slSetConstants #%llu frame %u id %u: camPos (%.2f, %.2f, %.2f) fwd (%.3f, %.3f, %.3f) fov %.2f aspect %.3f",
			static_cast<unsigned long long>(n), frameIndex, id, pos[0], pos[1], pos[2], fwd[0], fwd[1], fwd[2], fov, aspect);
	}
	return g_set_constants(values, frameIndex, id);
}

bool on_set_tag(const void *resource, uint32_t tag, uint32_t id, const void *extent)
{
	const uint64_t n = g_calls_tag.fetch_add(1, std::memory_order_relaxed) + 1;
	const void *native = nullptr, *memory = nullptr, *view = nullptr;
	uint32_t state = 0;
	if (resource != nullptr)
	{
		const auto *r = static_cast<const uint8_t *>(resource);
		memcpy(&native, r + kResourceNative, sizeof(native));
		memcpy(&memory, r + kResourceMemory, sizeof(memory));
		memcpy(&view, r + kResourceView, sizeof(view));
		memcpy(&state, r + kResourceState, sizeof(state));
	}
	uint32_t ex[4] = {};
	if (extent != nullptr)
		memcpy(ex, extent, sizeof(ex));
	sl1_set_tag(const_cast<void *>(native), state, tag, id, ex);

	static std::atomic<uint32_t> per_tag[40] = {};
	uint32_t seen = 0;
	if (tag < 40)
		seen = per_tag[tag].fetch_add(1, std::memory_order_relaxed) + 1;
	if (seen != 0 && (seen <= 2 || seen % 600 == 0))
		logf("Frame Warp [SL1]: slSetTag #%llu tag %u (%s) #%u id %u: native %p view %p memory %p state 0x%X extent %ux%u at (%u, %u)",
			static_cast<unsigned long long>(n), tag, tag_name(tag), seen, id, native, view, memory, state, ex[2], ex[3], ex[1], ex[0]);
	return g_set_tag(resource, tag, id, extent);
}

bool on_evaluate_feature(void *cmdBuffer, uint32_t feature, uint32_t frameIndex, uint32_t id)
{
	const uint64_t n = g_calls_evaluate.fetch_add(1, std::memory_order_relaxed) + 1;
	sl1_evaluate(cmdBuffer, feature, frameIndex, id);
	static std::atomic<uint32_t> per_feature[1002] = {};
	static std::atomic<uint32_t> per_marker[16] = {};
	uint32_t seen = 0;
	if (feature < 1002)
		seen = per_feature[feature].fetch_add(1, std::memory_order_relaxed) + 1;
	uint32_t marked = 0;
	if (feature == 3 && id < 16)
		marked = per_marker[id].fetch_add(1, std::memory_order_relaxed) + 1;
	if (seen != 0 && (seen <= 3 || seen % 600 == 0))
	{
		if (feature == 3)
			logf("Frame Warp [SL1]: slEvaluateFeature #%llu Reflex marker %u (%s) #%u frame %u id %u",
				static_cast<unsigned long long>(n), id, id < 16 ? marker_name(id) : "?", marked, frameIndex, id);
		else
			logf("Frame Warp [SL1]: slEvaluateFeature #%llu feature %u (%s) #%u frame %u id %u cmdBuffer %p",
				static_cast<unsigned long long>(n), feature, feature_name(feature), seen, frameIndex, id, cmdBuffer);
	}
	return g_evaluate_feature(cmdBuffer, feature, frameIndex, id);
}

bool on_is_feature_supported(uint32_t feature, uint32_t *adapterBitMask)
{
	const uint64_t n = g_calls_supported.fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_is_feature_supported(feature, adapterBitMask);
	if (n <= 16 || n % 600 == 0)
		logf("Frame Warp [SL1]: slIsFeatureSupported(%u, %s) -> %s", feature, adapterBitMask != nullptr ? "mask" : "null",
			result ? "true" : "false");
	return result;
}

bool on_is_feature_enabled(uint32_t feature)
{
	const uint64_t n = g_calls_enabled.fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_is_feature_enabled(feature);
	if (n <= 16 || n % 600 == 0)
		logf("Frame Warp [SL1]: slIsFeatureEnabled(%u) -> %s", feature, result ? "true" : "false");
	return result;
}

bool on_set_feature_enabled(uint32_t feature, bool enabled)
{
	const uint64_t n = g_calls_set_enabled.fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_set_feature_enabled(feature, enabled);
	if (n <= 16 || n % 600 == 0)
		logf("Frame Warp [SL1]: slSetFeatureEnabled(%u, %s) -> %s", feature, enabled ? "true" : "false", result ? "true" : "false");
	return result;
}

bool on_set_feature_constants(uint32_t feature, const void *consts, uint32_t frameIndex, uint32_t id)
{
	const uint64_t n = g_calls_feature_constants.fetch_add(1, std::memory_order_relaxed) + 1;
	static std::atomic<uint32_t> per_feature[1002] = {};
	uint32_t seen = 0;
	if (feature < 1002)
		seen = per_feature[feature].fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_set_feature_constants(feature, consts, frameIndex, id);
	if (seen != 0 && (seen <= 4 || seen % 600 == 0))
	{
		uint32_t words[6] = {};
		if (consts != nullptr)
			memcpy(words, consts, sizeof(words));
		logf("Frame Warp [SL1]: slSetFeatureConstants #%llu feature %u (%s) #%u frame %u id %u consts %p first words %08X %08X %08X %08X %08X %08X -> %s",
			static_cast<unsigned long long>(n), feature, feature_name(feature), seen, frameIndex, id, consts, words[0], words[1], words[2],
			words[3], words[4], words[5], result ? "true" : "false");
	}
	return result;
}

bool on_get_feature_settings(uint32_t feature, const void *consts, void *settings)
{
	const uint64_t n = g_calls_feature_settings.fetch_add(1, std::memory_order_relaxed) + 1;
	const bool result = g_get_feature_settings(feature, consts, settings);
	if (n <= 8 || n % 600 == 0)
		logf("Frame Warp [SL1]: slGetFeatureSettings(%u, %p, %p) -> %s", feature, consts, settings, result ? "true" : "false");
	return result;
}

// --- Hooking them ---------------------------------------------------------------------------------------------

struct Hook
{
	const char *name;
	void *ours;
	void **real;
	bool essential;  // without it the add-on cannot follow the game's frames (camera, resources, evaluation)
};

const Hook kHooks[] = {
	{"slInit", reinterpret_cast<void *>(&on_init), reinterpret_cast<void **>(&g_init), false},
	{"slSetConstants", reinterpret_cast<void *>(&on_set_constants), reinterpret_cast<void **>(&g_set_constants), true},
	{"slSetTag", reinterpret_cast<void *>(&on_set_tag), reinterpret_cast<void **>(&g_set_tag), true},
	{"slEvaluateFeature", reinterpret_cast<void *>(&on_evaluate_feature), reinterpret_cast<void **>(&g_evaluate_feature), true},
	{"slIsFeatureSupported", reinterpret_cast<void *>(&on_is_feature_supported), reinterpret_cast<void **>(&g_is_feature_supported), false},
	{"slIsFeatureEnabled", reinterpret_cast<void *>(&on_is_feature_enabled), reinterpret_cast<void **>(&g_is_feature_enabled), false},
	{"slSetFeatureEnabled", reinterpret_cast<void *>(&on_set_feature_enabled), reinterpret_cast<void **>(&g_set_feature_enabled), false},
	{"slSetFeatureConstants", reinterpret_cast<void *>(&on_set_feature_constants), reinterpret_cast<void **>(&g_set_feature_constants), false},
	{"slGetFeatureSettings", reinterpret_cast<void *>(&on_get_feature_settings), reinterpret_cast<void **>(&g_get_feature_settings), false},
};

// Which of the functions the add-on's hook is actually on (a function too short to patch is left as it was).
constexpr size_t kHookCount = sizeof(kHooks) / sizeof(kHooks[0]);
bool g_attached[kHookCount] = {};

enum State
{
	kNotYet = 0,    // sl.interposer.dll not in the process yet (or unloaded again)
	kInstalling = 1, // a poll is hooking (or unhooking) right now
	kInstalled = 2,  // every essential hook is on: the add-on follows the game's frames (see sl1_process)
	kPartial = 3,    // an essential hook is still missing: tried again once a second (see sl1_poll)
	kLeftAlone = 4,  // a sl.interposer.dll that does not export the 1.x API
};
std::atomic<int> g_state{kNotYet};
HMODULE g_module = nullptr;
// (The set of hooks last written to the log, one bit each: -1 before the first attempt.)
int g_reported = -1;

// The 1.0 API's own exports (2.x has slSetFeatureLoaded / slGetFeatureFunction instead): what tells a 1.x
// interposer from a 2.x one.
static bool is_sl1_exports(HMODULE module)
{
	return module != nullptr && GetProcAddress(module, "slSetConstants") != nullptr && GetProcAddress(module, "slSetTag") != nullptr &&
		GetProcAddress(module, "slEvaluateFeature") != nullptr && GetProcAddress(module, "slSetFeatureEnabled") != nullptr &&
		GetProcAddress(module, "slGetFeatureSettings") != nullptr;
}

static bool all_essential_attached()
{
	for (size_t i = 0; i < kHookCount; i++)
		if (kHooks[i].essential && !g_attached[i])
			return false;
	return true;
}

static int attached_bits()
{
	int bits = 0;
	for (size_t i = 0; i < kHookCount; i++)
		if (g_attached[i])
			bits |= 1 << i;
	return bits;
}

static void add_name(char *list, size_t size, const char *name)
{
	if (list[0] != 0)
		strcat_s(list, size, ", ");
	strcat_s(list, size, name);
}

// Chains the add-on's hooks onto whichever of the module's functions are not hooked yet. A hook that is already
// on stays as it is (its real pointer is the trampoline that reaches Streamline); only the missing ones are looked
// up and tried. True when every essential hook is on. Logs when the set of hooks changes.
static bool install(HMODULE module)
{
	char found[400] = "", missed[200] = "", skipped[200] = "", essential_missing[120] = "";
	void *address[kHookCount] = {};
	size_t missing[kHookCount] = {};
	size_t n_missing = 0;
	for (size_t i = 0; i < kHookCount; i++)
	{
		address[i] = reinterpret_cast<void *>(GetProcAddress(module, kHooks[i].name));
		add_name(address[i] != nullptr ? found : missed, address[i] != nullptr ? sizeof(found) : sizeof(missed), kHooks[i].name);
		if (address[i] != nullptr && !g_attached[i])
		{
			*kHooks[i].real = address[i];
			missing[n_missing++] = i;
		}
	}
	// (All in one transaction first. If any one function cannot be patched, Detours calls off the whole
	// transaction, so then each is tried in a transaction of its own and only the ones that fail are skipped.)
	bool all = n_missing != 0;
	LONG error = NO_ERROR;
	if (all)
	{
		error = DetourTransactionBegin();
		if (error == NO_ERROR)
		{
			DetourUpdateThread(GetCurrentThread());
			for (size_t k = 0; k < n_missing; k++)
			{
				const size_t i = missing[k];
				error = DetourAttach(kHooks[i].real, kHooks[i].ours);
				if (error != NO_ERROR)
				{
					all = false;
					DetourTransactionAbort();
					break;
				}
			}
			if (all)
			{
				error = DetourTransactionCommit();
				all = error == NO_ERROR;
			}
		}
		else
			all = false;
	}
	if (all)
	{
		for (size_t k = 0; k < n_missing; k++)
			g_attached[missing[k]] = true;
	}
	else if (n_missing != 0)
	{
		logf("Frame Warp [SL1]: hooking sl.interposer.dll in one go did not work (error %ld): trying the functions one at a time", error);
		// (The failed transaction left nothing behind; put the missing hooks' real pointers back as looked up and
		// retry each in a transaction of its own. Hooks already on are not touched.)
		for (size_t k = 0; k < n_missing; k++)
			*kHooks[missing[k]].real = address[missing[k]];
		for (size_t k = 0; k < n_missing; k++)
		{
			const size_t i = missing[k];
			if (DetourTransactionBegin() != NO_ERROR)
				continue;
			DetourUpdateThread(GetCurrentThread());
			if (DetourAttach(kHooks[i].real, kHooks[i].ours) != NO_ERROR)
			{
				DetourTransactionAbort();
				*kHooks[i].real = address[i];
				continue;
			}
			if (DetourTransactionCommit() != NO_ERROR)
			{
				*kHooks[i].real = address[i];
				continue;
			}
			g_attached[i] = true;
		}
	}
	int attached = 0;
	for (size_t i = 0; i < kHookCount; i++)
	{
		if (g_attached[i])
			attached++;
		else if (address[i] != nullptr)
			add_name(skipped, sizeof(skipped), kHooks[i].name);
	}
	const bool complete = all_essential_attached();
	for (size_t i = 0; i < kHookCount; i++)
		if (kHooks[i].essential && !g_attached[i])
			add_name(essential_missing, sizeof(essential_missing), kHooks[i].name);
	const int bits = attached_bits();
	if (bits != g_reported)
	{
		g_reported = bits;
		if (attached == 0)
			logf("Frame Warp [SL1]: Detours could not hook any of sl.interposer.dll's functions (%s): the add-on's hooks are not on, trying again; the game is treated as one without Streamline",
				skipped[0] != 0 ? skipped : "none patchable");
		else
			logf("Frame Warp [SL1]: sl.interposer.dll at %p: the add-on's hooks are chained onto %s%s%s%s%s (%d attached%s%s%s)",
				static_cast<void *>(module), found, missed[0] != 0 ? "; not found: " : "", missed,
				skipped[0] != 0 ? "; left unhooked: " : "", skipped, attached,
				complete ? "" : "; missing essential: ", complete ? "" : essential_missing,
				complete ? " (Streamline 1.x frames are followed)" : " (not followed: the guessed camera is used, and the missing hooks are tried again)");
	}
	return complete;
}

} // namespace

bool sl1_process()
{
	// (Only once every essential hook is on: a partly hooked interposer hands over none of the camera, tag or
	// evaluation calls the add-on needs, so the game is treated as one without Streamline until the rest is on.)
	return g_state.load(std::memory_order_acquire) == kInstalled;
}

void sl1_poll()
{
	const int state = g_state.load(std::memory_order_acquire);
	if (state == kInstalled || state == kLeftAlone)
		return;
	HMODULE module = GetModuleHandleW(L"sl.interposer.dll");
	if (module == nullptr)
		return;
	if (!is_sl1_exports(module))
	{
		// (A 2.x interposer, or not Streamline's: left alone for good.)
		int expected = state == kPartial ? kPartial : kNotYet;
		if (g_state.compare_exchange_strong(expected, kLeftAlone, std::memory_order_acq_rel))
			logf("Frame Warp [SL1]: sl.interposer.dll at %p does not export the 1.x functions: left alone (not a Streamline 1.x game)", static_cast<void *>(module));
		return;
	}
	int expected = kNotYet;
	if (state == kPartial)
	{
		// (Some hooks could not be placed before: the missing ones are tried again once a second, so a function that
		// was too short to patch the first time (or not there yet), or a transaction that failed, can still be taken.)
		static ULONGLONG last_try = 0;
		const ULONGLONG now = GetTickCount64();
		if (last_try != 0 && now - last_try < 1000)
			return;
		if (module != g_module)
		{
			// (Another sl.interposer.dll than the one hooked: its hooks are not ours to touch; left alone.)
			expected = kPartial;
			if (g_state.compare_exchange_strong(expected, kLeftAlone, std::memory_order_acq_rel))
				logf("Frame Warp [SL1]: sl.interposer.dll is not the one hooked before (%p, was %p): left alone", static_cast<void *>(module), static_cast<void *>(g_module));
			return;
		}
		expected = kPartial;
		if (!g_state.compare_exchange_strong(expected, kInstalling, std::memory_order_acq_rel))
			return;
		last_try = now;
		const bool complete = install(module);
		g_state.store(complete ? kInstalled : kPartial, std::memory_order_release);
		return;
	}
	if (!g_state.compare_exchange_strong(expected, kInstalling, std::memory_order_acq_rel))
		return;
	g_module = module;
	const bool complete = install(module);
	g_state.store(complete ? kInstalled : kPartial, std::memory_order_release);
}

void sl1_shutdown()
{
	int expected = g_state.load(std::memory_order_acquire);
	if (expected != kInstalled && expected != kPartial)
		return;
	if (!g_state.compare_exchange_strong(expected, kInstalling, std::memory_order_acq_rel))
		return;
	bool any = false;
	for (size_t i = 0; i < kHookCount; i++)
		any = any || g_attached[i];
	if (any && DetourTransactionBegin() == NO_ERROR)
	{
		DetourUpdateThread(GetCurrentThread());
		for (size_t i = 0; i < kHookCount; i++)
			if (g_attached[i])
				DetourDetach(kHooks[i].real, kHooks[i].ours);
		const LONG commit = DetourTransactionCommit();
		if (commit != NO_ERROR)
			logf("Frame Warp [SL1]: Detours could not take the hooks out of sl.interposer.dll (error %ld)", commit);
	}
	for (size_t i = 0; i < kHookCount; i++)
	{
		*kHooks[i].real = nullptr;
		g_attached[i] = false;
	}
	g_reported = -1;
	g_module = nullptr;
	g_state.store(kNotYet, std::memory_order_release);
}
