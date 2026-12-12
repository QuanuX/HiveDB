// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <blake3.h>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <hivedb/reader.hpp>
#ifndef HIVEDB_READER_ONLY
#include <hivedb/writer.hpp>
#endif
#include <limits>
#ifdef _WIN32
#include "win32.hpp"
#include <io.h>
#include <process.h>
#else
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <type_traits>
#include <utility>

namespace hivedb::detail {
using U = std::uint64_t;
using I = std::int64_t;
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using View = std::span<const Byte>;
using Mut = std::span<Byte>;
constexpr U page = 4096, data_start = 2 * page, max_chunk = 1024 * 1024;
constexpr U schema = 1;        // fixed four-column signed event profile
constexpr U group_feature = 1; // D02 slot publishes multiple contiguous generations
constexpr std::array<Byte, 8> magic = {'H', 'I', 'V', 'E', '_', 'D', 'B', 1};
inline void require(bool ok, Errc code, const char *message) {
  if (!ok)
    throw Error(code, message);
}
inline void valid(bool ok, const char *message) { require(ok, Errc::corrupt, message); }
inline View slice(View bytes, U start, U n) {
  valid(start <= bytes.size() && n <= bytes.size() - start, "extent out of bounds");
  return bytes.subspan(start, n);
}
inline bool zero(View b) {
  static constexpr std::array<Byte, page> zeros{};
  while (!b.empty()) {
    const auto n = std::min(b.size(), zeros.size());
    if (std::memcmp(b.data(), zeros.data(), n) != 0)
      return false;
    b = b.subspan(n);
  }
  return true;
}
inline U get(View b, U at, U width = 8) {
  U x = 0;
  auto field = slice(b, at, width);
  for (U i = 0; i < width; ++i)
    x |= U(field[i]) << (8 * i);
  return x;
}
inline I get_signed(View b, U at) { return std::bit_cast<I>(get(b, at)); }
inline void put(Mut b, U at, U value, U width = 8) {
  for (U i = 0; i < width; ++i) {
    b[at + i] = static_cast<Byte>(value);
    value >>= 8;
  }
}
inline void copy(Mut b, U at, View bytes) {
  std::memcpy(b.data() + at, bytes.data(), bytes.size());
}
inline Digest field_digest(View b, U at) {
  Digest d;
  auto v = slice(b, at, d.size());
  std::ranges::copy(v, d.begin());
  return d;
}
class Hash {
  blake3_hasher state_{};
  bool logical_;

  // This adapter is for the audited, unkeyed BLAKE3 C implementation only.
  // No struct bytes, native padding, key material or unused stack cells escape.
  static_assert(std::string_view(BLAKE3_VERSION_STRING) == "1.8.2" && BLAKE3_BLOCK_LEN == 64 &&
                BLAKE3_CHUNK_LEN == 1024 && BLAKE3_OUT_LEN == 32 && BLAKE3_MAX_DEPTH >= 14);
#ifndef HIVEDB_READER_ONLY
  static constexpr std::array<Byte, 8> profile{'D', '0', '2', 'L', 'B', '3', 1, 0};
  struct Shape {
    U counter;
    Byte blocks, buffered, depth;
  };
  static Shape shape(U n) {
    // D02L || schema || stream || epoch || rows has 28 + 32*n bytes.
    // The active chunk is never empty, so the C backend's lazy stack is
    // fully merged and contains exactly one CV per set bit in the counter.
    require(n <= 1'000'000, Errc::capacity, "checkpoint row limit");
    const auto depth = std::popcount(n / 32);
    require(depth <= 14, Errc::capacity, "checkpoint stack limit");
    return {n / 32, Byte((n % 32) / 2), Byte(28 + 32 * (n % 2)), Byte(depth)};
  }
#endif

public:
  explicit Hash(std::string_view tag) : logical_(tag == "D02L") {
    blake3_hasher_init(&state_);
    blake3_hasher_update(&state_, tag.data(), tag.size());
  }
  void update(View data) { blake3_hasher_update(&state_, data.data(), data.size()); }
  void number(U n) {
    std::array<Byte, 8> b;
    put(b, 0, n);
    update(b);
  }
  void row(const Row &r) {
    std::array<Byte, 32> b;
    put(b, 0, r.arrival_seq);
    put(b, 8, U(r.ingress_ns));
    put(b, 16, U(r.exchange_ns));
    put(b, 24, U(r.value));
    update(b);
  }
  // Use the object representation only when it exactly matches the canonical
  // little-endian logical preimage. The wire format never depends on this layout.
  void rows(std::span<const Row> input) {
    if constexpr (std::endian::native == std::endian::little && std::is_standard_layout_v<Row> &&
                  std::is_trivially_copyable_v<Row> && sizeof(Row) == 32 &&
                  offsetof(Row, arrival_seq) == 0 && offsetof(Row, ingress_ns) == 8 &&
                  offsetof(Row, exchange_ns) == 16 && offsetof(Row, value) == 24)
      blake3_hasher_update(&state_, input.data(), input.size_bytes());
    else
      for (const auto &r : input)
        row(r);
  }
  Digest finish() const {
    Digest d;
    blake3_hasher_finalize(&state_, d.data(), d.size());
    return d;
  }

#ifndef HIVEDB_READER_ONLY
  // Checkpoint v1: tag/version/flags at 0, LE u64 rows and chunks at 8/16,
  // blocks/buffer length/stack depth at 24..26, 27..31 reserved. At 32
  // eight LE u32 CV words, at 64 the live plaintext tail, at 128 the merged
  // stack in BLAKE3 byte order. Unused tail and stack bytes are always zero.
  static constexpr std::size_t checkpoint_bytes = 576;
  void save(Mut out, U row_count) const {
    valid(out.size() == checkpoint_bytes, "checkpoint size");
    const auto s = shape(row_count);
    const auto &c = state_.chunk;
    valid(logical_ && c.flags == 0 && c.chunk_counter == s.counter &&
              c.blocks_compressed == s.blocks && c.buf_len == s.buffered &&
              state_.cv_stack_len == s.depth,
          "checkpoint profile or row count");
    valid(s.blocks != 0 || std::ranges::equal(c.cv, state_.key), "checkpoint initial CV");
    if (row_count < 2)
      valid(std::memcmp(c.buf, "D02L", 4) == 0 && get(c.buf, 4) == schema && get(c.buf, 12) != 0 &&
                get(c.buf, 20) != 0,
            "checkpoint logical prefix");
    std::ranges::fill(out, Byte{});
    copy(out, 0, profile);
    put(out, 8, row_count);
    put(out, 16, s.counter);
    out[24] = s.blocks;
    out[25] = s.buffered;
    out[26] = s.depth;
    for (std::size_t i = 0; i < 8; ++i)
      put(out, 32 + i * 4, c.cv[i], 4);
    copy(out, 64, View(c.buf).first(s.buffered));
    copy(out, 128, View(state_.cv_stack).first(32u * s.depth));
  }

