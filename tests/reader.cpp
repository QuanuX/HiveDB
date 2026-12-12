// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/reader.hpp>

#include <algorithm>
#include <initializer_list>
#include <iostream>

namespace {
using namespace hivedb;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t page = 4096, chunk = 2 * page, footer = chunk + 65536;
constexpr auto root = "8d63d2e5b994752811ebd4a19f7cef5d0de357bdbe1d881a2450824de63f0b96";
constexpr auto logical = "4f3ed0789815e6150b3c540ab8994b2b3d92974eef3f36cd940ad2d19667ddef";

// Reconstruct one D02 publication independently of the writer. Fixed digests
// pin the wire representation even in installations that can only read.
Bytes capture() {
  Bytes image(footer + page);
  auto words = [&](std::size_t offset, std::initializer_list<std::uint64_t> values) {
    for (auto value : values)
      for (unsigned i = 0; i < 8; ++i)
        image.at(offset++) = static_cast<std::uint8_t>(value >> (i * 8));
  };
  auto digest = [&](std::size_t offset, std::string_view hex) {
    const auto bytes = parse_digest(hex);
    std::copy(bytes.begin(), bytes.end(), image.begin() + offset);
  };
  for (std::size_t base : {std::size_t{0}, page}) {
    std::copy_n("HIVE_DB\1", 8, image.begin() + base);
    image[base + 10] = 2;
    image[base + 13] = 16;
    words(base + 40, {chunk, 7, 1});
    words(base + 104, {42, 1});
  }
  words(page + 16, {1, footer, page, footer + page});
  digest(page + 72, root);
  digest(page - 32, "e213ade6637cefd0eeffaa301ca52ab6c31294a4e966615aa0d2e32e0c6cf910");
  digest(chunk - 32, "f37ab0d381effe1806c0f6a73235aed5d79ec4eac2df574611806ceae9f382e9");

  words(chunk, {1, 2, 3});
  words(chunk + 16384, {1000, 1000, 999});
  words(chunk + 32768, {100, 90, 100});
  words(chunk + 49152, {12, 24, 24});
  std::copy_n("HIVED02F", 8, image.begin() + footer);
  words(footer + 8, {1, 0, chunk, 65536, 1, 3, 90, 100, 1});
  digest(footer + 80, "b9c72e7b2ae666c5dbf4d3e15e5c904351cc137fc9c69ba9162fd54ab0bcd3bb");
  digest(footer + 144, logical);
  words(footer + 176, {9, 7, 1, 42, 1});
  return image;
}

void reject(const Bytes &image, Errc expected) {
  try {
    (void)decode_exact(image);
  } catch (const Error &e) {
    if (e.code() == expected)
      return;
    throw;
  }
  throw std::runtime_error("unexpectedly accepted damaged or extended capture");
}
} // namespace

int main() try {
  auto image = capture();
  const auto snapshot = decode_exact(image);
  if (snapshot.version() != 2 || snapshot.degraded() || snapshot.file_id() != 42 ||
      snapshot.stream() != 7 || snapshot.epoch() != 1 || snapshot.generation() != 1 ||
      snapshot.rows().size() != 3 || hex(snapshot.logical_digest()) != logical ||
      hex(snapshot.root()) != root || snapshot.resolve(9) != Receipt{9, 1, 1, 3, parse_digest(root)})
    throw std::runtime_error("incorrect closed capture identity or history");
  if (snapshot.as_of(90, 1) || snapshot.as_of(90, 2) != Row{2, 1000, 90, 24} ||
      snapshot.as_of(100, 3) != Row{3, 999, 100, 24})
    throw std::runtime_error("incorrect arrival cutoff or exchange tie break");

  image.push_back(0);
  reject(image, Errc::invalid_input);
  if (decode(image).root() != snapshot.root())
    throw std::runtime_error("unpublished tail changed the committed prefix");
  image.pop_back();
  image[chunk] ^= 1;
  reject(image, Errc::corrupt);
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
