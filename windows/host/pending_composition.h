#pragma once

// Response normalization for pending romaji composition. Kept separate from
// the removed client-mode sync workaround: it only rewrites STATE replies.

#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ddskk::host {

inline std::optional<size_t> WireTextLength(std::string_view text) {
  if (text == "-") return 0;
  if (text.empty() || text.size() % 6) return std::nullopt;
  size_t length = 0;
  for (size_t offset = 0; offset < text.size(); offset += 6) {
    uint32_t scalar = 0;
    for (size_t digit = 0; digit < 6; ++digit) {
      const char value = text[offset + digit];
      if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')))
        return std::nullopt;
      scalar = scalar * 16 + (value <= '9' ? value - '0' : value - 'a' + 10);
    }
    if (scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return std::nullopt;
    length += scalar >= 0x10000 ? 2 : 1;
  }
  return length;
}

inline std::string NormalizePendingComposition(const std::string& response) {
  std::istringstream input(response);
  std::vector<std::string> fields;
  for (std::string field; input >> field;) fields.push_back(std::move(field));
  if ((fields.size() != 8 && fields.size() != 9) || fields[0] != "STATE" ||
      (fields[1] != "hiragana" && fields[1] != "katakana") ||
      fields[3] != "-1" || fields[5] == "-") return response;
  const auto text_length = WireTextLength(fields[4]);
  const auto pending_length = WireTextLength(fields[5]);
  if (!text_length || !pending_length || !*pending_length) return response;
  // The client already renders text + pending_romaji as composition. Its
  // deferred-key routing also needs an explicit start to retain provider
  // ownership, rather than replay the next letter through a local frontend.
  fields[3] = std::to_string(*text_length);
  std::string normalized;
  for (const auto& field : fields) {
    if (!normalized.empty()) normalized += ' ';
    normalized += field;
  }
  return normalized;
}

}  // namespace ddskk::host
