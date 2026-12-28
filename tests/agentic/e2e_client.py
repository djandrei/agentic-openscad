#!/usr/bin/env python3
"""End-to-end client for the Agentic-OpenSCAD MCP server (standard library only).

Drives the server either over stdio (spawning the openscad binary) or over the
HTTP transport of an already running instance (GUI or headless), and runs a
scenario of tool calls with assertions. Exit code 0 means every step passed.

Examples:
  e2e_client.py --stdio ./build/openscad --project /tmp/proj
  e2e_client.py --url http://127.0.0.1:7645/mcp --token SECRET --project /tmp/proj
"""

import argparse
import base64
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request


class McpError(Exception):
    pass


class StdioClient:
    def __init__(self, command):
        self.proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, bufsize=1)
        self.next_id = 1
        self.notifications = []

    def request(self, method, params=None):
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        if params is not None:
            msg["params"] = params
        self.next_id += 1
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                err = self.proc.stderr.read()
                raise McpError("server closed stdout; stderr:\n" + err)
            reply = json.loads(line)
            if "id" in reply:
                return reply
            self.notifications.append(reply)

    def request_and_cancel(self, method, params, delay):
        """Sends a request and cancels it after `delay` seconds. MCP servers do
        not answer a cancelled request over stdio, so the reply is None."""
        cancelled = self.next_id
        self.next_id += 1
        self.proc.stdin.write(json.dumps({"jsonrpc": "2.0", "id": cancelled, "method": method,
                                          "params": params}) + "\n")
        self.proc.stdin.flush()
        time.sleep(delay)
        self.notify("notifications/cancelled", {"requestId": cancelled})
        reply = self.request("ping")
        if reply.get("id") == cancelled:
            raise McpError("a cancelled request was answered over stdio")
        return None

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()

    def close(self):
        self.proc.stdin.close()
        try:
            self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.kill()


class HttpClient:
    def __init__(self, url, token):
        self.url = url
        self.token = token
        self.next_id = 1
        self.notifications = []

    def _post(self, msg):
        data = json.dumps(msg).encode()
        req = urllib.request.Request(self.url, data=data, method="POST")
        req.add_header("Content-Type", "application/json")
        req.add_header("Accept", "application/json, text/event-stream")
        if self.token:
            req.add_header("Authorization", "Bearer " + self.token)
        with urllib.request.urlopen(req, timeout=120) as resp:
            body = resp.read()
            if resp.headers.get("Content-Type") == "text/event-stream":
                messages = [json.loads(line[6:]) for line in body.decode().splitlines()
                            if line.startswith("data: ")]
                self.notifications += messages[:-1]
                return messages[-1]
            return json.loads(body) if body else None

    def request(self, method, params=None):
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        if params is not None:
            msg["params"] = params
        self.next_id += 1
        return self._post(msg)

    def request_and_cancel(self, method, params, delay):
        """Sends a request and cancels it from a second connection."""
        cancelled = self.next_id
        self.next_id += 1
        replies = []
        call = threading.Thread(target=lambda: replies.append(self._post(
            {"jsonrpc": "2.0", "id": cancelled, "method": method, "params": params})))
        call.start()
        time.sleep(delay)
        self.notify("notifications/cancelled", {"requestId": cancelled})
        call.join()
        return replies[0]

    def notify(self, method, params=None):
        msg = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self._post(msg)

    def close(self):
        pass


JSON_TYPES = {"object": dict, "array": list, "string": str, "boolean": bool, "number": (int, float),
              "integer": int, "null": type(None)}


def schema_error(schema, value, path="$"):
    """Why `value` does not match `schema`, or None. Knows what the tools' output schemas use."""
    names = schema.get("type", list(JSON_TYPES))
    names = names if isinstance(names, list) else [names]
    if not any(isinstance(value, JSON_TYPES[n]) and (n == "boolean" or not isinstance(value, bool)) for n in names):
        return f"{path} is not {'/'.join(names)}: {value!r}"
    children = []
    if isinstance(value, dict):
        for key in schema.get("required", []):
            if key not in value:
                return f"{path}.{key} is missing"
        children = [(s, value[k], f"{path}.{k}") for k, s in schema.get("properties", {}).items() if k in value]
    elif isinstance(value, list) and "items" in schema:
        children = [(schema["items"], v, f"{path}[{i}]") for i, v in enumerate(value)]
    return next((e for e in (schema_error(*c) for c in children) if e), None)


