#!/usr/bin/env python3
"""mcp_contracts - first-run, output-contract and preview checks for sang-mcp.

Drives the real binaries over newline-delimited JSON-RPC on stdio:

1. First run: export examples/street with the sang CLI into an empty directory,
   then read -> check -> propose -> preview -> apply on that copy. The original
   scene must stay byte-identical until a confirmed apply.
2. Preview (sang scene render): the candidate is written into an isolated copy and
   rendered next to the original. It runs when a wgpu adapter exists (hardware or
   software) and is reported as NOT RUN otherwise. --render require makes it
   mandatory.
3. Invalid examples: every examples/scenes/broken scene must return its expected
   business rule through scene.check, never a path error. Scenes that refer to
   assets with parent segments are checked from copies with those segments
   removed (the same kind of rewrite the scene export makes); the original paths
   must still be refused under the repository root.
4. Output contract: tools/list must match docs/api/schemas/mcp-tools-v1.json,
   the root of every outputSchema must be type object, every real result (success
   and error) must validate with no undeclared property, and permanent negative
   cases must keep failing.

Standard library only. Scratch files go under --work (default out/mcp-contracts).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import queue
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MARKER = ".mcp-contracts-run"
SNAPSHOT = Path("docs/api/schemas/mcp-tools-v1.json")
LEGACY = "2025-11-25"
MODERN = "2026-07-28"
SCHEMA_DIALECT = "https://json-schema.org/draft/2020-12/schema"
EXPECTED_TOOLS = ["scene.read", "scene.check", "scene.propose", "scene.apply"]
REQUEST_TIMEOUT = 60  # seconds per response; a hung server fails the run instead of stalling CI
NO_ADAPTER = ("headless window refused", "GPU attach refused")
RENDER_SIZE = (640, 360)
BROKEN_WITH_PARENT_PATHS = 11  # examples/scenes/broken files with ../../../ asset paths
SAMPLES = []  # (tool name, structured payload) for every real tool result


class ContractError(AssertionError):
    pass


def check(cond, message):
    if not cond:
        raise ContractError(message)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def tree_digest(root):
    """Digest of every file except the sidecar lock sang-mcp leaves beside a scene
    (docs/api/mcp.md, roots and security limits)."""
    out = {}
    for dp, dns, fns in os.walk(root):
        dns.sort()
        for name in sorted(fns):
            if "sang-mcp.lock" in name:
                continue
            p = Path(dp) / name
            out[str(p.relative_to(root))] = sha256_file(p)
    return out


def _env():
    env = dict(os.environ)
    env.pop("LD_LIBRARY_PATH", None)
    return env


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


def validate(value, schema, where="$", strict=False):
    """Return a list of violations. strict also rejects properties the schema does
    not declare; the published schemas stay open, the test does not."""
    unknown = set(schema) - SUPPORTED
    check(not unknown, "%s: unsupported schema keyword(s) %s" % (where, sorted(unknown)))
    errors = []
    if "oneOf" in schema:
        results = [validate(value, b, where, strict) for b in schema["oneOf"]]
        matches = [r for r in results if not r]
        if len(matches) != 1:
            causes = "; ".join("branch %d: %s" % (i, r[0]) for i, r in enumerate(results) if r)
            errors.append("%s: matches %d oneOf branches, expected 1 (%s)"
                          % (where, len(matches), causes or "every branch matches"))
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
                errors += validate(item, props[key], "%s.%s" % (where, key), strict)
            elif schema.get("additionalProperties", True) is False:
                errors.append("%s: unexpected '%s'" % (where, key))
            elif isinstance(schema.get("additionalProperties"), dict):
                errors += validate(item, schema["additionalProperties"], "%s.%s" % (where, key), strict)
            elif strict and "properties" in schema:
                errors.append("%s: undeclared property '%s'" % (where, key))
    if isinstance(value, list):
        if "minItems" in schema and len(value) < schema["minItems"]:
            errors.append("%s: fewer than %d items" % (where, schema["minItems"]))
        if "maxItems" in schema and len(value) > schema["maxItems"]:
            errors.append("%s: more than %d items" % (where, schema["maxItems"]))
        if "items" in schema:
            for i, item in enumerate(value):
                errors += validate(item, schema["items"], "%s[%d]" % (where, i), strict)
    return errors


# ---------------------------------------------------------------- stdio client

class McpClient:
    def __init__(self, exe, root, cwd):
        self.proc = subprocess.Popen([str(exe), "--root", str(root)], cwd=str(cwd), env=_env(),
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


# ---------------------------------------------------------------- preview (sang scene render)

def render(sang, scene, png):
    """Return (ok, json-or-None, reason). Exit 0 means a wgpu adapter rendered the scene."""
    out = subprocess.run([str(sang), "scene", "render", str(scene), "--out", str(png),
                          "--width", str(RENDER_SIZE[0]), "--height", str(RENDER_SIZE[1]), "--json"],
                         cwd=str(REPO), capture_output=True, text=True, env=_env())
    try:
        data = json.loads(out.stdout)
    except ValueError:
        data = None
    if out.returncode == 0:
        check(data is not None and data.get("ok") is True, "render exit 0 without ok JSON: %s" % out.stdout)
        return True, data, ""
    message = (data or {}).get("error", {}).get("message", out.stderr.strip()[:200])
    return False, data, message


def check_png(path, width, height):
    """Verify signature, chunk CRCs, IHDR size, IDAT and IEND; a truncated or corrupt file fails."""
    data = Path(path).read_bytes()
    check(data[:8] == b"\x89PNG\r\n\x1a\n", "%s: not a PNG" % path)
    pos, seen = 8, []
    while True:
        check(pos + 12 <= len(data), "%s: truncated PNG" % path)
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        check(len(body) == length and pos + 12 + length <= len(data), "%s: truncated chunk" % path)
        crc = struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])[0]
        check(zlib.crc32(ctype + body) & 0xFFFFFFFF == crc, "%s: bad CRC in %r" % (path, ctype))
        if not seen:
            check(ctype == b"IHDR", "%s: first chunk is not IHDR" % path)
        if ctype == b"IHDR":
            check(struct.unpack(">II", body[:8]) == (width, height), "%s: size mismatch" % path)
        seen.append(ctype)
        pos += 12 + length
        if ctype == b"IEND":
            break
    check(b"IDAT" in seen, "%s: no IDAT" % path)
    return len(data)


def check_not_blank(path):
    """A frame with no drawn content inflates to a few distinct bytes (4 for a flat
    colour, 250+ for Street). A GPU that reports success without drawing fails here."""
    data = Path(path).read_bytes()
    raw, pos = b"", 8
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        if data[pos + 4:pos + 8] == b"IDAT":
            raw += data[pos + 8:pos + 8 + length]
        pos += 12 + length
    distinct = len(set(zlib.decompress(raw)))
    check(distinct >= 32, "%s looks blank (%d distinct bytes): the GPU reported success without drawing" % (path, distinct))


def run_preview(sang, export_dir, preview_dir, candidate_text, mode):
    """Render the original and the candidate; return a status line. NOT RUN is never a pass."""
    before = tree_digest(export_dir)
    orig_png = preview_dir / "original.png"
    ok, data, reason = render(sang, export_dir / "scene.scene", orig_png)
    if not ok:
        if any(reason.startswith(p) for p in NO_ADAPTER):
            check(mode != "require", "preview required but no wgpu adapter: %s" % reason)
            return "NOT RUN (no wgpu adapter: %s)" % reason
        raise ContractError("render of the original failed although an adapter exists: %s" % reason)
    check_png(orig_png, *RENDER_SIZE)

    cand_dir = preview_dir / "candidate"
    shutil.copytree(export_dir, cand_dir, ignore=shutil.ignore_patterns("*sang-mcp.lock*"))
    (cand_dir / "scene.scene").write_bytes(candidate_text.encode("utf-8"))
    cand_png = preview_dir / "candidate.png"
    ok, data, reason = render(sang, cand_dir / "scene.scene", cand_png)
    check(ok, "render of the candidate failed: %s" % reason)
    size_o = check_png(orig_png, *RENDER_SIZE)
    size_c = check_png(cand_png, *RENDER_SIZE)
    check_not_blank(orig_png)
    check_not_blank(cand_png)
    check(tree_digest(export_dir) == before, "rendering changed the original export")
    differs = orig_png.read_bytes() != cand_png.read_bytes()
    check(differs, "candidate renders identically: the proposed move is not visible in the default camera")
    return "PASS (%dx%d, original %d bytes, candidate %d bytes, images differ)" % (
        RENDER_SIZE[0], RENDER_SIZE[1], size_o, size_c)


# ---------------------------------------------------------------- scenarios

def run_first_run(sang, sang_mcp, export_dir, first_block, work, mode):
    print("first run: export examples/street, then stdio read -> check -> propose -> preview -> apply")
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

    rd = tool_ok(client.call("scene.read", {"path": "scene.scene"}), "scene.read")
    check(rd["base_hash"] == sha256_file(scene), "base_hash is not the SHA-256 of scene.scene")
    check(rd["command"] == "scene.read" and rd["schema_version"] == 1, "scene.read envelope")
    base = rd["base_hash"]

    cd = tool_ok(client.call("scene.check", {"path": "scene.scene"}), "scene.check")
    check(cd["ok"] is True and cd["scene_errors"] == 0 and cd["cine_errors"] == 0,
          "street check is not clean: %s" % json.dumps(cd)[:400])
    check(tree_digest(export_dir) == before, "read or check changed the export directory")

    op = [{"op": "move", "id": first_block, "dx": 0.5, "dy": 0.0, "dz": 0.0}]
    pd = tool_ok(client.call("scene.propose", {"path": "scene.scene", "base_hash": base, "operations": op}),
                 "scene.propose")
    check(pd["written"] is False and pd["valid"] is True and pd["changed"] is True, "propose flags")
    check(pd["diff"]["type"] == "sang-scene-operations-v1", "preview diff type")
    check(tree_digest(export_dir) == before, "propose wrote to the export directory")
    print("  diff: %s, blocks %d -> %d, candidate %s" % (
        pd["diff"]["type"], pd["diff"]["before"]["blocks"], pd["diff"]["after"]["blocks"], pd["candidate_hash"][:12]))

    preview_dir = work / "preview"
    preview_dir.mkdir()
    preview = run_preview(sang, export_dir, preview_dir, pd["candidate"], mode)
    print("  preview: %s" % preview)
    check(tree_digest(export_dir) == before, "preview changed the export directory")

    pid = pd["proposal_id"]
    cand_hash = pd["candidate_hash"]
    cand_text = pd["candidate"]
    base_args = {"path": "scene.scene", "proposal_id": pid, "base_hash": base, "operations": op}
    tool_err(client.call("scene.apply", dict(base_args, confirm=False)), "apply without confirm",
             "confirmation_required")
    check(tree_digest(export_dir) == before, "refused apply changed the export directory")
    tool_err(client.call("scene.apply", dict(base_args, proposal_id="0" * 64, confirm=True)),
             "apply with a foreign proposal id", "proposal_mismatch")
    check(tree_digest(export_dir) == before, "proposal mismatch changed the export directory")

    ad = tool_ok(client.call("scene.apply", dict(base_args, confirm=True)), "scene.apply")
    check(ad["written"] is True and ad["verified"] is True, "apply did not write and verify")
    check(ad["candidate_hash"] == cand_hash == sha256_file(scene), "written bytes != candidate hash")
    check(scene.read_bytes().decode("utf-8") == cand_text, "file text != proposed candidate")
    after = tree_digest(export_dir)
    changed = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
    check(changed == ["scene.scene"], "apply changed unexpected files: %s" % changed)

    rd2 = tool_ok(client.call("scene.read", {"path": "scene.scene"}), "scene.read after apply")
    check(rd2["base_hash"] == cand_hash, "read after apply does not show the candidate")
    cd2 = tool_ok(client.call("scene.check", {"path": "scene.scene"}), "scene.check after apply")
    check(cd2["ok"] is True, "applied scene is not valid")

    tool_err(client.call("scene.apply", dict(base_args, confirm=True)), "replay applied proposal", "stale_base")
    stale = tool_err(client.call("scene.propose", {"path": "scene.scene", "base_hash": base, "operations": op}),
                     "propose on a stale base", "stale_base")
    check(stale["error"]["remedy"], "stale_base has no remedy")
    check(sha256_file(scene) == cand_hash, "stale request changed the scene")

    tool_err(client.call("scene.read", {"path": "../escape.scene"}), "path traversal", "path_outside_root")
    tool_err(client.call("scene.read", {"path": "missing.scene"}), "missing file", "io")
    tool_err(client.call("scene.check", {"path": "missing.scene"}), "check missing file", "io")
    tool_err(client.call("scene.propose", {"path": "scene.scene", "base_hash": cand_hash,
                                           "operations": [{"op": "move", "id": "no_such_block",
                                                           "dx": 1.0, "dy": 0.0, "dz": 0.0}]}),
             "unknown block id", "edit_refused")

    bad = client.call("scene.read", {})
    check("error" in bad and bad["error"]["code"] == -32602 and "result" not in bad, "missing path is not -32602")
    check("structuredContent" not in json.dumps(bad), "protocol error carries structuredContent")
    unknown = client.call("scene.delete", {"path": "scene.scene"})
    check(unknown["error"]["code"] == -32602, "unknown tool is not -32602")

    legacy_tools = client.request("tools/list")["result"]["tools"]
    client.close()
    print("  first run ok: 1 apply, refusals and stale replay checked")
    return legacy_tools, preview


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


def parent_path_scenes(corpus):
    return sorted(p.name for p in corpus.glob("*.scene")
                  if "../../../" in p.read_bytes().decode("utf-8"))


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
        (root / src.name).write_bytes(text.replace("../../../", "").encode("utf-8"))
        names.append(src.name)
    check(len(names) == 21, "expected 21 broken scenes, found %d" % len(names))

    client = McpClient(sang_mcp, root, REPO)
    client.initialize_legacy()
    for name in names:
        first = (corpus / name).read_bytes().decode("utf-8").splitlines()[0]
        expected = re.search(r"expected: (\w+)", first).group(1)
        data = tool_ok(client.call("scene.check", {"path": name}), "scene.check " + name)
        findings = data["scene_findings"] + data["cine_findings"]
        rules = {f["rule"] for f in findings}
        check(expected in rules, "%s: expected rule %s, got %s" % (name, expected, sorted(rules)))
        errors = data["scene_errors"] + data["cine_errors"]
        check(data["ok"] is (errors == 0), "%s: ok disagrees with the error count" % name)
        levels = sorted({f["level"] for f in findings if f["rule"] == expected})
        print("  %-26s %-24s %s" % (name, expected, "/".join(levels)))
    client.close()
    return corpus


def run_confinement_control(sang_mcp, corpus):
    names = parent_path_scenes(corpus)
    check(len(names) == BROKEN_WITH_PARENT_PATHS,
          "expected %d scenes with parent paths, found %d" % (BROKEN_WITH_PARENT_PATHS, len(names)))
    control = McpClient(sang_mcp, REPO, REPO)
    control.initialize_legacy()
    for name in names:
        env = control.call("scene.check", {"path": "examples/scenes/broken/" + name})
        data = tool_err(env, "control " + name, "asset_path_outside_root")
        check("'..' segment" in data["error"]["message"], "%s: refusal message lacks the cause" % name)
    control.close()
    print("  negative control: %d original '../../../' scenes still refused (asset_path_outside_root)"
          % len(names))


def run_contract(tools_json, tools_legacy, update):
    print("output contract: snapshot, root type, strict validation of real results, negative cases")
    check([t["name"] for t in tools_json] == EXPECTED_TOOLS, "tool order changed")
    check(tools_legacy == tools_json, "legacy and modern tools/list differ")
    for tool in tools_json:
        schema = tool.get("outputSchema")
        check(isinstance(schema, dict), "%s has no outputSchema" % tool["name"])
        check(schema.get("$schema") == SCHEMA_DIALECT, "%s: outputSchema dialect" % tool["name"])
        check(schema.get("type") == "object", "%s: outputSchema root must be type object" % tool["name"])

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
        errs = validate(data, by_name[name], name, strict=True)
        if errs:
            failures.append((name, errs[:3]))
    check(not failures, "result(s) violate outputSchema: %s" % failures)
    kinds = {}
    for name, data in SAMPLES:
        kinds.setdefault(name, set()).add("error" if "error" in data else "ok")
    for name in EXPECTED_TOOLS:
        check(kinds.get(name) == {"ok", "error"}, "%s: need both a success and an error sample" % name)
    print("  %d real tool results validated strictly (success and error) for all 4 tools" % len(SAMPLES))
    run_negative_cases(by_name)


def run_negative_cases(by_name):
    """Permanent cases: each must fail (or pass, where stated) against the published schema."""
    ok_read = {"schema_version": 1, "command": "scene.read", "path": "a.scene",
               "base_hash": "a" * 64, "bytes": 3, "scene": "x"}
    cases = [
        ("missing base_hash", "scene.read", {k: v for k, v in ok_read.items() if k != "base_hash"}, True, True),
        ("bytes as a string", "scene.read", dict(ok_read, bytes="3"), True, True),
        ("undeclared property", "scene.read", dict(ok_read, surprise=1), False, True),
        ("error without kind", "scene.apply", {"schema_version": 1, "error": {"message": "m"}}, True, True),
        ("error with schema_version 2", "scene.apply", {"schema_version": 2, "error": {"kind": "k", "message": "m"}}, True, True),
        ("propose with written true", "scene.propose", {"schema_version": 1, "command": "scene.propose", "written": True}, True, True),
    ]
    for label, tool, payload, lax_fails, strict_fails in cases:
        lax = bool(validate(payload, by_name[tool]))
        strict = bool(validate(payload, by_name[tool], strict=True))
        check(lax == lax_fails, "negative case '%s': lax rejects=%s, expected %s" % (label, lax, lax_fails))
        check(strict == strict_fails, "negative case '%s': strict rejects=%s, expected %s" % (label, strict, strict_fails))
    print("  negative cases: %d permanent cases behave as declared" % len(cases))


def first_instance_id(street_text):
    found = re.search(r"^instance\s+(\w+)\s*\{", street_text, re.M)
    check(found is not None, "examples/street has no instance block to move")
    return found.group(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--sang", required=True, help="built sang CLI (sang_cli.main)")
    ap.add_argument("--sang-mcp", required=True, help="built sang-mcp (sang_mcp.main)")
    ap.add_argument("--work", default=str(REPO / "out" / "mcp-contracts"))
    ap.add_argument("--update-snapshot", action="store_true", help="rewrite %s from tools/list" % SNAPSHOT)
    ap.add_argument("--render", choices=["auto", "require"], default="auto",
                    help="preview mode: auto runs when a wgpu adapter exists; require fails without one")
    args = ap.parse_args()
    sang_exe = Path(args.sang).resolve()
    mcp_exe = Path(args.sang_mcp).resolve()

    work = Path(args.work).resolve()
    if work.exists():
        check((work / MARKER).is_file() or not any(work.iterdir()),
              "%s exists and is not a previous run of this script; choose another --work" % work)
        shutil.rmtree(work)
    work.mkdir(parents=True)
    (work / MARKER).write_text("written by scripts/mcp_contracts.py\n", encoding="utf-8")

    street = (REPO / "examples" / "street" / "street.scene").read_bytes().decode("utf-8")
    export_dir = work / "street"
    tools_legacy, preview = run_first_run(sang_exe, mcp_exe, export_dir, first_instance_id(street),
                                          work, args.render)
    tools_json = run_modern_probe(mcp_exe, export_dir)
    corpus = run_broken_corpus(mcp_exe, work)
    run_confinement_control(mcp_exe, corpus)
    run_contract(tools_json, tools_legacy, args.update_snapshot)
    print("mcp_contracts: all checks passed; preview: %s" % preview)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except ContractError as exc:
        print("mcp_contracts: FAILED: %s" % exc, file=sys.stderr)
        sys.exit(1)
