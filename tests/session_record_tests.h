#pragma once

// Offline checks on the session diagnostics recorder (src/session_record.cpp): the bounded ring and its drop
// and cost counters, percentile and stall counting, the expected and rolling beat (cadence shift and return),
// the timeline and events files, the atomically replaced report and old-run pruning, incident snapshots with
// the trigger-while-open note, and the frame / taken / picture ids shared by timeline rows and outcome records.
// No game, GPU or threads of the add-on are involved: the writer is driven directly with synthetic records.

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace session_record_tests
{
using namespace session_record;

static const uint64_t sr_t0 = 10000000ull;

static std::wstring sr_make_folder(const wchar_t *name)
{
	const auto dir = std::filesystem::temp_directory_path() /
		(std::wstring(L"FrameWarpSRTest-") + name + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	std::filesystem::create_directories(dir, ec);
	return dir.wstring();
}

static Config sr_config(const std::wstring &folder)
{
	Config cfg;
	wcsncpy_s(cfg.folder, folder.c_str(), _TRUNCATE);
	strcpy_s(cfg.build, "test build");
	cfg.width = 1920;
	cfg.height = 1080;
	cfg.extra_fps = 60;
	cfg.base_fps_limit_x100 = 6000;
	cfg.input_delay_ms = 0;
	cfg.base_fps_cap = false;
	cfg.waitable_layer = false;
	cfg.poll_marker_key = false;
	cfg.system_samples = false;
	return cfg;
}

static std::string sr_read(const std::wstring &path)
{
	FILE *file = nullptr;
	if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || file == nullptr)
		return std::string();
	std::string text;
	char buffer[4096];
	for (;;)
	{
		const size_t got = fread(buffer, 1, sizeof(buffer), file);
		text.append(buffer, got);
		if (got < sizeof(buffer))
			break;
	}
	fclose(file);
	return text;
}

static bool sr_exists(const std::wstring &path)
{
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool sr_has(const std::string &text, const std::string &what)
{
	return text.find(what) != std::string::npos;
}

static size_t sr_at(const std::string &text, const std::string &what)
{
	return text.find(what);
}

static std::vector<std::string> sr_lines(const std::string &text)
{
	std::vector<std::string> lines;
	size_t start = 0;
	while (start < text.size())
	{
		size_t end = text.find('\n', start);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(start, end - start);
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		lines.push_back(line);
		start = end + 1;
	}
	return lines;
}

static std::vector<std::string> sr_fields(const std::string &line)
{
	std::vector<std::string> fields;
	size_t start = 0;
	for (;;)
	{
		const size_t comma = line.find(',', start);
		if (comma == std::string::npos)
		{
			fields.push_back(line.substr(start));
			break;
		}
		fields.push_back(line.substr(start, comma - start));
		start = comma + 1;
	}
	return fields;
}

static std::wstring sr_incident_path(const Writer *writer, uint32_t number)
{
	return (std::filesystem::path(writer->report_path()).parent_path() / (writer->run_id() + L"-incident-" + std::to_wstring(number) + L".txt")).wstring();
}

// Hands records to one writer, assigning the queue position (seq) a ring push would assign.
struct Feeder
{
	Writer *writer = nullptr;
	uint64_t seq = 0;
	void feed(Record record)
	{
		record.seq = seq++;
		writer->consume(record);
	}
};

static Record sr_game_row(uint64_t stamp, uint32_t frame, bool over = false, uint32_t epoch = 1, uint32_t gen = 1)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = kind_hand_over;
	r.code = over ? src_beneath : src_game;
	r.frame = frame;
	r.epoch = epoch;
	r.gen = gen;
	if (over)
		r.flags = flag_over;
	return r;
}

static Record sr_layer_row(uint64_t stamp, uint16_t src, uint32_t pic, uint32_t take, uint32_t frame, uint64_t refresh_us = 16667, uint32_t pace = 1,
	uint32_t epoch = 1, uint32_t gen = 1)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = kind_hand_over;
	r.code = src;
	r.flags = flag_over | flag_late_known;
	r.value = 700;  // late_us
	r.value2 = refresh_us;
	r.value3 = 100; // wait_us
	r.a = pace;
	r.b = 500;      // work_us
	r.c = 800;      // age_us
	r.pic = pic;
	r.take = take;
	r.frame = frame;
	r.epoch = epoch;
	r.gen = gen;
	return r;
}

static Record sr_fence_row(uint64_t stamp, uint32_t pic, uint64_t fence = 42, FenceState state = fence_done, uint64_t submit_us = 900, uint64_t hand_us = 400)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = kind_fence;
	r.code = state;
	r.fence = fence;
	r.pic = pic;
	r.value = submit_us;
	r.value2 = hand_us;
	r.flags = flag_over;
	return r;
}

