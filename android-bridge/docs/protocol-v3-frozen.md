# CGOTCHI-24 Gotchi-to-phone BLE protocol contract — v3 FROZEN

Status: **FROZEN v3 (2027-01-02)**. Sheldon-owned. Both reviews reconciled
(Claude Code Opus: freeze with fixes; OpenCode GPT Sol $0.17: do not freeze
v2). All blocker/high fixes from both applied below; remaining unknowns are
spikes only (§9.1) and cannot change frames. All seven Yash decisions
APPROVED 2027-01-02 20:19 IST (§9.2), unchanged; no new Yash decision was
needed (auth A1 adds no user step). Implementers: Duet (24A firmware),
Claude Code Sonnet (24B Android), OpenCode (24C queue module).

## Changelog v3 (fixes by source)

**Opus blockers:** C1 false re-ack (commit order, re-ack proof, adoption,
`noBackupFilesDir`, SQLite FULL); C2 no partial forwarding after GONE;
B1 `GONE` frame added, `BUSY` dropped; B2 WINDOW monotonic, no rewind,
restart via re-ACCEPT; A1 enrolled identity + Duet app key + mutual MACs +
MAC on STORED (Appendix A frames adopted verbatim as §2.3).
**Opus highs:** C3 `relay_skip`; C4 pinning deleted (impossible in ring
store); W1 `safe_to_restart()` + relay-boot rules; W2 restore-failure path;
W3 single trigger definition + enrolled-phone gate; W4 press in every
state; W5 single radio owner + OTA interlock; B3 timer table; B4 Gotchi
terminates link; A2 enrolment tied to bond, enrolled bond never evicted;
F1 upload timeouts vs note size; F2 time units + undated-note header;
F3 paste format + Taildrop route; P1 phone never backs off listening;
P2 Tailscale exemption + Doze test.
**Opus medium/low:** C5–C7, W6–W8, B5–B10, A3–A4, F4–F7, P3–P6, §9.3 merged
into body and deleted, UUIDs frozen, L2CAP fallback dropped, spike order
R4 before R1, S1/S2 added.
**Sol blockers:** C1 custody invariant = at-least-one durable copy +
crash-cut table (§3.5); C2 generation fencing, delete-by-ID under store
lock, cancelled entry may evict (see adjudication); C3 (=Opus C2) no GONE
prefix forwarding; RY1 explicit window state machine (§1.5); B1 legal
sequence (§2.3 rules); B2 flow credit vs resume separated; A1 app
authorization goal adopted.
**Sol highs:** C4 bounded progress/quarantine/ENOSPC; RY2 OTA admission
interlock; RY3 restore/fallback/backoff owners; B3 no cleartext count in
advertising, advisory HELLO counts, store-sequence ordering; A2 confirmed
enrolment + atomic revocation; F1 receiver contract; F2 request/receipt/
retry scope; F3 latency claim corrected to conditional range; AN1/AN2
Android lifecycle + state recovery; I1 shared test vectors (§8).
**Conflicts adjudicated:**
1. *Pin/lease (Sol C2) vs impossible (Opus C4)* → Opus. Ring `claim()`
   takes oldest = transferring note; a lease blocking eviction blocks
   recording, violating Yash's approval. Adopted instead: generation
   fencing, delete-by-ID under `s_store`, GONE, cancelled entry may be
   evicted as a counted retention event. Acceptance test rewritten (§8).
2. *Auth mechanism (Sol: library secure-session) vs Opus MAC design* →
   Opus mechanism, Sol goal. Mutual HMAC + MAC-on-STORED closes deletion
   authority and fake-Gotchi injection; a full secure-session stack is
   disproportionate for v1. Residual: another app listening to live DATA
   on the shared link — accepted, stated in §6.
3. *WINDOW durability (Sol: durable checkpoint) vs Opus rule 6 (written,
   hash catches loss)* → Opus. Final SHA-256 gates STORED; torn prefix
   fails hash → restart at 0 once → quarantine. Simpler, no divergence.
4. *Advertising count (Opus cap 255) vs Sol remove* → Sol. No cleartext
   metadata; service UUID only, version/counts via authenticated HELLO.
5. *BUSY frame (Duet/Sol optional) vs Opus drop* → dropped. Press ends
   window, OTA cannot overlap, flash stall covered by 30 s silence timer.

**Pre-freeze checks (verified 2027-01-02):**
- `X-Note-Recorded-At`: receiver.py `parse_recorded` accepts ISO-8601
  (e.g. `2026-12-31T09:30:00Z`); `X-Note-Timestamp` (epoch s or ISO)
  takes precedence if both present; implausible (year <2020/>2100) →
  receipt-day bucketing, raw value stored. §4.1 uses this exactly.
