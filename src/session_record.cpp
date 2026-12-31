// Session diagnostics recorder: core (clock helpers, the bounded lock-free ring, the producer recorder and
// small formatting helpers). Included by session_record.cpp in order with p2..p4.
#include "session_record.h"

#include <dxgi1_4.h>
#include <dwmapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "dwmapi.lib")

namespace session_record
{
namespace
{

// --- QPC helpers (nanoseconds for the cost measurements, microseconds for the records) ---------------------

struct QpcState
{
	uint64_t freq = 1;
	LARGE_INTEGER origin = {};
};

QpcState &qpc_state()
{
	static QpcState state = [] {
		QpcState s;
		LARGE_INTEGER f = {};
		QueryPerformanceFrequency(&f);
		s.freq = f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 1;
		QueryPerformanceCounter(&s.origin);
		return s;
	}();
	return state;
}

uint64_t qpc_ns()
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	const QpcState &s = qpc_state();
	const uint64_t t = now.QuadPart >= s.origin.QuadPart ? static_cast<uint64_t>(now.QuadPart - s.origin.QuadPart) : 0;
	return (t / s.freq) * 1000000000ull + (t % s.freq) * 1000000000ull / s.freq;
}

// --- Small string helpers ---------------------------------------------------------------------------------

void appendf(std::string &out, const char *format, ...)
{
	va_list ap, again;
	va_start(ap, format);
	va_copy(again, ap);
	const int length = _vscprintf(format, ap);
	va_end(ap);
	if (length <= 0)
	{
		va_end(again);
		return;
	}
	const size_t old = out.size();
	out.resize(old + static_cast<size_t>(length) + 1);
	vsnprintf(out.data() + old, static_cast<size_t>(length) + 1, format, again);
	va_end(again);
	out.resize(old + static_cast<size_t>(length));
}

std::string strf(const char *format, ...)
{
	va_list ap, again;
	va_start(ap, format);
	va_copy(again, ap);
	const int length = _vscprintf(format, ap);
	va_end(ap);
	std::string out;
	if (length <= 0)
	{
		va_end(again);
		return out;
	}
	out.resize(static_cast<size_t>(length) + 1);
	vsnprintf(out.data(), out.size(), format, again);
	va_end(again);
	out.resize(static_cast<size_t>(length));
	return out;
}

std::wstring widen(const char *text)
{
	if (text == nullptr || *text == '\0')
		return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
	if (n <= 0)
		return std::wstring();
	std::wstring out(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), n);
	out.resize(static_cast<size_t>(n - 1));
	return out;
}

std::string narrow(const wchar_t *text)
{
	if (text == nullptr || *text == L'\0')
		return std::string();
	const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (n <= 0)
		return std::string();
	std::string out(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
	out.resize(static_cast<size_t>(n - 1));
	return out;
}

std::wstring path_join(const std::wstring &folder, const std::wstring &name)
{
	if (folder.empty())
		return name;
	if (folder.back() == L'\\' || folder.back() == L'/')
		return folder + name;
	return folder + L"\\" + name;
}

bool file_exists(const std::wstring &path)
{
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::string hresult_text(uint64_t value)
{
	if (value == 0)
		return "no HRESULT";
	return strf("0x%08lX", static_cast<unsigned long>(static_cast<uint32_t>(value)));
}

// "MM:SS.s" (or "HH:MM:SS.s" past an hour) for elapsed microseconds.
std::string clock_text(uint64_t elapsed_us)
{
	const uint64_t tenths = elapsed_us / 100000;
	const uint64_t hours = tenths / 36000;
	const uint64_t minutes = (tenths / 600) % 60;
	const uint64_t seconds = (tenths / 10) % 60;
	if (hours > 0)
		return strf("%llu:%02llu:%02llu.%llu", static_cast<unsigned long long>(hours), static_cast<unsigned long long>(minutes),
			static_cast<unsigned long long>(seconds), static_cast<unsigned long long>(tenths % 10));
	return strf("%02llu:%02llu.%llu", static_cast<unsigned long long>(minutes), static_cast<unsigned long long>(seconds),
		static_cast<unsigned long long>(tenths % 10));
}

std::string stamp_text(uint64_t start_us, uint64_t at_us)
{
	return clock_text(at_us >= start_us ? at_us - start_us : 0);
}

} // namespace

// --- Ring: bounded MPMC queue with per-cell sequence numbers ----------------------------------------------

Ring::Ring(size_t capacity)
{
	// Capacity is rounded up to a power of two (at least 2) so the cell index is a cheap mask.
	size_t rounded = 2;
	while (rounded < capacity)
		rounded <<= 1;
	capacity_ = rounded;
	mask_ = rounded - 1;
	cells_ = new Cell[rounded];
	for (size_t i = 0; i < rounded; i++)
		cells_[i].seq.store(i, std::memory_order_relaxed);
	enqueue_pos_.store(0, std::memory_order_relaxed);
	dequeue_pos_.store(0, std::memory_order_relaxed);
}

Ring::~Ring()
{
	delete[] cells_;
}

bool Ring::push(Record &record)
{
	size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
	Cell *cell = nullptr;
	for (;;)
	{
		cell = &cells_[pos & mask_];
		const size_t seq = cell->seq.load(std::memory_order_acquire);
		const intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
		if (dif == 0)
		{
			if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
				break;
		}
		else if (dif < 0)
			return false;
		else
			pos = enqueue_pos_.load(std::memory_order_relaxed);
	}
	record.seq = static_cast<uint64_t>(pos);
	cell->record = record;
	cell->seq.store(pos + 1, std::memory_order_release);
	return true;
}

bool Ring::pop(Record &record)
{
	size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
	for (;;)
	{
		Cell *cell = &cells_[pos & mask_];
		const size_t seq = cell->seq.load(std::memory_order_acquire);
		const intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos + 1);
		if (dif == 0)
		{
			if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
			{
				record = cell->record;
				cell->seq.store(pos + capacity_, std::memory_order_release);
				return true;
			}
		}
		else if (dif < 0)
			return false;
		else
			pos = dequeue_pos_.load(std::memory_order_relaxed);
	}
}

// --- Recorder: the producer side (ring push, drop counts, measured enqueue cost) ------------------------

Recorder::Recorder(size_t capacity) : ring_(capacity)
{
	for (size_t i = 0; i < producer_count; i++)
	{
		drops_[i].store(0, std::memory_order_relaxed);
		cost_sum_ns_[i].store(0, std::memory_order_relaxed);
		cost_count_[i].store(0, std::memory_order_relaxed);
		cost_worst_ns_[i].store(0, std::memory_order_relaxed);
	}
}

bool Recorder::enqueue(Producer producer, Record &record)
{
	const size_t index = producer < producer_count ? static_cast<size_t>(producer) : 0;
	const uint64_t began = qpc_ns();
	const bool ok = ring_.push(record);
	const uint64_t took = qpc_ns() - began;
	if (!ok)
	{
		drops_[index].fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	cost_sum_ns_[index].fetch_add(took, std::memory_order_relaxed);
	cost_count_[index].fetch_add(1, std::memory_order_relaxed);
	uint64_t worst = cost_worst_ns_[index].load(std::memory_order_relaxed);
	while (took > worst && !cost_worst_ns_[index].compare_exchange_weak(worst, took, std::memory_order_relaxed))
	{
	}
	return true;
}

bool Recorder::pop(Record &record)
{
	return ring_.pop(record);
}

uint64_t Recorder::total_drops() const
{
	uint64_t sum = 0;
	for (size_t i = 0; i < producer_count; i++)
		sum += drops_[i].load(std::memory_order_relaxed);
	return sum;
}

void Recorder::take_cost(uint64_t (&sum_ns)[producer_count], uint64_t (&count)[producer_count], uint64_t (&worst_ns)[producer_count])
{
	for (size_t i = 0; i < producer_count; i++)
	{
		sum_ns[i] = cost_sum_ns_[i].exchange(0, std::memory_order_relaxed);
		count[i] = cost_count_[i].exchange(0, std::memory_order_relaxed);
		worst_ns[i] = cost_worst_ns_[i].exchange(0, std::memory_order_relaxed);
	}
}

void Recorder::reset_counts()
{
	for (size_t i = 0; i < producer_count; i++)
	{
		drops_[i].store(0, std::memory_order_relaxed);
		cost_sum_ns_[i].store(0, std::memory_order_relaxed);
		cost_count_[i].store(0, std::memory_order_relaxed);
		cost_worst_ns_[i].store(0, std::memory_order_relaxed);
	}
}

} // namespace session_record

// Session diagnostics recorder: the writer's state, file setup, pruning, headers and the timeline rows.
#include <share.h>

namespace session_record
{
namespace
{

enum BeatSource : uint8_t
{
	beat_unknown = 0,
	beat_layer,   // layer on top: refresh period x pace (high confidence)
	beat_cap,     // layer not on top, a cap is configured (medium)
	beat_anchor    // layer not on top, no cap: pinned median of the first stable 10 s of game hand-overs (medium)
};

struct Beat
{
	bool known = false;
	double us = 0;
	BeatSource source = beat_unknown;
};

const char *beat_source_text(BeatSource source)
{
	switch (source)
	{
	case beat_layer: return "layer on top, refresh x pace";
	case beat_cap: return "configured cap";
	case beat_anchor: return "session anchor";
	default: return "none";
	}
}

const char *beat_confidence_text(BeatSource source)
{
	switch (source)
	{
	case beat_layer: return "high";
	case beat_cap: return "medium";
	case beat_anchor: return "medium";
	default: return "unknown";
	}
}

const char *source_text(uint16_t code)
{
	switch (code)
	{
	case src_game: return "G";
	case src_layer: return "L";
	case src_aim: return "A";
	case src_beneath: return "g";
	default: return "?";
	}
}

const char *fence_state_text(uint16_t state)
{
	switch (state)
	{
	case fence_done: return "done";
	case fence_timeout: return "timeout";
	case fence_setup: return "setup";
	default: return "none";
	}
}

// One set of counters: a window or the whole session.
struct Acc
{
	uint64_t rows[src_count] = {};
	uint64_t outcomes[out_count] = {};
	uint64_t lifecycle = 0;
	uint64_t game_requests = 0;
	uint64_t finish_returns = 0;
	uint64_t held_count = 0, held_sum_us = 0, held_worst_us = 0, cap_hits = 0;
	uint64_t layer_count = 0, layer_work_sum_us = 0, layer_work_worst_us = 0, layer_wait_sum_us = 0, layer_wait_worst_us = 0;
	uint64_t hook_sum_us = 0, hook_worst_us = 0, hook_count = 0;
	uint64_t sub_fence_sum_us = 0, sub_fence_worst_us = 0, sub_fence_count = 0;
	uint64_t hand_fence_sum_us = 0, hand_fence_worst_us = 0, hand_fence_count = 0;
	uint64_t fence_states[3] = {};
	uint64_t late_count = 0, late_worst_us = 0;
	uint64_t layer_stats_calls = 0, layer_stats_valid = 0, layer_presents = 0, layer_present_refresh = 0, layer_sync = 0;
	uint64_t layer_refresh_reads = 0; // valid layer present-refresh deltas in this window
	uint64_t refresh_windows = 0, handover_checked_rows = 0; // windows with refresh data, and their screen hand-overs
	uint64_t game_stats_calls = 0, game_stats_valid = 0, game_presents = 0, game_present_refresh = 0, game_sync = 0;
	uint64_t unclassified_gaps = 0;
	uint64_t text_truncated = 0;
	uint64_t stall_count[3] = {};
	uint64_t stall_lost_us[3] = {};
	bool vmem_valid = false;
	uint64_t vmem_peak_local = 0, vmem_peak_shared = 0;
	uint64_t vmem_last_local = 0, vmem_last_local_budget = 0, vmem_last_shared = 0, vmem_last_shared_budget = 0;
};

void add_acc(Acc &total, const Acc &win)
{
	for (size_t i = 0; i < src_count; i++)
		total.rows[i] += win.rows[i];
	for (size_t i = 0; i < out_count; i++)
		total.outcomes[i] += win.outcomes[i];
	total.lifecycle += win.lifecycle;
	total.game_requests += win.game_requests;
	total.finish_returns += win.finish_returns;
	total.held_count += win.held_count;
	total.held_sum_us += win.held_sum_us;
	total.held_worst_us = (std::max)(total.held_worst_us, win.held_worst_us);
	total.cap_hits += win.cap_hits;
	total.layer_count += win.layer_count;
	total.layer_work_sum_us += win.layer_work_sum_us;
	total.layer_work_worst_us = (std::max)(total.layer_work_worst_us, win.layer_work_worst_us);
	total.layer_wait_sum_us += win.layer_wait_sum_us;
	total.layer_wait_worst_us = (std::max)(total.layer_wait_worst_us, win.layer_wait_worst_us);
	total.hook_sum_us += win.hook_sum_us;
	total.hook_worst_us = (std::max)(total.hook_worst_us, win.hook_worst_us);
	total.hook_count += win.hook_count;
	total.sub_fence_sum_us += win.sub_fence_sum_us;
	total.sub_fence_worst_us = (std::max)(total.sub_fence_worst_us, win.sub_fence_worst_us);
	total.sub_fence_count += win.sub_fence_count;
	total.hand_fence_sum_us += win.hand_fence_sum_us;
	total.hand_fence_worst_us = (std::max)(total.hand_fence_worst_us, win.hand_fence_worst_us);
	total.hand_fence_count += win.hand_fence_count;
	for (size_t i = 0; i < 3; i++)
		total.fence_states[i] += win.fence_states[i];
	total.late_count += win.late_count;
	total.late_worst_us = (std::max)(total.late_worst_us, win.late_worst_us);
	total.layer_stats_calls += win.layer_stats_calls;
	total.layer_stats_valid += win.layer_stats_valid;
	total.layer_presents += win.layer_presents;
	total.layer_present_refresh += win.layer_present_refresh;
	total.layer_sync += win.layer_sync;
	total.layer_refresh_reads += win.layer_refresh_reads;
	total.refresh_windows += win.refresh_windows;
	total.handover_checked_rows += win.handover_checked_rows;
	total.game_stats_calls += win.game_stats_calls;
	total.game_stats_valid += win.game_stats_valid;
	total.game_presents += win.game_presents;
	total.game_present_refresh += win.game_present_refresh;
	total.game_sync += win.game_sync;
	total.unclassified_gaps += win.unclassified_gaps;
	total.text_truncated += win.text_truncated;
	for (size_t i = 0; i < 3; i++)
	{
		total.stall_count[i] += win.stall_count[i];
		total.stall_lost_us[i] += win.stall_lost_us[i];
	}
	if (win.vmem_valid)
	{
		total.vmem_valid = true;
		total.vmem_peak_local = (std::max)(total.vmem_peak_local, win.vmem_peak_local);
		total.vmem_peak_shared = (std::max)(total.vmem_peak_shared, win.vmem_peak_shared);
		total.vmem_last_local = win.vmem_last_local;
		total.vmem_last_local_budget = win.vmem_last_local_budget;
		total.vmem_last_shared = win.vmem_last_shared;
		total.vmem_last_shared_budget = win.vmem_last_shared_budget;
	}
}

struct GapRec
{
	uint64_t gap_us = 0;
	uint64_t at_us = 0;
	uint64_t seq = 0;
	uint16_t src = src_game;
	bool beat_known = false;
	double beat_us = 0;
	BeatSource beat_source = beat_unknown;
};

struct WorstGap
{
	uint64_t gap_us = 0;
	uint64_t at_us = 0;
	std::string row;
	std::string state;
};

struct WindowRow
{
	uint32_t index = 0;
	uint64_t begin_us = 0, end_us = 0;
	double rate = 0, p50_ms = 0, p95_ms = 0, worst_ms = 0, observed_ms = 0, expected_ms = 0;
	double hand_fence_avg = 0, hand_fence_worst = 0, sub_fence_avg = 0, sub_fence_worst = 0;
	double held_avg_ms = 0, vmem_local_gb = 0;
	uint64_t stall2 = 0, stall3 = 0, held_count = 0, fence_done = 0, fence_timeout = 0, fence_setup = 0;
	bool beat_known = false, vmem_valid = false;
	BeatSource beat_source = beat_unknown;
};

struct MarkerInfo
{
	uint32_t number = 0;
	uint64_t at_us = 0;
	std::string clock;
	std::string figures;
	uint64_t gaps_over_15 = 0;
};

struct HistEntry
{
	uint64_t stamp_us = 0;
	uint64_t seq = 0;
	std::string text;
};

struct IncidentState
{
	FILE *file = nullptr;
	std::wstring path;
	uint64_t opened_us = 0;
	uint64_t close_us = 0;
	uint32_t number = 0;
	bool open = false;
};

// DWM is used for the display's refresh rate only: its cRefresh counts composition cycles (about 1.5 per display
// refresh on a 60 Hz screen in the field), not refreshes, so the refresh count comes from the layer chain.
struct DwmSample
{
	bool ok = false;
	uint64_t period_us = 0;
};

DwmSample read_dwm()
{
	DwmSample out;
	DWM_TIMING_INFO info = {};
	info.cbSize = sizeof(info);
	if (FAILED(DwmGetCompositionTimingInfo(nullptr, &info)))
		return out;
	if (info.rateRefresh.uiNumerator == 0 || info.rateRefresh.uiDenominator == 0)
		return out;
	out.ok = true;
	out.period_us = static_cast<uint64_t>(info.rateRefresh.uiDenominator) * 1000000ull / info.rateRefresh.uiNumerator;
	return out;
}

std::wstring local_time_text(const SYSTEMTIME &st, bool with_date)
{
	wchar_t buffer[64];
	if (with_date)
		swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	else
		swprintf_s(buffer, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
	return buffer;
}

std::wstring run_id_of_file(const std::wstring &name)
{
	static const wchar_t *const suffixes[] = {L"-frames.csv", L"-events.log", L"-report.txt", L"-report.tmp"};
	for (const wchar_t *suffix : suffixes)
	{
		const std::wstring tail(suffix);
		if (name.size() > tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0)
			return name.substr(0, name.size() - tail.size());
	}
	const std::wstring incident = L"-incident-";
	const size_t at = name.rfind(incident);
	if (at != std::wstring::npos && name.size() > at + incident.size() + 4 && name.compare(name.size() - 4, 4, L".txt") == 0)
		return name.substr(0, at);
	return std::wstring();
}

bool belongs_to_run(const std::wstring &name, const std::wstring &run)
{
	if (name.size() <= run.size() + 1 || name.compare(0, run.size(), run) != 0 || name[run.size()] != L'-')
		return false;
	const std::wstring rest = name.substr(run.size() + 1);
	if (rest == L"frames.csv" || rest == L"events.log" || rest == L"report.txt" || rest == L"report.tmp")
		return true;
	if (rest.size() > 9 && rest.compare(0, 9, L"incident-") == 0 && rest.compare(rest.size() - 4, 4, L".txt") == 0)
		return true;
	return false;
}

} // namespace

class WriterImpl : public Writer
{
public:
	WriterImpl() = default;
	~WriterImpl() override { close_files(); }

