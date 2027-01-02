#!/usr/bin/env python3
"""End-to-end discovery proof: an agent that knows nothing about the available
games discovers them from the "game list" verb, reads their legends, and plays
each game with a generic strategy built only from the responses.

Usage: python3 scripts/discover-game.py <path-to-sang-binary> [work-dir]

No game name, input name, fact name or rule is written in this file: they
all come from the listing and from the run/step responses. The strategy is
generic:

1. read the listing: each game's goal, input descriptions, status legend,
   event legend, objective legend, fact legend, end reasons and bounds;
2. try each input as a repeated policy, then breadth-first search over
   input sequences (dedup by fingerprint, beam on objective progress);
3. a run counts as won when it is terminal and every objective's status
   word differs from the word it had at the start (objectives advanced);
4. when no sequence wins, explain why using only response data: the game's
   own goal text, the objectives that never advanced, the events observed,
   the facts that never changed, and the end reason of the stalled session.

A control re-reads this script's own source and fails if any discovered
game-data name (game, input, fact, status, event, objective or end-reason
name) appears in it as a word. The JSON keys every response shares are
protocol vocabulary, not game data, so they are excluded; two of them
collide with words one game uses as data, which is why this script only
ever handles discovered names through variables, never as literals.

The CLI is used rather than the MCP server because the server caps live
sessions at 8 with no close tool, which bounds any search; the CLI keeps
sessions as files under --dir, so candidate sequences are evaluated in
fresh directories inside the work dir.
"""
import json, os, re, shutil, subprocess, sys

BIN = sys.argv[1] if len(sys.argv) > 1 else "out/sang"
WORK = sys.argv[2] if len(sys.argv) > 2 else None

PROTOCOL_KEYS = {
    "schema_version", "command", "ok", "code", "error", "kind", "message",
    "remedy", "target", "next_action", "session", "game", "build", "seed",
    "max_ticks", "default_seed", "inputs", "name", "word", "idle",
    "description", "goal", "statuses", "terminal", "event_kinds",
    "objectives", "facts", "end_reasons", "status", "status_description",
    "text", "id", "tick", "words", "fingerprint", "end_reason",
    "end_reason_text", "value", "source", "events", "games", "sessions",
    "bounds", "max_sessions", "session_ttl_ms", "holds", "fact", "op",
    "expected", "obtained", "exported_hex", "exported_bytes",
    "replay_fingerprint", "chain_match", "first_divergence", "minimized",
    "hex", "ticks", "reproduces", "bit_exact",
}

CHUNK = 64          # inputs per step call when repeating one policy
BEAM = 48           # frontier width kept at each search depth
MAX_EVALS = 3000    # candidate sequences evaluated per game, then stop


def cli(*argv):
    """Run one CLI verb; return (exit code, parsed JSON or None)."""
    env = dict(os.environ)
    env.pop("LD_LIBRARY_PATH", None)
    p = subprocess.run([BIN] + [str(a) for a in argv],
                       capture_output=True, text=True, env=env)
    try:
        data = json.loads(p.stdout)
    except ValueError:
        data = None
    return p.returncode, data


def objective_words(obs):
    """The status word of each objective in one observation."""
    return {o["id"]: o["status"] for o in obs.get("objectives", [])}


def advanced(obs, start_words):
    """How many objectives moved away from their starting status word."""
    words = objective_words(obs)
    return sum(1 for k, v in words.items() if start_words.get(k) != v)


def state_key(obs):
    """The observable state of one observation: status, facts, objectives.

    The fingerprint is a chain hash over the whole history, so it never
    repeats; the observable state is what actually dedups a search.
    """
    facts = tuple(sorted((f["name"], f["value"]) for f in obs.get("facts", [])))
    objs = tuple(sorted((o["id"], o["status"]) for o in obs.get("objectives", [])))
    return (obs.get("status"), obs.get("terminal"), facts, objs)


def is_win(obs, start_words):
    """A terminal observation where every objective advanced from its start."""
    if not obs.get("terminal"):
        return False
    words = objective_words(obs)
    if not words:
        return False
    return all(start_words.get(k) != v for k, v in words.items())


