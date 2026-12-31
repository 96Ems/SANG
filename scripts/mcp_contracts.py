#!/usr/bin/env python3
"""mcp_contracts - first-run and output-contract checks for the sang-mcp server.

Drives the real binaries over newline-delimited JSON-RPC on stdio:

1. First run: export examples/street with the sang CLI into an empty directory,
   then read -> check -> propose -> diff preview -> apply on that copy, checking
   that the original stays untouched until an explicit confirmed apply.
2. Invalid examples: every examples/scenes/broken scene must return its expected
   business rule through scene.check, never a path error. The corpus refers to
   assets with parent segments, which MCP refuses by design; the test copies each
   scene into a fresh root and drops those segments (the same rewrite the scene
   export performs), and a negative control checks that the original paths are
   still refused.
3. Output contract: tools/list must match docs/api/schemas/mcp-tools-v1.json, and
   every real tool result (success and error) must validate against the
   outputSchema announced by tools/list.

Standard library only. Works on Linux and Windows. No GPU. Scratch files go
under --work (default out/mcp-contracts), never a fixed system path.
"""
import argparse
import hashlib
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MARKER = ".mcp-contracts-run"
SNAPSHOT = Path("docs/api/schemas/mcp-tools-v1.json")
LEGACY = "2025-11-25"
MODERN = "2026-07-28"
SCHEMA_DIALECT = "https://json-schema.org/draft/2020-12/schema"
EXPECTED_TOOLS = ["scene.read", "scene.check", "scene.propose", "scene.apply"]
REQUEST_TIMEOUT = 60  # seconds per response; a hung server fails the run instead of stalling CI


class ContractError(AssertionError):
    pass


def check(cond, message):
    if not cond:
        raise ContractError(message)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def tree_digest(root):
    """Digest of every file except the sidecar lock that sang-mcp leaves beside a scene.

    The lock file is the one side effect the docs allow (docs/api/mcp.md, roots and
    security limits); scene bytes are compared separately everywhere it matters.
    """
    out = {}
    for dp, dns, fns in os.walk(root):
        dns.sort()
        for name in sorted(fns):
            if "sang-mcp.lock" in name:
                continue
            p = Path(dp) / name
            out[str(p.relative_to(root))] = sha256_file(p)
    return out


# ---------------------------------------------------------------- JSON Schema subset

SUPPORTED = {"$schema", "title", "description", "type", "properties", "required",
             "additionalProperties", "items", "minItems", "maxItems", "enum", "const",
             "pattern", "minimum", "oneOf"}


def is_type(value, name):
    if name == "object":
        return isinstance(value, dict)
    if name == "array":
        return isinstance(value, list)
    if name == "string":
        return isinstance(value, str)
    if name == "boolean":
        return isinstance(value, bool)
    if name == "integer":
        return isinstance(value, int) and not isinstance(value, bool)
    if name == "number":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if name == "null":
        return value is None
    raise ContractError("unsupported type " + name)


def validate(value, schema, where="$"):
    """Return a list of violations. Raises on any keyword outside SUPPORTED."""
    unknown = set(schema) - SUPPORTED
    check(not unknown, "%s: unsupported schema keyword(s) %s" % (where, sorted(unknown)))
    errors = []
    if "oneOf" in schema:
        matches = [b for b in schema["oneOf"] if not validate(value, b, where)]
        if len(matches) != 1:
            errors.append("%s: matches %d oneOf branches, expected exactly 1" % (where, len(matches)))
    if "type" in schema and not is_type(value, schema["type"]):
        return errors + ["%s: expected %s" % (where, schema["type"])]
    if "const" in schema and value != schema["const"]:
        errors.append("%s: expected constant %r" % (where, schema["const"]))
    if "enum" in schema and value not in schema["enum"]:
        errors.append("%s: not one of %r" % (where, schema["enum"]))
    if isinstance(value, str) and "pattern" in schema and not re.search(schema["pattern"], value):
        errors.append("%s: does not match %s" % (where, schema["pattern"]))
    if is_type(value, "number") and "minimum" in schema and value < schema["minimum"]:
        errors.append("%s: below minimum %r" % (where, schema["minimum"]))
    if isinstance(value, dict):
        props = schema.get("properties", {})
        for key in schema.get("required", []):
            if key not in value:
                errors.append("%s: missing required '%s'" % (where, key))
        for key, item in value.items():
            if key in props:
                errors += validate(item, props[key], "%s.%s" % (where, key))
            elif schema.get("additionalProperties", True) is False:
                errors.append("%s: unexpected '%s'" % (where, key))
    if isinstance(value, list):
        if "minItems" in schema and len(value) < schema["minItems"]:
            errors.append("%s: fewer than %d items" % (where, schema["minItems"]))
        if "maxItems" in schema and len(value) > schema["maxItems"]:
            errors.append("%s: more than %d items" % (where, schema["maxItems"]))
        if "items" in schema:
            for i, item in enumerate(value):
                errors += validate(item, schema["items"], "%s[%d]" % (where, i))
    return errors


