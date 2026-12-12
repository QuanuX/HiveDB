// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#if !defined(_WIN32) && !defined(HIVEDB_READER_ONLY)
#include <hivedb/mirrored_writer.hpp>

namespace hivedb {
// Digest to persist alongside the pending rows *before* the original dispatch.
[[nodiscard]] Digest mirror_pending_digest(const MirrorHead &, std::uint64_t request_id,
                                           std::span<const Row>);

struct MirrorRecoveryPlan {
  MirrorHead acknowledged{};
  Digest logical_digest{};
  std::uint64_t previous_term{}, term{}, request_id{};
  Digest pending_digest{};
  std::string former_primary, survivor, replacement;
  std::filesystem::path survivor_path, replacement_path;
};

enum class MirrorRecoveryMode { create, resume };
enum class MirrorRecoveryStep { open, publish, survivor, replacement, acknowledge };

// The caller must continuously fence other writers at the storage targets
// and own an independently durable, current witness binding this entire plan.
// This synchronous check detects a revoked grant. It cannot create a fence
// or elect a leader. A missing, stale or unavailable grant must return false.
using MirrorFence = std::function<bool(const MirrorRecoveryPlan &, MirrorRecoveryStep)>;

// Optional durable serialization for cooperating coordinators on one host.
// Hold through external witness advancement. Pass std::cref(grant) or combine
// it with the storage-target fence check. The journal is a dedicated D02
// stream with an independently trusted prior head and a separate file ID.
class LocalMirrorGrant {
public:
  LocalMirrorGrant(const std::filesystem::path &journal, const MirrorHead &prior_journal_head,
                   const MirrorRecoveryPlan &, std::span<const Row> pending);
  ~LocalMirrorGrant();
  LocalMirrorGrant(const LocalMirrorGrant &) = delete;
  LocalMirrorGrant &operator=(const LocalMirrorGrant &) = delete;
  [[nodiscard]] Receipt receipt() const noexcept;
  [[nodiscard]] bool operator()(const MirrorRecoveryPlan &, MirrorRecoveryStep) const noexcept;

private:
  friend Receipt append_granted_mirror(const LocalMirrorGrant &, const Receipt &,
                                       const MirrorHead &, std::uint64_t, std::span<const Row>);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Recover one pending D02 request on two local POSIX files. Default publication
// never replaces a file. Explicit resume requires a verified, matching copy.
// On outcome_unknown, keep the same pending intent until fully reconciled.
[[nodiscard]] Receipt recover_mirror(const MirrorRecoveryPlan &, std::span<const Row> pending,
                                     const MirrorFence &,
                                     MirrorRecoveryMode = MirrorRecoveryMode::create);

// Cooperating local targets only. Keep the recovery grant alive. Supply the
// verified recovery receipt and the latest independently witnessed dual head.
// Persist the new request before dispatch and retry partial writes exactly.
[[nodiscard]] Receipt append_granted_mirror(const LocalMirrorGrant &, const Receipt &restored,
                                            const MirrorHead &parent, std::uint64_t request_id,
                                            std::span<const Row> rows);
} // namespace hivedb
#endif
