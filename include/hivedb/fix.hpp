// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/reader.hpp>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace hivedb {
inline constexpr std::size_t max_fix_bytes = 16 * 1024 * 1024;
inline constexpr std::size_t max_fix_fields = 262144;

struct FixField {
  std::uint32_t tag;
  std::string_view value;
  bool operator==(const FixField &) const = default;
};

// Parse one SOH-delimited FIX.4.0–4.4 or FIXT.1.1 frame. All fields, including
// header, trailer and repeated tags, borrow bytes from the caller's wire buffer.
// Validates framing, tag syntax, lengths and checksum. Business rules, required
// session fields and repeating-group structure require a separate dictionary.
// Binary values use the length/data pairs in fix.cpp. Other tags are SOH-delimited.
[[nodiscard]] std::vector<FixField> parse_fix(std::string_view wire);
} // namespace hivedb