static Record sr_text_row(uint64_t stamp, const char *line)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = kind_text;
	strncpy_s(r.text, line, _TRUNCATE);
	return r;
}

static Record sr_outcome_row(uint64_t stamp, Outcome code, uint64_t value, uint32_t frame, uint32_t take, uint32_t epoch, uint32_t gen, uint32_t detail = 0)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = kind_outcome;
	r.code = code;
	r.value = value;
	r.frame = frame;
	r.take = take;
	r.epoch = epoch;
	r.gen = gen;
	r.a = detail;
	return r;
}

static Record sr_stats_row(uint64_t stamp, bool layer, bool valid, uint64_t presents, uint64_t present_refresh, uint64_t sync)
{
	Record r;
	r.stamp_us = stamp;
	r.kind = layer ? kind_layer_stats : kind_game_stats;
	r.flags = valid ? flag_stats_valid : 0;
	r.value = presents;
	r.value2 = present_refresh;
	r.value3 = sync;
	return r;
}

// Reads the timeline's data rows (after the column header line; comment lines start with '#').
static std::vector<std::vector<std::string>> sr_csv_rows(const std::wstring &path, bool *saw_header = nullptr, std::string *header = nullptr)
{
	static const char *const columns =
		"t_ms,seq,src,over,gap_ms,late_us,refresh_us,pace,submit_fence_us,hand_fence_us,fence_state,fence,pic,frame,take,epoch,gen,wait_us,age_us,mark";
	std::vector<std::vector<std::string>> rows;
	bool seen_header = false;
	for (const std::string &line : sr_lines(sr_read(path)))
	{
		if (line.empty() || line[0] == '#')
			continue;
		if (!seen_header)
		{
			seen_header = true;
			if (header != nullptr)
				*header = line;
			continue;
		}
		rows.push_back(sr_fields(line));
	}
	if (saw_header != nullptr)
		*saw_header = seen_header;
	return rows;
}

// --- Percentiles, stalls and the stall incident -----------------------------------------------------------
static void test_percentiles_and_stalls()
{
	// Configured cap at 30 fps: the expected beat is 33.3 ms. A 100 ms gap is 3x the beat (opens an incident)
	// and a 70 ms gap is 2.1x; both count as stalls.
	{
		const std::wstring folder = sr_make_folder(L"stalls");
		Config cfg = sr_config(folder);
		cfg.base_fps_cap = true;
		cfg.base_fps_limit_x100 = 3000;
		std::string error;
		std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
		assert(writer != nullptr);
		Feeder feed{writer.get()};
		feed.feed(sr_game_row(sr_t0, 1));
		feed.feed(sr_game_row(sr_t0 + 33333, 2));
		feed.feed(sr_game_row(sr_t0 + 133333, 3)); // 100 ms later
		feed.feed(sr_game_row(sr_t0 + 203333, 4)); // 70 ms later
		writer->advance(sr_t0 + 5000000ull);
		assert(writer->incidents_opened() == 1);
		writer->finish(sr_t0 + 5100000ull);
		const std::string events = sr_read(writer->events_path());
		assert(sr_has(events, "Frame Warp hand-over:"));
		// Three gaps (33.3, 100 and 70 ms): nearest-rank p50 is the 2nd value, p95 and p99 the 3rd.
		assert(sr_has(events, "gaps p50 70.0, p95 100.0, p99 100.0, worst 100.0 ms"));
		assert(sr_has(events, "over 1.5x the beat: 2 gaps, 0.10 s lost; over 2x: 2 gaps, 0.10 s lost; over 3x: 1 gaps, 0.07 s lost"));
		assert(sr_has(events, "expected beat 33.3 ms (source: configured cap; confidence: medium)"));
		// The 100 ms gap is over 2x, so it writes a stall line; the 70 ms gap follows within 200 ms and is rate-limited.
		assert(sr_has(events, "Frame Warp stall: 100.0 ms gap between hand-overs (beat 33.3 ms"));
		assert(sr_has(events, "source configured cap"));
		assert(!sr_has(events, "Frame Warp stall: 70.0 ms gap"));
		const std::string report = sr_read(writer->report_path());
		assert(sr_has(report, "Stalls whole session: over 1.5x: 2 gaps, 0.10 s lost; over 2x: 2 gaps, 0.10 s lost; over 3x: 1 gaps, 0.07 s lost"));
		assert(sr_has(report, "Incidents: 1 opened"));
		const std::string incident = sr_read(sr_incident_path(writer.get(), 1));
		assert(sr_has(incident, "Trigger: hand-over gap of 100.0 ms is 3.0x the expected beat 33.3 ms (configured cap)"));
	}
	// No cap, no layer pictures and no anchor: the beat is unknown, the gaps are only sorted for percentiles.
	// With 20 gaps of 1..20 ms the nearest-rank rule picks the 10th, 19th and 20th values.
	{
		const std::wstring folder = sr_make_folder(L"percentiles");
		Config cfg = sr_config(folder);
		std::string error;
		std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
		assert(writer != nullptr);
		Feeder feed{writer.get()};
		uint64_t stamp = sr_t0;
		feed.feed(sr_game_row(stamp, 1));
		for (uint32_t i = 1; i <= 20; i++)
		{
			stamp += static_cast<uint64_t>(i) * 1000;
			feed.feed(sr_game_row(stamp, i + 1));
		}
		writer->finish(sr_t0 + 1000000ull);
		const std::string events = sr_read(writer->events_path());
		assert(sr_has(events, "gaps p50 10.0, p95 19.0, p99 20.0, worst 20.0 ms"));
		assert(sr_has(events, "expected beat unknown (source: none; confidence: unknown); rolling observed 10.0 ms, no beat"));
		assert(!sr_has(events, "Frame Warp stall:"));
		assert(writer->incidents_opened() == 0);
		const std::string report = sr_read(writer->report_path());
		assert(sr_has(report, "Gaps whole session: p50 10.0 ms, p95 19.0 ms, p99 20.0 ms, worst 20.0 ms; unclassified gaps (no beat) 20"));
		assert(sr_has(report, "Expected beat: unknown (source: none; confidence: unknown)"));
		assert(sr_has(report, "Cadence-shift events: 0"));
	}
	puts("PASS session record percentiles, stalls and the stall incident");
}

