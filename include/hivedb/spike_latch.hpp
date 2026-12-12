// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace hivedb {
enum class SpikePosition { one, split };

struct SpikeLimits {
  std::uint64_t window_ns, enter_rows_s, release_rows_s, release_pending_bytes, min_hold_ns;
  unsigned low_windows;
};

// Selected independently by the I4i and I4g instance-store burst studies.
inline constexpr SpikeLimits default_spike_limits{
    .window_ns = 10'000'000,
    .enter_rows_s = 2'500'000,
    .release_rows_s = 500'000,
    .release_pending_bytes = 1'048'576,
    .min_hold_ns = 100'000'000,
    .low_windows = 5};

// A single caller supplies every arrival at its monotonic observation time.
// Pass the row count since the previous call. Zero-row timer calls sample the
// current backlog and let the preference expire when input becomes quiet.
// The caller chooses whether and how to apply a returned placement preference.
class SpikeLatch {
  using U = std::uint64_t;
  static constexpr U billion = 1'000'000'000;
  static constexpr U slices = 64;

  struct Bucket {
    U last_ns{}, rows{};
  };

public:
  enum class Action { unchanged, prefer_one, release };

  explicit SpikeLatch(SpikeLimits limits = default_spike_limits,
                      SpikePosition initial = SpikePosition::one)
      : limits_(limits), latched_(initial == SpikePosition::one) {
    if (!limits.window_ns || limits.enter_rows_s <= limits.release_rows_s || !limits.low_windows)
      throw std::invalid_argument("invalid spike window or rate thresholds");
    if (limits.window_ns > std::numeric_limits<U>::max() / limits.low_windows)
      throw std::overflow_error("release dwell exceeds clock range");
    dwell_ns_ = limits.window_ns * limits.low_windows;
    bucket_ns_ = 1 + (limits.window_ns - 1) / slices;
    enter_rows_ = threshold(limits.enter_rows_s, limits.window_ns, true);
    release_rows_ = threshold(limits.release_rows_s, limits.window_ns, false);
  }

  [[nodiscard]] bool latched() const noexcept { return latched_; }

  [[nodiscard]] Action observe(U now_ns, U arrived_rows, U pending_bytes) {
    if (now_ns < previous_ns_)
      throw std::invalid_argument("spike observation clock moved backwards");
    if (!started_) {
      entered_ns_ = now_ns;
      started_ = true;
    }
    const bool missed_window = now_ns - previous_ns_ > limits_.window_ns;
    previous_ns_ = now_ns;
    const auto rows = trailing_rows(now_ns, arrived_rows);
    if (!latched_) {
      if (rows < enter_rows_)
        return Action::unchanged;
      latched_ = true;
      entered_ns_ = now_ns;
      return Action::prefer_one;
    }

    if (rows > release_rows_ || pending_bytes > limits_.release_pending_bytes) {
      low_ = false;
      return Action::unchanged;
    }
    // An unattended gap cannot earn several windows of release evidence.
    if (!low_ || missed_window) {
      low_ = true;
      low_since_ns_ = now_ns;
    }
    if (now_ns - low_since_ns_ < dwell_ns_ || now_ns - entered_ns_ < limits_.min_hold_ns)
      return Action::unchanged;
    low_ = false;
    latched_ = false;
    return Action::release;
  }

private:
  // Compute rate * window / 1e9 without forming the overflowing product.
  // Entry rounds up to a whole row and release rounds down.
  static U threshold(U rate, U window, bool round_up) {
    const U seconds = window / billion, nanos = window % billion;
    const U remainder_product = (rate % billion) * nanos;
    const U fraction = (rate / billion) * nanos + remainder_product / billion +
                       U(round_up && remainder_product % billion != 0);
    if (seconds && rate > (std::numeric_limits<U>::max() - fraction) / seconds)
      throw std::overflow_error("spike threshold exceeds row count range");
    return rate * seconds + fraction;
  }

  // 64 time slices plus one for the partially overlapping oldest slice.
  // Keep a slice until its last arrival expires. This counts every row in
  // (now-window, now], and may retain an older row for up to bucket_ns_-1
  // extra nanoseconds. Small windows with 1 ns slices are exact.
  U trailing_rows(U now, U arrived) noexcept {
    if (arrived) {
      const U tick = now / bucket_ns_;
      auto &b = buckets_[tick % buckets_.size()];
      if (b.last_ns / bucket_ns_ != tick)
        b.rows = 0;
      b.last_ns = now;
      b.rows += std::min(arrived, enter_rows_ - b.rows);
    }
    U total = 0;
    for (const auto &b : buckets_) {
      if (now - b.last_ns < limits_.window_ns) {
        total += std::min(b.rows, enter_rows_ - total);
        if (total == enter_rows_)
          break;
      }
    }
    return total;
  }

  SpikeLimits limits_;
  std::array<Bucket, slices + 1> buckets_{};
  U enter_rows_{}, release_rows_{}, bucket_ns_{}, dwell_ns_{};
  U previous_ns_{}, entered_ns_{}, low_since_ns_{};
  bool latched_{}, low_{}, started_{};
};
} // namespace hivedb
