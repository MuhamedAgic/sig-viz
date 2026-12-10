// Transforms (filters, rate and frequency changes, demodulation, editing) and recipes.

#include <cmath>
#include <memory>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "helpers.hpp"
#include "core/analysis.hpp"
#include "core/generator.hpp"
#include "core/recipe.hpp"
#include "core/transforms.hpp"

using Catch::Matchers::WithinAbs;
using namespace sig;
using test::rms;
using test::spectrum_of;
using test::tone;

// ---- filters -----------------------------------------------------------------------------------------

TEST_CASE("Filters keep the frequencies they should and remove the others", "[filter]") {
	using enum transform::FilterType;
	const transform::FilterSpec low{ LowPass, 0, 1500, 101 };
	const transform::FilterSpec high{ HighPass, 2000, 0, 101 };
	const transform::FilterSpec band{ BandPass, 500, 2000, 301 };
	const transform::FilterSpec stop{ BandStop, 500, 2000, 401 };

	CHECK_THAT(rms(*transform::filter(tone(500), low)), WithinAbs(0.7071, 0.01));
	CHECK(rms(*transform::filter(tone(5000), low)) < 0.001);
	CHECK(rms(*transform::filter(tone(500), high)) < 0.001);
	CHECK_THAT(rms(*transform::filter(tone(5000), high)), WithinAbs(0.7071, 0.01));
	CHECK_THAT(rms(*transform::filter(tone(1000), band)), WithinAbs(0.7071, 0.02));
	CHECK(rms(*transform::filter(tone(1000), stop)) < 0.01);
	CHECK_THAT(rms(*transform::filter(tone(3000), stop)), WithinAbs(0.7071, 0.02));
}

