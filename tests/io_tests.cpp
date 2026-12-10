// Loading and saving signals: every file format, partial loading of big raw files, SigMF, and the
// errors for files that can't be read.

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "helpers.hpp"
#include "core/signal_io.hpp"

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;
using namespace sig;

namespace {

	// Largest difference between two signals' samples (they must have the same shape).
	float worst_difference(const Signal& a, const Signal& b) {
		float worst = 0.0f;
		for (std::size_t c = 0; c < a.channels.size(); ++c) {
			for (std::size_t i = 0; i < a.frames(); ++i) {
				worst = std::max(worst, std::abs(a.channels[c][i] - b.channels[c][i]));
			}
		}
		return worst;
	}

	void write_bytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
		std::ofstream out(path, std::ios::binary);
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	void write_text(const std::filesystem::path& path, const std::string& text) {
		std::ofstream(path) << text;
	}

	void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
		out.push_back(static_cast<std::uint8_t>(v & 0xFF));
		out.push_back(static_cast<std::uint8_t>(v >> 8));
	}
	void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
		append_u16(out, static_cast<std::uint16_t>(v & 0xFFFF));
		append_u16(out, static_cast<std::uint16_t>(v >> 16));
	}
	void append_tag(std::vector<std::uint8_t>& out, const char* tag) {
		out.insert(out.end(), tag, tag + 4);
	}

	// A WAV file as other programs write it: 16-bit PCM, with an extra chunk before the data.
	std::vector<std::uint8_t> pcm16_wav(
		std::uint32_t                    rate,
		std::uint16_t                    channels,
		const std::vector<std::int16_t>& samples
	) {
		std::vector<std::uint8_t> out;
		append_tag(out, "RIFF");
		append_u32(out, static_cast<std::uint32_t>(4 + 24 + 12 + 8 + samples.size() * 2));
		append_tag(out, "WAVE");
		append_tag(out, "fmt ");
		append_u32(out, 16);
		append_u16(out, 1); // PCM
		append_u16(out, channels);
		append_u32(out, rate);
		append_u32(out, rate * channels * 2);
		append_u16(out, static_cast<std::uint16_t>(channels * 2));
		append_u16(out, 16);
		append_tag(out, "LIST"); // metadata the reader has to skip
		append_u32(out, 4);
		append_tag(out, "INFO");
		append_tag(out, "data");
		append_u32(out, static_cast<std::uint32_t>(samples.size() * 2));
		for (const std::int16_t s : samples) {
			append_u16(out, static_cast<std::uint16_t>(s));
		}
		return out;
	}

} // namespace

// ---- formats -----------------------------------------------------------------------------------------

TEST_CASE("Formats are recognised by their extension", "[io]") {
	CHECK(io::format_from_extension("a.wav") == io::Format::Wav);
	CHECK(io::format_from_extension("A.WAV") == io::Format::Wav); // any case
	CHECK(io::format_from_extension("capture.cfile") == io::Format::CF32);
	CHECK(io::format_from_extension("rtl.cu8") == io::Format::CU8);
	CHECK_FALSE(io::format_from_extension("notes.txt"));
	CHECK_FALSE(io::format_from_extension("no_extension"));

	const auto extensions = io::all_extensions();
	CHECK(std::ranges::find(extensions, ".cs16") != extensions.end());
	CHECK(std::ranges::find(extensions, ".cfile") != extensions.end());

	CHECK(io::frame_bytes(io::Format::CF32) == 8); // I and Q, 4 bytes each
	CHECK(io::frame_bytes(io::Format::CU8) == 2);
	CHECK(io::info(io::Format::Wav).self_describing);
	CHECK_FALSE(io::info(io::Format::CS8).self_describing);
}

