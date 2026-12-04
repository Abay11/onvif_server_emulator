#include "../onvif/RecordingArchive.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/test/unit_test.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <filesystem>
#include <future>

namespace
{
using osrv::RecordingArchive;
using namespace std::chrono_literals;

struct ArchiveFile
{
	std::filesystem::path path = std::filesystem::temp_directory_path() /
															 ("onvif-archive-" + boost::uuids::to_string(boost::uuids::random_generator()()));
	~ArchiveFile()
	{
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
	}
};

RecordingArchive::Source Source(const std::string& channel)
{
	RecordingArchive::Source source;
	source.channel = channel;
	source.profile = channel + "-profile";
	source.videoSource = channel + "-input";
	source.name = channel;
	source.address = "http://127.0.0.1:8080/onvif/device_service";
	source.video.put("Encoding", "JPEG");
	source.video.put("Resolution.Width", 1280);
	source.video.put("Resolution.Height", 720);
	source.video.put("RateControl.FrameRateLimit", 15);
	source.video.put("Quality", 5);
	return source;
}
} // namespace

BOOST_AUTO_TEST_CASE(recording_archive_seeds_one_shared_boundary_and_preserves_a_saved_empty_archive)
{
	ArchiveFile fixture;
	auto now = RecordingArchive::Time{48h};
	const auto startup = now;
	RecordingArchive archive(fixture.path.string(), [&] { return now; });
	archive.InitializeContinuous({Source("one"), Source("two")});
	now += 1s;
	const auto view = archive.Read();
	BOOST_REQUIRE_EQUAL(view.entries.size(), 2);
	for (const auto& entry : view.entries)
	{
		BOOST_CHECK(entry.active);
		BOOST_REQUIRE_EQUAL(entry.modeHistory.size(), 1);
		BOOST_CHECK(entry.modeHistory.front().time == startup);
		const auto coverage = view.Coverage(entry);
		BOOST_REQUIRE_EQUAL(coverage.size(), 1);
		BOOST_CHECK(coverage.front().start == startup - 24h);
		BOOST_CHECK(coverage.front().Contains(startup));
		BOOST_CHECK(coverage.front().end == now);
	}

	ArchiveFile emptyFile;
	RecordingArchive empty(emptyFile.path.string());
	empty.InitializeContinuous({});
	RecordingArchive reloaded(emptyFile.path.string());
	reloaded.InitializeContinuous({Source("one")});
	BOOST_CHECK(reloaded.Snapshot().empty());
}

BOOST_AUTO_TEST_CASE(recording_archive_publishes_completed_chunks_and_exact_stopped_bounds)
{
	ArchiveFile fixture;
	const auto start = RecordingArchive::Time{1250ms};
	auto now = start;
	RecordingArchive archive(fixture.path.string(), [&] { return now; });
	archive.Start(Source("one"));
	const auto coverage = [&] {
		const auto view = archive.Read();
		return view.Coverage(view.entries.front());
	};

	now += 999ms;
	BOOST_CHECK(coverage().empty());
	now += 1ms;
	BOOST_REQUIRE_EQUAL(coverage().size(), 1);
	BOOST_CHECK(coverage().front().end == start + 1s);
	now += 999ms;
	BOOST_CHECK(coverage().front().end == start + 1s);
	now += 1ms;
	BOOST_CHECK(coverage().front().end == start + 2s);

	now += 125ms;
	archive.Stop("one");
	BOOST_CHECK(coverage().front().end == start + 2125ms);
	BOOST_CHECK(!coverage().front().open);
}

