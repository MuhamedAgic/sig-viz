#pragma once

// Small helpers shared by the tests: test signals with a known answer, and a scratch folder.

#include <cstddef>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "core/analysis.hpp"
#include "core/fft.hpp"
#include "core/generator.hpp"
#include "core/signal.hpp"

namespace test {

	// A sine (or I/Q tone) of `hz`, the classic signal with a known answer for every measurement.
	[[nodiscard]] inline sig::Signal tone(
		double hz,
		float  rate = 48'000.0f,
		float  seconds = 1.0f,
		bool   iq = false,
		float  amplitude = 1.0f
	) {
		sig::generator::Settings s;
		s.frequency = static_cast<float>(hz);
		s.sample_rate = rate;
		s.seconds = seconds;
		s.iq = iq;
		s.amplitude = amplitude;
		return *sig::generator::synthesize(s);
	}

	// A signal from samples: one channel is real, two are I/Q.
	[[nodiscard]] inline sig::Signal signal(float rate, std::vector<std::vector<float>> channels) {
		sig::Signal s;
		s.sample_rate = rate;
		s.layout = channels.size() == 2 ? sig::Layout::IQ : sig::Layout::Real;
		s.channels = std::move(channels);
		return s;
	}

	// Averaged spectrum of frames [begin, end) (end 0 = to the end of the signal).
	[[nodiscard]] inline sig::fft::Spectrum spectrum_of(
		const sig::Signal& s,
		std::size_t        size,
		sig::fft::Window   window,
		std::size_t        begin = 0,
		std::size_t        end = 0
	) {
		return sig::fft::Analyzer(size, window).average(s, begin, end ? end : s.frames());
	}

	// Level of the frequency nearest to `hz` in a spectrum, in dBFS.
	[[nodiscard]] inline double db_at(const sig::fft::Spectrum& spectrum, double hz) {
		const auto bin = static_cast<std::size_t>(std::lround((hz - spectrum.first_hz) / spectrum.bin_hz));
		return sig::to_db(spectrum.power.at(bin));
	}

	// RMS without the first and last `margin` samples, where filters ramp up and down.
	[[nodiscard]] inline double rms(const sig::Signal& s, std::size_t margin = 1000) {
		return sig::analysis::levels(s, margin, s.frames() - margin).rms;
	}

	// What the generator sends: `pattern` repeated to `count` bits.
	[[nodiscard]] inline std::string repeated(const std::string& pattern, std::size_t count) {
		std::string out;
		while (out.size() < count) {
			out += pattern;
		}
		out.resize(count);
		return out;
	}

	// A folder of its own in the system's temp folder, deleted again with everything in it.
	class ScratchDir {
	public:
		ScratchDir() {
			std::random_device random;
			path_ = std::filesystem::temp_directory_path() / ("sig-viz-tests-" + std::to_string(random()));
			std::filesystem::create_directories(path_);
		}
		~ScratchDir() {
			std::error_code ignored;
			std::filesystem::remove_all(path_, ignored);
		}
		ScratchDir(const ScratchDir&) = delete;
		ScratchDir& operator=(const ScratchDir&) = delete;

		[[nodiscard]] std::filesystem::path operator/(const std::string& name) const {
			return path_ / name;
		}

	private:
		std::filesystem::path path_;
	};

} // namespace test
