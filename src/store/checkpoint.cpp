// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "checkpoint.hpp"

#if defined(HIVEDB_MACOS_CHECKPOINTS) || defined(HIVEDB_UFS_CHECKPOINTS)
#include <cstdio>
#include <random>
#include <set>
#if defined(HIVEDB_UFS_CHECKPOINTS)
#include <sys/extattr.h>
#include <sys/param.h>

#include <sys/mount.h>
#else
#include <sys/attr.h>
#include <sys/xattr.h>
#endif

namespace hivedb::detail {
namespace {
constexpr std::array<Byte, 8> signature{'H', 'I', 'V', 'E', 'C', 'P', 1, 0};
constexpr char marker[] = "com.quanux.hivedb.checkpoint";
constexpr U header_size = 128;
constexpr U journal_offset = header_size + Hash::checkpoint_bytes;
constexpr U prefix_size = FooterPrefix{}.size();
constexpr U digest_size = Digest{}.size();
constexpr U encoded_size(U generations) {
  return journal_offset + generations * prefix_size + digest_size;
}

// Neither st_gen (inode generation) nor timestamps prove that content is unchanged.
// Only use a nonzero file data generation on a filesystem that supplies one.
using Stamp = std::array<Byte, 64>;
std::optional<Stamp> stamp(int fd) {
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
      st.st_uid != ::geteuid() || st.st_size < 0 || U(st.st_size) > Limits{}.max_bytes)
    return std::nullopt;
#if defined(HIVEDB_UFS_CHECKPOINTS)
  // UFS2 fstat materializes pending changes and exposes di_modrev through
  // st_filerev. UFS1 has no valid birth time. Other filesystems can synthesize
  // revision numbers from timestamps, so do not admit them here.
  struct statfs fs{};
  if (::fstatfs(fd, &fs) != 0 || !(fs.f_flags & MNT_LOCAL) ||
      std::strcmp(fs.f_fstypename, "ufs") != 0 || st.st_birthtim.tv_sec < 0 || !st.st_filerev)
    return std::nullopt;
  const U revision = st.st_filerev;
#else
  struct attrlist attrs{};
  attrs.bitmapcount = ATTR_BIT_MAP_COUNT;
  attrs.commonattr = ATTR_CMN_GEN_COUNT;
  struct {
    std::uint32_t length, generation;
  } result{};
  if (::fgetattrlist(fd, &attrs, &result, sizeof result, FSOPT_ATTR_CMN_EXTENDED) != 0 ||
      result.length != sizeof result || !result.generation)
    return std::nullopt;
  const U revision = result.generation;
#endif
  Stamp out;
  put(out, 0, st.st_dev);
  put(out, 8, st.st_ino);
  put(out, 16, st.st_size);
  put(out, 24, revision);
  put(out, 32, st.st_mtimespec.tv_sec);
  put(out, 40, st.st_mtimespec.tv_nsec);
  // Birth time helps distinguish reused inodes. ctime also changes on
  // metadata-only operations between close and the next independent open.
  put(out, 48, st.st_birthtimespec.tv_sec);
  put(out, 56, st.st_birthtimespec.tv_nsec);
  return out;
}

bool owned(int fd, struct stat &st) {
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
      st.st_nlink != 1 || (st.st_mode & 07777) != 0600)
    return false;
  std::array<Byte, signature.size() + 1> value{};
#if defined(HIVEDB_UFS_CHECKPOINTS)
  const auto size =
      ::extattr_get_fd(fd, EXTATTR_NAMESPACE_USER, marker, value.data(), value.size());
#else
  const auto size = ::fgetxattr(fd, marker, value.data(), value.size(), 0, 0);
#endif
  return size == ssize_t(signature.size()) &&
         std::ranges::equal(signature, View(value).first(signature.size()));
}

bool mark_new(int fd) {
#if defined(HIVEDB_UFS_CHECKPOINTS)
  return ::extattr_set_fd(fd, EXTATTR_NAMESPACE_USER, marker, signature.data(), signature.size()) ==
         ssize_t(signature.size());
#else
  return ::fsetxattr(fd, marker, signature.data(), signature.size(), 0, XATTR_CREATE) == 0;
#endif
}

