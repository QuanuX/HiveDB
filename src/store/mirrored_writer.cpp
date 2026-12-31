// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "mirror_input.hpp"

namespace hivedb {
using detail::require;

MirroredWriter::MirroredWriter(const MirrorHead &head, std::string primary, std::string replica)
    : head_(head), primary_(std::move(primary)), replica_(std::move(replica)) {
  detail::check_mirror_head(head_);
  require(!primary_.empty() && !replica_.empty() && primary_ != replica_, Errc::invalid_input,
          "two distinct durable peer identities required");
}

Receipt MirroredWriter::append(std::uint64_t id, std::span<const Row> rows,
                               const MirrorEndpoint &primary, const MirrorEndpoint &replica) {
  require(primary && replica, Errc::invalid_input, "missing mirrored endpoint");
  const Digest input = detail::mirror_input_digest(head_, id, rows);
  require(!pending_ || *pending_ == input, Errc::conflict, "retry the pending mirrored input");
  pending_ = input;
  const auto apply = [&](const MirrorEndpoint &endpoint, const std::string &peer) {
    const auto ack = endpoint(head_, id, rows);
    const auto &r = ack.receipt;
    const MirrorHead next{head_.file_id,           head_.stream, head_.epoch, head_.generation + 1,
                          rows.back().arrival_seq, r.root};
    require(ack.peer == peer && ack.input_digest == input && ack.head == next &&
                r.request_id == id && r.generation == next.generation &&
                r.first_seq == rows.front().arrival_seq && r.last_seq == next.last_seq &&
                !detail::zero(r.root) && r.root != head_.root,
            Errc::conflict, "invalid durable replica acknowledgement");
    return ack;
  };
  const auto a = apply(primary, primary_);
  const auto b = apply(replica, replica_);
  require(a.receipt == b.receipt, Errc::conflict, "divergent durable replica acknowledgements");
  head_ = a.head;
  pending_.reset();
  return a.receipt;
}
} // namespace hivedb
