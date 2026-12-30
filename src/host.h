#pragma once
// Host seam for src/framewarp.cpp: the few services the add-on takes from its host (ReShade) and from the module
// it lives in. The defaults are the add-on's real calls. The offline camera test includes framewarp.cpp directly
// and replaces these hooks before it calls into the add-on, so no source text is rewritten for the tests.
// The hooks are set once at start-up (or by a test before its first call) and are not changed while running.

#include <windows.h>
#include <string>
#include <type_traits>
#include <reshade.hpp>

namespace host
{
struct Hooks
{
	// A file next to the add-on module (the module is passed in; nullptr in the test program is the test's own).
	std::wstring (*beside)(HMODULE module, const wchar_t *name);
	// One line of the add-on's log.
	void (*log_info)(const char *text);
	// Settings in the host's file; false when the key has no saved value.
	bool (*get_bool)(const char *key, bool &value);
	bool (*get_int)(const char *key, int &value);
	bool (*get_float)(const char *key, float &value);
	void (*set_bool)(const char *key, bool value);
	void (*set_int)(const char *key, int value);
	void (*set_float)(const char *key, float value);
};

inline std::wstring default_beside(HMODULE module, const wchar_t *name)
{
	wchar_t path[MAX_PATH] = L"";
	GetModuleFileNameW(module, path, MAX_PATH);
	wchar_t *slash = wcsrchr(path, L'\\');
	if (slash != nullptr)
		slash[name[0] != 0 ? 1 : 0] = 0;
	return std::wstring(path) + name;
}

inline void default_log_info(const char *text)
{
	reshade::log::message(reshade::log::level::info, text);
}

inline bool default_get_bool(const char *key, bool &value)
{
	return reshade::get_config_value(nullptr, "FrameWarp", key, value);
}
inline bool default_get_int(const char *key, int &value)
{
	return reshade::get_config_value(nullptr, "FrameWarp", key, value);
}
inline bool default_get_float(const char *key, float &value)
{
	return reshade::get_config_value(nullptr, "FrameWarp", key, value);
}
inline void default_set_bool(const char *key, bool value)
{
	reshade::set_config_value(nullptr, "FrameWarp", key, value);
}
inline void default_set_int(const char *key, int value)
{
	reshade::set_config_value(nullptr, "FrameWarp", key, value);
}
inline void default_set_float(const char *key, float value)
{
	reshade::set_config_value(nullptr, "FrameWarp", key, value);
}

inline Hooks hooks = {default_beside, default_log_info, default_get_bool, default_get_int, default_get_float,
	default_set_bool, default_set_int, default_set_float};

inline void log_info(const char *text)
{
	hooks.log_info(text);
}

template <typename T>
inline bool get_config(const char *key, T &value)
{
	static_assert(std::is_same_v<T, bool> || std::is_same_v<T, int> || std::is_same_v<T, float>, "setting type");
	if constexpr (std::is_same_v<T, bool>)
		return hooks.get_bool(key, value);
	else if constexpr (std::is_same_v<T, int>)
		return hooks.get_int(key, value);
	else
		return hooks.get_float(key, value);
}

template <typename T>
inline void set_config(const char *key, T value)
{
	static_assert(std::is_same_v<T, bool> || std::is_same_v<T, int> || std::is_same_v<T, float>, "setting type");
	if constexpr (std::is_same_v<T, bool>)
		hooks.set_bool(key, value);
	else if constexpr (std::is_same_v<T, int>)
		hooks.set_int(key, value);
	else
		hooks.set_float(key, value);
}
}
