// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/writer.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <future>
#include <limits.h>
#include <list>
#include <mutex>
#include <thread>

namespace hivedb {
// Byte counts bound owned row payload, including the publication in progress.
// The request cap separately bounds bookkeeping. Equal byte limits disable resizing.
struct BufferLimits {
  std::size_t min_bytes = 32 * 1024, max_bytes = 500'000'000;
  std::size_t max_requests = 65'536, group_width = 4;
};

struct BufferStats {
  std::size_t budget_bytes{}, peak_budget_bytes{}, pending_bytes{}, peak_bytes{};
  std::size_t pending_requests{}, peak_requests{}, allocated_bytes{}, peak_allocated_bytes{};
  std::uint64_t reuses{};
  std::uint64_t admitted{}, refused{}, committed{}, failed{}, publications{}, grows{}, shrinks{};
  std::uint64_t prepared_rotations{}, preparation_waits{};
};

struct SegmentSpec {
  std::filesystem::path path;
  std::uint64_t stream, epoch, file_id;
  bool operator==(const SegmentSpec &) const = default;
};

struct DurableAppend {
  Receipt receipt;
  std::chrono::steady_clock::time_point completed;
  std::size_t width;
  std::uint64_t file_id;
};

// An ordered stream of NEW requests. Concurrent callers must sequence input.
// Admission owns a copy but conveys no durability. A null result means retry
// this same input later. Only a successful future supplies a durable receipt.
// Use resolve() after an ambiguous result. Never use across fork.
class BufferedWriter {
  struct Payload {
    explicit Payload(std::size_t n) : size(n), data(std::make_unique_for_overwrite<Row[]>(n)) {}
    std::size_t size;
    std::unique_ptr<Row[]> data;
    std::unique_ptr<Payload> next;
    std::size_t bytes() const { return size * sizeof(Row); }
  };
  struct Segment {
    SegmentSpec current;
    std::optional<SegmentSpec> following;
  };
  // One private stage and at most one retiring session, independent of queue
  // depth. Only the publication worker consumes stages. No thread appends
  // through a retired session. Joining also cleans an unused preparation.
  class Lookahead {
    using Task = std::packaged_task<std::unique_ptr<PreparedSegment>()>;
    std::mutex mutex_;
    std::condition_variable ready_;
    Task job_;
    bool stopping_{};
    std::thread thread_;

    void run() {
      for (;;) {
        Task task;
        {
          std::unique_lock lock(mutex_);
          ready_.wait(lock, [&] { return stopping_ || job_.valid(); });
          if (!job_.valid())
            return;
          task.swap(job_);
        }
        task(); // packaged_task transports exceptions to the ordered boundary.
      }
    }

  public:
    Lookahead() : thread_([this] { run(); }) {}
    ~Lookahead() {
      request_stop();
      thread_.join();
    }
    void request_stop() {
      {
        std::lock_guard lock(mutex_);
        stopping_ = true;
      }
      ready_.notify_one();
    }
    std::future<std::unique_ptr<PreparedSegment>>
    start(std::optional<SegmentSpec> spec, std::unique_ptr<AppendSession> retired) {
      Task task([spec = std::move(spec), old = std::move(retired)]() mutable {
        old.reset();
        return spec ? std::make_unique<PreparedSegment>(spec->path, spec->stream, spec->epoch,
                                                        spec->file_id)
                    : nullptr;
      });
      auto future = task.get_future();
      {
        std::lock_guard lock(mutex_);
        job_.swap(task);
      }
      ready_.notify_one();
      return future;
    }
  };
  struct Item {
    std::optional<Segment> segment;
    std::uint64_t id;
    std::unique_ptr<Payload> payload;
    std::promise<DurableAppend> reply;
  };
  using Queue = std::list<Item>;

public:
  BufferedWriter(const std::filesystem::path &path, std::uint64_t file_id, Digest parent,
                 BufferLimits limits = {}, std::optional<SegmentSpec> next = std::nullopt)
      : limits_(limits), parent_(parent), file_id_(file_id) {
    if (limits.min_bytes < sizeof(Row) || limits.min_bytes > limits.max_bytes ||
        !limits.max_requests || !limits.group_width || limits.group_width > max_group_requests)
      throw Error(Errc::invalid_input, "invalid buffer limits");
    stats_.budget_bytes = stats_.peak_budget_bytes = limits.min_bytes;
    writer_ = std::make_unique<AppendSession>(path, file_id);
    if (next) {
      validate(*next);
      lookahead_.emplace();
      expected_ = std::move(next);
    }
    worker_ = std::thread([this] { run(); });
  }

