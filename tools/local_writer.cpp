// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "local_writer.hpp"
#include "format/detail.hpp"
#include <chrono>
#include <csignal>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace hive {
namespace {
using namespace hivedb;
using namespace hivedb::detail;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Path = std::filesystem::path;

// One connection carries one bounded, little-endian request and one reply.
// Both senders half-close. No files, paths or native structs cross the socket.
constexpr std::array<Byte, 8> request_tag{'H', 'I', 'V', 'E', 'W', 'R', '0', '1'};
constexpr std::array<Byte, 8> reply_tag{'H', 'I', 'V', 'E', 'R', 'P', '0', '1'};
using Header = std::array<Byte, 80>;
using Reply = std::array<Byte, 104>;
constexpr std::array errors{Errc::invalid_input,  Errc::unsupported_feature,
                            Errc::corrupt,        Errc::capacity,
                            Errc::stale_head,     Errc::conflict,
                            Errc::busy,           Errc::io,
                            Errc::outcome_unknown};
constexpr std::array<std::string_view, 3> modes{"full", "session", "retry"};
constexpr auto unknown = "writer reply unavailable or invalid, reconcile before retry";
volatile std::sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }

void signals(bool server) {
  struct sigaction action{};
  sigemptyset(&action.sa_mask);
  action.sa_handler = SIG_IGN;
  require(::sigaction(SIGPIPE, &action, nullptr) == 0, Errc::io, "cannot ignore SIGPIPE");
  if (server) {
    action.sa_handler = stop;
    require(::sigaction(SIGTERM, &action, nullptr) == 0 &&
                ::sigaction(SIGINT, &action, nullptr) == 0,
            Errc::io, "cannot install writer shutdown handler");
  }
}

struct Identity {
  U device, inode;
};
Identity identity(const Path &file) {
  struct stat st{};
  require(::lstat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1, Errc::io,
          "expected a single-link database file");
  return {U(st.st_dev), U(st.st_ino)};
}

sockaddr_un address(const Path &path) {
  sockaddr_un addr{};
  require(path.has_filename() && path.native().size() < sizeof(addr.sun_path), Errc::invalid_input,
          "invalid or overlong writer socket path");
  struct stat st{};
  const Path dir = path.has_parent_path() ? path.parent_path() : ".";
  require(::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
              (st.st_mode & 0777) == 0700,
          Errc::io, "writer socket requires a private owner-only directory (0700)");
  addr.sun_family = AF_UNIX;
#if defined(__APPLE__) || defined(__FreeBSD__)
  addr.sun_len = sizeof(addr);
#endif
  std::memcpy(addr.sun_path, path.c_str(), path.native().size() + 1);
  return addr;
}
bool socket_entry(const Path &path, struct stat &st) {
  return ::lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && st.st_uid == ::geteuid() &&
         st.st_nlink == 1 && (st.st_mode & 0077) == 0;
}
struct BoundSocket {
  const Path &path;
  struct stat entry;
  ~BoundSocket() {
    struct stat now{};
    if (socket_entry(path, now) && now.st_dev == entry.st_dev && now.st_ino == entry.st_ino)
      (void)::unlink(path.c_str());
  }
};
bool trusted_peer(int fd) {
#if defined(__linux__)
  struct ucred peer{};
  socklen_t size = sizeof(peer);
  return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && size == sizeof(peer) &&
         peer.uid == ::geteuid();
#elif defined(__APPLE__) || defined(__FreeBSD__)
  uid_t uid{};
  gid_t gid{};
  return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::geteuid();
#else
  (void)fd;
  return false;
#endif
}

// Absolute deadlines also bound peers sending one byte at a time.
bool ready(int fd, short events, Clock::time_point deadline) {
  while (!stopping) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    if (left <= 0ms)
      return false;
    pollfd p{fd, events, 0};
    const int result = ::poll(&p, 1, static_cast<int>(left.count()));
    if (result < 0 && errno == EINTR)
      continue;
    return result > 0 && (p.revents & (events | POLLHUP));
  }
  return false;
}
bool receive(int fd, Mut bytes, Clock::time_point deadline, bool eof = false) {
  while (!bytes.empty() || eof) {
    if (!ready(fd, POLLIN, deadline))
      return false;
    Byte extra{};
    const auto n = bytes.empty() ? ::recv(fd, &extra, 1, MSG_DONTWAIT)
                                 : ::recv(fd, bytes.data(), bytes.size(), MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (bytes.empty())
      return n == 0;
    if (n <= 0)
      return false;
    bytes = bytes.subspan(static_cast<std::size_t>(n));
  }
  return true;
}
bool send_frame(int fd, View bytes, Clock::time_point deadline) {
  while (!bytes.empty()) {
    if (!ready(fd, POLLOUT, deadline))
      return false;
    const auto n = ::send(fd, bytes.data(), bytes.size(), MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0)
      return false;
    bytes = bytes.subspan(static_cast<std::size_t>(n));
  }
  return ::shutdown(fd, SHUT_WR) == 0;
}

void handle(int peer, AppendSession &session, Identity db, U file_id) {
  Header h{};
  const auto deadline = Clock::now() + 5s;
  if (!trusted_peer(peer) || !receive(peer, h, deadline) ||
      !std::ranges::equal(request_tag, View(h).first(8)))
    return;
  const U request = get(h, 32), n = get(h, 40);
  if (!request || !n || n > max_batch_rows)
    return;
  Bytes data(n * 32);
  if (!receive(peer, data, deadline, true))
    return;
  Reply out{};
  copy(out, 0, reply_tag);
  put(out, 8, get(h, 8));
  put(out, 16, request);
  try {
    require(get(h, 8) == file_id && get(h, 16) == db.device && get(h, 24) == db.inode,
            Errc::stale_head, "writer bound to another file");
    std::vector<Row> rows;
    rows.reserve(n);
    for (U i = 0; i < data.size(); i += 32)
      rows.push_back({get(data, i), get_signed(data, i + 8), get_signed(data, i + 16),
                      get_signed(data, i + 24)});
    ValidationStats stats;
    const auto receipt = session.append(field_digest(h, 48), request, rows, stats);
    put(out, 32, stats.data_bytes);
    put(out, 40, std::ranges::find(modes, stats.mode) - modes.begin());
    put(out, 48, receipt.generation);
    put(out, 56, receipt.first_seq);
    put(out, 64, receipt.last_seq);
    copy(out, 72, receipt.root);
  } catch (const Error &e) {
    put(out, 24, 1 + (std::ranges::find(errors, e.code()) - errors.begin()));
    if (e.code() == Errc::outcome_unknown) {
      (void)send_frame(peer, out, Clock::now() + 5s);
      throw; // The session has dropped its lock. Never accept a second request.
    }
  }
  (void)send_frame(peer, out, Clock::now() + 5s);
}
} // namespace