- Branch base: local `origin/cgotchi-muse` = `9717ecc` (PR #23 merge,
  dictaphone). `45b3531` (999.1.10 tag per records, includes 9717ecc) and
  Duet's cited `2f5df1c` are **not in this clone** (unfetched; local tags
  end at v999.1.9). Correct base for Duet: fetch, branch from current
  `origin/cgotchi-muse` head at build time; recheck dissection line
  numbers there. 999.1.10 tag = `45b3531` per records.

Tags: **[V]** verified, **[P]** proposed/frozen, **[O]** spike-gated (§9.1).

## 0. Ground truth

- **[V]** Note: max 5 min, Ogg Opus ~16 kbps, ~600 KB max (630 KB worst).
  4 MB notes partition, ~30 usable min, overwrite-oldest via `claim()`.
  16-byte random ID, forwarded as 32 lowercase hex. No whole-note hash
  stored; Gotchi computes SHA-256 pre-offer **[O: cost, spike S1]**.
- **[V]** Mac receiver: `POST /notes` HTTPS port 8444, Bearer token,
  `X-Note-Id` regex `[A-Za-z0-9][A-Za-z0-9._-]{0,127}`, `X-Note-Timestamp`
  epoch s, `X-Note-Recorded-At` ISO-8601 (verified above),
  `X-Note-Duration-Ms`, `X-Note-Partial` 1/0. Body cap 2 MB. Ack JSON
  `id`+`note_id`: 201 saved, 200 duplicate, 409 same id different bytes.
  Ack only after fsync commit; dedup ledger survives transcription/audio
  deletion. ONE token today → multi-token required (§4.2).
- **[V]** Gotchi BLE: NimBLE peripheral, service family `MUSE_UUID(x)`,
  enc+authen characteristics, bonding+MITM+Secure Connections, display-only
  passkey. BLE OFF when paired (NimBLE ~37 KB internal RAM; ~30 KB
  contiguous block needed); BLE+Wi-Fi cannot coexist → relay windows
  (APPROVED). Nothing stops/restarts NimBLE at runtime today; runtime
  start after heap fragmentation = biggest risk (spike R1), fallback
  relay-boot restart. Free heap 47–52 KB BLE-off (older builds).
- **[V]** Known traps: `muse_ble_apply` drops authenticated link while
  phone setup off (would kill relay); `send_all` sleeps indefinitely with
  no Wi-Fi/receiver (relay would never fire); bonds evicted round-robin,
  repeat pairing deletes old bond; sleep behaviour disputed (dissection:
  light sleep screen-off; Duet: never) → resolve R4.
- **[V]** Phone: Pixel 10 Pro, sideloaded app (adb), foreground service +
  silent persistent notification, battery exemption. Forwards via own
  Tailscale. No secrets in tickets/chat; phone own credentials; exposed
  WireGuard keys never reused.

## 1. Roles and state machines

### 1.1 Actors
Gotchi (peripheral, records/queues/offers, deletes only on durable ack),
phone app (central, durable store, forwards, deletes only on Mac ack),
Mac receiver (existing endpoint + second credential).

### 1.2 Custody invariant **[P]**
**At least one durable copy exists until Mac custody is committed**,
except explicit Gotchi retention eviction (overwrite-oldest, counted and
surfaced, never described as safe delivery) and accepted phone data loss
(uninstall/data-clear, §3.5). Custody moves only on receiver's
durable-storage ack; sender deletes only after validating that ack.
Duplicates possible, harmless (id+sha256 dedup every hop). Receiver may
forward as soon as its own commit is durable, before acking.

### 1.3 Home vs away arbitration **[P]**
Existing sender task owns both routes; one note in flight, one delete
path. A *direct pass* walks the queue, stops at first `NO_WIFI` or
`UNREACHABLE`. Window due when: Wi-Fi unjoined 60 s, OR two consecutive
direct passes ended `UNREACHABLE` (incl. non-private address, 5xx).
`DENIED` (401/400-class) opens no window, resets count, does not block
later `NO_WIFI`/`UNREACHABLE` passes; per-note `REFUSED` → `relay_skip`
(§3.7). BLE never starts while home receiver is answering; Mac down at
home → relay opens (covered by approval). Relay works with no `note.url`.
Gates: phone enrolled AND ≥1 note not in `relay_skip` AND battery ≥15%
or charging AND device idle 30 s. Recording during transfer impossible:
press ends window (APPROVED). Ask Muse in window held in RAM, sent later
(pre-existing; lost on reboot).