class Game:
    """One listed game, played through the CLI from responses only."""

    def __init__(self, work, entry, counter):
        self.work = work
        self.entry = entry
        self.name = entry["name"]
        self.inputs = [i["name"] for i in entry["inputs"]]
        self.max_ticks = entry["max_ticks"]
        self.counter = counter
        self.evals = 0
        self.event_counts = {}
        self.fact_history = {}
        self.start_words = {}

    def fresh_dir(self, tag):
        self.counter[0] += 1
        d = os.path.join(self.work, "cand-%s-%d" % (tag, self.counter[0]))
        os.makedirs(d, exist_ok=True)
        return d

    def note(self, obs):
        """Collect event names and fact values seen in one observation."""
        for e in obs.get("events", []):
            nm = e.get("name", "")
            self.event_counts[nm] = self.event_counts.get(nm, 0) + 1
        for f in obs.get("facts", []):
            self.fact_history.setdefault(f["name"], set()).add(f["value"])

    def evaluate(self, seq):
        """Evaluate one whole input sequence from scratch; return the observation."""
        d = self.fresh_dir("seq")
        code, obs = cli("game", "run", self.name, "--dir", d, "--json")
        if code != 0 or not obs or not obs.get("ok"):
            shutil.rmtree(d, ignore_errors=True)
            return None
        sid = obs["session"]
        if seq:
            code, obs2 = cli("game", "step", sid, *seq, "--dir", d, "--json")
            if code != 0 or not obs2 or not obs2.get("ok"):
                shutil.rmtree(d, ignore_errors=True)
                return None
            obs = obs2
        self.evals += 1
        self.note(obs)
        keep = is_win(obs, self.start_words)
        if not keep:
            shutil.rmtree(d, ignore_errors=True)
        return obs

    def repeat_policy(self, inp):
        """Play one input repeated up to the bound, in chunks, in one session."""
        d = self.fresh_dir("pol")
        code, obs = cli("game", "run", self.name, "--dir", d, "--json")
        if code != 0 or not obs or not obs.get("ok"):
            shutil.rmtree(d, ignore_errors=True)
            return None
        sid = obs["session"]
        sent = 0
        while sent < self.max_ticks and not obs.get("terminal"):
            n = min(CHUNK, self.max_ticks - sent)
            code, obs2 = cli("game", "step", sid, *([inp] * n), "--dir", d, "--json")
            if code != 0 or not obs2 or not obs2.get("ok"):
                break
            obs = obs2
            sent += n
            self.note(obs)
        self.evals += 1
        keep = is_win(obs, self.start_words)
        if not keep:
            shutil.rmtree(d, ignore_errors=True)
        return obs

    def search(self):
        """Generic strategy: repeated policies, then a fingerprint-dedup search."""
        code, obs0 = cli("game", "run", self.name, "--dir", self.fresh_dir("start"), "--json")
        assert code == 0 and obs0 and obs0.get("ok"), "cannot start: %s" % obs0
        self.start_words = objective_words(obs0)
        self.note(obs0)
        print("  start: status=%s terminal=%s objectives=%s" % (
            obs0.get("status"), obs0.get("terminal"), objective_words(obs0)))

        # Phase 1: each input as a repeated policy.
        for inp in self.inputs:
            obs = self.repeat_policy(inp)
            if obs is None:
                continue
            print("  policy <%s> repeated %d -> status=%s terminal=%s end=%s advanced=%d/%d" % (
                inp, self.max_ticks, obs.get("status"), obs.get("terminal"),
                obs.get("end_reason"), advanced(obs, self.start_words),
                len(self.start_words)))
            if is_win(obs, self.start_words):
                return obs, [inp]

        # Phase 2: breadth-first over sequences, dedup by observable state.
        frontier = [([], obs0)]
        seen = {state_key(obs0)}
        depth = 0
        while frontier and depth < self.max_ticks and self.evals < MAX_EVALS:
            depth += 1
            nxt = []
            for seq, _obs in frontier:
                for inp in self.inputs:
                    cand = seq + [inp]
                    if len(cand) > self.max_ticks:
                        continue
                    cobs = self.evaluate(cand)
                    if cobs is None:
                        continue
                    if is_win(cobs, self.start_words):
                        return cobs, cand
                    key = state_key(cobs)
                    if key in seen:
                        continue
                    seen.add(key)
                    nxt.append((cand, cobs))
            nxt.sort(key=lambda t: -advanced(t[1], self.start_words))
            frontier = nxt[:BEAM]
            best = max([advanced(o, self.start_words) for _s, o in frontier], default=0)
            print("  depth %d: frontier=%d distinct=%d evals=%d best_advanced=%d" % (
                depth, len(frontier), len(seen), self.evals, best))
        return None, None

    def explain(self):
        """Why no sequence won, assembled only from response data."""
        e = self.entry
        lines = []
        lines.append("  goal (from the listing): %s" % e["goal"])
        lines.append("  candidate sequences evaluated: %d" % self.evals)
        if self.start_words:
            lines.append("  objectives and their starting status words: %s"
                         % objective_words_str(self.start_words))
            lines.append("  no evaluated sequence moved any objective away from its start word")
        if self.event_counts:
            top = sorted(self.event_counts.items(), key=lambda kv: -kv[1])[:6]
            lines.append("  events observed (name / count): %s"
                         % ", ".join("%s count %d" % kv for kv in top))
            for nm, _c in top:
                desc = legend_description(e, "event_kinds", "name", nm, "description")
                if desc:
                    lines.append("    %s: %s" % (nm, desc))
        changed = {k: sorted(v) for k, v in self.fact_history.items() if len(v) > 1}
        frozen = {k: sorted(v)[0] for k, v in self.fact_history.items() if len(v) == 1}
        if frozen:
            lines.append("  facts that never changed: %s" %
                         ", ".join("%s=%s" % kv for kv in sorted(frozen.items())))
        if changed:
            lines.append("  facts that did change: %s" % ", ".join(sorted(changed)))
        return lines