// --- Expected and rolling beat: cadence shift and return ---------------------------------------------------
static void test_cadence_shift_and_return()
{
	const std::wstring folder = sr_make_folder(L"cadence");
	Config cfg = sr_config(folder);
	std::string error;
	std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
	assert(writer != nullptr);
	Feeder feed{writer.get()};
	uint32_t pic = 0, take = 0, frame = 0;
	uint64_t stamp = sr_t0;
	auto layer = [&](uint64_t at) {
		pic++;
		take++;
		frame++;
		feed.feed(sr_layer_row(at, src_layer, pic, take, frame));
		feed.feed(sr_fence_row(at + 400, pic));
	};
	// 26 ms gaps against the layer's 16.7 ms beat (refresh 16667 x pace 1) for three full windows.
	while (stamp < sr_t0 + 14900000ull)
	{
		layer(stamp);
		stamp += 26000;
	}
	// Then back to the beat through the fourth window and past its close.
	const uint64_t end = sr_t0 + 21500000ull;
	while (stamp < end)
	{
		stamp += 16667;
		layer(stamp);
	}
	writer->finish(end + 1000);
	const std::string events = sr_read(writer->events_path());
	assert(sr_has(events, "expected beat 16.7 ms (source: layer on top, refresh x pace; confidence: high)"));
	assert(sr_has(events, "rolling observed 26.0 ms, shifted"));
	assert(sr_has(events, "Frame Warp cadence shift: rolling median 26.0 ms is 1.56x the expected beat 16.7 ms (expected: layer on top, refresh x pace; rolling: median of the window); the observed cadence is slower"));
	assert(sr_has(events, "rolling observed 16.7 ms, steady"));
	assert(sr_has(events, "Frame Warp cadence return: rolling median 16.7 ms is within 20% of the expected beat 16.7 ms (expected: layer on top, refresh x pace; rolling: median of the window)"));
	// The shift opened the quiet part of the window (three windows in, at 15 s); the return did not open another.
	assert(writer->incidents_opened() == 1);
	const std::string incident = sr_read(sr_incident_path(writer.get(), 1));
	assert(sr_has(incident, "Frame Warp session incident 1"));
	assert(sr_has(incident, "Trigger: cadence shift: rolling median 26.0 ms is 1.56x the expected beat 16.7 ms (layer on top, refresh x pace)"));
	const std::string report = sr_read(writer->report_path());
	assert(sr_has(report, "Cadence-shift events: 2"));
	assert(sr_has(report, "Incidents: 1 opened; triggers beyond the cap: 0"));
	puts("PASS session record cadence shift and return");
}