### 1.4 Phone connection state machine
```
idle-armed(autoConnect) → connecting → securing → HELLO/AUTH (§2.3)
→ OFFER/transfer loop → BYE → idle-armed
```
Phone never backs off listening (P1): one `connectGatt(autoConnect=true)`
armed on bonded device, re-armed immediately after disconnect and
Bluetooth-on. All backoff lives on Gotchi.

### 1.5 Relay-window state machine **[P; APPROVED]**
One generation-tagged window lease under `keeper_task`; single radio
owner variable `NORMAL | RELAY | SETUP | UPDATE` — claiming it is the
only way to change radio state. CGOTCHI-18 OTA claims `UPDATE` before
download; no window/relay-boot until new image confirmed; deferred OTA
re-evaluated after window + one direct pass; back-to-back windows must
not starve OTA.
```
NORMAL → QUIESCE (suspend direct sender, nap/un-nap, Wi-Fi power ops;
  check cancel flag after every step) → BLE_START (only after Wi-Fi stop
  confirmed; largest-block check first, §9.1 R1) → ADVERTISE 30 s @100 ms
  → ACTIVE (transfer oldest-first, hard cap 5 min from BLE up,
  BYE(5) more-waiting) → BLE_STOP → WIFI_RESTORE (start, associate/IP,
  Muse recovery as separate steps) → NORMAL or DEGRADED
```
- Press (talk/record) latches cancellation in EVERY state: close send
  gate first, `BYE(1)` best effort (never prerequisite), teardown in
  keeper_task, recorder starts from pre-window buffers, note save waits
  only for current 4 KB store read. Late acks/completions from cancelled
  generation delete nothing. Measured press-to-capture bound in R1.
- No window while recording/talking/speaking/updating/pairing/setup.
  Hash first note before advertising. Link loss mid-window: re-advertise
  30 s within cap; after `BYE(0)/(5)` do not.
- Backoff ladder (no phone / no STORED / failed auth): 1,2,5,10,15,30 min;
  any STORED resets; `BYE(3)` version → straight to 30 min + screen
  `UPDATE PHONE APP`. Screen wake makes window due ≤once/10 min; new
  note resets fully. Minimum radio-cycle interval enforced.
- Restore failure = NimBLE stop >5 s, `esp_wifi_start` errors ×3, or
  joined but Link DMA <16 KB after 60 s. No saved network ≠ failure.
  Then restart if `safe_to_restart()` else wait; two such failures since
  power-on → runtime windows disabled, screen shows it, direct continues.
  Radio state uncertain → fail closed vs coexistence, visible DEGRADED,
  bounded retry.
- `safe_to_restart()` false while: recording, saving, PSRAM overflow
  unsaved, Ask Muse RAM-held, update running/unconfirmed, setup, OTA.
- Relay boot fallback: trigger = 2 consecutive runtime NimBLE start
  failures; one-shot NVS flag erased before BLE starts (no boot loop);
  exit = restart to normal; ≤once/30 min; never if !safe_to_restart().
- Screen: `WAITING FOR PHONE` / `TO PHONE nn%` / `ON PHONE` (never
  implies Mac delivery) / `PAIR PHONE AGAIN` / `UPDATE PHONE APP`.
  Transfers don't wake screen.

## 2. BLE GATT layout

### 2.1 Service **[P, UUIDs FROZEN]**
New primary service in existing family, appended to companion GATT table
(same table setup+relay, else Android bond cache stales; enrolment starts
forget+re-pair, test previously-bonded phone). During window: writes to
Link RX / Muse CMD / factory-test rejected, new pairing refused, bonds
never deleted on repeat pairing, audit ALL attributes/subscriptions.
Setup commands closed unless phone setup on.

| Item | UUID | Properties |
|---|---|---|
| Note Transfer Service | `4d757365-0010-4000-8000-6a6f6c6c7900` | primary |
| RX | `4d757365-0011-4000-8000-6a6f6c6c7900` | write-with-response enc+authen |
| TX | `4d757365-0012-4000-8000-6a6f6c6c7900` | notify enc+authen |

Gotchi peripheral, phone central. Data via notifications, byte-window
flow control. **No L2CAP fallback in v1** (dropped; <10.5 KB/s = slow
but correct via resume, revisit as decision). Gate sending on verified
connection handle; CCCD subscription protected (`NOTIFY_INDICATE_ENC`).

