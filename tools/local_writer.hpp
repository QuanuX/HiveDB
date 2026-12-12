// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/writer.hpp>

namespace hive {
void serve(const std::filesystem::path &file, std::uint64_t file_id,
           const std::filesystem::path &socket);
hivedb::Receipt submit(const std::filesystem::path &file, std::uint64_t file_id,
                       const std::filesystem::path &socket, const hivedb::Digest &parent,
                       std::uint64_t request, std::span<const hivedb::Row> rows,
                       hivedb::ValidationStats &stats);
} // namespace hive
