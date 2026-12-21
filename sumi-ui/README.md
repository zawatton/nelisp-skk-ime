# Sumi resident indicator and settings

One executable, `target/sumi-skk-ui.exe`, owns the resident indicator,
candidate surfaces and the six-tab settings window. The keyboard hook and
its editors remain separate until stages B/C.

The first tab's engine selector includes DDSKK, Quail, lattice and
passthrough. Quail uses the generic settings page; its Japanese provider is
configured in the combined `nelisp-ime` runtime package. The AOT settings
module obtains the catalog size from `skkui_engine_choice_count` so its
lookup, visibility map, page stacks and label allocation share one count.

Keep every settings-window data blob padded to eight bytes. The object
module packs blobs consecutively; an unpadded ASCII key can misalign later
UTF-16 registry value names and make Win32 reads silently fall back to empty
launch paths. The bounded Sumi build check inspects the actual COFF symbol
offsets and rejects misaligned wide names before publication.

Apply compares the selected engine with the persisted value, rather than
the temporary dropdown state. Restart identifies the connected host process,
sends shutdown, waits for exit, and launches the published host under the
shared inherited launch lease. Readiness is bounded to 60 seconds. Failed
shutdown/startup is reported instead of accepting a stale host as ready.

The settings application now follows the NeLisp AOT pattern used by
`../emacs-skkserv/standalone/skkserv-sumi-app.el`. The object modules use
`extern-call` to invoke GTK4, GLib, Win32 and narrow native primitives:

- `indicator/settings-window.el`: window lifetime, all six pages, engine
  selection/pages, widget loading/reading, Apply, restart, browse and text
  button callbacks. Additional editors can attach pages to this module.
- `indicator/settings-logic.el`: defaults, registry field mapping,
  engine-scoped load/save and experimental-engine visibility preference.
- `indicator/text-logic.el`: SU1 option parsing, byte-preserving patches,
  no-op/external-edit merging, partial-save baselines and file/editor/status
  actions. Writes retain the atomic file primitive.
- `indicator/registry.el`: low-level registry calls.
- `indicator/widgets.el`, `colors.el`, `mode-logic.el`: GTK row primitive,
  configured color extraction and indicator decisions.
- `indicator/main.c`: resident transport, indicator/candidate drawing,
  UTF conversion/color/process primitives, ABI address/data providers and
  an independent hidden-window selftest oracle.
- `indicator/settings.c`: registry path primitives and independent
  registry selftests. `text-settings.c` retains native file/path primitives,
  immutable templates/value tables and independent file selftests.
- `indicator/pipe-client.c`: bounded overlapped engine-pipe transactions.

`settings-abi.inc` asserts every struct size/field offset consumed by AOT.
AOT scratch buffers are heap allocated and released on every return; the
`_done`/`_result` cells represent early returns while preserving cleanup.
String data blobs occupy multiples of eight bytes because Win32 registry
APIs require aligned UTF-16 names. GTK float arguments use `(:f32 LIT)`;
spin-button double arguments use `(:f64 ...)`.

## Resident settings channel

The GTK main thread owns a message-only HWND of class
`NeLispSumiSettingsV1`, with the resolved HKCU registry path as its title.
The core sends registered message `NativeIME.Sumi.ShowSettings.v1`, waiting
up to 500 ms for acknowledgment `1`. The endpoint queues GTK work on the
main context and presents/reuses its settings window in the same process.
Absence, rejection or timeout leaves the existing `SettingsExe --settings`
spawn fallback intact. Standalone settings also own an endpoint so later
requests reuse that process. The legacy title lookup is confined to the
production identity, preventing a private host from activating a live UI.

A non-default registry identity automatically uses a non-unique GTK app;
private launches cannot be absorbed by a production GApplication instance.
The resident endpoint remains alive while the settings window is closed.
Closing during engine restart releases the poll's window reference before
it could access destroyed controls.

## Build

Run from this checkout (GNU Emacs and MSYS2 mingw64 GTK4 are required):

