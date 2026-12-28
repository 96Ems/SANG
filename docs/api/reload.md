# Hot reload — development-time reloading of models and textures

Opt-in hot reload on top of the resource registry (resources.blood) and its
single worker. Source: sang/reload.blood, tests: sang/reload_tests.blood.
A game that never calls reload_poll pays nothing: a shipped game keeps
calling resource_poll and no file is ever opened for watching.

## How it works

- reload_watch(set, reg, id) opts the file behind a resource id into hot
  reload and answers a watch slot (RELOAD_NO_SLOT when the id is unknown;
  watching the same path twice answers the existing slot).
- Each reload_poll(set, reg, req, res, budget) fingerprints every watched
  file (length plus FNV-1a of the first and last 4 KiB, read through
  std.sys.Fs) and, when the fingerprint changes, requests a reload through
  the same request channel and single worker as any resource.
- The reload streams through the same per-frame send budget as
  resource_poll, so there is no frame spike. The old version stays active
  until the new one is Active; then the old GPU model and textures are
  freed (gpu_free_model / gpu_free_texture), the old entry is released and
  its CPU payload dropped, and the watch swaps to the new id.
- An invalid file leaves the old version active and records the error
  message (reload_message) for the game to display; the failed entry is
  released. Saving a valid file again triggers a new reload on the next
  fingerprint change and clears the message.
- reload_current(set, slot) is the resource id the game should draw;
  reload_pending(set, slot) is the reload in flight (0 when none).

## Example

```blood
// dev build only: watch an active resource, then poll with reload_poll
let set = reload_set_new()
let slot = reload_watch(mut set, reg, model_id)

// per frame, instead of resource_poll:
let sent = reload_poll(mut set, mut reg, req, res, send_budget)
// draw with reload_current(set, slot)
// if reload_message(set, slot) != "" { display it }
```

## API

- RELOAD_NO_SLOT — slot answer of reload_watch when the resource id is unknown.
- ReloadWatch — one watched file: path, current, pending, len, head, tail, message.
- ReloadSet — the watched files of a game (watches); empty by default, no cost.
- reload_set_new() -> ReloadSet — an empty watch set.
- reload_watch(set, reg, id) -> u64 — opt a resource id file into hot reload; answers the slot or RELOAD_NO_SLOT.
- reload_current(set, slot) -> u64 — the resource id to draw (the old version until a swap).
- reload_pending(set, slot) -> u64 — the reload in flight, 0 when none.
- reload_message(set, slot) -> str — the last reload error message for the game to display ("" when none).
- reload_poll(set, reg, req, res, budget_bytes) -> u64 — per-frame poll: fingerprint, request, drive, swap or record error; needs { std.sys.Fs, GpuHost }; answers the bytes sent, like resource_poll.