// --- Ring and recorder ------------------------------------------------------------------------------------
static void test_ring_and_recorder()
{
	// The ring rounds its capacity up to a power of two (at least 2), fills to capacity, refuses the next push
	// without blocking, and hands records back in sequence order.
	{
		Ring ring(8);
		assert(ring.capacity() == 8);
		Ring three(3);
		assert(three.capacity() == 4);
		Ring zero(0);
		assert(zero.capacity() == 2);
		for (uint64_t i = 0; i < 8; i++)
		{
			Record r;
			r.value = i;
			assert(ring.push(r));
			assert(r.seq == i);
		}
		Record extra;
		extra.value = 99;
		assert(!ring.push(extra));
		assert(extra.seq == 0);
		for (uint64_t i = 0; i < 8; i++)
		{
			Record r;
			assert(ring.pop(r));
			assert(r.seq == i && r.value == i);
		}
		Record none;
		assert(!ring.pop(none));
		// A slot freed by a pop takes the next sequence number.
		Record again;
		again.value = 100;
		assert(ring.push(again));
		assert(again.seq == 8);
		Record out;
		assert(ring.pop(out));
		assert(out.seq == 8 && out.value == 100);
		assert(!ring.pop(out));
	}
	// The recorder keeps drops per producer, measures the enqueue cost only for successful pushes, and clears
	// cost on take and both counters on reset.
	{
		Recorder rec(8);
		for (uint64_t i = 0; i < 8; i++)
		{
			Record r;
			r.value = i;
			assert(rec.enqueue(producer_present, r));
			assert(r.seq == i);
		}
		Record dropped;
		dropped.kind = kind_text;
		assert(!rec.enqueue(producer_present, dropped));
		assert(!rec.enqueue(producer_layer, dropped));
		assert(rec.drops(producer_present) == 1);
		assert(rec.drops(producer_layer) == 1);
		assert(rec.drops(producer_logging) == 0);
		assert(rec.total_drops() == 2);
		Record popped;
		assert(rec.pop(popped) && popped.value == 0);
		assert(rec.pop(popped) && popped.value == 1);
		Record logging;
		logging.value = 42;
		assert(rec.enqueue(producer_logging, logging));
		assert(logging.seq == 8);
		uint64_t sum[producer_count] = {}, count[producer_count] = {}, worst[producer_count] = {};
		rec.take_cost(sum, count, worst);
		assert(count[producer_present] == 8);
		assert(count[producer_layer] == 0);
		assert(count[producer_logging] == 1);
		assert(count[producer_poller] == 0 && count[producer_marker] == 0);
		assert(sum[producer_present] >= worst[producer_present]);
		assert(sum[producer_logging] >= worst[producer_logging]);
		rec.take_cost(sum, count, worst);
		for (size_t i = 0; i < producer_count; i++)
			assert(sum[i] == 0 && count[i] == 0 && worst[i] == 0);
		assert(rec.total_drops() == 2);
		rec.reset_counts();
		assert(rec.total_drops() == 0 && rec.drops(producer_present) == 0 && rec.drops(producer_layer) == 0);
		rec.take_cost(sum, count, worst);
		for (size_t i = 0; i < producer_count; i++)
			assert(sum[i] == 0 && count[i] == 0 && worst[i] == 0);
		uint64_t expected = 2;
		while (rec.pop(popped))
		{
			if (expected == 8)
				assert(popped.value == 42 && popped.seq == 8);
			else
				assert(popped.value == expected && popped.seq == expected);
			expected++;
		}
		assert(expected == 9);
	}
	// Two producers and one consumer on a small ring: producers drop when it is full, the consumer sees every
	// successful push exactly once in strictly increasing sequence order, and each producer's payloads never mix.
	{
		Recorder rec(64);
		const uint64_t per_thread = 4000;
		std::atomic<uint64_t> accepted[2];
		std::atomic<bool> done[2];
		accepted[0].store(0);
		accepted[1].store(0);
		done[0].store(false);
		done[1].store(false);
		std::atomic<bool> first_failure{false};
		auto producer = [&](int index) {
			const Producer which = index == 0 ? producer_present : producer_layer;
			for (uint64_t i = 0; i < per_thread; i++)
			{
				Record r;
				r.stamp_us = static_cast<uint64_t>(index) * per_thread + i; // the payload
				if (rec.enqueue(which, r))
					accepted[index].fetch_add(1, std::memory_order_relaxed);
			}
			done[index].store(true, std::memory_order_release);
		};
		uint64_t received = 0;
		std::vector<unsigned char> seen(static_cast<size_t>(per_thread) * 2, 0);
		uint64_t last_seq = 0;
		bool have_last = false;
		auto consumer = [&]() {
			Record r;
			for (;;)
			{
				if (!rec.pop(r))
				{
					if (!(done[0].load(std::memory_order_acquire) && done[1].load(std::memory_order_acquire)))
					{
						std::this_thread::yield();
						continue;
					}
					// Both producers are done and the ring was seen empty: one more pop rules out a push that
					// completed between the empty observation and the done reads.
					if (!rec.pop(r))
						break;
				}
				received++;
				if (have_last && r.seq <= last_seq)
					first_failure.store(true);
				last_seq = r.seq;
				have_last = true;
				assert(r.stamp_us < per_thread * 2);
				const size_t slot = static_cast<size_t>(r.stamp_us);
				if (seen[slot] != 0)
					first_failure.store(true);
				seen[slot] = 1;
			}
		};
		std::thread one(producer, 0);
		std::thread two(producer, 1);
		std::thread taking(consumer);
		one.join();
		two.join();
		taking.join();
		const uint64_t ok0 = accepted[0].load(), ok1 = accepted[1].load();
		assert(received == ok0 + ok1);
		assert(received >= 64);
		assert(!first_failure.load());
		assert(rec.drops(producer_present) == per_thread - ok0);
		assert(rec.drops(producer_layer) == per_thread - ok1);
		assert(rec.total_drops() == per_thread * 2 - received);
	}
	puts("PASS session record ring and recorder counters");
}

