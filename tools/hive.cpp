// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "batch_input.hpp"
#ifndef HIVEDB_READER_ONLY
#include "local_writer.hpp"
#include <hivedb/writer.hpp>
#endif
#include "record_commands.hpp"
#include <hivedb/reader.hpp>
#include <hivedb/records.hpp>

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifdef HIVEDB_WITH_QUERY
int hive_query_main(int argc, char **argv);
#endif

namespace {
#ifndef HIVEDB_READER_ONLY
using hive::input::batch;
#endif
using hive::input::id;
using hive::input::invalid;
using hive::input::number;
using hivedb::Errc;
using hivedb::Error;
using Args = std::span<char *const>;
using U64 = std::uint64_t;
using I64 = std::int64_t;
using Text = std::string_view;

constexpr Text usage =
#ifdef HIVEDB_READER_ONLY
    "HiveDB read-only viewer for local capture copies.\n"
#elif defined(_WIN32)
    "HiveDB experimental Windows writer for compatibility tests only.\n"
#endif
    "Usage: hive inspect FILE\n"
#ifdef HIVEDB_WITH_QUERY
    "       hive query OP --store-fd FD --manifest-sha256 HEX [ARGS...]\n"
#endif
    "       hive verify FILE\n"
    "       hive scan FILE [--exchange-order] [--from N] [--until N] [--as-of N]\n"
    "       hive as-of FILE EXCHANGE_NS KNOWN_THROUGH [MAX_AGE_NS]\n"
    "       hive receipt FILE_OR_DIR FILE_ID REQUEST_ID\n"
#ifndef HIVEDB_READER_ONLY
    "       hive create FILE STREAM EPOCH FILE_ID\n"
#ifdef _WIN32
    "       hive append FILE FILE_ID EXPECTED_ROOT REQUEST_ID CSV "
#else
    "       hive writer FILE FILE_ID SOCKET\n"
    "       hive append FILE FILE_ID EXPECTED_ROOT REQUEST_ID CSV [--writer SOCKET] "
#endif
    "[--validation-stats]\n"
    "       hive status FILE_OR_DIR FILE_ID REQUEST_ID\n"
    "       hive record-create DIR STREAM EPOCH FILE_ID\n"
    "       hive append-fix DIR FILE_ID EXPECTED_ROOT REQUEST_ID INGRESS_NS EXCHANGE_NS|- FIX\n"
    "       hive append-wide DIR FILE_ID EXPECTED_ROOT REQUEST_ID INGRESS_NS EXCHANGE_NS|- WIDTH TSV\n"
#endif
    "       hive record-verify DIR\n"
    "       hive record-read DIR SEQ [POSITION]\n"
    "       hive pg-copy FILE_OR_DIR\n"
    "IDs are nonzero unsigned decimal integers. Receipt searches the verified snapshot only.\n"
#ifndef HIVEDB_READER_ONLY
    "EXPECTED_ROOT is 64 hex digits or 'empty'.\n"
#endif
    "CSV columns are seq,ingress_ns,exchange_ns,value without a header.\n"
    "Scan filters exchange time in [from,until) and includes arrivals through as-of.\n"
    "Copyright (c) 2026 QuanuX. AGPL-3.0-only. No warranty.\n";

// Consume one token at a time. A missing option value is rejected before access.
const char *take(Args &args) {
  if (args.empty())
    invalid("incomplete option (see hive --help)");
  const char *token = args.front();
  args = args.subspan(1);
  return token;
}

hivedb::Query query(Args args) {
  hivedb::Query result;
  while (!args.empty()) {
    const Text flag = take(args);
    if (flag == "--exchange-order" && !result.exchange_order)
      result.exchange_order = true;
    else if (flag == "--from" && !result.from)
      result.from = number<I64>(take(args), "from");
    else if (flag == "--until" && !result.until)
      result.until = number<I64>(take(args), "until");
    else if (flag == "--as-of" && !result.as_of)
      result.as_of = number<U64>(take(args), "as-of");
    else
      invalid("unknown or repeated scan option (see hive --help)");
  }
  if (result.from && result.until && *result.from > *result.until)
    invalid("--from exceeds --until");
  return result;
}

void receipt(U64 file_id, const hivedb::Receipt &r, Text kind = "committed") {
  std::cout << kind << " file_id=" << file_id << " request_id=" << r.request_id
            << " generation=" << r.generation << " first_seq=" << r.first_seq
            << " last_seq=" << r.last_seq << " root=" << hivedb::hex(r.root) << '\n';
}

#ifndef HIVEDB_READER_ONLY
// Validate every option and the input batch before sending anything to a writer.
void append_batch(const std::filesystem::path &file, Args args) {
  const char *socket = nullptr;
  bool diagnostics = false;
  auto options = args.subspan(6);
  while (!options.empty()) {
    const Text flag = take(options);
    if (flag == "--validation-stats" && !diagnostics)
      diagnostics = true;
    else if (flag == "--writer" && !socket && !options.empty() && *options.front())
      socket = take(options);
    else
      invalid("unknown, repeated or incomplete append option (see hive --help)");
  }
#ifdef _WIN32
  if (socket)
    throw Error(Errc::unsupported_feature, "the local socket writer requires POSIX");
#endif
  const auto file_id = id(args[2], "file ID");
  const auto parent = Text(args[3]) == "empty" ? hivedb::Digest{} : hivedb::parse_digest(args[3]);
  const auto request = id(args[4], "request ID");
  const auto rows = batch(args[5]);
  hivedb::ValidationStats stats;
#ifndef _WIN32
  if (socket)
    receipt(file_id, hive::submit(file, file_id, socket, parent, request, rows, stats));
  else
#endif
    receipt(file_id, hivedb::append(file, file_id, parent, request, rows, stats));
  if (diagnostics)
    std::cerr << "validation mode=" << stats.mode << " data_bytes=" << stats.data_bytes
              << " checkpoint_bytes=" << stats.checkpoint_bytes << '\n';
}
#endif

// Each command has an exact positional prefix. Only scan and append take
// trailing options. Record operations have a separate dispatch table.
void run(Args args) {
  if (args.size() == 1 && Text(args[0]) == "--help") {
    std::cout << usage;
    return;
  }
  if (args.size() < 2 || Text(args[1]).empty())
    invalid(std::string(usage));
  const Text op = args[0];
#ifdef HIVEDB_READER_ONLY
  if (op == "create" || op == "writer" || op == "append" || op == "status" ||
      op == "record-create" || op == "append-fix" || op == "append-wide")
    throw Error(Errc::unsupported_feature, "read-only viewer. Use receipt for snapshot history.");
#endif
  const auto file = hive::input::input_path(args[1]);
  if ((op == "inspect" || op == "verify") && args.size() == 2) {
    const auto snapshot = hivedb::open_snapshot(file);
    std::cout << (op == "verify" ? "verified" : "snapshot") << " version=" << snapshot.version()
              << " file_id=" << snapshot.file_id() << " stream=" << snapshot.stream()
              << " epoch=" << snapshot.epoch() << " generation=" << snapshot.generation()
              << " rows=" << snapshot.rows().size()
              << " degraded=" << (snapshot.degraded() ? "true" : "false")
              << " root=" << hivedb::hex(snapshot.root())
              << " logical=" << hivedb::hex(snapshot.logical_digest()) << '\n';
  } else if (op == "scan") {
    const auto selection = query(args.subspan(2));
    const auto snapshot = hivedb::open_snapshot(file);
    if (snapshot.degraded())
      std::cerr << "hive: degraded snapshot at generation " << snapshot.generation() << '\n';
    for (const auto &row : snapshot.scan(selection))
      std::cout << row.arrival_seq << ',' << row.ingress_ns << ',' << row.exchange_ns << ','
                << row.value << '\n';
  } else if (op == "as-of" && (args.size() == 4 || args.size() == 5)) {
    const auto at = number<I64>(args[2], "exchange_ns");
    const auto cutoff = number<U64>(args[3], "known_through");
    std::optional<U64> age;
    if (args.size() == 5)
      age = number<U64>(args[4], "max_age_ns");
    const auto snapshot = hivedb::open_snapshot(file);
    if (snapshot.degraded())
      throw Error(Errc::outcome_unknown, "degraded as-of source");
    if (auto row = snapshot.as_of(at, cutoff, age))
      std::cout << row->arrival_seq << ',' << row->ingress_ns << ',' << row->exchange_ns << ','
                << row->value << '\n';
  } else if (op == "receipt" && args.size() == 4) {
    const auto file_id = id(args[2], "file ID");
    const auto request = id(args[3], "request ID");
    hivedb::OpenOptions options;
    options.expected_file_id = file_id;
    const auto result = std::filesystem::is_directory(file)
                            ? hivedb::RecordSnapshot(file, options).resolve(request)
                            : hivedb::open_snapshot(file, options).resolve(request);
    if (result)
      receipt(file_id, *result, "snapshot");
    else
      std::cout << "not_found file_id=" << file_id << " request_id=" << request << '\n';
#ifndef HIVEDB_READER_ONLY
  } else if (op == "create" && args.size() == 5) {
    const auto stream = id(args[2], "stream");
    const auto epoch = id(args[3], "epoch");
    const auto file_id = id(args[4], "file ID");
    hivedb::create(file, stream, epoch, file_id);
    std::cout << "created file_id=" << file_id << " stream=" << stream << " epoch=" << epoch
              << '\n';
  } else if (op == "writer" && args.size() == 4) {
#ifdef _WIN32
    throw Error(Errc::unsupported_feature, "the local socket writer requires POSIX");
#else
    hive::serve(file, id(args[2], "file ID"), args[3]);
#endif
  } else if (op == "append" && args.size() >= 6) {
    append_batch(file, args);
  } else if (op == "status" && args.size() == 4) {
    const auto file_id = id(args[2], "file ID");
    const auto request = id(args[3], "request ID");
    const auto result = std::filesystem::is_directory(file)
                            ? hivedb::resolve_records(file, file_id, request)
                            : hivedb::resolve(file, file_id, request);
    if (result)
      receipt(file_id, *result);
    else
      std::cout << "absent file_id=" << file_id << " request_id=" << request << '\n';
#endif
  } else if (!hive::record_command(args)) {
    invalid(std::string(usage));
  }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t **wide) {
#else
int main(int argc, char **argv) {
#endif
  try {
#ifdef _WIN32
    if (::_setmode(::_fileno(stdout), _O_BINARY) == -1 ||
        ::_setmode(::_fileno(stdin), _O_BINARY) == -1)
      throw Error(Errc::io, "cannot set binary standard streams");
    std::vector<std::string> args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i) {
      auto bytes = std::filesystem::path(wide[i]).u8string();
      args.emplace_back(bytes.begin(), bytes.end());
    }
    std::vector<char *> pointers;
    for (auto &arg : args)
      pointers.push_back(arg.data());
    char **argv = pointers.data();
#endif
#ifdef HIVEDB_WITH_QUERY
    if (argc > 1 && Text(argv[1]) == "query")
      return hive_query_main(argc - 1, argv + 1);
#endif
    if (argc < 1)
      invalid(std::string(usage));
    run(Args(argv, static_cast<std::size_t>(argc)).subspan(1));
    if (!std::cout.flush())
#ifdef HIVEDB_READER_ONLY
      throw Error(Errc::io, "output failed");
#else
      throw Error(Errc::io, "output failed, check status before retrying a write");
#endif
    return 0;
  } catch (const Error &e) {
    std::cerr << "hive: " << hivedb::error_name(e.code()) << ": " << e.what() << '\n';
    if (e.code() == Errc::outcome_unknown)
      return 3;
    return e.code() == Errc::invalid_input ? 2 : 1;
  } catch (const std::exception &e) {
    std::cerr << "hive: " << e.what() << '\n';
    return 1;
  }
}
