// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/reader.hpp>
#ifndef HIVEDB_READER_ONLY
#include <hivedb/writer.hpp>
#endif

#include <cerrno>
#include <charconv>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#ifdef _WIN32
#include "format/win32.hpp"
#include <io.h>
#else
#ifndef HIVEDB_READER_ONLY
#include "format/local_input.hpp"
#endif
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hive::input {
using hivedb::Errc;
using hivedb::Error;
using U64 = std::uint64_t;
using I64 = std::int64_t;
using Text = std::string_view;

[[noreturn]] inline void invalid(const std::string &reason) {
  throw Error(Errc::invalid_input, reason);
}

template <class T> T number(Text token, Text field, std::size_t line = 0) {
  T value{};
  if (!token.empty() && token.size() <= 20) {
    const auto end = token.data() + token.size();
    const auto parsed = std::from_chars(token.data(), end, value);
    if (parsed.ec == std::errc{} && parsed.ptr == end)
      return value;
  }
  invalid((line ? "CSV line " + std::to_string(line) + ": " : "") + "invalid decimal " +
          std::string(field));
}

inline U64 id(Text token, Text field) {
  const auto value = number<U64>(token, field);
  if (value == 0)
    invalid(std::string(field) + " must be nonzero");
  return value;
}

inline std::filesystem::path input_path(const char *value) {
#ifdef _WIN32
  // wmain serializes command arguments to UTF-8 regardless of the active code page.
  const auto bytes = std::string_view(value);
  return std::filesystem::path(std::u8string(bytes.begin(), bytes.end()));
#else
  return value;
#endif
}

#ifndef HIVEDB_READER_ONLY
// Bind the regular file and check its size before allocating or parsing a batch.
inline std::string input_bytes(const char *path, std::size_t max_bytes, const std::string &label) {
#ifdef _WIN32
  namespace win = hivedb::detail::win32;
  struct Input {
    int fd;
    ~Input() { ::_close(fd); }
  } input{win::open_file(input_path(path))};
  const auto length = win::size(input.fd);
#else
  struct Input {
    int fd;
    ~Input() {
      if (fd >= 0)
        ::close(fd);
    }
  } input{hivedb::detail::open_local_input(input_path(path))};
  struct stat info{};
  if (input.fd < 0 || ::fstat(input.fd, &info) != 0)
    throw Error(Errc::io, "cannot open " + label);
  if (!S_ISREG(info.st_mode) || info.st_size < 0)
    invalid(label + " must be a regular file");
  const auto length = static_cast<U64>(info.st_size);
#endif
  if (length > max_bytes)
    throw Error(Errc::capacity, label + " byte limit");
  const auto size = static_cast<std::size_t>(length);
  std::string data(size + 1, '\0');
  std::size_t used = 0;
  while (used < data.size()) {
#ifdef _WIN32
    const auto n = win::read_at(input.fd, data.data() + used, data.size() - used, used);
#else
    const auto n = ::read(input.fd, data.data() + used, data.size() - used);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      throw Error(Errc::io, "cannot read " + label);
#endif
    if (n == 0)
      break;
    used += static_cast<std::size_t>(n);
  }
  if (used != size)
    throw Error(Errc::io, label + " size changed during read");
  data.resize(size);
  return data;
}

inline std::string csv_bytes(const char *path) {
  // Four at-most-20-byte integers, three commas and a possible CRLF.
  return input_bytes(path, 85 * hivedb::max_batch_rows, "CSV");
}

inline std::vector<hivedb::Row> batch(const char *path) {
  const auto data = csv_bytes(path);
  Text rest(data);
  if (rest.empty())
    invalid("CSV must contain at least one row");
  std::vector<hivedb::Row> rows;
  while (!rest.empty()) {
    if (rows.size() == hivedb::max_batch_rows)
      throw Error(Errc::capacity, "CSV row limit");
    const auto line = rows.size() + 1;
    const auto newline = rest.find('\n');
    auto row = rest.substr(0, newline);
    if (newline != Text::npos && row.ends_with('\r'))
      row.remove_suffix(1);
    rest.remove_prefix(newline == Text::npos ? rest.size() : newline + 1);
    const auto field = [&row, line] {
      const auto comma = row.find(',');
      if (comma == Text::npos)
        invalid("CSV line " + std::to_string(line) + ": expected four fields");
      const auto token = row.substr(0, comma);
      row.remove_prefix(comma + 1);
      return token;
    };
    const auto seq = number<U64>(field(), "seq", line);
    const auto ingress = number<I64>(field(), "ingress_ns", line);
    const auto exchange = number<I64>(field(), "exchange_ns", line);
    rows.push_back({seq, ingress, exchange, number<I64>(row, "value", line)});
  }
  return rows;
}
#endif
} // namespace hive::input
