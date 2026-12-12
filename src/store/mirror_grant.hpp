// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "mirror_input.hpp"
#include <hivedb/mirror_recovery.hpp>

namespace hivedb::detail {
inline void check_recovery_plan(const MirrorRecoveryPlan &p, std::span<const Row> rows) {
  check_path(p.survivor_path);
  check_path(p.replacement_path);
  require(p.survivor_path != p.replacement_path && !p.former_primary.empty() &&
              !p.survivor.empty() && !p.replacement.empty() && p.survivor != p.replacement &&
              p.former_primary != p.survivor && p.former_primary != p.replacement &&
              p.previous_term && p.term > p.previous_term,
          Errc::invalid_input, "invalid recovery identities or term");
  require(mirror_input_digest(p.acknowledged, p.request_id, rows) == p.pending_digest,
          Errc::conflict, "pending input differs from witness");
}

// D02T binds the exact assignment, including native POSIX path bytes.
// Length prefixes prevent peers and paths from running into one another.
inline Digest recovery_assignment(const MirrorRecoveryPlan &p) {
  Hash hash("D02T");
  const auto &h = p.acknowledged;
  for (U field : {h.file_id, h.stream, h.epoch, h.generation, h.last_seq, p.previous_term, p.term,
                  p.request_id})
    hash.number(field);
  hash.update(h.root);
  hash.update(p.logical_digest);
  hash.update(p.pending_digest);
  const auto add = [&](const std::string &s) {
    hash.number(s.size());
    hash.update({reinterpret_cast<const Byte *>(s.data()), s.size()});
  };
  add(p.former_primary);
  add(p.survivor);
  add(p.replacement);
  add(p.survivor_path.native());
  add(p.replacement_path.native());
  return hash.finish();
}
} // namespace hivedb::detail