TEST_CASE("Every format loads back what was saved, as precisely as it can hold", "[io]") {
	const auto [format, iq, tolerance] = GENERATE(
		table<io::Format, bool, float>({
			{ io::Format::Wav, false, 0.0f },
			{ io::Format::Wav, true, 0.0f },
			{ io::Format::CF32, true, 0.0f },
			{ io::Format::F32, false, 0.0f },
			{ io::Format::CS16, true, 0.5f / 32'768 }, // integer formats: within half a step
			{ io::Format::CS8, true, 0.5f / 128 },
			{ io::Format::CU8, true, 0.5f / 127.5f },
		})
	);
	const test::ScratchDir dir;
	const Signal           original = test::tone(1234, 20'000, 0.1f, iq, 0.9f);
	const auto             path = dir / ("signal" + std::string(io::info(format).extension));

	REQUIRE(io::save(original, path, format));
	const auto loaded = io::load(path, { .format = format, .sample_rate = 20'000 });
	CAPTURE(io::info(format).name, iq);
	REQUIRE(loaded);
	CHECK(loaded->sample_rate == 20'000);
	REQUIRE(loaded->is_iq() == iq);
	REQUIRE(loaded->frames() == original.frames());
	CHECK(worst_difference(*loaded, original) <= tolerance + 1e-6f);
	CHECK(loaded->name == path.filename().string());
}

TEST_CASE("A real signal saved as I/Q gets a silent Q", "[io]") {
	const test::ScratchDir dir;
	REQUIRE(io::save(test::tone(100, 1000, 0.5f), dir / "real.cf32", io::Format::CF32));
	const auto loaded = io::load(dir / "real.cf32", { .format = io::Format::CF32, .sample_rate = 1000 });
	REQUIRE(loaded);
	CHECK(loaded->is_iq());
	CHECK(std::ranges::all_of(loaded->channels[1], [](float q) { return q == 0.0f; }));
}

TEST_CASE("Integer formats clip what is beyond full scale", "[io]") {
	const test::ScratchDir dir;
	const Signal           loud = test::signal(1000, { { 2.0f, -3.0f }, { 0.5f, 1.5f } });
	REQUIRE(io::save(loud, dir / "loud.cs16", io::Format::CS16));
	const auto loaded = io::load(dir / "loud.cs16", { .format = io::Format::CS16, .sample_rate = 1000 });
	REQUIRE(loaded);
	CHECK_THAT(loaded->channels[0][0], WithinAbs(1.0, 1e-4));
	CHECK_THAT(loaded->channels[0][1], WithinAbs(-1.0, 1e-4));
	CHECK_THAT(loaded->channels[1][1], WithinAbs(1.0, 1e-4));
}

TEST_CASE("Saving refuses what a format can't hold", "[io]") {
	const test::ScratchDir dir;
	CHECK_FALSE(io::save(test::tone(100, 1000, 0.1f, true), dir / "iq.f32", io::Format::F32)); // f32 is real only
	const Signal empty = test::signal(1000, { {} });
	CHECK_FALSE(io::save(empty, dir / "empty.wav", io::Format::Wav));
}

// ---- partial loading ---------------------------------------------------------------------------------

TEST_CASE("Raw files can be loaded a piece at a time", "[io]") {
	const test::ScratchDir dir;
	// A ramp: sample i holds i / 10000, so the loaded piece shows where it came from.
	Signal ramp = test::signal(1000, { std::vector<float>(10'000), std::vector<float>(10'000) });
	for (std::size_t i = 0; i < 10'000; ++i) {
		ramp.channels[0][i] = static_cast<float>(i) / 10'000.0f;
	}
	REQUIRE(io::save(ramp, dir / "ramp.cf32", io::Format::CF32));

	const auto piece = io::load(
		dir / "ramp.cf32",
		{ .format = io::Format::CF32,
	      .sample_rate = 1000,
	      .center_hz = 100e6,
	      .start_seconds = 2.0,
	      .max_seconds = 1.5 }
	);
	REQUIRE(piece);
	CHECK(piece->frames() == 1500);
	CHECK_THAT(piece->channels[0].front(), WithinAbs(0.2, 1e-6)); // sample 2000
	CHECK(piece->center_hz == 100e6);
	CHECK_THAT(piece->description, ContainsSubstring("from 2 s"));

	SECTION("a piece reaching past the end is cut short") {
		const auto tail = io::load(
			dir / "ramp.cf32",
			{ .format = io::Format::CF32, .sample_rate = 1000, .start_seconds = 9.5, .max_seconds = 5 }
		);
		REQUIRE(tail);
		CHECK(tail->frames() == 500);
	}
	SECTION("a piece starting past the end is an error") {
		CHECK_FALSE(
			io::load(dir / "ramp.cf32", { .format = io::Format::CF32, .sample_rate = 1000, .start_seconds = 20 })
		);
	}
}

// ---- WAV from other programs, and broken files -------------------------------------------------------

TEST_CASE("16-bit PCM WAV files load, skipping chunks they don't need", "[io][wav]") {
	const test::ScratchDir dir;
	write_bytes(dir / "pcm.wav", pcm16_wav(8000, 2, { 16'384, -16'384, 32'767, 0 }));
	const auto loaded = io::load(dir / "pcm.wav", { .format = io::Format::Wav, .sample_rate = 1 }); // rate ignored
	REQUIRE(loaded);
	CHECK(loaded->sample_rate == 8000);
	CHECK(loaded->is_iq()); // stereo = I/Q
	REQUIRE(loaded->frames() == 2);
	CHECK_THAT(loaded->channels[0][0], WithinAbs(0.5, 1e-4));
	CHECK_THAT(loaded->channels[1][0], WithinAbs(-0.5, 1e-4));
	CHECK_THAT(loaded->channels[0][1], WithinAbs(1.0, 1e-4));
}

TEST_CASE("Files that can't be read give a reason", "[io][wav]") {
	const test::ScratchDir dir;

	SECTION("missing file") {
		CHECK_FALSE(io::load(dir / "nope.wav", { .format = io::Format::Wav }));
	}
	SECTION("not a WAV file") {
		write_text(dir / "text.wav", "just some text, not audio");
		const auto loaded = io::load(dir / "text.wav", { .format = io::Format::Wav });
		REQUIRE_FALSE(loaded);
		CHECK_THAT(loaded.error(), ContainsSubstring("RIFF"));
	}
	SECTION("three channels") {
		write_bytes(dir / "three.wav", pcm16_wav(8000, 3, { 1, 2, 3 }));
		const auto loaded = io::load(dir / "three.wav", { .format = io::Format::Wav });
		REQUIRE_FALSE(loaded);
		CHECK_THAT(loaded.error(), ContainsSubstring("3 channels"));
	}
	SECTION("an empty raw file") {
		write_bytes(dir / "empty.cu8", {});
		CHECK_FALSE(io::load(dir / "empty.cu8", { .format = io::Format::CU8, .sample_rate = 1000 }));
	}
	SECTION("a raw file without a sample rate") {
		write_bytes(dir / "raw.cu8", { 1, 2, 3, 4 });
		CHECK_FALSE(io::load(dir / "raw.cu8", { .format = io::Format::CU8, .sample_rate = 0 }));
	}
}

// ---- SigMF -------------------------------------------------------------------------------------------

TEST_CASE("SigMF metadata gives the format, rate and frequency", "[io][sigmf]") {
	const test::ScratchDir dir;
	CHECK(io::is_sigmf("x.sigmf-meta"));
	CHECK(io::is_sigmf("x.sigmf-data"));
	CHECK_FALSE(io::is_sigmf("x.cf32"));

	write_text(
		dir / "rec.sigmf-meta",
		R"({
  "global": {
    "core:datatype": "ci16_le",
    "core:sample_rate": 2400000,
    "core:description": "FM band",
    "core:version": "1.0.0"
  },
  "captures": [ { "core:sample_start": 0, "core:frequency": 98.5e6 } ]
})"
	);
	REQUIRE(io::save(test::tone(1000, 2.4e6f, 0.001f, true, 0.5f), dir / "rec.sigmf-data", io::Format::CS16));

	// Either file of the pair can be opened.
	const auto info = io::read_sigmf(dir / "rec.sigmf-data");
	REQUIRE(info);
	CHECK(info->format == io::Format::CS16);
	CHECK(info->sample_rate == 2.4e6f);
	CHECK(info->center_hz == 98.5e6);
	CHECK(info->description == "FM band");
	CHECK(info->data == dir / "rec.sigmf-data");

	// What the viewer then does with it.
	const auto loaded = io::load(
		info->data,
		{ .format = info->format, .sample_rate = info->sample_rate, .center_hz = info->center_hz }
	);
	REQUIRE(loaded);
	CHECK(loaded->is_iq());
	CHECK(loaded->center_hz == 98.5e6);
}

TEST_CASE("SigMF files that can't be used give a reason", "[io][sigmf]") {
	const test::ScratchDir dir;

	SECTION("no .sigmf-meta next to the data") {
		const auto info = io::read_sigmf(dir / "alone.sigmf-data");
		REQUIRE_FALSE(info);
		CHECK_THAT(info.error(), ContainsSubstring(".sigmf-meta"));
	}
	SECTION("an unsupported sample type") {
		write_text(dir / "a.sigmf-meta", R"({"global":{"core:datatype":"cf64_le","core:sample_rate":1000}})");
		const auto info = io::read_sigmf(dir / "a.sigmf-meta");
		REQUIRE_FALSE(info);
		CHECK_THAT(info.error(), ContainsSubstring("cf64_le"));
	}
	SECTION("no sample rate") {
		write_text(dir / "b.sigmf-meta", R"({"global":{"core:datatype":"cf32_le"}})");
		CHECK_FALSE(io::read_sigmf(dir / "b.sigmf-meta"));
	}
}