BOOST_AUTO_TEST_CASE(recording_archive_serializes_starts_and_preserves_gaps)
{
	ArchiveFile fixture;
	auto now = RecordingArchive::Time{1s};
	auto clock = [&] { return now; };
	RecordingArchive archive(fixture.path.string(), clock);
	BOOST_CHECK(archive.Snapshot().empty());
	const auto one = Source("one");
	auto a = std::async(std::launch::async, [&] { return archive.Start(one); });
	const auto first = archive.Start(one);
	BOOST_CHECK_EQUAL(first.jobToken, a.get().jobToken);
	BOOST_REQUIRE_EQUAL(archive.Snapshot().size(), 1);
	BOOST_REQUIRE_EQUAL(archive.Snapshot().front().intervals.size(), 1);

	now += 2s;
	archive.Stop("one");
	archive.Stop("one");
	BOOST_CHECK(!archive.Job(first.jobToken)->active);
	BOOST_CHECK(archive.Recording(first.token)->intervals.at(0).end == now);
	now += 6s;
	archive.SetJobMode(first.jobToken, true, [](const auto&, const auto&) { return true; });
	BOOST_REQUIRE_EQUAL(archive.Recording(first.token)->intervals.size(), 2);
	BOOST_CHECK(archive.Recording(first.token)->intervals.back().start == now);
	now += 1s;
	archive.Start(Source("removed"));
	archive.Suspend();

	now += 15s;
	RecordingArchive restarted(fixture.path.string(), clock);
	restarted.Resume([](const auto& channel, const auto&) { return channel == "one"; });
	const auto resumed = restarted.Recording(first.token);
	BOOST_REQUIRE(resumed);
	BOOST_CHECK_EQUAL(resumed->jobToken, first.jobToken);
	BOOST_REQUIRE_EQUAL(resumed->intervals.size(), 3);
	BOOST_CHECK(resumed->intervals.back().start == now);
	BOOST_CHECK(resumed->intervals[1].end == now - 15s);
	const auto entries = restarted.Snapshot();
	BOOST_REQUIRE_EQUAL(entries.size(), 2);
	BOOST_CHECK_EQUAL(entries.back().source.channel, "removed");
	BOOST_CHECK(!entries.back().active);
	BOOST_CHECK(entries.back().intervals.back().end == now - 15s);
}

BOOST_AUTO_TEST_CASE(recording_archive_reads_legacy_and_empty_entries)
{
	ArchiveFile fixture;
	auto now = RecordingArchive::Time{1s};
	const auto clock = [&] { return now; };
	std::string token, job;
	{
		RecordingArchive archive(fixture.path.string(), clock);
		const auto created = archive.Start(Source("channel"));
		token = created.token;
		job = created.jobToken;
		now += 3s;
		archive.Stop("channel");
		archive.Start(Source("channel"));
		now += 2s;
		archive.Stop("channel");
		archive.Start(Source("channel"));
	}

	RecordingArchive::Tree document;
	boost::property_tree::read_json(fixture.path.string(), document);
	auto& saved = document.get_child("recordings.channel");
	saved.erase("template");
	saved.erase("modeHistory");
	boost::property_tree::write_json(fixture.path.string(), document);

	RecordingArchive archive(fixture.path.string(), clock);
	auto view = archive.Read();
	BOOST_REQUIRE_EQUAL(view.entries.size(), 1);
	const auto& loaded = view.entries.front();
	BOOST_CHECK_EQUAL(loaded.token, token);
	BOOST_CHECK_EQUAL(loaded.jobToken, job);
	BOOST_CHECK_EQUAL(loaded.source.profile, "channel-profile");
	BOOST_CHECK_EQUAL(osrv::RecordingTracks(loaded.source).front(), "Video");
	BOOST_CHECK(loaded.recordingTemplate.kind == RecordingArchive::Template::Kind::Continuous);
	BOOST_CHECK(loaded.modeHistory.empty());
	const auto spans = view.Coverage(loaded);
	BOOST_REQUIRE_EQUAL(spans.size(), 1);
	BOOST_CHECK(spans.front().Contains(RecordingArchive::Time{1s}));
	BOOST_CHECK(spans.front().Contains(RecordingArchive::Time{4s}));
	BOOST_CHECK(!spans.front().Contains(now));
	BOOST_CHECK(!spans.front().open);

	archive.Stop("channel");
	boost::property_tree::read_json(fixture.path.string(), document);
	document.get_child("recordings.channel.intervals").clear();
	boost::property_tree::write_json(fixture.path.string(), document);
	RecordingArchive empty(fixture.path.string(), clock);
	view = empty.Read();
	BOOST_REQUIRE_EQUAL(view.entries.size(), 1);
	BOOST_CHECK_EQUAL(view.entries.front().jobToken, job);
	BOOST_CHECK_EQUAL(view.entries.front().token, token);
	BOOST_CHECK(view.Coverage(view.entries.front()).empty());
	BOOST_REQUIRE_EQUAL(view.entries.front().modeHistory.size(), 1);
	BOOST_CHECK(!view.entries.front().modeHistory.front().active);
	BOOST_CHECK(view.entries.front().modeHistory.front().time == now);
}

