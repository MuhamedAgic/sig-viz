// The FFT, windows, spectra and the measurements made on them; levels and alignment.

#include <cmath>
#include <complex>
#include <random>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "helpers.hpp"
#include "core/analysis.hpp"
#include "core/fft.hpp"
#include "core/generator.hpp"

using Catch::Matchers::WithinAbs;
using namespace sig;
using test::spectrum_of;
using test::tone;

// ---- FFT and windows ---------------------------------------------------------------------------------

TEST_CASE("inverse(forward(x)) gives x back, for any length", "[fft]") {
	const std::size_t               size = GENERATE(8, 100, 1024, 4097); // powers of two and awkward lengths
	std::mt19937                    rng{ 7 };
	std::normal_distribution<float> value;
	std::vector<fft::Complex>       x(size);
	for (auto& z : x) {
		z = { value(rng), value(rng) };
	}
	auto y = x;
	fft::forward(y);
	fft::inverse(y);
	float worst = 0.0f;
	for (std::size_t i = 0; i < size; ++i) {
		worst = std::max(worst, std::abs(y[i] - x[i]));
	}
	CAPTURE(size);
	CHECK(worst < 1e-4f);
}

TEST_CASE("The FFT keeps the energy (Parseval) and finds a single frequency", "[fft]") {
	constexpr std::size_t     size = 256;
	std::vector<fft::Complex> x(size);
	double                    energy = 0.0;
	for (std::size_t n = 0; n < size; ++n) {
		x[n] = std::polar(1.0f, static_cast<float>(tau * 5.0 * static_cast<double>(n) / size)); // 5 turns
		energy += std::norm(x[n]);
	}
	fft::forward(x);
	double spectrum_energy = 0.0;
	for (const auto& z : x) {
		spectrum_energy += std::norm(z);
	}
	CHECK_THAT(spectrum_energy / size, WithinAbs(energy, 1e-2));
	CHECK_THAT(std::abs(x[5]), WithinAbs(static_cast<double>(size), 1e-2)); // all of it in bin 5
	CHECK(std::abs(x[6]) < 1e-2f);
}

TEST_CASE("Windows fade in and out, and are symmetric", "[fft]") {
	const auto window = GENERATE(fft::Window::Hann, fft::Window::Blackman, fft::Window::FlatTop);
	const auto w = fft::make_window(window, 1024);
	CAPTURE(fft::name(window));
	CHECK(std::abs(w.front()) < 1e-3f);                 // starts (almost) at 0: no jump at the edges
	CHECK_THAT(w[512], WithinAbs(1.0, 1e-3));           // full height in the middle
	CHECK_THAT(w[100], WithinAbs(w[1024 - 100], 1e-6)); // symmetric around the middle
	CHECK(fft::lobe_half_width(window) >= fft::lobe_half_width(fft::Window::Rectangular));
}

