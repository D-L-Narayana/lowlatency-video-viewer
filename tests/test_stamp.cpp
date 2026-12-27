// Unit tests for the picture timestamp and the latency statistics. No framework: a failed check
// prints where it failed and the program returns non-zero.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "latency_stats.hpp"
#include "stamp.hpp"

namespace {

int g_failed = 0, g_checked = 0;

#define CHECK(condition)                                                              \
    do {                                                                              \
        ++g_checked;                                                                  \
        if (!(condition)) {                                                           \
            ++g_failed;                                                               \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #condition);        \
        }                                                                             \
    } while (false)

constexpr int kW = 1280, kH = 720;

std::vector<std::uint8_t> picture(std::mt19937& rng) {
    std::vector<std::uint8_t> luma(static_cast<std::size_t>(kW) * kH);
    for (auto& p : luma) p = static_cast<std::uint8_t>(rng() & 0xFF);
    return luma;
}

void test_round_trip() {
    std::mt19937 rng(1);
    auto luma = picture(rng);
    for (int i = 0; i < 2000; ++i) {
        stamp::Stamp in;
        in.time_100us = static_cast<std::uint32_t>(rng());
        in.sequence = static_cast<std::uint16_t>(rng());
        CHECK(stamp::encode(luma.data(), kW, kW, kH, in));
        stamp::Stamp out;
        CHECK(stamp::decode(luma.data(), kW, kW, kH, out));
        CHECK(out.time_100us == in.time_100us);
        CHECK(out.sequence == in.sequence);
    }
    // Extremes.
    for (const std::uint32_t t : {0u, 1u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu}) {
        for (const std::uint16_t s : {std::uint16_t{0}, std::uint16_t{0xFFFF}}) {
            stamp::Stamp in{t, s}, out;
            CHECK(stamp::encode(luma.data(), kW, kW, kH, in));
            CHECK(stamp::decode(luma.data(), kW, kW, kH, out));
            CHECK(out.time_100us == t && out.sequence == s);
        }
    }
}

void test_stride_larger_than_width() {
    // Decoders pad their rows; the stamp must be addressed with the stride, not the width.
    const int stride = kW + 64;
    std::vector<std::uint8_t> luma(static_cast<std::size_t>(stride) * kH, 128);
    stamp::Stamp in{123456789u, 4242}, out;
    CHECK(stamp::encode(luma.data(), stride, kW, kH, in));
    CHECK(stamp::decode(luma.data(), stride, kW, kH, out));
    CHECK(out.time_100us == in.time_100us && out.sequence == in.sequence);
    // Reading it with the wrong stride must not produce a valid stamp.
    CHECK(!stamp::decode(luma.data(), kW, kW, kH, out));
}

void test_survives_distortion() {
    // What a lossy codec does to a flat block: the level shifts, the contrast shrinks, noise is
    // added and the edges ring. The checksum must still match.
    std::mt19937 rng(2);
    std::normal_distribution<double> noise(0.0, 12.0);
    int decoded = 0;
    const int runs = 500;
    for (int i = 0; i < runs; ++i) {
        std::vector<std::uint8_t> luma(static_cast<std::size_t>(kW) * kH, 100);
        stamp::Stamp in{static_cast<std::uint32_t>(rng()), static_cast<std::uint16_t>(rng())}, out;
        stamp::encode(luma.data(), kW, kW, kH, in);
        for (int y = 0; y < stamp::kHeight; ++y) {
            for (int x = 0; x < stamp::kWidth; ++x) {
                auto& p = luma[static_cast<std::size_t>(y) * kW + x];
                const double v = 30.0 + 0.6 * (static_cast<double>(p) - 16.0) + noise(rng);  // 219 levels squeezed to 131
                p = static_cast<std::uint8_t>(std::clamp(v, 0.0, 255.0));
            }
        }
        if (stamp::decode(luma.data(), kW, kW, kH, out) && out.time_100us == in.time_100us && out.sequence == in.sequence) ++decoded;
    }
    CHECK(decoded == runs);
}

void test_rejects_pictures_without_a_stamp() {
    std::mt19937 rng(3);
    stamp::Stamp out;
    // Flat pictures: no contrast between the two reference cells.
    for (const int level : {0, 16, 128, 235, 255}) {
        std::vector<std::uint8_t> luma(static_cast<std::size_t>(kW) * kH, static_cast<std::uint8_t>(level));
        CHECK(!stamp::decode(luma.data(), kW, kW, kH, out));
    }
    // Random cell patterns that do have the reference cells: only the checksum stands between them
    // and a false positive. With 32 bits, 20,000 random patterns must all be rejected (the first
    // version had 8 bits and accepted about 1 in 256).
    int accepted = 0;
    const int runs = 20000;
    std::vector<std::uint8_t> luma(static_cast<std::size_t>(kW) * kH, 128);
    for (int i = 0; i < runs; ++i) {
        for (int bit = 0; bit < stamp::kColumns * stamp::kRows; ++bit) {
            const std::uint8_t value = bit == 0 ? 235 : bit == 1 ? 16 : (rng() & 1u) ? 235 : 16;
            const int x0 = (bit % stamp::kColumns) * stamp::kCell, y0 = (bit / stamp::kColumns) * stamp::kCell;
            for (int y = y0; y < y0 + stamp::kCell; ++y)
                for (int x = x0; x < x0 + stamp::kCell; ++x) luma[static_cast<std::size_t>(y) * kW + x] = value;
        }
        if (stamp::decode(luma.data(), kW, kW, kH, out)) ++accepted;
    }
    CHECK(accepted == 0);
    // Too small a picture.
    CHECK(!stamp::decode(luma.data(), kW, stamp::kWidth - 1, kH, out));
    CHECK(!stamp::encode(luma.data(), kW, kW, stamp::kHeight - 1, out));
}

void test_rejects_mixtures_of_frames() {
    // What packet loss really does to the barcode: the decoder predicts each picture from a damaged
    // one, so some cells come from this frame and some from an earlier one. A mixture must never be
    // read as a stamp unless it happens to be one of the two frames exactly.
    std::mt19937 rng(4);
    std::vector<std::uint8_t> older(static_cast<std::size_t>(kW) * kH, 128), newer = older, mixed = older;
    int wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        const stamp::Stamp a{static_cast<std::uint32_t>(rng()), static_cast<std::uint16_t>(rng())};
        const int frames = 1 + static_cast<int>(rng() % 12);  // up to 12 frames apart at 30 frames/s
        const stamp::Stamp b{a.time_100us + 333u * static_cast<std::uint32_t>(frames), static_cast<std::uint16_t>(a.sequence + frames)};
        stamp::encode(older.data(), kW, kW, kH, a);
        stamp::encode(newer.data(), kW, kW, kH, b);
        for (int bit = 0; bit < stamp::kColumns * stamp::kRows; ++bit) {
            const auto& from = (rng() & 1u) ? newer : older;
            const int x0 = (bit % stamp::kColumns) * stamp::kCell, y0 = (bit / stamp::kColumns) * stamp::kCell;
            for (int y = y0; y < y0 + stamp::kCell; ++y)
                for (int x = x0; x < x0 + stamp::kCell; ++x) mixed[static_cast<std::size_t>(y) * kW + x] = from[static_cast<std::size_t>(y) * kW + x];
        }
        stamp::Stamp out;
        if (!stamp::decode(mixed.data(), kW, kW, kH, out)) continue;
        const bool is_a = out.time_100us == a.time_100us && out.sequence == a.sequence;
        const bool is_b = out.time_100us == b.time_100us && out.sequence == b.sequence;
        if (!is_a && !is_b) ++wrong;
    }
    CHECK(wrong == 0);
}

