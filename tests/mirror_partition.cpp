// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
// Cooperating POSIX processes on one host, each with its own disk opens.
// Socket barriers control ordering without imposing a winner or using sleeps.
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <hivedb/mirror_recovery.hpp>
#include <iostream>
#include <sys/socket.h>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>

namespace {
using namespace hivedb;
namespace fs = std::filesystem;
using U = std::uint64_t;
using Batch = std::array<Row, 32>;
constexpr MirrorHead data_start{910, 7, 1, 0, 0, {}};
constexpr MirrorHead term_start{911, 7, 1, 0, 0, {}};
constexpr int lost_reply = 78;
constexpr int rounds = 16;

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
  throw std::runtime_error("unsafe transition was accepted");
}

struct Scratch {
  fs::path dir;
  Scratch() {
    auto path = (fs::temp_directory_path() / "hive-partition-XXXXXXXX").string();
    check(::mkdtemp(path.data()), "create private scratch directory");
    dir = path;
  }
  ~Scratch() {
    std::error_code ignore;
    fs::remove_all(dir, ignore);
  }
};

// Private test records stay within one host and ABI.
template <typename T> void transfer(int fd, T &value, bool writing) {
  static_assert(std::is_trivially_copyable_v<T>);
  auto *p = reinterpret_cast<char *>(&value);
  for (std::size_t left = sizeof(T); left;) {
    const auto n = writing ? ::write(fd, p, left) : ::read(fd, p, left);
    if (n < 0 && errno == EINTR)
      continue;
    check(n > 0, "short local witness or coordinator exchange");
    p += n;
    left -= static_cast<std::size_t>(n);
  }
}

template <typename T> void put(int fd, T value) { transfer(fd, value, true); }
template <typename T> T take(int fd) {
  T value{};
  transfer(fd, value, false);
  return value;
}

enum class Event { blocked, release, released, race, won, lost, promote, write, retry, checked };
void await_event(int fd, Event wanted) {
  check(take<Event>(fd) == wanted, "unexpected coordinator event");
}

struct Process {
  pid_t pid;
  int fd;
  explicit Process(auto body) {
    int ends[2];
    check(::socketpair(AF_UNIX, SOCK_STREAM, 0, ends) == 0, "create local channel");
    pid = ::fork();
    check(pid >= 0, "fork coordinator");
    if (!pid) {
      ::close(ends[0]);
      try {
        body(ends[1]);
        ::_exit(0);
      } catch (const std::exception &e) {
        std::cerr << "coordinator: " << e.what() << '\n';
        ::_exit(1);
      }
    }
    ::close(ends[1]);
    fd = ends[0];
  }
  Process(const Process &) = delete;
  Process &operator=(const Process &) = delete;