// --- Timeline CSV, the replaced report and old-run pruning ------------------------------------------------
static void test_timeline_report_and_pruning()
{
	const std::wstring folder = sr_make_folder(L"files");
	Config cfg = sr_config(folder);
	cfg.max_runs_kept = 2;
	// Two older runs in the folder: opening the new run keeps the newest max_runs_kept runs with it and removes
	// the oldest one's files.
	const std::wstring old_a = folder + L"\\20000101-000000-p1";
	const std::wstring old_b = folder + L"\\20010101-000000-p1";
	for (const std::wstring &run : {old_a, old_b})
	{
		for (const wchar_t *suffix : {L"-frames.csv", L"-events.log", L"-report.txt"})
		{
			FILE *file = nullptr;
			assert(_wfopen_s(&file, (run + suffix).c_str(), L"wb") == 0 && file != nullptr);
			fputs("old\n", file);
			fclose(file);
		}
	}
	std::string error;
	std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
	assert(writer != nullptr);
	const std::wstring report_tmp = folder + L"\\" + writer->run_id() + L"-report.tmp";
	// Open: the report is already there (written to .tmp and moved into place), and the oldest run is gone.
	assert(sr_exists(writer->report_path()));
	assert(!sr_exists(report_tmp));
	assert(sr_exists(writer->frames_path()) && sr_exists(writer->events_path()));
	assert(!sr_exists(old_a + L"-frames.csv") && !sr_exists(old_a + L"-events.log") && !sr_exists(old_a + L"-report.txt"));
	assert(sr_exists(old_b + L"-frames.csv") && sr_exists(old_b + L"-report.txt"));

	Feeder feed{writer.get()};
	feed.feed(sr_game_row(sr_t0 + 10000, 5));
	feed.feed(sr_layer_row(sr_t0 + 20000, src_layer, 3, 2, 5));
	feed.feed(sr_fence_row(sr_t0 + 20400, 3, 42, fence_done, 900, 400));
	writer->advance(sr_t0 + 50000);
	assert(sr_exists(writer->report_path()) && !sr_exists(report_tmp));
	writer->finish(sr_t0 + 100000);
	assert(sr_exists(writer->report_path()) && !sr_exists(report_tmp));

	static const char *const columns =
		"t_ms,seq,src,over,gap_ms,late_us,refresh_us,pace,submit_fence_us,hand_fence_us,fence_state,fence,pic,frame,take,epoch,gen,wait_us,age_us,mark";
	bool saw_header = false;
	std::string header;
	const std::vector<std::vector<std::string>> rows = sr_csv_rows(writer->frames_path(), &saw_header, &header);
	assert(saw_header && header == columns);
	assert(rows.size() == 2);
	for (const std::vector<std::string> &fields : rows)
		assert(fields.size() == 20);
	// The game row: gap empty (first screen row), no layer refresh or pace, no fence, picture or taken id.
	const std::vector<std::string> &game = rows[0];
	assert(game[0] == "10.000" && game[2] == "G" && game[3] == "0");
	assert(game[4].empty() && game[5].empty() && game[6].empty() && game[7] == "0");
	assert(game[8].empty() && game[9].empty() && game[10].empty() && game[11].empty() && game[12].empty());
	assert(game[13] == "5" && game[14].empty() && game[15] == "1" && game[16] == "1" && game[17] == "0" && game[18] == "0" && game[19] == "0");
	// The layer row: its gap from the game row, its timing fields, and the fence it was matched with.
	const std::vector<std::string> &layer = rows[1];
	assert(layer[0] == "20.000" && layer[2] == "L" && layer[3] == "1" && layer[4] == "10.000" && layer[5] == "700");
	assert(layer[6] == "16667" && layer[7] == "1" && layer[8] == "900" && layer[9] == "400" && layer[10] == "done");
	assert(layer[11] == "42" && layer[12] == "3" && layer[13] == "5" && layer[14] == "2" && layer[15] == "1" && layer[16] == "1");
	assert(layer[17] == "100" && layer[18] == "800" && layer[19] == "0");
	// The final report names the run, its build and the hand-overs it saw.
	const std::string report = sr_read(writer->report_path());
	std::string run;
	for (const wchar_t ch : writer->run_id())
		run.push_back(static_cast<char>(ch));
	assert(sr_has(report, "Run: " + run + "\n"));
	assert(sr_has(report, "Build: test build"));
	assert(sr_has(report, "Hand-overs: G 1, L 1, A 0 (screen hand-overs 2); game presents beneath the layer (g) 0"));
	assert(sr_has(report, "Incidents: 0 opened; triggers beyond the cap: 0"));
	const std::string events = sr_read(writer->events_path());
	assert(sr_has(events, "# Frame Warp session " + run + " started"));
	puts("PASS session record timeline columns, report replacement and pruning");
}