	bool open(const Config &config, uint64_t now, std::string *error, Recorder *cost);
	void consume(const Record &record) override;
	void advance(uint64_t now) override;
	void finish(uint64_t now) override;
	const std::wstring &run_id() const override { return run_id_; }
	const std::wstring &frames_path() const override { return frames_path_; }
	const std::wstring &events_path() const override { return events_path_; }
	const std::wstring &report_path() const override { return report_path_; }
	uint32_t incidents_opened() const override { return incidents_opened_; }

private:
	// Files and setup.
	void close_files();
	void write_headers();
	void prune_old_runs();
	bool create_run_id(std::string *error);
	void write_csv_row(const Record &hand, const Record *fence, bool gap_known, uint64_t gap_us);
	std::wstring describe_config_lines() const;

	// Timeline rows and statistics (p3_stats.inc).
	void emit_row(const Record &hand, const Record *fence);
	void flush_pending(uint64_t now, const Record *fence);
	void process_gap(const Record &row, uint64_t gap_us, bool gap_known);
	void append_worst_gap(const GapRec &gap, const std::string &row_text);
	std::string state_summary(uint64_t at_us) const;
	std::string vmem_text() const;
	std::vector<uint64_t> window_gaps_ms() const;
	void close_window(uint64_t end_us, bool final_short);
	void write_window_lines(uint64_t begin_us, uint64_t end_us, double window_seconds);
	void write_report();
	bool replace_report_file(const std::string &body);
	void handle_outcome(const Record &record);
	void handle_lifecycle(const Record &record);
	void handle_marker(const Record &record);
	void handle_text(const Record &record);
	void handle_stats(const Record &record, bool layer);
	Beat beat_for_row(const Record &row) const;
	void update_anchor(uint64_t at_us, const Record &row, uint64_t gap_us, bool is_game_gap);
	void anchor_check_block(int block, uint64_t now_us);
	void check_cadence_shift(uint64_t begin_us, uint64_t end_us, double median_us, const Beat &beat);

	// Event lines and incidents (p4_runtime.inc).
	void emit_event(uint64_t stamp_us, const std::string &line, bool also_log);
	void hist_add(uint64_t stamp_us, uint64_t seq, const std::string &text);
	void hist_trim(uint64_t now_us);
	void incident_trigger(uint64_t at_us, uint64_t seq, const std::string &trigger_line, const Record *trigger);
	void incident_note(uint64_t at_us, const std::string &line);
	void close_incident(uint64_t now_us);
	void sample_system_data(uint64_t now_us, bool force_dwm);
	std::string describe_record(const Record &record) const;
	std::string latest_state_brief(uint64_t now_us) const;

	Config cfg_;
	Recorder *cost_ = nullptr;
	std::wstring run_id_, folder_, frames_path_, events_path_, report_path_, report_tmp_;
	std::string start_local_;
	FILE *frames_ = nullptr;
	FILE *events_ = nullptr;
	uint64_t start_us_ = 0;
	uint64_t window_start_us_ = 0;
	uint64_t last_advance_us_ = 0;
	uint64_t last_sample_us_ = 0;
	uint64_t last_stall_line_us_ = 0;
	bool stall_line_written_ = false;
	uint32_t window_index_ = 0;
	uint32_t last_refresh_us_ = 0;
	uint32_t last_pace_ = 0;
	uint64_t last_screen_us_ = 0;
	bool last_screen_valid_ = false;
	uint16_t last_screen_src_ = src_game;
	bool finished_ = false;
	uint64_t finish_us_ = 0;
	uint64_t total_records_ = 0;
	uint64_t total_drops_ = 0;
	WindowCost total_cost_;

	Acc total_;
	Acc win_;
	std::vector<GapRec> win_gap_list_;
	std::vector<uint64_t> all_gaps_us_;
	std::vector<WorstGap> worst_gaps_;
	std::vector<MarkerInfo> markers_;
	std::vector<std::string> shift_events_;
	std::vector<WindowRow> window_rows_;
	std::deque<GapRec> recent_gaps_;
	Beat win_beat_;
	Beat last_beat_;
	bool degraded_prev_window_ = false;

	// Anchor (game-only median in the first stable 10 s blocks).
	bool anchor_pinned_ = false;
	double anchor_us_ = 0;
	int anchor_block_ = -1;
	std::vector<uint64_t> anchor_block_gaps_;

	// Cadence shift: three consecutive windows in the same direction, then return within 20%.
	int shift_dir_ = 0;
	int shift_run_ = 0;
	bool shift_active_ = false;

	// Pending layer row waiting for its fence record, and later rows held behind it.
	bool pending_ = false;
	Record pending_hand_;
	std::deque<Record> held_rows_;

	// Display statistics: GetFrameStatistics counts are cumulative for the chain's life, and present-refresh and
	// sync are the desktop's own refresh counters, so each valid read is turned into its change since the last one.
	struct StatsBase
	{
		bool have = false;
		uint64_t presents = 0, present_refresh = 0, sync = 0;
	};
	StatsBase layer_stats_base_, game_stats_base_;

	// Last known picture/fence state, for stall, marker and worst-gap lines.
	bool last_fence_valid_ = false;
	uint32_t last_pic_ = 0, last_frame_ = 0, last_take_ = 0, last_epoch_ = 0, last_gen_ = 0, last_mark_ = 0;
	uint64_t last_fence_value_ = 0;
	uint16_t last_fence_state_ = fence_timeout;
	uint64_t last_submit_fence_us_ = 0, last_hand_fence_us_ = 0;
	uint64_t last_layer_wait_us_ = 0, last_layer_work_us_ = 0, last_layer_age_us_ = 0;
	uint64_t last_row_at_us_ = 0;
	uint32_t last_stats_layer_presents_ = 0;
	bool have_enter_ = false;
	uint64_t last_enter_us_ = 0;

