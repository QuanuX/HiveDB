// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/reader.hpp>

// Native handles are owned by binary, non-inheritable CRT descriptors. Keep
// windows.h out of the codecs, CLI and installed public interface.
namespace hivedb::detail::win32 {
using Path = std::filesystem::path;

void check_path(const Path &path);
int open_directory(const Path &path);
#ifdef HIVEDB_READER_ONLY
int open_file(const Path &path);
#else
enum class Access { read, update, stage };
int open_file(const Path &path, Access access = Access::read);
void create_directory(const Path &path);
bool missing(const Path &path);
bool same(int fd, const Path &path, bool directory = false) noexcept;
bool discard(int fd) noexcept;
void publish(const Path &from, const Path &to);
#endif
void lock(int fd, bool exclusive);
std::uint64_t size(int fd, bool unique = false);
std::size_t read_at(int fd, void *data, std::size_t length, std::uint64_t offset);
#ifndef HIVEDB_READER_ONLY
std::size_t write_at(int fd, const void *data, std::size_t length, std::uint64_t offset);
void sync(int fd);
#endif
} // namespace hivedb::detail::win32
