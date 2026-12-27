#pragma once
// Latency statistics for a live stream: every sample goes into a fixed histogram (0.5 ms buckets
// up to 5 s, so percentiles over an entire run are exact to half a millisecond and cost nothing
// per frame), and the most recent samples are kept for the strip chart.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

class LatencyStats {
public:
    static constexpr double kBucketMs = 0.5;
    static constexpr std::size_t kBuckets = 10000;  // 5 s
    static constexpr std::size_t kRecent = 240;

    void add(double ms) {
        const double clamped = std::max(0.0, ms);
        const auto bucket = std::min(kBuckets - 1, static_cast<std::size_t>(clamped / kBucketMs));
        ++histogram_[bucket];
        ++count_;
        sum_ += clamped;
        max_ = std::max(max_, clamped);
        min_ = count_ == 1 ? clamped : std::min(min_, clamped);
        recent_[head_] = static_cast<float>(clamped);
        head_ = (head_ + 1) % kRecent;
        filled_ = std::min(filled_ + 1, kRecent);
    }

    void reset() { *this = LatencyStats(); }

    std::uint64_t count() const { return count_; }
    double mean() const { return count_ ? sum_ / static_cast<double>(count_) : 0.0; }
    double min() const { return min_; }
    double max() const { return max_; }

    /// q in [0, 1]. Upper edge of the bucket that contains the q-th sample, but never more than the
    /// largest sample. Samples beyond the histogram's range all count as "the range or more".
    double percentile(double q) const {
        if (count_ == 0) return 0.0;
        const auto rank = static_cast<std::uint64_t>(q * static_cast<double>(count_ - 1));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += histogram_[i];
            if (seen > rank) return std::min(max_, static_cast<double>(i + 1) * kBucketMs);
        }
        return max_;
    }

    /// The largest value a percentile can report exactly.
    static constexpr double kRangeMs = kBucketMs * static_cast<double>(kBuckets);

    /// The most recent samples, oldest first.
    std::vector<float> recent() const {
        std::vector<float> out;
        out.reserve(filled_);
        for (std::size_t i = 0; i < filled_; ++i) out.push_back(recent_[(head_ + kRecent - filled_ + i) % kRecent]);
        return out;
    }

private:
    std::array<std::uint32_t, kBuckets> histogram_{};
    std::array<float, kRecent> recent_{};
    std::size_t head_ = 0, filled_ = 0;
    std::uint64_t count_ = 0;
    double sum_ = 0.0, max_ = 0.0, min_ = 0.0;
};