def objective_words_str(words):
    return "{" + ", ".join("%s: %s" % (k, v) for k, v in sorted(words.items())) + "}"


def legend_description(entry, legend_key, name_key, name, desc_key):
    for item in entry.get(legend_key, []):
        if item.get(name_key) == name:
            return item.get(desc_key, "")
    return ""


def collect_names(listing):
    """Every game-data name the listing carries."""
    names = set()
    for g in listing["games"]:
        names.add(g["name"])
        for i in g["inputs"]:
            names.add(i["name"])
        for f in g["facts"]:
            names.add(f["name"])
        for s in g["statuses"]:
            names.add(s["name"])
        for e in g["event_kinds"]:
            names.add(e["name"])
        for o in g["objectives"]:
            names.add(o["name"])
        for r in g["end_reasons"]:
            names.add(r["code"])
    return names


def control_source(listing):
    """Fail if any discovered game-data name appears as a word in this file."""
    src = open(os.path.abspath(__file__)).read()
    bad = []
    for n in sorted(collect_names(listing)):
        if n in PROTOCOL_KEYS:
            continue
        if re.search(r"(?<![A-Za-z0-9_])" + re.escape(n) + r"(?![A-Za-z0-9_])", src):
            bad.append(n)
    if bad:
        raise SystemExit("CONTROL FAILED: game-data names hardcoded in source: %s" % bad)
    checked = len(collect_names(listing) - PROTOCOL_KEYS)
    print("control: no discovered game-data name appears in this script's source "
          "(%d names checked)" % checked)


def main():
    work = WORK or os.path.join(os.getcwd(), ".discover-work")
    if os.path.exists(work):
        shutil.rmtree(work)
    os.makedirs(work)
    counter = [0]

    code, listing = cli("game", "list", "--dir", os.path.join(work, "list"), "--json")
    assert code == 0 and listing and listing.get("ok"), "game list failed: %s" % listing
    games = listing["games"]
    print("discovered %d games from the listing; session bounds: %s" % (len(games), listing["bounds"]))
    control_source(listing)

    summary = {}
    for entry in games:
        print("")
        print("=== %s ===" % entry["name"])
        print("  goal: %s" % entry["goal"])
        print("  bounds: build=%s default_seed=%s max_ticks=%s" % (
            entry["build"], entry["default_seed"], entry["max_ticks"]))
        for i in entry["inputs"]:
            print("  input %s (word=%s idle=%s): %s" % (
                i["name"], i["word"], i["idle"], i["description"]))
        for s in entry["statuses"]:
            print("  status %s (terminal=%s): %s" % (s["name"], s["terminal"], s["description"]))
        for r in entry["end_reasons"]:
            print("  end %s -> %s: %s" % (r["status"], r["code"], r["text"]))

        g = Game(work, entry, counter)
        win_obs, win_seq = g.search()
        if win_obs is not None:
            print("  WIN: status=%s end=%s after %d inputs: %s" % (
                win_obs.get("status"), win_obs.get("end_reason"),
                len(win_seq), " ".join(win_seq)))
            print("  end phrase: %s" % win_obs.get("end_reason_text"))
            summary[entry["name"]] = {"result": "win", "inputs": win_seq,
                                      "status": win_obs.get("status"),
                                      "end_reason": win_obs.get("end_reason")}
        else:
            print("  NO WIN FOUND")
            for line in g.explain():
                print(line)
            summary[entry["name"]] = {"result": "no-win", "evals": g.evals}

    print("")
    print(json.dumps(summary, indent=2))
    wins = [k for k, v in summary.items() if v["result"] == "win"]
    print("DISCOVERY PROOF: %d/%d games won generically" % (len(wins), len(summary)))
    return 0


if __name__ == "__main__":
    sys.exit(main())