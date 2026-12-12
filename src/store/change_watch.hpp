// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#if defined(__linux__) || defined(__FreeBSD__)
#include <unistd.h>
#endif
#if defined(__linux__)
#include <cerrno>
#include <cstdio>
#include <sys/inotify.h>
#elif defined(__FreeBSD__)
#include <sys/event.h>
#include <sys/time.h>
#endif

namespace hivedb::detail {
// Extra invalidation for a continuously locked session. ReopenCache also
// checks inode rebinding, a close event, metadata and the selected head.
class ChangeWatch {
  int fd_ = -1;
#if defined(__linux__)
  int wd_ = -1;
  static int bind_watch(int queue, int held, bool reopening) noexcept {
    char path[64];
    const int length = std::snprintf(path, sizeof path, "/proc/self/fd/%d", held);
    if (length <= 0 || length >= static_cast<int>(sizeof path))
      return -1;
    constexpr auto mask = IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    return ::inotify_add_watch(queue, path, mask | (reopening ? IN_CLOSE_WRITE : 0));
  }
  bool consume(unsigned mask) noexcept {
    struct inotify_event event{};
    return active() && ::read(fd_, &event, sizeof event) == sizeof event && event.wd == wd_ &&
           event.mask == mask && event.len == 0 && unchanged();
  }
#endif
#if defined(__FreeBSD__)
  // A normal kqueue disappears at fork. Its old descriptor number in a child
  // may already refer to another object when this instance is destroyed.
  const pid_t owner_ = ::getpid();
#endif

public:
  explicit ChangeWatch(int held_fd, [[maybe_unused]] bool reopening = false) noexcept {
#if defined(__linux__)
    if (held_fd < 0)
      return;
    const int queue = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (queue < 0)
      return;
    wd_ = bind_watch(queue, held_fd, reopening);
    if (wd_ < 0)
      ::close(queue);
    else
      fd_ = queue;
#elif defined(__FreeBSD__)
    if (held_fd < 0)
      return;
    const int queue = ::kqueuex(KQUEUE_CLOEXEC);
    if (queue < 0)
      return;
    struct kevent change{};
    constexpr auto mask = NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_LINK | NOTE_DELETE |
                          NOTE_RENAME | NOTE_REVOKE;
    EV_SET(&change, held_fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, mask, 0, nullptr);
    const timespec now{};
    if (::kevent(queue, &change, 1, nullptr, 0, &now) < 0)
      ::close(queue);
    else
      fd_ = queue;
#else
    (void)held_fd;
#endif
  }
  ChangeWatch(const ChangeWatch &) = delete;
  ChangeWatch &operator=(const ChangeWatch &) = delete;
  ~ChangeWatch() {
#if defined(__FreeBSD__)
    if (owner_ != ::getpid())
      return;
#endif
#if defined(__linux__) || defined(__FreeBSD__)
    if (fd_ >= 0)
      ::close(fd_);
#endif
  }

  [[nodiscard]] bool active() const noexcept { return fd_ >= 0; }

#if defined(__linux__)
  // Under the uninterrupted exclusive writer lock Linux coalesces our unread
  // writes into one IN_MODIFY. Keep the queue open. Any other record, a lost
  // observer or an unexpected second event requires full verification.
  [[nodiscard]] bool after_write() noexcept { return consume(IN_MODIFY); }

  // The newly locked descriptor must refer to the original watched inode.
  // Reapplying the same mask returns the ID of an existing live mark.
  [[nodiscard]] bool reopened(int held) noexcept {
    return active() && bind_watch(fd_, held, true) == wd_ && consume(IN_CLOSE_WRITE);
  }
#endif

  // On platforms with a watch backend, missing observation, any event
  // (including overflow or removal) or a queue error forces a full read.
  [[nodiscard]] bool unchanged() noexcept {
#if defined(__linux__) || defined(__FreeBSD__)
    if (!active())
      return false;
#endif
#if defined(__linux__)
    struct inotify_event event{};
    return ::read(fd_, &event, sizeof event) < 0 && errno == EAGAIN;
#elif defined(__FreeBSD__)
    struct kevent event{};
    const timespec now{};
    return owner_ == ::getpid() && ::kevent(fd_, nullptr, 0, &event, 1, &now) == 0;
#else
    return true;
#endif
  }
};
} // namespace hivedb::detail
