// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../format/detail.hpp"
#include <hivedb/mirrored_writer.hpp>

namespace hivedb::detail {
inline void check_mirror_head(const MirrorHead &h) {
  require(h.file_id && h.stream && h.epoch && h.generation <= Limits{}.max_generations &&
              h.last_seq <= Limits{}.max_rows && h.generation <= h.last_seq &&
              (h.generation == 0) == (h.last_seq == 0) && (h.generation == 0) == zero(h.root),
          Errc::invalid_input, "invalid mirrored parent");
}

inline Digest mirror_input_digest(const MirrorHead &h, U request_id, std::span<const Row> rows) {
  check_mirror_head(h);
  require(request_id && !rows.empty(), Errc::invalid_input, "empty batch or zero request ID");
  require(rows.size() <= max_batch_rows && rows.size() <= Limits{}.max_rows - h.last_seq &&
              h.generation < Limits{}.max_generations,
          Errc::capacity, "mirrored append exceeds file limits");
  for (std::size_t i = 0; i < rows.size(); ++i)
    require(rows[i].arrival_seq == h.last_seq + i + 1, Errc::invalid_input,
            "noncontiguous mirrored sequence");
  Hash hash("D02M");
  for (auto field : {h.file_id, h.stream, h.epoch, h.generation, h.last_seq})
    hash.number(field);
  hash.update(h.root);
  hash.number(request_id);
  hash.number(rows.size());
  hash.rows(rows);
  return hash.finish();
}
} // namespace hivedb::detail
