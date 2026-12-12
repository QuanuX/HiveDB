// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/record_reader.hpp>

#ifndef HIVEDB_READER_ONLY
#include <hivedb/writer.hpp>

namespace hivedb {
std::string encode_wide(std::uint64_t width, std::span<const WideField> fields);
void create_records(const std::filesystem::path &directory, std::uint64_t stream,
                    std::uint64_t epoch, std::uint64_t file_id);
Receipt append_records(const std::filesystem::path &directory, std::uint64_t file_id,
                       const Digest &parent, std::uint64_t request_id,
                       std::span<const Record> batch);
std::optional<Receipt> resolve_records(const std::filesystem::path &directory,
                                       std::uint64_t file_id, std::uint64_t request_id);

// Single producer with one exclusive manifest lock for the lifetime of the session.
class RecordSession {
public:
  RecordSession(const std::filesystem::path &directory, std::uint64_t file_id);
  Receipt append(const Digest &parent, std::uint64_t request_id, std::span<const Record> batch,
                 ValidationStats *manifest_validation = nullptr);

private:
  struct Batch {
    Receipt receipt;
    Digest hash;
  };
  std::filesystem::path directory_;
  AppendSession writer_;
  std::vector<Batch> batches_;
  std::int64_t owner_;
};
} // namespace hivedb
#endif