# ---------------------------------------------------------------- stdio client

class McpClient:
    def __init__(self, exe, root, cwd):
        env = dict(os.environ)
        env.pop("LD_LIBRARY_PATH", None)
        self.proc = subprocess.Popen([str(exe), "--root", str(root)], cwd=str(cwd), env=env,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE)
        self.next_id = 1
        self.modern = False
        # A reader thread keeps the timeout portable: select() does not poll pipes on Windows.
        self.lines = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        for line in iter(self.proc.stdout.readline, b""):
            self.lines.put(line)
        self.lines.put(None)

    def _params(self, params):
        params = dict(params or {})
        if self.modern:
            params["_meta"] = {
                "io.modelcontextprotocol/protocolVersion": MODERN,
                "io.modelcontextprotocol/clientCapabilities": {},
            }
        return params

    def _send(self, message):
        self.proc.stdin.write((json.dumps(message) + "\n").encode("utf-8"))
        self.proc.stdin.flush()

    def request(self, method, params=None):
        msg_id = self.next_id
        self.next_id += 1
        self._send({"jsonrpc": "2.0", "id": msg_id, "method": method, "params": self._params(params)})
        try:
            line = self.lines.get(timeout=REQUEST_TIMEOUT)
        except queue.Empty:
            self.proc.kill()
            raise ContractError("no response to %s within %ds" % (method, REQUEST_TIMEOUT))
        if line is None:
            raise ContractError("no response to %s; stderr: %s" % (method, self._stderr()))
        text = line.decode("utf-8")
        check(text.endswith("\n") and "\r" not in text, "response is not one LF-terminated line")
        env = json.loads(text)
        check(isinstance(env, dict) and env.get("jsonrpc") == "2.0" and env.get("id") == msg_id,
              "bad envelope for %s: %s" % (method, text[:200]))
        check(("result" in env) != ("error" in env), "envelope must carry exactly one of result/error")
        return env

    def notify(self, method):
        self._send({"jsonrpc": "2.0", "method": method})

    def initialize_legacy(self):
        self.modern = False
        env = self.request("initialize", {
            "protocolVersion": LEGACY,
            "capabilities": {},
            "clientInfo": {"name": "mcp-contracts", "version": "0"},
        })
        check("result" in env and env["result"]["protocolVersion"] == LEGACY, "legacy initialize failed")
        self.notify("notifications/initialized")
        return env["result"]

    def call(self, name, arguments):
        env = self.request("tools/call", {"name": name, "arguments": arguments})
        if "result" in env:
            data, _ = tool_result(env, name)
            SAMPLES.append((name, data))
        return env

    def close(self):
        self.proc.stdin.close()
        code = self.proc.wait(timeout=REQUEST_TIMEOUT)
        err = self._stderr()
        check(code == 0, "sang-mcp exited with %d on clean EOF: %s" % (code, err))
        check(err == "", "sang-mcp wrote to stderr during a clean run: %s" % err)

    def _stderr(self):
        try:
            return self.proc.stderr.read().decode("utf-8", "replace")
        except Exception:
            return ""


def tool_result(env, where):
    check("result" in env, "%s: expected a result, got %s" % (where, env.get("error")))
    result = env["result"]
    check(isinstance(result.get("structuredContent"), dict), "%s: no structuredContent" % where)
    text = result["content"][0]["text"]
    check(json.loads(text) == result["structuredContent"], "%s: content text != structuredContent" % where)
    return result["structuredContent"], result.get("isError", False)


def tool_ok(env, where):
    data, is_error = tool_result(env, where)
    check(not is_error and "error" not in data, "%s: expected success, got %s" % (where, json.dumps(data)[:300]))
    return data


def tool_err(env, where, kind):
    data, is_error = tool_result(env, where)
    check(is_error is True, "%s: expected isError true" % where)
    check(data.get("schema_version") == 1, "%s: error lacks schema_version 1" % where)
    check(data["error"]["kind"] == kind, "%s: expected kind %s, got %s" % (where, kind, data["error"]["kind"]))
    return data