	// History (last 10 s) and the one open incident.
	std::deque<HistEntry> hist_;
	IncidentState incident_;
	uint32_t incidents_opened_ = 0;
	uint32_t triggers_over_cap_ = 0;
	bool dropped_since_clean_ = false;
};

bool WriterImpl::open(const Config &config, uint64_t now, std::string *error, Recorder *cost)
{
	cfg_ = config;
	cost_ = cost;
	if (cfg_.max_incidents == 0)
		cfg_.max_incidents = 20;
	if (cfg_.max_runs_kept == 0)
		cfg_.max_runs_kept = 20;
	folder_ = cfg_.folder;
	if (folder_.empty())
	{
		if (error)
			*error = "no folder configured";
		return false;
	}
	start_us_ = now;
	window_start_us_ = now;
	last_advance_us_ = now;
	last_sample_us_ = now;
	if (!create_run_id(error))
		return false;

	if (CreateDirectoryW(folder_.c_str(), nullptr) == 0 && GetLastError() != ERROR_ALREADY_EXISTS)
	{
		if (error)
			*error = "the session folder could not be made (" + narrow(folder_.c_str()) + ")";
		return false;
	}
	prune_old_runs();

	frames_path_ = path_join(folder_, run_id_ + L"-frames.csv");
	events_path_ = path_join(folder_, run_id_ + L"-events.log");
	report_path_ = path_join(folder_, run_id_ + L"-report.txt");
	report_tmp_ = path_join(folder_, run_id_ + L"-report.tmp");

	frames_ = _wfsopen(frames_path_.c_str(), L"wb", _SH_DENYNO);
	if (frames_ == nullptr)
	{
		if (error)
			*error = "the timeline file could not be opened (" + narrow(frames_path_.c_str()) + ")";
		return false;
	}
	events_ = _wfsopen(events_path_.c_str(), L"wb", _SH_DENYNO);
	if (events_ == nullptr)
	{
		if (error)
			*error = "the events file could not be opened (" + narrow(events_path_.c_str()) + ")";
		close_files();
		return false;
	}
	setvbuf(frames_, nullptr, _IOFBF, 64 * 1024);
	setvbuf(events_, nullptr, _IOFBF, 32 * 1024);

	if (cfg_.system_samples)
	{
		const DwmSample dwm = read_dwm();
		if (dwm.ok)
			last_refresh_us_ = static_cast<uint32_t>((std::min)(dwm.period_us, static_cast<uint64_t>(0xFFFFFFFFu)));
	}
	write_headers();
	write_report();
	return true;
}

bool WriterImpl::create_run_id(std::string *error)
{
	SYSTEMTIME st = {};
	GetLocalTime(&st);
	start_local_ = narrow(local_time_text(st, true).c_str());
	const DWORD pid = GetCurrentProcessId();
	wchar_t id[64];
	swprintf_s(id, L"%04u%02u%02u-%02u%02u%02u-p%lu", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
		static_cast<unsigned long>(pid));
	run_id_ = id;
	if (run_id_.empty())
	{
		if (error)
			*error = "no run id could be made";
		return false;
	}
	return true;
}

void WriterImpl::prune_old_runs()
{
	const size_t keep = cfg_.max_runs_kept > 0 ? cfg_.max_runs_kept : 20;
	const std::wstring pattern = path_join(folder_, L"*");
	WIN32_FIND_DATAW data = {};
	HANDLE find = FindFirstFileW(pattern.c_str(), &data);
	if (find == INVALID_HANDLE_VALUE)
		return;
	std::map<std::wstring, bool> runs;
	do
	{
		const std::wstring name = data.cFileName;
		const std::wstring run = run_id_of_file(name);
		if (!run.empty())
			runs[run] = true;
	} while (FindNextFileW(find, &data));
	FindClose(find);
	runs[run_id_] = true;
	if (runs.size() <= keep)
		return;
	// Run ids begin with the local start time, so newest first is descending order.
	std::vector<std::wstring> ordered;
	for (const auto &entry : runs)
		ordered.push_back(entry.first);
	std::sort(ordered.begin(), ordered.end(), std::greater<std::wstring>());
	for (size_t i = keep; i < ordered.size(); i++)
	{
		const std::wstring run = ordered[i];
		if (run == run_id_)
			continue;
		const std::wstring all = path_join(folder_, run + L"-*");
		HANDLE del = FindFirstFileW(all.c_str(), &data);
		if (del == INVALID_HANDLE_VALUE)
			continue;
		do
		{
			const std::wstring name = data.cFileName;
			if (belongs_to_run(name, run))
				DeleteFileW(path_join(folder_, name).c_str());
		} while (FindNextFileW(del, &data));
		FindClose(del);
	}
}

std::wstring WriterImpl::describe_config_lines() const
{
	std::wstring out;
	wchar_t buffer[512];
	swprintf_s(buffer, L"resolution: %ux%u\n", cfg_.width, cfg_.height);
	out += buffer;
	if (last_refresh_us_ > 0)
		swprintf_s(buffer, L"refresh period: %.3f ms\n", last_refresh_us_ / 1000.0);
	else
		swprintf_s(buffer, L"refresh period: unknown\n");
	out += buffer;
	swprintf_s(buffer, L"ExtraFps: %d\n", cfg_.extra_fps);
	out += buffer;
	swprintf_s(buffer, L"BaseFpsLimit: %.2f fps\n", cfg_.base_fps_limit_x100 / 100.0);
	out += buffer;
	out += cfg_.base_fps_cap ? L"BaseFpsCap: on\n" : L"BaseFpsCap: off\n";
	swprintf_s(buffer, L"InputDelay: %d ms\n", cfg_.input_delay_ms);
	out += buffer;
	out += cfg_.waitable_layer ? L"layer mode: waitable\n" : L"layer mode: test\n";
	return out;
}

void WriterImpl::write_headers()
{
	std::string head;
	appendf(head, "# run: %s\n", narrow(run_id_.c_str()).c_str());
	appendf(head, "# build: %s\n", cfg_.build);
	appendf(head, "# started: %s (local time)\n", start_local_.c_str());
	appendf(head, "# resolution: %ux%u\n", cfg_.width, cfg_.height);
	if (last_refresh_us_ > 0)
		appendf(head, "# refresh period: %.3f ms\n", last_refresh_us_ / 1000.0);
	else
		appendf(head, "# refresh period: unknown\n");
	appendf(head, "# ExtraFps: %d\n", cfg_.extra_fps);
	appendf(head, "# BaseFpsLimit: %.2f fps\n", cfg_.base_fps_limit_x100 / 100.0);
	appendf(head, "# BaseFpsCap: %s\n", cfg_.base_fps_cap ? "on" : "off");
	appendf(head, "# InputDelay: %d ms\n", cfg_.input_delay_ms);
	appendf(head, "# layer mode: %s\n", cfg_.waitable_layer ? "waitable" : "test");
	fwrite(head.data(), 1, head.size(), frames_);
	fflush(frames_);
	static const char *const columns =
		"t_ms,seq,src,over,gap_ms,late_us,refresh_us,pace,submit_fence_us,hand_fence_us,fence_state,fence,pic,frame,take,epoch,gen,wait_us,age_us,mark\n";
	fwrite(columns, 1, strlen(columns), frames_);
	fflush(frames_);

	std::string event_head;
	appendf(event_head, "# Frame Warp session %s started %s (local time)\n", narrow(run_id_.c_str()).c_str(), start_local_.c_str());
	fwrite(event_head.data(), 1, event_head.size(), events_);
	fflush(events_);
}

void WriterImpl::close_files()
{
	if (frames_ != nullptr)
	{
		fflush(frames_);
		fclose(frames_);
		frames_ = nullptr;
	}
	if (events_ != nullptr)
	{
		fflush(events_);
		fclose(events_);
		events_ = nullptr;
	}
	if (incident_.file != nullptr)
	{
		fflush(incident_.file);
		fclose(incident_.file);
		incident_.file = nullptr;
		incident_.open = false;
	}
}

// Writes one timeline row from a hand-over record and (for layer rows) its fence record. Gap columns are
// already accounted for by emit_row. Empty fields are left empty as the plan's column table requires.
void WriterImpl::write_csv_row(const Record &hand, const Record *fence, bool gap_known, uint64_t gap_us)
{
	if (frames_ == nullptr)
		return;
	const uint16_t src = hand.code;
	const bool layer_row = src == src_layer || src == src_aim;
	const bool over = (hand.flags & flag_over) != 0;
	const uint64_t t_us = hand.stamp_us >= start_us_ ? hand.stamp_us - start_us_ : 0;
	std::string row;
	appendf(row, "%.3f,%llu,%s,%d,", t_us / 1000.0, static_cast<unsigned long long>(hand.seq), source_text(src), over ? 1 : 0);
	if (src == src_beneath || !gap_known)
		row += ',';
	else
		appendf(row, "%.3f,", gap_us / 1000.0);
	if ((hand.flags & flag_late_known) != 0)
		appendf(row, "%llu,", static_cast<unsigned long long>(hand.value));
	else
		row += ',';
	const uint64_t refresh_us = layer_row ? hand.value2 : static_cast<uint64_t>(last_refresh_us_);
	if (refresh_us > 0)
		appendf(row, "%llu,", static_cast<unsigned long long>(refresh_us));
	else
		row += ',';
	if (layer_row)
		appendf(row, "%u,", hand.a);
	else if (src == src_beneath)
		appendf(row, "%u,", last_pace_);
	else
		row += "0,";
	const bool fence_is_done = layer_row && fence != nullptr && fence->code == fence_done;
	if (fence_is_done)
		appendf(row, "%llu,%llu,", static_cast<unsigned long long>(fence->value), static_cast<unsigned long long>(fence->value2));
	else
		row += ",,";
	if (layer_row && fence != nullptr)
		appendf(row, "%s,", fence_state_text(fence->code));
	else
		row += ',';
	if (layer_row && fence != nullptr)
		appendf(row, "%llu,", static_cast<unsigned long long>(fence->fence));
	else
		row += ',';
	if (layer_row)
		appendf(row, "%u,", hand.pic);
	else
		row += ',';
	appendf(row, "%u,", hand.frame);
	if (layer_row)
		appendf(row, "%u,", hand.take);
	else
		row += ',';
	appendf(row, "%u,%u,", hand.epoch, hand.gen);
	// wait_us and age_us: layer uses value3 (wait) and c (age); game uses value2 (wait) and value3 (age).
	if (layer_row)
		appendf(row, "%llu,%u,", static_cast<unsigned long long>(hand.value3), hand.c);
	else
		appendf(row, "%llu,%llu,", static_cast<unsigned long long>(hand.value2), static_cast<unsigned long long>(hand.value3));
	appendf(row, "%u\n", hand.mark);
	fwrite(row.data(), 1, row.size(), frames_);
	last_row_at_us_ = hand.stamp_us;
}

} // namespace session_record

// Session diagnostics recorder: timeline row emission, beat, stalls, cadence shift, window lines and the report.
namespace session_record
{
namespace
{

double percentile_us(const std::vector<uint64_t> &values, double fraction)
{
	if (values.empty())
		return 0;
	std::vector<uint64_t> sorted = values;
	std::sort(sorted.begin(), sorted.end());
	if (fraction <= 0)
		return static_cast<double>(sorted.front());
	if (fraction >= 1)
		return static_cast<double>(sorted.back());
	size_t index = static_cast<size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
	if (index > 0)
		index--;
	if (index >= sorted.size())
		index = sorted.size() - 1;
	return static_cast<double>(sorted[index]);
}

const char *eligible_text(uint32_t reason)
{
	switch (reason)
	{
	case eligible_off: return "Frame Warp is off (F10)";
	case eligible_gave_up: return "the add-on gave up on the layer";
	case eligible_menu_open: return "ReShade's menu is open";
	case eligible_no_game_window: return "the game's window is not known yet";
	case eligible_not_foreground: return "the game is not in the foreground";
	case eligible_minimised: return "the game's window is minimised";
	case eligible_extra_fps_zero: return "ExtraFps is 0";
	case eligible_breaker: return "another mod hooks the game's presenting";
	case eligible_generating: return "the game asked Streamline for frame generation";
	case eligible_paused: return "looking (freeze, zoom or black) or the test";
	case eligible_fallback_untrusted: return "the fallback camera is untrusted";
	case eligible_screen_failed: return "the layer's own swap chain gave up";
	case eligible_no_layer_object: return "the layer's queue or command list is not there";
	default: return "unknown reason";
	}
}

const char *outcome_text(uint16_t code)
{
	switch (code)
	{
	case out_same_aim: return "same_aim";
	case out_no_take: return "no_take";
	case out_not_shown: return "not_shown";
	case out_slot_passed: return "slot_passed";
	case out_card_busy: return "card_busy";
	case out_taken_replaced: return "taken_replaced";
	case out_taken_trimmed: return "taken_trimmed";
	case out_taken_stale: return "taken_stale";
	case out_warp_eval_failed: return "warp_eval_failed";
	case out_not_eligible: return "not_eligible";
	case out_no_recent_picture: return "no_recent_picture";
	case out_objects_unavailable: return "objects_unavailable";
	case out_reset_list: return "reset_list";
	case out_close_list: return "close_list";
	case out_present_failed: return "present_failed";
	case out_objects_failed: return "objects_failed";
	default: return "unknown";
	}
}

bool is_failure_outcome(uint16_t code)
{
	return code == out_reset_list || code == out_close_list || code == out_present_failed || code == out_objects_failed;
}

} // namespace

Beat WriterImpl::beat_for_row(const Record &row) const
{
	Beat beat;
	const uint16_t src = row.code;
	if (src == src_layer || src == src_aim)
	{
		if (row.value2 > 0 && row.a > 0)
		{
			beat.known = true;
			beat.us = static_cast<double>(row.value2) * static_cast<double>(row.a);
			beat.source = beat_layer;
		}
		return beat;
	}
	if (src == src_beneath && last_refresh_us_ > 0 && last_pace_ > 0)
	{
		beat.known = true;
		beat.us = static_cast<double>(last_refresh_us_) * static_cast<double>(last_pace_);
		beat.source = beat_layer;
		return beat;
	}
	if (cfg_.base_fps_cap && cfg_.base_fps_limit_x100 > 0)
	{
		beat.known = true;
		beat.us = 100000000.0 / static_cast<double>(cfg_.base_fps_limit_x100);
		beat.source = beat_cap;
		return beat;
	}
	if (anchor_pinned_ && anchor_us_ > 0)
	{
		beat.known = true;
		beat.us = anchor_us_;
		beat.source = beat_anchor;
	}
	return beat;
}

void WriterImpl::anchor_check_block(int block, uint64_t now_us)
{
	(void)now_us;
	if (anchor_pinned_)
		return;
	if (block < 0)
		block = 0;
	if (anchor_block_ == -1)
	{
		if (block < 6)
		{
			anchor_block_ = block;
			anchor_block_gaps_.clear();
		}
		else
			anchor_block_ = 6;
		return;
	}
	if (block == anchor_block_)
		return;
	if (anchor_block_ >= 0 && anchor_block_ < 6 && anchor_block_gaps_.size() >= 20)
	{
		const double median = percentile_us(anchor_block_gaps_, 0.5);
		const double p90 = percentile_us(anchor_block_gaps_, 0.9);
		if (median > 0 && p90 <= 2.5 * median)
		{
			anchor_pinned_ = true;
			anchor_us_ = median;
		}
	}
	if (!anchor_pinned_)
	{
		anchor_block_ = block < 6 ? block : 6;
		anchor_block_gaps_.clear();
	}
}

void WriterImpl::update_anchor(uint64_t at_us, const Record &row, uint64_t gap_us, bool is_game_gap)
{
	(void)row;
	if (anchor_pinned_)
		return;
	const int block = at_us >= start_us_ ? static_cast<int>((at_us - start_us_) / 10000000ull) : 0;
	anchor_check_block(block, at_us);
	if (anchor_pinned_ || block != anchor_block_ || block >= 6)
		return;
	if (is_game_gap)
		anchor_block_gaps_.push_back(gap_us);
}

std::string WriterImpl::vmem_text() const
{
	std::string text;
	if (!win_.vmem_valid)
		return "video memory not sampled";
	appendf(text, "video memory %.2f of %.2f GB in use (budget %.2f; peak sample %.2f), shared %.2f of %.2f GB",
		win_.vmem_last_local / 1073741824.0, win_.vmem_last_local_budget / 1073741824.0, win_.vmem_last_local_budget / 1073741824.0,
		win_.vmem_peak_local / 1073741824.0, win_.vmem_last_shared / 1073741824.0, win_.vmem_last_shared_budget / 1073741824.0);
	return text;
}

std::string WriterImpl::state_summary(uint64_t at_us) const
{
	std::string text;
	if (last_fence_valid_)
	{
		appendf(text, "last layer picture pic %u fence %llu: hand-over-to-fence %.1f ms, submission-to-fence %.1f ms, fence state %s; ",
			last_pic_, static_cast<unsigned long long>(last_fence_value_), last_hand_fence_us_ / 1000.0, last_submit_fence_us_ / 1000.0,
			fence_state_text(last_fence_state_));
	}
	else
		text += "no layer fence observed yet; ";
	const uint64_t age_us = at_us >= last_row_at_us_ ? at_us - last_row_at_us_ : 0;
	appendf(text, "game frame %u, %.1f ms old; %llu of %llu game presents held back; %s",
		last_frame_, age_us / 1000.0, static_cast<unsigned long long>(win_.held_count), static_cast<unsigned long long>(win_.game_requests), vmem_text().c_str());
	return text;
}

void WriterImpl::append_worst_gap(const GapRec &gap, const std::string &row_text)
{
	WorstGap item;
	item.gap_us = gap.gap_us;
	item.at_us = gap.at_us;
	item.row = row_text;
	item.state = state_summary(gap.at_us);
	worst_gaps_.push_back(item);
	std::sort(worst_gaps_.begin(), worst_gaps_.end(), [](const WorstGap &a, const WorstGap &b) { return a.gap_us > b.gap_us; });
	if (worst_gaps_.size() > 10)
		worst_gaps_.resize(10);
}

void WriterImpl::process_gap(const Record &row, uint64_t gap_us, bool gap_known)
{
	Beat beat = beat_for_row(row);
	if (beat.known)
	{
		win_beat_ = beat;
		last_beat_ = beat;
	}
	if (!gap_known)
		return;
	GapRec gap;
	gap.gap_us = gap_us;
	gap.at_us = row.stamp_us;
	gap.seq = row.seq;
	gap.src = row.code;
	gap.beat_known = beat.known;
	gap.beat_us = beat.us;
	gap.beat_source = beat.source;

	// Previous pictures: the last three screen hand-overs before this gap.
	std::string previous;
	const size_t count = win_gap_list_.size();
	for (size_t i = count > 3 ? count - 3 : 0; i < count; i++)
	{
		if (!previous.empty())
			previous += ", ";
		appendf(previous, "%s %.1f", source_text(win_gap_list_[i].src), win_gap_list_[i].gap_us / 1000.0);
	}
	if (previous.empty())
		previous = "none";

	win_gap_list_.push_back(gap);
	all_gaps_us_.push_back(gap_us);
	recent_gaps_.push_back(gap);
	while (!recent_gaps_.empty() && recent_gaps_.front().at_us + 3000000ull < row.stamp_us)
		recent_gaps_.pop_front();

	const bool is_game_gap = row.code == src_game;
	update_anchor(row.stamp_us, row, gap_us, is_game_gap);

	const std::string row_text = strf("src=%s seq=%llu frame=%u take=%u pic=%u epoch=%u gen=%u",
		source_text(row.code), static_cast<unsigned long long>(row.seq), row.frame, row.take, row.pic, row.epoch, row.gen);
	append_worst_gap(gap, row_text);

	if (!beat.known || beat.us <= 0)
	{
		win_.unclassified_gaps++;
		return;
	}
	const double ratio = static_cast<double>(gap_us) / beat.us;
	const double lost_us = static_cast<double>(gap_us) > beat.us ? static_cast<double>(gap_us) - beat.us : 0.0;
	// Over 1.5x is strict; 2x and 3x are reached at or above.
	if (static_cast<double>(gap_us) > beat.us * 1.5)
	{
		win_.stall_count[0]++;
		win_.stall_lost_us[0] += static_cast<uint64_t>(lost_us);
	}
	if (static_cast<double>(gap_us) >= beat.us * 2.0)
	{
		win_.stall_count[1]++;
		win_.stall_lost_us[1] += static_cast<uint64_t>(lost_us);
	}
	if (static_cast<double>(gap_us) >= beat.us * 3.0)
	{
		win_.stall_count[2]++;
		win_.stall_lost_us[2] += static_cast<uint64_t>(lost_us);
	}

	std::string stall_line;
	if (static_cast<double>(gap_us) >= beat.us * 2.0 && (!stall_line_written_ || row.stamp_us < last_stall_line_us_ || row.stamp_us - last_stall_line_us_ >= 200000))
	{
		stall_line_written_ = true;
		last_stall_line_us_ = row.stamp_us;
		appendf(stall_line, "Frame Warp stall: %.1f ms gap between hand-overs (beat %.1f ms, %.1fx; source %s); previous pictures: %s; %s",
			gap_us / 1000.0, beat.us / 1000.0, ratio, beat_source_text(beat.source), previous.c_str(), state_summary(row.stamp_us).c_str());
		emit_event(row.stamp_us, stall_line, true);
	}
	if (static_cast<double>(gap_us) >= beat.us * 3.0)
	{
		std::string trigger;
		appendf(trigger, "hand-over gap of %.1f ms is %.1fx the expected beat %.1f ms (%s)", gap_us / 1000.0, ratio, beat.us / 1000.0,
			beat_source_text(beat.source));
		incident_trigger(row.stamp_us, row.seq, trigger, &row);
	}
}

void WriterImpl::emit_row(const Record &hand, const Record *fence)
{
	const uint16_t src = hand.code;
	const bool layer_row = src == src_layer || src == src_aim;
	const bool screen_row = src != src_beneath;

	// Keep the last known state for the stall, marker and worst-gap lines.
	last_frame_ = hand.frame;
	last_epoch_ = hand.epoch;
	last_gen_ = hand.gen;
	last_mark_ = hand.mark;
	if (layer_row)
	{
		last_take_ = hand.take;
		last_pic_ = hand.pic;
		if (hand.value2 > 0)
			last_refresh_us_ = static_cast<uint32_t>(hand.value2);
		if (hand.a > 0)
			last_pace_ = hand.a;
		last_layer_wait_us_ = hand.value3;
		last_layer_work_us_ = hand.b;
		last_layer_age_us_ = hand.c;
	}

	uint64_t gap_us = 0;
	bool gap_known = false;
	if (screen_row && last_screen_valid_)
	{
		gap_us = hand.stamp_us >= last_screen_us_ ? hand.stamp_us - last_screen_us_ : 0;
		gap_known = true;
	}
	if (screen_row)
	{
		// Beat is read before the gap so a window with no gaps still reports the beat in use.
		const Beat b = beat_for_row(hand);
		if (b.known)
		{
			win_beat_ = b;
			last_beat_ = b;
		}
		process_gap(hand, gap_us, gap_known);
	}
	write_csv_row(hand, fence, gap_known, gap_us);
	win_.rows[src]++;
	if (screen_row)
	{
		last_screen_us_ = hand.stamp_us;
		last_screen_src_ = src;
		last_screen_valid_ = true;
	}

	if (layer_row)
	{
		win_.layer_count++;
		win_.layer_work_sum_us += hand.b;
		win_.layer_work_worst_us = (std::max)(win_.layer_work_worst_us, static_cast<uint64_t>(hand.b));
		win_.layer_wait_sum_us += hand.value3;
		win_.layer_wait_worst_us = (std::max)(win_.layer_wait_worst_us, hand.value3);
		if ((hand.flags & flag_late_known) != 0 && hand.value > 0)
		{
			win_.late_count++;
			win_.late_worst_us = (std::max)(win_.late_worst_us, hand.value);
		}
		if ((hand.flags & flag_degraded) != 0)
			win_.outcomes[out_warp_eval_failed]++;
	}
	else if ((hand.flags & flag_held) != 0)
	{
		const uint64_t wait_us = hand.value2;
		win_.held_count++;
		win_.held_sum_us += wait_us;
		win_.held_worst_us = (std::max)(win_.held_worst_us, wait_us);
		if ((hand.flags & flag_cap_hit) != 0)
			win_.cap_hits++;
	}
}

void WriterImpl::flush_pending(uint64_t now, const Record *fence)
{
	(void)now;
	if (!pending_)
		return;
	const Record hand = pending_hand_;
	pending_ = false;
	emit_row(hand, fence);
	while (!held_rows_.empty())
	{
		const Record next = held_rows_.front();
		held_rows_.pop_front();
		emit_row(next, nullptr);
	}
}

void WriterImpl::handle_text(const Record &record)
{
	if ((record.flags & flag_text_truncated) != 0)
		win_.text_truncated++;
	emit_event(record.stamp_us, record.text, false);
}

void WriterImpl::handle_stats(const Record &record, bool layer)
{
	const bool valid = (record.flags & flag_stats_valid) != 0;
	StatsBase &base = layer ? layer_stats_base_ : game_stats_base_;
	if (layer)
		win_.layer_stats_calls++;
	else
		win_.game_stats_calls++;
	if (!valid)
		return;
	if (layer)
		win_.layer_stats_valid++;
	else
		win_.game_stats_valid++;
	// The read's own share, counted once: PresentCount runs from zero for the chain, so a first read claims what it
	// shows, while present-refresh and sync are refresh counters whose absolute value means nothing (a first read,
	// or one after a counter went backwards, only sets the baseline for those).  A backwards present count means
	// the chain was made again: it starts from zero and so does the count.  The layer chain's own present-refresh
	// delta is also the window's refresh count; the game chain's counters can freeze and jump in bulk while the
	// layer covers its window, so its per-window shares are only the change since the last valid read.
	const bool refresh_delta_valid = base.have && record.value2 >= base.present_refresh;
	const uint64_t presents = base.have && record.value >= base.presents ? record.value - base.presents : record.value;
	const uint64_t present_refresh = refresh_delta_valid ? record.value2 - base.present_refresh : 0;
	const uint64_t sync = base.have && record.value3 >= base.sync ? record.value3 - base.sync : 0;
	base.have = true;
	base.presents = record.value;
	base.present_refresh = record.value2;
	base.sync = record.value3;
	if (layer)
	{
		win_.layer_presents += presents;
		win_.layer_present_refresh += present_refresh;
		win_.layer_sync += sync;
		win_.layer_refresh_reads += refresh_delta_valid ? 1 : 0;
	}
	else
	{
		win_.game_presents += presents;
		win_.game_present_refresh += present_refresh;
		win_.game_sync += sync;
	}
}

void WriterImpl::handle_lifecycle(const Record &record)
{
	win_.lifecycle++;
	std::string line;
	switch (record.code)
	{
	case life_epoch:
		last_epoch_ = static_cast<uint32_t>(record.value);
		appendf(line, "Frame Warp epoch: pictures let go of; epoch is now %u", static_cast<uint32_t>(record.value));
		break;
	case life_gen_device:
		last_gen_ = record.gen;
		appendf(line, "Frame Warp generation: the card's device was taken anew; generation is now %u", record.gen);
		break;
	case life_gen_swapchain:
		last_gen_ = record.gen;
		appendf(line, "Frame Warp generation: the game's swap chain was made or resized; generation is now %u", record.gen);
		break;
	case life_gen_layer_screen:
		last_gen_ = record.gen;
		appendf(line, "Frame Warp generation: the layer's screen was made anew; generation is now %u", record.gen);
		break;
	case life_gen_stats_failed:
		last_gen_ = record.gen;
		appendf(line, "Frame Warp generation: a layer screen make failed (%s); generation is now %u", hresult_text(record.value).c_str(), record.gen);
		break;
	default:
		appendf(line, "Frame Warp lifecycle event %u; generation is now %u", record.code, record.gen);
		break;
	}
	emit_event(record.stamp_us, line, true);
}

void WriterImpl::handle_outcome(const Record &record)
{
	const uint16_t code = record.code;
	if (code >= out_count)
		return;
	win_.outcomes[code]++;
	std::string line;
	if (code == out_not_eligible)
	{
		appendf(line, "Frame Warp layer not over the game: %s (taken pictures cleared %llu; frame %u epoch %u)", eligible_text(record.a),
			static_cast<unsigned long long>(record.value), record.frame, record.epoch);
		emit_event(record.stamp_us, line, true);
		return;
	}
	if (code == out_no_recent_picture)
	{
		line = "Frame Warp layer hidden: no taken picture for 150 ms; the game's own window is shown again";
		emit_event(record.stamp_us, line, true);
		return;
	}
	if (code == out_objects_unavailable)
	{
		appendf(line, "Frame Warp layer objects unavailable (%s); retried every 50 ms", hresult_text(record.value).c_str());
		emit_event(record.stamp_us, line, true);
		return;
	}
	if (is_failure_outcome(code))
	{
		appendf(line, "Frame Warp failure: %s (%s); frame %u take %u pic %u epoch %u gen %u", outcome_text(code), hresult_text(record.value).c_str(),
			record.frame, record.take, record.pic, record.epoch, record.gen);
		emit_event(record.stamp_us, line, true);
		std::string trigger;
		appendf(trigger, "failure %s (%s); frame %u take %u pic %u epoch %u gen %u", outcome_text(code), hresult_text(record.value).c_str(),
			record.frame, record.take, record.pic, record.epoch, record.gen);
		incident_trigger(record.stamp_us, record.seq, trigger, &record);
	}
}

void WriterImpl::handle_marker(const Record &record)
{
	last_mark_ = record.mark;
	uint64_t over15 = 0;
	for (const GapRec &gap : recent_gaps_)
	{
		if (gap.at_us + 3000000ull < record.stamp_us || gap.at_us > record.stamp_us)
			continue;
		if (gap.beat_known && gap.beat_us > 0 && static_cast<double>(gap.gap_us) > gap.beat_us * 1.5)
			over15++;
	}
	MarkerInfo info;
	info.number = record.mark;
	info.at_us = record.stamp_us;
	info.clock = stamp_text(start_us_, record.stamp_us);
	info.gaps_over_15 = over15;
	info.figures = state_summary(record.stamp_us);
	markers_.push_back(info);
	std::string line;
	appendf(line, "Frame Warp mark: %u at %s; gaps over 1.5x the beat in the 3 s before: %llu; %s", record.mark, info.clock.c_str(),
		static_cast<unsigned long long>(over15), info.figures.c_str());
	emit_event(record.stamp_us, line, true);
	std::string trigger;
	appendf(trigger, "player marker %u at %s", record.mark, info.clock.c_str());
	incident_trigger(record.stamp_us, record.seq, trigger, &record);
}

void WriterImpl::check_cadence_shift(uint64_t begin_us, uint64_t end_us, double median_us, const Beat &beat)
{
	if (!beat.known || beat.us <= 0 || median_us <= 0)
	{
		shift_dir_ = 0;
		shift_run_ = 0;
		return;
	}
	const double ratio = median_us / beat.us;
	int dir = 0;
	if (ratio >= 1.5)
		dir = 1;
	else if (ratio <= 1.0 / 1.5)
		dir = -1;
	if (dir != 0)
	{
		if (dir == shift_dir_)
			shift_run_++;
		else
		{
			shift_dir_ = dir;
			shift_run_ = 1;
		}
		if (shift_run_ >= 3 && !shift_active_)
		{
			shift_active_ = true;
			std::string line;
			appendf(line, "Frame Warp cadence shift: rolling median %.1f ms is %.2fx the expected beat %.1f ms (expected: %s; rolling: median of the window); the observed cadence is %s",
				median_us / 1000.0, ratio, beat.us / 1000.0, beat_source_text(beat.source), dir > 0 ? "slower" : "faster");
			emit_event(end_us, line, true);
			shift_events_.push_back(line);
			std::string trigger;
			appendf(trigger, "cadence shift: rolling median %.1f ms is %.2fx the expected beat %.1f ms (%s)", median_us / 1000.0, ratio, beat.us / 1000.0,
				beat_source_text(beat.source));
			incident_trigger(end_us, 0, trigger, nullptr);
		}
		return;
	}
	// Return to within 20% of the expected beat ends an active shift (and resets the run).
	if (shift_active_ && ratio >= 0.8 && ratio <= 1.2)
	{
		shift_active_ = false;
		std::string line;
		appendf(line, "Frame Warp cadence return: rolling median %.1f ms is within 20%% of the expected beat %.1f ms (expected: %s; rolling: median of the window)",
			median_us / 1000.0, beat.us / 1000.0, beat_source_text(beat.source));
		emit_event(end_us, line, true);
		shift_events_.push_back(line);
	}
	shift_dir_ = 0;
	shift_run_ = 0;
}

void WriterImpl::sample_system_data(uint64_t now_us, bool force_dwm)
{
	(void)force_dwm;
	if (!cfg_.system_samples)
		return;
	if (last_sample_us_ != 0 && now_us >= last_sample_us_ && now_us - last_sample_us_ < 1000000ull)
		return;
	last_sample_us_ = now_us;
	// Video memory: IDXGIAdapter3::QueryVideoMemoryInfo on the adapter of the device in use. Done on the writer
	// thread only, once a second; failures leave the window unsampled rather than reporting zero.
	if (cfg_.adapter == nullptr)
		return;
	LUID luid = {};
	if (!cfg_.adapter(luid))
		return;
	IDXGIFactory4 *factory = nullptr;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || factory == nullptr)
		return;
	IDXGIAdapter *adapter = nullptr;
	IDXGIAdapter3 *adapter3 = nullptr;
	HRESULT hr = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter));
	if (SUCCEEDED(hr) && adapter != nullptr)
		hr = adapter->QueryInterface(IID_PPV_ARGS(&adapter3));
	if (SUCCEEDED(hr) && adapter3 != nullptr)
	{
		DXGI_QUERY_VIDEO_MEMORY_INFO local = {}, nonlocal = {};
		if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)) &&
			SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal)))
		{
			win_.vmem_valid = true;
			win_.vmem_last_local = local.CurrentUsage;
			win_.vmem_last_local_budget = local.Budget;
			win_.vmem_peak_local = (std::max)(win_.vmem_peak_local, local.CurrentUsage);
			win_.vmem_last_shared = nonlocal.CurrentUsage;
			win_.vmem_last_shared_budget = nonlocal.Budget;
			win_.vmem_peak_shared = (std::max)(win_.vmem_peak_shared, nonlocal.CurrentUsage);
		}
	}
	if (adapter3 != nullptr)
		adapter3->Release();
	if (adapter != nullptr)
		adapter->Release();
	factory->Release();
}