  BufferedWriter(const BufferedWriter &) = delete;
  BufferedWriter &operator=(const BufferedWriter &) = delete;
  ~BufferedWriter() { stop(); }

  [[nodiscard]] std::optional<std::future<DurableAppend>> try_submit(std::uint64_t id,
                                                                     std::span<const Row> rows) {
    return enqueue(id, rows, std::nullopt);
  }

  // Admit a segment boundary together with its first request. The worker
  // publishes the file exclusively after finishing all prior publications.
  // With lookahead enabled, the boundary must match the prior hint exactly.
  // The optional following spec schedules one further private preparation.
  [[nodiscard]] std::optional<std::future<DurableAppend>>
  try_start_segment(const std::filesystem::path &path, std::uint64_t stream, std::uint64_t epoch,
                    std::uint64_t file_id, std::uint64_t id, std::span<const Row> rows,
                    std::optional<SegmentSpec> following = std::nullopt) {
    SegmentSpec spec{path, stream, epoch, file_id};
    validate(spec);
    if (following)
      validate(*following);
    if (rows.empty() || rows.front().arrival_seq != 1)
      throw Error(Errc::invalid_input, "invalid initial sequence");
    return enqueue(id, rows, Segment{std::move(spec), std::move(following)});
  }

  [[nodiscard]] BufferStats stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
  }

  // Drain admitted inputs, release the session, and surface any worker failure.
  // Call explicitly to observe failures even if some futures were discarded.
  void close() {
    stop();
    if (error_)
      std::rethrow_exception(error_);
  }

private:
  static void validate(const SegmentSpec &spec) {
    const auto &path = spec.path;
    if (!spec.stream || !spec.epoch || !spec.file_id || !path.has_filename() ||
        path.native().size() >= PATH_MAX || path.native().find('\0') != std::string::npos)
      throw Error(Errc::invalid_input, "invalid segment");
  }

  std::optional<std::future<DurableAppend>> enqueue(std::uint64_t id, std::span<const Row> rows,
                                                    std::optional<Segment> segment) {
    if (!id || rows.empty())
      throw Error(Errc::invalid_input, "zero request ID or empty batch");
    if (rows.size() > max_batch_rows || rows.size_bytes() > limits_.max_bytes)
      throw Error(Errc::capacity, "request exceeds buffer or batch limit");
    const auto first = rows.front().arrival_seq;
    if (!first || first > Limits{}.max_rows - (rows.size() - 1))
      throw Error(Errc::invalid_input, "arrival position out of range");
    for (std::size_t i = 1; i < rows.size(); ++i)
      if (rows[i].arrival_seq != first + i)
        throw Error(Errc::invalid_input, "noncontiguous input");
    std::unique_lock lock(mutex_);
    if (error_)
      std::rethrow_exception(error_);
    if (closed_)
      throw Error(Errc::invalid_input, "writer closed");
    if (!segment && next_ && first != next_)
      throw Error(Errc::invalid_input, "out-of-order submission");
    if (stats_.pending_requests >= limits_.max_requests ||
        rows.size_bytes() > limits_.max_bytes - stats_.pending_bytes) {
      ++stats_.refused;
      return std::nullopt;
    }
    const auto demand = stats_.pending_bytes + rows.size_bytes();
    while (stats_.budget_bytes < demand) {
      stats_.budget_bytes += std::min(stats_.budget_bytes, limits_.max_bytes - stats_.budget_bytes);
      ++stats_.grows;
      quiet_ = 0;
    }
    stats_.peak_budget_bytes = std::max(stats_.peak_budget_bytes, stats_.budget_bytes);
    // Allocate the queue node and promise before changing payload ownership.
    auto &item = pending_.emplace_back();
    std::future<DurableAppend> future;
    try {
      item.segment = std::move(segment);
      item.id = id;
      future = item.reply.get_future();
      item.payload = acquire(rows);
    } catch (...) {
      pending_.pop_back();
      throw;
    }
    next_ = first + rows.size();
    ++stats_.admitted;
    ++stats_.pending_requests;
    stats_.pending_bytes = demand;
    stats_.peak_bytes = std::max(stats_.peak_bytes, stats_.pending_bytes);
    stats_.peak_requests = std::max(stats_.peak_requests, stats_.pending_requests);
    lock.unlock();
    ready_.notify_one();
    return future;
  }

