// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <array>
#include <fstream>
#include <hivedb/records.hpp>
#include <hivedb/writer.hpp>
#include <iostream>
#ifdef _WIN32
#include <random>
#else
#include <unistd.h>
#endif

namespace {
using namespace hivedb;
namespace fs = std::filesystem;
using U = std::uint64_t;

void check(bool value) {
  if (!value)
    throw std::runtime_error("record invariant failed");
}
void expect(Errc code, auto operation) {
  try {
    operation();
  } catch (const Error &error) {
    if (code == error.code())
      return;
    throw;
  }
  throw std::runtime_error("operation should have failed");
}

void check_wide() {
  constexpr std::array<WideField, 3> fields{
      {{1, ""}, {17, "x"}, {max_logical_width, std::string_view("\0\n", 2)}}};
  const auto wire = encode_wide(max_logical_width, fields);
  const auto view = decode_wide(wire);
  check(view.width == max_logical_width && std::ranges::equal(view.fields, fields));
  check(view.at(1) && view.at(1)->empty() && !view.at(2));
  check(view.at(max_logical_width) == fields.back().value);
  expect(Errc::invalid_input, [&] { (void)view.at(0); });
  expect(Errc::invalid_input, [&] { (void)encode_wide(3, fields); });
  expect(Errc::invalid_input, [&] { (void)encode_wide(max_logical_width + 1, {}); });
  expect(Errc::invalid_input, [&] { (void)encode_wide(2, std::array{fields[0], fields[0]}); });
  for (std::size_t i = 0; i < wire.size(); ++i)
    expect(Errc::invalid_input, [&] { (void)decode_wide(std::string_view(wire).substr(0, i)); });
  for (const std::size_t offset : {16, 24, 32}) {
    auto changed = wire;
    changed.replace(offset, 8, 8, '\xff');
    expect(Errc::invalid_input, [&] { (void)decode_wide(changed); });
  }
  expect(Errc::invalid_input, [&] { (void)decode_wide(wire + "x"); });
}

void check_store(const fs::path &dir) {
  create_records(dir, 44, 2, 99);
  expect(Errc::conflict, [&] { create_records(dir, 44, 2, 99); });
  const auto binary = encode_wide(4, {});
  const Record record{RecordKind::wide, 1, std::nullopt, binary};
  const std::array batch{record, record, record};
  const auto first = append_records(dir, 99, {}, 10, batch);
  const RecordSnapshot pin(dir);
  check(first.first_seq == 1 && first.last_seq == 3 && pin.size() == 3);
  const std::array next{Record{RecordKind::wide, 1, 0, binary}};
  expect(Errc::conflict, [&] { append_records(dir, 99, {}, 10, next); });
  expect(Errc::stale_head, [&] { append_records(dir, 99, {}, 11, next); });
  expect(Errc::stale_head, [&] { append_records(dir, 100, first.root, 11, next); });
  expect(Errc::invalid_input, [&] {
    append_records(dir, 99, first.root, 11,
                   std::array{record, Record{RecordKind::fix, 0, 0, "malformed"}});
  });
  const auto second = append_records(dir, 99, first.root, 11, next);
  check(second.first_seq == 4 && second.last_seq == 4 && pin.size() == 3);
  check(resolve_records(dir, 99, 10) == first && resolve_records(dir, 99, 11) == second);
  check(append_records(dir, 99, {}, 10, batch) == first);
  expect(Errc::conflict, [&] { append_records(dir, 99, second.root, 10, batch); });
  U visits = 0;
  RecordSnapshot(dir).scan(
      [&](U seq, const Record &row) {
        check(seq == 3 + visits++ && row.payload == binary &&
              row.exchange_ns.has_value() == (seq == 4));
      },
      3, 4);
  check(visits == 2);
  // An orphan object is outside the manifest. A corrupt referenced object must fail closed.
  std::ofstream(dir / "unpublished.hvr") << "orphan";
  check(RecordSnapshot(dir).size() == 4);
  for (const auto &item : fs::directory_iterator(dir)) {
    if (item.path().extension() == ".hvr" && item.path().filename() != "unpublished.hvr")
      std::ofstream(item.path(), std::ios::binary | std::ios::app) << 'x';
  }
  expect(Errc::corrupt, [&] { pin.scan([](U, const Record &) {}); });
  expect(Errc::corrupt, [&] { (void)resolve_records(dir, 99, 10); });
  expect(Errc::corrupt, [&] { append_records(dir, 99, {}, 10, batch); });

  const auto malformed = dir / "malformed";
  create_records(malformed, 4, 9, 6);
  const auto path = malformed / "manifest.hive";
  const auto rows = pin.manifest().rows();
  const auto r = append(path, 6, {}, 1, rows.first(1));
  append(path, 6, r.root, 2,
         std::array{rows[1], Row{3, rows[0].ingress_ns, 0, 0}, Row{4, 5, 0, 0}});
  expect(Errc::corrupt, [&] { (void)RecordSnapshot(malformed); });
}

void check_incremental(const fs::path &dir) {
  create_records(dir, 1, 1, 42);
  constexpr auto heartbeat = "8=FIX.4.4\0019=5\00135=0\00110=163\001";
  const std::array batch{Record{RecordKind::fix, 17, 0, heartbeat}};
  Receipt original;
  {
    RecordSession session(dir, 42);
    expect(Errc::busy, [&] { RecordSession another(dir, 42); });
    original = session.append({}, 1, batch);
    ValidationStats validation;
    const auto second = session.append(original.root, 2, batch, &validation);
    check(second.first_seq == 2 && second.last_seq == 2);
    if (validation.mode == "session")
      check(validation.data_bytes <= 12288);
    check(session.append({}, 1, batch) == original);
    check(session.append(second.root, 3, batch).generation == 3);
    std::cout << "second manifest append " << validation.mode << " bytes=" << validation.data_bytes
              << '\n';
  }
  check(append_records(dir, 42, {}, 1, batch) == original);
  check(RecordSnapshot(dir).size() == 3);
}

void check_as_of(const fs::path &path) {
  create(path, 4, 2, 8);
  const auto head = append(path, 8, {}, 1, std::array{Row{1, 1, INT64_MIN, 5}, Row{2, 2, 7, 7}});
  append(path, 8, head.root, 2, std::array{Row{3, 3, 6, 8}, Row{4, 4, 7, 9}});
  const auto snap = open_snapshot(path);
  check(!snap.as_of(7, 0));
  check(snap.as_of(7, 3)->value == 7 && snap.as_of(7, 4)->value == 9);
  check(snap.as_of(6, 3, 0)->value == 8 && !snap.as_of(6, 2, 1));
  check(!snap.as_of(INT64_MAX, 1, UINT64_MAX - 1));
  check(snap.as_of(INT64_MAX, 1, UINT64_MAX)->value == 5);
}
} // namespace

int main() {
#ifdef _WIN32
  const auto temp = fs::temp_directory_path() / ("hive-records-" + std::to_string(std::random_device{}()));
  if (!fs::create_directory(temp))
    return 1;
#else
  auto temp = (fs::temp_directory_path() / "hive-records-XXXXXXXX").string();
  if (!::mkdtemp(temp.data()))
    return 1;
#endif
  int status = 0;
  try {
    check_wide();
    check_store(fs::path(temp) / "records");
    check_incremental(fs::path(temp) / "incremental");
    check_as_of(fs::path(temp) / "ticks");
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    status = 1;
  }
  fs::remove_all(temp);
  return status;
}