void WriterImpl::write_window_lines(uint64_t begin_us, uint64_t end_us, double window_seconds)
{
	const double begin_s = (begin_us - start_us_) / 1000000.0;
	const double end_s = (end_us - start_us_) / 1000000.0;
	const std::string prefix = strf("[%.3f-%.3f s] ", begin_s, end_s);
	std::vector<uint64_t> gaps;
	gaps.reserve(win_gap_list_.size());
	for (const GapRec &gap : win_gap_list_)
		gaps.push_back(gap.gap_us);
	const double p50 = percentile_us(gaps, 0.5);
	const double p95 = percentile_us(gaps, 0.95);
	const double p99 = percentile_us(gaps, 0.99);
	const double worst = gaps.empty() ? 0 : static_cast<double>(*std::max_element(gaps.begin(), gaps.end()));
	const uint64_t screen_rows = win_.rows[src_game] + win_.rows[src_layer] + win_.rows[src_aim];
	const double rate = window_seconds > 0 ? static_cast<double>(screen_rows) / window_seconds : 0;

	const Beat beat = win_beat_;
	const char *rolling_state = "no beat";
	if (beat.known && beat.us > 0 && p50 > 0)
	{
		const double ratio = p50 / beat.us;
		rolling_state = (ratio >= 1.5 || ratio <= 1.0 / 1.5) ? "shifted" : "steady";
	}

	std::string line = prefix;
	appendf(line, "Frame Warp hand-over: %.1f pictures a second handed over (median gap %.1f ms); gaps p50 %.1f, p95 %.1f, p99 %.1f, worst %.1f ms; "
		"over 1.5x the beat: %llu gaps, %.2f s lost; over 2x: %llu gaps, %.2f s lost; over 3x: %llu gaps, %.2f s lost; ",
		rate, p50 / 1000.0, p50 / 1000.0, p95 / 1000.0, p99 / 1000.0, worst / 1000.0,
		static_cast<unsigned long long>(win_.stall_count[0]), win_.stall_lost_us[0] / 1000000.0,
		static_cast<unsigned long long>(win_.stall_count[1]), win_.stall_lost_us[1] / 1000000.0,
		static_cast<unsigned long long>(win_.stall_count[2]), win_.stall_lost_us[2] / 1000000.0);
	if (beat.known)
		appendf(line, "expected beat %.1f ms (source: %s; confidence: %s); ", beat.us / 1000.0, beat_source_text(beat.source), beat_confidence_text(beat.source));
	else
		appendf(line, "expected beat unknown (source: %s; confidence: %s); ", beat_source_text(beat.source), beat_confidence_text(beat.source));
	if (gaps.empty())
		appendf(line, "rolling observed: no gaps, %s", rolling_state);
	else
		appendf(line, "rolling observed %.1f ms, %s", p50 / 1000.0, rolling_state);
	emit_event(end_us, line, true);

	std::string outcomes = prefix;
	appendf(outcomes, "Frame Warp not handed over: same aim %llu, nothing taken %llu, not meant to be shown %llu, slot passed %llu, card busy %llu, "
		"taken replaced %llu, taken trimmed %llu, taken stale %llu; degraded (warp eval failed) %llu; failures: reset list %llu, close list %llu, present %llu, "
		"objects %llu; state changes: not eligible %llu, no recent picture %llu, objects unavailable %llu",
		static_cast<unsigned long long>(win_.outcomes[out_same_aim]), static_cast<unsigned long long>(win_.outcomes[out_no_take]),
		static_cast<unsigned long long>(win_.outcomes[out_not_shown]), static_cast<unsigned long long>(win_.outcomes[out_slot_passed]),
		static_cast<unsigned long long>(win_.outcomes[out_card_busy]), static_cast<unsigned long long>(win_.outcomes[out_taken_replaced]),
		static_cast<unsigned long long>(win_.outcomes[out_taken_trimmed]), static_cast<unsigned long long>(win_.outcomes[out_taken_stale]),
		static_cast<unsigned long long>(win_.outcomes[out_warp_eval_failed]), static_cast<unsigned long long>(win_.outcomes[out_reset_list]),
		static_cast<unsigned long long>(win_.outcomes[out_close_list]), static_cast<unsigned long long>(win_.outcomes[out_present_failed]),
		static_cast<unsigned long long>(win_.outcomes[out_objects_failed]), static_cast<unsigned long long>(win_.outcomes[out_not_eligible]),
		static_cast<unsigned long long>(win_.outcomes[out_no_recent_picture]), static_cast<unsigned long long>(win_.outcomes[out_objects_unavailable]));
	emit_event(end_us, outcomes, true);

	// Recorder cost and drop counters for this window boundary.
	WindowCost wc;
	if (cost_ != nullptr)
	{
		cost_->take_cost(wc.sum_ns, wc.count, wc.worst_ns);
		for (size_t i = 0; i < producer_count; i++)
			wc.drops[i] = cost_->drops(static_cast<Producer>(i));
	}
	uint64_t all_sum = 0, all_count = 0, all_worst = 0, all_drops = 0;
	for (size_t i = 0; i < producer_count; i++)
	{
		all_sum += wc.sum_ns[i];
		all_count += wc.count[i];
		all_worst = (std::max)(all_worst, wc.worst_ns[i]);
		all_drops += wc.drops[i];
		total_cost_.sum_ns[i] += wc.sum_ns[i];
		total_cost_.count[i] += wc.count[i];
		total_cost_.worst_ns[i] = (std::max)(total_cost_.worst_ns[i], wc.worst_ns[i]);
		total_cost_.drops[i] = wc.drops[i];
	}
	total_drops_ = all_drops;
	const double avg_cost_us = all_count > 0 ? (static_cast<double>(all_sum) / static_cast<double>(all_count)) / 1000.0 : 0;
	const double producer_avg_us[producer_count] = {
		wc.count[producer_present] ? (static_cast<double>(wc.sum_ns[producer_present]) / wc.count[producer_present]) / 1000.0 : 0,
		wc.count[producer_layer] ? (static_cast<double>(wc.sum_ns[producer_layer]) / wc.count[producer_layer]) / 1000.0 : 0,
		wc.count[producer_logging] ? (static_cast<double>(wc.sum_ns[producer_logging]) / wc.count[producer_logging]) / 1000.0 : 0,
		wc.count[producer_poller] ? (static_cast<double>(wc.sum_ns[producer_poller]) / wc.count[producer_poller]) / 1000.0 : 0,
		wc.count[producer_marker] ? (static_cast<double>(wc.sum_ns[producer_marker]) / wc.count[producer_marker]) / 1000.0 : 0};
	const double hook_avg_ms = win_.hook_count > 0 ? (win_.hook_sum_us / static_cast<double>(win_.hook_count)) / 1000.0 : 0;
	const double layer_avg_ms = win_.layer_count > 0 ? (win_.layer_work_sum_us / static_cast<double>(win_.layer_count)) / 1000.0 : 0;
	const double held_avg_ms = win_.held_count > 0 ? (win_.held_sum_us / static_cast<double>(win_.held_count)) / 1000.0 : 0;
	const uint64_t unconfirmed = win_.game_requests > win_.finish_returns ? win_.game_requests - win_.finish_returns : 0;
	std::string card = prefix;
	appendf(card, "Frame Warp card: %s; the recorder cost %.1f us a record on average (at most %.1f us; present hook %.1f, layer thread %.1f, logging %.1f, poller %.1f, marker %.1f us) "
		"and %llu records were dropped; the present hook took %.2f ms a present on average (at most %.1f, the card's work excluded); the layer's thread spent %.2f ms a picture "
		"(at most %.1f); the game was held back %.1f ms a present on average (at most %.1f, %llu of %llu presents, the 50 ms cap hit %llu times); "
		"game present requests %llu, finish_present returns %llu, unconfirmed %llu",
		vmem_text().c_str(), avg_cost_us, all_worst / 1000.0, producer_avg_us[producer_present], producer_avg_us[producer_layer], producer_avg_us[producer_logging],
		producer_avg_us[producer_poller], producer_avg_us[producer_marker], static_cast<unsigned long long>(all_drops), hook_avg_ms, win_.hook_worst_us / 1000.0,
		layer_avg_ms, win_.layer_work_worst_us / 1000.0, held_avg_ms, win_.held_worst_us / 1000.0, static_cast<unsigned long long>(win_.held_count),
		static_cast<unsigned long long>(win_.game_requests), static_cast<unsigned long long>(win_.cap_hits), static_cast<unsigned long long>(win_.game_requests),
		static_cast<unsigned long long>(win_.finish_returns), static_cast<unsigned long long>(unconfirmed));
	emit_event(end_us, card, true);

	const char *layer_stats_note = win_.layer_stats_calls == 0 || win_.layer_stats_valid == 0 ? "stats not available"
		: (win_.layer_stats_valid == win_.layer_stats_calls ? "stats valid" : "stats partly available");
	const char *game_stats_note = win_.game_stats_calls == 0 || win_.game_stats_valid == 0 ? "stats not available"
		: (win_.game_stats_valid == win_.game_stats_calls ? "stats valid" : "stats partly available");
	std::string game_note = game_stats_note;
	if (win_.game_stats_valid > 0)
		game_note += "; the chain's counters can jump in bulk while covered";
	const bool refresh_known = win_.layer_refresh_reads > 0;
	std::string checks = prefix;
	appendf(checks, "Frame Warp hand-over checks: layer presents %llu, layer present-refresh %llu, layer sync %llu (%s); game chain presents %llu, present-refresh %llu (%s); ",
		static_cast<unsigned long long>(win_.layer_presents), static_cast<unsigned long long>(win_.layer_present_refresh),
		static_cast<unsigned long long>(win_.layer_sync), layer_stats_note, static_cast<unsigned long long>(win_.game_presents),
		static_cast<unsigned long long>(win_.game_present_refresh), game_note.c_str());
	if (refresh_known)
		appendf(checks, "layer chain refreshes %llu over the window; ", static_cast<unsigned long long>(win_.layer_present_refresh));
	else
		checks += "layer chain refreshes not available over the window; ";
	appendf(checks, "layer pictures handed over after their boundary: %llu of %llu (at most %.2f ms late); ",
		static_cast<unsigned long long>(win_.late_count), static_cast<unsigned long long>(win_.layer_count), win_.late_worst_us / 1000.0);
	if (refresh_known)
		appendf(checks, "hand-overs exceeded layer chain refreshes by %lld",
			static_cast<long long>(screen_rows) - static_cast<long long>(win_.layer_present_refresh));
	else
		checks += "hand-over excess not available";
	emit_event(end_us, checks, true);
}

