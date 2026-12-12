// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <hivedb/fix.hpp>
#include <iostream>
#include <string>

namespace {
using namespace hivedb;
using namespace std::string_literals;

void check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}

std::string frame(const std::string &body, std::string begin = "8=FIX.4.4",
                  std::string length = {}) {
  if (length.empty())
    length = std::to_string(body.size());
  auto wire = begin + "\0019=" + length + "\001" + body;
  std::uint8_t checksum = 0;
  for (const auto c : wire)
    checksum += static_cast<std::uint8_t>(c);
  return wire + "10=" + std::to_string(1000 + checksum).substr(1) + "\001";
}

void reject(std::string_view wire, Errc code = Errc::invalid_input) {
  try {
    (void)parse_fix(wire);
  } catch (const Error &e) {
    if (e.code() == code)
      return;
    throw;
  }
  throw std::runtime_error("invalid FIX input accepted");
}

void exercise() {
  constexpr std::string_view heartbeat = "8=FIX.4.4\0019=5\00135=0\00110=163\001";
  const std::vector<FixField> expected{{8, "FIX.4.4"}, {9, "5"}, {35, "0"}, {10, "163"}};
  check(parse_fix(heartbeat) == expected, "known checksum fixture");
  for (std::size_t i = 0; i < heartbeat.size(); ++i)
    reject(heartbeat.substr(0, i));
  reject(std::string(heartbeat) + std::string(heartbeat));
  reject("8=FIX.4.4|9=5|35=0|10=163|");
  reject("8=FIX.4.4\0019=5\00135=0\00110=164\001");
  reject("8=FIX.4.4\0019=5\00135=0\00110=16x\001");
  reject("8=FIX.4.4\0019=5\00135=0\00110=0163\001");
  reject(frame("35=D\001", "8=FIX.5.0"), Errc::unsupported_feature);
  reject(frame("35=D\001", "49=FIX.4.4"));
  for (const auto *length : {"4", "6", "+5", "5x", "4294967301"})
    reject(frame("35=D\001", "8=FIX.4.4", length));
  reject(frame("49=X\00135=D\001"));
  reject(frame("35=\001"));
  for (const auto *bad : {"0=A", "08=A", "+7=A", "4294967296=A", "A=B", "8=A", "9=A",
                          "35=D", "10=123", "58=", "58", "=X", "95=1", "96=A", "93=1\00191=A",
                          "95=1\00196=XX", "95=3\00196=A", "95=0\00196=", "354=2\001355=A",
                          "95=4294967296\00196=B", "95=3\00158=gap\00196=ABC"})
    reject(frame("35=X\001"s + bad + "\001"));

  const auto quote = frame("35=W\001268=2\001269=0\001270=1.00\001269=1\001270=1.01\001"
                           "99999=custom=value\001", "8=FIXT.1.1");
  const auto fields = parse_fix(quote);
  check(fields.size() == 10 && fields[4] == FixField{269, "0"} && fields[6] == FixField{269, "1"} &&
            fields[8] == FixField{99999, "custom=value"},
        "repeated groups or custom values changed");
  for (const auto &field : fields)
    check(field.value.data() >= quote.data() &&
              field.value.data() + field.value.size() <= quote.data() + quote.size(),
          "field did not borrow from the wire");

  const auto data = "\00110=999\001\0\xff=\001"s;
  const auto raw = frame("35=A\00195=" + std::to_string(data.size()) + "\00196=" + data +
                             "\00193=3\00189=Z\001Y\001",
                         "8=FIX.4.2");
  const auto binary = parse_fix(raw);
  check(binary.size() == 8 && binary[4] == FixField{96, data} && binary[6] == FixField{89, "Z\001Y"},
        "binary fields split or misinterpreted");

  reject(std::string(max_fix_bytes + 1, 'x'), Errc::capacity);
  std::string many = "35=X\001";
  for (std::size_t i = 0; i < max_fix_fields - 4; ++i)
    many += "55=A\001";
  check(parse_fix(frame(many)).size() == max_fix_fields, "valid field boundary rejected");
  reject(frame(many + "55=B\001"), Errc::capacity);
  many.resize(many.size() - 5);
  reject(frame(many + "95=1\00196=A\001"), Errc::capacity);
}
} // namespace

int main() {
  try {
    exercise();
    std::cout << "FIX framing, binary fields, repeated tags and limits passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