// --- Incident snapshots, the live tail and the trigger-while-open note ------------------------------------
static void test_incident_snapshot()
{
	const std::wstring folder = sr_make_folder(L"incident");
	Config cfg = sr_config(folder);
	std::string error;
	std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
	assert(writer != nullptr);
	Feeder feed{writer.get()};
	feed.feed(sr_game_row(sr_t0 + 10000, 1));
	feed.feed(sr_text_row(sr_t0 + 100000, "before trigger line"));
	feed.feed(sr_outcome_row(sr_t0 + 200000, out_reset_list, 0x80004005ull, 4, 2, 1, 1)); // E_FAIL
	feed.feed(sr_text_row(sr_t0 + 300000, "after trigger line"));
	// A second failure while the incident is open is noted in it, not opened as another incident.
	feed.feed(sr_outcome_row(sr_t0 + 400000, out_close_list, 0x80004005ull, 4, 2, 1, 2));
	feed.feed(sr_text_row(sr_t0 + 500000, "later line"));
	writer->advance(sr_t0 + 5500000ull);
	assert(writer->incidents_opened() == 1);
	writer->finish(sr_t0 + 5600000ull);
	assert(writer->incidents_opened() == 1);

	const std::string events = sr_read(writer->events_path());
	assert(sr_has(events, "Frame Warp failure: reset_list (0x80004005); frame 4 take 2 pic 0 epoch 1 gen 1"));
	assert(sr_has(events, "Frame Warp failure: close_list (0x80004005); frame 4 take 2 pic 0 epoch 1 gen 2"));
	assert(sr_has(events, "failures: reset list 1, close list 1, present 0, objects 0"));

	const std::string incident = sr_read(sr_incident_path(writer.get(), 1));
	assert(sr_has(incident, "Frame Warp session incident 1"));
	assert(sr_has(incident, "Trigger: failure reset_list (0x80004005); frame 4 take 2 pic 0 epoch 1 gen 1"));
	assert(sr_has(incident, "--- records and event lines of the 10 s before the trigger ---"));
	assert(sr_has(incident, "--- live records and event lines of the 5 s after the trigger ---"));
	assert(sr_has(incident, "before trigger line"));
	assert(sr_has(incident, "after trigger line"));
	assert(sr_has(incident, "*** trigger while open: failure close_list (0x80004005); frame 4 take 2 pic 0 epoch 1 gen 2"));
	assert(sr_has(incident, "later line"));
	assert(sr_has(incident, "--- incident 1 closed at 5.500 s ---"));
	// Before the trigger belongs to the snapshot; after it belongs to the live tail; the second trigger is a note.
	const size_t before = sr_at(incident, "before trigger line");
	const size_t snapshot_end = sr_at(incident, "--- live records and event lines of the 5 s after the trigger ---");
	const size_t after = sr_at(incident, "after trigger line");
	const size_t second = sr_at(incident, "*** trigger while open:");
	const size_t later = sr_at(incident, "later line");
	const size_t closed = sr_at(incident, "--- incident 1 closed at 5.500 s ---");
	assert(before != std::string::npos && snapshot_end != std::string::npos && after != std::string::npos && second != std::string::npos &&
		later != std::string::npos && closed != std::string::npos);
	assert(before < snapshot_end && snapshot_end < after && after < second && second < later && later < closed);
	assert(sr_at(incident, "after trigger line") > snapshot_end);
	// The trigger's own failure event line is part of the snapshot (it is emitted before the incident opens).
	const size_t trigger = sr_at(incident, "Trigger: failure reset_list");
	const size_t failure_line = sr_at(incident, "[    0.200] Frame Warp failure: reset_list (0x80004005); frame 4 take 2 pic 0 epoch 1 gen 1");
	assert(trigger != std::string::npos && failure_line != std::string::npos && trigger < failure_line);
	const std::string report = sr_read(writer->report_path());
	assert(sr_has(report, "Incidents: 1 opened; triggers beyond the cap: 0"));
	puts("PASS session record incident snapshot, live tail and trigger-while-open note");
}