void WriterImpl::close_window(uint64_t end_us, bool final_short)
{
	(void)final_short;
	const uint64_t begin_us = window_start_us_;
	if (end_us <= begin_us)
		return;
	const double seconds = (end_us - begin_us) / 1000000.0;

	std::vector<uint64_t> gaps;
	gaps.reserve(win_gap_list_.size());
	for (const GapRec &gap : win_gap_list_)
		gaps.push_back(gap.gap_us);
	const double p50 = percentile_us(gaps, 0.5);
	const double p95 = percentile_us(gaps, 0.95);
	const double worst = gaps.empty() ? 0 : static_cast<double>(*std::max_element(gaps.begin(), gaps.end()));
	const uint64_t screen_rows = win_.rows[src_game] + win_.rows[src_layer] + win_.rows[src_aim];

	// Keep a row for the report's table before the window is reset.
	WindowRow row;
	row.index = window_index_;
	row.begin_us = begin_us;
	row.end_us = end_us;
	row.rate = seconds > 0 ? static_cast<double>(screen_rows) / seconds : 0;
	row.p50_ms = p50 / 1000.0;
	row.p95_ms = p95 / 1000.0;
	row.worst_ms = worst / 1000.0;
	row.observed_ms = row.p50_ms;
	row.beat_known = win_beat_.known;
	row.expected_ms = win_beat_.known ? win_beat_.us / 1000.0 : 0;
	row.beat_source = win_beat_.source;
	row.stall2 = win_.stall_count[1];
	row.stall3 = win_.stall_count[2];
	row.held_count = win_.held_count;
	row.held_avg_ms = win_.held_count > 0 ? (win_.held_sum_us / static_cast<double>(win_.held_count)) / 1000.0 : 0;
	row.hand_fence_avg = win_.hand_fence_count > 0 ? (win_.hand_fence_sum_us / static_cast<double>(win_.hand_fence_count)) / 1000.0 : 0;
	row.hand_fence_worst = win_.hand_fence_worst_us / 1000.0;
	row.sub_fence_avg = win_.sub_fence_count > 0 ? (win_.sub_fence_sum_us / static_cast<double>(win_.sub_fence_count)) / 1000.0 : 0;
	row.sub_fence_worst = win_.sub_fence_worst_us / 1000.0;
	row.fence_done = win_.fence_states[fence_done];
	row.fence_timeout = win_.fence_states[fence_timeout];
	row.fence_setup = win_.fence_states[fence_setup];
	row.vmem_valid = win_.vmem_valid;
	row.vmem_local_gb = win_.vmem_last_local / 1073741824.0;
	window_rows_.push_back(row);

	// The anchor's 10 s block boundary may have passed without a game gap: check it before resetting the window.
	if (!anchor_pinned_)
	{
		const int block = end_us >= start_us_ ? static_cast<int>((end_us - start_us_) / 10000000ull) : 0;
		anchor_check_block(block, end_us);
	}

	write_window_lines(begin_us, end_us, seconds);
	check_cadence_shift(begin_us, end_us, p50, win_beat_);

	// A window with degraded pictures after a window with none writes one event line.
	const uint64_t degraded = win_.outcomes[out_warp_eval_failed];
	if (degraded > 0 && !degraded_prev_window_)
	{
		std::string line = strf("[%.3f-%.3f s] Frame Warp degraded hand-overs: %llu pictures were handed over as the game made them (warp evaluation failed)",
			(begin_us - start_us_) / 1000000.0, (end_us - start_us_) / 1000000.0, static_cast<unsigned long long>(degraded));
		emit_event(end_us, line, true);
	}
	degraded_prev_window_ = degraded > 0;

	// The hand-over check compares screen rows with refreshes only where the layer chain gave a refresh delta.
	if (win_.layer_refresh_reads > 0)
	{
		win_.refresh_windows = 1;
		win_.handover_checked_rows = screen_rows;
	}
	add_acc(total_, win_);
	win_ = Acc{};
	win_gap_list_.clear();
	win_beat_ = Beat{};
	window_start_us_ = end_us;
	window_index_++;
	write_report();
	// Bound what a hard exit can lose to the current window.
	if (frames_ != nullptr)
		fflush(frames_);
	if (events_ != nullptr)
		fflush(events_);
}