TEST_CASE("Spectra have the right bins for real and I/Q signals", "[fft]") {
	fft::Analyzer analyzer(1024, fft::Window::Hann);
	const Signal  real = tone(1000);
	const Signal  iq = tone(1000, 48'000, 1, true);
	CHECK(analyzer.bins(real) == 513); // 0 .. half the sample rate
	CHECK(analyzer.bins(iq) == 1024);  // -half .. +half
	const auto sp = analyzer.average(iq, 0, iq.frames());
	CHECK_THAT(sp.first_hz, WithinAbs(-24'000.0, 1e-9));
	CHECK_THAT(sp.bin_hz, WithinAbs(48'000.0 / 1024, 1e-9));
}

// ---- spectrum measurements ---------------------------------------------------------------------------

TEST_CASE("A full-scale real tone peaks at its frequency and 0 dBFS", "[spectrum]") {
	const auto peak = analysis::strongest(spectrum_of(tone(1000), 4096, fft::Window::FlatTop), 4);
	REQUIRE(peak);
	CHECK_THAT(peak->hz, WithinAbs(1000, 2));
	CHECK_THAT(peak->db, WithinAbs(0, 0.1));
}

TEST_CASE("An I/Q tone at a negative frequency is found there", "[spectrum]") {
	const auto peak = analysis::strongest(spectrum_of(tone(-2000, 48'000, 1, true, 0.5f), 4096, fft::Window::FlatTop));
	REQUIRE(peak);
	CHECK_THAT(peak->hz, WithinAbs(-2000, 2));
	CHECK_THAT(peak->db, WithinAbs(-6.02, 0.1)); // amplitude 0.5
}

TEST_CASE("SNR of a tone with 30 dB of noise reads 30 dB", "[spectrum]") {
	generator::Settings g;
	g.frequency = 1000;
	g.amplitude = 1;
	g.add_noise = true;
	g.snr_db = 30;
	const auto q = analysis::tone_quality(
		spectrum_of(*generator::synthesize(g), 4096, fft::Window::Hann),
		false,
		fft::lobe_half_width(fft::Window::Hann)
	);
	REQUIRE(q);
	CHECK_THAT(q->snr_db, WithinAbs(30, 1));
}

TEST_CASE("THD of a square wave (harmonics 3..9) is about -7.4 dB", "[spectrum]") {
	generator::Settings g;
	g.frequency = 1000;
	g.waveform = generator::Waveform::Square;
	const auto q =
		analysis::tone_quality(spectrum_of(*generator::synthesize(g), 8192, fft::Window::Blackman), false, 3);
	REQUIRE(q);
	REQUIRE(q->thd_db);
	CHECK_THAT(*q->thd_db, WithinAbs(-7.36, 0.3));
}

TEST_CASE("A clean sine has a high SNR with every window", "[spectrum]") {
	const auto [window, limit] = GENERATE(
		table<fft::Window, double>({
			{ fft::Window::Hann, 50.0 },
			{ fft::Window::Blackman, 70.0 },
			{ fft::Window::FlatTop, 85.0 },
		})
	);
	const auto q = analysis::tone_quality(
		spectrum_of(tone(440, 44'100, 2, false, 0.8f), 4096, window, 0, 4096),
		false,
		fft::lobe_half_width(window)
	);
	CAPTURE(fft::name(window));
	REQUIRE(q);
	CHECK(q->snr_db > limit);
}

// ---- levels ------------------------------------------------------------------------------------------

TEST_CASE("Levels of a sine: RMS 0.707, crest factor 3 dB, no DC", "[levels]") {
	const auto s = tone(1000);
	const auto l = analysis::levels(s, 0, s.frames());
	CHECK_THAT(l.rms, WithinAbs(0.7071, 0.001));
	CHECK_THAT(l.crest_db(), WithinAbs(3.01, 0.05));
	CHECK_THAT(l.dc, WithinAbs(0.0, 1e-3));
}

TEST_CASE("Levels measure DC and count clipped samples", "[levels]") {
	const Signal offset = test::signal(100, { std::vector<float>(100, 0.25f) });
	CHECK_THAT(analysis::levels(offset, 0, 100).dc, WithinAbs(0.25, 1e-6));

	Signal clipped = tone(100);
	for (float& v : clipped.channels[0]) {
		v = std::clamp(v * 2.0f, -1.0f, 1.0f);
	}
	CHECK(analysis::levels(clipped, 0, clipped.frames()).clipped > 1000);
	CHECK(analysis::levels(tone(100, 48'000, 1, false, 0.5f), 0, 48'000).clipped == 0);
}

TEST_CASE("Levels of an empty range are zero", "[levels]") {
	const auto s = tone(1000);
	const auto l = analysis::levels(s, 500, 500);
	CHECK(l.rms == 0.0);
	CHECK(l.peak == 0.0);
	CHECK(l.crest_db() == 0.0);
}

// ---- alignment ---------------------------------------------------------------------------------------

TEST_CASE("best_lag and similarity find a delayed copy", "[alignment]") {
	generator::Settings g;
	g.source = generator::Source::Noise;
	g.seconds = 0.5;
	const Signal a = *generator::synthesize(g);
	Signal       delayed = a;
	for (auto& channel : delayed.channels) {
		channel.insert(channel.begin(), 123, 0.0f);
	}

	CHECK(analysis::best_lag(delayed, a) == 123);
	CHECK(analysis::best_lag(a, delayed) == -123);

	const auto same = analysis::similarity(delayed, a, 123);
	CHECK(same.correlation > 0.9999);
	CHECK(same.rms_difference < 1e-6);

	Signal inverted = a;
	for (auto& channel : inverted.channels) {
		for (float& v : channel) {
			v = -v;
		}
	}
	CHECK(analysis::similarity(a, inverted, 0).correlation < -0.9999);
}
