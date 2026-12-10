// Sound: pitch, notes, loudness, and the renderer that turns a signal into what the speakers play.

#include <algorithm>
#include <cmath>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "helpers.hpp"
#include "core/audio_analysis.hpp"
#include "core/generator.hpp"
#include "core/signal_audio.hpp"

using Catch::Matchers::WithinAbs;
using namespace sig;
using test::tone;

// ---- pitch and notes ---------------------------------------------------------------------------------

TEST_CASE("Pitch of a sine and of a square (the fundamental, not a harmonic)", "[pitch]") {
	const auto sine = analysis::pitch(tone(440, 44'100), 0, 4096);
	REQUIRE(sine);
	CHECK_THAT(sine->hz, WithinAbs(440, 1));
	CHECK(sine->clarity > 0.9);

	generator::Settings g;
	g.waveform = generator::Waveform::Square;
	g.frequency = 220;
	const auto square = analysis::pitch(*generator::synthesize(g), 0, 4096);
	REQUIRE(square);
	CHECK_THAT(square->hz, WithinAbs(220, 1));
}

TEST_CASE("Noise has no clear pitch", "[pitch]") {
	generator::Settings g;
	g.source = generator::Source::Noise;
	const auto p = analysis::pitch(*generator::synthesize(g), 0, 4096);
	CHECK((!p || p->clarity < 0.8)); // the tuner shows "no clear note" below 0.8
}

TEST_CASE("Frequencies are named as the nearest piano key", "[notes]") {
	const auto [hz, name, cents, midi] = GENERATE(
		table<double, const char*, double, int>({
			{ 440.0, "A4", 0.0, 69 },
			{ 445.0, "A4", 19.56, 69 },
			{ 261.63, "C4", 0.0, 60 },
			{ 196.0, "G3", 0.0, 55 },
			{ 27.5, "A0", 0.0, 21 },
		})
	);
	const auto note = analysis::nearest_note(hz);
	CAPTURE(hz);
	CHECK(note.name == name);
	CHECK_THAT(note.cents, WithinAbs(cents, 0.1));
	CHECK(note.midi == midi);
}

// ---- loudness ----------------------------------------------------------------------------------------

TEST_CASE("A full-scale 1 kHz sine reads -3 LUFS (EBU Tech 3341 calibration)", "[loudness]") {
	const auto l = analysis::loudness(tone(1000, 48'000, 5), 0, 5 * 48'000);
	REQUIRE(l.integrated_lufs);
	CHECK_THAT(*l.integrated_lufs, WithinAbs(-3.01, 0.1));
	CHECK(l.range_lu < 1.0); // steady: no loudness range
}

TEST_CASE("20 dB quieter is 20 LU quieter", "[loudness]") {
	const auto loud = analysis::loudness(tone(1000, 48'000, 5), 0, 5 * 48'000);
	const auto quiet = analysis::loudness(tone(1000, 48'000, 5, false, 0.1f), 0, 5 * 48'000);
	REQUIRE(loud.integrated_lufs);
	REQUIRE(quiet.integrated_lufs);
	CHECK_THAT(*loud.integrated_lufs - *quiet.integrated_lufs, WithinAbs(20.0, 0.1));
}

// ---- the playback renderer ---------------------------------------------------------------------------

namespace {

	// Renders `frames` output samples from the start of the signal.
	std::vector<float> render(const Signal& signal, audio::Params params, double out_rate, std::size_t frames) {
		audio::Renderer renderer;
		renderer.seek(signal, 0.0);
		std::vector<float> out(frames);
		renderer.render(signal, params, out_rate, out);
		return out;
	}

	// The pitch of rendered samples.
	double pitch_of(const std::vector<float>& samples, float rate) {
		const Signal s = test::signal(rate, { samples });
		const auto   p = analysis::pitch(s, 0, s.frames());
		return p ? p->hz : 0.0;
	}

} // namespace

TEST_CASE("At the same rate, the renderer plays the samples as they are", "[playback]") {
	const Signal s = tone(1000, 48'000, 0.1f, false, 0.5f);
	const auto   out = render(s, {}, 48'000, 1000);
	for (std::size_t i = 0; i < out.size(); ++i) {
		CHECK_THAT(out[i], WithinAbs(s.channels[0][i], 1e-6));
	}
}

TEST_CASE("Sample rates are converted, and speed works like a tape machine", "[playback]") {
	SECTION("an 8 kHz recording played at 48 kHz keeps its pitch") {
		CHECK_THAT(pitch_of(render(tone(440, 8000), {}, 48'000, 4096), 48'000), WithinAbs(440, 2));
	}
	SECTION("a 96 kHz recording played at 48 kHz keeps its pitch") {
		CHECK_THAT(pitch_of(render(tone(440, 96'000), {}, 48'000, 4096), 48'000), WithinAbs(440, 2));
	}
	SECTION("2x speed: an octave higher") {
		CHECK_THAT(pitch_of(render(tone(440), { .speed = 2.0 }, 48'000, 4096), 48'000), WithinAbs(880, 4));
	}
}

TEST_CASE("Playback loops over the loop range, or stops at the end", "[playback]") {
	const Signal    s = tone(100, 1000, 1.0f); // 1000 samples
	audio::Renderer renderer;
	renderer.seek(s, 0.0);
	std::vector<float> out(2500);

	SECTION("looping a range keeps the cursor inside it") {
		renderer.render(s, { .loop = true, .loop_begin = 0.2, .loop_end = 0.4 }, 1000, out);
		CHECK(renderer.cursor_seconds(s) >= 0.2);
		CHECK(renderer.cursor_seconds(s) < 0.4);
	}
	SECTION("without looping, everything after the end is silence") {
		renderer.render(s, { .loop = false }, 1000, out);
		CHECK(std::all_of(out.begin() + 1000, out.end(), [](float v) { return v == 0.0f; }));
	}
}

TEST_CASE("I/Q signals can be heard as I, Q, AM or FM", "[playback]") {
	CHECK(audio::listen_options(Layout::Real).size() == 1);
	CHECK(audio::listen_options(Layout::IQ).size() == 4);

	// A +1 kHz I/Q tone at 8 kHz: FM listening hears its frequency, a constant 1000 / 4000 of full scale.
	const Signal iq = tone(1000, 8000, 0.1f, true);
	const auto   fm = render(iq, { .listen = audio::Listen::Fm }, 8000, 400);
	for (std::size_t i = 10; i < fm.size(); ++i) {
		CHECK_THAT(fm[i], WithinAbs(0.25, 1e-3));
	}
	// AM listening hears the envelope; a constant tone has none (the DC blocker removes the carrier).
	const auto am = render(iq, { .listen = audio::Listen::Am }, 8000, 800);
	CHECK(std::abs(am.back()) < 0.05f);
}