BOOST_AUTO_TEST_CASE(recording_archive_replaces_only_the_selected_window_and_channels)
{
	ArchiveFile fixture;
	const auto at = [](auto offset) { return RecordingArchive::Time{offset}; };
	const auto now = at(200s);
	const auto clock = [&] { return now; };
	RecordingArchive archive(fixture.path.string(), clock, std::mt19937_64{42});
	const auto one = Source("one"), two = Source("two"), three = Source("three");
	archive.Fill({one, two, three}, at(0s), at(100s), {});
	const auto original = archive.Read().entries;
	const auto kind = RecordingArchive::Template::Kind::Randomized;
	archive.Fill({one, two}, at(10s), at(52s), {kind, 10s, 10s, 5s, 5s});

	RecordingArchive reloaded(fixture.path.string(), clock);
	const auto view = reloaded.Read();
	BOOST_REQUIRE_EQUAL(view.entries.size(), 3);
	for (const auto& entry : view.entries)
	{
		const auto spans = view.Coverage(entry);
		BOOST_CHECK(!entry.active);
		if (entry.source.channel == "three")
		{
			BOOST_REQUIRE_EQUAL(spans.size(), 1);
			BOOST_CHECK(spans.front().start == at(0s));
			BOOST_CHECK(spans.front().end == at(100s));
			continue;
		}
		BOOST_CHECK(entry.recordingTemplate.kind == kind);
		BOOST_REQUIRE_EQUAL(spans.size(), 4);
		BOOST_CHECK(spans[0].start == at(0s));
		BOOST_CHECK(spans[0].end == at(20s));
		BOOST_CHECK(spans[1].start == at(25s));
		BOOST_CHECK(spans[1].end == at(35s));
		BOOST_CHECK(spans[2].start == at(40s));
		BOOST_CHECK(spans[2].end == at(50s));
		BOOST_CHECK(spans[3].start == at(52s));
		BOOST_CHECK(spans[3].end == at(100s));
	}
	archive.Clear("one");
	const auto cleared = archive.Read();
	BOOST_CHECK_EQUAL(cleared.entries.front().token, original.front().token);
	BOOST_CHECK_EQUAL(cleared.entries.front().jobToken, original.front().jobToken);
	BOOST_CHECK(cleared.entries.front().recordingTemplate.kind == kind);
	BOOST_CHECK(cleared.Coverage(cleared.entries.front()).empty());
	BOOST_CHECK_EQUAL(cleared.Coverage(cleared.entries[2]).size(), 4);
}