bool WriterImpl::replace_report_file(const std::string &body)
{
	if (report_tmp_.empty())
		return false;
	FILE *file = _wfsopen(report_tmp_.c_str(), L"wb", _SH_DENYNO);
	if (file == nullptr)
		return false;
	const size_t written = body.empty() ? 0 : fwrite(body.data(), 1, body.size(), file);
	const bool wrote_ok = written == body.size();
	fflush(file);
	fclose(file);
	if (!wrote_ok)
		return false;
	return MoveFileExW(report_tmp_.c_str(), report_path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

void WriterImpl::write_report()
{
	if (report_path_.empty())
		return;
	std::string r;
	r += "Frame Warp session report\n";
	appendf(r, "Run: %s\n", narrow(run_id_.c_str()).c_str());
	appendf(r, "Started: %s (local time)\n", start_local_.c_str());
	appendf(r, "Build: %s\n", cfg_.build);
	appendf(r, "Resolution: %ux%u\n", cfg_.width, cfg_.height);
	if (last_refresh_us_ > 0)
		appendf(r, "Refresh period: %.3f ms\n", last_refresh_us_ / 1000.0);
	else
		r += "Refresh period: unknown\n";
	appendf(r, "ExtraFps: %d\n", cfg_.extra_fps);
	appendf(r, "BaseFpsLimit: %.2f fps\n", cfg_.base_fps_limit_x100 / 100.0);
	appendf(r, "BaseFpsCap: %s\n", cfg_.base_fps_cap ? "on" : "off");
	appendf(r, "InputDelay: %d ms\n", cfg_.input_delay_ms);
	appendf(r, "Layer mode: %s\n", cfg_.waitable_layer ? "waitable" : "test");
	const uint64_t now_us = last_advance_us_ >= start_us_ ? last_advance_us_ : start_us_;
	const double duration_s = (now_us - start_us_) / 1000000.0;
	uint64_t total_drops = total_drops_;
	if (cost_ != nullptr)
	{
		total_drops = cost_->total_drops();
	}
	appendf(r, "Session duration: %.3f s; records consumed %llu; records dropped %llu; logged lines truncated %llu\n",
		duration_s, static_cast<unsigned long long>(total_records_), static_cast<unsigned long long>(total_drops),
		static_cast<unsigned long long>(total_.text_truncated));
	const Beat beat = last_beat_;
	if (beat.known)
		appendf(r, "Expected beat (last known): %.1f ms (source: %s; confidence: %s)\n", beat.us / 1000.0, beat_source_text(beat.source), beat_confidence_text(beat.source));
	else
		r += "Expected beat: unknown (source: none; confidence: unknown)\n";
	const uint64_t screen_total = total_.rows[src_game] + total_.rows[src_layer] + total_.rows[src_aim];
	appendf(r, "Hand-overs: G %llu, L %llu, A %llu (screen hand-overs %llu); game presents beneath the layer (g) %llu; average rate %.1f pictures a second\n",
		static_cast<unsigned long long>(total_.rows[src_game]), static_cast<unsigned long long>(total_.rows[src_layer]),
		static_cast<unsigned long long>(total_.rows[src_aim]), static_cast<unsigned long long>(screen_total),
		static_cast<unsigned long long>(total_.rows[src_beneath]), duration_s > 0 ? screen_total / duration_s : 0);

	std::vector<uint64_t> all = all_gaps_us_;
	const double p50 = percentile_us(all, 0.5), p95 = percentile_us(all, 0.95), p99 = percentile_us(all, 0.99);
	const double worst = all.empty() ? 0 : static_cast<double>(*std::max_element(all.begin(), all.end()));
	appendf(r, "Gaps whole session: p50 %.1f ms, p95 %.1f ms, p99 %.1f ms, worst %.1f ms; unclassified gaps (no beat) %llu\n",
		p50 / 1000.0, p95 / 1000.0, p99 / 1000.0, worst / 1000.0, static_cast<unsigned long long>(total_.unclassified_gaps));
	appendf(r, "Stalls whole session: over 1.5x: %llu gaps, %.2f s lost; over 2x: %llu gaps, %.2f s lost; over 3x: %llu gaps, %.2f s lost\n",
		static_cast<unsigned long long>(total_.stall_count[0]), total_.stall_lost_us[0] / 1000000.0,
		static_cast<unsigned long long>(total_.stall_count[1]), total_.stall_lost_us[1] / 1000000.0,
		static_cast<unsigned long long>(total_.stall_count[2]), total_.stall_lost_us[2] / 1000000.0);

	appendf(r, "Cadence-shift events: %llu\n", static_cast<unsigned long long>(shift_events_.size()));
	for (const std::string &event : shift_events_)
		appendf(r, "  %s\n", event.c_str());

	const uint64_t routine = total_.outcomes[out_same_aim] + total_.outcomes[out_no_take] + total_.outcomes[out_not_shown] + total_.outcomes[out_slot_passed] +
		total_.outcomes[out_card_busy] + total_.outcomes[out_taken_replaced] + total_.outcomes[out_taken_trimmed] + total_.outcomes[out_taken_stale];
	const uint64_t failed = total_.outcomes[out_reset_list] + total_.outcomes[out_close_list] + total_.outcomes[out_present_failed] + total_.outcomes[out_objects_failed];
	appendf(r, "Outcomes: handed over warped %llu; handed over degraded %llu; not handed over by design %llu; failed %llu; lifecycle %llu\n",
		static_cast<unsigned long long>(total_.rows[src_layer] + total_.rows[src_aim]), static_cast<unsigned long long>(total_.outcomes[out_warp_eval_failed]),
		static_cast<unsigned long long>(routine), static_cast<unsigned long long>(failed), static_cast<unsigned long long>(total_.lifecycle));
	for (uint16_t code = 0; code < out_count; code++)
		appendf(r, "  %-22s %llu\n", outcome_text(code), static_cast<unsigned long long>(total_.outcomes[code]));

	const double held_avg = total_.held_count > 0 ? (total_.held_sum_us / static_cast<double>(total_.held_count)) / 1000.0 : 0;
	appendf(r, "Hold-back: %llu presents held, average %.2f ms each, worst %.2f ms; 50 ms cap hits %llu\n",
		static_cast<unsigned long long>(total_.held_count), held_avg, total_.held_worst_us / 1000.0, static_cast<unsigned long long>(total_.cap_hits));
	const uint64_t unconfirmed = total_.game_requests > total_.finish_returns ? total_.game_requests - total_.finish_returns : 0;
	appendf(r, "Present requests: %llu; finish_present returns %llu; unconfirmed at window ends %llu\n",
		static_cast<unsigned long long>(total_.game_requests), static_cast<unsigned long long>(total_.finish_returns), static_cast<unsigned long long>(unconfirmed));
	appendf(r, "Layer thread: average %.2f ms a picture (worst %.2f); waited for the prior card work %.2f ms on average (worst %.2f)\n",
		total_.layer_count > 0 ? (total_.layer_work_sum_us / static_cast<double>(total_.layer_count)) / 1000.0 : 0, total_.layer_work_worst_us / 1000.0,
		total_.layer_count > 0 ? (total_.layer_wait_sum_us / static_cast<double>(total_.layer_count)) / 1000.0 : 0, total_.layer_wait_worst_us / 1000.0);
	appendf(r, "Present hook: average %.2f ms a present (worst %.2f, hold-back and the card's work excluded)\n",
		total_.hook_count > 0 ? (total_.hook_sum_us / static_cast<double>(total_.hook_count)) / 1000.0 : 0, total_.hook_worst_us / 1000.0);
	appendf(r, "Layer fence: hand-over-to-fence average %.2f ms (worst %.2f); submission-to-fence average %.2f ms (worst %.2f); states done %llu, timeout %llu, setup %llu\n",
		total_.hand_fence_count > 0 ? (total_.hand_fence_sum_us / static_cast<double>(total_.hand_fence_count)) / 1000.0 : 0, total_.hand_fence_worst_us / 1000.0,
		total_.sub_fence_count > 0 ? (total_.sub_fence_sum_us / static_cast<double>(total_.sub_fence_count)) / 1000.0 : 0, total_.sub_fence_worst_us / 1000.0,
		static_cast<unsigned long long>(total_.fence_states[fence_done]), static_cast<unsigned long long>(total_.fence_states[fence_timeout]),
		static_cast<unsigned long long>(total_.fence_states[fence_setup]));
	appendf(r, "Display statistics: layer reads %llu (valid %llu, unavailable %llu); layer presents %llu, present-refresh %llu, sync %llu; game reads %llu (valid %llu, unavailable %llu); "
		"game presents %llu, present-refresh %llu\n",
		static_cast<unsigned long long>(total_.layer_stats_calls), static_cast<unsigned long long>(total_.layer_stats_valid),
		static_cast<unsigned long long>(total_.layer_stats_calls - total_.layer_stats_valid), static_cast<unsigned long long>(total_.layer_presents),
		static_cast<unsigned long long>(total_.layer_present_refresh), static_cast<unsigned long long>(total_.layer_sync),
		static_cast<unsigned long long>(total_.game_stats_calls), static_cast<unsigned long long>(total_.game_stats_valid),
		static_cast<unsigned long long>(total_.game_stats_calls - total_.game_stats_valid), static_cast<unsigned long long>(total_.game_presents),
		static_cast<unsigned long long>(total_.game_present_refresh));
	r += "  (Per-window statistics are changes since the previous valid read. The game chain's counters can freeze and jump in bulk while the layer covers its window, so per-window game figures are not per-window truths, though its totals converge; the g rows count game presents beneath the layer directly.)\n";
	if (total_.refresh_windows > 0)
		appendf(r, "Hand-over check: %llu screen hand-overs against %llu layer chain refreshes over %llu windows with refresh data; hand-overs exceeded refreshes by %lld; game chain presents %llu against %llu counted game presents (G + g rows)\n",
			static_cast<unsigned long long>(total_.handover_checked_rows), static_cast<unsigned long long>(total_.layer_present_refresh),
			static_cast<unsigned long long>(total_.refresh_windows),
			static_cast<long long>(total_.handover_checked_rows) - static_cast<long long>(total_.layer_present_refresh),
			static_cast<unsigned long long>(total_.game_presents),
			static_cast<unsigned long long>(total_.rows[src_game] + total_.rows[src_beneath]));
	else
		r += "Hand-over check: no layer chain refresh data\n";

	if (total_.vmem_valid)
		appendf(r, "Video memory: last %.2f of %.2f GB in use (budget %.2f; peak sample %.2f), shared %.2f of %.2f GB (peak sample %.2f)\n",
			total_.vmem_last_local / 1073741824.0, total_.vmem_last_local_budget / 1073741824.0, total_.vmem_last_local_budget / 1073741824.0,
			total_.vmem_peak_local / 1073741824.0, total_.vmem_last_shared / 1073741824.0, total_.vmem_last_shared_budget / 1073741824.0, total_.vmem_peak_shared / 1073741824.0);
	else
		r += "Video memory: not sampled\n";
	uint64_t cost_sum = 0, cost_count = 0, cost_worst = 0;
	if (cost_ != nullptr)
	{
		uint64_t s[producer_count] = {}, c[producer_count] = {}, w[producer_count] = {};
		cost_->take_cost(s, c, w);
		for (size_t i = 0; i < producer_count; i++)
		{
			total_cost_.sum_ns[i] += s[i];
			total_cost_.count[i] += c[i];
			total_cost_.worst_ns[i] = (std::max)(total_cost_.worst_ns[i], w[i]);
		}
	}
	for (size_t i = 0; i < producer_count; i++)
	{
		cost_sum += total_cost_.sum_ns[i];
		cost_count += total_cost_.count[i];
		cost_worst = (std::max)(cost_worst, total_cost_.worst_ns[i]);
	}
	const double cost_avg = cost_count > 0 ? (static_cast<double>(cost_sum) / static_cast<double>(cost_count)) / 1000.0 : 0;
	r += "Recorder cost and drops:\n";
	appendf(r, "  All producers: %.2f us a record on average, worst %.2f us; %llu drops\n", cost_avg, cost_worst / 1000.0, static_cast<unsigned long long>(total_drops_));
	static const char *const producer_names[producer_count] = {"present hook", "layer thread", "logging", "poller", "marker"};
	for (size_t i = 0; i < producer_count; i++)
	{
		appendf(r, "  %-13s %llu records, average %.2f us, worst %.2f us, %llu dropped\n", producer_names[i],
			static_cast<unsigned long long>(total_cost_.count[i]),
			total_cost_.count[i] > 0 ? (static_cast<double>(total_cost_.sum_ns[i]) / static_cast<double>(total_cost_.count[i])) / 1000.0 : 0,
			total_cost_.worst_ns[i] / 1000.0, static_cast<unsigned long long>(total_cost_.drops[i]));
	}

	r += "Windows:\n";
	r += "  index  begin_s  end_s  pictures_s  p50_ms  p95_ms  worst_ms  observed_ms  expected_ms  source  stall2x  stall3x  held  held_avg_ms  hand_fence_avg  hand_fence_worst  sub_fence_avg  sub_fence_worst  fence_done  fence_timeout  fence_setup  vmem_GB\n";
	for (const WindowRow &w : window_rows_)
	{
		if (w.beat_known)
			appendf(r, "  %5u  %7.3f  %6.3f  %10.1f  %6.1f  %6.1f  %8.1f  %11.1f  %11.1f  %s  %7llu  %7llu  %4llu  %11.2f  %14.2f  %16.2f  %13.2f  %15.2f  %10llu  %13llu  %11llu  %s\n",
				w.index, (w.begin_us - start_us_) / 1000000.0, (w.end_us - start_us_) / 1000000.0, w.rate, w.p50_ms, w.p95_ms, w.worst_ms, w.observed_ms, w.expected_ms,
				beat_source_text(w.beat_source), static_cast<unsigned long long>(w.stall2), static_cast<unsigned long long>(w.stall3),
				static_cast<unsigned long long>(w.held_count), w.held_avg_ms, w.hand_fence_avg, w.hand_fence_worst, w.sub_fence_avg, w.sub_fence_worst,
				static_cast<unsigned long long>(w.fence_done), static_cast<unsigned long long>(w.fence_timeout), static_cast<unsigned long long>(w.fence_setup),
				w.vmem_valid ? strf("%.2f", w.vmem_local_gb).c_str() : "not sampled");
		else
			appendf(r, "  %5u  %7.3f  %6.3f  %10.1f  %6.1f  %6.1f  %8.1f  %11.1f  %11s  %s  %7llu  %7llu  %4llu  %11.2f  %14.2f  %16.2f  %13.2f  %15.2f  %10llu  %13llu  %11llu  %s\n",
				w.index, (w.begin_us - start_us_) / 1000000.0, (w.end_us - start_us_) / 1000000.0, w.rate, w.p50_ms, w.p95_ms, w.worst_ms, w.observed_ms, "unknown",
				beat_source_text(w.beat_source), static_cast<unsigned long long>(w.stall2), static_cast<unsigned long long>(w.stall3),
				static_cast<unsigned long long>(w.held_count), w.held_avg_ms, w.hand_fence_avg, w.hand_fence_worst, w.sub_fence_avg, w.sub_fence_worst,
				static_cast<unsigned long long>(w.fence_done), static_cast<unsigned long long>(w.fence_timeout), static_cast<unsigned long long>(w.fence_setup),
				w.vmem_valid ? strf("%.2f", w.vmem_local_gb).c_str() : "not sampled");
	}

	r += "Ten worst single gaps:\n";
	if (worst_gaps_.empty())
		r += "  none\n";
	for (size_t i = 0; i < worst_gaps_.size(); i++)
	{
		const WorstGap &w = worst_gaps_[i];
		appendf(r, "  %2u. %.1f ms at %.3f s (%s); %s\n", static_cast<unsigned>(i + 1), w.gap_us / 1000.0,
			w.at_us >= start_us_ ? (w.at_us - start_us_) / 1000000.0 : 0, w.row.c_str(), w.state.c_str());
	}

	appendf(r, "Markers: %llu\n", static_cast<unsigned long long>(markers_.size()));
	for (const MarkerInfo &m : markers_)
		appendf(r, "  mark %u at %s; gaps over 1.5x the beat in the 3 s before: %llu; %s\n", m.number, m.clock.c_str(),
			static_cast<unsigned long long>(m.gaps_over_15), m.figures.c_str());
	appendf(r, "Incidents: %u opened; triggers beyond the cap: %u\n", incidents_opened_, triggers_over_cap_);
	replace_report_file(r);
}

} // namespace session_record

// Session diagnostics recorder: incidents, the writer's consume/advance/finish, the module hooks, the writer
// and marker threads, the singleton and session start/stop.
namespace session_record
{
namespace
{

std::mutex g_run_mutex;
std::unique_ptr<Writer> g_writer;
std::unique_ptr<Recorder> g_recorder;
Config g_config;
std::atomic<bool> g_active_flag{false};
std::atomic<bool> g_threads_stop{false};
std::atomic<uint32_t> g_mark_value{0};
std::atomic<uint32_t> g_gen_value{0};
std::atomic<uint32_t> g_pic_value{0};
thread_local uint32_t t_pic = 0;
std::thread g_writer_thread;
std::thread g_poller_thread;
std::mutex g_wake_mutex;
std::condition_variable g_wake_cv;
uint64_t g_wake_serial = 0;

void wake_writer()
{
	std::lock_guard<std::mutex> lock(g_wake_mutex);
	g_wake_serial++;
	g_wake_cv.notify_one();
}

bool enqueue_record(Producer producer, Record &record)
{
	if (!g_active_flag.load(std::memory_order_relaxed) || !g_recorder)
		return false;
	return g_recorder->enqueue(producer, record);
}

void fill_common(Record &record)
{
	record.gen = g_gen_value.load(std::memory_order_relaxed);
	record.mark = g_mark_value.load(std::memory_order_relaxed);
}

void fill_common_stamped(Record &record)
{
	record.stamp_us = g_config.clock ? g_config.clock() : 0;
	fill_common(record);
}

} // namespace

// --- Events, history ring and incidents -------------------------------------------------------------------

void WriterImpl::hist_add(uint64_t stamp_us, uint64_t seq, const std::string &text)
{
	hist_.push_back(HistEntry{stamp_us, seq, text});
	hist_trim(stamp_us);
	if (incident_.open && incident_.file != nullptr && stamp_us >= incident_.opened_us && stamp_us <= incident_.close_us + 250000ull)
	{
		// Lines emitted at or after the trigger are appended live until the 5 s tail closes.
		if (stamp_us > incident_.opened_us || text.find("*** trigger while open") != std::string::npos)
		{
			const double t = stamp_us >= start_us_ ? (stamp_us - start_us_) / 1000000.0 : 0;
			fprintf(incident_.file, "[%9.3f] %s\n", t, text.c_str());
			fflush(incident_.file);
		}
	}
}

void WriterImpl::hist_trim(uint64_t now_us)
{
	while (!hist_.empty() && hist_.front().stamp_us + 10000000ull < now_us)
		hist_.pop_front();
	const size_t limit = 30000;
	while (hist_.size() > limit)
		hist_.pop_front();
}

void WriterImpl::emit_event(uint64_t stamp_us, const std::string &line, bool also_log)
{
	const double t = stamp_us >= start_us_ ? (stamp_us - start_us_) / 1000000.0 : 0;
	if (events_ != nullptr)
	{
		fprintf(events_, "[%9.3f] %s\n", t, line.c_str());
		fflush(events_);
	}
	hist_add(stamp_us, ~0ull, line);
	if (also_log && cfg_.log != nullptr)
		cfg_.log(line.c_str());
}

void WriterImpl::incident_note(uint64_t at_us, const std::string &line)
{
	if (!incident_.open || incident_.file == nullptr)
		return;
	if (at_us > incident_.close_us + 250000ull)
		return;
	const double t = at_us >= start_us_ ? (at_us - start_us_) / 1000000.0 : 0;
	fprintf(incident_.file, "[%9.3f] %s\n", t, line.c_str());
	fflush(incident_.file);
}

void WriterImpl::incident_trigger(uint64_t at_us, uint64_t seq, const std::string &trigger_line, const Record *trigger)
{
	(void)trigger;
	if (incident_.open)
	{
		const std::string note = "*** trigger while open: " + trigger_line;
		hist_add(at_us, seq, note);
		return;
	}
	if (incidents_opened_ >= cfg_.max_incidents)
	{
		triggers_over_cap_++;
		return;
	}
	const uint32_t number = incidents_opened_ + 1;
	const std::wstring path = path_join(folder_, run_id_ + L"-incident-" + std::to_wstring(number) + L".txt");
	FILE *file = _wfsopen(path.c_str(), L"wb", _SH_DENYNO);
	if (file == nullptr)
	{
		triggers_over_cap_++;
		return;
	}
	incidents_opened_ = number;
	incident_.file = file;
	incident_.path = path;
	incident_.opened_us = at_us;
	incident_.close_us = at_us + 5000000ull;
	incident_.number = number;
	incident_.open = true;

	fprintf(file, "Frame Warp session incident %u\n", number);
	fprintf(file, "Run: %s\n", narrow(run_id_.c_str()).c_str());
	fprintf(file, "Trigger: %s\n", trigger_line.c_str());
	fprintf(file, "Opened at: %s (%.3f s since session start); clock %s\n", clock_text(at_us >= start_us_ ? at_us - start_us_ : 0).c_str(),
		at_us >= start_us_ ? (at_us - start_us_) / 1000000.0 : 0, start_local_.c_str());
	fprintf(file, "--- records and event lines of the 10 s before the trigger ---\n");
	std::deque<HistEntry> snapshot;
	for (const HistEntry &entry : hist_)
	{
		if (entry.stamp_us + 10000000ull >= at_us && entry.stamp_us <= at_us)
			snapshot.push_back(entry);
	}
	std::stable_sort(snapshot.begin(), snapshot.end(), [](const HistEntry &a, const HistEntry &b) {
		if (a.stamp_us != b.stamp_us)
			return a.stamp_us < b.stamp_us;
		if (a.seq != b.seq)
			return a.seq < b.seq;
		return false;
	});
	for (const HistEntry &entry : snapshot)
		fprintf(file, "[%9.3f] %s\n", entry.stamp_us >= start_us_ ? (entry.stamp_us - start_us_) / 1000000.0 : 0, entry.text.c_str());
	fprintf(file, "--- live records and event lines of the 5 s after the trigger ---\n");
	fflush(file);
}

void WriterImpl::close_incident(uint64_t now_us)
{
	if (!incident_.open)
		return;
	if (now_us < incident_.close_us)
		return;
	if (incident_.file != nullptr)
	{
		fprintf(incident_.file, "--- incident %u closed at %.3f s ---\n", incident_.number,
			now_us >= start_us_ ? (now_us - start_us_) / 1000000.0 : 0);
		fflush(incident_.file);
		fclose(incident_.file);
	}
	incident_.file = nullptr;
	incident_.open = false;
}

std::string WriterImpl::describe_record(const Record &r) const
{
	std::string text;
	const uint64_t t_us = r.stamp_us >= start_us_ ? r.stamp_us - start_us_ : 0;
	switch (r.kind)
	{
	case kind_present_enter:
		appendf(text, "record seq %llu present request frame %u over %d epoch %u gen %u mark %u", static_cast<unsigned long long>(r.seq), r.frame,
			(r.flags & flag_over) != 0 ? 1 : 0, r.epoch, r.gen, r.mark);
		break;
	case kind_hand_over:
		appendf(text, "record seq %llu hand-over %s frame %u take %u pic %u epoch %u gen %u mark %u late_us %s%llu wait_us %llu age_us %llu",
			static_cast<unsigned long long>(r.seq), source_text(r.code), r.frame, r.take, r.pic, r.epoch, r.gen, r.mark,
			(r.flags & flag_late_known) != 0 ? "" : "(unknown) ", static_cast<unsigned long long>(r.value),
			static_cast<unsigned long long>(r.code == src_layer || r.code == src_aim ? r.value3 : r.value2),
			static_cast<unsigned long long>(r.code == src_layer || r.code == src_aim ? r.c : r.value3));
		if ((r.flags & flag_held) != 0)
			text += " held";
		if ((r.flags & flag_cap_hit) != 0)
			text += " cap_hit";
		if ((r.flags & flag_degraded) != 0)
			text += " degraded";
		break;
	case kind_fence:
		appendf(text, "record seq %llu layer fence pic %u fence %llu state %s submission-to-fence %.1f ms hand-over-to-fence %.1f ms shown %d",
			static_cast<unsigned long long>(r.seq), r.pic, static_cast<unsigned long long>(r.fence), fence_state_text(r.code), r.value / 1000.0, r.value2 / 1000.0,
			(r.flags & flag_over) != 0 ? 1 : 0);
		break;
	case kind_outcome:
		appendf(text, "record seq %llu outcome %s frame %u take %u pic %u epoch %u gen %u detail %u value %llu (%s)", static_cast<unsigned long long>(r.seq),
			outcome_text(r.code), r.frame, r.take, r.pic, r.epoch, r.gen, r.a, static_cast<unsigned long long>(r.value), hresult_text(r.value).c_str());
		break;
	case kind_lifecycle:
		appendf(text, "record seq %llu lifecycle cause %u new value %llu epoch %u gen %u detail %llu", static_cast<unsigned long long>(r.seq), r.code,
			static_cast<unsigned long long>(r.value), r.epoch, r.gen, static_cast<unsigned long long>(r.value));
		break;
	case kind_finish_present:
		appendf(text, "record seq %llu finish_present returned", static_cast<unsigned long long>(r.seq));
		break;
	case kind_layer_stats:
		appendf(text, "record seq %llu layer stats %s presents %llu present-refresh %llu sync %llu", static_cast<unsigned long long>(r.seq),
			(r.flags & flag_stats_valid) != 0 ? "valid" : "not available", static_cast<unsigned long long>(r.value),
			static_cast<unsigned long long>(r.value2), static_cast<unsigned long long>(r.value3));
		break;
	case kind_game_stats:
		appendf(text, "record seq %llu game stats %s presents %llu present-refresh %llu sync %llu", static_cast<unsigned long long>(r.seq),
			(r.flags & flag_stats_valid) != 0 ? "valid" : "not available", static_cast<unsigned long long>(r.value),
			static_cast<unsigned long long>(r.value2), static_cast<unsigned long long>(r.value3));
		break;
	case kind_marker:
		appendf(text, "record seq %llu marker %u (poll interval before stamp %llu us)", static_cast<unsigned long long>(r.seq), r.mark,
			static_cast<unsigned long long>(r.value));
		break;
	case kind_text:
		text = r.text;
		break;
	default:
		appendf(text, "record seq %llu kind %u at %.3f s", static_cast<unsigned long long>(r.seq), r.kind, t_us / 1000000.0);
		break;
	}
	return text;
}

std::string WriterImpl::latest_state_brief(uint64_t now_us) const
{
	return state_summary(now_us);
}

// --- Writer overrides -------------------------------------------------------------------------------------

void WriterImpl::consume(const Record &record)
{
	if (finished_)
		return;
	total_records_++;
	if (record.stamp_us > last_advance_us_)
		advance(record.stamp_us);

	switch (record.kind)
	{
	case kind_text:
		handle_text(record);
		break;
	default:
	{
		const std::string desc = describe_record(record);
		hist_add(record.stamp_us, record.seq, desc);
		break;
	}
	}

	switch (record.kind)
	{
	case kind_present_enter:
		win_.game_requests++;
		have_enter_ = true;
		last_enter_us_ = record.stamp_us;
		break;
	case kind_hand_over:
	{
		const uint16_t src = record.code;
		if (src == src_layer || src == src_aim)
		{
			if (pending_)
				flush_pending(record.stamp_us, nullptr);
			pending_hand_ = record;
			pending_ = true;
		}
		else
		{
			// Hook time: from present_enter to present_return, minus the hold-back wait (the card's work is excluded).
			if (have_enter_)
			{
				const uint64_t total = record.stamp_us >= last_enter_us_ ? record.stamp_us - last_enter_us_ : 0;
				const uint64_t wait = record.value2;
				const uint64_t hook = total > wait ? total - wait : 0;
				win_.hook_sum_us += hook;
				win_.hook_worst_us = (std::max)(win_.hook_worst_us, hook);
				win_.hook_count++;
				have_enter_ = false;
			}
			if (pending_)
				held_rows_.push_back(record);
			else
				emit_row(record, nullptr);
		}
		break;
	}
	case kind_fence:
	{
		last_fence_valid_ = true;
		last_fence_value_ = record.fence;
		if (record.pic != 0)
			last_pic_ = record.pic;
		last_fence_state_ = record.code;
		last_submit_fence_us_ = record.value;
		last_hand_fence_us_ = record.value2;
		if (record.code < 3)
		{
			win_.fence_states[record.code]++;
			if (record.code == fence_done)
			{
				win_.sub_fence_sum_us += record.value;
				win_.sub_fence_worst_us = (std::max)(win_.sub_fence_worst_us, record.value);
				win_.sub_fence_count++;
				win_.hand_fence_sum_us += record.value2;
				win_.hand_fence_worst_us = (std::max)(win_.hand_fence_worst_us, record.value2);
				win_.hand_fence_count++;
			}
		}
		if (pending_)
		{
			if (pending_hand_.pic == record.pic)
				flush_pending(record.stamp_us, &record);
			else
				flush_pending(record.stamp_us, nullptr);
		}
		break;
	}
	case kind_finish_present:
		win_.finish_returns++;
		break;
	case kind_layer_stats:
		handle_stats(record, true);
		break;
	case kind_game_stats:
		handle_stats(record, false);
		break;
	case kind_marker:
		handle_marker(record);
		break;
	case kind_lifecycle:
		handle_lifecycle(record);
		break;
	case kind_outcome:
		handle_outcome(record);
		break;
	case kind_text:
		break;
	default:
		break;
	}
}

void WriterImpl::advance(uint64_t now)
{
	if (finished_)
		return;
	if (now < start_us_)
		now = start_us_;
	// A layer row still waiting for its fence (or 500 ms) is written without fence data when the wait is up.
	if (pending_ && now >= pending_hand_.stamp_us + 500000ull)
		flush_pending(now, nullptr);
	// Sample video memory before closing a window so a boundary sample lands in the ending window.
	sample_system_data(now, false);
	for (;;)
	{
		const uint64_t end = window_start_us_ + 5000000ull;
		if (end <= window_start_us_ || now < end)
			break;
		// Keep a pending row with the window it belongs to until its fence arrives (fence records follow at once)
		// or its 500 ms wait is up.
		if (pending_ && pending_hand_.stamp_us < end)
			break;
		close_window(end, false);
	}
	if (now > last_advance_us_)
		last_advance_us_ = now;
	close_incident(now);
}

void WriterImpl::finish(uint64_t now)
{
	if (finished_)
		return;
	if (now < last_advance_us_)
		now = last_advance_us_;
	if (pending_)
		flush_pending(now, nullptr);
	sample_system_data(now, false);
	// Close every full window, then the partial last one.
	for (;;)
	{
		const uint64_t end = window_start_us_ + 5000000ull;
		if (end > window_start_us_ && now >= end)
			close_window(end, false);
		else
			break;
	}
	if (now > window_start_us_)
		close_window(now, true);
	last_advance_us_ = now;
	close_incident(now + 5000000ull);
	write_report();
	finished_ = true;
	finish_us_ = now;
	close_files();
}

std::unique_ptr<Writer> writer_open(const Config &config, uint64_t now, std::string *error, Recorder *cost)
{
	std::unique_ptr<WriterImpl> writer = std::make_unique<WriterImpl>();
	if (!writer->open(config, now, error, cost))
		return nullptr;
	return writer;
}

// --- The module hooks ------------------------------------------------------------------------------------

bool active()
{
	return g_active_flag.load(std::memory_order_relaxed);
}

uint32_t mark()
{
	return g_mark_value.load(std::memory_order_relaxed);
}

uint32_t generation()
{
	return g_gen_value.load(std::memory_order_relaxed);
}

uint32_t next_pic()
{
	const uint32_t pic = g_pic_value.fetch_add(1, std::memory_order_relaxed) + 1;
	t_pic = pic;
	return pic;
}

uint32_t pic_now()
{
	return t_pic;
}

void log_line(const char *text)
{
	if (!g_active_flag.load(std::memory_order_relaxed) || text == nullptr)
		return;
	Record record;
	record.kind = kind_text;
	fill_common_stamped(record);
	const size_t length = strlen(text);
	const size_t copied = (std::min)(length, kTextMax - 1);
	memcpy(record.text, text, copied);
	record.text[copied] = '\0';
	if (length > kTextMax - 1)
		record.flags |= flag_text_truncated;
	enqueue_record(producer_logging, record);
}

void present_enter(uint64_t at, uint32_t frame, bool over, uint32_t epoch)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.stamp_us = at;
	record.kind = kind_present_enter;
	record.frame = frame;
	record.epoch = epoch;
	record.flags = over ? flag_over : 0;
	fill_common(record);
	enqueue_record(producer_present, record);
}

void present_return(uint64_t at, uint32_t frame, bool over, uint32_t epoch, uint64_t wait_us, bool held, bool cap_hit, uint64_t age_us, uint64_t late_us,
	bool late_known)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.stamp_us = at;
	record.kind = kind_hand_over;
	record.code = over ? src_beneath : src_game;
	record.frame = frame;
	record.epoch = epoch;
	record.flags = (over ? flag_over : 0) | (held ? flag_held : 0) | (cap_hit ? flag_cap_hit : 0) | (late_known ? flag_late_known : 0);
	record.value = late_us;
	record.value2 = wait_us;
	record.value3 = age_us;
	fill_common(record);
	enqueue_record(producer_present, record);
}