### 2.2 Advertising **[P]**
Only during windows, only when notes wait. Legacy advert: flags +
128-bit service UUID only — **no cleartext count, no manufacturer data**
(presence/timing signal explicitly permitted; nothing else). Name in
scan response if it fits. 100 ms interval. Public address tracking while
away: accepted v1 residual (§6). One connection; advertising stops
while connected (resumes per §1.5).

### 2.3 Frames **[P, FROZEN — Opus Appendix A adopted]**
One frame per write/notification, u8 type first, little-endian, raw
ID/hash bytes, frame ≤ `min(MTU−3, 244)`. Session order fixed:
connect → MTU → discover → enable TX notifications → HELLO. Gotchi
answers nothing before valid HELLO; serialize Android GATT ops, one
ordered queue per connection; ATT write success ≠ semantic success.

| Type | Dir | Fields | Bytes |
|---|---|---|---|
| `06 ENROL` | P→G | u8 version, key[32] | 34 |
| `86 ENROLLED` | G→P | u8 result 0 ok / 1 setup off / 2 storage error | 2 |
| `01 HELLO` | P→G | u8 version, u32 unix_time (s UTC, 0 unknown), nonce_p[16] | 22 |
| `81 HELLO` | G→P | u8 version, nonce_g[16], mac_g[16] | 34 |
| `07 AUTH` | P→G | mac_p[16] | 17 |
| `87 READY` | G→P | u16 notes, u32 bytes (advisory snapshot, eligible only) | 7 |
| `82 OFFER` | G→P | id[16], u32 length, u32 duration_ms, i64 recorded_at (s UTC, 0 unknown), u8 flags (bit0 partial, rest 0), sha256[32] | 66 |
| `02 ACCEPT` | P→G | id[16], u32 offset (<length) | 21 |
| `83 DATA` | G→P | u32 offset, 1–239 bytes | ≤244 |
| `03 WINDOW` | P→G | id[16], u32 next_offset (monotonic, never decreases) | 21 |
| `04 STORED` | P→G | id[16], u32 length, sha256[32], mac_s[16] | 69 |
| `05 REJECT` | P→G | id[16], u8 reason 1 can't now / 2 bad note | 18 |
| `85 GONE` | G→P | id[16] | 17 |
| `84 BYE` | G→P | u8 reason 0 done / 1 user / 2 error / 3 version / 4 not enrolled / 5 more waiting | 2 |

No `BUSY` frame (dropped, changelog). MACs: HMAC-SHA256, enrolment key,
first 16 bytes, constant-time compare. `T = version‖unix_time‖nonce_p‖nonce_g`
as on wire; `mac_g` over `"CG24-G"‖T`, `mac_p` over `"CG24-P"‖T`,
`mac_s` over `"CG24-S"‖T‖id‖length‖sha256`. App generates key (secure
random) at enrolment, Android Keystore storage. Gotchi nonces generated
while BLE running (entropy).

Rules:
1. HELLO checks in order: version (`BYE(3)`), link encrypted+authenticated
   +bonded to enrolled identity (`BYE(4)`); bad `mac_p` → `BYE(4)`.
   Nothing about notes before AUTH passes. Unbonded central cannot write
   enc characteristic → auth timer disconnects it (no BYE possible).
2. HELLO type+version bytes never change in any version. Phone
   disconnects on version mismatch or bad `mac_g` (fake Gotchi).
3. One note at a time; DATA belongs to latest OFFER; after offer ends,
   ignore its DATA until next OFFER. OFFER responses: ACCEPT, immediate
   dedup STORED, or REJECT. Enumeration ends `BYE(0)`; READY counts
   advisory, no obligation. Ordering by store sequence, not wall clock.
4. ≤16,384 bytes beyond last ACCEPT/WINDOW offset; WINDOW every 8,192
   bytes written; final remainder needs none. ENOMEM retries same
   offset, no advance/spin.
5. Unexpected offset: phone sends `ACCEPT(id, expected)` once, drops
   DATA until it arrives; Gotchi restarts there. Second gap same note:
   disconnect. No rewind semantics anywhere.
6. WINDOW/ACCEPT offsets = bytes written to file, not fsynced; final
   hash catches power-cut loss. Only STORED promises durability.
7. Complete when offset==length; no end frame. Complete `.part` →
   verify, STORED with no ACCEPT. `ACCEPT.offset < length` always.
8. `.part` records OFFER length+hash; differing later OFFER → discard,
   `ACCEPT(0)`. Stored note hash differs → `REJECT(2)`. Hash failure at
   completion → discard, `ACCEPT(0)` once per entry across connections,
   then `REJECT(2)` quarantine (§3.7).
9. `REJECT(1)` → Gotchi `BYE(2)` ends window. `REJECT(2)` → relay_skip,
   next note. `GONE` → next note; phone drops staging, never forwards
   prefix (§3.8).