bool rename_cache(int dir, const char *temp, const char *name, bool replace) {
  if (replace)
    return ::renameat(dir, temp, dir, name) == 0;
#if defined(HIVEDB_UFS_CHECKPOINTS)
  return ::renameat2(dir, temp, dir, name, AT_RENAME_NOREPLACE) == 0;
#else
  return ::renameatx_np(dir, temp, dir, name, RENAME_EXCL) == 0;
#endif
}

// Validate every request binding against the actual D02 root. A locally recomputed
// checksum alone must never let a checkpoint invent or erase a receipt.
Journal restore_journal(View encoded, const Head &h) {
  Journal journal;
  journal.reserve(h.generation);
  std::set<U> requests;
  std::array<Byte, page> footer{};
  Digest parent{};
  U end = data_start, count = 0;
  for (U i = 0; i < h.generation; ++i) {
    const auto f = slice(encoded, journal_offset + i * prefix_size, prefix_size);
    const U last = get(f, 48);
    valid(std::memcmp(f.data(), "HIVED02F", 8) == 0 && get(f, 8) == i + 1 &&
              get(f, 16) == (i ? end - page : 0) && get(f, 24) == end && get(f, 40) == count + 1 &&
              last > count && last <= Limits{}.max_rows && last - count <= max_batch_rows &&
              get(f, 32) == chunk_size(last - count) && field_digest(f, 112) == parent &&
              get(f, 176) && requests.insert(get(f, 176)).second && get(f, 184) == h.stream &&
              get(f, 192) == h.epoch && get(f, 200) == h.file_id && get(f, 208) == schema,
          "invalid checkpoint history");
    end += get(f, 32) + page;
    count = last;
    copy(journal.emplace_back(), 0, f);
    copy(footer, 0, f);
    parent = digest("D02F", footer);
  }
  valid(parent == h.root && end == h.end, "checkpoint history changed");
  return journal;
}

void read_row(int fd, View f, U seq, Mut out, U &counter) {
  valid(get(f, 40) <= seq && seq <= get(f, 48), "missing logical tail");
  const auto start = get(f, 24) + (seq - get(f, 40)) * 8;
  for (U col = 0; col < 4; ++col)
    read_exact(fd, out.subspan(col * 8, 8), start + col * (get(f, 32) / 4), counter);
}

// D02L always buffers 28 or 60 bytes. Rebuild that plaintext from the primary
// file, crossing a batch boundary when necessary. No row payload goes on disk
// in the checkpoint. Re-finalization binds both the tail and the saved CVs.
AppendState restore(int fd, const Head &h, View footer, Mut bytes, U &counter) {
  auto journal = restore_journal(bytes, h);
  const auto &last = journal.back();
  const U n = get(last, 48);
  auto saved = bytes.subspan(header_size, Hash::checkpoint_bytes);
  valid(zero(saved.subspan(64, 64)), "nonempty checkpoint tail");
  std::array<Byte, 64> tail{};
  if (n == 1) {
    std::array<Byte, Hash::checkpoint_bytes> initial;
    logical_start(h.stream, h.epoch).save(initial, 0);
    copy(tail, 4, slice(initial, 64, 28));
  } else if (n % 2) {
    const auto &previous = get(last, 40) == n ? journal.at(journal.size() - 2) : last;
    read_row(fd, previous, n - 1, Mut(tail).first(32), counter);
  }
  read_row(fd, last, n, Mut(tail).last(32), counter);
  copy(saved, 64, View(tail).last(n % 2 ? 60 : 28));
  auto logical = Hash::resume(saved, n, field_digest(footer, 144));
  return {h, logical, std::move(journal), get_signed(tail, 48)};
}

Bytes encode(const AppendState &state, const Stamp &identity) {
  const auto &h = state.head;
  valid(h.generation == state.journal.size() && h.end == get(identity, 16), "unselected tail");
  Bytes bytes(encoded_size(h.generation));
  copy(bytes, 0, signature);
  copy(bytes, 8, identity);
  put(bytes, 72, h.generation);
  copy(bytes, 80, h.root);
  auto saved = Mut(bytes).subspan(header_size, Hash::checkpoint_bytes);
  state.logical.save(saved, state.count());
  std::ranges::fill(saved.subspan(64, 64), Byte{});
  U offset = journal_offset;
  for (const auto &f : state.journal) {
    copy(bytes, offset, f);
    offset += prefix_size;
  }
  copy(bytes, offset, digest("HCP1", View(bytes).first(offset)));
  return bytes;
}

