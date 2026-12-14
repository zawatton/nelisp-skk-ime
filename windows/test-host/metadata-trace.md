# Bounded native input metadata

This diagnostic does not change conversion or enable `DebugLog`. It is off by
default. The configured NativeIME registry root accepts these separate values:

| Value | Type | Meaning |
|---|---|---|
| `MetadataTracePid` | DWORD | Exact target process ID; other processes ignore it. |
| `MetadataTraceUntil` | QWORD | Absolute `GetTickCount64()` deadline in milliseconds. |

Both values must be present with the correct types. The remaining lease must be
positive and at most 120000 milliseconds. Re-reading settings uses that same
deadline. It does not renew the lease. A new lease is an explicit settings write.
Configuration is read at activation and through queued settings notifications;
the provider-window timer checks dirty settings every 250 milliseconds. Wait for
an enabled header and a heartbeat before interpreting missing control events.

Records append to `%LOCALAPPDATA%\DDSKK\ime-metadata-PID.log`. The
`trace-enabled` record identifies the absolute deadline. An active UI timer emits
at most one heartbeat per second. Each line includes process ID, tick, deadline,
phase, sequence, canonical path/control label, HRESULT, flags and cumulative
dropped-record count. TestKeyDown and KeyDown for one control use the same next
key sequence. Worker records contain no UI-owned flag reads.

Control labels are limited to SPACE, ENTER, ESC, CTRL_G and CTRL_J. Other keys
may have static phase records but no character or key-code records. Phase/path
allowlists normalize unknown paths to `other` and reject unknown phases. Text,
readings, candidates, raw keys and window titles are never accepted as payloads.

Control and UI result/heartbeat flags use these bits:

| Bits | Meaning |
|---|---|
| 0–3 | keyboard open, kana, composition object, registration |
| 4–8 | native preedit, okuri, engine pending, provider pending, conversion active |
| 9–12 | confirmation pending, replay, delivery pending, state edit pending |
| 16–18 | valid keyboard snapshot, control, shift |
| 19–20 | claimed, declined; both unset for receipt |

Existing edit phases retain their original TSF flags rather than UI flags.
`convert-reply` and `register-reply` use a separate flags layout. Bit 0 is the
connected flag. For conversion only, bits 1–2 are the initial request family
and bits 3–4 are the final family: 0 none, 1 legacy full reading, 2 V2 full
reading, 3 prepared SPACE2. Bit 5 marks the full retry after NOT PREPARED,
bit 6 records SESSION LOST, bit 7 records NOT PREPARED, bits 8–15 retain the
first conversion body reply class, bit 16 marks that first reply recorded,
and bit 17 marks V1 compatibility fallback. The word is retained across a
registration retry. RESET/OPEN/history replies do not replace it.
If no conversion wire reply was recorded, `convert-reply` uses `not-attempted`
instead of interpreting a stale response from an earlier settings operation.
Bits 18–19 identify an early preflight failure: 2 RESET, 3 recovery history.
Bits 20–27 retain its finite reply class using the same codes below. These
fields are recorded only on failure; they do not change retries or state.
Bits 28–31 identify the initial reply of the last OPEN negotiation episode:
0 unset, 1 exact `OK OPEN 2`, 2 explicit legacy `ERR REQUEST`, 3 session error,
4 unexpected STATE, 5 other ERR, 6 other unexpected reply, 7 missing/empty reply.
That marker is cached across preparation and copied into a new conversion word;
a registration retry does not overwrite the completed conversion word.

Only exact `OK OPEN 2` or `ERR REQUEST` authorizes an editing request. An
unexpected nonempty OPEN reply closes the channel and allows one fresh-pipe
OPEN retry within the original negotiation deadline. Missing/empty replies
reject without another attempt. This does not retry an editing operation or
change the existing resync/history safety policy.

Reply class codes are: 0 none, 1 disconnected-none, 2 state-frame (wire prefix
only), 3 state-malformed, 4 state-valid (actual parsed optional state), 5
err-request, 6 err-session-not-prepared, 7 err-session-lost, 8 err-session-other,
9 err-dictionary, 10 err-other, 11 other, 12 err-convert, 13 err-convert-keys,
14 err-state, 15 err-registration, 16 err-local and 17 err-session-keys. Only
these fixed labels/codes are emitted; arbitrary trailing error data is discarded.

The logger allocates its 512-record buffer only when enabled. Callbacks use a
nonblocking try-lock and drop on contention/full capacity. File writes run on
the provider-window timer or deactivation, outside key callbacks. Expired or
disabled queues are discarded. Traced timings can include diagnostic overhead;
they are not an uninstrumented latency benchmark.

`nativeime-metadata-trace-test` checks PID/deadline/privacy/overflow controls.
The private `tsf-host` harness can set its own 30-second lease with
`NATIVEIME_TEST_METADATA_TRACE=1`; its existing private registry/pipe/DLL guards
run before those writes. Old cores ignore these values. Missing phases on an
old core demonstrate feature availability, not the cause of a user input bug.
Use `NATIVEIME_TEST_METADATA_TRACE=after` to pump the activated service without
a lease, then enable its lease and pump actual watcher/window-message dispatch.