  int reap() {
    int status{};
    while (::waitpid(pid, &status, 0) < 0) {
      if (errno != EINTR) {
        pid = -1;
        return -1;
      }
    }
    pid = -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  ~Process() {
    if (pid > 0) {
      ::kill(pid, SIGKILL);
      (void)reap();
    }
    ::close(fd);
  }
};

struct Reply {
  Receipt data, term;
};
struct Intent {
  MirrorHead anchor, parent;
  Digest logical;
  Reply restored;
  U id;
  Batch rows;
};

fs::path intent_path(const fs::path &dir, U id) { return dir / ("intent-" + std::to_string(id)); }

// The client keeps each immutable term anchor and data intent separately
// from the term journal. The oracle is an independent single-copy replay.
Receipt prepare(const fs::path &dir, U id, const MirrorHead &anchor, const Reply &restored = {}) {
  const auto oracle = open_snapshot(dir / "oracle");
  const MirrorHead parent{oracle.file_id(),    oracle.stream(),      oracle.epoch(),
                          oracle.generation(), oracle.rows().size(), oracle.root()};
  Intent intent{anchor, parent, oracle.logical_digest(), restored, id, {}};
  for (U i = 0; i < intent.rows.size(); ++i) {
    const auto n = parent.last_seq + i + 1;
    const auto t = static_cast<std::int64_t>(n);
    intent.rows[i] = {n, t * 19, t - 50, -t};
  }
  const int fd = ::open(intent_path(dir, id).c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  check(fd >= 0, "create independent intent");
  put(fd, intent);
  check(::fsync(fd) == 0 && ::close(fd) == 0, "sync independent intent");
  const int root = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  check(root >= 0 && ::fsync(root) == 0 && ::close(root) == 0, "sync witness directory");
  return append(dir / "oracle", parent.file_id, parent.root, id, intent.rows);
}

Intent load(const fs::path &dir, U id) {
  const int fd = ::open(intent_path(dir, id).c_str(), O_RDONLY | O_NOFOLLOW);
  check(fd >= 0, "open independent intent");
  const auto intent = take<Intent>(fd);
  check(::close(fd) == 0 && intent.id == id && intent.parent.generation + 1 == id,
        "wrong client witness");
  return intent;
}

MirrorRecoveryPlan plan_for(const fs::path &dir, const Intent &intent, const std::string &target) {
  const bool first = intent.id == 1;
  const std::string survivor = first ? "B" : "C";
  return {intent.parent,
          intent.logical,
          intent.id,
          intent.id + 1,
          intent.id,
          mirror_pending_digest(intent.parent, intent.id, intent.rows),
          first ? "A" : "B",
          survivor,
          target,
          dir / survivor,
          dir / target};
}

Receipt apply(const LocalMirrorGrant &grant, const Intent &intent) {
  check(grant.receipt() == intent.restored.term, "journal differs from independent anchor");
  return append_granted_mirror(grant, intent.restored.data, intent.parent, intent.id, intent.rows);
}

void original(const fs::path &dir, int fd) {
  const auto intent = load(dir, 1);
  const auto plan = plan_for(dir, intent, "C");
  {
    LocalMirrorGrant grant(dir / "terms", intent.anchor, plan, intent.rows);
    const auto restored = recover_mirror(plan, intent.rows, std::cref(grant));
    put(fd, Reply{restored, grant.receipt()});
    await_event(fd, Event::release);
  }
  put(fd, Event::released);
  // Delayed coordinator still holds the original immutable intent. It must
  // not resume the old term even after the winning process has exited.
  await_event(fd, Event::retry);
  expect(Errc::stale_head,
         [&] { LocalMirrorGrant stale(dir / "terms", intent.anchor, plan, intent.rows); });
}

void contender(const fs::path &dir, int fd, const std::string &peer) {
  const auto intent = load(dir, 2);
  const auto plan = plan_for(dir, intent, peer);
  const auto claim = [&] {
    return std::make_unique<LocalMirrorGrant>(dir / "terms", intent.anchor, plan, intent.rows);
  };
  expect(Errc::busy, claim);
  put(fd, Event::blocked);
  await_event(fd, Event::race);
  std::unique_ptr<LocalMirrorGrant> grant;
  try {
    grant = claim();
  } catch (const Error &e) {
    if (e.code() != Errc::busy)
      throw;
    put(fd, Event::lost);
    await_event(fd, Event::retry);
    // The lock is now free but a different assignment won this same term.
    expect(Errc::conflict, claim);
    return;
  }
  put(fd, Event::won);
  await_event(fd, Event::promote);
  const auto restored = recover_mirror(plan, intent.rows, std::cref(*grant));
  put(fd, Reply{restored, grant->receipt()});
  await_event(fd, Event::write);
  const auto next = load(dir, 3);
  check(next.restored.data == restored, "client advanced a different recovery");
  const auto committed = apply(*grant, next);
  check(committed.request_id == next.id, "unexpected fresh receipt");
  ::_exit(lost_reply); // Both copies durable. No reply reaches the client.
}

void restart(const fs::path &dir, int fd, const std::string &peer) {
  const auto intent = load(dir, 2);
  const auto plan = plan_for(dir, intent, peer);
  const LocalMirrorGrant grant(dir / "terms", intent.anchor, plan, intent.rows);
  auto next = load(dir, 3);
  ++next.rows.front().value;
  expect(Errc::conflict, [&] { (void)apply(grant, next); });
  put(fd, apply(grant, load(dir, 3)));
  for (auto code : {Errc::io, Errc::corrupt, Errc::stale_head}) {
    await_event(fd, Event::write);
    const auto fresh = load(dir, 4);
    expect(code, [&] { (void)apply(grant, fresh); });
    put(fd, Event::checked);
  }
}

void verify(const fs::path &path, const Snapshot &expected) {
  const auto image = open_snapshot(path);
  check(!image.degraded() && image.root() == expected.root() &&
            image.logical_digest() == expected.logical_digest() &&
            std::ranges::equal(image.rows(), expected.rows()) &&
            std::ranges::equal(image.receipts(), expected.receipts()),
        "replica diverged from independent replay");
}

void trial(bool reverse) {
  Scratch scratch;
  const auto &dir = scratch.dir;
  for (const auto &peer : {"B", "oracle"})
    create(dir / peer, data_start.stream, data_start.epoch, data_start.file_id);
  create(dir / "terms", term_start.stream, term_start.epoch, term_start.file_id);
  const auto one = prepare(dir, 1, term_start);
  Process old([&](int fd) { original(dir, fd); });
  const auto first = take<Reply>(old.fd);
  check(first.data == one && first.term.request_id == 2, "wrong first term");
  const auto retired = open_snapshot(dir / "oracle");
  const MirrorHead anchor{term_start.file_id,    term_start.stream,   term_start.epoch,
                          first.term.generation, first.term.last_seq, first.term.root};
  const auto two = prepare(dir, 2, anchor);
  Process d([&](int fd) { contender(dir, fd, "D"); });
  Process e([&](int fd) { contender(dir, fd, "E"); });
  for (auto *p : {&d, &e})
    await_event(p->fd, Event::blocked);
  put(old.fd, Event::release);
  await_event(old.fd, Event::released);
  put(reverse ? e.fd : d.fd, Event::race);
  put(reverse ? d.fd : e.fd, Event::race);
  const auto a = take<Event>(d.fd), b = take<Event>(e.fd);
  check((a == Event::won && b == Event::lost) || (b == Event::won && a == Event::lost),
        "there must be exactly one active successor");
  auto &winner = a == Event::won ? d : e;
  auto &loser = a == Event::won ? e : d;
  const std::string peer = a == Event::won ? "D" : "E", other = a == Event::won ? "E" : "D";
  put(winner.fd, Event::promote);
  const auto second = take<Reply>(winner.fd);
  check(second.data == two && second.term.request_id == 3, "wrong winning term");
  const auto three = prepare(dir, 3, anchor, second);
  put(winner.fd, Event::write);
  check(winner.reap() == lost_reply, "winner did not exit at lost reply");
  char unexpected{};
  check(::read(winner.fd, &unexpected, 1) == 0, "client received a reply");
  for (auto *p : {&old, &loser}) {
    put(p->fd, Event::retry);
    check(p->reap() == 0, "stale or competing term admitted");
  }
  const auto prior = open_snapshot(dir / "oracle");
  for (const auto &path : {dir / "C", dir / peer})
    verify(path, prior);
  Process resumed([&](int fd) { restart(dir, fd, peer); });
  check(take<Receipt>(resumed.fd) == three, "lost reply did not replay exactly");
  const auto four = prepare(dir, 4, anchor, second);
  const auto refuse = [&] {
    put(resumed.fd, Event::write);
    await_event(resumed.fd, Event::checked);
  };
  // Exercise each refusal against the same witnessed fourth request.
  const auto saved = dir / "offline";
  fs::rename(dir / peer, saved);
  refuse();
  verify(dir / "C", prior);
  fs::rename(saved, dir / peer);
  fs::rename(dir / "C", saved);
  fs::copy_file(saved, dir / "C");
  {
    std::fstream file(dir / "C", std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(8192);
    file.put('\x7f');
    file.close();
    check(file.good(), "corrupt disposable survivor");
  }
  refuse();
  verify(dir / peer, prior);
  fs::remove(dir / "C");
  fs::rename(saved, dir / "C");
  fs::rename(dir / "terms", saved);
  refuse();
  check(resumed.reap() == 0, "revoked grant did not fail closed");
  for (const auto &path : {dir / "C", dir / peer})
    verify(path, prior);
  fs::rename(saved, dir / "terms");
  Process final_owner([&](int fd) {
    const auto intent = load(dir, 2);
    const auto plan = plan_for(dir, intent, peer);
    LocalMirrorGrant grant(dir / "terms", intent.anchor, plan, intent.rows);
    put(fd, apply(grant, load(dir, 4)));
  });
  check(take<Receipt>(final_owner.fd) == four && final_owner.reap() == 0,
        "restart did not commit exact pending request");
  const auto expected = open_snapshot(dir / "oracle");
  for (const auto &path : {dir / "C", dir / peer})
    verify(path, expected);
  verify(dir / "B", retired);
  const auto terms = open_snapshot(dir / "terms");
  check(terms.generation() == 2 && terms.resolve(2) == first.term &&
            terms.resolve(3) == second.term && !fs::exists(dir / other),
        "divergent assignment, stale writer or duplicate term");
}
} // namespace

int main() try {
  std::signal(SIGPIPE, SIG_IGN);
  for (int i = 0; i < rounds; ++i)
    trial(i % 2);
  std::cout << "local_mirror_partition=pass rounds=" << rounds
            << " blocked_live_takeovers=" << 2 * rounds << " election_winners=" << rounds
            << " stale_owners_rejected=" << rounds << " losing_assignments_rejected=" << rounds
            << " lost_replies_recovered=" << rounds << " missing_target_denials=" << rounds
            << " corrupt_survivor_denials=" << rounds << " revoked_grant_denials=" << rounds
            << " exact_restarts=" << rounds << " divergent_commits=0\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
