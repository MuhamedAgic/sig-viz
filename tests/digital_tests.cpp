// Digital data: symbols and bits, line coding, sync words, carrier and timing recovery, burst finding
// and modulation identification.

#include <cmath>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "helpers.hpp"
#include "core/detect.hpp"
#include "core/digital.hpp"
#include "core/generator.hpp"
#include "core/transforms.hpp"

using Catch::Matchers::WithinAbs;
using namespace sig;
using test::repeated;

namespace {

	generator::Settings digital_settings(digital::Scheme scheme) {
		generator::Settings g;
		g.source = generator::Source::Digital;
		g.scheme = scheme;
		g.iq = true;
		g.frequency = 0; // baseband
		return g;
	}

} // namespace

// ---- bits and symbols --------------------------------------------------------------------------------

TEST_CASE("Bits are parsed from text, ignoring everything but 0 and 1", "[digital]") {
	CHECK(digital::parse_bits("10 1,1x0") == std::vector<bool>{ true, false, true, true, false });
	CHECK(digital::parse_bits("none").empty());
}

TEST_CASE("Ideal symbols", "[digital]") {
	CHECK(digital::symbol(digital::Scheme::BPSK, false) == std::complex<double>{ 1.0, 0.0 });
	CHECK(digital::symbol(digital::Scheme::BPSK, true) == std::complex<double>{ -1.0, 0.0 });
	CHECK(digital::symbol(digital::Scheme::OOK, false) == std::complex<double>{ 0.0, 0.0 });
	const auto q = digital::symbol(digital::Scheme::QPSK, true, false);
	CHECK_THAT(std::abs(q), WithinAbs(1.0, 1e-12)); // QPSK symbols all have unit size
	CHECK(q.real() < 0.0);
	CHECK(q.imag() > 0.0);
}

TEST_CASE("Bits become hex, text and bytes", "[digital]") {
	CHECK(digital::to_hex("0100100001101001") == "48 69");
	CHECK(digital::to_text("0100100001101001") == "Hi");
	CHECK(digital::to_bytes("11111111") == std::vector<unsigned char>{ 0xFF });
	CHECK(digital::invert("1100") == "0011");
}

TEST_CASE("Every scheme decodes its own generated signal", "[digital]") {
	const auto scheme = GENERATE(from_range(digital::all_schemes));
	auto       g = digital_settings(scheme);
	g.symbol_rate = 100;
	g.seconds = 0.32f;
	const Signal      s = *generator::synthesize(g);
	const std::string bits = digital::decode_signal(s, scheme, { 100, 0.5 }, 0, s.duration());
	CAPTURE(digital::name(scheme), bits);
	REQUIRE_FALSE(bits.empty());
	CHECK(bits == repeated(g.bits, bits.size()));
}

TEST_CASE("The eye diagram has the traces asked for", "[digital]") {
	const Signal s = *generator::synthesize(digital_settings(digital::Scheme::BPSK));
	CHECK(digital::eye_traces(s, 0, { 100, 0.5 }, 0, 1, 50, 64).size() == 50 * 64);
}

// ---- line coding and sync words ----------------------------------------------------------------------

TEST_CASE("Manchester coding", "[line_coding]") {
	const std::string data = "1011001110001011";
	const std::string chips = digital::manchester_encode(data);
	CHECK(chips.size() == 32);
	CHECK(chips.substr(0, 4) == "1001"); // 1 -> 10, 0 -> 01

	SECTION("decodes back") {
		const auto decoded = digital::manchester_decode(chips);
		CHECK(decoded.bits == data);
		CHECK(decoded.errors == 0);
	}
	SECTION("finds the pair boundary when it starts half a bit late") {
		CHECK(digital::manchester_decode("0" + chips).bits.starts_with(data.substr(0, 15)));
	}
	SECTION("counts invalid pairs (11 or 00)") {
		std::string broken = chips;
		broken[1] = broken[0]; // first pair "11"
		CHECK(digital::manchester_decode(broken).errors >= 1);
	}
}

TEST_CASE("Sync words are found, also inverted and with errors", "[sync]") {
	SECTION("exact") {
		const auto found = digital::find_sync("0000111010110011100", "10110011");
		REQUIRE(found.size() == 1);
		CHECK(found[0].position == 8);
		CHECK_FALSE(found[0].inverted);
		CHECK(found[0].errors == 0);
	}
	SECTION("inverted: BPSK can lock 180 degrees off") {
		const auto found = digital::find_sync("0000111001001100011", "10110011");
		REQUIRE(found.size() == 1);
		CHECK(found[0].inverted);
	}
	SECTION("one wrong bit, found only when errors are allowed") {
		const std::string bits = "0000000010110111000000";
		CHECK(digital::find_sync(bits, "10110011").empty());
		const auto found = digital::find_sync(bits, "10110011", 1);
		REQUIRE(found.size() == 1);
		CHECK(found[0].position == 8);
		CHECK(found[0].errors == 1);
	}
}

// ---- receivers ---------------------------------------------------------------------------------------