void finish_present(uint64_t at)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.stamp_us = at;
	record.kind = kind_finish_present;
	fill_common(record);
	enqueue_record(producer_present, record);
}

void hand_over_layer(const LayerHandOver &hand_over)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.stamp_us = hand_over.at;
	record.kind = kind_hand_over;
	record.code = hand_over.src;
	record.frame = hand_over.frame;
	record.take = hand_over.take;
	record.pic = hand_over.pic;
	record.epoch = hand_over.epoch;
	record.flags = flag_over | (hand_over.degraded ? flag_degraded : 0) | (hand_over.late_known ? flag_late_known : 0);
	record.value = hand_over.late_us;
	record.value2 = hand_over.refresh_us;
	record.value3 = hand_over.wait_us;
	record.a = hand_over.pace;
	record.b = static_cast<uint32_t>((std::min)(hand_over.work_us, static_cast<uint64_t>(0xFFFFFFFFu)));
	record.c = static_cast<uint32_t>((std::min)(hand_over.age_us, static_cast<uint64_t>(0xFFFFFFFFu)));
	fill_common(record);
	enqueue_record(producer_layer, record);
}

void layer_fence(uint64_t at, uint32_t pic, uint64_t fence, FenceState state, bool shown, uint64_t submit_fence_us, uint64_t hand_fence_us)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.stamp_us = at;
	record.kind = kind_fence;
	record.pic = pic;
	record.fence = fence;
	record.code = state;
	record.flags = shown ? flag_over : 0;
	record.value = submit_fence_us;
	record.value2 = hand_fence_us;
	fill_common(record);
	enqueue_record(producer_layer, record);
}