# ---------------------------------------------------------------- output contract recorder

SAMPLES = []  # (tool name, structured payload) for every real tool result


# ---------------------------------------------------------------- scenarios

def run_first_run(sang, sang_mcp, export_dir, first_block):
    print("first run: export examples/street, then stdio read -> check -> propose -> apply")
    out = subprocess.run([str(sang), "scene", "export", "examples/street/street.scene",
                          str(export_dir), "--json"], cwd=str(REPO), capture_output=True, text=True,
                         env=_env())
    check(out.returncode == 0, "scene export failed (%d): %s %s" % (out.returncode, out.stdout, out.stderr))
    exported = json.loads(out.stdout)
    check(exported["ok"] is True and exported["code"] == 0, "export JSON not ok")
    models_dir = export_dir / "models"
    licences = export_dir / "licenses"
    check(len(exported["models"]) == len(list(models_dir.iterdir())) > 0, "exported model count mismatch")
    check(licences.is_dir() and any(licences.iterdir()), "exported licence files are missing")
    scene = export_dir / "scene.scene"
    before = tree_digest(export_dir)

    client = McpClient(sang_mcp, export_dir, REPO)
    init = client.initialize_legacy()
    check(init["serverInfo"]["name"] == "sang-mcp", "unexpected serverInfo")

    # Read: raw bytes unchanged, base_hash is the SHA-256 of the file on disk.
    read = client.call("scene.read", {"path": "scene.scene"})
    rd = tool_ok(read, "scene.read")
    check(rd["base_hash"] == sha256_file(scene), "base_hash is not the SHA-256 of scene.scene")
    check(rd["command"] == "scene.read" and rd["schema_version"] == 1, "scene.read envelope")
    base = rd["base_hash"]

    # Check: zero errors on the exported street (asset paths now stay in the root).
    chk = client.call("scene.check", {"path": "scene.scene"})
    cd = tool_ok(chk, "scene.check")
    check(cd["ok"] is True and cd["scene_errors"] == 0 and cd["cine_errors"] == 0,
          "street check is not clean: %s" % json.dumps(cd)[:400])
    check(tree_digest(export_dir) == before, "read or check changed the export directory")

    # Propose: in memory only. Preview = semantic diff + counts; no pixels.
    op = [{"op": "move", "id": first_block, "dx": 0.5, "dy": 0.0, "dz": 0.0}]
    prop = client.call("scene.propose", {"path": "scene.scene", "base_hash": base, "operations": op})
    pd = tool_ok(prop, "scene.propose")
    check(pd["written"] is False and pd["valid"] is True and pd["changed"] is True, "propose flags")
    check(pd["diff"]["type"] == "sang-scene-operations-v1", "preview diff type")
    check(tree_digest(export_dir) == before, "propose wrote to the export directory")
    print("  preview: diff %s, blocks %d -> %d, candidate %s" % (
        pd["diff"]["type"], pd["diff"]["before"]["blocks"], pd["diff"]["after"]["blocks"], pd["candidate_hash"][:12]))

    pid = pd["proposal_id"]
    cand_hash = pd["candidate_hash"]
    cand_text = pd["candidate"]

    # Apply refused without confirmation, and an unknown proposal id is refused too.
    base_args = {"path": "scene.scene", "proposal_id": pid, "base_hash": base, "operations": op}
    tool_err(client.call("scene.apply", dict(base_args, confirm=False)), "apply without confirm",
             "confirmation_required")
    check(tree_digest(export_dir) == before, "refused apply changed the export directory")
    tool_err(client.call("scene.apply", dict(base_args, proposal_id="0" * 64, confirm=True)),
             "apply with a foreign proposal id", "proposal_mismatch")
    check(tree_digest(export_dir) == before, "proposal mismatch changed the export directory")

    # Confirmed apply writes exactly the candidate, atomically and verified.
    ap = client.call("scene.apply", dict(base_args, confirm=True))
    ad = tool_ok(ap, "scene.apply")
    check(ad["written"] is True and ad["verified"] is True, "apply did not write and verify")
    check(ad["candidate_hash"] == cand_hash == sha256_file(scene), "written bytes != candidate hash")
    check(scene.read_bytes().decode("utf-8") == cand_text, "file text != proposed candidate")
    after = tree_digest(export_dir)
    changed = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
    check(all(k == "scene.scene" or "sang-mcp.lock" in k for k in changed),
          "apply changed unexpected files: %s" % changed)

    # Re-read and re-check the result through MCP.
    rd2 = tool_ok(client.call("scene.read", {"path": "scene.scene"}), "scene.read after apply")
    check(rd2["base_hash"] == cand_hash, "read after apply does not show the candidate")
    cd2 = tool_ok(client.call("scene.check", {"path": "scene.scene"}), "scene.check after apply")
    check(cd2["ok"] is True, "applied scene is not valid")

    # Stale bases: a replay of the old proposal and a new propose on the old base.
    tool_err(client.call("scene.apply", dict(base_args, confirm=True)), "replay applied proposal", "stale_base")
    stale = tool_err(client.call("scene.propose", {"path": "scene.scene", "base_hash": base, "operations": op}),
                     "propose on a stale base", "stale_base")
    check(stale["error"]["remedy"], "stale_base has no remedy")
    check(sha256_file(scene) == cand_hash, "stale request changed the scene")

    # Negative tool errors keep the same envelope.
    tool_err(client.call("scene.read", {"path": "../escape.scene"}), "path traversal", "path_outside_root")
    tool_err(client.call("scene.read", {"path": "missing.scene"}), "missing file", "io")
    tool_err(client.call("scene.check", {"path": "missing.scene"}), "check missing file", "io")
    tool_err(client.call("scene.propose", {"path": "scene.scene", "base_hash": cand_hash,
                                           "operations": [{"op": "move", "id": "no_such_block",
                                                           "dx": 1.0, "dy": 0.0, "dz": 0.0}]}),
             "unknown block id", "edit_refused")

    # Protocol errors (invalid arguments, unknown tool) are JSON-RPC errors, not tool results.
    bad = client.call("scene.read", {})
    check("error" in bad and bad["error"]["code"] == -32602 and "result" not in bad, "missing path is not -32602")
    check("structuredContent" not in json.dumps(bad), "protocol error carries structuredContent")
    unknown = client.call("scene.delete", {"path": "scene.scene"})
    check(unknown["error"]["code"] == -32602, "unknown tool is not -32602")

    legacy_tools = client.request("tools/list")["result"]["tools"]
    client.close()
    print("  first run ok: 1 apply, refusals and stale replay checked")
    return legacy_tools


