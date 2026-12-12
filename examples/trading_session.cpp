// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/records.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace hivedb;

// Application-defined fields. Each event links to the event that prompted it.
enum Column : std::uint64_t { event = 1, id, source, symbol, price, quantity, reason };
constexpr std::array<std::string_view, 7> labels{
    "event", "id", "source", "symbol", "price", "quantity", "reason"};

std::string encode(std::initializer_list<WideField> fields) {
  return encode_wide(labels.size(), fields);
}

void run(const std::filesystem::path &directory) {
  constexpr std::uint64_t file_id = 42;
  create_records(directory, /*stream=*/7, /*epoch=*/1, file_id);

  // Synthetic inputs only. The decision and order have no exchange timestamp.
  // Keep the encoded strings alive while the records borrow their bytes.
  const auto quote = encode({{event, "ask"}, {id, "Q1"}, {symbol, "DEMO"},
                             {price, "20.05"}, {quantity, "100"}});
  const auto decision = encode({{event, "buy"}, {id, "D1"}, {source, "Q1"}, {symbol, "DEMO"},
                                {quantity, "10"}, {reason, "ask at or below 20.05"}});
  const auto order = encode({{event, "limit-buy"}, {id, "O1"}, {source, "D1"}, {symbol, "DEMO"},
                             {price, "20.05"}, {quantity, "10"}});
  const auto fill = encode({{event, "fill"}, {id, "F1"}, {source, "O1"}, {symbol, "DEMO"},
                            {price, "20.04"}, {quantity, "10"}});
  const std::array<Record, 4> events{{
      {RecordKind::wide, 1'000, 950, quote},
      {RecordKind::wide, 1'050, std::nullopt, decision},
      {RecordKind::wide, 1'100, std::nullopt, order},
      {RecordKind::wide, 1'300, 1'250, fill},
  }};

  Digest root{};
  {
    RecordSession writer(directory, file_id);
    std::uint64_t request = 1;
    for (const auto &row : events) {
      const auto receipt = writer.append(root, request++, {&row, 1});
      root = receipt.root;
    }
  }

  // Pin the reopened manifest to the final acknowledgement. A scan verifies
  // each referenced object before passing its records to the callback.
  OpenOptions options;
  options.expected_file_id = file_id;
  options.expected_root = root;
  const RecordSnapshot capture(directory, options);
  std::size_t seen = 0;
  capture.scan([&](std::uint64_t sequence, const Record &row) {
    const auto &expected = events.at(seen++);
    if (sequence != seen || row.kind != expected.kind || row.ingress_ns != expected.ingress_ns ||
        row.exchange_ns != expected.exchange_ns || row.payload != expected.payload)
      throw std::runtime_error("replayed event differs from capture");
    const auto fields = decode_wide(row.payload);
    std::cout << sequence << " ingress_ns=" << row.ingress_ns;
    if (row.exchange_ns)
      std::cout << " exchange_ns=" << *row.exchange_ns;
    for (const auto &field : fields.fields)
      std::cout << ' ' << labels.at(field.position - 1) << '=' << field.value;
    std::cout << '\n';
  });
  if (seen != events.size())
    throw std::runtime_error("incomplete replay");
  std::cout << "Verified " << seen << " events, root=" << hex(root) << '\n';
}
} // namespace

int main(int argc, char **argv) try {
  if (argc != 2) {
    std::cerr << "Usage: trading_session NEW_DIRECTORY\n";
    return 2;
  }
  run(argv[1]);
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
