from pathlib import Path
s=Path('src/framewarp.cpp').read_text(encoding='utf8')
# Exercise the real load path without a running ReShade host.
read_move = 'reshade::get_config_value(nullptr, "FrameWarp", "Movement", move)'
assert s.count(read_move) == 1
s = s.replace(read_move, 'test_get_movement(move)')
read_timing = 'reshade::get_config_value(nullptr, "FrameWarp", "FrameGenTiming", timing)'
assert s.count(read_timing) == 1
s = s.replace(read_timing, 'test_get_timing(timing)')
read_aware = 'reshade::get_config_value(nullptr, "FrameWarp", "ExtraMotionAware", aware)'
assert s.count(read_aware) == 1
s = s.replace(read_aware, 'test_get_motion_aware(aware)')
read_capture = 'reshade::get_config_value(nullptr, "FrameWarp", "ExtraMotionCapture", capture)'
assert s.count(read_capture) == 1
s = s.replace(read_capture, 'test_get_motion_capture(capture)')
s=s.replace('reshade::log::message(reshade::log::level::info, text);','test_say(text);')
# Saving a setting in the test program is just noted, never written (there is no ReShade host to call).
save = 'reshade::set_config_value('
assert s.count(save) >= 1
s = s.replace(save, 'test_set_config_value(')
start=s.index('static std::wstring beside(')
end=s.index('\n}',start)+2
s=s[:start]+'''// (No ReShade in the test program: saving a setting is just noted, never written.)
template <typename... A> static void test_set_config_value(A &&...) {}
static std::wstring beside(const wchar_t *name)
{
    static const auto folder = [] {
        auto dir = std::filesystem::temp_directory_path() / (L"FrameWarpTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        if (!std::filesystem::create_directory(dir)) std::abort();
        return dir;
    }();
    return (folder / name).wstring();
}'''+s[end:]
Path('build/test_addon.cpp').write_text(s,encoding='utf8')
