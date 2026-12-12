// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "change_watch.hpp"
#include "checkpoint.hpp"
#include "mirror_input.hpp"
#include <cstdio>
#ifndef _WIN32
#include "mirror_grant.hpp"
#endif
#include <random>
#if defined(__linux__)
#include <linux/fs.h>
#include <linux/magic.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif

namespace hivedb {
using namespace detail;

namespace {
void sync_fd(int fd) {
#ifdef _WIN32
  win32::sync(fd);
#else
  while (::fsync(fd) != 0) {
    if (errno == EINTR)
      continue;
    throw Error(Errc::outcome_unknown, "sync failed, reconcile before retry");
  }
#endif
}
void write_all(int fd, U offset, View bytes) {
  while (!bytes.empty()) {
#ifdef _WIN32
    auto n = win32::write_at(fd, bytes.data(), bytes.size(), offset);
#else
    auto n = ::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
    if (n < 0 && errno == EINTR)
      continue;
#endif
    require(n > 0, Errc::outcome_unknown, "write failed, reconcile before retry");
    bytes = bytes.subspan(static_cast<std::size_t>(n));
    offset += static_cast<U>(n);
  }
}
Bytes encode_slot(const Head &h) {
  Bytes s(page);
  copy(s, 0, magic);
  put(s, 10, 2, 2);
  put(s, 12, page, 4);
  put(s, 16, h.generation);
  put(s, 24, h.footer);
  put(s, 32, h.generation ? page : 0);
  put(s, 40, h.end);
  put(s, 48, h.stream);
  put(s, 56, h.epoch);
  copy(s, 72, h.root);
  put(s, 104, h.file_id);
  put(s, 112, schema);
  if (h.group_width > 1) {
    put(s, 64, group_feature);
    put(s, 120, h.group_width);
  }
  copy(s, 4064, digest("D02S", View{s}.first(4064)));
  return s;
}
struct Directory {
#ifdef _WIN32
  std::filesystem::path parent, name;
  Fd fd;
  explicit Directory(const std::filesystem::path &path)
      : parent(std::filesystem::absolute(path).parent_path()), name(path.filename()),
        fd(win32::open_directory(parent)) {}
  int open_existing() const { return win32::open_file(parent / name, win32::Access::update); }
  int create_stage(const std::string &stage) const {
    return win32::open_file(parent / stage, win32::Access::stage);
  }
  bool same_name(int descriptor, const std::filesystem::path &component) const {
    return win32::same(descriptor, parent / component);
  }
  bool same_parent() const { return win32::same(fd.get(), parent, true); }
  bool remove_stage(int descriptor, const std::string &stage) const noexcept {
    try {
      return same_name(descriptor, stage) && win32::discard(descriptor);
    } catch (...) {
      return false;
    }
  }
#else
  Fd fd;
  std::string name;
  std::filesystem::path parent;
  explicit Directory(const std::filesystem::path &path)
      : fd(::open(path.has_parent_path() ? path.parent_path().c_str() : ".",
                  O_RDONLY | O_DIRECTORY | O_CLOEXEC)),
        name(path.filename().string()), parent(path.has_parent_path() ? path.parent_path() : ".") {}
  int open_existing() const {
    return ::openat(fd.get(), name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  }
  int create_stage(const std::string &stage) const {
    return ::openat(fd.get(), stage.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  }
  bool remove_stage(int descriptor, const std::string &stage) const noexcept {
    return same_name(descriptor, stage) && ::unlinkat(fd.get(), stage.c_str(), 0) == 0;
  }
  bool same_name(int descriptor, const std::string &component) const {
    struct stat held{}, named{};
    return ::fstat(descriptor, &held) == 0 && S_ISREG(held.st_mode) && held.st_nlink == 1 &&
           ::fstatat(fd.get(), component.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 &&
           held.st_dev == named.st_dev && held.st_ino == named.st_ino;
  }
  bool same_parent() const {
    struct stat held{}, named{};
    return ::fstat(fd.get(), &held) == 0 && ::stat(parent.c_str(), &named) == 0 &&
           held.st_dev == named.st_dev && held.st_ino == named.st_ino;
  }
#endif
  void same_file(int descriptor, Errc error) const {
    require(same_parent() && same_name(descriptor, name), error,
            "store identity changed or aliased");
  }
};
struct LockedStore {
  Directory dir;
  Fd file;
  explicit LockedStore(const std::filesystem::path &p, int mode = exclusive_lock)
      : dir(p), file(dir.open_existing()) {
    file.lock(mode);
    dir.same_file(file.get(), Errc::io);
  }
  // Arm the staging cleanup guard before locking or writing can fail.
  LockedStore(const std::filesystem::path &p, const std::string &stage)
      : dir(p), file(dir.create_stage(stage)) {}
  Verified inspect(U file_id) const {
    auto state = read_locked(file.get(), {});
    require(state.head.version == 2, Errc::unsupported_feature, "D01 is read-only");
    require(state.head.file_id == file_id, Errc::stale_head, "file identity mismatch");
    return state;
  }
  AppendState full(ValidationStats &stats) const {
    return read_append_state(file.get(), stats.data_bytes);
  }
  void reconcile() const {
    sync_fd(file.get());
#ifndef _WIN32
    sync_fd(dir.fd.get());
#endif
    dir.same_file(file.get(), Errc::outcome_unknown);
  }
};
// Locate the original request in the root-bound footer history. Re-read only
// that chunk so a retry compares exact row bytes, even after later commits.
std::optional<Receipt> retry(int fd, const AppendState &state, const Digest &parent, U request_id,
                             std::span<const Row> rows, ValidationStats &stats) {
  for (const auto &f : state.journal) {
    if (get(f, 176) != request_id)
      continue;
    const U first = get(f, 40), last = get(f, 48);
    require(field_digest(f, 112) == parent && last - first + 1 == rows.size(), Errc::conflict,
            "request ID bound to different input");
    Bytes chunk(get(f, 32));
    read_exact(fd, chunk, get(f, 24), stats.data_bytes);
    valid(digest("D02C", chunk) == field_digest(f, 80), "retry chunk digest mismatch");
    const U stride = chunk.size() / 4;
    for (U j = 0; j < rows.size(); ++j) {
      const U pos = j * 8;
      Row original{get(chunk, pos), get_signed(chunk, stride + pos),
                   get_signed(chunk, 2 * stride + pos), get_signed(chunk, 3 * stride + pos)};
      require(rows[j] == original, Errc::conflict, "request ID bound to different input");
    }
    std::array<Byte, page> footer{};
    copy(footer, 0, f);
    stats.mode = "retry";
    return Receipt{request_id, get(f, 8), first, last, digest("D02F", footer)};
  }
  require(!state.head.degraded, Errc::outcome_unknown,
          "cannot establish absence from a degraded head");
  return std::nullopt;
}

#ifndef _WIN32
int publish_new(int dir, const char *from, const char *to) {
#if defined(__APPLE__)
  return ::renameatx_np(dir, from, dir, to, RENAME_EXCL);
#elif defined(__FreeBSD__) && defined(AT_RENAME_NOREPLACE)
  return ::renameat2(dir, from, dir, to, AT_RENAME_NOREPLACE);
#elif defined(__linux__) && defined(SYS_renameat2)
  return static_cast<int>(::syscall(SYS_renameat2, dir, from, dir, to, RENAME_NOREPLACE));
#else
  errno = ENOTSUP;
  return -1;
#endif
}
#endif

std::string stage_name(const std::filesystem::path &p) {
  check_path(p);
  std::random_device random;
  auto temp = ".hive-stage-" + std::to_string(random()) + "-" + std::to_string(random());
  if (temp.size() == p.filename().native().size())
    temp += '-'; // Also avoid a name collision on a case-insensitive filesystem.
  return temp;
}

std::string checked_stage_name(const std::filesystem::path &p, U stream, U epoch, U file_id) {
  require(stream && epoch && file_id, Errc::invalid_input, "identifiers must be nonzero");
  return stage_name(p);
}

Bytes genesis(U stream, U epoch, U file_id) {
  Head h;
  h.end = data_start;
  h.stream = stream;
  h.epoch = epoch;
  h.file_id = file_id;
  auto bytes = encode_slot(h);
  bytes.resize(data_start, 0);
  std::copy_n(bytes.begin(), page, bytes.begin() + page);
  return bytes;
}

struct Publication {
  LockedStore &store;
  const std::string &temp;
  const decltype(process_id()) owner = process_id();
  bool cleanup_armed = true;

  ~Publication() {
    if (cleanup_armed && owner == process_id())
      (void)store.dir.remove_stage(store.file.get(), temp);
  }
  void discard() {
    // Never retry a removal by name after losing identity or an ambiguous
    // unlink. The owner retains the descriptor until after the check.
    cleanup_armed = false;
    require(store.dir.remove_stage(store.file.get(), temp),
            Errc::io, "could not remove unused prepared segment");
  }
  void prepare(View bytes) const {
    store.file.lock(exclusive_lock);
    write_all(store.file.get(), 0, bytes);
    sync_fd(store.file.get());
  }
  void verify_genesis(View expected) const {
    // Compare both slots byte-for-byte. A recoverable degraded head, another
    // valid file's genesis and an unpublished tail are all unacceptable here.
    const auto fd = store.file.get();
#ifdef _WIN32
    valid(win32::size(fd, true) == data_start, "unexpected prepared file size");
#else
    struct stat st{};
    require(::fstat(fd, &st) == 0, Errc::io, "cannot inspect prepared file");
    require(st.st_uid == ::geteuid() && !(st.st_mode & (S_IRWXG | S_IRWXO | S_IXUSR | S_ISUID |
                                                       S_ISGID | S_ISVTX)),
            Errc::io, "prepared file is no longer private");
    valid(st.st_size == static_cast<off_t>(data_start), "unexpected prepared file size");
#endif
    std::array<Byte, data_start> bytes;
    U count{};
    read_exact(fd, bytes, 0, count);
    valid(std::ranges::equal(bytes, expected), "prepared genesis changed");
  }
  void publish() {
    auto &[dir, file] = store;
    require(dir.same_parent() && dir.same_name(file.get(), temp), Errc::io,
            "staging identity changed");
#ifdef _WIN32
    win32::publish(dir.parent / temp, dir.parent / dir.name);
#else
    if (publish_new(dir.fd.get(), temp.c_str(), dir.name.c_str()) != 0) {
      if (errno == EEXIST)
        throw Error(Errc::conflict, "destination already exists");
      if (errno == ENOTSUP || errno == ENOSYS || errno == EINVAL)
        throw Error(Errc::unsupported_feature, "atomic no-replace publication unavailable");
      throw Error(Errc::outcome_unknown, "publication failed, inspect destination");
    }
#endif
    cleanup_armed = false;
#ifndef _WIN32
    sync_fd(dir.fd.get());
#endif
    dir.same_file(file.get(), Errc::outcome_unknown);
  }
};
} // namespace

void create(const std::filesystem::path &p, U stream, U epoch, U file_id) {
  const auto temp = checked_stage_name(p, stream, epoch, file_id);
  LockedStore store(p, temp);
  Publication publication{store, temp};
  publication.prepare(genesis(stream, epoch, file_id));
  publication.publish();
}

// Publish the immutable payload before its manifest entry. On retry, an
// existing object must match exactly, including size, before reuse.
void detail::store_immutable(const std::filesystem::path &path, View bytes) {
#ifdef _WIN32
  if (win32::missing(path)) {
#else
  struct stat info{};
  if (::lstat(path.c_str(), &info) != 0) {
    require(errno == ENOENT, Errc::io, "cannot inspect record path");
#endif
    try {
      const auto stage = stage_name(path);
      LockedStore store(path, stage);
      Publication publication{store, stage};
      publication.prepare(bytes);
      publication.publish();
      return;
    } catch (const Error &error) {
      if (error.code() != Errc::conflict)
        throw;
    }
  }
#ifdef _WIN32
  // Windows byte-range locks are mandatory. Reconciliation only compares
  // and flushes this immutable object. A pinned snapshot can still read it.
  LockedStore stored(path, shared_lock);
#else
  LockedStore stored(path);
#endif
  const auto fd = stored.file.get();
#ifdef _WIN32
  valid(win32::size(fd, true) == bytes.size(), "record object size changed");
#else
  require(::fstat(fd, &info) == 0, Errc::io, "cannot inspect record object");
  valid(info.st_size == static_cast<off_t>(bytes.size()), "record object size changed");
#endif
  std::array<Byte, 65536> buffer;
  U read = 0;
  while (read < bytes.size()) {
    auto part = Mut{buffer}.first(std::min<U>(buffer.size(), bytes.size() - read));
    const auto expected = bytes.subspan(read, part.size());
    read_exact(fd, part, read, read);
    valid(std::ranges::equal(part, expected), "record object differs from retry");
  }
  stored.reconcile();
}

namespace {
void check_batch(U file_id, U request_id, std::span<const Row> rows) {
  require(file_id && request_id && !rows.empty(), Errc::invalid_input, "empty batch or zero ID");
  require(rows.size() <= max_batch_rows, Errc::capacity, "batch exceeds 32768 rows");
}

constexpr std::size_t tag_bytes = 4;

// One BLAKE3 update can hash the full power-of-two subtree in parallel.
// The four private scratch bytes may overlap the tail of the preceding
// staged field. Restore them before any payload is submitted to the kernel.
Digest staged_digest(const char (&tag)[tag_bytes + 1], Mut preimage) {
  std::array<Byte, tag_bytes> saved;
  std::memcpy(saved.data(), preimage.data(), saved.size());
  std::memcpy(preimage.data(), tag, tag_bytes);
  blake3_hasher hash;
  blake3_hasher_init(&hash);
  blake3_hasher_update(&hash, preimage.data(), preimage.size());
  Digest result;
  blake3_hasher_finalize(&hash, result.data(), result.size());
  copy(preimage, 0, saved);
  return result;
}

// Stage all members against a private state. Validation or allocation failure
// in the last member must leave even the unpublished tail untouched.
Receipt prepare(AppendState &state, U request_id, std::span<const Row> rows, Mut storage) {
  auto &[h, logical, journal, last_exchange] = state;
  const U n = rows.size(), size = chunk_size(n), count = state.count();
  const Limits caps{};
  require(h.generation < caps.max_generations && n <= caps.max_rows - count &&
              size + page <= caps.max_bytes - h.end,
          Errc::capacity, "file capacity exhausted");
  auto chunk = storage.subspan(tag_bytes, size);
  auto footer = storage.last(page);
  const U stride = size / 4;
  // Every word in the live columns is overwritten. Explicitly zero slack even
  // when a prior, differently shaped publication occupied the same allocation.
  for (U col = 0; col < 4; ++col)
    std::ranges::fill(chunk.subspan(col * stride + n * 8, stride - n * 8), Byte{});
  std::ranges::fill(footer, Byte{});
  I lo = std::numeric_limits<I>::max(), hi = std::numeric_limits<I>::min();
  U regressions = 0;
  auto prev = count ? last_exchange : rows.front().exchange_ns;
  for (U j = 0; j < n; ++j) {
    auto &row = rows[j];
    require(row.arrival_seq == count + j + 1, Errc::invalid_input,
            "noncontiguous arrival sequence");
    put(chunk, j * 8, row.arrival_seq);
    put(chunk, stride + j * 8, U(row.ingress_ns));
    put(chunk, 2 * stride + j * 8, U(row.exchange_ns));
    put(chunk, 3 * stride + j * 8, U(row.value));
    lo = std::min(lo, row.exchange_ns);
    hi = std::max(hi, row.exchange_ns);
    regressions += (row.exchange_ns < prev);
    prev = row.exchange_ns;
  }
  logical.rows(rows);
  std::memcpy(footer.data(), "HIVED02F", 8);
  put(footer, 8, h.generation + 1);
  put(footer, 16, h.footer);
  put(footer, 24, h.end);
  put(footer, 32, size);
  put(footer, 40, rows.front().arrival_seq);
  put(footer, 48, rows.back().arrival_seq);
  put(footer, 56, U(lo));
  put(footer, 64, U(hi));
  put(footer, 72, regressions);
  copy(footer, 80, staged_digest("D02C", storage.first(tag_bytes + size)));
  copy(footer, 112, h.root);
  copy(footer, 144, logical.finish());
  put(footer, 176, request_id);
  put(footer, 184, h.stream);
  put(footer, 192, h.epoch);
  put(footer, 200, h.file_id);
  put(footer, 208, schema);
  const auto start = h.end;
  h.generation++;
  h.footer = start + size;
  h.end = h.footer + page;
  h.root = staged_digest("D02F", storage.last(tag_bytes + page));
  copy(journal.emplace_back(), 0, View(footer).first(FooterPrefix{}.size()));
  last_exchange = prev;
  return {request_id, h.generation, rows.front().arrival_seq, rows.back().arrival_seq, h.root};
}

// Allocate before writing. A session reuses at most one group's staging area.
// No scratch bytes are ever considered validated history.
struct Staging {
  std::unique_ptr<Byte[]> bytes;
  std::size_t capacity{};
  Mut acquire(std::size_t payload_size) {
    const auto size = tag_bytes + payload_size;
    if (size > capacity) {
      bytes = std::make_unique_for_overwrite<Byte[]>(size);
      std::fill_n(bytes.get(), tag_bytes, Byte{});
      capacity = size;
    }
    return {bytes.get(), size};
  }
};

void publish(LockedStore &store, Head &h, View payload, U width) {
  h.group_width = width;
  const auto slot = encode_slot(h);
  auto fd = store.file.get();
  store.dir.same_file(fd, Errc::io);
  // Submit the whole contiguous chunk/footer sequence to the kernel. The
  // existing short-write loop completes it before either durability barrier.
  write_all(fd, h.end - payload.size(), payload);
  sync_fd(fd);
  store.dir.same_file(fd, Errc::outcome_unknown);
  h.index = 1 - h.index;
  write_all(fd, h.index * page, slot);
  // The previous creator may have been interrupted after rename.
  store.reconcile();
}

Receipt commit(LockedStore &store, AppendState &state, U file_id, const Digest &parent,
               U request_id, std::span<const Row> rows, ValidationStats &stats, Staging &staging) {
  auto &h = state.head;
  require(h.file_id == file_id, Errc::stale_head, "file identity mismatch");
  if (auto prior = retry(store.file.get(), state, parent, request_id, rows, stats)) {
    store.reconcile();
    return *prior;
  }
  require(h.root == parent, Errc::stale_head, "expected root changed");
  auto payload = staging.acquire(chunk_size(rows.size()) + page);
  auto result = prepare(state, request_id, rows, payload);
  publish(store, h, payload.subspan(tag_bytes), 1);
  return result;
}

std::vector<Receipt> commit_group(LockedStore &store, AppendState &state, U file_id,
                                  const Digest &parent, std::span<const AppendRequest> requests,
                                  ValidationStats &stats, Staging &staging) {
  auto &h = state.head;
  require(h.file_id == file_id, Errc::stale_head, "file identity mismatch");
  // A retry must describe a contiguous range that is already committed.
  // Never extend an old prefix with a new suffix under a single acknowledgement.
  std::size_t known = 0;
  for (const auto &r : requests)
    known += std::ranges::any_of(state.journal,
                                 [&](const auto &f) { return get(f, 176) == r.request_id; });
  require(!h.degraded || known == requests.size(), Errc::outcome_unknown,
          "cannot establish absence from a degraded head");
  require(!known || known == requests.size(), Errc::conflict, "mixed retry and new requests");
  std::vector<Receipt> receipts;
  receipts.reserve(requests.size());
  if (known) {
    auto prior = parent;
    for (const auto &r : requests) {
      const auto found = retry(store.file.get(), state, prior, r.request_id, r.rows, stats);
      valid(found.has_value(), "missing group member");
      receipts.push_back(*found);
      prior = found->root;
    }
    store.reconcile();
  } else {
    require(h.root == parent, Errc::stale_head, "expected root changed");
    U bytes = 0, count = 0;
    for (const auto &r : requests) {
      count += r.rows.size();
      bytes += chunk_size(r.rows.size()) + page;
    }
    const Limits caps{};
    require(requests.size() <= caps.max_generations - h.generation &&
                count <= caps.max_rows - state.count() && bytes <= caps.max_bytes - h.end,
            Errc::capacity, "group exceeds file capacity");
    auto payload = staging.acquire(bytes);
    auto remaining = payload;
    for (const auto &r : requests) {
      const auto length = chunk_size(r.rows.size()) + page;
      receipts.push_back(prepare(state, r.request_id, r.rows, remaining.first(tag_bytes + length)));
      remaining = remaining.subspan(length);
    }
    publish(store, h, payload.subspan(tag_bytes), requests.size());
  }
  return receipts;
}

// The uninterrupted exclusive lock establishes continuity for cooperating
// writers. Metadata is an extra invalidation signal, never a cross-open proof.
using SessionStamp = std::array<U, 5>;
std::optional<SessionStamp> session_stamp(int fd) {
#ifdef _WIN32
  // Win32 last-write time can be delayed until close. Never infer continuity from it.
  (void)fd;
  return std::nullopt;
#else
  struct stat st{};
  if (::fstat(fd, &st) != 0 || st.st_size < 0)
    return std::nullopt;
#if defined(__APPLE__)
  const auto modified = st.st_mtimespec, changed = st.st_ctimespec;
#else
  const auto modified = st.st_mtim, changed = st.st_ctim;
#endif
  return SessionStamp{U(st.st_size), U(modified.tv_sec), U(modified.tv_nsec), U(changed.tv_sec),
                      U(changed.tv_nsec)};
#endif
}
} // namespace

Receipt append(const std::filesystem::path &p, U file_id, const Digest &parent, U request_id,
               std::span<const Row> rows) {
  ValidationStats stats;
  return append(p, file_id, parent, request_id, rows, stats);
}

Receipt append(const std::filesystem::path &p, U file_id, const Digest &parent, U request_id,
               std::span<const Row> rows, ValidationStats &stats) {
  stats = {};
  check_path(p);
  check_batch(file_id, request_id, rows);
  LockedStore store(p);
#ifdef _WIN32
  auto state = store.full(stats);
  Staging staging;
  return commit(store, state, file_id, parent, request_id, rows, stats, staging);
#else
  auto state = load_checkpoint(store.dir.fd.get(), store.dir.name, store.file.get(), stats);
  const bool hit = state.has_value();
  if (hit)
    stats.mode = "incremental";
  else
    state = store.full(stats);
  Staging staging;
  auto result = commit(store, *state, file_id, parent, request_id, rows, stats, staging);
  // A fully verified retry can rebuild a cache lost between sync and reply.
  if (!state->head.degraded && (!hit || stats.mode != "retry"))
    publish_checkpoint(store.dir.fd.get(), store.dir.name, store.file.get(), *state);
  return result;
#endif
}

namespace {
MirrorAck append_locked_mirror(LockedStore &store, AppendState &state, ValidationStats &stats,
                               std::string peer, const MirrorHead &parent, U id,
                               std::span<const Row> rows, const Digest &input) {
  const auto &h = state.head;
  require(h.version == 2 && !h.degraded && h.file_id == parent.file_id &&
              h.stream == parent.stream && h.epoch == parent.epoch,
          Errc::stale_head, "mirrored file identity or health mismatch");
  const bool fresh = h.generation == parent.generation && h.root == parent.root &&
                     state.count() == parent.last_seq;
  const bool replay = h.generation == parent.generation + 1 &&
                      state.count() == rows.back().arrival_seq &&
                      get(state.journal.back(), 176) == id;
  require(fresh || replay, Errc::stale_head, "replica has an unexpected head");
  Staging staging;
  const auto receipt = commit(store, state, parent.file_id, parent.root, id, rows, stats, staging);
  require(receipt.generation == h.generation && receipt.root == h.root, Errc::conflict,
          "replica returned a historical receipt");
  return {std::move(peer),
          {h.file_id, h.stream, h.epoch, h.generation, state.count(), h.root},
          receipt,
          input};
}
} // namespace

MirrorAck append_mirror_replica(const std::filesystem::path &path, std::string peer,
                                const MirrorHead &parent, U id, std::span<const Row> rows) {
  require(!peer.empty(), Errc::invalid_input, "empty mirror peer identity");
  const Digest input = mirror_input_digest(parent, id, rows);
  check_path(path);
  LockedStore store(path);
  ValidationStats stats;
  auto state = store.full(stats);
  return append_locked_mirror(store, state, stats, std::move(peer), parent, id, rows, input);
}

#ifndef _WIN32
Digest mirror_pending_digest(const MirrorHead &parent, U id, std::span<const Row> rows) {
  return mirror_input_digest(parent, id, rows);
}

namespace {
void require_closed_copy(const LockedStore &store, const Head &h) {
  struct stat st{};
  require(::fstat(store.file.get(), &st) == 0, Errc::io, "cannot inspect recovery copy");
  require(!h.degraded && st.st_size == static_cast<off_t>(h.end), Errc::outcome_unknown,
          "degraded or unpublished recovery state");
}

// Full D02 verification includes both slots, the entire footer chain, all
// chunk and logical digests and request uniqueness. Never use a checkpoint.
AppendState mirror_frontier(const LockedStore &store, const MirrorHead &parent, U request_id,
                            std::span<const Row> rows) {
  ValidationStats stats;
  auto state = store.full(stats);
  const auto &h = state.head;
  require_closed_copy(store, h);
  require(h.file_id == parent.file_id && h.stream == parent.stream && h.epoch == parent.epoch &&
              (h.generation == parent.generation || h.generation == parent.generation + 1),
          Errc::stale_head, "unexpected recovery identity or generation");
  // A valid successor alone is insufficient. Verify its exact input and parent.
  const auto prior = retry(store.file.get(), state, parent.root, request_id, rows, stats);
  if (h.generation == parent.generation) {
    require(h.root == parent.root && state.count() == parent.last_seq, Errc::stale_head,
            "recovery parent mismatch");
    require(!prior, Errc::conflict, "pending ID already acknowledged");
    require(chunk_size(rows.size()) + page <= Limits{}.max_bytes - h.end, Errc::capacity,
            "recovery copy has no room for pending request");
  } else {
    require(h.group_width == 1 && prior && prior->generation == h.generation &&
                prior->root == h.root && prior->first_seq == parent.last_seq + 1 &&
                prior->last_seq == rows.back().arrival_seq,
            Errc::conflict, "unwitnessed successor");
  }
  return state;
}

void require_witness(const AppendState &state, const MirrorRecoveryPlan &plan) {
  const auto &parent = plan.acknowledged;
  require(parent.generation <= state.journal.size(), Errc::stale_head, "missing witnessed history");
  const auto logical = parent.generation ? field_digest(state.journal[parent.generation - 1], 144)
                                         : logical_start(parent.stream, parent.epoch).finish();
  require(logical == plan.logical_digest, Errc::stale_head, "witness logical digest mismatch");
}

AppendState recovery_copy(const LockedStore &store, const MirrorRecoveryPlan &plan,
                          std::span<const Row> rows) {
  auto state = mirror_frontier(store, plan.acknowledged, plan.request_id, rows);
  require_witness(state, plan);
  return state;
}

void require_distinct_targets(const LockedStore &source, const LockedStore &dest) {
  struct stat a{}, b{};
  require(::fstat(source.file.get(), &a) == 0 && ::fstat(dest.file.get(), &b) == 0, Errc::io,
          "cannot compare recovery files");
  require(a.st_dev != b.st_dev || a.st_ino != b.st_ino, Errc::conflict,
          "recovery files are aliases");
}

// Keep both target locks through both durability barriers and the last grant
// check. The term is revalidated at each target immediately before its commit.
Receipt append_locked_pair(LockedStore &source, AppendState &left, LockedStore &dest,
                           AppendState &right, const MirrorRecoveryPlan &plan,
                           const MirrorFence &fence, const MirrorHead &parent, U request_id,
                           std::span<const Row> rows, const Digest &input) {
  const auto confirm = [&](MirrorRecoveryStep step) {
    require(fence(plan, step), Errc::stale_head, "mirror grant not current");
    source.dir.same_file(source.file.get(), Errc::outcome_unknown);
    dest.dir.same_file(dest.file.get(), Errc::outcome_unknown);
  };
  const auto endpoint = [&](LockedStore &store, AppendState &state, const std::string &peer,
                            MirrorRecoveryStep step) -> MirrorEndpoint {
    return [&, step](const MirrorHead &head, U id, std::span<const Row> batch) {
      confirm(step);
      ValidationStats stats;
      return append_locked_mirror(store, state, stats, peer, head, id, batch, input);
    };
  };
  try {
    MirroredWriter writer(parent, plan.survivor, plan.replacement);
    auto receipt = writer.append(
        request_id, rows, endpoint(source, left, plan.survivor, MirrorRecoveryStep::survivor),
        endpoint(dest, right, plan.replacement, MirrorRecoveryStep::replacement));
    confirm(MirrorRecoveryStep::acknowledge);
    return receipt;
  } catch (...) {
    throw Error(Errc::outcome_unknown, "mirrored commit interrupted, reconcile exact intent");
  }
}

void seed_replacement(const LockedStore &source, LockedStore &stage, U end) {
  stage.file.lock(exclusive_lock);
  Bytes buffer(128 * 1024);
  U read{};
  while (read < end) {
    const auto offset = read;
    auto part = Mut(buffer).first(std::min<U>(buffer.size(), end - read));
    read_exact(source.file.get(), part, offset, read);
    write_all(stage.file.get(), offset, part);
  }
  sync_fd(stage.file.get());
}
} // namespace

struct LocalMirrorGrant::Impl {
  LockedStore journal;
  const decltype(process_id()) owner = process_id();
  const MirrorRecoveryPlan recovery;
  const std::vector<Row> pending;
  const Digest assignment;
  MirrorAck grant;

  Impl(const std::filesystem::path &path, const MirrorHead &anchor, const MirrorRecoveryPlan &plan,
       std::span<const Row> rows)
      : journal(path), recovery(plan), pending(rows.begin(), rows.end()),
        assignment(recovery_assignment(plan)) {
    ValidationStats stats;
    auto state = journal.full(stats);
    require_closed_copy(journal, state.head);
    require(state.head.generation == anchor.generation ||
                state.head.generation == anchor.generation + 1,
            Errc::stale_head, "unexpected term journal generation");
    U previous = 0;
    for (const auto &footer : state.journal) {
      const auto term = get(footer, 176);
      require(term > previous && get(footer, 48) == get(footer, 40) + 1, Errc::corrupt,
              "invalid term journal");
      previous = term;
    }
    if (anchor.generation)
      require(get(state.journal[anchor.generation - 1], 176) == plan.previous_term,
              Errc::stale_head, "previous term differs from journal");
    // One durable request per term. A lost reply can only replay the same
    // parent and the same two rows at the journal's current head.
    const std::array<Row, 2> claim{{
        {anchor.last_seq + 1, std::bit_cast<I>(plan.previous_term), get_signed(assignment, 0),
         get_signed(assignment, 8)},
        {anchor.last_seq + 2, std::bit_cast<I>(plan.term), get_signed(assignment, 16),
         get_signed(assignment, 24)},
    }};
    const auto input = mirror_input_digest(anchor, plan.term, claim);
    grant = append_locked_mirror(journal, state, stats, "journal", anchor, plan.term, claim, input);
  }
};

LocalMirrorGrant::LocalMirrorGrant(const std::filesystem::path &journal, const MirrorHead &anchor,
                                   const MirrorRecoveryPlan &plan, std::span<const Row> rows) {
  check_path(journal);
  check_mirror_head(anchor);
  check_recovery_plan(plan, rows);
  require(journal.is_absolute() && plan.survivor_path.is_absolute() &&
              plan.replacement_path.is_absolute() && journal != plan.survivor_path &&
              journal != plan.replacement_path && anchor.file_id != plan.acknowledged.file_id &&
              anchor.stream == plan.acknowledged.stream &&
              anchor.epoch == plan.acknowledged.epoch && anchor.last_seq == 2 * anchor.generation,
          Errc::invalid_input, "invalid recovery journal assignment");
  impl_ = std::make_unique<Impl>(journal, anchor, plan, rows);
}
LocalMirrorGrant::~LocalMirrorGrant() = default;
Receipt LocalMirrorGrant::receipt() const noexcept { return impl_->grant.receipt; }

bool LocalMirrorGrant::operator()(const MirrorRecoveryPlan &plan,
                                  MirrorRecoveryStep) const noexcept {
  try {
    // The granted append passes the journal owner's immutable, already-bound
    // assignment. External plans still require a complete digest comparison.
    // Always reread and validate the journal itself at every barrier.
    if (impl_->owner != process_id() ||
        (&plan != &impl_->recovery && recovery_assignment(plan) != impl_->assignment))
      return false;
    const auto &journal = impl_->journal;
    ValidationStats stats;
    const auto state = journal.full(stats);
    require_closed_copy(journal, state.head);
    journal.dir.same_file(journal.file.get(), Errc::stale_head);
    const auto &h = state.head;
    return impl_->grant.head ==
           MirrorHead{h.file_id, h.stream, h.epoch, h.generation, state.count(), h.root};
  } catch (...) {
    return false;
  }
}

Receipt recover_mirror(const MirrorRecoveryPlan &grant, std::span<const Row> pending,
                       const MirrorFence &fence, MirrorRecoveryMode mode) {
  const auto plan = grant;
  const auto &parent = plan.acknowledged;
  check_recovery_plan(plan, pending);
  require((mode == MirrorRecoveryMode::create || mode == MirrorRecoveryMode::resume) && fence,
          Errc::invalid_input, "invalid recovery mode or missing fence");
  // Keep callbacks from accidentally changing a caller-owned retry buffer.
  const std::vector<Row> rows(pending.begin(), pending.end());
  const auto guard = [&](MirrorRecoveryStep step) {
    require(fence(plan, step), Errc::stale_head, "recovery grant not current");
  };
  guard(MirrorRecoveryStep::open);
  LockedStore source(plan.survivor_path);
  auto left = recovery_copy(source, plan, rows);
  const auto restore = [&](LockedStore &dest, Publication *publication) {
    require_distinct_targets(source, dest);
    auto right = recovery_copy(dest, plan, rows);
    if (publication) {
      require(left.head == right.head, Errc::corrupt, "recovery seed differs from survivor");
      guard(MirrorRecoveryStep::publish);
      source.dir.same_file(source.file.get(), Errc::io);
      publication->publish();
    }
    return append_locked_pair(source, left, dest, right, plan, fence, parent, plan.request_id, rows,
                              plan.pending_digest);
  };
  if (mode == MirrorRecoveryMode::resume) {
    LockedStore dest(plan.replacement_path);
    return restore(dest, nullptr);
  }
  const auto temp = stage_name(plan.replacement_path);
  LockedStore dest(plan.replacement_path, temp);
  Publication publication{dest, temp};
  seed_replacement(source, dest, left.head.end);
  return restore(dest, &publication);
}

Receipt append_granted_mirror(const LocalMirrorGrant &grant, const Receipt &restored,
                              const MirrorHead &parent, U id, std::span<const Row> rows) {
  const auto &plan = grant.impl_->recovery;
  const auto &pending = grant.impl_->pending;
  const auto &base = plan.acknowledged;
  require(grant(plan, MirrorRecoveryStep::open), Errc::stale_head, "mirror grant not current");
  const auto input = mirror_input_digest(parent, id, rows);
  require(restored.request_id == plan.request_id && restored.generation == base.generation + 1 &&
              restored.first_seq == base.last_seq + 1 &&
              restored.last_seq == pending.back().arrival_seq && parent.file_id == base.file_id &&
              parent.stream == base.stream && parent.epoch == base.epoch &&
              parent.generation >= restored.generation && parent.last_seq >= restored.last_seq,
          Errc::stale_head, "missing restored dual parent");
  LockedStore source(plan.survivor_path), dest(plan.replacement_path);
  require_distinct_targets(source, dest);
  const auto verified = [&](const LockedStore &store) {
    auto state = mirror_frontier(store, parent, id, rows);
    require_witness(state, plan);
    // Even a later, internally valid head must descend from the exact request
    // restored under this grant. Compare the original bytes on each target.
    ValidationStats stats;
    require(retry(store.file.get(), state, base.root, plan.request_id, pending, stats) == restored,
            Errc::conflict, "restored request not present on this target");
    return state;
  };
  auto left = verified(source);
  auto right = verified(dest);
  return append_locked_pair(source, left, dest, right, plan, std::cref(grant), parent, id, rows,
                            input);
}
#endif

struct ReopenCache::Impl {
  const std::filesystem::path path;
  const U file_id;
  const decltype(process_id()) owner = process_id();
  Impl(const std::filesystem::path &p, U id) : path(p), file_id(id) {}

#if defined(__linux__)
  std::optional<AppendState> previous;
  std::optional<ChangeWatch> watch;
  std::optional<SessionStamp> stamp;

  static bool supported(int fd) noexcept {
    struct statfs fs{};
    struct stat st{};
    return ::fstatfs(fd, &fs) == 0 && fs.f_type == EXT4_SUPER_MAGIC && ::fstat(fd, &st) == 0 &&
           st.st_uid == ::geteuid() && st.st_nlink == 1;
  }
#endif

  AppendState load(const LockedStore &store, ValidationStats &stats) {
#if defined(__linux__)
    const int fd = store.file.get();
    auto prior = std::exchange(previous, std::nullopt);
    const bool eligible = supported(fd);
    if (eligible && prior && stamp && (*stamp)[0] == prior->head.end && watch &&
        session_stamp(fd) == stamp && watch->reopened(fd)) {
      std::array<Byte, page> footer{};
      try {
        if (read_append_head(fd, footer, stats.data_bytes, &*prior) == prior->head &&
            session_stamp(fd) == stamp && watch->unchanged()) {
          stats.mode = "reopen";
          return std::move(*prior);
        }
      } catch (const Error &) {
        // A failed probe is never a reason to accept the cached state.
      }
    }
    watch.reset();
    if (eligible)
      watch.emplace(fd, true);
#endif
    return store.full(stats);
  }

  void save([[maybe_unused]] int fd, [[maybe_unused]] AppendState &&state,
            [[maybe_unused]] bool wrote) noexcept {
#if defined(__linux__)
    // Called with the new exclusive lock still held. Leave the subsequent
    // close-write record queued for the next independent acquisition.
    if (!watch || state.head.degraded || !(wrote ? watch->after_write() : watch->unchanged()))
      return;
    stamp = session_stamp(fd);
    if (stamp && (*stamp)[0] == state.head.end)
      previous = std::move(state);
#endif
  }
};

ReopenCache::ReopenCache(const std::filesystem::path &path, U file_id) {
  check_path(path);
  require(file_id != 0, Errc::invalid_input, "zero file ID");
  impl_ = std::make_unique<Impl>(path, file_id);
}
ReopenCache::~ReopenCache() = default;

Receipt ReopenCache::append(const Digest &parent, U request_id, std::span<const Row> rows) {
  ValidationStats stats;
  return append(parent, request_id, rows, stats);
}

Receipt ReopenCache::append(const Digest &parent, U request_id, std::span<const Row> rows,
                            ValidationStats &stats) {
  stats = {};
  require(bool(impl_), Errc::outcome_unknown, "cache closed, reconcile before retry");
  require(impl_->owner == process_id(), Errc::io, "inherited reopen cache");
  check_batch(impl_->file_id, request_id, rows);
  LockedStore store(impl_->path);
  auto state = impl_->load(store, stats);
  try {
    Staging staging;
    auto result = commit(store, state, impl_->file_id, parent, request_id, rows, stats, staging);
    impl_->save(store.file.get(), std::move(state), stats.mode != "retry");
    return result;
  } catch (const Error &e) {
    if (e.code() == Errc::outcome_unknown)
      impl_.reset();
    throw;
  }
}

struct AppendSession::Impl {
  LockedStore store;
  Staging staging;
  const U file_id;
  const decltype(process_id()) owner = process_id();
  std::optional<AppendState> previous;
  std::optional<SessionStamp> stamp;
  std::optional<ChangeWatch> watch;

  Impl(const std::filesystem::path &p, U id) : store(p), file_id(id) {}
  Impl(const std::filesystem::path &p, U id, const std::string &stage)
      : store(p, stage), file_id(id) {}

  AppendState next(ValidationStats &stats) {
    const auto fd = store.file.get();
    store.dir.same_file(fd, Errc::io);
    auto state = std::exchange(previous, std::nullopt);
    if (state && stamp && (*stamp)[0] == state->head.end && session_stamp(fd) == stamp && watch &&
        watch->unchanged()) {
      std::array<Byte, page> footer{};
      try {
        if (read_append_head(fd, footer, stats.data_bytes, &*state) == state->head) {
          stats.mode = "session";
          return std::move(*state);
        }
      } catch (const Error &) {
        // Let the full decoder handle degraded heads and positive retries.
      }
    }
    watch.reset();
    return store.full(stats);
  }

  void remember(AppendState &&state, bool wrote) {
    const int fd = store.file.get();
#if defined(__linux__)
    if (!watch)
      watch.emplace(fd);
    else if (!(wrote ? watch->after_write() : watch->unchanged())) {
      // An unexpected event or a lost queue invalidates continuity. Force a
      // full verification before arming a new watch on the held descriptor.
      watch.reset();
    }
#else
    (void)wrote;
    watch.emplace(fd);
#endif
    stamp = session_stamp(fd);
    previous = std::move(state);
  }
};

AppendSession::AppendSession(const std::filesystem::path &p, U file_id) {
  check_path(p);
  require(file_id != 0, Errc::invalid_input, "zero file ID");
  impl_ = std::make_unique<Impl>(p, file_id);
}
AppendSession::AppendSession(std::unique_ptr<Impl> prepared) noexcept : impl_(std::move(prepared)) {}
AppendSession::~AppendSession() = default;

Snapshot AppendSession::locked_snapshot() const {
  return impl_->store.inspect(impl_->file_id).snapshot;
}

struct PreparedSegment::Impl {
  // Allocate the eventual session before creating its file. The guard unwinds
  // before the session and the stage name, including on constructor failure.
  const std::string temp;
  const Bytes expected;
  std::unique_ptr<AppendSession> session;
  Publication publication;

  Impl(const std::filesystem::path &p, U stream, U epoch, U id)
      : temp(checked_stage_name(p, stream, epoch, id)), expected(genesis(stream, epoch, id)),
        session(new AppendSession(std::make_unique<AppendSession::Impl>(p, id, temp))),
        publication{session->impl_->store, temp} {
    publication.prepare(expected);
  }
};

PreparedSegment::PreparedSegment(const std::filesystem::path &p, U stream, U epoch, U file_id)
    : impl_(std::make_unique<Impl>(p, stream, epoch, file_id)) {}
PreparedSegment::~PreparedSegment() = default;

void PreparedSegment::discard() {
  require(bool(impl_), Errc::invalid_input, "prepared segment already consumed");
  require(impl_->publication.owner == process_id(), Errc::io, "inherited prepared segment");
  auto pending = std::move(impl_);
  pending->publication.discard();
}

std::unique_ptr<AppendSession> PreparedSegment::activate() {
  require(bool(impl_), Errc::invalid_input, "prepared segment already consumed");
  require(impl_->publication.owner == process_id(), Errc::io, "inherited prepared segment");
  auto pending = std::move(impl_);
  pending->publication.verify_genesis(pending->expected);
  pending->publication.publish();
  return std::move(pending->session);
}

Receipt AppendSession::append(const Digest &parent, U request_id, std::span<const Row> rows) {
  ValidationStats stats;
  return append(parent, request_id, rows, stats);
}

Receipt AppendSession::append(const Digest &parent, U request_id, std::span<const Row> rows,
                              ValidationStats &stats) {
  stats = {};
  require(bool(impl_), Errc::outcome_unknown, "session closed, reconcile before retry");
  require(impl_->owner == process_id(), Errc::io, "inherited writer session");
  check_batch(impl_->file_id, request_id, rows);
  auto state = impl_->next(stats);
  try {
    auto receipt = commit(impl_->store, state, impl_->file_id, parent, request_id, rows, stats,
                          impl_->staging);
    impl_->remember(std::move(state), stats.mode != "retry");
    return receipt;
  } catch (const Error &e) {
    if (e.code() == Errc::outcome_unknown)
      impl_.reset(); // Release the fence so a separate resolve can establish the outcome.
    throw;
  }
}

std::vector<Receipt> AppendSession::append_group(const Digest &parent,
                                                 std::span<const AppendRequest> requests) {
  ValidationStats stats;
  return append_group(parent, requests, stats);
}

std::vector<Receipt> AppendSession::append_group(const Digest &parent,
                                                 std::span<const AppendRequest> requests,
                                                 ValidationStats &stats) {
  stats = {};
  require(bool(impl_), Errc::outcome_unknown, "session closed, reconcile before retry");
  require(impl_->owner == process_id(), Errc::io, "inherited writer session");
  require(!requests.empty(), Errc::invalid_input, "empty group");
  require(requests.size() <= max_group_requests, Errc::capacity, "group exceeds 32 requests");
  for (std::size_t i = 0; i < requests.size(); ++i) {
    const auto &r = requests[i];
    check_batch(impl_->file_id, r.request_id, r.rows);
    for (const auto &previous : requests.first(i))
      require(previous.request_id != r.request_id, Errc::conflict, "duplicate request in group");
  }
  auto state = impl_->next(stats);
  try {
    auto receipts =
        commit_group(impl_->store, state, impl_->file_id, parent, requests, stats, impl_->staging);
    impl_->remember(std::move(state), stats.mode != "retry");
    return receipts;
  } catch (const Error &e) {
    if (e.code() == Errc::outcome_unknown)
      impl_.reset();
    throw;
  }
}

std::optional<Receipt> resolve(const std::filesystem::path &p, U file_id, U id) {
  check_path(p);
  require(file_id && id, Errc::invalid_input, "zero identifier");
  LockedStore store(p);
  auto verified = store.inspect(file_id);
  auto receipt = verified.snapshot.resolve(id);
  store.reconcile();
  return receipt;
}
} // namespace hivedb