void test_single_bit_errors_are_detected() {
    std::vector<std::uint8_t> luma(static_cast<std::size_t>(kW) * kH, 128);
    const stamp::Stamp in{0xDEADBEEFu, 0x1234};
    for (int bit = 2; bit < stamp::kBits; ++bit) {
        stamp::encode(luma.data(), kW, kW, kH, in);
        const int x0 = (bit % stamp::kColumns) * stamp::kCell, y0 = (bit / stamp::kColumns) * stamp::kCell;
        for (int y = y0; y < y0 + stamp::kCell; ++y)
            for (int x = x0; x < x0 + stamp::kCell; ++x) {
                auto& p = luma[static_cast<std::size_t>(y) * kW + x];
                p = p > 128 ? 16 : 235;
            }
        stamp::Stamp out;
        CHECK(!stamp::decode(luma.data(), kW, kW, kH, out));
    }
}

void test_elapsed_across_the_wrap() {
    CHECK(stamp::elapsed_ms(1000, 1250) == 25.0);
    CHECK(stamp::elapsed_ms(0xFFFFFF00u, 0x00000064u) == 35.6);  // 0x100 + 0x64 = 356 units
    CHECK(stamp::elapsed_ms(1250, 1000) == -25.0);               // receiver clock behind the sender's
    const std::uint32_t a = stamp::now_100us(), b = stamp::now_100us();
    CHECK(stamp::elapsed_ms(a, b) >= 0.0 && stamp::elapsed_ms(a, b) < 1000.0);
}

void test_latency_stats() {
    LatencyStats s;
    CHECK(s.count() == 0 && s.percentile(0.5) == 0.0 && s.recent().empty());
    for (int i = 1; i <= 1000; ++i) s.add(static_cast<double>(i) / 10.0);  // 0.1 .. 100.0 ms
    CHECK(s.count() == 1000);
    CHECK(std::fabs(s.mean() - 50.05) < 1e-9);
    CHECK(s.min() == 0.1 && s.max() == 100.0);
    // Percentiles are exact to one bucket (0.5 ms).
    CHECK(std::fabs(s.percentile(0.50) - 50.0) <= 0.5);
    CHECK(std::fabs(s.percentile(0.95) - 95.0) <= 0.5);
    CHECK(std::fabs(s.percentile(0.99) - 99.0) <= 0.5);
    CHECK(std::fabs(s.percentile(1.00) - 100.0) <= 0.5);
    CHECK(s.percentile(0.0) == 0.5);
    // The recent window keeps the newest samples, oldest first.
    const auto recent = s.recent();
    CHECK(recent.size() == LatencyStats::kRecent);
    CHECK(std::fabs(recent.back() - 100.0f) < 1e-4f);
    CHECK(std::fabs(recent.front() - (100.0f - 0.1f * (LatencyStats::kRecent - 1))) < 1e-3f);
    // Out-of-range samples are clamped, not lost.
    s.add(-5.0);
    s.add(1e9);
    CHECK(s.count() == 1002 && s.min() == 0.0);
    CHECK(s.percentile(1.0) == 5000.0);
    s.reset();
    CHECK(s.count() == 0 && s.max() == 0.0 && s.recent().empty());
}

}  // namespace

int main() {
    test_round_trip();
    test_stride_larger_than_width();
    test_survives_distortion();
    test_rejects_pictures_without_a_stamp();
    test_rejects_mixtures_of_frames();
    test_single_bit_errors_are_detected();
    test_elapsed_across_the_wrap();
    test_latency_stats();
    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed == 0 ? 0 : 1;
}
