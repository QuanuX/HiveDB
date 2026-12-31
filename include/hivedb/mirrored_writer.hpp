// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/writer.hpp>

#include <functional>

namespace hivedb {
struct MirrorHead {
  std::uint64_t file_id, stream, epoch, generation, last_seq;
  Digest root;
  bool operator==(const MirrorHead &) const = default;
};

// A peer returns this envelope only after an exact append or a reconciled retry
// is the latest durable publication on its store. The transport authenticates
// the peer. A digest binds content, not the identity of the party sending it.
struct MirrorAck {
  std::string peer;
  MirrorHead head;
  Receipt receipt;
  Digest input_digest;
};

using MirrorEndpoint =
    std::function<MirrorAck(const MirrorHead &, std::uint64_t, std::span<const Row>)>;

// One externally fenced sequencer, two independent durable stores. The caller
// persists its last acknowledged head and pending input before dispatch so it
// can reconstruct the writer after a crash. Endpoint callbacks are synchronous
// and must not re-enter the writer. Any dispatch error can leave a partial
// commit. Retry exactly the same input before accepting another request.
class MirroredWriter {
public:
  MirroredWriter(const MirrorHead &head, std::string primary, std::string replica);
  MirroredWriter(const MirroredWriter &) = delete;
  MirroredWriter &operator=(const MirroredWriter &) = delete;
  [[nodiscard]] const MirrorHead &head() const noexcept { return head_; }
  Receipt append(std::uint64_t request_id, std::span<const Row> rows, const MirrorEndpoint &primary,
                 const MirrorEndpoint &replica);

private:
  MirrorHead head_;
  std::string primary_, replica_;
  std::optional<Digest> pending_;
};

// Apply one mirrored request to a D02 replica. Check the verified stream,
// epoch, file, generation and root under its exclusive file lock. A historical
// receipt behind a later head cannot acknowledge a new replicated publication.
MirrorAck append_mirror_replica(const std::filesystem::path &path, std::string peer,
                                const MirrorHead &parent, std::uint64_t request_id,
                                std::span<const Row> rows);
} // namespace hivedb
