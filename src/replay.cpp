// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <hivedb/reader.hpp>
#include <tuple>

namespace hivedb {
std::vector<Row> Snapshot::scan(Query q) const {
  if (q.from && q.until && *q.from > *q.until)
    throw Error(Errc::invalid_input, "inverted exchange interval");
  std::vector<Row> out;
  for (const auto &z : zones_) {
    if (q.as_of && rows_[z.start].arrival_seq > *q.as_of)
      break;
    if ((q.from && z.high < *q.from) || (q.until && z.low >= *q.until))
      continue;
    for (auto &row : rows().subspan(z.start, z.count)) {
      if (q.as_of && row.arrival_seq > *q.as_of)
        break;
      if ((!q.from || row.exchange_ns >= *q.from) && (!q.until || row.exchange_ns < *q.until))
        out.push_back(row);
    }
  }
  if (q.exchange_order)
    std::ranges::sort(out, {},
                      [](const Row &r) { return std::pair{r.exchange_ns, r.arrival_seq}; });
  return out;
}
std::optional<Row> Snapshot::as_of(std::int64_t exchange_ns, std::uint64_t known_through,
                                   std::optional<std::uint64_t> max_age_ns) const {
  std::optional<Row> best;
  // Both wire versions verify a contiguous, one-based arrival sequence.
  // Visit the latest visible rows first. Older timestamps can still win
  // across a regression, but an older arrival can never win a tie.
  auto cursor = std::lower_bound(zones_.begin(), zones_.end(), known_through,
                                 [](const Zone &z, auto end) { return z.start < end; });
  while (cursor != zones_.begin()) {
    const auto &zone = *--cursor;
    if (zone.low > exchange_ns || (best && zone.high <= best->exchange_ns))
      continue;
    auto end = std::min<std::uint64_t>(known_through, zone.start + zone.count);
    while (end > zone.start) {
      const auto &row = rows_[--end];
      if (row.exchange_ns <= exchange_ns && (!best || row.exchange_ns > best->exchange_ns)) {
        if (row.exchange_ns == exchange_ns)
          return row; // exact match has zero age and the latest eligible arrival
        best = row;
        if (row.exchange_ns == zone.high)
          break;
      }
    }
  }
  // Unsigned subtraction preserves the full distance from INT64_MIN to INT64_MAX.
  if (best && max_age_ns && static_cast<std::uint64_t>(exchange_ns) -
          static_cast<std::uint64_t>(best->exchange_ns) > *max_age_ns)
    return std::nullopt;
  return best;
}

std::optional<Receipt> Snapshot::resolve(std::uint64_t id) const {
  if (version_ != 2)
    throw Error(Errc::unsupported_feature, "no request history in D01");
  if (!id)
    throw Error(Errc::invalid_input, "request ID must be nonzero");
  for (auto &r : receipts_)
    if (r.request_id == id)
      return r;
  if (degraded_)
    throw Error(Errc::outcome_unknown, "cannot establish absence from a degraded head");
  return std::nullopt;
}
std::string_view error_name(Errc code) noexcept {
  switch (code) {
#define HIVE_CASE(x)                                                                               \
  case Errc::x:                                                                                    \
    return #x
    HIVE_CASE(invalid_input);
    HIVE_CASE(unsupported_feature);
    HIVE_CASE(corrupt);
    HIVE_CASE(capacity);
    HIVE_CASE(stale_head);
    HIVE_CASE(conflict);
    HIVE_CASE(busy);
    HIVE_CASE(io);
    HIVE_CASE(outcome_unknown);
#undef HIVE_CASE
  }
  return "unknown";
}
std::string hex(const Digest &d) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (auto v : d) {
    out += digits[v >> 4];
    out += digits[v & 15];
  }
  return out;
}
Digest parse_digest(std::string_view s) {
  if (s.size() != 64)
    throw Error(Errc::invalid_input, "expected a 64-digit hexadecimal digest");
  auto nibble = [](char c) {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    throw Error(Errc::invalid_input, "invalid digest");
  };
  Digest out;
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = static_cast<std::uint8_t>((nibble(s[2 * i]) << 4) | nibble(s[2 * i + 1]));
  return out;
}
} // namespace hivedb
