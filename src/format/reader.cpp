// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "detail.hpp"
#ifndef HIVEDB_READER_ONLY
#include "store/checkpoint.hpp"
#endif
#include <set>

namespace hivedb::detail {
namespace {
std::optional<Head> candidate(View slot, U index) {
  auto stored = field_digest(slot, 4064);
  const auto body = slot.first(4064);
  // The version is a hint until its checksum verifies. Try the other domain
  // on a mismatch so a sealed but unsupported version still fails closed.
  bool d1 = get(slot, 10, 2) == 1;
  if (digest(d1 ? "D01S" : "D02S", body) != stored) {
    d1 = !d1;
    if (digest(d1 ? "D01S" : "D02S", body) != stored)
      return std::nullopt;
  }
  valid(std::ranges::equal(slot.first(8), magic), "bad magic");
  const U version = get(slot, 10, 2), features = get(slot, 64);
  require(get(slot, 8, 2) == 0 && version == (d1 ? 1U : 2U) && get(slot, 12, 4) == page &&
              (features == 0 || (!d1 && features == group_feature)),
          Errc::unsupported_feature, "unsupported version or feature");
  Head h{index,         version, get(slot, 16),         get(slot, 24), get(slot, 40), get(slot, 48),
         get(slot, 56), 0,       field_digest(slot, 72)};
  valid(h.stream && h.epoch, "zero stream or epoch");
  if (d1) {
    valid(h.generation && zero(body.subspan(104)), "invalid D01 header");
  } else {
    h.file_id = get(slot, 104);
    require(get(slot, 112) == schema, Errc::unsupported_feature, "unsupported schema");
    valid(h.file_id && zero(body.subspan(128)), "invalid D02 header");
    const auto width = get(slot, 120);
    if (features == group_feature) {
      valid(width >= 2 && width <= max_group_requests && width <= h.generation,
            "invalid group width");
      h.group_width = width;
    } else
      valid(width == 0, "unexpected group width");
  }
  if (h.generation == 0) {
    valid(h.end == data_start && h.footer == 0 && get(slot, 32) == 0 && zero(h.root),
          "invalid empty head");
  } else {
    valid(h.footer >= data_start && h.footer % page == 0 && get(slot, 32) == page &&
              h.end > h.footer && h.end - h.footer == page && !zero(h.root),
          "invalid footer reference");
  }
  return h;
}

struct Selection {
  Head head;
  std::optional<Head> alternate;

