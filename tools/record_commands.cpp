// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "record_commands.hpp"
#include "batch_input.hpp"
#include <hivedb/fix.hpp>
#include <hivedb/records.hpp>

#include <algorithm>
#include <array>
#include <iostream>

namespace hive {
namespace {
using namespace hive::input;
using namespace hivedb;
using Args = std::span<char *const>;

#ifndef HIVEDB_READER_ONLY
std::string wide_row(U64 width, Text rest) {
  std::vector<WideField> fields;
  while (!rest.empty()) {
    if (fields.size() == max_present_fields)
      throw Error(Errc::capacity, "wide field count limit");
    const auto newline = rest.find('\n');
    const auto line = rest.substr(0, newline);
    const auto tab = line.find('\t');
    if (tab == Text::npos)
      invalid("wide TSV expects position, tab and value");
    fields.push_back({id(line.substr(0, tab), "column position"), line.substr(tab + 1)});
    rest.remove_prefix(newline == Text::npos ? rest.size() : newline + 1);
  }
  return encode_wide(width, fields);
}

// Locate concatenated messages using BodyLength. A DATA field may itself contain SOH or "10=".
Text take_frame(Text &rest) {
  const auto begin = rest.find('\x01');
  if (begin == Text::npos || !rest.substr(begin + 1).starts_with("9="))
    invalid("missing FIX BodyLength");
  const auto end = rest.find('\x01', begin + 3);
  if (end == Text::npos)
    invalid("truncated FIX length");
  const auto length = number<std::uint32_t>(rest.substr(begin + 3, end - begin - 3), "BodyLength");
  constexpr auto trailer = 7;
  if (rest.size() - end - 1 < U64(length) + trailer)
    invalid("truncated FIX message");
  const auto frame = rest.substr(0, end + 1 + length + trailer);
  rest.remove_prefix(frame.size());
  return frame;
}

void append_input(Args args, bool fix) {
  const auto file = id(args[2], "file ID");
  const auto parent = Text(args[3]) == "empty" ? Digest{} : parse_digest(args[3]);
  const auto request = id(args[4], "request ID");
  const auto ingress = number<I64>(args[5], "ingress_ns");
  std::optional<I64> exchange;
  if (Text(args[6]) != "-")
    exchange = number<I64>(args[6], "exchange_ns");
  auto data = input_bytes(args.back(), max_record_batch_bytes, fix ? "FIX" : "TSV");
  std::vector<Record> records;
  if (fix) {
    Text rest = data;
    while (!rest.empty()) {
      if (records.size() == max_batch_rows)
        throw Error(Errc::capacity, "too many FIX messages");
      records.push_back({RecordKind::fix, ingress, exchange, take_frame(rest)});
    }
  } else {
    data = wide_row(id(args[7], "logical width"), data);
    records.push_back({RecordKind::wide, ingress, exchange, data});
  }
  const auto receipt = append_records(input_path(args[1]), file, parent, request, records);
  std::cout << "committed file_id=" << file << " request_id=" << request
            << " generation=" << receipt.generation << " first_seq=" << receipt.first_seq
            << " last_seq=" << receipt.last_seq << " root=" << hex(receipt.root) << '\n';
}

#endif

void write_bytes(Text bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::array<char, 8192> buffer;
  while (!bytes.empty()) {
    auto part = bytes.substr(0, buffer.size() / 2);
    std::size_t n = 0;
    for (const char ch : part) {
      auto b = static_cast<unsigned char>(ch);
      buffer[n++] = digits[b >> 4];
      buffer[n++] = digits[b & 15];
    }
    std::cout.write(buffer.data(), static_cast<std::streamsize>(n));
    if (!std::cout)
      throw Error(Errc::io, "COPY output failed");
    bytes.remove_prefix(part.size());
  }
}

// COPY text removes one level of escaping. PostgreSQL's array parser removes another.
void copy_row(const Snapshot &source, U64 seq, I64 ingress, std::optional<I64> exchange, Text kind,
              Text raw, U64 width, const auto &fields, auto key) {
  if (raw.size() > 200ULL * 1024 * 1024)
    throw Error(Errc::capacity, "record exceeds PostgreSQL text COPY projection limit");
  std::cout << source.stream() << '\t' << source.epoch() << '\t' << source.file_id() << '\t' << seq
            << '\t' << ingress << '\t';
  if (exchange)
    std::cout << *exchange;
  else
    std::cout << "\\N";
  std::cout << '\t' << kind << "\t\\\\x";
  write_bytes(raw);
  std::cout << "\t{";
  for (std::size_t i = 0; i < fields.size(); ++i)
    std::cout << (i ? "," : "") << (fields[i].*key);
  std::cout << "}\t{";
  for (std::size_t i = 0; i < fields.size(); ++i) {
    std::cout << (i ? "," : "") << R"("\\\\x)";
    write_bytes(fields[i].value);
    std::cout << '"';
  }
  std::cout << "}\t" << width << '\n';
}

void pg_copy(const std::filesystem::path &path) {
  if (std::filesystem::is_directory(path)) {
    RecordSnapshot store(path);
    store.scan([&](U64 seq, const Record &record) {
      if (record.kind == RecordKind::fix) {
        const auto fields = parse_fix(record.payload);
        copy_row(store.manifest(), seq, record.ingress_ns, record.exchange_ns, "fix",
                 record.payload, fields.size(), fields, &FixField::tag);
      } else {
        const auto row = decode_wide(record.payload);
        copy_row(store.manifest(), seq, record.ingress_ns, record.exchange_ns, "wide",
                 record.payload, row.width, row.fields, &WideField::position);
      }
    });
    return;
  }
  const auto store = open_snapshot(path);
  if (store.version() != 2 || store.degraded())
    throw Error(Errc::unsupported_feature, "COPY requires an intact D02 file");
  if (path.filename() == "manifest.hive" && !store.rows().empty() &&
      store.rows().front().ingress_ns == 0x3152445245564948)
    invalid("use the record directory for COPY");
  for (const auto &row : store.rows()) {
    const auto decimal = std::to_string(row.value);
    const std::array<WideField, 1> value{{{1, decimal}}};
    copy_row(store, row.arrival_seq, row.ingress_ns, row.exchange_ns, "tick", decimal, 1, value,
             &WideField::position);
  }
}

void read_record(Args args) {
  const RecordSnapshot store(input_path(args[1]));
  const auto seq = id(args[2], "arrival sequence");
  if (seq > store.size())
    invalid("record past end");
  store.scan(
      [&](U64, const Record &r) {
        Text value = r.payload;
        if (args.size() == 4) {
          const auto pos = id(args[3], "position");
          if (r.kind == RecordKind::fix) {
            auto fields = parse_fix(r.payload);
            if (pos > fields.size())
              invalid("FIX ordinal past end");
            value = fields[pos - 1].value;
          } else {
            auto field = decode_wide(r.payload).at(pos);
            if (!field)
              invalid("wide position is absent");
            value = *field;
          }
        }
        std::cout.write(value.data(), static_cast<std::streamsize>(value.size()));
      },
      seq, seq);
}
} // namespace

bool record_command(Args args) {
  const Text command = args[0];
#ifndef HIVEDB_READER_ONLY
  if (command == "record-create" && args.size() == 5) {
    create_records(input_path(args[1]), id(args[2], "stream"), id(args[3], "epoch"), id(args[4], "file ID"));
    return true;
  } else if (command == "append-fix" && args.size() == 8) {
    append_input(args, true);
    return true;
  } else if (command == "append-wide" && args.size() == 9) {
    append_input(args, false);
    return true;
  }
#endif
  if (command == "record-verify" && args.size() == 2) {
    RecordSnapshot store(input_path(args[1]));
    store.scan([](U64, const Record &) {});
    std::cout << "verified file_id=" << store.manifest().file_id() << " records=" << store.size()
              << " generation=" << store.manifest().generation()
              << " root=" << hex(store.manifest().root()) << '\n';
  } else if (command == "record-read" && (args.size() == 3 || args.size() == 4)) {
    read_record(args);
  } else if (command == "pg-copy" && args.size() == 2) {
    pg_copy(input_path(args[1]));
  } else {
    return false;
  }
  return true;
}
} // namespace hive
