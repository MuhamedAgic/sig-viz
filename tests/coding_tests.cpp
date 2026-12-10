// Error correction (polar codes from AFF3CT), interleavers, bit damage, error-rate curves, and sending
// coded bits as a real signal.

#include <algorithm>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "core/coding.hpp"
#include "core/radio_link.hpp"
#include "core/transforms.hpp"

using namespace sig;
using namespace sig::coding;

namespace {

	const std::string text = "Hello from sig-viz! Polar codes repair the bits a noisy channel breaks, "
							 "and the interleaver spreads bursts of errors so that no codeword gets too many.";

	// The Error correction window's default damage: 32 confident wrong bits in a row.
	const std::vector<Damage> burst{ Damage{ .pattern = Pattern::Burst, .effect = Effect::FlipHard } };

	std::size_t count_negative(const std::vector<float>& soft) {
		return static_cast<std::size_t>(std::ranges::count_if(soft, [](float v) { return v < 0.0f; }));
	}

} // namespace

// ---- bits and settings -------------------------------------------------------------------------------

TEST_CASE("Text <-> bits, 8 per character, most significant first", "[coding]") {
	CHECK(to_string(text_to_bits("A")) == "01000001");
	CHECK(bits_to_text(text_to_bits(text)) == text);
	CHECK(bits_to_text(Bits{ 0, 0, 0, 0, 0, 0, 0, 1 }) == "."); // unprintable
	CHECK(random_bits(100, 5) == random_bits(100, 5));          // the seed makes them repeatable
	CHECK(random_bits(100, 5) != random_bits(100, 6));
}

TEST_CASE("A code's rate and how many codewords a message needs", "[coding]") {
	const CodeSpec code; // N 256, K 128, CRC 8: 120 message bits per codeword
	CHECK(code.n() == 256);
	CHECK(code.message_bits() == 120);
	CHECK(code.rate() == 120.0 / 256.0);
	CHECK(*codewords_for(code, 120) == 1);
	CHECK(*codewords_for(code, 121) == 2);
	CHECK(*codewords_for(code, 1000) == 9);
	CHECK(CodeSpec{ .enabled = false }.rate() == 1.0);
}

TEST_CASE("Impossible codes are refused with a reason", "[coding]") {
	CHECK_FALSE(codewords_for(CodeSpec{ .k = 300 }, 100));         // K > N
	CHECK_FALSE(codewords_for(CodeSpec{ .k = 8 }, 100));           // no room after the CRC
	CHECK_FALSE(codewords_for(CodeSpec{ .crc = Crc::None }, 100)); // CA-SCL needs a CRC
	CHECK_FALSE(codewords_for(CodeSpec{ .n_log2 = 30 }, 100));     // N out of range
	CHECK_FALSE(codewords_for(CodeSpec{ .decoder = Decoder::SCL, .list_size = 0 }, 100));
	CHECK_FALSE(transmit({}, {}, {}).has_value()); // an empty message
}

// ---- damage ------------------------------------------------------------------------------------------

