// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "win32.hpp"
#include <algorithm>
#include <fcntl.h>
#include <io.h>
#include <windows.h>

namespace hivedb::detail::win32 {
namespace {
constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD chunk = 1024 * 1024;

HANDLE native(int fd) noexcept { return reinterpret_cast<HANDLE>(::_get_osfhandle(fd)); }

struct Handle {
  HANDLE value;
  ~Handle() {
    if (value != INVALID_HANDLE_VALUE)
      ::CloseHandle(value);
  }
  int transfer(int mode = _O_RDONLY) {
    const int fd = ::_open_osfhandle(reinterpret_cast<std::intptr_t>(value),
                                     _O_BINARY | _O_NOINHERIT | mode);
    if (fd < 0)
      throw Error(Errc::io, "cannot allocate file descriptor");
    value = INVALID_HANDLE_VALUE;
    return fd;
  }
};

bool describe(HANDLE handle, bool directory, BY_HANDLE_FILE_INFORMATION &info) noexcept {
  return handle != INVALID_HANDLE_VALUE && ::GetFileType(handle) == FILE_TYPE_DISK &&
         ::GetFileInformationByHandle(handle, &info) &&
         !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

OVERLAPPED position(std::uint64_t offset) noexcept {
  OVERLAPPED op{};
  op.Offset = static_cast<DWORD>(offset);
  op.OffsetHigh = static_cast<DWORD>(offset >> 32);
  return op;
}
} // namespace

void check_path(const Path &path) {
  // A store names a regular file on a local drive. Never accept an alternate
  // stream, device namespace, UNC share or Win32-normalized alias.
  const auto &raw = path.native();
  if (raw.empty() || !path.has_filename() || raw.find(L'\0') != raw.npos ||
      (raw.size() >= 2 && raw.find_first_not_of(L"\\/") >= 2) ||
      path.relative_path().native().find(L':') != raw.npos ||
      raw.back() == L' ' || raw.back() == L'.')
    throw Error(Errc::invalid_input, "invalid Windows file path");
}

#ifdef HIVEDB_READER_ONLY
int open_file(const Path &path) {
  constexpr DWORD rights = GENERIC_READ, disposition = OPEN_EXISTING;
  constexpr int mode = _O_RDONLY;
  constexpr bool staging = false, writable = false;
#else
int open_file(const Path &path, Access access) {
  const bool writable = access != Access::read;
  const bool staging = access == Access::stage;
  const DWORD rights = GENERIC_READ | (writable ? GENERIC_WRITE : 0) | (staging ? DELETE : 0);
  const DWORD disposition = staging ? CREATE_NEW : OPEN_EXISTING;
  const int mode = writable ? _O_RDWR : _O_RDONLY;
#endif
  check_path(path);
  Handle file{::CreateFileW(path.c_str(), rights, share, nullptr, disposition,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
  if (file.value == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_SHARING_VIOLATION)
      throw Error(Errc::busy, "store already held");
    if (staging && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS))
      throw Error(Errc::conflict, "staging path already exists");
    throw Error(Errc::io, "cannot open file");
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!describe(file.value, false, info) || (writable && info.nNumberOfLinks != 1))
    throw Error(Errc::io, "expected regular file without redirection or writable aliases");
  return file.transfer(mode);
}

int open_directory(const Path &path) {
  // Omit FILE_SHARE_DELETE so the parent cannot be renamed during publication.
  Handle parent{::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
  BY_HANDLE_FILE_INFORMATION info{};
  if (!describe(parent.value, true, info))
    throw Error(Errc::io, "expected local directory without redirection");
  return parent.transfer();
}

#ifndef HIVEDB_READER_ONLY
void create_directory(const Path &path) {
  if (!::CreateDirectoryW(path.c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS)
    throw Error(Errc::io, "cannot create record directory");
}

bool missing(const Path &path) {
  if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
    return false;
  if (::GetLastError() != ERROR_FILE_NOT_FOUND)
    throw Error(Errc::io, "cannot inspect record path");
  return true;
}

bool same(int fd, const Path &path, bool directory) noexcept {
  Handle named{::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),
                             nullptr)};
  BY_HANDLE_FILE_INFORMATION a{}, b{};
  return describe(native(fd), directory, a) && describe(named.value, directory, b) &&
         (directory || (a.nNumberOfLinks == 1 && b.nNumberOfLinks == 1)) &&
         a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
         a.nFileIndexLow == b.nFileIndexLow;
}

bool discard(int fd) noexcept {
  // Mark the checked handle for deletion on close. Never delete a replacement by name.
  FILE_DISPOSITION_INFO info{TRUE};
  return ::SetFileInformationByHandle(native(fd), FileDispositionInfo, &info, sizeof info) != 0;
}

void publish(const Path &from, const Path &to) {
  // Same directory only, without MOVEFILE_COPY_ALLOWED or MOVEFILE_REPLACE_EXISTING.
  // Windows has no POSIX directory fsync here. Request write-through at rename.
  if (::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH))
    return;
  const DWORD error = ::GetLastError();
  if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
    throw Error(Errc::conflict, "destination already exists");
  throw Error(Errc::outcome_unknown, "publication failed, inspect destination");
}

#endif

void lock(int fd, bool exclusive) {
  OVERLAPPED op{};
  const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
  if (!::LockFileEx(native(fd), flags, 0, MAXDWORD, MAXDWORD, &op)) {
    if (::GetLastError() == ERROR_LOCK_VIOLATION)
      throw Error(Errc::busy, "store already locked");
    throw Error(Errc::io, "file lock failed");
  }
}

std::uint64_t size(int fd, bool unique) {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!describe(native(fd), false, info) || (unique && info.nNumberOfLinks != 1))
    throw Error(Errc::io, "cannot inspect regular file");
  return (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
}

// Synchronous handles complete before return. Explicit offsets preserve 64-bit
// addressing without relying on the CRT's shared seek position.
std::size_t read_at(int fd, void *data, std::size_t length, std::uint64_t offset) {
  auto op = position(offset);
  DWORD n = 0;
  if (!::ReadFile(native(fd), data, static_cast<DWORD>(std::min<std::size_t>(length, chunk)), &n, &op)) {
    if (::GetLastError() == ERROR_HANDLE_EOF)
      return 0;
    throw Error(Errc::io, "file read failed");
  }
  return n;
}

#ifndef HIVEDB_READER_ONLY
std::size_t write_at(int fd, const void *data, std::size_t length, std::uint64_t offset) {
  auto op = position(offset);
  DWORD n = 0;
  if (!::WriteFile(native(fd), data, static_cast<DWORD>(std::min<std::size_t>(length, chunk)), &n, &op))
    throw Error(Errc::outcome_unknown, "write failed, reconcile before retry");
  return n;
}

void sync(int fd) {
  if (!::FlushFileBuffers(native(fd)))
    throw Error(Errc::outcome_unknown, "sync failed, reconcile before retry");
}
#endif
} // namespace hivedb::detail::win32
