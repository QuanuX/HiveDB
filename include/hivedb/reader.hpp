// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace hivedb {
// D02 wire-format limits apply to decoding as well as publication.
inline constexpr std::size_t max_batch_rows = 32768;
inline constexpr std::size_t max_group_requests = 32;
using Digest = std::array<std::uint8_t, 32>;
struct Row {
  std::uint64_t arrival_seq;
  std::int64_t ingress_ns, exchange_ns, value;
  bool operator==(const Row &) const = default;
};
enum class Errc {
  invalid_input,
  unsupported_feature,
  corrupt,
  capacity,
  stale_head,
  conflict,
  busy,
  io,
  outcome_unknown
};
class Error : public std::runtime_error {
public:
  Error(Errc code, const std::string &message) : std::runtime_error(message), code_(code) {}
  [[nodiscard]] Errc code() const noexcept { return code_; }

private:
  Errc code_;
};
std::string_view error_name(Errc code) noexcept;
std::string hex(const Digest &);
Digest parse_digest(std::string_view);
struct Limits {
  std::uint64_t max_bytes = 64ULL * 1024 * 1024;
  std::uint64_t max_rows = 1'000'000;
  std::uint64_t max_generations = 4096;
};
struct OpenOptions {
  Limits limits{};
  std::uint64_t min_generation = 0;
  std::optional<Digest> expected_root;
  std::optional<std::uint64_t> expected_file_id;
};
struct Query {
  std::optional<std::int64_t> from, until; // exchange time [from, until)
  std::optional<std::uint64_t> as_of;      // inclusive arrival sequence
  bool exchange_order = false;
};
struct Receipt {
  std::uint64_t request_id, generation, first_seq, last_seq;
  Digest root;
  bool operator==(const Receipt &) const = default;
};
namespace detail {
struct Decoder;
}
class Snapshot {
public:
  [[nodiscard]] std::uint16_t version() const noexcept { return version_; }
  [[nodiscard]] std::uint64_t file_id() const noexcept { return file_id_; }
  [[nodiscard]] std::uint64_t stream() const noexcept { return stream_; }
  [[nodiscard]] std::uint64_t epoch() const noexcept { return epoch_; }
  [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }
  [[nodiscard]] bool degraded() const noexcept { return degraded_; }
  [[nodiscard]] Digest root() const noexcept { return root_; }
  [[nodiscard]] Digest logical_digest() const noexcept { return logical_; }
  [[nodiscard]] std::span<const Row> rows() const & noexcept { return rows_; }
  std::span<const Row> rows() const && = delete;
  [[nodiscard]] std::vector<Row> scan(Query query = {}) const;
  // Last exchange observation visible at an arrival frontier. Ties favor the later arrival.
  [[nodiscard]] std::optional<Row> as_of(std::int64_t exchange_ns, std::uint64_t known_through,
                                        std::optional<std::uint64_t> max_age_ns = {}) const;
  // Historical lookup in this verified image only. Use hivedb::resolve for fenced disk status.
  [[nodiscard]] std::optional<Receipt> resolve(std::uint64_t request_id) const;
  [[nodiscard]] std::span<const Receipt> receipts() const & noexcept { return receipts_; }
  std::span<const Receipt> receipts() const && = delete;

private:
  friend struct detail::Decoder;
  Snapshot() = default;
  struct Zone {
    std::size_t start, count;
    std::int64_t low, high;
  };
  std::vector<Zone> zones_;
  std::vector<Row> rows_;
  std::vector<Receipt> receipts_;
  std::uint16_t version_{};
  std::uint64_t file_id_{}, stream_{}, epoch_{}, generation_{};
  bool degraded_{};
  Digest root_{}, logical_{};
};
Snapshot open_snapshot(const std::filesystem::path &, const OpenOptions &options = {});
Snapshot decode(std::span<const std::uint8_t> image, const OpenOptions &options = {});
// Closed images must end at the selected publication. Still inspect Snapshot::degraded().
Snapshot decode_exact(std::span<const std::uint8_t> image, const OpenOptions &options = {});
} // namespace hivedb
