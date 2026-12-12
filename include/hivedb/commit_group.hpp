// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/writer.hpp>

#include <algorithm>
#include <exception>
#include <future>
#include <mutex>
#include <utility>

namespace hivedb {
// Concurrent producers submit owned copies to one explicit publication. The
// coordinator alone uses the session and calls publish once, after enrollment.
// No background flush. Destroying an unpublished group breaks its promises.
class CommitGroup {
  struct Pending {
    std::uint64_t id;
    std::vector<Row> rows;
    std::promise<Receipt> reply;
  };

public:
  explicit CommitGroup(Digest initial_parent) : parent_(initial_parent) {}

  // Local errors are synchronous. Gaps between batches, the stream position
  // and the expected parent are checked together by the writer at publication.
  [[nodiscard]] std::future<Receipt> submit(std::uint64_t request_id, std::span<const Row> rows) {
    std::lock_guard lock(mutex_);
    if (closed_ || !request_id || rows.empty())
      throw Error(Errc::invalid_input, "closed group, zero request ID or empty batch");
    if (pending_.size() >= max_group_requests || rows.size() > max_batch_rows ||
        rows.size() > Limits{}.max_rows - row_count_)
      throw Error(Errc::capacity, "commit group capacity exceeded");
    const auto first = rows.front().arrival_seq;
    if (!first || first > Limits{}.max_rows - (rows.size() - 1))
      throw Error(Errc::invalid_input, "arrival sequence out of range");
    for (std::size_t i = 1; i < rows.size(); ++i)
      if (rows[i].arrival_seq != first + i)
        throw Error(Errc::invalid_input, "noncontiguous arrival sequence");
    for (const auto &p : pending_) {
      if (p.id == request_id)
        throw Error(Errc::conflict, "duplicate request ID");
      if (first <= p.rows.back().arrival_seq &&
          p.rows.front().arrival_seq <= rows.back().arrival_seq)
        throw Error(Errc::invalid_input, "overlapping arrival sequences");
    }
    Pending item{request_id, {rows.begin(), rows.end()}, {}};
    auto future = item.reply.get_future();
    pending_.push_back(std::move(item));
    row_count_ += rows.size();
    return future;
  }

  // Release the enrollment lock before I/O. No producer receives a successful
  // receipt until the entire publication has crossed its durability boundary.
  void publish(AppendSession &session) {
    std::vector<Pending> group;
    {
      std::lock_guard lock(mutex_);
      if (std::exchange(closed_, true) || pending_.empty())
        throw Error(Errc::invalid_input, "closed or empty commit group");
      group.swap(pending_);
    }
    std::vector<Receipt> receipts;
    try {
      std::ranges::sort(group, {}, [](const Pending &p) { return p.rows.front().arrival_seq; });
      std::vector<AppendRequest> requests;
      requests.reserve(group.size());
      for (const auto &p : group)
        requests.push_back({p.id, p.rows});
      receipts = session.append_group(parent_, requests);
    } catch (...) {
      const auto failure = std::current_exception();
      for (auto &p : group)
        p.reply.set_exception(failure);
      throw;
    }
    for (std::size_t i = 0; i < group.size(); ++i)
      group[i].reply.set_value(receipts[i]);
  }

private:
  const Digest parent_;
  std::mutex mutex_;
  bool closed_{};
  std::size_t row_count_{};
  std::vector<Pending> pending_;
};
} // namespace hivedb
