// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/fix.hpp>
#include <charconv>

namespace hivedb {
namespace {
constexpr char soh = '\x01';

// FIX 4.4 data fields, plus SecurityXML and FIXT encrypted credentials.
// SignatureLength (93) precedes Signature (89), so tag arithmetic is unsafe.
struct DataPair {
  std::uint32_t length, data;
};
constexpr DataPair binary_fields[] = {
    {90, 91},   {93, 89},   {95, 96},   {212, 213}, {348, 349},   {350, 351},   {352, 353},
    {354, 355}, {356, 357}, {358, 359}, {360, 361}, {362, 363},   {364, 365},   {445, 446},
    {618, 619}, {621, 622}, {1184, 1185}, {1401, 1402}, {1403, 1404}};

std::uint32_t decimal(std::string_view digits) {
  if (digits.empty())
    throw Error(Errc::invalid_input, "empty FIX number");
  std::uint32_t result{};
  const auto end = digits.data() + digits.size();
  const auto [after, error] = std::from_chars(digits.data(), end, result);
  if (error != std::errc{} || after != end)
    throw Error(Errc::invalid_input, "invalid FIX unsigned decimal");
  return result;
}

std::uint32_t take_tag(std::string_view &input) {
  const auto eq = input.find('=');
  if (eq == std::string_view::npos || eq == 0 || input.front() == '0')
    throw Error(Errc::invalid_input, "expected a positive FIX tag without leading zeros");
  const auto tag = decimal(input.substr(0, eq));
  input.remove_prefix(eq + 1);
  return tag;
}

std::string_view take_value(std::string_view &input, std::size_t length) {
  if (!length || length >= input.size() || input[length] != soh)
    throw Error(Errc::invalid_input, "empty, truncated or incorrectly delimited FIX value");
  const auto value = input.substr(0, length);
  input.remove_prefix(length + 1);
  return value;
}

FixField take_field(std::string_view &input) {
  const auto tag = take_tag(input);
  return {tag, take_value(input, input.find(soh))};
}
} // namespace

std::vector<FixField> parse_fix(std::string_view wire) {
  if (wire.size() > max_fix_bytes)
    throw Error(Errc::capacity, "FIX frame exceeds byte limit");
  constexpr std::size_t trailer_size = 7; // 10=ddd<SOH>
  if (wire.size() < trailer_size || wire.back() != soh)
    throw Error(Errc::invalid_input, "missing FIX trailer");
  const auto payload = wire.substr(0, wire.size() - trailer_size);
  const auto trailer = wire.substr(payload.size());
  if (!trailer.starts_with("10="))
    throw Error(Errc::invalid_input, "FIX checksum must be last and have three digits");

  auto input = payload;
  const auto version = take_field(input);
  const auto length = take_field(input);
  if (version.tag != 8 || length.tag != 9)
    throw Error(Errc::invalid_input, "FIX frame must begin with BeginString and BodyLength");
  const auto v = version.value;
  if (v != "FIXT.1.1" && !(v.size() == 7 && v.starts_with("FIX.4.") && v[6] >= '0' && v[6] <= '4'))
    throw Error(Errc::unsupported_feature, "unsupported FIX BeginString");
  if (decimal(length.value) != input.size())
    throw Error(Errc::invalid_input, "FIX BodyLength mismatch");
  const auto type = take_field(input);
  if (type.tag != 35)
    throw Error(Errc::invalid_input, "FIX MsgType must be third");

  const auto checksum = trailer.substr(3, 3);
  std::uint32_t sum = 0;
  for (char byte : payload)
    sum += static_cast<unsigned char>(byte);
  if (decimal(checksum) != sum % 256)
    throw Error(Errc::invalid_input, "FIX CheckSum mismatch");

  std::vector<FixField> fields{version, length, type};
  while (!input.empty()) {
    const auto field = take_field(input);
    if (field.tag == 8 || field.tag == 9 || field.tag == 35 || field.tag == 10)
      throw Error(Errc::invalid_input, "misplaced FIX framing tag");
    if (fields.size() >= max_fix_fields - 1)
      throw Error(Errc::capacity, "FIX frame exceeds field limit");
    fields.push_back(field);
    for (const auto &pair : binary_fields) {
      if (field.tag == pair.data)
        throw Error(Errc::invalid_input, "FIX data tag requires its preceding length");
      if (field.tag == pair.length) {
        if (fields.size() >= max_fix_fields - 1)
          throw Error(Errc::capacity, "FIX frame exceeds field limit");
        if (take_tag(input) != pair.data)
          throw Error(Errc::invalid_input, "FIX length followed by wrong data tag");
        fields.push_back({pair.data, take_value(input, decimal(field.value))});
        break;
      }
    }
  }
  fields.push_back({10, checksum});
  return fields;
}
} // namespace hivedb