  void check_parent(U offset, const Digest &root) const {
    if (alternate)
      valid(offset == alternate->footer && root == alternate->root,
            "alternate is not the publication parent");
  }
};

Selection select(View image) {
  const auto a = slice(image, 0, page), b = slice(image, page, page);
  const auto first = candidate(a, 0), second = candidate(b, 1);
  valid(first || second, "no verified superblock");
  if (!first || !second) {
    Head h = first ? *first : *second;
    // D02 initializes two checksummed heads, so a zeroed first commit
    // cannot be confused with an unused genesis slot.
    h.degraded = h.version == 2 || !zero(first ? b : a) || h.generation > 1;
    return {h, {}};
  }
  valid(first->file_id == second->file_id && first->stream == second->stream &&
            first->epoch == second->epoch && first->version == second->version,
        "different slot identities");
  if (first->generation == second->generation) {
    valid(std::ranges::equal(a, b), "competing roots");
    valid(first->version == 1 || first->generation == 0, "duplicated nonempty D02 head");
    return {*first, {}};
  }
  const auto &high = first->generation > second->generation ? *first : *second;
  const auto &low = first->generation > second->generation ? *second : *first;
  valid(high.generation - low.generation == high.group_width, "discontinuous slots");
  return {high, low};
}

// Walk backwards without recursion. Every reader checks the actual complete
// footer page. Append retains only its verified prefix, never a borrowed page.
template <class ReadFooter, class Visit>
void chain(const Selection &selection, U size, const Limits &limits, ReadFooter read_footer,
           Visit visit) {
  const auto &h = selection.head;
  const bool d1 = h.version == 1;
  require(h.generation <= limits.max_generations && (!d1 || h.generation <= 1024), Errc::capacity,
          "generation limit");
  valid(h.end <= size && h.generation <= (h.end - data_start) / (2 * page), "truncated generation");
  U offset = h.footer, remaining = limits.max_rows;
  auto root = h.root;
  for (U gen = h.generation; gen; --gen) {
    auto f = read_footer(offset);
    valid(digest(d1 ? "D01F" : "D02F", f) == root, "footer digest mismatch");
    valid(std::memcmp(f.data(), d1 ? "HIVED01F" : "HIVED02F", 8) == 0 && get(f, 8) == gen,
          "footer identity");
    U parent = get(f, 16), start = get(f, 24), length = get(f, 32), first = get(f, 40),
      last = get(f, 48);
    valid(first > 0 && last >= first && last - first < (d1 ? 8 : max_batch_rows),
          "invalid row range");
    const U n = last - first + 1;
    require(n <= remaining, Errc::capacity, "row limit");
    remaining -= n;
    valid(start >= data_start && start % page == 0 && start < offset && length == offset - start &&
              length == (d1 ? page : chunk_size(n)),
          "invalid chunk extent");
    if (gen == 1)
      valid(start == data_start && parent == 0 && zero(f.subspan(112, 32)), "bad genesis");
    else
      valid(parent >= data_start && parent == start - page, "noncontiguous or cyclic footer");
    if (d1)
      valid(zero(f.subspan(176)), "D01 footer padding");
    else
      valid(get(f, 176) != 0 && get(f, 184) == h.stream && get(f, 192) == h.epoch &&
                get(f, 200) == h.file_id && get(f, 208) == schema && zero(f.subspan(216)),
            "D02 footer binding");
    visit(f, root, start, length, n);
    offset = parent;
    root = field_digest(f, 112);
    if (h.generation - gen + 1 == h.group_width)
      selection.check_parent(offset, root);
  }
}

struct Summary {
  I lo = std::numeric_limits<I>::max(), hi = std::numeric_limits<I>::min();
  U regressions{};
};

Summary validate_rows(View f, View c, U n, U begin, I &previous, Hash *logical,
                      std::vector<Row> *rows) {
  const bool d1 = logical == nullptr;
  const U stride = d1 ? 64 : c.size() / 4;
  valid(n <= stride / 8 && stride <= c.size() / 4, "column extent");
  for (U k = 0; k < 4; ++k)
    valid(zero(slice(c, k * stride + n * 8, stride - n * 8)), "nonzero column padding");
  if (d1)
    valid(zero(c.subspan(256)), "nonzero chunk padding");
  valid(get(f, 40) == begin + 1, "discontinuous arrival range");
  // The column extents above cover all n words. Load unaligned values
  // without type-punning or repeating four bounds checks per row.
  const auto word = [&](U at) {
    if constexpr (std::endian::native == std::endian::little) {
      U value;
      std::memcpy(&value, c.data() + at, sizeof value);
      return value;
    } else {
      return get(c, at);
    }
  };
  Summary summary;
  I last = previous;
  // Transpose directly into a bounded row tile. Larger updates allow the
  // digest backend to process multiple BLAKE3 chunks in parallel.
  std::array<Row, 512> tile;
  for (U at = 0; at < n; at += tile.size()) {
    const auto count = std::min<U>(tile.size(), n - at);
    auto block = std::span(tile).first(count);
    for (U i = 0; i < count; ++i) {
      const U pos = (at + i) * 8;
      block[i] = {word(pos), std::bit_cast<I>(word(stride + pos)),
                  std::bit_cast<I>(word(2 * stride + pos)),
                  std::bit_cast<I>(word(3 * stride + pos))};
    }
    for (U i = 0; i < count; ++i) {
      const auto &r = block[i];
      valid(r.arrival_seq == begin + at + i + 1, "invalid arrival sequence");
      summary.regressions += (begin + at + i != 0 && r.exchange_ns < last);
      last = r.exchange_ns;
      summary.lo = std::min(summary.lo, last);
      summary.hi = std::max(summary.hi, last);
    }
    if (logical)
      logical->rows(block);
    if (rows)
      rows->insert(rows->end(), block.begin(), block.end());
  }
  valid(get_signed(f, 56) == summary.lo && get_signed(f, 64) == summary.hi &&
            get(f, 72) == summary.regressions,
        "invalid exchange summary");
  previous = last;
  return summary;
}

U file_size(int fd, const Limits &limits) {
#ifdef _WIN32
  const U size = win32::size(fd);
#else
  struct stat st{};
  require(::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0, Errc::io,
          "expected regular file");
  const U size = U(st.st_size);
#endif
  require(size <= limits.max_bytes, Errc::capacity, "file byte limit");
  return size;
}
} // namespace

#ifndef HIVEDB_READER_ONLY
Head read_append_head(int fd, Mut footer, U &counter, const AppendState *verified) {
  std::array<Byte, data_start> slots;
  std::array<Byte, page> ancestor;
  read_exact(fd, slots, 0, counter);
  const auto selection = select(slots);
  const auto &head = selection.head;
  valid(head.version == 2 && !head.degraded && head.generation > 0 &&
            head.generation <= Limits{}.max_generations && head.end <= Limits{}.max_bytes,
        "no intact D02 append head");
  const bool known = verified && verified->head == head && verified->journal.size() == head.generation;
  auto offset = head.footer;
  auto root = head.root;
  for (U i = 0; i < head.group_width; ++i) {
    valid(offset >= data_start && offset <= head.end - page && offset % page == 0,
          "invalid publication footer offset");
    // Keep the latest logical digest available for checkpoint resumption.
    auto out = i == 0 ? footer : Mut(ancestor);
    read_exact(fd, out, offset, counter);
    const U generation = head.generation - i;
    if (known) {
      // The same root-bound history already verified every footer byte. Read
      // every byte again and compare its canonical prefix and zero suffix.
      const auto &prefix = verified->journal[generation - 1];
      valid(std::memcmp(out.data(), prefix.data(), prefix.size()) == 0 &&
                zero(out.subspan(prefix.size())), "changed publication footer");
    } else {
      valid(digest("D02F", out) == root, "invalid publication chain");
    }
    valid(get(out, 8) == generation, "invalid publication generation");
    const auto parent = get(out, 16);
    valid(parent < offset, "nondecreasing publication link");
    offset = parent;
    root = field_digest(out, 112);
  }
  selection.check_parent(offset, root);
  return head;
}

AppendState read_append_state(int fd, U &counter) {
  const Limits limits{};
  const U size = file_size(fd, limits);
  std::array<Byte, data_start> slots;
  read_exact(fd, Mut(slots).first(std::min(size, data_start)), 0, counter);
  valid(size >= data_start, "truncated slots");
  const auto selection = select(slots);
  const auto &h = selection.head;
  require(h.version == 2, Errc::unsupported_feature, "D01 is read-only");

  Journal journal;
  std::array<Byte, page> footer;
  U largest = 0;
  chain(
      selection, size, limits,
      [&](U at) {
        read_exact(fd, footer, at, counter);
        return View(footer);
      },
      [&](View f, const Digest &, U, U length, U) {
        if (journal.empty())
          journal.reserve(h.generation);
        copy(journal.emplace_back(), 0, f.first(FooterPrefix{}.size()));
        largest = std::max(largest, length);
      });
  std::ranges::reverse(journal);
  // Unpublished tail bytes still count towards the full read budget. They
  // are never parsed, hashed into the committed prefix or granted coverage.
  const U capacity = std::max(largest, std::min(max_chunk, size - h.end));
  const auto scratch = std::make_unique_for_overwrite<Byte[]>(capacity);
  Mut buffer(scratch.get(), capacity);
  for (U at = h.end; at < size; at += capacity)
    read_exact(fd, buffer.first(std::min(capacity, size - at)), at, counter);

  auto logical = logical_start(h.stream, h.epoch);
  std::set<U> requests;
  I previous = 0;
  U begin = 0;
  bool damaged = false;
  for (const auto &f : journal) {
    auto chunk = buffer.first(get(f, 32));
    read_exact(fd, chunk, get(f, 24), counter);
    // Finish the full read on physical damage, without interpreting any
    // damaged bytes or advancing the logical prefix.
    if (damaged || digest("D02C", chunk) != field_digest(f, 80)) {
      damaged = true;
      continue;
    }
    const U n = get(f, 48) - get(f, 40) + 1;
    validate_rows(f, chunk, n, begin, previous, &logical, nullptr);
    valid(requests.insert(get(f, 176)).second, "duplicate request");
    valid(logical.finish() == field_digest(f, 144), "logical digest mismatch");
    begin += n;
  }
  valid(!damaged, "chunk digest mismatch");
  return {h, logical, std::move(journal), previous};
}

#endif

Verified Decoder::verify(View image, const OpenOptions &opts, Journal *journal) {
  require(image.size() <= opts.limits.max_bytes, Errc::capacity, "file byte limit");
  const auto selection = select(image);
  const auto &h = selection.head;
  require(h.generation >= opts.min_generation &&
              (!opts.expected_root || *opts.expected_root == h.root) &&
              (!opts.expected_file_id || *opts.expected_file_id == h.file_id),
          Errc::stale_head, "unexpected snapshot");
  const bool d1 = h.version == 1;
  struct Extent {
    View footer, chunk;
    Digest root;
    U n;
  };
  std::vector<Extent> extents;
  chain(
      selection, image.size(), opts.limits, [&](U at) { return slice(image, at, page); },
      [&](View f, const Digest &root, U start, U length, U n) {
        auto chunk = slice(image, start, length);
        valid(digest(d1 ? "D01C" : "D02C", chunk) == field_digest(f, 80), "chunk digest mismatch");
        extents.push_back({f, chunk, root, n});
      });
  std::ranges::reverse(extents);
  Snapshot s;
  s.version_ = static_cast<std::uint16_t>(h.version);
  s.file_id_ = h.file_id;
  s.stream_ = h.stream;
  s.epoch_ = h.epoch;
  s.generation_ = h.generation;
  s.degraded_ = h.degraded;
  s.root_ = h.root;
  auto logical = logical_start(h.stream, h.epoch);
  s.logical_ = logical.finish();
  std::set<U> requests;
  I previous = 0;
  for (auto &extent : extents) {
    auto [f, c, root, n] = extent;
    const U begin = s.rows_.size();
    const auto summary = validate_rows(f, c, n, begin, previous, d1 ? nullptr : &logical, &s.rows_);
    s.zones_.push_back({begin, n, summary.lo, summary.hi});
    if (d1) {
      Hash legacy("D01L");
      legacy.number(h.stream);
      legacy.number(h.epoch);
      legacy.number(s.rows_.size());
      for (auto &row : s.rows_)
        legacy.row(row);
      s.logical_ = legacy.finish();
    } else {
      s.logical_ = logical.finish();
      const auto id = get(f, 176);
      valid(requests.insert(id).second, "duplicate request");
      if (journal)
        copy(journal->emplace_back(), 0, f.first(FooterPrefix{}.size()));
      s.receipts_.push_back({id, get(f, 8), begin + 1, begin + n, root});
    }
    valid(s.logical_ == field_digest(f, 144), "logical digest mismatch");
  }
  return {std::move(s), h, logical};
}
void read_exact(int fd, Mut out, U offset, U &counter) {
  while (!out.empty()) {
#ifdef _WIN32
    auto n = win32::read_at(fd, out.data(), out.size(), offset);
#else
    auto n = ::pread(fd, out.data(), std::min<std::size_t>(out.size(), max_chunk),
                     static_cast<off_t>(offset));
    if (n < 0 && errno == EINTR)
      continue;
#endif
    require(n > 0, Errc::io, "short or failed file read");
    out = out.subspan(static_cast<std::size_t>(n));
    offset += static_cast<U>(n);
    counter += static_cast<U>(n);
  }
}

Verified read_locked(int fd, const OpenOptions &opts, Journal *journal, U *counter) {
  Bytes bytes(file_size(fd, opts.limits));
  U discarded{};
  read_exact(fd, bytes, 0, counter ? *counter : discarded);
  return Decoder::verify(bytes, opts, journal);
}
} // namespace hivedb::detail

namespace hivedb {
Snapshot decode(std::span<const std::uint8_t> image, const OpenOptions &opts) {
  return detail::Decoder::verify(image, opts).snapshot;
}
Snapshot decode_exact(std::span<const std::uint8_t> image, const OpenOptions &opts) {
  auto verified = detail::Decoder::verify(image, opts);
  if (verified.head.end != image.size())
    throw Error(Errc::invalid_input, "unpublished tail in closed image");
  return std::move(verified.snapshot);
}
Snapshot open_snapshot(const std::filesystem::path &p, const OpenOptions &opts) {
  detail::check_path(p);
#ifdef _WIN32
  detail::Fd fd(detail::win32::open_file(p));
#else
  detail::Fd fd(::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
#endif
  fd.lock(detail::shared_lock);
  return detail::read_locked(fd.get(), opts).snapshot;
}
} // namespace hivedb
