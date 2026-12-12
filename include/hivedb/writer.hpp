// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/reader.hpp>
#include <memory>
namespace hivedb {
struct AppendRequest {
  std::uint64_t request_id;
  std::span<const Row> rows;
};
// D02 experimental local files only. All identifiers must be nonzero.
void create(const std::filesystem::path &path, std::uint64_t stream, std::uint64_t epoch,
            std::uint64_t file_id);
// Successful pread bytes for one append, including any failed checkpoint probe.
// A retry returns the original receipt without publishing another generation.
struct ValidationStats {
  std::string_view mode = "full";
  std::uint64_t data_bytes{}, checkpoint_bytes{};
};
// A zero digest names an empty store. The first arrival sequence is 1.
Receipt append(const std::filesystem::path &path, std::uint64_t file_id,
               const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows);
Receipt append(const std::filesystem::path &path, std::uint64_t file_id,
               const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows,
               ValidationStats &stats);

// Open and lock independently on each call. On local Linux ext filesystems
// (tested on ext4), retain verified state and a change observer between calls.
// Otherwise verify in full. One owner thread and process. Cooperating writers only.
// No background process, retained database descriptor, or file checkpoint.
class ReopenCache {
public:
  ReopenCache(const std::filesystem::path &path, std::uint64_t file_id);
  ~ReopenCache();
  ReopenCache(const ReopenCache &) = delete;
  ReopenCache &operator=(const ReopenCache &) = delete;
  Receipt append(const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows);
  Receipt append(const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows,
                 ValidationStats &stats);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A single producer can retain the exclusive file lock across appends. The first
// operation verifies the file in full. Destroy the session to release the lock.
// Do not share a session between threads or use it from a forked child.
class AppendSession {
public:
  AppendSession(const std::filesystem::path &path, std::uint64_t file_id);
  ~AppendSession();
  AppendSession(const AppendSession &) = delete;
  AppendSession &operator=(const AppendSession &) = delete;

  Receipt append(const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows);
  Receipt append(const Digest &expected_root, std::uint64_t request_id, std::span<const Row> rows,
                 ValidationStats &stats);

  // One ordered publication for up to 32 requests. Only the final receipt
  // names the published head. All input spans must live through the call.
  std::vector<Receipt> append_group(const Digest &initial_parent,
                                    std::span<const AppendRequest> requests);
  std::vector<Receipt> append_group(const Digest &initial_parent,
                                    std::span<const AppendRequest> requests,
                                    ValidationStats &stats);

private:
  friend class PreparedSegment;
  friend class RecordSession;
  [[nodiscard]] Snapshot locked_snapshot() const;
  struct Impl;
  explicit AppendSession(std::unique_ptr<Impl> prepared) noexcept;
  std::unique_ptr<Impl> impl_;
};

// Prepare a locked, synced empty D02 file in the destination directory. The
// destination remains untouched until activate() publishes without replacement.
// One activation attempt, even on failure. The returned session retains the
// original lock. No concurrent use or use across fork. As with create(), an
// uncertain publication must be reconciled before retrying.
class PreparedSegment {
public:
  PreparedSegment(const std::filesystem::path &path, std::uint64_t stream, std::uint64_t epoch,
                  std::uint64_t file_id);
  ~PreparedSegment();
  PreparedSegment(const PreparedSegment &) = delete;
  PreparedSegment &operator=(const PreparedSegment &) = delete;
  [[nodiscard]] std::unique_ptr<AppendSession> activate();
  // Consume the stage and check removal of its private name. Destruction
  // alone is best effort. No namespace durability guarantee after a crash.
  void discard();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Reopen under an exclusive fence and re-establish the sync boundary before replying.
std::optional<Receipt> resolve(const std::filesystem::path &path, std::uint64_t file_id,
                               std::uint64_t request_id);
} // namespace hivedb
