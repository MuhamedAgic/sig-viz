// The building blocks: the Signal type, number formatting, the peak index the viewer draws with,
// the generator and the built-in examples.

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "helpers.hpp"
#include "core/examples.hpp"
#include "core/generator.hpp"
#include "core/peak_index.hpp"
#include "core/signal.hpp"
#include "core/units.hpp"

using Catch::Matchers::WithinAbs;
using namespace sig;

TEST_CASE("Numbers are formatted with a fitting unit", "[units]") {
	CHECK(format_hz(440) == "440 Hz");
	CHECK(format_hz(1500) == "1.5 kHz");
	CHECK(format_hz(-2'400'000) == "-2.4 MHz");
	CHECK(format_seconds(2.5) == "2.5 s");
	CHECK(format_seconds(0.02) == "20 ms");
	CHECK(format_seconds(0.000'05) == "50 us");
	CHECK(format_seconds(0.0) == "0 s");
}

TEST_CASE("to_db turns power ratios into decibels", "[units]") {
	CHECK_THAT(to_db(1.0), WithinAbs(0.0, 1e-12));
	CHECK_THAT(to_db(0.5), WithinAbs(-3.0103, 1e-4));
	CHECK_THAT(to_db(100.0), WithinAbs(20.0, 1e-12));
	CHECK(std::isfinite(to_db(0.0))); // silence is very quiet, not -infinity
}

TEST_CASE("A Signal knows its size, duration and kind", "[signal]") {
	const Signal real = test::signal(1000.0f, { { 0.1f, 0.2f, 0.3f, 0.4f } });
	CHECK(real.frames() == 4);
	CHECK_THAT(real.duration(), WithinAbs(0.004, 1e-9));
	CHECK_FALSE(real.is_iq());
	CHECK(real.complex_at(2) == std::complex<float>{ 0.3f, 0.0f });

	const Signal iq = test::signal(1000.0f, { { 1.0f, 2.0f }, { 3.0f, 4.0f } });
	CHECK(iq.is_iq());
	CHECK(iq.complex_at(1) == std::complex<float>{ 2.0f, 4.0f });
	CHECK(channel_label(Layout::IQ, 1) == "Q");
	CHECK(channel_label(Layout::Real, 0).empty());
}

TEST_CASE("generate() evaluates a formula at every sample time", "[signal]") {
	SECTION("a real formula gives a real signal") {
		const Signal s = generate("ramp", "", 100.0f, 0.5f, 0.1f, [](double t) { return t; });
		REQUIRE(s.frames() == 50);
		CHECK_FALSE(s.is_iq());
		CHECK_THAT(s.channels[0][10], WithinAbs(0.1, 1e-6));
	}
	SECTION("a complex formula gives an I/Q signal") {
		const Signal s = generate("turn", "", 8.0f, 1.0f, 0.1f, [](double t) {
			return std::polar(1.0, 2.0 * std::numbers::pi * t); // one turn per second
		});
		REQUIRE(s.is_iq());
		CHECK_THAT(s.channels[0][2], WithinAbs(0.0, 1e-6)); // a quarter turn: I = 0, Q = 1
		CHECK_THAT(s.channels[1][2], WithinAbs(1.0, 1e-6));
	}
}

// ---- peak index ------------------------------------------------------------------------------------

namespace {

	MinMax brute_force(const std::vector<float>& samples, std::size_t begin, std::size_t end) {
		MinMax result;
		for (std::size_t i = begin; i < std::min(end, samples.size()); ++i) {
			result.add(samples[i]);
		}
		return result;
	}

} // namespace

TEST_CASE("PeakIndex gives the same extremes as reading every sample", "[peak_index]") {
	std::mt19937                          rng{ 42 };
	std::uniform_real_distribution<float> value{ -1.0f, 1.0f };
	std::vector<float>                    samples(10'000);
	for (float& v : samples) {
		v = value(rng);
	}
	const PeakIndex index{ samples };
	constexpr auto  block = PeakIndex::block_size;

	// Ranges inside one block, across one boundary, spanning many blocks, at both ends.
	const auto [begin, end] = GENERATE_COPY(
		table<std::size_t, std::size_t>({
			{ 0, 10 },
			{ 5, block - 1 },
			{ block - 3, block + 3 },
			{ block, 2 * block },
			{ 17, 9'000 },
			{ 0, 10'000 },
			{ 9'990, 20'000 }, // end past the samples: clamped
		})
	);
	const MinMax expected = brute_force(samples, begin, end);
	const MinMax got = index.range(begin, end);
	CAPTURE(begin, end);
	CHECK(got.min == expected.min);
	CHECK(got.max == expected.max);
}

TEST_CASE("PeakIndex handles empty ranges and the whole signal", "[peak_index]") {
	const std::vector<float> samples{ 0.5f, -0.75f, 0.25f };
	const PeakIndex          index{ samples };
	CHECK(index.range(2, 2).empty());
	CHECK(index.range(3, 1).empty());
	CHECK(index.all().min == -0.75f);
	CHECK(index.all().max == 0.5f);
	CHECK(index.all().peak() == 0.75f);
	CHECK(MinMax{}.peak() == 0.0f);
}

// ---- generator -------------------------------------------------------------------------------------

TEST_CASE("Waveforms have the right shape", "[generator]") {
	using generator::Waveform;
	const double quarter = std::numbers::pi / 2.0;
	CHECK_THAT(generator::wave(Waveform::Sine, quarter), WithinAbs(1.0, 1e-12));
	CHECK(generator::wave(Waveform::Square, 0.1) == 1.0);
	CHECK(generator::wave(Waveform::Square, std::numbers::pi + 0.1) == -1.0);
	CHECK_THAT(generator::wave(Waveform::Triangle, quarter), WithinAbs(1.0, 1e-12));
	CHECK_THAT(generator::wave(Waveform::Sawtooth, 0.0), WithinAbs(-1.0, 1e-12));
	CHECK_THAT(generator::wave(Waveform::Sawtooth, std::numbers::pi), WithinAbs(0.0, 1e-12));
}

TEST_CASE("The generator makes the signal it describes", "[generator]") {
	generator::Settings s;
	s.frequency = 1000;
	s.sample_rate = 8000;
	s.seconds = 0.5f;
	s.amplitude = 0.5f;

	const Signal tone = *generator::synthesize(s);
	CHECK(tone.frames() == 4000);
	CHECK_FALSE(tone.is_iq());
	CHECK_THAT(analysis::levels(tone, 0, tone.frames()).peak, WithinAbs(0.5, 1e-3));
	CHECK(generator::describe(s) == "Sine 1 kHz");

	s.iq = true;
	s.add_noise = true;
	s.snr_db = 30;
	CHECK(generator::synthesize(s)->is_iq());
	CHECK(generator::describe(s) == "Sine 1 kHz (I/Q), SNR 30 dB");

	s = {};
	s.source = generator::Source::Digital;
	s.scheme = digital::Scheme::QPSK;
	s.symbol_rate = 1200;
	s.frequency = 0;
	s.line_code = digital::LineCode::Manchester;
	CHECK(generator::describe(s) == "QPSK 1200 baud, Manchester");
}

TEST_CASE("The generator refuses settings it can't make", "[generator]") {
	generator::Settings s;
	s.sample_rate = 0;
	CHECK_FALSE(generator::synthesize(s).has_value());

	s = {};
	s.seconds = -1;
	CHECK_FALSE(generator::synthesize(s).has_value());

	s = {};
	s.sample_rate = 10e6f;
	s.seconds = 100; // a billion samples
	CHECK_FALSE(generator::synthesize(s).has_value());

	s = {};
	s.source = generator::Source::Digital;
	s.bits = "no bits here";
	CHECK_FALSE(generator::synthesize(s).has_value());
}

TEST_CASE("Generated noise is repeatable with the same seed", "[generator]") {
	generator::Settings s;
	s.source = generator::Source::Noise;
	s.seconds = 0.1f;
	const Signal a = *generator::synthesize(s);
	const Signal b = *generator::synthesize(s);
	CHECK(a.channels == b.channels);
}

// ---- examples --------------------------------------------------------------------------------------

TEST_CASE("The built-in examples are valid signals", "[examples]") {
	const std::vector<Signal> examples = make_example_signals();
	REQUIRE(examples.size() >= 12);

	std::set<std::string> names;
	for (const Signal& s : examples) {
		CAPTURE(s.name);
		CHECK(names.insert(s.name).second); // unique: the palette and sessions find signals by name
		CHECK(s.sample_rate > 0.0f);
		CHECK(s.frames() > 0);
		CHECK(s.channels.size() == (s.is_iq() ? 2u : 1u));
		CHECK(s.default_view_seconds > 0.0f);
		for (const auto& channel : s.channels) {
			CHECK(channel.size() == s.frames());
			CHECK(std::ranges::all_of(channel, [](float v) { return std::isfinite(v) && std::abs(v) <= 1.0f; }));
		}
	}
}

TEST_CASE("The examples the Guide's lessons pick exist", "[examples]") {
	// guide_window.cpp selects these by name; renaming an example would silently break "Show me".
	const std::vector<Signal> examples = make_example_signals();
	const auto                name = GENERATE(
		"Sine 440 Hz",
		"Plucked A major chord",
		"Noisy sine",
		"IQ tone +1 kHz",
		"Square 220 Hz",
		"AM radio",
		"Chirp 100 Hz -> 4 kHz",
		"White noise"
	);
	CAPTURE(name);
	CHECK(std::ranges::any_of(examples, [&](const Signal& s) { return s.name == name; }));
}