10. Unknown type/wrong length: ignore, count per connection, disconnect
    at three. Invalid value (length ∉1..2 MB, offset>length, DATA past
    length, zero-byte DATA, reserved flags set) or wrong `mac_s`:
    `BYE(2)`, delete nothing. Never clamp.
11. Delete only on STORED matching current OFFER id+length+hash+mac_s,
    same connection (with/without prior ACCEPT), by ID lookup under
    store lock — never remembered sector position. Stale/other STORED
    ignored, not a protocol error. Press-then-STORED may be honoured
    or ignored; both safe. BYE may be lost; disconnect/reconnect safe.
12. Gotchi terminates link after every BYE (500 ms grace, 0 on press) —
    phone disconnect unreliable (shared Android link). HELLO/auth timer
    does NOT run in setup mode.

Timers (owner/start/action frozen):

| Timer | Owner | Starts | Value | Expiry |
|---|---|---|---|---|
| Advertise | Gotchi | advertising start/resume | 30 s | close window, climb ladder |
| Auth | Gotchi, relay only | connect | 15 s to valid AUTH | terminate, resume advert remainder |
| OFFER answer | Gotchi | OFFER sent | 10 s | BYE(2) |
| Stall | Gotchi | window full | 10 s no WINDOW | BYE(2) |
| STORED | Gotchi | last byte sent | 30 s | BYE(2) |
| Silence | Phone | awaiting any Gotchi frame | 30 s | disconnect, re-arm |
| Terminate | Gotchi | BYE sent | 500 ms / 0 press | terminate link |
| Window cap | Gotchi | BLE up | 5 min hard | BYE(5) |

Flash stall (~30 s silence possible on overwrite erase **[O: S1 exact]**)
covered by phone silence timer; hash first note before advertising so
OFFER isn't delayed. No timer restarts cap.

### 2.4 MTU / link parameters **[P]**
MTU ≥185 required (OFFER 66 B fits); below → phone disconnects, UI error.
Firmware preference 247; frames ≤min(MTU−3,244), DATA payload ≤239.
Use negotiated MTU (Android requests 517). Gotchi requests DLE +
supervision timeout best-effort (phone API cannot); phone requests 2M PHY
+ high priority + Companion association (else priority ignored if Muse
app associated). All optimizations, never correctness gates. Target
20–60 KB/s **[O: R3]**; acceptance 630 KB <60 s from connection.

### 2.5 Pairing, enrolment, revocation **[P]**
Bonding+MITM+SC link layer **[V]** PLUS enrolled identity PLUS app key
(A1): notes only to encrypted, MITM-authenticated connection bonded to
enrolled identity that passes AUTH. Enrolment: phone setup on (device in
hand) + Gotchi-confirmed transaction bound to specific bond+app key
(compare confirmation both displays); app writes ENROL (setup mode:
service accepts only ENROL; relay: everything else); persist address+key
atomically in NVS, reply ENROLLED only after commit; second ENROL
replaces; competing enrolments rejected; incomplete replacement keeps
previous authorization; stale/re-paired bond never inherits. Enrolled
bond never evicted; if deleted/replaced, clear address+key until new
ENROL. Forget/revoke: clear authorization, invalidate live sessions,
disconnect, fresh approval required even if bond cleanup interrupted.
App verifies enrolled Gotchi (mac_g). One phone v1 (APPROVED). Lost
phone order: revoke Mac token → remove Tailscale device → forget phones
→ enrol new. Reinstall/lost-bond/rotation = fresh enrolment.

### 2.6 Versioning
Version 1 in HELLO (not advert); mismatch `BYE(3)` → 30 min rung +
`UPDATE PHONE APP`. Breaking change bumps version, not UUIDs.

## 3. Transfer protocol

### 3.1 Identity
16 random bytes at record time, never regenerated; 32 lowercase hex in
`X-Note-Id`; dedup key id+sha256; lookup by ID, compare length/hash/
immutable metadata; same-ID conflict never creates second entry.

### 3.2 Offer
One at a time, oldest first (store sequence), fields §2.3. Recording in
progress not in store, never offered. Length 1..2 MB enforced both sides.

### 3.3 Sequence
```
OFFER → ACCEPT(resume) | STORED(dedup) | REJECT
ACCEPT → DATA… ↔ WINDOW… → verify → commit (§3.5) → STORED(mac_s)
Gotchi delete-by-ID → next OFFER … → BYE(0|5) → Gotchi terminates
```