  void stop() noexcept {
    std::lock_guard join(join_mutex_);
    if (!worker_.joinable())
      return;
    {
      std::lock_guard lock(mutex_);
      // Once admission is closed and the final group has finished, no future
      // rotation can need the helper. Wake both threads during the same close.
      // An already queued preparation still runs to completion before join.
      if (!closed_ && stats_.pending_requests == 0 && lookahead_)
        lookahead_->request_stop();
      closed_ = true;
    }
    ready_.notify_one();
    worker_.join();
  }

  void evict() {
    stats_.allocated_bytes -= free_->bytes();
    auto victim = std::move(free_);
    free_ = std::move(victim->next);
    --free_count_;
  }

  std::unique_ptr<Payload> acquire(std::span<const Row> rows) {
    std::unique_ptr<Payload> block;
    // Keep only exact-size row arrays. Bound retained nodes as well as bytes.
    auto *link = &free_;
    while (*link && (*link)->size != rows.size())
      link = &(*link)->next;
    if (*link) {
      block = std::move(*link);
      *link = std::move(block->next);
      --free_count_;
      ++stats_.reuses;
    } else {
      while (free_ && (rows.size_bytes() > stats_.budget_bytes - stats_.allocated_bytes ||
                       free_count_ >= limits_.max_requests - stats_.pending_requests))
        evict();
      block = std::make_unique<Payload>(rows.size());
      stats_.allocated_bytes += rows.size_bytes();
      stats_.peak_allocated_bytes = std::max(stats_.peak_allocated_bytes, stats_.allocated_bytes);
    }
    std::copy(rows.begin(), rows.end(), block->data.get());
    return block;
  }

  void release(Queue &batch) {
    for (auto &item : batch) {
      --stats_.pending_requests;
      stats_.pending_bytes -= item.payload->bytes();
      item.payload->next = std::move(free_);
      free_ = std::move(item.payload);
      ++free_count_;
    }
    batch.clear();
  }