  // The caller must bind expected to the selected head. Matching an
  // unkeyed digest alone does not authenticate a file or verify its history.
  static Hash resume(View in, U row_count, const Digest &expected) {
    valid(in.size() == checkpoint_bytes, "checkpoint size");
    const auto s = shape(row_count);
    Hash restored("D02L"); // supplies the unkeyed IV, flags and zeroed storage
    auto &h = restored.state_;
    auto &c = h.chunk;
    c.chunk_counter = s.counter;
    c.blocks_compressed = s.blocks;
    c.buf_len = s.buffered;
    h.cv_stack_len = s.depth;
    for (std::size_t i = 0; i < 8; ++i)
      c.cv[i] = static_cast<std::uint32_t>(get(in, 32 + i * 4, 4));
    std::memcpy(c.buf, in.data() + 64, s.buffered);
    std::memcpy(h.cv_stack, in.data() + 128, 32u * s.depth);
    // No untrusted length, mode or counter is passed to the C implementation.
    // Re-encoding also checks every redundant field and all reserved bytes.
    std::array<Byte, checkpoint_bytes> canonical;
    restored.save(canonical, row_count);
    valid(std::ranges::equal(canonical, in), "noncanonical checkpoint");
    valid(restored.finish() == expected, "checkpoint digest mismatch");
    return restored;
  }
#endif
};
inline Digest digest(std::string_view tag, View data) {
  Hash h(tag);
  h.update(data);
  return h.finish();
}
inline Hash logical_start(U stream, U epoch) {
  Hash h("D02L");
  h.number(schema);
  h.number(stream);
  h.number(epoch);
  return h;
}
inline U chunk_size(U n) {
  // 64 KiB minimum, 4 KiB alignment, equal strides for all four columns.
  return std::max<U>(65536, ((n * 32 + page - 1) / page) * page);
}
struct Head {
  U index{}, version{}, generation{}, footer{}, end{}, stream{}, epoch{}, file_id{};
  Digest root{};
  bool degraded{};
  U group_width = 1;
  bool operator==(const Head &) const = default;
};
struct Verified {
  Snapshot snapshot;
  Head head;
  Hash logical;
};
// D02 footers have a canonical all-zero suffix after the schema.
using FooterPrefix = std::array<Byte, 216>;
using Journal = std::vector<FooterPrefix>;
struct Decoder {
  static Verified verify(View image, const OpenOptions &opts, Journal *journal = nullptr);
};
inline auto process_id() noexcept {
#ifdef _WIN32
  return ::_getpid();
#else
  return ::getpid();
#endif
}
#ifdef _WIN32
inline constexpr int shared_lock = 0, exclusive_lock = 1;
#else
inline constexpr int shared_lock = LOCK_SH, exclusive_lock = LOCK_EX;
#endif
class Fd {
  int fd_;

public:
  explicit Fd(int fd) : fd_(fd) { require(fd_ >= 0, Errc::io, "cannot open file or directory"); }
  ~Fd() {
#ifdef _WIN32
    ::_close(fd_);
#else
    ::close(fd_);
#endif
  }
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
  int get() const { return fd_; }
  void lock(int mode) const {
#ifdef _WIN32
    win32::lock(fd_, mode == exclusive_lock);
#else
    while (::flock(fd_, mode | LOCK_NB) != 0) {
      if (errno == EINTR)
        continue;
      if (errno == EWOULDBLOCK)
        throw Error(Errc::busy, "store already locked");
      throw Error(Errc::io, "file lock failed");
    }
#endif
  }
};
inline void check_path(const std::filesystem::path &p) {
#ifdef _WIN32
  win32::check_path(p);
#else
  require(!p.empty() && p.has_filename() && p.native().find('\0') == std::string::npos,
          Errc::invalid_input, "invalid file path");
#endif
}
void read_exact(int fd, Mut out, U offset, U &counter);
#ifndef HIVEDB_READER_ONLY
void store_immutable(const std::filesystem::path &path, View bytes);
struct AppendState;
Head read_append_head(int fd, Mut footer, U &counter, const AppendState *verified = nullptr);
AppendState read_append_state(int fd, U &counter);
#endif
Verified read_locked(int fd, const OpenOptions &opts, Journal *journal = nullptr,
                     U *counter = nullptr);
} // namespace hivedb::detail