### 3.4 Resume
Phone `<id>.part` + recorded offer length/hash; ACCEPT offset = part
length (≤length; ==length → rule 7). Gotchi keeps no resume state.
Part expiry 7 days, unleased staging only. Free-space check (audio +
commit overhead) before ACCEPT; ENOSPC → REJECT(1) + notification,
retry on space return/bounded backoff; never evict unacked phone notes.

### 3.5 Commit point and deletion — APPROVED delete-on-phone-ack
Phone commit order, normative: write `.part` → verify length+sha256 →
fsync file → rename → fsync directory → commit metadata+ledger durably
(SQLite `synchronous=FULL` or fsynced sidecar) → publish to worker →
STORED. Equivalent journal acceptable if recovery rules identical.
Store under `noBackupFilesDir`, excluded from backup AND device-transfer;
`allowBackup=false` alone insufficient.
Re-ack (ledger hit → immediate STORED, no DATA) ONLY if row `forwarded`/
`discarded`, OR committed queue item exists with verified length+hash
(incl. blocked items still holding audio), OR durable `MAC_ACKED`
receipt. Hash-only row without audio → drop row, `ACCEPT(0)`. Final file
no row → re-verify and adopt (startup + OFFER). Worker lease is not
custody evidence.
Gotchi deletes on valid STORED (§2.3 rule 11) or Mac 200/201 home path;
never on disconnect/timeout; never waits for Mac (APPROVED). Delete
failure → relay_skip + screen, bounded retry, later notes progress.
Interrupted delete: any sector marked deleted = deleted on remount
(Duet verifies marking order + power-cut test).
Crash cuts normative (test §8): torn recording never offered, finalized
partial distinct; mid-DATA/commit → no STORED, proven prefix or zero;
commit done ack lost → re-ack fast path, forwarding may already run;
Gotchi crash in delete → gone or re-offered, no other entry deleted;
Mac commit response lost → retain, retry same id+bytes, 200 = success;
phone receipt committed → resume cleanup, never requeue, receipt kept
90 days from durable Mac ack, never expire non-terminal rows.

### 3.6 Dedup
Phone ledger id→{sha,state,timestamps}; same id+sha → re-ack per §3.5;
same id different sha → REJECT(2) quarantine, UI surface, never
overwrite. After 90-day receipt expiry, full re-transfer permissible;
single transcription then depends on Mac ledger retention (document
horizon; no unbounded exactly-once claim). Mac 200/409 unchanged.

### 3.7 Ordering, skip, quarantine
Oldest-eligible first per path. Gotchi RAM `relay_skip` (REJECT(2),
delete failure, per-note REFUSED): excluded from offers/counts/trigger,
clears reboot/enrolment, screen shows; direct path still tries except
REFUSED. Phone quarantine per-entry visible with defined retry trigger
(user action / new enrolment), healthy notes pass it; no head-of-line
blocking either side. 409: keep file, manual discard action → row
`discarded`. REJECT(1) ends window (§2.3 rule 9).

### 3.8 Overwrite / GONE
No pinning (impossible, changelog). Press ends window, so overwrite race
is narrow: note replaced mid-transfer → Gotchi `GONE(id)`, phone drops
that staging entry only, never STORED, **never POSTs prefix under real
ID** (poisons dedup/409), advances. Generic link loss keeps prefix for
resume. Never destroy completed queue item on GONE. Note overwritten
between windows is lost even if phone holds most of it — accepted,
matches overwrite-oldest. Salvage, if ever, = trimmed Ogg, different ID.
Dictaphone never blocks recording for sync; eviction counted/surfaced.

## 4. Forwarding phone → Mac

### 4.1 Request contract **[P]**
Byte-identical `audio/ogg` body, lowercase hex ID, immutable headers
across retries. Known recorded_at → `X-Note-Timestamp` epoch s UTC.
Unknown (0) → omit Timestamp, send `X-Note-Recorded-At` ISO-8601 UTC =
phone first-OFFER time, saved with note, unchanged on retry (receiver
verified §0: Timestamp precedence, implausible → receipt day). Partial
flag = immutable capture property only. Duration ms as offered.
Phone time in HELLO sets Gotchi clock only after AUTH, only if unset,
plausibility-checked, future captures only; never modifies offer metadata.
Timeouts: 15 s connect, 60 s no-progress, no overall limit <10 min
(630 KB at 200 kbit/s must succeed). Accept success ONLY pinned-origin
200/201 with parseable matching `id` AND `note_id`; else retry, never
unlink. Status scope: 401/403/pin mismatch = route-blocking until
repaired (new token re-queues); 400/413/409 = per-note quarantine,
retained, visible, healthy notes pass; 408/429/5xx/network = retry,
`Retry-After` bounded; other 4xx stop that note. Backoff 30 s→2 m→10 m
→30 m cap jittered per route/item as applicable; connectivity/new-note
wakes without defeating backoff; in Doze retries ≥10 min unless wake
lock held for active session/upload. One active forwarder, crash-
recoverable claims, oldest-eligible order, no TTL on unforwarded audio.
Resume when Mac over Tailscale actually reachable (VPN reconnect counts;
Wi-Fi association ≠ reachability). Report "Tailscale down" separately
from "Mac unreachable".
Phone deletes audio only after committing `forwarded` receipt, then
unlink; startup deletes files with `forwarded` rows. Ledger 90 days
from Mac ack (APPROVED).