void outcome(Outcome code, uint32_t frame, uint32_t take, uint32_t pic, uint32_t epoch, uint64_t fence, uint32_t detail, uint64_t value)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.kind = kind_outcome;
	record.code = code;
	record.frame = frame;
	record.take = take;
	record.pic = pic;
	record.epoch = epoch;
	record.fence = fence;
	record.a = detail;
	record.value = value;
	fill_common_stamped(record);
	enqueue_record(producer_layer, record);
}

void lifecycle_epoch(uint32_t new_epoch)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.kind = kind_lifecycle;
	record.code = life_epoch;
	record.epoch = new_epoch;
	record.value = new_epoch;
	fill_common_stamped(record);
	enqueue_record(producer_layer, record);
}

uint32_t lifecycle_gen(Lifecycle cause, uint64_t detail)
{
	const uint32_t gen = g_gen_value.fetch_add(1, std::memory_order_relaxed) + 1;
	if (!g_active_flag.load(std::memory_order_relaxed))
		return gen;
	Record record;
	record.kind = kind_lifecycle;
	record.code = cause;
	record.gen = gen;
	record.value = detail;
	fill_common_stamped(record);
	record.gen = gen;
	enqueue_record(producer_layer, record);
	return gen;
}

void layer_stats(bool valid, uint64_t presents, uint64_t present_refresh, uint64_t sync)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.kind = kind_layer_stats;
	record.flags = valid ? flag_stats_valid : 0;
	record.value = presents;
	record.value2 = present_refresh;
	record.value3 = sync;
	fill_common_stamped(record);
	enqueue_record(producer_layer, record);
}

void game_stats(bool valid, uint64_t presents, uint64_t present_refresh, uint64_t sync)
{
	if (!g_active_flag.load(std::memory_order_relaxed))
		return;
	Record record;
	record.kind = kind_game_stats;
	record.flags = valid ? flag_stats_valid : 0;
	record.value = presents;
	record.value2 = present_refresh;
	record.value3 = sync;
	fill_common_stamped(record);
	enqueue_record(producer_present, record);
}

// --- Threads and the session singleton --------------------------------------------------------------------

namespace
{

void writer_thread_main()
{
	for (;;)
	{
		if (g_threads_stop.load(std::memory_order_relaxed))
			break;
		Record record;
		bool any = false;
		while (g_recorder && g_recorder->pop(record))
		{
			any = true;
			if (g_writer)
				g_writer->consume(record);
		}
		if (any && !g_threads_stop.load(std::memory_order_relaxed))
		{
			// Drain fully before waiting again; advance is cheap enough at this cadence.
			continue;
		}
		uint64_t now = 0;
		if (g_writer && g_config.clock)
		{
			now = g_config.clock();
			g_writer->advance(now);
		}
		std::unique_lock<std::mutex> lock(g_wake_mutex);
		g_wake_cv.wait_for(lock, std::chrono::milliseconds(2), [] { return g_threads_stop.load(std::memory_order_relaxed); });
	}
	// Final drain and finish (stop() joins this thread, then writes the final report if needed).
	if (g_writer)
	{
		Record record;
		while (g_recorder && g_recorder->pop(record))
			g_writer->consume(record);
		const uint64_t now = g_config.clock ? g_config.clock() : 0;
		g_writer->finish(now);
	}
}

void marker_thread_main()
{
	using namespace std::chrono;
	uint64_t last_poll = 0;
	bool was_down = false;
	for (;;)
	{
		if (g_threads_stop.load(std::memory_order_relaxed))
			break;
		const uint64_t now_qpc = qpc_ns();
		const HWND foreground = GetForegroundWindow();
		DWORD pid = 0;
		if (foreground != nullptr)
			GetWindowThreadProcessId(foreground, &pid);
		const bool ours = foreground != nullptr && pid == GetCurrentProcessId();
		const bool down = ours && (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
		if (down && !was_down)
		{
			const uint64_t stamp_ns = qpc_ns();
			const uint64_t interval = last_poll != 0 ? stamp_ns - last_poll : 0;
			last_poll = stamp_ns;
			if (g_active_flag.load(std::memory_order_relaxed))
			{
				const uint32_t number = g_mark_value.fetch_add(1, std::memory_order_relaxed) + 1;
				Record record;
				record.kind = kind_marker;
				record.stamp_us = g_config.clock ? g_config.clock() : 0;
				record.mark = number;
				record.value = interval;
				record.gen = g_gen_value.load(std::memory_order_relaxed);
				enqueue_record(producer_marker, record);
			}
		}
		else if (!down)
		{
			// The poll interval before the stamp is the time since the previous poll, whether the key was down or not.
			last_poll = qpc_ns();
		}
		was_down = down;
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
}

} // namespace

bool start(const Config &config)
{
	std::lock_guard<std::mutex> lock(g_run_mutex);
	if (g_active_flag.load(std::memory_order_relaxed))
		return true;
	if (config.clock == nullptr || config.folder[0] == L'\0')
	{
		if (config.log != nullptr)
			config.log("Frame Warp session: the recorder has no folder or clock; nothing is recorded");
		return false;
	}
	g_config = config;
	g_threads_stop.store(false, std::memory_order_relaxed);
	g_mark_value.store(0, std::memory_order_relaxed);
	g_gen_value.store(0, std::memory_order_relaxed);
	g_pic_value.store(0, std::memory_order_relaxed);
	t_pic = 0;
	g_recorder = std::make_unique<Recorder>(kRingCapacity);
	g_recorder->reset_counts();
	const uint64_t now = g_config.clock();
	std::string error;
	g_writer = writer_open(g_config, now, &error, g_recorder.get());
	if (!g_writer)
	{
		g_recorder.reset();
		if (g_config.log != nullptr)
		{
			const std::string line = "Frame Warp session: " + (error.empty() ? std::string("the session files") : error) + " could not be written; nothing is recorded";
			g_config.log(line.c_str());
		}
		return false;
	}
	g_active_flag.store(true, std::memory_order_seq_cst);
	g_writer_thread = std::thread(writer_thread_main);
	g_poller_thread = std::thread(marker_thread_main);
	wake_writer();
	return true;
}

void stop()
{
	std::lock_guard<std::mutex> lock(g_run_mutex);
	if (!g_active_flag.load(std::memory_order_relaxed) && !g_writer)
		return;
	g_active_flag.store(false, std::memory_order_seq_cst);
	g_threads_stop.store(true, std::memory_order_relaxed);
	{
		std::lock_guard<std::mutex> wake(g_wake_mutex);
		g_wake_serial++;
	}
	g_wake_cv.notify_all();
	if (g_writer_thread.joinable())
		g_writer_thread.join();
	if (g_poller_thread.joinable())
		g_poller_thread.join();
	g_writer.reset();
	// The ring stays allocated: a producer that passed its active check just before the flag was cleared may still
	// enqueue into it. start() replaces it.
}

} // namespace session_record

