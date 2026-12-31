// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/mirrored_writer.hpp>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <unistd.h>

namespace {
using namespace hivedb;
namespace fs = std::filesystem;
using U = std::uint64_t;

void check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}

void expect(Errc code, auto operation) {
  try {
    operation();
  } catch (const Error &e) {
    if (e.code() == code)
      return;
    throw;
  }
  throw std::runtime_error("expected failure");
}

struct Scratch {
  fs::path path;
  Scratch() {
    auto pattern = (fs::temp_directory_path() / "hive-mirror-XXXXXXXX").string();
    if (!::mkdtemp(pattern.data()))
      throw std::runtime_error("cannot create test directory");
    path = pattern;
  }
  ~Scratch() {
    std::error_code ignore;
    fs::remove_all(path, ignore);
  }
};

void exercise(const fs::path &dir) {
  constexpr MirrorHead empty{143, 7, 2, 0, 0, {}};
  constexpr std::array<Row, 2> first{{{1, 10, 50, 3}, {2, 8, 49, -4}}};
  constexpr std::array<Row, 1> second{{{3, 7, 59, 0}}};
  const auto a = dir / "a", b = dir / "b";
  for (const auto &file : {a, b})
    create(file, empty.stream, empty.epoch, empty.file_id);
  const auto endpoint = [&](const fs::path &path, std::string peer) -> MirrorEndpoint {
    return [path, peer](const MirrorHead &h, U id, std::span<const Row> rows) {
      return append_mirror_replica(path, peer, h, id, rows);
    };
  };
  const auto left = endpoint(a, "A"), right = endpoint(b, "B");
  expect(Errc::invalid_input, [&] { MirroredWriter bad(empty, "A", "A"); });
  MirroredWriter writer(empty, "A", "B");
  MirrorEndpoint offline = [](const MirrorHead &, U, std::span<const Row>) -> MirrorAck {
    throw Error(Errc::outcome_unknown, "replica unavailable");
  };
  expect(Errc::outcome_unknown, [&] { (void)writer.append(100, first, left, offline); });
  check(writer.head() == empty && open_snapshot(a).generation() == 1 &&
            open_snapshot(b).generation() == 0,
        "partial append published a mirrored result");
  auto changed = first;
  changed[1].exchange_ns++;
  expect(Errc::conflict, [&] { (void)writer.append(100, changed, left, right); });
  expect(Errc::conflict, [&] { (void)writer.append(101, first, left, right); });
  expect(Errc::conflict, [&] { (void)writer.append(100, first, left, left); });
  check(writer.head() == empty, "alias advanced mirror");
  const auto lost = [&](const MirrorHead &h, U id, std::span<const Row> rows) -> MirrorAck {
    (void)right(h, id, rows);
    throw Error(Errc::outcome_unknown, "reply lost after durable append");
  };
  expect(Errc::outcome_unknown, [&] { (void)writer.append(100, first, left, lost); });
  check(writer.head() == empty && open_snapshot(b).generation() == 1,
        "lost response advanced mirror");

  // Restart from the original durable intent. Every native endpoint reconciles
  // the sync boundary, and no replay creates a second generation.
  MirroredWriter resumed(empty, "A", "B");
  expect(Errc::conflict, [&] { (void)resumed.append(100, changed, left, right); });
  MirroredWriter valid(empty, "A", "B");
  const auto r = valid.append(100, first, left, right);
  check(r.generation == 1 && valid.head().root == r.root && resolve(a, empty.file_id, 100) == r &&
            resolve(b, empty.file_id, 100) == r,
        "retry did not recover the identical durable receipt on both stores");

  const auto ack1 = left(empty, 100, first);
  const auto ack2 = right(empty, 100, first);
  const auto reply = [](const MirrorAck &ack) -> MirrorEndpoint {
    return [ack](const MirrorHead &, U, std::span<const Row>) { return ack; };
  };
  const auto reject = [&](auto mutate) {
    auto bad = ack2;
    mutate(bad);
    MirroredWriter verifier(empty, "A", "B");
    expect(Errc::conflict, [&] { (void)verifier.append(100, first, reply(ack1), reply(bad)); });
    check(verifier.head() == empty, "invalid acknowledgement advanced mirror");
  };
  reject([](auto &ack) { ack.peer = "A"; });
  reject([](auto &ack) { ++ack.head.file_id; });
  reject([](auto &ack) { ++ack.head.stream; });
  reject([](auto &ack) { ++ack.head.epoch; });
  reject([](auto &ack) { ++ack.receipt.request_id; });
  reject([](auto &ack) { ++ack.receipt.generation; });
  reject([](auto &ack) { ++ack.receipt.first_seq; });
  reject([](auto &ack) { ++ack.receipt.last_seq; });
  reject([](auto &ack) { ack.head.root[0] ^= 1; });
  reject([](auto &ack) {
    ack.receipt.root[0] ^= 1;
    ack.head.root = ack.receipt.root;
  });
  reject([](auto &ack) { ack.input_digest[0] ^= 1; });

  const auto old = valid.head();
  const auto wrong_file = dir / "different-epoch";
  create(wrong_file, empty.stream, empty.epoch + 1, empty.file_id);
  expect(Errc::stale_head, [&] { (void)endpoint(wrong_file, "B")(empty, 100, first); });
  check(open_snapshot(wrong_file).generation() == 0, "foreign epoch was mutated");
  const auto next = valid.append(101, second, left, right);
  expect(Errc::stale_head, [&] { (void)left(empty, 100, first); });
  auto wrong_parent = old;
  wrong_parent.root[0] ^= 1;
  expect(Errc::conflict, [&] { (void)left(wrong_parent, 101, second); });
  check(next.generation == 2 && next.first_seq == 3 && open_snapshot(a).root() == next.root &&
            open_snapshot(b).root() == next.root,
        "replayed history diverged at next publication");
}
} // namespace

int main() {
  try {
    Scratch dir;
    exercise(dir.path);
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