TEST_CASE("Carrier recovery measures and removes a 37 Hz offset (QPSK)", "[recovery]") {
	auto g = digital_settings(digital::Scheme::QPSK);
	g.frequency = 37;
	g.symbol_rate = 1000;
	g.seconds = 1;
	g.bits = "0100100001101001"; // "Hi"
	const Signal s = *generator::synthesize(g);

	const auto r = digital::recover(s, digital::Scheme::QPSK, 1000, 0.0, s.duration());
	CHECK_THAT(r.frequency_offset_hz, WithinAbs(37, 3));

	// After locking, the symbols sit on the diagonals (|I| = |Q|).
	std::size_t on_diagonal = 0;
	const auto  second_half = r.symbols.size() / 2;
	for (std::size_t i = second_half; i < r.symbols.size(); ++i) {
		const auto z = r.symbols[i];
		on_diagonal += std::abs(std::abs(z.real()) - std::abs(z.imag())) <= 0.15 * std::abs(z);
	}
	CHECK(on_diagonal > r.symbols.size() * 0.45);
}

TEST_CASE("FSK decodes through the frequency over time", "[recovery]") {
	auto g = digital_settings(digital::Scheme::FSK);
	g.symbol_rate = 100;
	g.fsk_deviation = 500;
	g.seconds = 1;
	g.bits = "0100100001101001";
	const Signal      fsk = *generator::synthesize(g);
	const std::string bits = digital::decode_signal(fsk, digital::Scheme::FSK, { 100, 0.5 }, 0, fsk.duration());
	REQUIRE(bits.size() > 90);
	CHECK(bits.substr(2, 80) == repeated(g.bits + g.bits, 82).substr(2, 80));
}

// ---- detection ---------------------------------------------------------------------------------------

TEST_CASE("The burst finder finds two bursts at the right times", "[detect]") {
	Signal s = test::tone(1000, 48'000, 2);
	for (std::size_t i = 0; i < s.frames(); ++i) {
		const double t = static_cast<double>(i) / 48'000;
		if (!((t > 0.2 && t < 0.5) || (t > 1.2 && t < 1.3))) {
			s.channels[0][i] *= 0.001f; // -60 dB between the bursts
		}
	}
	const auto bursts = analysis::find_bursts(s, 20.0);
	REQUIRE(bursts.size() == 2);
	CHECK_THAT(bursts[0].begin, WithinAbs(0.2, 0.01));
	CHECK_THAT(bursts[0].end, WithinAbs(0.5, 0.01));
	CHECK_THAT(bursts[1].begin, WithinAbs(1.2, 0.01));
	CHECK_THAT(bursts[1].end, WithinAbs(1.3, 0.01));
}

TEST_CASE("Identification (What is this?) names the scheme and symbol rate", "[detect]") {
	const auto scheme = GENERATE(from_range(digital::all_schemes));
	auto       g = digital_settings(scheme);
	g.symbol_rate = 1200;
	g.seconds = 1;
	g.bits = "1011001110001011000101";
	const auto guess = analysis::identify(*generator::synthesize(g), 0, 48'000);
	CAPTURE(digital::name(scheme), digital::name(guess.scheme), guess.symbol_rate);
	CHECK(guess.digital);
	CHECK(guess.scheme == scheme);
	CHECK_THAT(guess.symbol_rate, WithinAbs(1200, 25));
}

TEST_CASE("Identification (What is this?) finds BPSK in noise on a 1200 Hz carrier", "[detect]") {
	auto g = digital_settings(digital::Scheme::BPSK);
	g.frequency = 1200;
	g.symbol_rate = 300;
	g.sample_rate = 24'000;
	g.seconds = 1;
	g.bits = "1011001110001011000101";
	g.add_noise = true;
	g.snr_db = 14;
	const auto guess = analysis::identify(*generator::synthesize(g), 0, 24'000);
	CHECK(guess.scheme == digital::Scheme::BPSK);
	CHECK_THAT(guess.symbol_rate, WithinAbs(300, 10));
	CHECK_THAT(guess.center_hz, WithinAbs(1200, 5));
}

// The Guide's "message from space" puzzle, solved the way a user would: identify, shift to 0 Hz,
// receive with carrier and timing recovery, find the sync word, read the bytes.
TEST_CASE("The 'message from space' puzzle decodes to RADIO", "[detect][puzzle]") {
	std::string bits = "10101010101010101010101011001011"; // preamble + sync word 11001011
	for (const char c : std::string_view("RADIO")) {
		for (int b = 7; b >= 0; --b) {
			bits += (c >> b) & 1 ? '1' : '0';
		}
	}
	bits += "0000000000000000";
	auto g = digital_settings(digital::Scheme::BPSK);
	g.frequency = 1200;
	g.symbol_rate = 300;
	g.sample_rate = 24'000;
	g.seconds = 3;
	g.bits = bits;
	g.add_noise = true;
	g.snr_db = 14;
	const Signal s = *generator::synthesize(g);

	const auto        id = analysis::identify(s, 0, 24'000);
	const Signal      baseband = *transform::shift_frequency(s, -id.center_hz);
	const auto        r = digital::recover(baseband, id.scheme, std::round(id.symbol_rate), 0, baseband.duration());
	const std::string decoded = digital::decode(id.scheme, r.symbols);

	bool found = false;
	for (const auto& m : digital::find_sync(decoded, "11001011")) {
		std::string payload = decoded.substr(m.position + 8, 40);
		if (m.inverted) {
			payload = digital::invert(payload);
		}
		found = found || digital::to_text(payload) == "RADIO";
	}
	CHECK(found);
}