BOOST_AUTO_TEST_CASE(recording_archive_validates_generation_and_rolls_back_save_errors)
{
	ArchiveFile fixture;
	const auto at = [](auto offset) { return RecordingArchive::Time{offset}; };
	const auto now = at(200s);
	RecordingArchive archive(fixture.path.string(), [&] { return now; }, std::mt19937_64{42});
	const auto one = Source("one"), two = Source("two");
	const auto kind = RecordingArchive::Template::Kind::Randomized;
	const RecordingArchive::Template ranged{kind, 4s, 9s, 2s, 6s};
	archive.Fill({one}, at(0s), at(100s), ranged);
	const auto before = archive.Read();
	const auto spans = before.Coverage(before.entries.front());
	BOOST_REQUIRE_GT(spans.size(), 2);
	BOOST_CHECK(spans.front().start == at(0s));
	auto previousEnd = spans.front().start;
	for (const auto& span : spans)
	{
		BOOST_CHECK(span.end <= at(100s));
		BOOST_CHECK(span.end - span.start >= 4s && span.end - span.start <= 9s);
		if (previousEnd != at(0s))
			BOOST_CHECK(span.start - previousEnd >= 2s && span.start - previousEnd <= 6s);
		previousEnd = span.end;
	}
	BOOST_CHECK_THROW(archive.Fill({}, at(0s), at(100s), {}), std::invalid_argument);
	BOOST_CHECK_THROW(archive.Fill({one}, at(0s), at(3s), ranged), std::invalid_argument);
	BOOST_CHECK_THROW(archive.Fill({one}, at(0s), at(201s), {}), std::invalid_argument);
	BOOST_CHECK_THROW(archive.Fill({one}, at(100s), at(100s), {}), std::invalid_argument);
	BOOST_CHECK_THROW(archive.Fill({one}, at(0s), at(100s), {kind, 5s, 1s, 1s, 1s}), std::invalid_argument);
	BOOST_CHECK_THROW(archive.Fill({one, one}, at(0s), at(100s), {}), std::invalid_argument);
	auto unbound = one;
	unbound.profile = "wrong-profile";
	BOOST_CHECK_THROW(archive.Fill({two, unbound}, at(0s), at(100s), {}), std::invalid_argument);
	std::filesystem::remove(fixture.path);
	std::filesystem::create_directory(fixture.path);
	BOOST_CHECK_THROW(archive.Fill({one, two}, at(0s), at(100s), {}), std::runtime_error);
	BOOST_CHECK_THROW(archive.Clear("one"), std::runtime_error);
	const auto after = archive.Read();
	BOOST_REQUIRE_EQUAL(after.entries.size(), 1);
	BOOST_CHECK_EQUAL(after.Coverage(after.entries.front()).size(), spans.size());
	BOOST_CHECK_EQUAL(after.entries.front().token, before.entries.front().token);
}

BOOST_AUTO_TEST_CASE(recording_archive_active_cycles_follow_replaced_phase_boundaries)
{
	ArchiveFile fixture;
	const auto at = [](auto offset) { return RecordingArchive::Time{offset}; };
	auto now = at(100s);
	auto steady = RecordingArchive::Steady::time_point{100s};
	const auto advance = [&](auto elapsed) { now += elapsed; steady += elapsed; };
	RecordingArchive archive(fixture.path.string(), [&] { return now; }, std::mt19937_64{42}, [&] { return steady; });
	const auto source = Source("one");
	const auto kind = RecordingArchive::Template::Kind::Randomized;
	const RecordingArchive::Template fixed{kind, 10s, 10s, 5s, 5s};
	const auto available = [](const auto&, const auto&) { return true; };
	archive.Fill({source}, at(0s), at(10s), fixed);
	const auto item = archive.Start(source);
	advance(11s);
	auto view = archive.Read();
	BOOST_REQUIRE_EQUAL(view.entries.size(), 1);
	BOOST_CHECK(view.entries.front().active);
	BOOST_REQUIRE_EQUAL(view.Coverage(view.entries.front()).size(), 2);
	BOOST_CHECK(view.Coverage(view.entries.front()).back().end == at(110s));
	archive.SetJobMode(item.jobToken, true, available);
	BOOST_CHECK_EQUAL(archive.Job(item.jobToken)->modeHistory.size(), 1);
	archive.SetJobMode(item.jobToken, false, available);
	archive.SetJobMode(item.jobToken, false, available);
	advance(5s);
	BOOST_CHECK(!archive.Job(item.jobToken)->active);
	BOOST_CHECK_EQUAL(archive.Job(item.jobToken)->intervals.size(), 2);
	BOOST_CHECK_EQUAL(archive.Job(item.jobToken)->modeHistory.size(), 2);

	archive.SetJobMode(item.jobToken, true, available);
	advance(2s);
	archive.Fill({source}, at(1s), at(3s), {});
	advance(11s);
	view = archive.Read();
	BOOST_CHECK(view.Coverage(view.entries.front()).back().start == at(116s));
	BOOST_CHECK(view.Coverage(view.entries.front()).back().open);
	archive.Fill({source}, at(0s), at(10s), fixed);
	advance(7s);
	archive.Clear("one");
	advance(5s);
	view = archive.Read();
	BOOST_REQUIRE_EQUAL(view.Coverage(view.entries.front()).size(), 1);
	BOOST_CHECK(view.Coverage(view.entries.front()).front().start == at(136s));
	BOOST_CHECK(view.Coverage(view.entries.front()).front().open);
	advance(12s);
	view = archive.Read();
	BOOST_REQUIRE_EQUAL(view.Coverage(view.entries.front()).size(), 2);
	BOOST_CHECK(view.Coverage(view.entries.front()).back().start == at(151s));
	archive.Stop("one");
	advance(20s);
	BOOST_CHECK(archive.Job(item.jobToken)->intervals.back().end == at(153s));
	BOOST_CHECK(!archive.Job(item.jobToken)->active);
}