```powershell
$env:HOME=[Environment]::GetFolderPath('UserProfile')
$env:NELISP_ROOT=(Resolve-Path ../nelisp-f32).Path
$env:PATH="$env:MINGW_BIN;$env:PATH" # set MINGW_BIN to the MSYS2 DLL/bin directory
emacs -Q --batch -l sumi-ui/build.el
```

`NELISP_ROOT` must provide `feat/aot-f32-literal-args`. Other build overrides:
`MINGW_BIN`, `PKG_CONFIG_PATH`. Read `SUMI-UI-BUILD-OK` for the actual output:
a locked executable causes a link retry into `sumi-skk-ui.new.exe`.

Runtime overrides: `NATIVEIME_REGISTRY_KEY` (first), `DDSKK_SETTINGS_KEY`
(second), `DDSKK_PIPE_NAME`, `NELISP_IME_INPUT_RULES`,
`NELISP_IME_KEYMAP_FILE`, and `DDSKK_ALLOW_MULTIPLE_INSTANCES`. Defaults are
production identities; always set private overrides in tests.

## Verification

Run with the MSYS2 DLL directory on PATH:

```powershell
./sumi-ui/verify/verify-settings.ps1 -SettingsKey 'Software\NativeIME-Tests\SN1-private'
./sumi-ui/verify/verify-text-settings.ps1
./sumi-ui/verify/verify-settings-hidden.ps1
./sumi-ui/verify/verify-settings-window-title.ps1
./sumi-ui/verify/verify-resident-settings.ps1
./windows/test-host/test-resident-settings.ps1
```

The last gate needs `build/w/Release` core/TSF host binaries (or explicit
`-DllPath`/`-TsfHostExe`). It compiles the actual `ShowSettings` body in a
small probe, exercises absent/rejecting/hung endpoints and fallback reuse,
then invokes `SETTINGS` through the real toolbar item in an isolated TSF
host. Opening settings needs no engine, so this toolbar gate disables host
spawning. Every GUI/process/registry/file identity is private and every
started process is cleaned up by the gate.

The resident timing gate measures process-start/request to an owned visible
settings HWND followed by `DwmFlush`, on the same machine. This measures
visible-window/compositor readiness rather than an instrumented GTK
`after-paint` timestamp. Exact timings and gate tails are in
`tools/ai/sumi-settings-nelisp-progress.org`.

## Popup color themes (Display tab)

The theme is OS-independent NeLisp (AOT modules compiled by build.el):

| Module | Role |
|---|---|
| `indicator/theme-logic.el` | Palette (DDSKK/Corvus x light/dark x 7 modes x text/background/border), token names, key-name construction, override-or-preset resolution, appearance resolution. Pure: no Windows header or type. |
| `indicator/theme-store.el` | The only storage backend (Windows registry). Six `themestore_*` functions form the boundary documented in the file (`BACKEND BOUNDARY`); another OS adds its own implementation of the same six functions. |
| `indicator/theme-resolve.el` | Current theme/appearance/override resolution through the backend; `skkui_theme_color_for` is what the Sumi mode pill calls. |
| `indicator/theme-window.el` | The GTK Display-tab section (`theme_settings_build/adopt_legacy/apply`), called from `settings-window.el`. |
| `indicator/theme-native.c` | The only product C: `theme_callback_address`, a shim because AOT cannot take the address of its own defuns (GTK needs function pointers). |
| `indicator/theme-selftest.c`, `theme-abi.inc` | Test-only drivers (`--theme-self-test`, `--theme-dump`, `--theme-pill-selftest`) and the checked C mirror of the NeLisp state block. |

The former `windows/src/mode_theme.h` and `theme-settings.c` are gone. Exact
palette values are guarded by `verify/theme-golden.csv` (derived from the old
header at commit 514abee) compared with `--theme-dump` in `verify-themes.ps1`.
The mode pill now draws background/border/text from the theme (current preset,
appearance and overrides); the legacy five `ModeColor*` values are still
stored and preserved but no longer drive drawing (`--theme-pill-selftest`).
The display tab shows preset (DDSKK
default / CorvusSKK), appearance (自動/ライト/ダーク), the edited variant, and
text/background/border color buttons with previews for seven modes, plus a
reset for the selected preset+variant. The five old color buttons remain
initialized (hidden) so the generated Settings reader and the old `ModeColor*`
DWORDs are unchanged; no struct layout changed. Registry values: `ModeTheme`,
`ModeAppearance` and `ModeColor.<theme>.<light|dark>.<mode>.<component>`.
Edits survive preset/variant switches, 適用 saves, 閉じる writes nothing and
reset deletes only the affected override names. See
`docs/design/sumi-indicator-settings.md` for defaults; CorvusSKK dark is this
project's own theme, not an upstream standard.