// --- Frame / taken / picture ids: timeline rows, outcome records and the incident snapshot ----------------
static void test_correlation_chain()
{
	const std::wstring folder = sr_make_folder(L"chain");
	Config cfg = sr_config(folder);
	std::string error;
	std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
	assert(writer != nullptr);
	Feeder feed{writer.get()};
	// Picture 7 was drawn from game frame 10 with taken picture 1; its fence shows the work finished.
	feed.feed(sr_layer_row(sr_t0 + 10000, src_layer, 7, 1, 10));
	feed.feed(sr_fence_row(sr_t0 + 10400, 7, 50));
	// Taken picture 1 (game frame 10) was replaced by taken picture 2 (game frame 11) before it was drawn.
	feed.feed(sr_outcome_row(sr_t0 + 20000, out_taken_replaced, 10, 11, 1, 1, 1, 2));
	// Picture 8 was drawn from game frame 11 with taken picture 2.
	feed.feed(sr_layer_row(sr_t0 + 30000, src_layer, 8, 2, 11));
	feed.feed(sr_fence_row(sr_t0 + 30400, 8, 51));
	// The player's mark opens an incident whose snapshot holds the same chain.
	Record marker;
	marker.stamp_us = sr_t0 + 40000;
	marker.kind = kind_marker;
	marker.mark = 1;
	feed.feed(marker);
	writer->finish(sr_t0 + 100000);

	const std::vector<std::vector<std::string>> rows = sr_csv_rows(writer->frames_path());
	assert(rows.size() == 2);
	assert(rows[0].size() == 20 && rows[1].size() == 20);
	assert(rows[0][2] == "L" && rows[0][10] == "done" && rows[0][11] == "50" && rows[0][12] == "7" && rows[0][13] == "10" && rows[0][14] == "1");
	assert(rows[1][2] == "L" && rows[1][10] == "done" && rows[1][11] == "51" && rows[1][12] == "8" && rows[1][13] == "11" && rows[1][14] == "2");
	assert(writer->incidents_opened() == 1);
	const std::string incident = sr_read(sr_incident_path(writer.get(), 1));
	assert(sr_has(incident, "Trigger: player marker 1 at 00:00.0"));
	assert(sr_has(incident, "outcome taken_replaced frame 11 take 1 pic 0 epoch 1 gen 1 detail 2 value 10 (0x0000000A)"));
	assert(sr_has(incident, "hand-over L frame 10 take 1 pic 7"));
	assert(sr_has(incident, "hand-over L frame 11 take 2 pic 8"));
	// The timeline row and the outcome record keep their order in the snapshot.
	const size_t first = sr_at(incident, "hand-over L frame 10 take 1 pic 7");
	const size_t outcome = sr_at(incident, "outcome taken_replaced frame 11 take 1");
	const size_t second = sr_at(incident, "hand-over L frame 11 take 2 pic 8");
	const size_t mark = sr_at(incident, "marker 1 (poll interval before stamp 0 us)");
	assert(first != std::string::npos && outcome != std::string::npos && second != std::string::npos && mark != std::string::npos);
	assert(first < outcome && outcome < second && second < mark);
	const std::string events = sr_read(writer->events_path());
	assert(sr_has(events, "Frame Warp mark: 1 at 00:00.0;"));
	puts("PASS session record ids line up through take replacement");
}

