#include "../host/pending_composition.h"

#include <cstdio>
#include <stdexcept>

namespace {
void Require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
}

int main() {
  try {
    const std::string pending = "STATE hiragana 0 -1 - 000068 -1 -";
    Require(ddskk::host::NormalizePendingComposition(pending) ==
        "STATE hiragana 0 0 - 000068 -1 -", "pending prefix retains provider ownership");
    Require(ddskk::host::NormalizePendingComposition("STATE hiragana 1 -1 003093 00006b -1 -") ==
        "STATE hiragana 1 1 003093 00006b -1 -", "retain text before pending prefix");
    Require(ddskk::host::NormalizePendingComposition("STATE hiragana 2 -1 01f600 00006b -1 -") ==
        "STATE hiragana 2 2 01f600 00006b -1 -", "composition start uses UTF-16 coordinates");
    const std::string committed = "STATE hiragana 1 -1 00306f - -1 -";
    Require(ddskk::host::NormalizePendingComposition(committed) == committed, "preserve committed text");
    const std::string malformed = "STATE hiragana 0 -1 - 00d800 -1 -";
    Require(ddskk::host::NormalizePendingComposition(malformed) == malformed, "reject malformed scalar");
  } catch (const std::exception& error) {
    std::fprintf(stderr, "pending_composition_test: %s\n", error.what());
    return 1;
  }
  std::puts("pending_composition_test: OK");
  return 0;
}