  void run() noexcept {
    Queue batch;
    for (;;) {
      std::array<AppendRequest, max_group_requests> requests{};
      std::size_t count = 0;
      std::size_t bytes = 0;
      {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return closed_ || !pending_.empty(); });
        if (pending_.empty())
          break;
        // Never wait for a group to fill. No payload copy on the worker.
        while (count < limits_.group_width && !pending_.empty()) {
          auto &item = pending_.front();
          if (count && item.segment)
            break;
          requests[count++] = {item.id, {item.payload->data.get(), item.payload->size}};
          bytes += item.payload->bytes();
          batch.splice(batch.end(), pending_, pending_.begin());
        }
      }
      bool prepared = false, waited = false;
      try {
        // A completely idle writer never creates a staging inode. Launch
        // preparation alongside the first publication, also on an existing
        // stream whose very first admitted operation is a rotation.
        if (expected_ && !prepared_.valid())
          prepared_ = lookahead_->start(expected_, nullptr);
        if (auto &next = batch.front().segment; next) {
          const auto &spec = next->current;
          if (expected_) {
            if (spec != *expected_)
              throw Error(Errc::invalid_input, "prepared segment does not match rotation");
            waited = prepared_.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
            auto fresh = prepared_.get()->activate();
            prepared_ = lookahead_->start(next->following, std::move(writer_));
            expected_ = std::move(next->following);
            writer_ = std::move(fresh);
            prepared = true;
          } else {
            if (next->following)
              throw Error(Errc::invalid_input, "lookahead requires an initial segment hint");
            writer_.reset();
            create(spec.path, spec.stream, spec.epoch, spec.file_id);
            writer_ = std::make_unique<AppendSession>(spec.path, spec.file_id);
          }
          file_id_ = spec.file_id;
          parent_ = {};
        }
        std::vector<Receipt> receipts;
        Receipt single{};
        if (count == 1) {
          single = writer_->append(parent_, requests[0].request_id, requests[0].rows);
          parent_ = single.root;
        } else {
          receipts = writer_->append_group(parent_, std::span(requests).first(count));
          parent_ = receipts.back().root;
        }
        const auto completed = std::chrono::steady_clock::now();
        std::lock_guard lock(mutex_);
        std::size_t index = 0;
        for (auto &item : batch) {
          item.reply.set_value({count == 1 ? single : receipts[index], completed, count, file_id_});
          ++index;
        }
        ++stats_.publications;
        stats_.prepared_rotations += prepared;
        stats_.preparation_waits += waited;
        stats_.committed += count;
        release(batch);
        // Hysteresis prevents rapid growth/shrink during alternating bursts.
        if (std::max(bytes, stats_.pending_bytes) >
            std::max(limits_.min_bytes, stats_.budget_bytes / 4))
          quiet_ = 0;
        else if (stats_.budget_bytes > limits_.min_bytes && ++quiet_ == 16) {
          stats_.budget_bytes = std::max(limits_.min_bytes, stats_.budget_bytes / 2);
          while (stats_.allocated_bytes > stats_.budget_bytes)
            evict();
          ++stats_.shrinks;
          quiet_ = 0;
        }
      } catch (...) {
        std::lock_guard lock(mutex_);
        closed_ = true;
        error_ = std::current_exception();
        stats_.failed += stats_.pending_requests;
        for (auto &item : batch)
          item.reply.set_exception(error_);
        // A queued request never reached the writer. Its caller can distinguish
        // cancellation from a possibly durable in-flight publication.
        for (auto &item : pending_)
          item.reply.set_exception(cancelled_);
        release(batch);
        release(pending_);
        break;
      }
    }
    writer_.reset();
    lookahead_.reset();
    try {
      if (prepared_.valid())
        if (auto unused = prepared_.get())
          unused->discard();
    } catch (...) {
      // A speculative failure must not cancel previously durable receipts.
      // Preserve an earlier publication failure as the primary close error.
      std::lock_guard lock(mutex_);
      if (!error_)
        error_ = std::current_exception();
    }
    std::lock_guard lock(mutex_);
    while (free_)
      evict();
  }

  const BufferLimits limits_;
  Digest parent_;
  std::uint64_t file_id_;
  std::unique_ptr<AppendSession> writer_;
  std::optional<Lookahead> lookahead_;
  std::optional<SegmentSpec> expected_;
  std::future<std::unique_ptr<PreparedSegment>> prepared_;
  const std::exception_ptr cancelled_ = std::make_exception_ptr(
      Error(Errc::io, "cancelled before publication after preceding failure"));
  mutable std::mutex mutex_;
  std::mutex join_mutex_;
  std::condition_variable ready_;
  BufferStats stats_;
  Queue pending_;
  std::unique_ptr<Payload> free_;
  std::size_t free_count_{};
  std::uint64_t next_{};
  unsigned quiet_{};
  bool closed_{};
  std::exception_ptr error_;
  std::thread worker_;
};
} // namespace hivedb
