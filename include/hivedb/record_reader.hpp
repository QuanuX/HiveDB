// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <functional>
#include <hivedb/reader.hpp>
#include <limits>

namespace hivedb {
inline constexpr std::size_t max_record_batch_bytes = 320ULL * 1024 * 1024;
inline constexpr std::size_t max_record_payload_bytes = max_record_batch_bytes - 24 - 32;
inline constexpr std::size_t max_present_fields = 1'048'576;
inline constexpr std::uint64_t max_logical_width = std::numeric_limits<std::int64_t>::max();

// Positions are one-based. A missing position is null, an empty value is present.
struct WideField {
  std::uint64_t position;
  std::string_view value;
  bool operator==(const WideField &) const = default;
};
struct WideView {
  std::uint64_t width;
  std::vector<WideField> fields;
  [[nodiscard]] std::optional<std::string_view> at(std::uint64_t position) const;
};
// The returned fields borrow bytes from payload.
WideView decode_wide(std::string_view payload);

enum class RecordKind : std::uint8_t { fix = 1, wide = 2 };
struct Record {
  RecordKind kind;
  std::int64_t ingress_ns;
  std::optional<std::int64_t> exchange_ns;
  std::string_view payload; // original FIX bytes or encoded wide row
};

// A record store is a directory. Its D02 manifest commits one immutable object per batch.
class RecordSnapshot {
public:
  // OpenOptions constrains the D02 manifest. Each object has a separate fixed bound.
  explicit RecordSnapshot(const std::filesystem::path &directory, const OpenOptions &options = {});
  [[nodiscard]] const Snapshot &manifest() const & noexcept { return manifest_; }
  const Snapshot &manifest() const && = delete;
  [[nodiscard]] std::uint64_t size() const noexcept;
  // Historical lookup in this manifest only. Validate the referenced object
  // before reporting its logical record range. No write lock or sync is taken.
  [[nodiscard]] std::optional<Receipt> resolve(std::uint64_t request_id) const;
  // Inclusive range. Each borrowed payload lives only through its callback.
  // Every touched object is checked against the pinned manifest before delivery.
  using Visitor = std::function<void(std::uint64_t, const Record &)>;
  void scan(const Visitor &visit, std::uint64_t first = 1,
            std::uint64_t last = std::numeric_limits<std::uint64_t>::max()) const;

private:
  std::filesystem::path directory_;
  Snapshot manifest_;
};
} // namespace hivedb
