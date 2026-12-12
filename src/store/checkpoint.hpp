// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "format/detail.hpp"

namespace hivedb::detail {
struct AppendState {
  Head head;
  Hash logical;
  Journal journal;
  I last_exchange;
  U count() const { return journal.empty() ? 0 : get(journal.back(), 48); }
};

// All access is under the data file's exclusive lock. A checkpoint is disposable.
// Reconciliation, snapshots and manual verification always use the full decoder.
std::optional<AppendState> load_checkpoint(int dir, const std::string &name, int fd,
                                           ValidationStats &stats);
void publish_checkpoint(int dir, const std::string &name, int fd,
                        const AppendState &state) noexcept;
} // namespace hivedb::detail
