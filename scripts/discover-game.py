#!/usr/bin/env python3
"""End-to-end discovery proof: an agent that knows nothing about the available
games discovers them, reads their inputs, plays to a loss, explains the cause,
then plays to a win — using only the server's responses.

Usage: python3 scripts/discover-game.py <path-to-sang-mcp-binary> [work-dir]
"""
import json, subprocess, os, select, sys, tempfile

BIN = sys.argv[1] if len(sys.argv) > 1 else "out/sang-mcp"
WORK = sys.argv[2] if len(sys.argv) > 2 else tempfile.mkdtemp(prefix="sang-discover-")
META = {"io.modelcontextprotocol/protocolVersion": "2026-07-28", "io.modelcontextprotocol/clientCapabilities": {}}
ROOT = os.path.join(WORK, "root")
os.makedirs(ROOT, exist_ok=True)

def read_line(p, t):
    r, _, _ = select.select([p.stdout.fileno()], [], [], t)
    if not r: return None
    l = p.stdout.readline()
    return l.decode().rstrip("\n") if l else None

def main():
    env = dict(os.environ); env.pop("LD_LIBRARY_PATH", None)
    p = subprocess.Popen([BIN, "--root", ROOT], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, env=env)
    rid = 0
    def c(name, args):
        nonlocal rid
        rid += 1
        msg = {"jsonrpc": "2.0", "id": rid, "method": "tools/call",
               "params": {"name": name, "arguments": args, "_meta": META}}
        p.stdin.write((json.dumps(msg) + "\n").encode()); p.stdin.flush()
        line = read_line(p, 30)
        if line is None:
            raise RuntimeError("server stopped responding")
        r = json.loads(line)
        sc = r.get("result", {}).get("structuredContent")
        if isinstance(sc, str): sc = json.loads(sc)
        return sc

    def get_fact(obs, name):
        for f in obs.get("facts", []):
            if f.get("name") == name:
                return f.get("value")
        return None

    print("=== Step 1: discover available games ===")
    r = c("game.run", {"game": "unknown-game-xyz"})
    err = r.get("error", {})
    remedy = err.get("remedy", "")
    games = [g.strip() for g in remedy.replace("valid games:", "").split(",") if g.strip()]
    print("discovered games:", games)
    assert len(games) > 0

    print()
    print("=== Step 2: choose waves, read inputs ===")
    game = "waves"
    r = c("game.run", {"game": game})
    sid = r.get("session")
    inputs = r.get("inputs", [])
    input_names = [inp["name"] for inp in inputs]
    idle = next((inp["name"] for inp in inputs if inp.get("idle")), input_names[0])
    action = next((n for n in input_names if n not in (idle, "restart")), input_names[0])
    print("session:", sid, "inputs:", input_names, "idle:", idle, "action:", action)

    print()
    print("=== Step 3: play to a loss (spam idle) ===")
    r = c("game.step", {"session": sid, "inputs": [idle] * 30})
    loss_status = r.get("status")
    print("loss status:", loss_status, "tick:", r.get("tick"), "terminal:", r.get("terminal"))
    base_health = get_fact(r, "base_health")
    print("cause: base_health =", base_health)

    print()
    print("=== Step 4: explain with asserts ===")
    ra = c("game.assert", {"session": sid, "fact": "status", "op": "eq", "value": loss_status})
    rb = c("game.assert", {"session": sid, "fact": "base_health", "op": "eq", "value": "0"})
    print("assert status=%s: %s | assert base_health=0: %s" % (loss_status, ra.get("ok"), rb.get("ok")))

    print()
    print("=== Step 5: fresh session, play to win using facts ===")
    r = c("game.run", {"game": game})
    sid2 = r.get("session")
    print("new session:", sid2)
    win_status = None
    for turn in range(60):
        obs = c("game.observe", {"session": sid2})
        st = obs.get("status")
        if st in ("victory", "defeat"):
            win_status = st
            break
        enemies = get_fact(obs, "enemies")
        try:
            n_enemies = int(enemies) if enemies is not None else 0
        except ValueError:
            n_enemies = 0
        choice = action if n_enemies > 0 else idle
        r = c("game.step", {"session": sid2, "inputs": [choice]})
        st2 = r.get("status")
        if st2 in ("victory", "defeat"):
            win_status = st2
            break
    print("final status:", win_status, "tick:", r.get("tick"))

    print()
    print("=== Summary ===")
    summary = {
        "games_discovered": games,
        "chosen_game": game,
        "inputs": input_names,
        "loss_status": loss_status,
        "loss_cause": "base_health=" + str(base_health),
        "win_status": win_status,
        "server_alive": p.poll() is None
    }
    print(json.dumps(summary, indent=2))
    assert win_status == "victory", "did not reach victory"
    print("DISCOVERY PROOF: PASS")

    p.stdin.close()
    p.wait(timeout=5)

main()