TEST_CASE("Damage hits the bits its pattern says", "[damage]") {
	const auto clean = perfect_soft(Bits(100, 0)); // all +1
	CHECK(count_negative(clean) == 0);

	SECTION("every bit") {
		CHECK(count_negative(apply(clean, { { Damage{ .pattern = Pattern::All } } })) == 100);
	}
	SECTION("one bit every 10, from bit 3") {
		const auto every = apply(clean, { { Damage{ .pattern = Pattern::EveryNth, .every = 10, .offset = 3 } } });
		CHECK(count_negative(every) == 10);
		CHECK(every[3] < 0.0f);
		CHECK(every[13] < 0.0f);
		CHECK(every[4] > 0.0f);
	}
	SECTION("a burst of 32 from bit 50, cut off at the end") {
		const auto hit =
			apply(clean, { { Damage{ .pattern = Pattern::Burst, .burst_start = 50, .burst_length = 32 } } });
		CHECK(count_negative(hit) == 32);
		const auto cut =
			apply(clean, { { Damage{ .pattern = Pattern::Burst, .burst_start = 90, .burst_length = 32 } } });
		CHECK(count_negative(cut) == 10);
	}
	SECTION("random bits: about the probability asked for, the same for the same seed") {
		const auto   big = perfect_soft(Bits(10'000, 0));
		const Damage random{ .pattern = Pattern::Random, .probability = 0.1f, .seed = 4 };
		const auto   hit = apply(big, { { random } });
		CHECK(count_negative(hit) > 900);
		CHECK(count_negative(hit) < 1100);
		CHECK(apply(big, { { random } }) == hit);
	}
}

TEST_CASE("Damage effects: flip, flip hard, erase, noise", "[damage]") {
	const std::vector<float> soft{ 0.5f, -2.0f };
	const auto               with = [&](Effect effect) {
		return apply(soft, { { Damage{ .pattern = Pattern::All, .effect = effect, .sigma = 1.0f } } });
	};
	CHECK(with(Effect::Flip) == std::vector<float>{ -0.5f, 2.0f });     // keeps how sure the bit is
	CHECK(with(Effect::FlipHard) == std::vector<float>{ -1.0f, 1.0f }); // wrong, and confident about it
	CHECK(with(Effect::Erase) == std::vector<float>{ 0.0f, 0.0f });     // no idea
	CHECK(with(Effect::Noise) != soft);
}

// ---- encoding and decoding ---------------------------------------------------------------------------

TEST_CASE("Every decoder decodes a clean channel exactly", "[coding]") {
	const Decoder decoder = GENERATE(from_range(all_decoders));
	const Bits    message = text_to_bits(text);
	const auto    tx = transmit(message, CodeSpec{ .decoder = decoder }, {});
	REQUIRE(tx);
	const auto rx = receive(*tx, perfect_soft(tx->sent));
	CAPTURE(name(decoder));
	REQUIRE(rx);
	CHECK(rx->decoded == message);
	CHECK(rx->decoded_errors == 0);
	CHECK(rx->channel_errors == 0);
}

TEST_CASE("Every interleaver is undone by the receiver", "[coding]") {
	const Interleaver kind = GENERATE(from_range(all_interleavers));
	const bool        coded = GENERATE(true, false);
	const Bits        message = random_bits(1024, 2); // divisible by the block interleaver's 16 rows
	const auto        tx = transmit(message, { .enabled = coded }, { .kind = kind, .seed = 7 });
	REQUIRE(tx);
	CAPTURE(name(kind), coded);
	CHECK(tx->sent.size() == tx->codewords.size());
	const auto rx = receive(*tx, perfect_soft(tx->sent));
	REQUIRE(rx);
	CHECK(rx->decoded == message);
	if (kind != Interleaver::None) {
		CHECK(tx->sent != tx->codewords); // something was actually shuffled
	}
}

TEST_CASE("A block interleaver refuses a table that doesn't fill evenly", "[coding]") {
	// Without a code there is one "codeword" and 16 rows: 1000 bits don't make whole rows.
	const auto tx = transmit(random_bits(1000, 2), { .enabled = false }, { .kind = Interleaver::Block });
	REQUIRE_FALSE(tx);
	CHECK_THAT(tx.error(), Catch::Matchers::ContainsSubstring("don't divide"));
	CHECK(transmit(random_bits(1000, 2), { .enabled = false }, { .kind = Interleaver::Block, .rows = 8 }));
}

TEST_CASE("Interleaving turns a burst the code can't repair into errors it can", "[coding]") {
	const Bits message = text_to_bits(text);

	SECTION("without an interleaver, one codeword gets the whole burst and fails") {
		const auto tx = transmit(message, {}, { .kind = Interleaver::None });
		const auto rx = receive(*tx, apply(perfect_soft(tx->sent), burst));
		REQUIRE(rx);
		CHECK(rx->channel_errors == 32);
		CHECK(rx->frame_errors >= 1);
	}
	SECTION("a block interleaver with a row per codeword spreads it: all repaired") {
		const auto tx = transmit(message, {}, { .kind = Interleaver::Block });
		const auto rx = receive(*tx, apply(perfect_soft(tx->sent), burst));
		REQUIRE(rx);
		CHECK(tx->rows == static_cast<int>(tx->frames));
		CHECK(rx->decoded_errors == 0);
	}
	SECTION("without a code at all, the burst stays") {
		const auto tx = transmit(message, { .enabled = false }, { .kind = Interleaver::None });
		const auto rx = receive(*tx, apply(perfect_soft(tx->sent), burst));
		REQUIRE(rx);
		CHECK(rx->decoded_errors == 32);
	}
}

TEST_CASE("20 % erased bits with a random interleaver are all repaired", "[coding]") {
	const auto tx = transmit(text_to_bits(text), {}, { .kind = Interleaver::Random, .seed = 3 });
	const auto rx = receive(
		*tx,
		apply(
			perfect_soft(tx->sent),
			{ { Damage{ .pattern = Pattern::Random, .effect = Effect::Erase, .probability = 0.2f } } }
		)
	);
	REQUIRE(rx);
	CHECK(rx->erased > 400);
	CHECK(rx->decoded_errors == 0);
}

TEST_CASE("The CRC flags codewords that decoded wrong", "[coding]") {
	// 90 % of the bits erased: hopeless, so the codewords decode wrong, and the CRC should notice.
	const auto tx = transmit(text_to_bits(text), {}, {});
	const auto rx = receive(
		*tx,
		apply(
			perfect_soft(tx->sent),
			{ { Damage{ .pattern = Pattern::Random, .effect = Effect::Erase, .probability = 0.9f } } }
		)
	);
	REQUIRE(rx);
	REQUIRE(rx->crc_failed.size() == tx->frames);
	for (std::size_t f = 0; f < tx->frames; ++f) {
		if (rx->frame_wrong[f]) {
			CHECK(rx->crc_failed[f]);
		}
	}
}

TEST_CASE("At 3 dB Eb/N0 the polar code makes 10x fewer errors than no code", "[coding][slow]") {
	const auto curve = ber_curve({}, 3.0, 3.0, 1.0, 300, std::stop_source{}.get_token());
	REQUIRE(curve.size() == 1);
	CHECK(curve[0].ber < curve[0].uncoded / 10.0);
}

TEST_CASE("A stopped error-rate curve returns nothing", "[coding]") {
	std::stop_source stop;
	stop.request_stop();
	CHECK(ber_curve({}, 0.0, 5.0, 0.5, 300, stop.get_token()).empty());
}

// ---- bits as a real signal -----------------------------------------------------------------------------

TEST_CASE("Coded bits survive a noisy radio link", "[coding][radio]") {
	const auto [scheme, snr] = GENERATE(
		table<digital::Scheme, float>({
			{ digital::Scheme::BPSK, -12.0f },
			{ digital::Scheme::QPSK, -9.0f },
			{ digital::Scheme::OOK, -6.0f },
			{ digital::Scheme::FSK, -6.0f },
		})
	);
	const auto           tx = transmit(text_to_bits(text), {}, {});
	const link::Settings settings{ .scheme = scheme };
	const auto           signal = link::modulate(tx->sent, settings);
	REQUIRE(signal);
	const auto soft = link::demodulate(*transform::add_noise(*signal, snr, 5), settings, tx->sent.size(), tx->sent);
	REQUIRE(soft);
	const auto rx = receive(*tx, soft->soft);
	CAPTURE(digital::name(scheme), snr);
	REQUIRE(rx);
	CHECK(rx->channel_errors > 0);  // the noise did break bits...
	CHECK(rx->decoded_errors == 0); // ...and the code repaired them all
}

TEST_CASE("Carrier and timing recovery on the radio link", "[coding][radio]") {
	const auto           tx = transmit(text_to_bits(text), {}, {});
	const link::Settings settings{ .follow = true };
	const auto soft = link::demodulate(*link::modulate(tx->sent, settings), settings, tx->sent.size(), tx->sent);
	REQUIRE(soft);
	const auto rx = receive(*tx, soft->soft);
	REQUIRE(rx);
	CHECK(rx->decoded_errors == 0);
}
