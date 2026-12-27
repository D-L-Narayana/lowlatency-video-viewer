#pragma once
// A timestamp painted into the picture.
//
// To measure the latency of a video link you have to know when the frame you are looking at was
// made. Timestamps in the transport (RTP, container) are rewritten by jitter buffers and say
// nothing about queues before the encoder or after the decoder. So the sender paints the capture
// time into the image itself, as a small barcode, and the receiver reads it back from the decoded
// pixels: whatever happened in between, it is included.
//
// The barcode is 3 rows of 32 cells in the top-left corner of the luma plane. One cell is 16 x 16
// pixels, exactly one H.264 macroblock, so a cell is flat and survives heavy compression.
//
//   bit 0        white  (reference level)
//   bit 1        black  (reference level)
//   bits 2..33   capture time in units of 100 us, modulo 2^32 (wraps every 119 hours)
//   bits 34..49  frame sequence number, modulo 2^16
//   bits 50..81  CRC-32 over the six payload bytes
//
// Why 32 bits of checksum for 48 bits of payload: after a packet is lost, the decoder predicts
// each new picture from a damaged one, and the barcode it produces is a mixture of cells from
// several frames. Such a mixture is not noise that a short checksum catches by distance; it is an
// arbitrary pattern, and an 8-bit checksum (the first version) let one in 256 through, each one a
// latency sample with garbage in it.
//
// Header-only, no dependencies: the sender, the receiver and the unit test share it.

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace stamp {

inline constexpr int kCell = 16;
inline constexpr int kColumns = 32;
inline constexpr int kRows = 3;
inline constexpr int kWidth = kCell * kColumns;  // 512 px
inline constexpr int kHeight = kCell * kRows;    // 48 px
inline constexpr int kPayloadBytes = 6;
inline constexpr int kBits = 2 + 8 * (kPayloadBytes + 4);  // reference cells, payload, checksum: 82 of the 96 cells

struct Stamp {
    std::uint32_t time_100us = 0;
    std::uint16_t sequence = 0;
};

/// Wall-clock time in units of 100 microseconds, modulo 2^32. Sender and receiver must share a
/// clock: the same machine, or hosts disciplined by NTP/PTP.
inline std::uint32_t now_100us() noexcept {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(us) / 100u);
}

/// Milliseconds from `then` to `now`, correct across the modulo wrap.
inline double elapsed_ms(std::uint32_t then, std::uint32_t now) noexcept {
    return static_cast<double>(static_cast<std::int32_t>(now - then)) / 10.0;
}

/// CRC-32 (IEEE 802.3, reflected), bit by bit: six bytes per frame do not need a table.
inline std::uint32_t crc32(const std::uint8_t* data, std::size_t n) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

namespace detail {
inline void payload(const Stamp& s, std::uint8_t out[6]) noexcept {
    out[0] = static_cast<std::uint8_t>(s.time_100us >> 24);
    out[1] = static_cast<std::uint8_t>(s.time_100us >> 16);
    out[2] = static_cast<std::uint8_t>(s.time_100us >> 8);
    out[3] = static_cast<std::uint8_t>(s.time_100us);
    out[4] = static_cast<std::uint8_t>(s.sequence >> 8);
    out[5] = static_cast<std::uint8_t>(s.sequence);
}
}  // namespace detail

/// Paints the stamp into the top-left corner of a luma plane. Returns false if the frame is too small.
inline bool encode(std::uint8_t* luma, int stride, int width, int height, const Stamp& s) noexcept {
    if (width < kWidth || height < kHeight) return false;
    std::uint8_t bytes[kPayloadBytes + 4];
    detail::payload(s, bytes);
    const std::uint32_t crc = crc32(bytes, kPayloadBytes);
    for (int i = 0; i < 4; ++i) bytes[kPayloadBytes + i] = static_cast<std::uint8_t>(crc >> (24 - 8 * i));
    for (int bit = 0; bit < kColumns * kRows; ++bit) {
        bool on = false;
        if (bit == 0) {
            on = true;
        } else if (bit >= 2 && bit < kBits) {
            const int k = bit - 2;
            on = ((bytes[k / 8] >> (7 - k % 8)) & 1u) != 0;
        }
        const std::uint8_t value = on ? 235 : 16;  // video-range white and black
        const int x0 = (bit % kColumns) * kCell, y0 = (bit / kColumns) * kCell;
        for (int y = y0; y < y0 + kCell; ++y) {
            std::uint8_t* row = luma + static_cast<std::ptrdiff_t>(y) * stride + x0;
            for (int x = 0; x < kCell; ++x) row[x] = value;
        }
    }
    return true;
}

/// Reads a stamp back. Returns false if there is none (or it did not survive): the two reference
/// cells must be clearly bright and dark, and the checksum must match.
inline bool decode(const std::uint8_t* luma, int stride, int width, int height, Stamp& out) noexcept {
    if (width < kWidth || height < kHeight) return false;
    const auto level = [&](int bit) {
        // Mean of the central 8 x 8 pixels: away from the cell edges, where the codec rings.
        const int x0 = (bit % kColumns) * kCell + 4, y0 = (bit / kColumns) * kCell + 4;
        int sum = 0;
        for (int y = y0; y < y0 + 8; ++y) {
            const std::uint8_t* row = luma + static_cast<std::ptrdiff_t>(y) * stride + x0;
            for (int x = 0; x < 8; ++x) sum += row[x];
        }
        return sum / 64;
    };
    const int white = level(0), black = level(1);
    if (white - black < 80) return false;
    const int threshold = (white + black) / 2;
    std::uint8_t bytes[kPayloadBytes + 4] = {};
    for (int bit = 2; bit < kBits; ++bit) {
        if (level(bit) > threshold) {
            const int k = bit - 2;
            bytes[k / 8] = static_cast<std::uint8_t>(bytes[k / 8] | (1u << (7 - k % 8)));
        }
    }
    const std::uint32_t read = (static_cast<std::uint32_t>(bytes[6]) << 24) | (static_cast<std::uint32_t>(bytes[7]) << 16) |
                               (static_cast<std::uint32_t>(bytes[8]) << 8) | bytes[9];
    if (crc32(bytes, kPayloadBytes) != read) return false;
    out.time_100us = (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
                     (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
    out.sequence = static_cast<std::uint16_t>((bytes[4] << 8) | bytes[5]);
    return true;
}

}  // namespace stamp
