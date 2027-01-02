# Residency — pure streaming decisions for streamed assets

Pure, deterministic residency core for streamed assets (roadmap point 14,
issue #3). Source: `sang/core/resources/residency.blood`, tests:
`sang/core/resources/residency_tests.blood` (no GPU, no file, no clock). The core only does integer arithmetic on values the caller declares,
so the same state always gives the same plan (same input, same bits).

## How it works

- The core value is a `Residency`; each managed item is a `ResidencyItem`
  (id, zone, ram, vram, cost, `state` of type `ResItemState` — Absent,
  Loading, Resident —, `pinned`, `warm_until`, `h`); zone priorities are
  `ResidencyZone` entries.
- `residency_new(ram_budget, vram_budget, hysteresis_ticks)` creates the
  core. Budgets are software byte counters: WebGPU exposes no memory budget,
  so resident + in-flight bytes are counted against them.
- `residency_declare(r, id, zone, ram, vram, cost)` declares a managed item
  (declare zones >= 1; zone 0 means no zone). `cost` is the refetch cost in
  bytes. `residency_zone_priority(r, zone, prio)` sets the zone priority
  (higher wins), like the streaming sources of Unreal World Partition.
- The current zone (`residency_set_zone`) is mandatory; the preload zone
  (`residency_set_preload`, the next zone) is best-effort with the leftover
  budget.
- `residency_plan(r)` computes and applies one plan and returns
  `ResidencyPlan { refused, wait_ticks, load, keep, cancel, free }`. After a
  non-refused plan, `ram_used <= ram_budget` and `vram_used <= vram_budget`
  hold.
- Pinned items (`residency_pin`) are never cancelled nor evicted. Refusals
  are typed: when the hard minimum (pinned + current zone, in every state)
  alone exceeds a budget the plan refuses definitively
  (`ResidencyRefusal.RamBudget` / `ResidencyRefusal.VramBudget`); when only
  warm items of the other zones push the sum over, the refusal is temporary
  (`ResidencyRefusal.WarmRam` / `ResidencyRefusal.WarmVram`) and `wait_ticks`
  gives the ticks after which the plan is guaranteed to proceed if the
  inputs do not change.
- Eviction follows GreedyDual-Size (Cao and Irani, "Cost-Aware WWW Proxy
  Caching Algorithms", USITS 1997): value `h = cost / size * 1024 + L` in
  fixed point, `L` a clock that increases at each eviction; the lowest `h`
  is evicted first, ties by zone priority then id. `residency_touch`
  refreshes `h` on a use.
- Hysteresis: a zone that stops being current or preload stays warm for
  `hysteresis_ticks` ticks; warm items are evicted last, their in-flight
  loads are not cancelled, and while warm they count in the strict minimum,
  so a player standing on a zone edge does not oscillate load/free. Once the
  player has stayed in the current zone for `hysteresis_ticks` ticks
  (`zone_since`), warm items of the other zones stop counting in the strict
  minimum and become evictable, so the current zone always finishes loading
  at the latest `hysteresis_ticks` ticks after entering it, even when
  preload changes keep re-warming another zone. The budget always wins over
  warmth.
- `residency_mark_loaded` and `residency_mark_failed` report the outcome of
  an in-flight load; `residency_resize` replaces declared sizes with measured
  payload bytes and adjusts the counters (checked sums: an overflowing
  resize returns false and changes nothing).
- Counter sums are checked (`rl_sum`): an overflowing budget arithmetic
  (two items of 2^63 bytes) is a typed refusal (`RamBudget`/`VramBudget`),
  never a trap; a refused plan still changes nothing but the tick.

## Retries (bounded, deterministic)

A failed load does not loop: `residency_mark_retry(r, id, failures)` releases
the reservation and makes the item loadable again only after a growing wait
in ticks (`retry_at = tick + failures`, never the clock). At
`RESIDENCY_MAX_ATTEMPTS` (3) failures the item is failed definitively
(`failed`): the plan never requests it again. `residency_forget` resets
`failures`, `retry_at` and `failed`, so `resource_release` on the registry
side restarts the lifecycle. Item fields: `failures`, `retry_at`, `failed`.
On the registry side, `resource_failed_final(reg, id)` exposes the definitive
failure so the application can display the error to the player, together
with the reason kept in `resource_error`; `resource_release` resets and
restarts the lifecycle.

## Registry wiring

The registry (`sang/core/resources/resources.blood`) applies the plans:

- `resource_request_zone(reg, core, path, zone, ram, vram, cost)` declares a managed entry in `RES_PENDING` (new state constant in `sang.render`) and the item in the core; `resource_poll_resident(reg, core, req, res, budget)` runs one plan per call and applies it, and `resource_release(reg, id)` frees an entry (managed entries return to `RES_PENDING` for revival).
- `residency_forget(r, id)` drops any reservation of an item; the registry sync uses it for released and pending entries.
- Registry fields: `last_refusal` (0 none, 1 RAM, 2 VRAM, 3 temporary warm RAM wait, 4 temporary warm VRAM wait), `last_refusal_wait` (ticks after which a temporary refusal is guaranteed to clear if the inputs do not change), `quality_max` (maximum base_level the automatic quality policy may reach, 0 disables it), `quality_margin` (headroom in bytes kept before the policy raises an entry back) and `next_generation` on `ResourceRegistry`; `zone`, `payload_bytes`, `bytes_synced`, `geom_bytes`, `chain_by_level`, `base_level` and `generation` on `ResourceEntry`.
- Quality levels: `resource_request_level(reg, req, path, base_level)` requests a load at a quality level (0 = full quality; `resource_request` delegates at level 0); the level is kept on `ResourceEntry.base_level` and every later emission (plan loads, retries, hot reload) stamps it on the `ResourceRequest`.
- Automatic quality policy (off by default): when `quality_max` is above 0, `resource_poll_resident` runs the policy before its single plan. While the hard VRAM minimum (pinned + current zone, the set the core step 1 counts) exceeds the budget it lowers one mandatory entry per iteration (largest VRAM, ties by lowest id, up to `quality_max`, bounded 64 iterations per poll) instead of letting the plan refuse; it then raises at most one entry back per poll, only when the projected hard minimum keeps `quality_margin` bytes of headroom. Projections (review B4) keep the geometry bytes (`geom_bytes`) and move only the texture chain, at its exact measured per-level size (`chain_by_level`, measured at accept from the loader source dimensions; quarter/times-4 heuristic before the first accept); an entry whose projected gain is null is never re-leveled, and when even the smallest reachable size of every mandatory entry exceeds the budget the downgrade loop is skipped and the plan shows the definitive refusal immediately. The measured payload replaces the projection on accept; a quality change re-loads the entry, unavailable until the new load activates. A budget still too tight at the cap keeps the definitive refusal (`last_refusal` 2, wait 0). A visible (ACTIVE) entry is never re-leveled (review B3): its level and GPU id stay frozen while displayed and an over-tight budget shows the definitive readable refusal while the old model stays displayed — the registry has no deferred-swap watch (unlike hot reload), so freezing is the minimal safe policy.
- Generations: each request emission stamps the next `generation` (counter `next_generation` on `ResourceRegistry`, wrapping without a trap) on the `ResourceEntry` and on the `ResourceRequest`; the worker echoes it in the `ResourceResult`. `resource_accept` drops a result whose `generation` is not the current one of the entry, so a late result of a superseded emission (an id cancelled then requested again) never serves stale content. `resource_test_inject` stamps hand-built results (generation 0) with the current generation of the entry; any other generation is verified like a real worker result.
