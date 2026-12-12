// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/writer.hpp>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace hivedb;
namespace fs = std::filesystem;
constexpr std::array<Row, 3> first{{{1, 1000, 100, 12}, {2, 1000, 90, 24}, {3, 999, 100, 24}}};
constexpr std::array<Row, 2> next{{{4, 1005, 80, -5}, {5, 1007, 130, 12}}};

void exercise(const fs::path &file) {
  create(file, 7, 1, 42);
  const Receipt ack{9, 1, 1, 3,
                    parse_digest("8d63d2e5b994752811ebd4a19f7cef5d0de357bdbe1d881a2450824de63f0b96")};
  const auto pid = fork();
  if (pid < 0)
    throw std::runtime_error("fork failed");
  if (pid == 0) {
    try {
      AppendSession writer(file, 42);
      if (writer.append({}, 9, first) == ack)
        std::raise(SIGKILL); // Die with the writer lock held after a successful publication.
    } catch (...) {
    }
    _exit(1);
  }

  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != pid || !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)
    throw std::runtime_error("writer did not reach the post-commit interruption");
  if (resolve(file, 42, 9) != ack)
    throw std::runtime_error("acknowledged receipt lost on restart");

  Receipt second;
  {
    AppendSession writer(file, 42);
    second = writer.append(ack.root, 10, next);
    if (writer.append({}, 9, first) != ack)
      throw std::runtime_error("retry lost original receipt");
    auto changed = first;
    ++changed[0].value;
    try {
      (void)writer.append({}, 9, changed);
      throw std::runtime_error("changed retry accepted");
    } catch (const Error &e) {
      if (e.code() != Errc::conflict)
        throw;
    }
  }
  const auto snap = open_snapshot(file);
  if (snap.degraded() || snap.generation() != 2 || snap.rows().size() != 5 ||
      snap.resolve(9) != ack || snap.resolve(10) != second || snap.root() != second.root ||
      hex(snap.logical_digest()) !=
          "08762e4c3592dc75db5114d5d5342398b4c5f26b3b1f88be9b756404dc17356f")
    throw std::runtime_error("reopened history mismatch after retries");
}
} // namespace

int main() try {
  auto dir = (fs::temp_directory_path() / "hivedb-test-XXXXXX").string();
  if (!mkdtemp(dir.data()))
    throw std::runtime_error("cannot create test directory");
  exercise(fs::path(dir) / "ticks.hive");
  fs::remove_all(dir);
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