```powershell
./sumi-ui/verify/verify-themes.ps1
```

It runs `--theme-self-test` (never-shown windows) and
`--settings-theme-window-selftest` (the real settings window and Apply
handler). Both require a private `Software\NativeIME-Tests\*` key, never
change the OS light/dark preference and remove their registry key.

The 入力規則 tab's editor button opens an embedded rules page. `sumi-skk-ui.exe
--rules` selects the same page: it first requests the resident endpoint
(`NativeIME.Sumi.ShowRules.v1`, scoped by the registry identity), then opens
a standalone settings window if the resident does not acknowledge it.
The old `nelisp-ime-keymap.exe --rules` entry point remains available.

`rules-logic.el` implements the engine-compatible tokenizer, validation,
default/override rows, comment-preserving row changes and conflict checks.
`rules-window.el` owns the GTK controls and actions. Saving reuses SU1's
atomic file primitive; the existing keymap watcher requests engine reload.
Clean external edits reload automatically; dirty edits require an explicit
reload before saving. Deleting a file override restores the engine's built-in
row where one exists. The reload button explicitly discards pending edits.
Private registry identities also require an explicit rules file override.

Additional private gates:

```powershell
./sumi-ui/verify/verify-rules.ps1
./sumi-ui/verify/verify-rules-parity.ps1
./sumi-ui/verify/verify-resident-rules.ps1
cmake -S windows/test-host/sumi-rules -B build/sn3-rules -G "Visual Studio 17 2022" -A x64
cmake --build build/sn3-rules --config Release --target input-rules-host
# Supply the runtime and binaries built in this checkout:
./windows/test-host/sumi-rules/test-sumi-rules.ps1 -BuildDirectory build/w/Release `
  -RulesBuildDirectory build/sn3-rules -KeymapExe $KeymapExe `
  -IndicatorExe sumi-ui/target/sumi-skk-ui.exe -EngineExecutablePath $Runtime `
  -ColdLoadSleepSec 45
```

The parity gate compares AOT options, rows and diagnostics against the actual
engine parser in stock Emacs. The end-to-end fixture runs the real remapper
with `--no-hook`, invokes Sumi's GTK edit/save callbacks, and verifies the
next TSF symbol after the watcher reloads the real engine. It sends no
explicit reload request and leaves its private fixtures under build for review.

The キー置き換え tab now embeds the remapping editor and inspector.
`sumi-skk-ui.exe --editor` requests `NativeIME.Sumi.ShowEditor.v1` on the
registry-scoped resident endpoint, with a standalone fallback. The old
`nelisp-ime-keymap.exe --editor` remains available.

`editor-logic.el` owns parsing, validation, comment-preserving edits and
exclusions; `editor-window.el` owns controls, save/reload and conflict policy;
`editor-capture.el` owns chord capture and mapping lookup. Saves reuse the
atomic text-file primitive and the remapper's existing live watcher.

While capture has focus, Sumi sets the remapper's existing
`NelispImeKeymapCapture` window property and requests its held-output release
handshake (`WM_APP+4`). Only after acknowledgment does Sumi install a temporary
physical-key hook. This avoids observing remapped output, releases previously
owned outputs before capture, and leaves the normal remapping algorithm
unchanged. The property and hook are removed after completion, Esc, focus
loss, ten seconds or window destruction. Injected events and keys held before
capture pass through. Windows Scancode Map still precedes capture; secure
attention sequences such as Ctrl+Alt+Del cannot be captured. Character labels
use the current Windows keyboard layout, without changing its dead-key state.

Private gates (with the MSYS2 DLL directory already on `PATH`):