BOOST_AUTO_TEST_CASE(recording_archive_retries_phase_writes_and_recovers_durable_coverage)
{
	ArchiveFile fixture;
	const auto at = [](auto offset) { return RecordingArchive::Time{offset}; };
	auto now = at(100s);
	auto steady = RecordingArchive::Steady::time_point{100s};
	const auto advance = [&](auto elapsed) { now += elapsed; steady += elapsed; };
	const auto clock = [&] { return now; };
	const auto monotonic = [&] { return steady; };
	const auto available = [](const auto&, const auto&) { return true; };
	std::vector<std::string> errors;
	RecordingArchive archive(fixture.path.string(), clock, std::mt19937_64{42}, monotonic,
							[&](const auto& error) { errors.push_back(error); });
	const auto source = Source("one");
	const auto kind = RecordingArchive::Template::Kind::Randomized;
	archive.Fill({source}, at(0s), at(10s), {kind, 10s, 10s, 5s, 5s});
	const auto entry = archive.Start(source);
	archive.Fill({Source("idle")}, at(1s), at(2s), {});

	ArchiveFile backup;
	std::filesystem::rename(fixture.path, backup.path);
	std::filesystem::create_directory(fixture.path);
	advance(16s);
	auto view = archive.Read();
	BOOST_REQUIRE_EQUAL(errors.size(), 1);
	BOOST_REQUIRE_EQUAL(view.Coverage(view.entries.back()).size(), 2);
	BOOST_CHECK(view.Coverage(view.entries.back()).back().end == at(110s));
	BOOST_CHECK_EQUAL(archive.Job(entry.jobToken)->intervals.size(), 2);
	std::filesystem::remove(fixture.path);
	std::filesystem::rename(backup.path, fixture.path);
	BOOST_CHECK_EQUAL(archive.Job(entry.jobToken)->intervals.size(), 2);
	advance(1s);
	BOOST_REQUIRE_EQUAL(archive.Job(entry.jobToken)->intervals.size(), 3);

	advance(3s);
	RecordingArchive restarted(fixture.path.string(), clock, std::mt19937_64{42}, monotonic);
	restarted.Resume(available);
	advance(3s);
	view = restarted.Read();
	BOOST_CHECK(!view.entries.front().active);
	BOOST_CHECK(view.Coverage(view.entries.front()).front().end == at(2s));
	auto spans = view.Coverage(view.entries.back());
	BOOST_REQUIRE_EQUAL(spans.size(), 3);
	BOOST_CHECK(spans[1].end == at(110s));
	BOOST_CHECK(spans[2].start == at(120s));
	restarted.Suspend();
	advance(7s);
	RecordingArchive absent(fixture.path.string(), clock, std::mt19937_64{42}, monotonic);
	absent.Resume([](const auto&, const auto&) { return false; });
	view = absent.Read();
	BOOST_CHECK(!view.entries.back().active);
	BOOST_CHECK(view.Coverage(view.entries.back()).back().end == at(123s));
}
