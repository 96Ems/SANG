# Hot reload — development-time reloading of models and textures

Opt-in hot reload on top of the resource registry
(`sang/core/resources/resources.blood`) and its single worker. Source:
`sang/core/resources/reload.blood`, tests: `sang/host_tests/reload_tests.blood`.
A game that never calls reload_poll pays nothing: a shipped game keeps
calling resource_poll and no file is ever opened for watching.

## How it works

- reload_watch(set, reg, id) opts the file behind a resource id into hot
  reload and answers a watch slot (RELOAD_NO_SLOT when the id is unknown;
  watching the same path twice answers the existing slot).
- Change detection hashes the ENTIRE file content with BLAKE3
  (std.hash.Blake3, streamed in 64 KiB chunks through std.sys.Fs; the first
  8 digest bytes are kept). The scan is bounded: at most one file per
  reload_poll call, round-robin over the watches, spread so that every file
  is checked about once per cadence_ns — default 500 ms, or one file per
  frame when there are more files than frames; reload_set_cadence(set, ns)
  tunes it (0 scans one file every call). A file whose reload is pending is
  skipped, so a save made meanwhile is picked up right after the swap.
- Hashing runs on the calling thread by design: the single worker is kept
  for loads only, so hash work never queues behind multi-megabyte loads and
  delays activation. Measured on the reference machine (reported by the
  slow test): a full pass over 50 watched 1 MiB files takes about 20 ms
  (roughly 2.5 GB/s) and one bounded scan plus poll about 0.4 ms, so 50 such
  files are all checked within one second at 60 frames per second.
- A reload streams through the same per-frame send budget as resource_poll,
  so there is no frame spike. The old version stays active until the new
  one is Active; then the old GPU model and textures are freed
  (gpu_free_model / gpu_free_texture), the old entry is released and its
  CPU payload dropped, and the watch swaps to the new id.
- An invalid file leaves the old version active and records the error
  message (reload_message) for the game to display; the failed entry is
  released. Saving a valid file again triggers a new reload on the next
  scan and clears the message.
- reload_current(set, slot) is the resource id the game should draw;
  reload_pending(set, slot) is the reload in flight (0 when none).
- reload_poll needs { std.sys.Fs, GpuHost, std.sys.Clock }.

## Real worker

The slow test "reload: the real worker reloads a file modified on disk,
worst frame measured" forks the real worker (std.tasks fork +
resource_worker_loop), modifies the watched file on disk while the poll
loop runs, and checks that the swap happens through the worker (no
injection): before/after gpu_model_info differ, the old GPU objects are
freed, and the worst frame of the swap is measured (about 0.94 ms on the
reference machine).

## Example

```blood
// dev build only: watch an active resource, then poll with reload_poll
let set = reload_set_new()
reload_set_cadence(mut set, 0u64) // scan every call; default is 500 ms
let slot = reload_watch(mut set, reg, model_id)

// per frame, instead of resource_poll:
let sent = reload_poll(mut set, mut reg, req, res, send_budget)
// draw with reload_current(set, slot)
// if reload_message(set, slot) != "" { display it }
```

## API

- RELOAD_NO_SLOT — slot answer of reload_watch when the resource id is unknown.
- ReloadWatch — one watched file: path, current, pending, hash, message.
- ReloadSet — the watched files plus the scan schedule: watches, last_scan_ns, next_slot, cadence_ns.
- reload_set_new() -> ReloadSet — an empty watch set with the default 500 ms cadence.
- reload_set_cadence(set, ns) — set the target delay between two checks of the same file, in nanoseconds (0 = one file per call).
- reload_watch(set, reg, id) -> u64 — opt a resource id file into hot reload; answers the slot or RELOAD_NO_SLOT.
- reload_current(set, slot) -> u64 — the resource id to draw (the old version until a swap).
- reload_pending(set, slot) -> u64 — the reload in flight, 0 when none.
- reload_message(set, slot) -> str — the last reload error message for the game to display ("" when none).
- reload_poll(set, reg, req, res, budget_bytes) -> u64 — per-frame poll: bounded scan, request, drive, swap or record error; needs { std.sys.Fs, GpuHost, std.sys.Clock }; answers the bytes sent, like resource_poll. The reload request keeps the quality `base_level` of the watched entry.