class Scenario:
    def __init__(self, client):
        self.client = client
        self.failures = 0
        self.steps = 0
        self.output_schemas = {}  # by tool, once listed

    def check(self, condition, description):
        self.steps += 1
        if condition:
            print(f"  ok    {description}")
        else:
            self.failures += 1
            print(f"  FAIL  {description}")

    def call(self, tool, **args):
        response = self.client.request("tools/call", {"name": tool, "arguments": args})
        if "error" in response:
            raise McpError(f"{tool}: JSON-RPC error {response['error']}")
        result = response["result"]
        if tool in self.output_schemas and "structuredContent" in result:
            error = schema_error(self.output_schemas[tool], result["structuredContent"])
            if error:
                self.check(False, f"{tool} replies as its output schema says: {error}")
        return result

    def tool_ok(self, tool, **args):
        result = self.call(tool, **args)
        self.check(not result.get("isError"), f"{tool} succeeds" +
                   ("" if not result.get("isError") else ": " + result["content"][0]["text"]))
        if result.get("isError"):
            return {}
        return result.get("structuredContent", {})

    def tool_fails(self, tool, **args):
        result = self.call(tool, **args)
        self.check(result.get("isError"), f"{tool} fails as expected")
        return result.get("structuredContent", {})


def run_scenario(client, project_dir, expect_mode=None):
    s = Scenario(client)
    init = client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                         "clientInfo": {"name": "e2e", "version": "0"}})
    s.check("result" in init and init["result"]["serverInfo"]["name"] == "agentic-openscad",
            "initialize returns agentic-openscad")
    s.check("instructions" in init.get("result", {}), "initialize carries instructions")
    client.notify("notifications/initialized")

    tools = client.request("tools/list")["result"]["tools"]
    names = {t["name"] for t in tools}
    s.output_schemas = {t["name"]: t["outputSchema"] for t in tools if "outputSchema" in t}
    s.check({"file_write", "render", "printability_check"} <= set(s.output_schemas), "the main tools have output schemas")
    hints = {t["name"]: t.get("annotations", {}) for t in tools}
    s.check(all(len(h) == 4 for h in hints.values()), "every tool states its four hints")
    s.check(hints["file_read"].get("readOnlyHint") is True, "file_read is marked read-only")
    s.check(hints["file_delete"].get("destructiveHint") is True, "file_delete is marked destructive")
    for required in ["project_open", "file_write", "file_read", "file_list", "status"]:
        s.check(required in names, f"tool {required} listed")

    info = s.tool_ok("project_open", path=project_dir)
    project = info["id"]
    s.check(info["main"] == "main.scad", "project main defaults to main.scad")
    if expect_mode:
        s.check(info.get("mode") == expect_mode, f"session mode is {expect_mode}")

    content = "// e2e\ncube(10);\n"
    written = s.tool_ok("file_write", project=project, path="main.scad", content=content)
    s.check(written["created"], "main.scad created")
    version = written["version"]

    read = s.tool_ok("file_read", project=project, path="main.scad")
    s.check(read["content"] == content and read["version"] == version, "file_read returns written content")

    conflict = s.tool_fails("file_write", project=project, path="main.scad", content="x", baseVersion="stale")
    s.check(conflict.get("currentVersion") == version, "conflict reports the current version")

    edited = s.tool_ok("file_write", project=project, path="main.scad", baseVersion=version,
                       edits=[{"old": "cube(10);", "new": "cube(20);"}])
    s.check(edited["change"]["startLine"] == 2, "edit reports the changed line")

    reread = s.tool_ok("file_read", project=project, path="main.scad")
    s.check(reread["content"] == "// e2e\ncube(20);\n", "file_read shows the edited text")

    listing = s.tool_ok("file_list", project=project)
    s.check(any(f["path"] == "main.scad" for f in listing["files"]), "file_list contains main.scad")

    s.tool_ok("file_write", project=project, path="parts/bolt.scad", content="sphere(1);\n")
    s.tool_ok("file_rename", project=project, **{"from": "parts/bolt.scad", "to": "parts/screw.scad"})
    s.tool_ok("file_delete", project=project, path="parts/screw.scad")
    s.tool_fails("file_read", project=project, path="parts/screw.scad")
    s.tool_fails("file_read", project=project, path="../outside.scad")

    status = s.tool_ok("status")
    s.check(status["current"] == project, "status reports the current project")
    s.check(status.get("capabilitiesOff") == [], "status reports no capability switched off")

    # Compile feedback
    s.tool_ok("file_write", project=project, path="main.scad", content="cube(10);\nsphere(;\n")
    broken = s.tool_ok("preview", project=project)
    s.check(broken.get("ok") is False and broken.get("parsed") is False, "preview of a syntax error is not ok")
    s.check(any(m["severity"] == "error" and m.get("line") == 2 for m in broken.get("messages", [])),
            "syntax error reported on line 2")

    s.tool_ok("file_write", project=project, path="main.scad",
              content="echo(\"size\", 20);\ncube(undefined_var);\ncube(20);\n")
    warned = s.tool_ok("preview", project=project)
    s.check(warned.get("parsed") and warned.get("warnings", 0) >= 1, "preview reports the undefined variable warning")
    s.check(any(m["severity"] == "echo" for m in warned.get("messages", [])), "preview captures echo output")

    s.tool_ok("file_write", project=project, path="main.scad", content="cube(20);\n")
    clean = s.tool_ok("preview", project=project)
    s.check(clean.get("ok") and clean.get("errors") == 0 and clean.get("warnings") == 0, "clean preview is ok")

    s.tool_ok("file_write", project=project, path="slow.scad",
              content="x = [for (i = [0:9999]) for (j = [0:9999]) if (i + j < 0) 1];\ncube(1);\n")
    began = time.time()
    slow = s.tool_ok("preview", project=project, file="slow.scad", timeoutSeconds=1)
    s.check(slow.get("timedOut") is True and time.time() - began < 10, "timeoutSeconds stops a slow script")
    began = time.time()
    reply = client.request_and_cancel("tools/call", {"name": "preview", "arguments": {
        "project": project, "file": "slow.scad", "timeoutSeconds": 60}}, 0.5)
    s.check(time.time() - began < 10, "a client can cancel a slow script")
    s.check(reply is None or reply["result"]["structuredContent"]["cancelled"] is True,
            "a cancelled call says so over HTTP and is not answered over stdio")
    s.tool_ok("file_write", project=project, path="slow.scad",
              content="for (i = [0:2999]) translate([i * 30, 0, 0]) sphere(10 + i / 1000, $fn = 300);\n")
    client.notifications.clear()
    client.request("tools/call", {"name": "render", "_meta": {"progressToken": "p1"}, "arguments": {
        "project": project, "file": "slow.scad", "timeoutSeconds": 3}})
    steps = [n["params"]["progress"] for n in client.notifications
             if n["method"] == "notifications/progress" and n["params"]["progressToken"] == "p1"]
    s.check(len(steps) >= 1 and steps == sorted(set(steps)), "a long render reports rising progress")
    s.tool_ok("file_delete", project=project, path="slow.scad")
    # Later captures draw the last compiled file.
    s.tool_ok("preview", project=project)

    rendered = s.tool_ok("render", project=project)
    s.check(rendered.get("ok"), "render is ok")
    geometry = rendered.get("geometry", {})
    s.check(geometry.get("dimension") == 3 and geometry.get("empty") is False, "render reports 3D geometry")
    s.check(geometry.get("boundingBox", {}).get("max") == [20, 20, 20], "render bounding box is 20x20x20")

    # Visual and geometric feedback
    info = s.tool_ok("geometry_info", project=project)
    s.check(abs(info.get("volume", 0) - 8000) < 1e-6, "geometry_info volume is 8000")
    s.check(abs(info.get("surfaceArea", 0) - 2400) < 1e-6, "geometry_info surface area is 2400")
    s.check(info.get("manifold") is True, "geometry_info reports the cube as manifold")
    printable = s.tool_ok("printability_check", project=project)
    s.check(abs(printable.get("bedContactArea", 0) - 400) < 1e-6
            and printable.get("overhangs", {}).get("regions") == 0
            and printable.get("walls", {}).get("regions") == 0, "printability_check passes the cube")

    camera = s.tool_ok("camera_set", project=project, preset="diagonal")
    s.check(camera.get("vpr") == [55, 0, 25], "camera_set diagonal reports vpr [55, 0, 25]")
    s.check(camera.get("vpt") == [10, 10, 10] and camera.get("vpd") != 140,
            "camera_set diagonal reports the camera fitted to the cube")
    s.check(s.tool_ok("camera_get", project=project).get("vpr") == [55, 0, 25], "camera_get agrees")
    options = s.tool_ok("view_options", project=project, edges=True)
    s.check(options.get("edges") is True, "view_options enables edges")

    response = client.request("tools/call", {"name": "view_capture",
                                              "arguments": {"project": project, "views": ["diagonal", "top"],
                                                            "width": 320, "height": 240, "mode": "render"}})
    result = response.get("result", {})
    images = [c for c in result.get("content", []) if c.get("type") == "image"]
    s.check(not result.get("isError") and len(images) == 2 and all(i["data"].startswith("iVBOR") for i in images),
            "view_capture returns two PNG images" +
            ("" if not result.get("isError") else ": " + result["content"][0]["text"]))

    response = client.request("tools/call", {"name": "view_capture",
                                              "arguments": {"project": project, "path": "out/view.png",
                                                            "width": 320, "height": 240, "mode": "render"}})
    result = response.get("result", {})
    images = [c["data"] for c in result.get("content", []) if c.get("type") == "image"]
    view_path = os.path.join(project, "out", "view.png")
    saved = b""
    if os.path.exists(view_path):
        with open(view_path, "rb") as f:
            saved = f.read()
    s.check(len(images) == 1 and base64.b64decode(images[0]) == saved,
            "view_capture saves the returned image to out/view.png")
    response = client.request("tools/call", {"name": "view_capture",
                                              "arguments": {"project": project, "path": "../view.png"}})
    s.check(response.get("result", {}).get("isError") is True, "view_capture rejects a path outside the project")

    exported = s.tool_ok("export", project=project, format="binstl", path="out/cube.stl")
    s.check(exported.get("bytes", 0) > 84 and os.path.exists(os.path.join(project, "out", "cube.stl")),
            "export writes out/cube.stl")

    # Customizer
    s.tool_ok("file_write", project=project, path="main.scad",
              content="size = 20; // [5:50]\nlabel = \"a\"; // [a, b]\ncube(size);\n")
    params = s.tool_ok("params_get", project=project)
    size = next((p for p in params.get("parameters", []) if p["name"] == "size"), {})
    s.check(size.get("value") == 20 and size.get("max") == 50, "params_get describes size with its range")
    changed = s.tool_ok("params_set", project=project, values={"size": 35})
    s.check(next((p["value"] for p in changed.get("parameters", []) if p["name"] == "size"), None) == 35,
            "params_set reports the new value")
    s.check([p["name"] for p in changed.get("parameters", [])] == ["size"],
            "params_set lists only the parameter that was set")
    full = s.tool_ok("params_set", project=project, values={"size": 35}, full=True)
    s.check(full == s.tool_ok("params_get", project=project), "params_set with full returns params_get")
    rendered = s.tool_ok("render", project=project)
    s.check(rendered.get("geometry", {}).get("boundingBox", {}).get("max") == [35, 35, 35],
            "render uses the customizer value")
    presets = s.tool_ok("params_preset_save", project=project, name="big")
    s.check("big" in [p["name"] for p in presets.get("presets", [])], "preset saved next to the file")
    s.check(os.path.exists(os.path.join(project, "main.json")), "main.json exists")
    s.tool_ok("params_set", project=project, reset=True)
    s.tool_ok("file_write", project=project, path="main.scad", content="cube(20);\n")
    s.tool_ok("render", project=project)

    # Libraries
    import io
    import zipfile
    # Archives are read only from https or from inside the project.
    zip_path = os.path.join(project, "agentic-e2e-lib.zip")
    with zipfile.ZipFile(zip_path, "w") as zf:
        zf.writestr("e2elib-main/shapes.scad", "module box(s = 10) { cube(s); }\n")
        zf.writestr("e2elib-main/README.md", "# e2elib\n")
    catalog = s.tool_ok("library_catalog", project=project, query="BOSL2")
    s.check(any(l["name"] == "BOSL2" for l in catalog.get("libraries", [])), "library_catalog lists BOSL2")
    installed = s.tool_ok("library_install", project=project, library="agentic-e2e-lib.zip", dirName="e2elib")
    s.check(installed.get("files") == 2, "library_install extracts the archive")
    os.remove(zip_path)
    files = s.tool_ok("library_files", project=project, name="e2elib", describe=True)
    s.check(any(m["name"] == "box" for d in files.get("described", []) for m in d.get("modules", [])),
            "library_files describes module box")
    s.tool_ok("file_write", project=project, path="main.scad", content="use <e2elib/shapes.scad>\nbox(20);\n")
    lib_preview = s.tool_ok("preview", project=project)
    s.check(lib_preview.get("ok") and lib_preview.get("warnings") == 0, "preview resolves use <e2elib/...>")
    s.tool_ok("library_remove", project=project, name="e2elib")
    s.tool_ok("file_write", project=project, path="main.scad", content="cube(20);\n")
    s.tool_ok("render", project=project)

    # Documentation
    cube_doc = s.tool_ok("docs_builtin", name="cube")
    s.check(cube_doc.get("kind") == "module" and len(cube_doc.get("signatures", [])) >= 2, "docs_builtin describes cube")
    hits = s.tool_ok("docs_search", query="extrude twist", scope="builtins")
    s.check(any(h["id"] == "builtins/linear_extrude" for h in hits.get("hits", [])), "docs_search finds linear_extrude")
    page = s.tool_ok("docs_page", id="builtins/difference")
    s.check("subtracts" in page.get("text", "") or "minus" in page.get("text", ""), "docs_page reads a builtin page")
    prompts = client.request("prompts/list")["result"]["prompts"]
    s.check(any(p["name"] == "openscad-language-rules" for p in prompts), "language rules prompt listed")
    resources = client.request("resources/list")["result"]["resources"]
    s.check(any(r["uri"] == "openscad://docs/builtins" for r in resources), "builtins resource listed")
    read = client.request("resources/read", {"uri": "openscad://docs/builtins/cylinder"})
    s.check("cylinder" in read.get("result", {}).get("contents", [{}])[0].get("text", ""), "builtin resource readable")

    csg = s.tool_ok("csg_tree_dump", project=project)
    s.check("cube(size = [20, 20, 20]" in csg.get("text", ""), "csg_tree_dump shows the cube")
    checked = s.tool_ok("check", project=project)
    s.check(checked.get("ok"), "check passes on the clean file")
    log = s.tool_ok("log_get", since=0, limit=5)
    s.check(len(log.get("messages", [])) >= 1 and log.get("lastSeq", 0) > 0, "log_get returns messages")

    print(f"{s.steps - s.failures}/{s.steps} checks passed")
    return s.failures == 0