def run_modern_probe(sang_mcp, export_dir):
    client = McpClient(sang_mcp, export_dir, REPO)
    client.modern = True
    listed = client.request("tools/list")
    check("result" in listed and listed["result"]["resultType"] == "complete", "modern tools/list")
    tools_json = listed["result"]["tools"]
    tool_ok(client.call("scene.check", {"path": "scene.scene"}), "modern scene.check")
    client.close()
    print("  modern 2026-07-28 probe ok: tools/list and scene.check")
    return tools_json


def run_broken_corpus(sang_mcp, work):
    print("invalid examples: expected business rule through MCP, never a path error")
    corpus = REPO / "examples" / "scenes" / "broken"
    root = work / "broken-root"
    root.mkdir(parents=True)
    names = []
    for src in sorted(corpus.glob("*.scene")):
        text = src.read_bytes().decode("utf-8")
        for match in set(re.findall(r"\.\./\.\./\.\./([^\s\"]+)", text)):
            dst = root / match
            dst.parent.mkdir(parents=True, exist_ok=True)
            if (REPO / match).is_file():
                shutil.copyfile(REPO / match, dst)
        rewritten = text.replace("../../../", "")
        (root / src.name).write_bytes(rewritten.encode("utf-8"))
        names.append(src.name)
    check(len(names) == 21, "expected 21 broken scenes, found %d" % len(names))

    client = McpClient(sang_mcp, root, REPO)
    client.initialize_legacy()
    for name in names:
        first = (corpus / name).read_bytes().decode("utf-8").splitlines()[0]
        expected = re.search(r"expected: (\w+)", first).group(1)
        env = client.call("scene.check", {"path": name})
        data, is_error = tool_result(env, "scene.check " + name)
        check(not is_error and "error" not in data, "%s: path or read error: %s" % (name, json.dumps(data)[:200]))
        findings = data["scene_findings"] + data["cine_findings"]
        rules = {f["rule"] for f in findings}
        check(expected in rules, "%s: expected rule %s, got %s" % (name, expected, sorted(rules)))
        errors = data["scene_errors"] + data["cine_errors"]
        check(data["ok"] is (errors == 0), "%s: ok disagrees with the error count" % name)
        levels = sorted({f["level"] for f in findings if f["rule"] == expected})
        print("  %-26s %-24s %s" % (name, expected, "/".join(levels)))
    client.close()

    # Negative control: the original corpus paths are refused under the repo root.
    control = McpClient(sang_mcp, REPO, REPO)
    control.initialize_legacy()
    env = control.call("scene.check", {"path": "examples/scenes/broken/01_missing_model.scene"})
    tool_err(env, "control 01 original paths", "asset_path_outside_root")
    control.close()
    print("  negative control: original '../../../' paths still refused (asset_path_outside_root)")