void serve(const Path &file, U file_id, const Path &socket) {
  signals(true);
  const auto addr = address(socket);
  AppendSession session(file, file_id);
  const auto db = identity(file);
  Fd listener(::socket(AF_UNIX, SOCK_STREAM, 0));
  const auto mask = ::umask(0077);
  const auto bound =
      ::bind(listener.get(), reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
  ::umask(mask);
  require(bound == 0, Errc::io, "cannot bind writer socket, use a new private path");
  struct stat st{};
  require(socket_entry(socket, st), Errc::io, "unsafe writer socket");
  BoundSocket cleanup{socket, st};
  require(::listen(listener.get(), 8) == 0 && ::fcntl(listener.get(), F_SETFL, O_NONBLOCK) == 0,
          Errc::io, "cannot listen on writer socket");
  std::cout << "ready file_id=" << file_id << std::endl;
  require(bool(std::cout), Errc::io, "cannot report writer readiness");
  while (!stopping) {
    if (!ready(listener.get(), POLLIN, Clock::now() + 250ms))
      continue;
    int peer = ::accept(listener.get(), nullptr, nullptr);
    if (peer < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    Fd connection(peer);
    handle(peer, session, db, file_id);
  }
}

Receipt submit(const Path &file, U file_id, const Path &socket, const Digest &parent, U request,
               std::span<const Row> rows, ValidationStats &stats) {
  signals(false);
  const auto addr = address(socket);
  const auto db = identity(file);
  struct stat st{};
  require(socket_entry(socket, st), Errc::io, "writer socket unavailable or unsafe");
  Fd peer(::socket(AF_UNIX, SOCK_STREAM, 0));
  const int fd = peer.get();
  require(::fcntl(fd, F_SETFL, O_NONBLOCK) == 0, Errc::io, "cannot configure writer client");
  const auto deadline = Clock::now() + 30s;
  if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
    int error{};
    socklen_t size = sizeof(error);
    require(errno == EINPROGRESS && ready(fd, POLLOUT, deadline) &&
                ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0,
            Errc::io, "writer unavailable or busy");
  }
  require(trusted_peer(fd), Errc::io, "writer peer identity mismatch");
  require(!rows.empty() && rows.size() <= max_batch_rows, Errc::invalid_input, "bad batch size");
  Bytes data(Header{}.size() + 32 * rows.size());
  copy(data, 0, request_tag);
  put(data, 8, file_id);
  put(data, 16, db.device);
  put(data, 24, db.inode);
  put(data, 32, request);
  put(data, 40, rows.size());
  copy(data, 48, parent);
  U offset = Header{}.size();
  for (const Row &r : rows) {
    put(data, offset, r.arrival_seq);
    put(data, offset + 8, U(r.ingress_ns));
    put(data, offset + 16, U(r.exchange_ns));
    put(data, offset + 24, U(r.value));
    offset += 32;
  }
  Reply reply{};
  require(send_frame(fd, data, deadline) && receive(fd, reply, deadline, true) &&
              std::ranges::equal(reply_tag, View(reply).first(8)) && get(reply, 8) == file_id &&
              get(reply, 16) == request,
          Errc::outcome_unknown, unknown);
  if (const U status = get(reply, 24)) {
    require(status <= errors.size() && zero(View(reply).subspan(32)), Errc::outcome_unknown,
            unknown);
    throw Error(errors[status - 1], "writer refused request");
  }
  const auto mode = get(reply, 40);
  Receipt r{request, get(reply, 48), get(reply, 56), get(reply, 64), field_digest(reply, 72)};
  require(mode < modes.size() && r.generation && r.generation <= Limits{}.max_generations &&
              r.first_seq == rows.front().arrival_seq && r.last_seq == rows.back().arrival_seq &&
              r.first_seq && r.last_seq >= r.first_seq && r.last_seq <= Limits{}.max_rows &&
              r.last_seq - r.first_seq + 1 == rows.size() && !zero(r.root),
          Errc::outcome_unknown, unknown);
  stats = {modes[mode], get(reply, 32), 0};
  return r;
}
} // namespace hive
