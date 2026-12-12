// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/writer.hpp>

#include <algorithm>
#include <chrono>

namespace hivedb {
// Single producer, before request IDs are assigned. Service deadline() even
// when input stops, and submit any partial batch at shutdown or rotation.
// Use one stable ID per resulting batch. On refusal keep the batch and retry
// that ID. Retain an upstream replay source until the durable receipt arrives.
class AdaptiveBatch {
public:
  using Clock = std::chrono::steady_clock;

  explicit AdaptiveBatch(std::size_t target_rows = 2048,
                         std::chrono::nanoseconds max_wait = std::chrono::microseconds(1000))
      : target_(target_rows) {
    if (!target_ || target_ > max_batch_rows || max_wait < std::chrono::nanoseconds::zero())
      throw Error(Errc::invalid_input, "invalid batch target or wait");
    wait_ = std::chrono::ceil<Clock::duration>(max_wait);
    rows_.reserve(target_);
  }
  AdaptiveBatch(const AdaptiveBatch &) = delete;
  AdaptiveBatch &operator=(const AdaptiveBatch &) = delete;

  // Copy only the returned prefix. The caller keeps the unconsumed suffix.
  // Pass monotonic times. Zero wait makes the first nonempty push ready.
  [[nodiscard]] std::size_t push(std::span<const Row> input, Clock::time_point now) {
    if (input.empty() || ready(now))
      return 0;
    const auto part = input.first(std::min(input.size(), target_ - rows_.size()));
    const auto first = part.front().arrival_seq;
    if (!first || first > Limits{}.max_rows - (part.size() - 1) ||
        (!rows_.empty() && first != rows_.back().arrival_seq + 1))
      throw Error(Errc::invalid_input, "invalid batch arrival position");
    for (std::size_t i = 1; i < part.size(); ++i)
      if (part[i].arrival_seq != first + i)
        throw Error(Errc::invalid_input, "noncontiguous batch input");

    rows_.insert(rows_.end(), part.begin(), part.end());
    if (!deadline_) {
      // Compare before adding so even the largest representable wait is safe.
      constexpr auto latest = Clock::time_point::max();
      deadline_ = now > latest - wait_ ? latest : now + wait_;
    }
    return part.size();
  }

  [[nodiscard]] bool ready(Clock::time_point now) const noexcept {
    return rows_.size() == target_ || (deadline_ && now >= *deadline_);
  }
  [[nodiscard]] std::optional<Clock::time_point> deadline() const noexcept { return deadline_; }
  [[nodiscard]] std::span<const Row> rows() const & noexcept { return rows_; }
  std::span<const Row> rows() const && = delete;

  // Only after successful admission. Storage is reused and a new file may
  // restart its arrival sequence at one.
  void clear() noexcept {
    rows_.clear();
    deadline_.reset();
  }

private:
  const std::size_t target_;
  Clock::duration wait_;
  std::vector<Row> rows_;
  std::optional<Clock::time_point> deadline_;
};
} // namespace hivedb
