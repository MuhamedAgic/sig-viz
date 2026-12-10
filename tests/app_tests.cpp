// The parts of the app that need no window: playback, the shared workspace, the signal library and
// session files.

#include <cmath>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "helpers.hpp"
#include "app/library.hpp"
#include "app/session.hpp"
#include "app/workspace.hpp"

using Catch::Matchers::WithinAbs;

namespace {

	sig::Signal named_tone(const std::string& name, double hz = 440) {
		sig::Signal s = test::tone(hz, 8000, 0.5f);
		s.name = name;
		return s;
	}

} // namespace

// ---- playback ----------------------------------------------------------------------------------------

TEST_CASE("The playhead moves with real time, at the playback speed", "[playback]") {
	Playback p{ .playing = true };
	p.advance(0.25, 10.0, { 0.0, 10.0 });
	CHECK_THAT(p.position, WithinAbs(0.25, 1e-12));

	p.speed = 2.0f;
	p.advance(0.25, 10.0, { 0.0, 10.0 });
	CHECK_THAT(p.position, WithinAbs(0.75, 1e-12));

	SECTION("paused or scrubbing: it holds still") {
		p.playing = false;
		p.advance(1.0, 10.0, { 0.0, 10.0 });
		CHECK_THAT(p.position, WithinAbs(0.75, 1e-12));
		p.playing = true;
		p.scrubbing = true;
		p.advance(1.0, 10.0, { 0.0, 10.0 });
		CHECK_THAT(p.position, WithinAbs(0.75, 1e-12));
	}
}

TEST_CASE("Playback wraps inside the loop range, or stops at the end", "[playback]") {
	SECTION("looping a selection") {
		Playback p{ .position = 1.9, .playing = true, .loop = true };
		p.advance(0.3, 10.0, { 1.0, 2.0 });
		CHECK_THAT(p.position, WithinAbs(1.2, 1e-9));
		CHECK(p.playing);
	}
	SECTION("not looping: stops at the end") {
		Playback p{ .position = 9.9, .playing = true, .loop = false };
		p.advance(0.5, 10.0, { 0.0, 10.0 });
		CHECK(p.position == 10.0);
		CHECK_FALSE(p.playing);
	}
	SECTION("play at the end starts again from the beginning") {
		Playback p{ .position = 10.0 };
		p.toggle(10.0);
		CHECK(p.playing);
		CHECK(p.position == 0.0);
	}
}

// ---- workspace ---------------------------------------------------------------------------------------

TEST_CASE("The workspace starts with the examples, the first one shown", "[workspace]") {
	const Workspace ws;
	REQUIRE(ws.library.tracks().size() >= 12);
	CHECK(ws.current == ws.library.tracks().front());
	CHECK(ws.current->built_in());
}

TEST_CASE("Showing another signal resets the playhead and marks", "[workspace]") {
	Workspace ws;
	ws.playback.position = 0.3;
	ws.selection = TimeRange{ 0.1, 0.2 };
	ws.cursors[0] = 0.15;
	ws.audition = Audition{ ws.current, ws.current, "test" };

	ws.add_and_select(named_tone("new"));
	CHECK(ws.current->name() == "new");
	CHECK_FALSE(ws.current->built_in());
	CHECK(ws.playback.position == 0.0);
	CHECK_FALSE(ws.selection);
	CHECK_FALSE(ws.cursors[0]);
	CHECK_FALSE(ws.audition);
}

TEST_CASE("The part to analyse: the selection, or a stretch around the playhead", "[workspace]") {
	Workspace ws;
	ws.add_and_select(named_tone("half a second")); // 0.5 s long

	ws.playback.position = 0.25;
	CHECK_THAT(ws.focus(0.1).begin, WithinAbs(0.2, 1e-9));
	CHECK_THAT(ws.focus(0.1).end, WithinAbs(0.3, 1e-9));

	ws.playback.position = 0.01; // near the start: slid inwards, never before 0
	CHECK(ws.focus(0.1).begin == 0.0);
	CHECK_THAT(ws.focus(0.1).length(), WithinAbs(0.1, 1e-9));

	ws.playback.position = 0.49; // near the end: never past it
	CHECK_THAT(ws.focus(0.1).end, WithinAbs(0.5, 1e-6));

	CHECK_THAT(ws.focus(5.0).length(), WithinAbs(0.5, 1e-6)); // longer than the signal: all of it

	ws.selection = TimeRange{ 0.1, 0.15 };
	CHECK(ws.focus(0.1).begin == 0.1); // a selection wins
	CHECK(ws.loop_range().end == 0.15);
	ws.selection.reset();
	CHECK_THAT(ws.loop_range().end, WithinAbs(0.5, 1e-6));
}

TEST_CASE("An audition ends when the signal it belongs to is no longer shown", "[workspace]") {
	Workspace ws;
	ws.audition = Audition{ ws.current, make_track(named_tone("band")), "only the band" };
	ws.end_frame();
	CHECK(ws.audition); // still the same signal

	ws.current = ws.library.tracks()[1];
	ws.end_frame();
	CHECK_FALSE(ws.audition);
}