NETWORK_TOOLS = ["library_install", "library_registry_add", "library_catalog", "docs_update"]
OFFLINE_TOOLS = ["version", "status", "project_open", "project_set", "file_read", "file_write", "preview",
                 "render", "view_capture", "export", "params_get", "library_remove", "library_files",
                 "library_registry_list", "library_installed", "docs_search", "docs_page", "docs_builtin",
                 "docs_status"]


def run_network_off_scenario(client, project_dir):
    """Expects the server to run with AGENTIC_CAPABILITIES_OFF=network,foo."""
    s = Scenario(client)
    init = client.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                         "clientInfo": {"name": "e2e", "version": "0"}})
    s.check("result" in init, "initialize succeeds")
    client.notify("notifications/initialized")

    def listed():
        return {t["name"] for t in client.request("tools/list")["result"]["tools"]}

    names = listed()
    for tool in NETWORK_TOOLS:
        s.check(tool not in names, f"tool {tool} not listed")
    for tool in OFFLINE_TOOLS:
        s.check(tool in names, f"tool {tool} listed")

    project = s.tool_ok("project_open", path=project_dir)["id"]
    for tool in NETWORK_TOOLS:
        response = client.request("tools/call", {"name": tool, "arguments": {"project": project}})
        error = response.get("error", {})
        s.check(error.get("code") == -32602 and error.get("message") == f"Unknown tool: {tool}",
                f"calling {tool} fails as an unknown tool")

    status = s.tool_ok("status")
    s.check(status.get("capabilitiesOff") == ["network"], "status reports network off and ignores foo")

    s.tool_ok("project_set", project=project, autoPreview=False)
    rejected = client.request("tools/call", {"name": "project_set",
                                             "arguments": {"project": project, "capabilities": []}})
    s.check("error" in rejected, "project_set rejects a capabilities argument")
    names = listed()
    s.check(all(tool not in names for tool in NETWORK_TOOLS), "project_set cannot bring the network tools back")

    s.tool_ok("library_registry_list", project=project)
    prompt = client.request("prompts/get", {"name": "library-usage", "arguments": {"name": "BOSL2"}})
    text = prompt.get("result", {}).get("messages", [{}])[0].get("content", {}).get("text", "")
    s.check("Repository:" in text, "library-usage prompt answers from the bundled catalogue")

    print(f"{s.steps - s.failures}/{s.steps} checks passed")
    return s.failures == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--stdio", nargs="+", metavar="CMD", help="openscad binary (and extra args) to spawn with --mcp-stdio")
    parser.add_argument("--launch", metavar="BIN", help="spawn BIN as an HTTP MCP server on a free port and connect to it")
    parser.add_argument("--launch-mode", choices=["gui", "headless"], default="gui",
                        help="with --launch: open the GUI (needs a display) or serve headless")
    parser.add_argument("--url", help="HTTP MCP endpoint of a running instance")
    parser.add_argument("--token", default="", help="bearer token for --url")
    parser.add_argument("--project", help="project folder (a temporary one is created when omitted)")
    parser.add_argument("--expect-mode", choices=["viewer", "headless"], help="assert the session mode")
    parser.add_argument("--expect-network-off", action="store_true",
                        help="run the AGENTIC_CAPABILITIES_OFF=network,foo scenario instead of the full one")
    args = parser.parse_args()

    project_dir = args.project or tempfile.mkdtemp(prefix="agentic-e2e-")
    os.makedirs(project_dir, exist_ok=True)

    launched = None
    if args.stdio:
        client = StdioClient(args.stdio + ["--mcp-stdio"])
    elif args.launch:
        launched, client = launch_http_server(args.launch, args.launch_mode, project_dir)
        if not args.expect_mode:
            args.expect_mode = "viewer" if args.launch_mode == "gui" else "headless"
    elif args.url:
        client = HttpClient(args.url, args.token)
    else:
        parser.error("one of --stdio, --launch or --url is required")

    try:
        if args.expect_network_off:
            ok = run_network_off_scenario(client, project_dir)
        else:
            ok = run_scenario(client, project_dir, args.expect_mode)
    finally:
        client.close()
        if launched:
            launched.terminate()
            try:
                launched.wait(timeout=15)
            except subprocess.TimeoutExpired:
                launched.kill()
    sys.exit(0 if ok else 1)


def launch_http_server(binary, mode, project_dir):
    import secrets
    import socket
    import time
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    token = secrets.token_hex(8)
    command = [binary, "--mcp-port", str(port), "--mcp-token", token, "--project", project_dir]
    if mode == "headless":
        command.append("--mcp-headless")
    proc = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    client = HttpClient(f"http://127.0.0.1:{port}/mcp", token)
    deadline = time.time() + 90
    while time.time() < deadline:
        if proc.poll() is not None:
            raise McpError("server exited early:\n" + proc.stderr.read())
        try:
            client.request("ping")
            return proc, client
        except Exception:  # noqa: BLE001 - not up yet
            time.sleep(0.5)
    proc.kill()
    raise McpError("server did not start listening within 90 s")


if __name__ == "__main__":
    main()
