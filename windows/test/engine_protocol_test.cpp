// Copyright (C) 2026 nelisp-skk-ime contributors
//
// This program is free software: you can redistribute it and/or
// modify it under the terms of the GNU General Public License as
// published by the Free Software Foundation, either version 3 of
// the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be
// useful, but WITHOUT ANY WARRANTY; without even the implied
// warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
// PURPOSE.  See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.

#include "engine_protocol.h"

#include <cassert>
#include <cstdlib>

#ifdef NDEBUG
#undef assert
#define assert(condition) ((condition) ? static_cast<void>(0) : std::abort())
#endif

int main() {
  auto rules = ddskk::ParseRomajiRules(
      "RULES 1 000074000079000061:-:003061003083:0030c10030e3:-");
  assert(rules && rules->size() == 1 && (*rules)[0].key == "tya" &&
         (*rules)[0].hiragana == L"ちゃ");
  assert(!ddskk::ParseRomajiRules("RULES 2 000061:-:003042:0030a2:-"));
  assert(!ddskk::ParseRomajiRules("RULES 1 000061:-:00d800:0030a2:-"));
  assert(!ddskk::ParseRomajiRules("RULES 1 000061:-:003042"));
  assert(ddskk::EncodeKeyRequest(U'あ') == "KEY 12354\n");
  assert(ddskk::EncodeKeyRequest(0x110000).empty());
  assert(ddskk::EncodeConvertKeysRequest(U"Kana") ==
         "CONTROL CONVERT-KEYS 75,97,110,97\n");
  assert(ddskk::EncodeConvertKeysRequest(U"").empty());
  assert(ddskk::EncodeFeedKeysRequest(U"test") ==
         "CONTROL FEED-KEYS 116,101,115,116\n");
  assert(ddskk::EncodeFeedKeysRequest(U"").empty());
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kBackspace) ==
         "CONTROL BACKSPACE\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kConvert) ==
         "CONTROL CONVERT\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kPrevious) ==
         "CONTROL PREVIOUS\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kSegmentPrev) ==
         "CONTROL SEGMENT-PREV\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kSegmentExtend) ==
         "CONTROL SEGMENT-EXTEND\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kToKatakana) ==
         "CONTROL TO-KATAKANA\n");
  assert(ddskk::EncodeControlRequest(ddskk::EngineControl::kDelete) ==
         "CONTROL DELETE\n");

  auto state = ddskk::ParseStateResponse(
      "STATE preedit 3 1 0025bd00304b00306a 00006e -1 -");
  assert(state);
  assert(state->mode == L"preedit");
  assert(state->cursor == 3);
  assert(state->composition_start == 1);
  assert(state->text == L"▽かな");
  assert(state->pending_romaji == L"n");

  auto candidates = ddskk::ParseStateResponse(
      "STATE candidate 2 1 0025bc004eee00540d - 0 004eee00540d,00304b00306a");
  assert(candidates && candidates->candidate_index == 0);
  assert(candidates->candidates.size() == 2);
  assert(candidates->candidates[0] == L"仮名");
  assert(candidates->segments.empty() && candidates->active_segment == -1);

  auto segmented = ddskk::ParseStateResponse(
      "STATE candidate 1 0 0050d5009054 - 1 00307c00304f,0050d5 0:1,1:1;0");
  assert(segmented && segmented->text == L"僕達");
  assert(segmented->segments.size() == 2 && segmented->active_segment == 0);
  assert(segmented->segments[1].start == 1 && segmented->segments[1].length == 1);
  auto scalar_segments = ddskk::ParseStateResponse(
      "STATE candidate 2 0 01f600009054 - 0 009054 0:1,1:1;1");
  assert(scalar_segments && scalar_segments->segments[0].length == 2);
  assert(scalar_segments->segments[1].start == 2);
  for (const auto* field : {"0:1,1:1;2", "0:3;0", "-1:1;0", "0:0;0",
                           "0:1,0:1;0", "0:1,;0", "0:1;bad", "0:1;0;0"}) {
    assert(!ddskk::ParseStateResponse(
        std::string("STATE candidate 1 0 0050d5009054 - 0 - ") + field));
  }

  auto registration = ddskk::ParseStateResponse(
      "STATE registration 2 -1 00304b00306a - -1 - 00308800307f");
  assert(registration && registration->mode == L"registration");
  assert(registration->text == L"かな");
  assert(registration->registration_reading == L"よみ");
  assert(registration->registration_purpose.empty());
  auto empty_reading_registration = ddskk::ParseStateResponse(
      "STATE registration 0 -1 - - -1 - -");
  assert(empty_reading_registration && empty_reading_registration->registration_reading.empty());
  assert(empty_reading_registration->registration_purpose.empty());
  assert(!ddskk::ParseStateResponse("STATE registration 0 -1 - - -1 - - code extra"));

  // Additive ten-token code-purpose registration STATE: token 9 stays the
  // original reading, token 10 is the exact ASCII `code'.
  auto code_empty = ddskk::ParseStateResponse(
      "STATE registration 0 -1 - - -1 - - code");
  assert(code_empty && code_empty->mode == L"registration");
  assert(code_empty->registration_purpose == L"code");
  assert(code_empty->registration_reading.empty() && code_empty->text.empty());
  auto code_reading = ddskk::ParseStateResponse(
      "STATE registration 2 -1 00304b00306a - -1 - 00308800307f code");
  assert(code_reading && code_reading->registration_purpose == L"code");
  assert(code_reading->text == L"かな");
  assert(code_reading->registration_reading == L"よみ");
  assert(code_reading->cursor == 2);  // cursor units unchanged
  auto code_unicode = ddskk::ParseStateResponse(
      "STATE registration 2 -1 004eee00540d - 0 004eee00540d,01f600 00308800307f code");
  assert(code_unicode && code_unicode->text == L"仮名");
  assert(code_unicode->candidates.size() == 2 && code_unicode->candidates[1] == L"\U0001F600");
  assert(code_unicode->registration_reading == L"よみ");
  assert(code_unicode->registration_purpose == L"code");
  for (const char* bad : {
           "STATE registration 0 -1 - - -1 - - Code",
           "STATE registration 0 -1 - - -1 - - CODE",
           "STATE registration 0 -1 - - -1 - - kanji",
           "STATE registration 0 -1 - - -1 - - -",
           "STATE registration 0 -1 - - -1 - - code,x",
           "STATE registration 0 -1 - - -1 - - 00636f6465",
           "STATE registration 0 -1 - - -1 - zz code",
           "STATE registration 0 -1 - - -1 - - code code",
           "STATE hiragana 0 -1 - - -1 - - code",
           "STATE candidate 1 0 0050d5009054 - 0 - 0:1;0 code",
           "STATE preedit 0 -1 - - -1 - - code"}) {
    assert(!ddskk::ParseStateResponse(bad));
  }
  // Old nine-token candidate segment metadata is unchanged and carries no purpose.
  auto old_segmented = ddskk::ParseStateResponse(
      "STATE candidate 1 0 0050d5009054 - 1 00307c00304f,0050d5 0:1,1:1;0");
  assert(old_segmented && old_segmented->registration_purpose.empty());

  auto empty = ddskk::ParseStateResponse("STATE hiragana 0 -1 - - -1 -");
  assert(empty && empty->text.empty() && empty->pending_romaji.empty());
  assert(!ddskk::ParseStateResponse("ERR REQUEST"));

  // Regression coverage for the DLL-side mode-desync bug: TextService's
  // kana_mode_ must be derived from the engine's own EngineState::mode on
  // every keystroke, never tracked as an independently-updated local
  // flag. Feed a sequence of parsed states -- exactly what OnKeyDown sees
  // across a run of keystrokes, including a real transition into "latin"
  // -- and confirm the derived flag follows the engine every time instead
  // of sticking at whatever it last was.
  auto hiragana = ddskk::ParseStateResponse("STATE hiragana 0 -1 - - -1 -");
  assert(hiragana && ddskk::DeriveKanaMode(*hiragana));

  auto latin = ddskk::ParseStateResponse("STATE latin 0 -1 - - -1 -");
  assert(latin && !ddskk::DeriveKanaMode(*latin));

  // A subsequent preedit state (e.g. the user pressed Ctrl+J, or typed an
  // uppercase letter after returning to kana) must flip the derived flag
  // back to kana, not leave it stuck at the "latin" reading above.
  auto preedit = ddskk::ParseStateResponse(
      "STATE preedit 3 1 0025bd00304b00306a 00006e -1 -");
  assert(preedit && ddskk::DeriveKanaMode(*preedit));

  auto katakana = ddskk::ParseStateResponse("STATE katakana 0 -1 - - -1 -");
  assert(katakana && ddskk::DeriveKanaMode(*katakana));

  auto wide_latin = ddskk::ParseStateResponse("STATE wide-latin 0 -1 - - -1 -");
  assert(wide_latin && ddskk::DeriveKanaMode(*wide_latin));

  auto abbrev = ddskk::ParseStateResponse("STATE abbrev 0 -1 - - -1 -");
  assert(abbrev && ddskk::DeriveKanaMode(*abbrev));

  auto candidate = ddskk::ParseStateResponse(
      "STATE candidate 2 1 0025bc004eee00540d - 0 004eee00540d,00304b00306a");
  assert(candidate && ddskk::DeriveKanaMode(*candidate));

  // And back to latin again, to confirm this isn't a one-shot transition.
  auto latin_again = ddskk::ParseStateResponse("STATE latin 0 -1 - - -1 -");
  assert(latin_again && !ddskk::DeriveKanaMode(*latin_again));
}
