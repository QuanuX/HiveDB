// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "format/detail.hpp"
#include <hivedb/fix.hpp>
#include <hivedb/records.hpp>

namespace hivedb {
using namespace detail;
namespace {
namespace fs = std::filesystem;
constexpr I manifest_marker = 0x3152445245564948; // HIVERDR1
constexpr U wide_header = 24, record_header = 32;
constexpr U wide_magic = 0x3145444957455648;  // HVEWIDE1
constexpr U batch_magic = 0x3148435441425648; // HVBATCH1
constexpr U batch_header = 24;
static_assert(max_record_payload_bytes + batch_header + record_header == max_record_batch_bytes);

View bytes(std::string_view s) { return {reinterpret_cast<const Byte *>(s.data()), s.size()}; }
std::string_view text(View v) { return {reinterpret_cast<const char *>(v.data()), v.size()}; }

void validate(RecordKind kind, std::string_view payload) {
  switch (kind) {
  case RecordKind::wide:
    (void)decode_wide(payload);
    return;
  case RecordKind::fix:
    (void)parse_fix(payload);
    return;
  }
  throw Error(Errc::invalid_input, "unknown record kind");
}

#ifndef HIVEDB_READER_ONLY
Bytes encode_batch(U first, std::span<const Record> records) {
  U total = batch_header;
  for (const auto &record : records) {
    require(record.payload.size() <= max_record_batch_bytes - record_header &&
                total <= max_record_batch_bytes - record_header - record.payload.size(),
            Errc::capacity, "record batch too large");
    validate(record.kind, record.payload);
    total += record_header + record.payload.size();
  }
  Bytes image(total);
  put(image, 0, batch_magic);
  put(image, 8, first);
  put(image, 16, records.size());
  U offset = batch_header;
  for (const auto &r : records) {
    image[offset] = static_cast<Byte>(r.kind);
    image[offset + 1] = r.exchange_ns.has_value();
    put(image, offset + 8, static_cast<U>(r.ingress_ns));
    put(image, offset + 16, static_cast<U>(r.exchange_ns.value_or(0)));
    put(image, offset + 24, r.payload.size());
    copy(image, offset + record_header, bytes(r.payload));
    offset += record_header + r.payload.size();
  }
  return image;
}

// Exactly two physical manifest rows per request. The four opaque words
// bind all 256 bits of the batch digest. The second row ends the logical range.
std::array<Row, 2> entry(U generation, U last, const Digest &hash) {
  return {{{generation * 2 - 1, manifest_marker, get_signed(hash, 0), get_signed(hash, 8)},
           {generation * 2, static_cast<I>(last), get_signed(hash, 16), get_signed(hash, 24)}}};
}
#endif

Digest batch_hash(std::span<const Row> rows, U start) {
  Digest hash{};
  put(hash, 0, static_cast<U>(rows[start].exchange_ns));
  put(hash, 8, static_cast<U>(rows[start].value));
  put(hash, 16, static_cast<U>(rows[start + 1].exchange_ns));
  put(hash, 24, static_cast<U>(rows[start + 1].value));
  return hash;
}

fs::path manifest_path(const fs::path &dir) {
  check_path(dir);
#ifdef _WIN32
  Fd directory(win32::open_directory(dir));
#else
  struct stat st{};
  require(::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode), Errc::io,
          "expected a record directory");
#endif
  return dir / "manifest.hive";
}

fs::path object_path(const fs::path &dir, const Digest &hash) { return dir / (hex(hash) + ".hvr"); }

Bytes load_batch(const fs::path &dir, const Digest &hash) {
#ifdef _WIN32
  Fd file(win32::open_file(object_path(dir, hash)));
  file.lock(shared_lock);
  const U length = win32::size(file.get(), true);
#else
  Fd file(::open(object_path(dir, hash).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat info{};
  require(::fstat(file.get(), &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1, Errc::io,
          "expected an unaliased record object");
  const U length = U(info.st_size);
#endif
  valid(length >= batch_header && length <= max_record_batch_bytes, "invalid batch length");
  Bytes image(static_cast<std::size_t>(length));
  U count = 0;
  read_exact(file.get(), image, 0, count);
  valid(digest("HVR1", image) == hash, "record object checksum mismatch");
  return image;
}

std::vector<Record> decode_batch(View image, U first, U count) {
  valid(get(image, 0) == batch_magic && get(image, 8) == first && get(image, 16) == count,
        "invalid batch identity");
  std::vector<Record> records;
  records.reserve(count);
  U offset = batch_header;
  for (U i = 0; i < count; ++i) {
    const auto h = slice(image, offset, record_header);
    valid(h[1] <= 1 && zero(h.subspan(2, 6)) && (h[1] || get(h, 16) == 0), "bad record flags");
    const auto kind = static_cast<RecordKind>(h[0]);
    const auto payload = text(slice(image, offset + record_header, get(h, 24)));
    try {
      validate(kind, payload);
    } catch (const Error &) {
      throw Error(Errc::corrupt, "invalid stored record");
    }
    records.push_back({kind, get_signed(h, 8),
                       h[1] ? std::optional<I>(get_signed(h, 16)) : std::nullopt, payload});
    offset += record_header + payload.size();
  }
  valid(offset == image.size(), "unclaimed bytes after last record");
  return records;
}
} // namespace

std::optional<std::string_view> WideView::at(U position) const {
  require(position && position <= width, Errc::invalid_input, "position outside logical width");
  const auto found = std::ranges::lower_bound(fields, position, {}, &WideField::position);
  if (found == fields.end() || found->position != position)
    return std::nullopt;
  return found->value;
}

#ifndef HIVEDB_READER_ONLY
std::string encode_wide(U width, std::span<const WideField> fields) {
  require(width && width <= max_logical_width, Errc::invalid_input, "invalid logical width");
  require(fields.size() <= max_present_fields, Errc::capacity, "too many present fields");
  U total = wide_header + 16 * fields.size(), previous = 0;
  for (const auto &field : fields) {
    require(field.position > previous && field.position <= width, Errc::invalid_input,
            "wide positions must increase within width");
    require(field.value.size() <= max_record_payload_bytes - total, Errc::capacity,
            "wide row too large");
    previous = field.position;
    total += field.value.size();
  }
  std::string encoded(total, '\0');
  Mut output{reinterpret_cast<Byte *>(encoded.data()), encoded.size()};
  put(output, 0, wide_magic);
  put(output, 8, width);
  put(output, 16, fields.size());
  U offset = wide_header;
  for (const auto &field : fields) {
    put(output, offset, field.position);
    put(output, offset + 8, field.value.size());
    if (!field.value.empty())
      copy(output, offset + 16, bytes(field.value));
    offset += 16 + field.value.size();
  }
  return encoded;
}
#endif

WideView decode_wide(std::string_view payload) {
  auto data = bytes(payload);
  require(data.size() <= max_record_payload_bytes && data.size() >= wide_header &&
              get(data, 0) == wide_magic,
          Errc::invalid_input, "invalid wide row header");
  WideView row{get(data, 8), {}};
  const auto count = get(data, 16);
  require(row.width && row.width <= max_logical_width && count <= max_present_fields &&
              count <= row.width && count <= (data.size() - wide_header) / 16,
          Errc::invalid_input, "invalid wide row shape");
  row.fields.reserve(count);
  U previous = 0;
  data = data.subspan(wide_header);
  for (U i = 0; i < count; ++i) {
    require(data.size() >= 16, Errc::invalid_input, "truncated wide field");
    const auto position = get(data, 0), length = get(data, 8);
    data = data.subspan(16);
    require(position > previous && position <= row.width && length <= data.size(),
            Errc::invalid_input, "invalid wide field position or length");
    row.fields.push_back({position, text(data.first(length))});
    previous = position;
    data = data.subspan(length);
  }
  require(data.empty(), Errc::invalid_input, "trailing bytes in wide row");
  return row;
}

#ifndef HIVEDB_READER_ONLY
void create_records(const fs::path &directory, U stream, U epoch, U file_id) {
  check_path(directory);
  require(stream && epoch && file_id, Errc::invalid_input, "identifiers must be nonzero");
#ifdef _WIN32
  win32::create_directory(directory);
  const auto path = manifest_path(directory);
#else
  if (::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST)
    throw Error(Errc::io, "cannot create record directory");
  const auto path = manifest_path(directory);
  Fd parent(::open(directory.has_parent_path() ? directory.parent_path().c_str() : ".",
                   O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  require(::fsync(parent.get()) == 0, Errc::io, "cannot sync record directory entry");
#endif
  create(path, stream, epoch, file_id);
}
#endif

namespace {
void validate_manifest(const Snapshot &manifest) {
  const auto rows = manifest.rows();
  valid(manifest.version() == 2 && rows.size() == 2 * manifest.generation(),
        "invalid record manifest");
  require(!manifest.degraded(), Errc::outcome_unknown, "degraded record manifest");
  I previous = 0;
  for (U i = 0; i < rows.size(); i += 2) {
    const auto &receipt = manifest.receipts()[i / 2];
    valid(receipt.first_seq == i + 1 && receipt.last_seq == i + 2, "invalid manifest generation");
    const auto last = rows[i + 1].ingress_ns;
    valid(rows[i].ingress_ns == manifest_marker && last > previous &&
              static_cast<U>(last - previous) <= max_batch_rows,
          "bad manifest range");
    previous = last;
  }
}
} // namespace

RecordSnapshot::RecordSnapshot(const fs::path &dir, const OpenOptions &options)
    : directory_(fs::absolute(dir)), manifest_(open_snapshot(manifest_path(directory_), options)) {
  validate_manifest(manifest_);
}

U RecordSnapshot::size() const noexcept {
  const auto rows = manifest_.rows();
  return rows.empty() ? 0 : static_cast<U>(rows.back().ingress_ns);
}

void RecordSnapshot::scan(const Visitor &visit, U first, U last) const {
  require(first && first <= last && visit, Errc::invalid_input, "invalid record selection");
  const auto rows = manifest_.rows();
  U start = 1;
  for (U i = 0; i < rows.size() && start <= last; i += 2) {
    const auto end = static_cast<U>(rows[i + 1].ingress_ns);
    if (end >= first) {
      const auto image = load_batch(directory_, batch_hash(rows, i));
      const auto records = decode_batch(image, start, end - start + 1);
      for (U seq = std::max(first, start); seq <= std::min(last, end); ++seq)
        visit(seq, records[seq - start]);
    }
    start = end + 1;
  }
}

namespace {
Receipt checked_receipt(const RecordSnapshot &store, Receipt receipt) {
  const auto rows = store.manifest().rows();
  const auto start = receipt.first_seq - 1;
  receipt.first_seq = start == 0 ? 1 : static_cast<U>(rows[start - 1].ingress_ns) + 1;
  receipt.last_seq = static_cast<U>(rows[start + 1].ingress_ns);
  store.scan([](U, const Record &) {}, receipt.first_seq, receipt.last_seq);
  return receipt;
}
} // namespace

std::optional<Receipt> RecordSnapshot::resolve(U request_id) const {
  const auto result = manifest_.resolve(request_id);
  if (!result)
    return std::nullopt;
  return checked_receipt(*this, *result);
}

#ifndef HIVEDB_READER_ONLY
Receipt append_records(const fs::path &dir, U file_id, const Digest &parent, U request_id,
                       std::span<const Record> batch) {
  return RecordSession(dir, file_id).append(parent, request_id, batch);
}

RecordSession::RecordSession(const fs::path &dir, U file_id)
    : directory_(fs::absolute(dir)), writer_(manifest_path(directory_), file_id),
      owner_(process_id()) {
  const auto manifest = writer_.locked_snapshot();
  validate_manifest(manifest);
  const auto rows = manifest.rows();
  batches_.reserve(Limits{}.max_generations);
  U first = 1;
  for (auto receipt : manifest.receipts()) {
    const auto start = receipt.first_seq - 1;
    receipt.first_seq = first;
    receipt.last_seq = static_cast<U>(rows[start + 1].ingress_ns);
    batches_.push_back({receipt, batch_hash(rows, start)});
    first = receipt.last_seq + 1;
  }
}

Receipt RecordSession::append(const Digest &parent, U request_id, std::span<const Record> batch,
                              ValidationStats *manifest_validation) {
  require(owner_ == process_id(), Errc::outcome_unknown, "inactive or inherited record session");
  require(request_id && !batch.empty(), Errc::invalid_input, "empty batch or zero ID");
  require(batch.size() <= max_batch_rows, Errc::capacity, "too many records in batch");
  const auto previous = std::ranges::find_if(
      batches_, [request_id](const Batch &b) { return b.receipt.request_id == request_id; });
  const auto retry = previous != batches_.end();
  const auto generation = static_cast<U>(previous - batches_.begin()) + 1;
  // Every record publication uses exactly two D02 rows. Refuse a full
  // manifest before persisting an object which could never be indexed.
  const Limits limits;
  require(generation <= limits.max_generations && generation <= limits.max_rows / 2 &&
              generation <= (limits.max_bytes - data_start) / (chunk_size(2) + page),
          Errc::capacity, "record manifest full");
  const auto expected = generation == 1 ? Digest{} : batches_[generation - 2].receipt.root;
  require(parent == expected, retry ? Errc::conflict : Errc::stale_head,
          "unexpected record parent");
  const U first = generation == 1 ? 1 : batches_[generation - 2].receipt.last_seq + 1;
  const U last = first + batch.size() - 1;
  const auto image = encode_batch(first, batch);
  const auto hash = digest("HVR1", image);
  const auto index = entry(generation, last, hash);
  if (retry)
    require(previous->hash == hash, Errc::conflict, "changed record retry");
  store_immutable(object_path(directory_, hash), image);
  ValidationStats ignored;
  try {
    auto receipt = writer_.append(parent, request_id, index,
                                  manifest_validation ? *manifest_validation : ignored);
    receipt.first_seq = first;
    receipt.last_seq = last;
    if (!retry)
      batches_.push_back({receipt, hash});
    return receipt;
  } catch (const Error &error) {
    if (error.code() == Errc::outcome_unknown)
      owner_ = -1;
    throw;
  }
}

std::optional<Receipt> resolve_records(const fs::path &dir, U file_id, U request_id) {
  auto result = resolve(manifest_path(dir), file_id, request_id);
  if (!result)
    return std::nullopt;
  OpenOptions options;
  options.expected_file_id = file_id;
  options.min_generation = result->generation;
  const RecordSnapshot store(dir, options);
  valid(store.manifest().resolve(request_id) == result, "manifest history changed");
  return checked_receipt(store, *result);
}
#endif
} // namespace hivedb