bool same_entry(int dir, const std::string &name, const struct stat &held) {
  struct stat named{};
  return ::fstatat(dir, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 &&
         held.st_dev == named.st_dev && held.st_ino == named.st_ino && named.st_nlink == 1;
}

void publish(int dir, const std::string &name, View bytes) {
  // Reserve only marked, private cache files. Even a corrupt or empty one can
  // be replaced safely. An unrelated file in this position disables caching.
  struct stat old{};
  const bool replace = ::fstatat(dir, name.c_str(), &old, AT_SYMLINK_NOFOLLOW) == 0;
  if (replace) {
    if (!S_ISREG(old.st_mode))
      return;
    Fd existing(::openat(dir, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!owned(existing.get(), old))
      return;
  } else if (errno != ENOENT)
    return;
  std::random_device random;
  const auto temp =
      ".hive-checkpoint-stage-" + std::to_string(random()) + "-" + std::to_string(random());
  Fd file(::openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  struct stat held{};
  if (::fstat(file.get(), &held) != 0)
    return;
  if (mark_new(file.get())) {
    while (!bytes.empty()) {
      const auto n = ::write(file.get(), bytes.data(), bytes.size());
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        break;
      bytes = bytes.subspan(static_cast<std::size_t>(n));
    }
    if (bytes.empty() && same_entry(dir, temp, held) && (!replace || same_entry(dir, name, old)) &&
        rename_cache(dir, temp.c_str(), name.c_str(), replace))
      return;
  }
  if (same_entry(dir, temp, held))
    (void)::unlinkat(dir, temp.c_str(), 0);
}
} // namespace

std::optional<AppendState> load_checkpoint(int dir, const std::string &name, int fd,
                                           ValidationStats &stats) {
  try {
    auto before = stamp(fd);
    if (!before)
      return std::nullopt;
    const auto path = "." + name + ".hive-checkpoint";
    struct stat st{};
    if (::fstatat(dir, path.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode))
      return std::nullopt;
    Fd cache(::openat(dir, path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!owned(cache.get(), st) || st.st_size < 0 || U(st.st_size) < encoded_size(1) ||
        U(st.st_size) > encoded_size(Limits{}.max_generations))
      return std::nullopt;
    Bytes bytes(st.st_size);
    read_exact(cache.get(), bytes, 0, stats.checkpoint_bytes);
    const U end = bytes.size() - digest_size;
    valid(std::ranges::equal(signature, View(bytes).first(8)) &&
              std::ranges::equal(*before, slice(bytes, 8, before->size())) &&
              zero(slice(bytes, 112, 16)) &&
              digest("HCP1", View(bytes).first(end)) == field_digest(bytes, end),
          "stale or corrupt checkpoint");
    std::array<Byte, page> footer{};
    auto h = read_append_head(fd, footer, stats.data_bytes);
    valid(h.end == get(*before, 16) && get(bytes, 72) == h.generation &&
              bytes.size() == encoded_size(h.generation) && field_digest(bytes, 80) == h.root,
          "wrong checkpoint head");
    auto state = restore(fd, h, footer, bytes, stats.data_bytes);
    if (stamp(fd) == before)
      return state;
  } catch (const Error &) {
    // A cache miss has no bearing on whether the database is valid.
  }
  return std::nullopt;
}

void publish_checkpoint(int dir, const std::string &name, int fd,
                        const AppendState &state) noexcept {
  try {
    if (const auto identity = stamp(fd); identity && get(*identity, 16) == state.head.end)
      publish(dir, "." + name + ".hive-checkpoint", encode(state, *identity));
  } catch (...) {
    // The primary commit is already durable. Cache publication is best effort.
  }
}
} // namespace hivedb::detail
#else
namespace hivedb::detail {
// No cross-open shortcut without a trustworthy file content generation.
std::optional<AppendState> load_checkpoint(int, const std::string &, int, ValidationStats &) {
  return std::nullopt;
}
void publish_checkpoint(int, const std::string &, int, const AppendState &) noexcept {}
} // namespace hivedb::detail
#endif