```powershell
./sumi-ui/verify/verify-editor.ps1
./sumi-ui/verify/verify-resident-editor.ps1
ctest --test-dir build/keymap -C Release --output-on-failure
./windows/test-host/sumi-editor/test-sumi-editor.ps1 -KeymapExe $KeymapExe `
  -IndicatorExe sumi-ui/target/sumi-skk-ui.exe
```

The editor selftest drives real GTK actions and the AOT capture state machine
without global input. The end-to-end gate runs an isolated `--no-hook`
remapper and queries its live decision snapshot after a Sumi edit. Its
capture handshake portion requires an interactive desktop with an owned
foreground window; a headless desktop must fail that assertion.

## Candidate rows and frame measurement

The resident candidate surface owns eleven labels for its lifetime: one
registration line, nine choices and one overflow marker. Hidden rows retain
their objects; selection changes update only the two affected texts and
heading classes. GTK still measures changed states because heading weight
and the selection marker can alter natural width. Every changed state keeps
the original native positioning and raise within the topmost group. The
original margins, font inheritance, caret/monitor clamps and non-activating
window style remain in use.

`NativeIME.Sumi.StateChanged.v1` is a payload-free registered message on the
existing registry-scoped `NeLispSumiSettingsV1` endpoint. The receiver queues
one GLib idle to read the latest completed mirror, coalescing bursts without
an engine request. Settings-only instances ignore this message. The 16 ms
mirror poll remains available for older producers and missed notifications;
shutdown removes a queued state idle before releasing application state.

The private `--candidate-profile` probe calls the actual state parser and
renderer, with `direct`, `notify` or `poll` fixture delivery. It requires a
matching private registry identity, pipe, file names and nonce; the verifier
creates them and rejects a mismatched nonce before starting GTK. It never
injects keyboard input, operates another application or captures the desktop.

```powershell
./sumi-ui/verify/verify-candidate-profile.ps1 -Transport notify `
  -OutputDirectory target/candidate-notify
./sumi-ui/verify/verify-candidate-profile.ps1 -Transport poll `
  -OutputDirectory target/candidate-poll
```

The 45 bounded samples cover first show, warm index changes, equal/different
length text, selecting the longest row, overflow, emoji, empty/cancel/hide/reopen,
registration and nested conversion, exact duplicates and a nine-update
burst. The burst notification must produce one idle/read/apply. A repeated
GApplication activation must reuse the same candidate window and row pool.
Each painted sample records publication-to-parser queue time, parser/apply
time, nested synchronous GTK measurement time, apply-to-layout time and
layout-to-`after-paint` time. A tick callback and requested layout phase are
probe-only; handlers connect after GTK's layout/default processing. Hidden
and duplicate states explicitly report no frame instead of inventing one.
Inter-sample delays cycle through 0, 3, 7, 11, 17 and 23 ms to vary phase.

The [GDK layout signal](https://docs.gtk.org/gdk4/signal.FrameClock.layout.html)
and [after-paint signal](https://docs.gtk.org/gdk4/signal.FrameClock.after-paint.html)
measure toolkit frame processing. They do not prove GPU/compositor
presentation or literal pixels visible in a foreground editor. No DwmFlush
or input-blocking synchronization is added to the resident path. The
independent hidden layout oracle verifies effective text/order, selection
CSS, margins, alignment, resolved font descriptions and GTK natural sizes;
it does not verify physical font rasterization. Every visible row must also
resolve without unknown glyphs, so a character with no font, such as an emoji
that Pango's fallback misses, fails the probe. The selection marker must not
come from an emoji font.

For paired measurements, preserve an instrumented original reconstruction
source and compile both variants with `verify/build-candidate-variants.py`.
That helper checks an actual load-history/toolchain/AOT-object SHA manifest
before and after linking, requires byte-identical probe helpers, and records
the real commands and source/executable fingerprints. Run the original with
`-ExpectReconstruction`: semantic checks must pass while identity/allocation
checks fail. This rebuilt source control does not establish provenance or
bit identity of an older installed Sumi executable. Timings should use
alternating variants in a coordinated quiet window on the same runtime.