// --- Display statistics: cumulative GetFrameStatistics reads become each read's share of the window counters ----
static void test_display_stats()
{
	const std::wstring folder = sr_make_folder(L"stats");
	Config cfg = sr_config(folder);
	std::string error;
	std::unique_ptr<Writer> writer = writer_open(cfg, sr_t0, &error, nullptr);
	assert(writer != nullptr);
	Feeder feed{writer.get()};
	// Window 1: the first reads. The chain's presents (from zero) count; the desktop refresh counters only set a baseline.
	feed.feed(sr_stats_row(sr_t0 + 1000000, true, true, 300, 5000000, 5000000));
	feed.feed(sr_stats_row(sr_t0 + 1000000, false, true, 10, 4900000, 4900000));
	writer->advance(sr_t0 + 5000000);
	// Window 2: the change since the last valid read. A game present row gives the hand-over check a screen row.
	feed.feed(sr_game_row(sr_t0 + 5500000, 1, false));
	feed.feed(sr_stats_row(sr_t0 + 6000000, true, true, 560, 5000300, 5000300));
	feed.feed(sr_stats_row(sr_t0 + 6000000, false, true, 110, 4900300, 4900300));
	writer->advance(sr_t0 + 10000000);
	// Window 3: the layer read fails (not available, nothing added); the game read moves on.
	feed.feed(sr_stats_row(sr_t0 + 11000000, true, false, 0, 0, 0));
	feed.feed(sr_stats_row(sr_t0 + 11000000, false, true, 130, 4900450, 4900450));
	writer->advance(sr_t0 + 15000000);
	// Window 4: the layer chain was made again (its present count is smaller than before), the desktop counters went on.
	feed.feed(sr_layer_row(sr_t0 + 15400000, src_layer, 1, 1, 2));
	feed.feed(sr_fence_row(sr_t0 + 15450000, 1));
	feed.feed(sr_game_row(sr_t0 + 15500000, 3, true));
	feed.feed(sr_stats_row(sr_t0 + 16000000, true, true, 50, 5000900, 5000900));
	feed.feed(sr_stats_row(sr_t0 + 16000000, false, true, 160, 4900600, 4900600));
	writer->finish(sr_t0 + 20000000);

	const std::string events = sr_read(writer->events_path());
	assert(sr_has(events, "Frame Warp hand-over checks: layer presents 300, layer present-refresh 0, layer sync 0 (stats valid); game chain presents 10, present-refresh 0 (stats valid; the chain's counters can jump in bulk while covered); layer chain refreshes not available over the window; layer pictures handed over after their boundary: 0 of 0 (at most 0.00 ms late); hand-over excess not available"));
	assert(sr_has(events, "Frame Warp hand-over checks: layer presents 260, layer present-refresh 300, layer sync 300 (stats valid); game chain presents 100, present-refresh 300 (stats valid; the chain's counters can jump in bulk while covered); layer chain refreshes 300 over the window; layer pictures handed over after their boundary: 0 of 0 (at most 0.00 ms late); hand-overs exceeded layer chain refreshes by -299"));
	assert(sr_has(events, "Frame Warp hand-over checks: layer presents 0, layer present-refresh 0, layer sync 0 (stats not available); game chain presents 20, present-refresh 150 (stats valid; the chain's counters can jump in bulk while covered); layer chain refreshes not available over the window; layer pictures handed over after their boundary: 0 of 0 (at most 0.00 ms late); hand-over excess not available"));
	assert(sr_has(events, "Frame Warp hand-over checks: layer presents 50, layer present-refresh 600, layer sync 600 (stats valid); game chain presents 30, present-refresh 150 (stats valid; the chain's counters can jump in bulk while covered); layer chain refreshes 600 over the window; layer pictures handed over after their boundary: 1 of 1 (at most 0.70 ms late); hand-overs exceeded layer chain refreshes by -599"));
	const std::string report = sr_read(writer->report_path());
	assert(sr_has(report, "Display statistics: layer reads 4 (valid 3, unavailable 1); layer presents 610, present-refresh 900, sync 900; game reads 4 (valid 4, unavailable 0); game presents 160, present-refresh 600\n"));
	assert(sr_has(report, "The game chain's counters can freeze and jump in bulk while the layer covers its window"));
	assert(sr_has(report, "Hand-over check: 2 screen hand-overs against 900 layer chain refreshes over 2 windows with refresh data; hand-overs exceeded refreshes by -898; game chain presents 160 against 2 counted game presents (G + g rows)"));
	puts("PASS session record display statistics are per-window counts");
}

static void run()
{
	test_percentiles_and_stalls();
	test_cadence_shift_and_return();
	test_ring_and_recorder();
	test_timeline_report_and_pruning();
	test_incident_snapshot();
	test_correlation_chain();
	test_display_stats();
}

} // namespace session_record_tests