### 4.2 Credential, receiver multi-token, TLS **[P]**
Paste-token APPROVED. Frozen paste format, one JSON line:
`{"v":1,"url":"https://…:8444","token":"…","cert":"<base64 DER>"}`
delivered Mac→phone via Taildrop file, deleted after import; never
chat/email. App shows cert SHA-256 for comparison. Trust exactly pasted
cert by DER match for that URL only; mismatch → queue held, "re-paste
from Mac", never default-trust fallback, never bearer to other host,
reject redirects. Token Keystore-encrypted, excluded backup/transfer,
logs redacted, paste buffers cleared.
Receiver multi-token REQUIRED before phone forwarding enabled: label →
SHA-256(token), constant-time compare, ONE shared dedup ledger across
tokens, label in ledger/logs never token, current token keeps working
in migration, independent rotate/revoke (define reload-vs-restart effect
+ admitted-request completion), fail closed invalid/duplicate. Verify
receiver listens on Tailscale interface; deployed port 8444. Atomic
same-ID dedup under concurrent direct+phone POSTs and restart; one
transcription on lost response incl. after audio deletion.

### 4.3 Android lifecycle **[P]**
Foreground service type `connectedDevice` (not dataSync). Companion
Device association + filtered presence; BLUETOOTH_SCAN/CONNECT +
companion + notification permissions; silent persistent notification
(idle/receiving/N pending), no per-note alerts. Restart from boot +
app-update broadcasts; battery exemption + association allow bg starts.
Setup requires: app battery-exempt, **Tailscale battery-exempt +
always-on VPN** (exemption doesn't cover Tailscale process). Recovery
after kill/reboot/update/Bluetooth toggle; before first unlock nothing
promised, Keystore key must not require unlock. Force-stop/user-stop/
revoked permission/Bluetooth-or-VPN unavailable = documented unsupported,
in-app blocked-state surface. On process recreation reconcile queue/
receipts/staging before new offers; GATT state from scratch; forwarding
from durable claims/deadlines. Battery: phone <10% defers forwarding,
receiving+ack continue; in-flight POST completes or retries, never
counted success. Install/update via adb (developer-verification era).

### 4.4 Latency (conditional, corrected)
No unconditional SLA. First-window success, max note: trigger ≤60 s +
radio switch ~5 s + connect 0–30 s + BLE 32–60 s + upload 5–30 s +
transcription T (unmeasured, measure) + feed poll 0–10 min ≈ **2–13 min
+ T**. Phone returning later adds ≤30 min backoff. Offline/deferred
time reported separately. Acceptance §8 fixes conditions.

## 5. Errors summary
Disconnect mid-transfer → resume next connect. Stall → BYE(2), next
window. Hash mismatch → §2.3 rule 8. Storage full → REJECT(1).
Unenrolled → BYE(4)/auth timeout, no metadata. Version → BYE(3).
Mac unreachable → queue/backoff. 409 → quarantine. Gotchi <15% defer
window unless charging (mid-window drop: finish current note or BYE(2),
no new offers); recording never deferred. Clock unset → §4.1.
Window battery est. 0.3–0.7 mAh/30 s **[O: R8]**.

## 6. Security
Spoofed phone: bond+MITM+enrolled identity+app key; other-app-alone and
mid-session STORED injection blocked by MAC; **residual: another app
listening to live DATA on shared link — accepted v1** (payload encryption
not added). Spoofed Gotchi: mac_g mutual auth; junk-note injection
blocked. Replay: LE counters + nonce-bound MACs + hash end-to-end;
STORED valid only current authenticated offer. Confidentiality: LE SC +
pinned HTTPS/Tailscale; advert presence only. At rest: app-private
noBackup storage, Keystore, audio deleted on Mac ack, ledger hashes;
Gotchi flash unencrypted pre-existing. Revocation §2.5/§4.2 independent;
neither recovers sole-custody phone notes. Abuse bounded: windows only
notes waiting + idle + enrolled; short admission for non-enrolled.

## 7. Non-goals v1
No phone transcription, no transcript to Gotchi, no multi-phone/iPhone/
cloud/hotspot/WireGuard, no home-path/feed change, no L2CAP, no payload
encryption, no note editing beyond queue visibility + discard (§3.7).

## 8. Tests, vectors, acceptance
Shared byte vectors + normative traces to Duet AND Sonnet, each vs
independent mock, then cross-test: enrol/replace/revoke, GATT security+
CCCD, 0/1/many offers, lost STORED re-ack, offset==length, chunk
below/at/above credit thresholds, invalid state/offset/flags, ENOSPC,
hash retry→quarantine, stale ack during cancel, GONE no-forward, clock
unset, direct→relay lost-ack handoff, matching/malformed Mac receipts,
false ledger row, undeletable note, press in every window state, wrong
mac_s, other app opening link, enrolled bond evicted, update vs window
race, upload at 200 kbit/s, crash cuts §3.5 (kill + reboot/power-loss),
Doze screen-off pocket, Tailscale-in-Doze upload (S2), reboot/unlock,
sideload upgrade, VPN restart, battery boundaries exact.
Acceptance (conditions fixed: idle, batteries eligible, phone
provisioned/in-range/running, network+Mac up, empty backlog, phone
present first window): 5-min away note, pocket, zero touches →
Daily notes ≤15 min, timestamps recorded record-end/offer/commit/Mac-ack/
transcription/feed. Walk-away resume single transcript; home arrival
mid-transfer single transcript; phone offline 1 h forwards on regain
order preserved; overwrite after cancel: no new-note byte accepted into
old transfer, no deletion without matching STORED; 630 KB <60 s from
connection; press starts recording within measured bound; Wi-Fi/Muse
recover; home receiver answering → BLE never starts; unenrolled gets
no bytes/metadata.

## 9. Spikes, decisions, freeze checklist

### 9.1 Spike order (frames frozen; spikes tune constants/schedules)
1. **R4 first** (minutes): target sdkconfig/profile, NimBLE memory mode,
   max bonds, rollback flag, PM/sleep truth, bond persistence/identity,
   existing-bond cache migration. Pin measured build + base commit.
2. **R1+R5** first hardware gate: ≥50 cycles after fragmented voice/TLS/
   display, largest block + DMA low-water logged, leak trend, press/OTA
   races, recording while BLE up/during start, wifi_stop vs deinit,
   failed init/stop/start, no-AP + restored AP, Link ≥16 KB DMA margin,
   relay-boot gating. Escalate Opus only if R1 fails/crashes after two
   Sonnet attempts.
2∥ **R2** Pixel connect: bonded device, real 30 s windows + backoff,
   overnight Doze + 1 h pocket, Muse app installed, 20+ windows, time
   to ready-to-transfer by state. **R6** multi-token (work, start now,
   incl. Tailscale reachability). **S2** 630 KB via Tailscale in Doze
   on mobile data, no firmware needed.
3. **R3** throughput from setup-mode BLE; **S1** hash 630 KB cost +
   longest flash read stall (sets silence timer).
4. **R8** battery with real schedule. R7 closed by approval.

### 9.2 Yash decisions — ALL APPROVED 2027-01-02 20:19 IST
One phone v1 ✅ · delete on Mac ack + 90-day ledger ✅ · battery deferral
15%/10%, recording never ✅ · silent notification ✅ · paste-token ✅ ·
relay windows, press ends ✅ · delete on phone ack ✅.

### 9.3 Freeze checklist (two implementers cannot diverge)
Former divergences closed: GONE added/BUSY dropped; WINDOW monotonic;
auth frames+MACs frozen; timers owned; Gotchi terminates; time units s
UTC; undated header verified; durable-offset rule 6; end=offset==length;
part hash-mismatch rule 8; REJECT(1)→BYE(2); frame cap 244; DLE/
supervision Gotchi-side; setup-mode no auth timer; unknown-frame count
per connection; screen `ON PHONE`; UUIDs frozen; §9.3-constraints merged
into body; custody commit order + re-ack proof; no pin, generation
fencing; relay state machine + trigger; enrolment/revocation atomic;
receiver/forwarding/Android contracts; latency conditional; L2CAP out.
Spike-gated only: R4 config values, R1 runtime-start feasibility +
relay-boot, R2 connect reliability, R3 throughput, S1 hash/stall exact
values, S2 Doze upload, R8 battery timings. **FROZEN v3.**