def run_contract(tools_json, tools_legacy, update):
    print("output contract: outputSchema snapshot and validation of real results")
    for tool in tools_json:
        check(tool["name"] in EXPECTED_TOOLS, "unexpected tool %s" % tool["name"])
        schema = tool.get("outputSchema")
        check(isinstance(schema, dict), "%s has no outputSchema" % tool["name"])
        check(schema.get("$schema") == SCHEMA_DIALECT, "%s: outputSchema dialect" % tool["name"])
    check([t["name"] for t in tools_json] == EXPECTED_TOOLS, "tool order changed")
    check(tools_legacy == tools_json, "legacy and modern tools/list differ")

    snapshot_path = REPO / SNAPSHOT
    snapshot = {"schema_version": 1, "tools": tools_json}
    if update:
        snapshot_path.parent.mkdir(parents=True, exist_ok=True)
        with open(snapshot_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(snapshot, indent=2, ensure_ascii=False) + "\n")
        print("  snapshot written: %s" % SNAPSHOT)
    else:
        committed = json.loads(snapshot_path.read_bytes().decode("utf-8"))
        check(committed.get("schema_version") == 1, "snapshot schema_version")
        check(committed["tools"] == tools_json,
              "tools/list changed; if intended, rerun with --update-snapshot and review the diff")
        print("  tools/list matches %s" % SNAPSHOT)

    by_name = {t["name"]: t["outputSchema"] for t in tools_json}
    failures = []
    for name, data in SAMPLES:
        errs = validate(data, by_name[name], name)
        if errs:
            failures.append((name, errs))
    check(not failures, "result(s) violate outputSchema: %s" % failures)
    kinds = {}
    for name, data in SAMPLES:
        kinds.setdefault(name, set()).add("error" if "error" in data else "ok")
    for name in EXPECTED_TOOLS:
        check(kinds.get(name) == {"ok", "error"}, "%s: need both a success and an error sample" % name)
    print("  %d real tool results validated (success and error) for all 4 tools" % len(SAMPLES))


def first_instance_id(street_text):
    # First instance block of examples/street: a declaration that carries a position.
    found = re.search(r"^instance\s+(\w+)\s*\{", street_text, re.M)
    check(found is not None, "examples/street has no instance block to move")
    return found.group(1)


def _env():
    env = dict(os.environ)
    env.pop("LD_LIBRARY_PATH", None)
    return env


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--sang", required=True, help="built sang CLI (sang_cli.main)")
    ap.add_argument("--sang-mcp", required=True, help="built sang-mcp (sang_mcp.main)")
    ap.add_argument("--work", default=str(REPO / "out" / "mcp-contracts"))
    ap.add_argument("--update-snapshot", action="store_true", help="rewrite %s from tools/list" % SNAPSHOT)
    args = ap.parse_args()
    # Resolve here: a relative executable path is interpreted against the child's cwd.
    sang_exe = Path(args.sang).resolve()
    mcp_exe = Path(args.sang_mcp).resolve()

    work = Path(args.work).resolve()
    if work.exists():
        check((work / MARKER).is_file() or not any(work.iterdir()),
              "%s exists and is not a previous run of this script; choose another --work" % work)
        shutil.rmtree(work)
    work.mkdir(parents=True)
    (work / MARKER).write_text("written by scripts/mcp_contracts.py\n", encoding="utf-8")

    street = (REPO / "examples" / "street" / "street.scene").read_text(encoding="utf-8")
    export_dir = work / "street"
    first_block = first_instance_id(street)
    tools_legacy = run_first_run(sang_exe, mcp_exe, export_dir, first_block)
    tools_json = run_modern_probe(mcp_exe, export_dir)
    run_broken_corpus(mcp_exe, work)
    run_contract(tools_json, tools_legacy, args.update_snapshot)
    print("mcp_contracts: all checks passed")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except ContractError as exc:
        print("mcp_contracts: FAILED: %s" % exc, file=sys.stderr)
        sys.exit(1)