TEST_CASE("Hover and window requests last exactly one frame", "[workspace]") {
	Workspace ws;
	ws.next_hover.seconds = 1.5;
	ws.show_window = "Spectrum";
	ws.end_frame();
	CHECK(ws.hover.seconds == 1.5); // what windows wrote this frame is read next frame
	CHECK_FALSE(ws.next_hover.seconds);
	CHECK(ws.show_window == nullptr);
	ws.end_frame();
	CHECK_FALSE(ws.hover.seconds);
}

TEST_CASE("A live update replaces its track without disturbing the view", "[workspace]") {
	Workspace      ws;
	const TrackPtr first = make_track(named_tone("Live"), false, {}, 7);
	ws.select(ws.library.add(first));
	ws.playback.position = 0.2;
	ws.selection = TimeRange{ 0.1, 0.3 };

	const TrackPtr update = make_track(named_tone("Live", 880), false, {}, 7);
	ws.update_live(first, update);
	CHECK(ws.current == update);
	CHECK(ws.playback.position == 0.2); // unlike select(), the marks stay
	CHECK(ws.selection);
	CHECK(same_source(first, update)); // windows keep their zoom and markers
	CHECK_FALSE(same_source(first, make_track(named_tone("other"))));
}

// ---- library -----------------------------------------------------------------------------------------

TEST_CASE("Library: add, find, replace in place, remove", "[library]") {
	Library        library;
	const TrackPtr a = library.add(named_tone("a"));
	const TrackPtr b = library.add(named_tone("b"));
	CHECK(library.find("b") == b);
	CHECK(library.find("nope") == nullptr);

	const TrackPtr b2 = make_track(named_tone("b2"));
	library.replace(b, b2);
	REQUIRE(library.tracks().size() == 2);
	CHECK(library.tracks()[1] == b2); // same place

	library.remove(a);
	CHECK(library.tracks().size() == 1);
	CHECK(a->name() == "a"); // still alive for whoever holds it
}

TEST_CASE("A track knows its peak and where it came from", "[library]") {
	sig::Signal s = named_tone("quiet");
	for (float& v : s.channels[0]) {
		v *= 0.25f;
	}
	const TrackPtr parent = make_track(std::move(s));
	CHECK_THAT(parent->peak(), WithinAbs(0.25, 1e-3));
	CHECK(parent->peaks().size() == 1);
	CHECK(&parent->origin() == parent.get());

	const TrackPtr child = make_track(named_tone("child"), false, Lineage{ .parent = parent, .steps = {} });
	const TrackPtr grandchild = make_track(named_tone("grandchild"), false, Lineage{ .parent = child, .steps = {} });
	CHECK(&grandchild->origin() == parent.get());

	// A recipe step can hold the signal without copying it, keeping the track alive.
	const auto shared = Track::shared_signal(child);
	CHECK(shared.get() == &child->signal());
	CHECK(shared.use_count() == child.use_count());
}

// ---- sessions ----------------------------------------------------------------------------------------

TEST_CASE("A session saves and restores signals, the shown one, the playhead and the marks", "[session]") {
	const test::ScratchDir dir;
	const auto             file = dir / "work.sigviz";

	Workspace   saved;
	sig::Signal radio = named_tone("Radio\twith a tab"); // tabs would break the file's columns
	radio.center_hz = 100.1e6;
	radio.description = "line one\nline two";
	saved.library.add(std::move(radio));
	saved.add_and_select(named_tone("shown"));
	saved.playback.position = 0.123;
	saved.selection = TimeRange{ 0.1, 0.2 };
	saved.cursors[1] = 0.4;
	REQUIRE(session::save(saved, file));
	CHECK(std::filesystem::exists(dir / "work_signals" / "001.wav"));

	Workspace  loaded;
	const auto examples = loaded.library.tracks().size();
	REQUIRE(session::load(loaded, file));
	REQUIRE(loaded.library.tracks().size() == examples + 2); // the examples are not saved twice
	CHECK(loaded.current->name() == "shown");
	CHECK(loaded.playback.position == 0.123);
	REQUIRE(loaded.selection);
	CHECK(loaded.selection->begin == 0.1);
	CHECK(loaded.selection->end == 0.2);
	CHECK_FALSE(loaded.cursors[0]);
	CHECK(loaded.cursors[1] == 0.4);

	const TrackPtr radio_back = loaded.library.find("Radio with a tab");
	REQUIRE(radio_back);
	CHECK(radio_back->signal().center_hz == 100.1e6);
	CHECK(radio_back->signal().description == "line one line two");
	CHECK(radio_back->signal().frames() == 4000);
}

TEST_CASE("Loading something that is not a session is refused", "[session]") {
	const test::ScratchDir dir;
	std::ofstream(dir / "other.sigviz") << "not a session\n";
	Workspace ws;
	CHECK_FALSE(session::load(ws, dir / "other.sigviz"));
	CHECK_FALSE(session::load(ws, dir / "missing.sigviz"));
}