TEST_CASE("Filter designs are odd-length and symmetric (no delay)", "[filter]") {
	const int  asked = GENERATE(3, 100, 101, 801);
	const auto taps = transform::design_filter({ transform::FilterType::BandPass, 300, 3000, asked }, 48'000);
	CAPTURE(asked);
	REQUIRE(taps.size() % 2 == 1);
	for (std::size_t i = 0; i < taps.size() / 2; ++i) {
		CHECK_THAT(taps[i], WithinAbs(taps[taps.size() - 1 - i], 1e-7));
	}
	CHECK(transform::taps_for(100, 48'000) % 2 == 1);
}

TEST_CASE("Long filters through the FFT give the same answer as the direct sum", "[filter]") {
	const Signal                noise = *transform::add_noise(tone(300, 48'000, 0.3f), 0, 7);
	const transform::FilterSpec sharp{ transform::FilterType::BandPass, 1000, 3000, 801 };
	const Signal                fast = *transform::filter(noise, sharp);
	const Signal                slow = *transform::filter_direct(noise, sharp);
	REQUIRE(fast.frames() == slow.frames());
	float worst = 0.0f;
	for (std::size_t i = 0; i < fast.frames(); ++i) {
		worst = std::max(worst, std::abs(fast.channels[0][i] - slow.channels[0][i]));
	}
	CHECK(worst < 1e-4f);
}

TEST_CASE("An I/Q band-pass tells +5 kHz from -5 kHz", "[filter]") {
	const Signal mix =
		*transform::combine(tone(5000, 48'000, 1, true), tone(-5000, 48'000, 1, true), transform::Combine::Add);
	const auto sp = spectrum_of(*transform::band_pass(mix, 4000, 6000), 4096, fft::Window::Blackman);
	CHECK(test::db_at(sp, 5000) > -1);
	CHECK(test::db_at(sp, -5000) < -60);
}

// ---- rate and frequency ------------------------------------------------------------------------------

TEST_CASE("Resampling keeps what fits and removes what would alias", "[resample]") {
	SECTION("48k -> 8k keeps a 1 kHz tone") {
		const Signal down = *transform::resample(tone(1000), 8000);
		const auto   peak = analysis::strongest(spectrum_of(down, 1024, fft::Window::FlatTop), 4);
		CHECK(down.frames() == 8000);
		CHECK(down.sample_rate == 8000);
		CHECK_THAT(peak->hz, WithinAbs(1000, 1));
		CHECK_THAT(peak->db, WithinAbs(0, 0.2));
	}
	SECTION("48k -> 8k removes 6 kHz instead of folding it down to 2 kHz") {
		CHECK(rms(*transform::resample(tone(6000), 8000), 100) < 0.01);
	}
	SECTION("8k -> 48k keeps 1 kHz") {
		const auto peak = analysis::strongest(
			spectrum_of(*transform::resample(tone(1000, 8000), 48'000), 4096, fft::Window::FlatTop),
			4
		);
		CHECK_THAT(peak->hz, WithinAbs(1000, 2));
		CHECK_THAT(peak->db, WithinAbs(0, 0.2));
	}
	SECTION("a rate of 0 is refused") {
		CHECK_FALSE(transform::resample(tone(1000), 0).has_value());
	}
}

TEST_CASE("to_iq (Hilbert) keeps only the positive frequency", "[iq]") {
	const Signal z = *transform::to_iq(tone(1000));
	const auto   sp = spectrum_of(z, 4096, fft::Window::Blackman);
	REQUIRE(z.is_iq());
	CHECK_THAT(analysis::strongest(sp)->hz, WithinAbs(1000, 1));
	CHECK(test::db_at(sp, -1000) < -80);

	const Signal back = *transform::to_real(z);
	CHECK_FALSE(back.is_iq());
	CHECK_THAT(rms(back), WithinAbs(0.7071, 0.01));
}

TEST_CASE("Frequency shifts move the tone and the centre frequency", "[iq]") {
	const Signal shifted = *transform::shift_frequency(tone(1000, 48'000, 1, true), 500);
	CHECK_THAT(analysis::strongest(spectrum_of(shifted, 4096, fft::Window::Blackman))->hz, WithinAbs(1500, 1));
	CHECK(shifted.center_hz == -500.0);                          // the dial reading stays the same
	CHECK(transform::shift_frequency(tone(1000), 100)->is_iq()); // a shifted real signal is no longer real
}

TEST_CASE("extract_band moves one band to 0 Hz at a fitting rate", "[iq]") {
	const Signal mix = *transform::combine(tone(3000), tone(9000), transform::Combine::Add);
	const Signal band = *transform::extract_band(mix, 0.0, 1.0, 2500, 3500);
	const auto   peak = analysis::strongest(spectrum_of(band, 1024, fft::Window::FlatTop));
	CHECK(band.is_iq());
	CHECK(band.sample_rate < 5000);
	CHECK_THAT(peak->hz, WithinAbs(0, 5));
	CHECK(band.center_hz == 3000.0);
}

// ---- demodulation ------------------------------------------------------------------------------------

TEST_CASE("AM and FM demodulation recover a 20 Hz message", "[demodulate]") {
	generator::Settings g;
	g.frequency = 2000;
	g.message_hz = 20;

	SECTION("AM") {
		g.modulation = generator::Modulation::AM;
		const Signal am = *transform::am_demodulate(*generator::synthesize(g));
		CHECK_THAT(analysis::strongest(spectrum_of(am, 16384, fft::Window::Hann), 1)->hz, WithinAbs(20, 1));
	}
	SECTION("FM") {
		g.modulation = generator::Modulation::FM;
		g.fm_deviation = 300;
		const Signal fm = *transform::fm_demodulate(*generator::synthesize(g));
		CHECK_THAT(analysis::strongest(spectrum_of(fm, 16384, fft::Window::Hann), 1)->hz, WithinAbs(20, 1));
	}
}

TEST_CASE("A sweep reaches the right frequency at the right time", "[generator]") {
	generator::Settings g;
	g.modulation = generator::Modulation::Sweep;
	g.frequency = 100;
	g.sweep_to = 4000;
	g.seconds = 5;
	const Signal sweep = *generator::synthesize(g);
	const auto   peak = analysis::strongest(spectrum_of(sweep, 4096, fft::Window::Hann, 235'200, 237'600), 4);
	CHECK_THAT(peak->hz, WithinAbs(3941, 15)); // at 4.92 s
}

// ---- level and editing -------------------------------------------------------------------------------

TEST_CASE("Gain, normalise and remove DC change the level as promised", "[edit]") {
	CHECK_THAT(rms(*transform::gain(tone(1000), -6.0206f)), WithinAbs(0.7071 / 2, 1e-3)); // -6 dB = half
	const Signal normal = *transform::normalize(*transform::gain(tone(100), -20));
	CHECK_THAT(analysis::levels(normal, 0, normal.frames()).peak, WithinAbs(1, 1e-4));

	Signal offset = tone(1000);
	for (float& v : offset.channels[0]) {
		v = v * 0.5f + 0.3f;
	}
	const Signal centred = *transform::remove_dc(offset);
	CHECK_THAT(analysis::levels(centred, 0, centred.frames()).dc, WithinAbs(0.0, 1e-4));
}

TEST_CASE("Adding noise gives the SNR asked for", "[edit]") {
	const Signal noisy = *transform::add_noise(tone(1000), 10, 3);
	const Signal noise = *transform::combine(noisy, tone(1000), transform::Combine::Subtract);
	const double signal_power = 0.5; // full-scale sine
	const double noise_power = std::pow(rms(noise, 0), 2);
	CHECK_THAT(10 * std::log10(signal_power / noise_power), WithinAbs(10, 0.2));
	CHECK(transform::add_noise(tone(1000), 10, 3)->channels == noisy.channels); // same seed, same noise
}

TEST_CASE("Silent signals are refused where a level means nothing", "[edit]") {
	const Signal silence = test::signal(1000, { std::vector<float>(1000, 0.0f) });
	CHECK_FALSE(transform::normalize(silence).has_value());
	CHECK_FALSE(transform::add_noise(silence, 10, 1).has_value());
}

TEST_CASE("Trim keeps the part asked for", "[edit]") {
	CHECK(transform::trim(tone(1000), 0.25, 0.75)->frames() == 24'000);
	CHECK(transform::trim(tone(1000), -5, 0.5)->frames() == 24'000); // clamped to the signal
	CHECK_FALSE(transform::trim(tone(1000), 0.5, 0.5).has_value());
	CHECK_FALSE(transform::trim(tone(1000), 0.7, 0.2).has_value());
}

TEST_CASE("Combine adds, subtracts and multiplies sample by sample", "[edit]") {
	const Signal zero = *transform::combine(tone(1000), tone(1000), transform::Combine::Subtract);
	CHECK(analysis::levels(zero, 0, zero.frames()).peak == 0);

	const Signal twice = *transform::combine(tone(1000), tone(1000), transform::Combine::Add);
	CHECK_THAT(analysis::levels(twice, 0, twice.frames()).peak, WithinAbs(2.0, 1e-3));

	// sin^2 = (1 - cos 2x) / 2: multiplying a tone by itself gives DC + double the frequency.
	const Signal squared = *transform::combine(tone(1000), tone(1000), transform::Combine::Multiply);
	CHECK_THAT(analysis::levels(squared, 0, squared.frames()).dc, WithinAbs(0.5, 1e-3));

	CHECK_FALSE(transform::combine(tone(1000), tone(1000, 8000), transform::Combine::Add).has_value());
}

// ---- recipes -----------------------------------------------------------------------------------------

TEST_CASE("Every recipe step survives the text form", "[recipe]") {
	const recipe::Op op = GENERATE(from_range(recipe::all_ops));
	recipe::Step     step;
	step.op = op;
	step.gain_db = -3.5f;
	step.snr_db = 12.5f;
	step.seed = 9;
	step.filter = { transform::FilterType::BandStop, 300, 3400, 201 };
	step.shift_hz = 1250;
	step.new_rate = 16'000;
	step.trim_begin = 0.25;
	step.trim_end = 0.75;
	step.combine = transform::Combine::Multiply;
	step.other_name = "Noisy sine";

	const std::vector<recipe::Step> steps{ step };
	const auto                      back = recipe::from_text(recipe::to_text(steps));
	CAPTURE(recipe::to_text(step));
	REQUIRE(back);
	REQUIRE(back->size() == 1);
	CHECK(back->front().op == op);
	CHECK(recipe::to_text(back->front()) == recipe::to_text(step)); // the settings that op uses are kept
}

TEST_CASE("Recipe text: comments and blank lines are skipped, mistakes reported", "[recipe]") {
	const auto steps = recipe::from_text("# a comment\n\ngain -6\n   \nnormalize\n");
	REQUIRE(steps);
	CHECK(steps->size() == 2);

	using Catch::Matchers::ContainsSubstring;
	const auto broken = recipe::from_text("gain -6\nfilter sideways 1 2 3\n");
	REQUIRE_FALSE(broken);
	CHECK_THAT(broken.error(), ContainsSubstring("Line 2"));
	CHECK_FALSE(recipe::from_text("gain loud").has_value());
	CHECK_FALSE(recipe::from_text("# nothing but a comment").has_value());
}

TEST_CASE("Running a recipe applies every step and names the result", "[recipe]") {
	std::vector<recipe::Step> steps(3);
	steps[0].op = recipe::Op::Filter;
	steps[0].filter = { transform::FilterType::BandPass, 300, 3400, 201 };
	steps[1].op = recipe::Op::Gain;
	steps[1].gain_db = -3.5f;
	steps[2].op = recipe::Op::Normalize;

	Signal input = tone(1000);
	input.name = "tone";
	const Signal made = *recipe::run(input, steps);
	CHECK_THAT(analysis::levels(made, 0, made.frames()).peak, WithinAbs(1, 1e-4));
	CHECK(made.name.starts_with("tone | "));
	CHECK(made.name.ends_with("| normalised"));
}

TEST_CASE("A Combine step without its signal B fails with a clear message", "[recipe]") {
	recipe::Step step;
	step.op = recipe::Op::Combine;
	step.other_name = "missing";
	const auto result = recipe::run(tone(1000), std::vector{ step });
	REQUIRE_FALSE(result);
	CHECK_THAT(result.error(), Catch::Matchers::ContainsSubstring("missing"));

	step.other = std::make_shared<const Signal>(tone(1000));
	CHECK(recipe::run(tone(1000), std::vector{ step }).has_value());
}
