// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#ifndef _WIN32
#include <hivedb/reader.hpp>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hivedb::detail {
// Local reads are relative to the caller's working directory or an explicitly
// selected absolute path. Hold every parent until the next descriptor is open.
// This does not delegate the local operator's file authority to a remote client.
inline int open_local_input(const std::filesystem::path &source) {
  if (!source.has_filename() || source.filename() == "." ||
      source.native().find('\0') != std::string::npos)
    throw Error(Errc::invalid_input, "invalid input path");
  for (const auto &part : source)
    if (part == "..")
      throw Error(Errc::invalid_input, "parent traversal in input path");

  const auto path = source.lexically_normal();
  const auto parents = path.parent_path().relative_path();
  const char *anchor = path.is_absolute() ? "/" : ".";
#ifdef __APPLE__
  // Darwin's standard /tmp and /var aliases both live under /private.
  if (path.is_absolute() && !parents.empty() &&
      (*parents.begin() == "tmp" || *parents.begin() == "var"))
    anchor = "/private";
#endif
#ifdef O_PATH
  constexpr int access = O_PATH;
#elif defined(O_SEARCH)
  constexpr int access = O_SEARCH;
#else
  constexpr int access = O_RDONLY;
#endif
  constexpr int flags = access | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
  struct Parent {
    int fd;
    ~Parent() { if (fd >= 0) ::close(fd); }
  } parent{::open(anchor, flags)};
  if (parent.fd < 0)
    throw Error(Errc::io, "cannot open input anchor");
  for (const auto &part : parents) {
    const int next = ::openat(parent.fd, part.c_str(), flags);
    if (next < 0)
      throw Error(Errc::io, "cannot open input directory");
    ::close(parent.fd);
    parent.fd = next;
  }

  // Avoid opening devices. Check the held file again in case of replacement.
  const auto leaf = path.filename();
  struct stat before{}, opened{};
  if (::fstatat(parent.fd, leaf.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0 ||
      !S_ISREG(before.st_mode))
    throw Error(Errc::io, "expected a regular input file");
  const int fd = ::openat(parent.fd, leaf.c_str(),
                          O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
  if (fd < 0)
    throw Error(Errc::io, "cannot open input file");
  if (::fstat(fd, &opened) != 0 || !S_ISREG(opened.st_mode) ||
      opened.st_dev != before.st_dev || opened.st_ino != before.st_ino) {
    ::close(fd);
    throw Error(Errc::io, "input changed during open");
  }
  return fd;
}
} // namespace hivedb::detail
#endif
