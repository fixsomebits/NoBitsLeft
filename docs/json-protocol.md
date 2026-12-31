# JSON interface

For programs that want to use NoBitsLeft without reading its texts. The GUI uses nothing else.

- One JSON object per line (UTF-8), in both directions.
- Decide by codes, flags and numbers. `text` fields are for humans, exist in English and German
  and may change at any time.
- Unknown fields and events: ignore them. `protocol` is increased when something incompatible changes.

## Single commands

`NoBitsLeft list|info|check|scan|erase ... --json` prints events and ends with the usual exit code.
`erase` needs `--confirm` with the serial number of every drive. `info` prints one event `drive`
with the fields of a drive (see below). If the drive is refused, an `error` event has the code of the
reason, e.g. `system_windows`, `pagefile` or `method_not_allowed`. Wrong options and unknown drives
only give a `log` event and the exit code.

## Session: `NoBitsLeft serve`

Reads requests from standard input until it is closed. Work that is running then is finished
(including the reports) before the program ends. `serve --demo` simulates 24 drives, touches
nothing and needs no administrator rights.

| Request | Meaning |
|---|---|
| `{"cmd":"list"}` | read all drives. While work is running: what is known about a drive that is being worked on is repeated, it is not asked. With `"health":"later"` the list does not wait for drives that are slow to tell their health: their `health` has `reading` = true, and an event `health` follows for each of them |
| `{"cmd":"check","drives":[D...],"parallel":N}` | read-only: are the drives empty? Also `report` (here default false) and `report_dir`, as for `erase` |
| `{"cmd":"scan","drives":[D...],"parallel":N}` | read-only: can every sector be read? `verify` is ignored; `report` as for `check` |
| `{"cmd":"erase","drives":[D...],"parallel":N,"report":true,"report_dir":"..."}` | erase; the caller has already asked the user |
| `{"cmd":"cancel","id":"sda"}` | cancel a drive that is waiting, being read or being overwritten |
| `{"cmd":"parallel","value":N}` | change `parallel` for work that is already running or waiting |
| `{"cmd":"unfreeze","seconds":15}` | sleep briefly to unfreeze SATA drives (5-600 seconds) |
| `{"cmd":"language","lang":"de"}` | language of the texts and erase reports (`en`, `de`) |
| `{"cmd":"update_database"}` | get the latest drive database of smartmontools from the Internet; the event `database` follows, also while drives are being worked on. Nothing else ever connects to the Internet |
| `{"cmd":"hello"}` | repeat the first event |

`parallel`: how many drives at the same time, 0 = all. It counts for all orders together, the last value wins. Missing: as before, or all if nothing is running.

New orders are accepted while other drives are being worked on. An order is refused with `busy` if one of its
drives is not finished yet; `unfreeze` and `language` are refused with `busy` while any work is running.

Every request may contain a `tag` (any value). It is repeated in `accepted` and `error`.

`D` describes one drive and what to do with it:

| Field | |
|---|---|
| `id`, `fp` | from the last list. `fp` is a fingerprint: if another drive answers now, nothing is started |
| `verify` | check only: `auto` (default): read until the answer is known; the whole drive, if no real data turns up. Both: `none`, `quick`, `random`, `random-N` (16-65536 positions; `random-8192` is the default for erasing), `extensive`, `extensive-N` (1-50 percent), `full` |
| `test_data` | write test data first if the drive is empty (default true) |
| `passes` | overwriting: what is written, e.g. `00,FF,random` (hexadecimal bytes or `random`; default `00`, at most 35). The last pass is always `00`, it is added if missing |
| `only_if_data` | overwriting with one pass: read first, start writing where data turns up, leave an empty drive alone (default false) |
| `methods` | method IDs in the wanted order; missing or empty: automatic |
| `fallback` | try the next method if one fails (default true) |
| `forced` | the user wants to overwrite although there may be a better method; only adds the warning `overwrite_forced` (default false) |
| `hold_frozen` | if all better methods have failed and the drive is frozen, stop before overwriting instead (default false). The result is then `not_erased` with `held` true: unfreeze and try the other `methods`, or send `methods: ["overwrite"]` |
| `password` | temporary ATA password, 1-32 characters (default `password`; WinPE with StorAHCI always uses Microsoft's fixed one). The GUI does not send it |
| `offline` | Windows: also take the drive offline |

## Events

| Event | Fields |
|---|---|
| `hello` | `version`, `protocol`, `os` (`windows`, `linux`), `winpe`, `admin`, `demo`, `database` (version of the drive database) |
| `database` | `result`: `updated`, `current`, `no_connection`, `no_curl` (Linux: the program curl is missing), `signature` (not signed by smartmontools), `rejected` (not understood) or `write` (could not be saved); `before`, `version`, `detail`, `text`, and `tag` if the request had one. As long as one update is running, another one gets the error `busy` |
| `drives` | `drives`, `empty_slots`, `notes`, `busy` (work is running) |
| `health` | `drive`, `fp`, `health` (as in `drives`); only after a `list` with `"health":"later"` |
| `accepted` | `job`, `drives` (IDs); a result follows for each of them |
| `started` | `drive` |
| `progress` | once a second per drive: `phase` (`prepare`, `before`, `erase`, `after`, `check`), `step` (check: `samples`, `all`; scan: `scan`, and `recheck` while slow places are read again, its `phase` is `check`; overwriting: `samples`, `read`, `write`; otherwise empty), `pass` and `passes` (while writing), `method`, `percent` or null, `done`/`total` in bytes, `mbs` (average), `speed` (MB/s during the last 10 seconds), `elapsed` (seconds since the start of this phase), `remaining` in seconds or null, `cancellable` |
| `log` | `drive`, `text` |
| `result` | see below |
| `cancel` | `drive`, `accepted`, `reason` (`not_cancellable`, `done`, `unknown_drive`) |
| `idle` | all work of all orders is done |
| `unfreeze` | `ok`, `slept` (seconds), `early`, `still_frozen`, `error` |
| `error` | `code` (`bad_request`, `unknown_command`, `busy`, `unknown_drive`, `drive_replaced`, `shared_volume`, `not_admin`, `still_working` (another `serve`, whose input was closed, is not finished yet; the program ends), `not_confirmed`; with `erase --json` also the reason for a refusal: `system_windows`, `system_linux`, `system_unknown`, `pagefile`, `swap`, `storage_pool`, `used_by`, `readonly_windows`, `readonly_linux`, `method_not_allowed`), `text`; nothing was started |

A drive in `drives` has, among others: `id`, `fp`, `label`, `model`, `serial`, `size`, `bus`, `type`
(`ssd`, `hdd`, `unknown`), `hard_disk` (true only if the drive names a rotation rate and knows no TRIM: what it calls empty is empty), `frozen_matters` (frozen by the BIOS, and unfreezing brings back a better method; false if Sanitize block erase is available anyway), `flags` (`system`, `pagefile`, `bitlocker`, `frozen`, `password`,
`offline`, `readonly`, `removable`), `volumes`, `methods` (in the order in which they are tried),
and the messages `notes`, `alternatives` and `refused`. If `refused` is not empty, the drive cannot
be erased.

`health` is what the drive says about itself (S.M.A.R.T.). It is only a hint: nothing depends on it.
`level` (`good`, `caution`, `bad`, `unknown`), `findings` (messages, each with its own `level`; `good`: just a note; the worst first),
`family` (entry in the drive database), and if known `hours` (power-on), `written` (bytes), `wear` (percent of the life time used up, may be more than 100),
`spare` (percent left), `temperature` (degrees Celsius), `reallocated`, `pending`, `uncorrectable` (sectors) and `media_errors` (NVMe).
A drive that is being worked on is not asked: the last known values are repeated.
`reading`: the drive is still being asked; until the event `health` comes, these are the values of the last time, or `level` is `reading`. An order for such a drive waits until it has answered (phase `prepare`); it can be cancelled meanwhile.

A message is `{"code":"pagefile","args":["D:"],"text":"The page file of Windows is on D: ..."}`.

After an erase the drive has a new `fp`. If the drive could be read, `now` in the result describes it as in `drives`.

`result` of an erase:

| `result` | |
|---|---|
| `erased` | verified, and there was data (or test data) before |
| `already_empty` | `only_if_data`: the whole drive was read, there was no data, nothing was written |
| `erased_unproven` | method completed, but nothing was found before erasing either |
| `erased_unverified` | method completed, no verification wanted |
| `erased_unchecked` | method completed, verification cancelled |
| `not_erased` | all methods failed, or data was still found |
| `cancelled` | `erase_started` tells whether the drive was already being changed |
| `refused` | nothing was done, see `reason` |

Also `job` (`erase`), `method`, `verify`, `seconds`, `warnings`, `alternatives`, `test_data` (`places`, `intact`,
`bytes`; 0 places: none were written; `removed`: taken away again), `held` (see `hold_frozen`), `attempts`, `password_left` with `password`, and `report`,
`report_ok`, `report_error`. For overwriting also `passes`, `only_if_data`, and in `attempts`: `skipped` (bytes at the beginning
that were empty and left alone), `written` (bytes, all passes together) and `passes_done`; if places could not be written also `bad_count`,
`bytes_bad` and `bad` (the first 100 of them: `offset`, `length`). The result is then `not_erased`, with the warning `bad_sectors`.
`health_before` and `health_after` have the same fields as `health` of a drive; `health_after` is missing if no method was tried or the drive does not answer. What has
changed is also in `warnings` (codes `hc_...`).

`result` of a check: `empty`, `data`, `unreadable`, `refused` or `cancelled`; also `job` (`check`),
`verify`, `complete` (the whole drive was read, without read errors), `seconds`, `blocks_data`, `blocks_empty`, `blocks_unreadable` and `bytes`.

`result` of a scan: `no_errors`, `weak_places` (all readable, but some places only when tried again, or very slow),
`read_errors`, `unreadable` (the drive does not answer, or no longer), `refused` or `cancelled`; also `job` (`scan`), `complete`
(every sector was tried), `size`, `bytes` (tried), `bytes_bad`, `bad_count` (broken areas), `bad` (the first 100 of them: `offset`, `length`,
`exact`: false if there was no time to narrow it down), `recovered` and `slow` (numbers of such places), `seconds` and `content`: `empty` (sure), `data` (then also `judgement`, see below) or `unknown` (nothing found, but not everything could be read).

If the result of a check, or the `content` of a scan, is `data`, `judgement` is an estimate of what it is: `kind`, `certainty` (`sure`, `likely`, `unclear`),
`found` (names of recognised file systems and file types), `first` (offset of the first data that was seen; after reading samples there may be more in front of it), `pattern` (the repeated
bytes, `*` for several patterns), `pieces_empty`, `pieces_data`, `pieces_noise`, `pieces_pattern` (blocks of 4 KiB) and `text`.

| `kind` | |
|---|---|
| `data` | files or file systems |
| `encrypted` | a known kind of encryption, e.g. BitLocker or LUKS |
| `mixed` | a known kind of encryption, and unencrypted data as well (e.g. a boot partition, or more) |
| `random` | noise: crypto erased, overwritten with random data, encrypted in an unknown way, or strongly compressed. Nobody can tell these apart |
| `pattern` | the same bytes over and over |
| `table` | only a partition table; `sure` only if `complete` |
