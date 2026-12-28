# Connecting an MCP client

## Claude Code, headless (the simplest)

Claude Code spawns the server itself over stdio; nothing else runs.

```bash
claude mcp add openscad -- /path/to/openscad --mcp-stdio --project /path/to/project
```

Omit `--project` to let the agent choose with `project_open`. The process
exits when Claude Code closes it. Log output goes to stderr; stdout carries
only JSON-RPC.

## Claude Code with the viewer (watch the agent work)

Start the viewer; it is the default window of the fork:

```bash
openscad --project /path/to/project            # port from the settings, default 7645
openscad --mcp-port 7645 --project /path/to/project
```

It prints the `claude mcp add` command on stderr (the token is random per
start; `--mcp-token` fixes it, `--mcp-token-file` writes it to a file):

```bash
claude mcp add --transport http openscad http://127.0.0.1:7645/mcp --header "Authorization: Bearer <token>"
```

With `--mcp-token-file FILE` the token stays out of stderr: the file is
created owner-only (mode 0600) and complete in one step (a temporary file
renamed into place), the printed command reads it with
`$(cat 'FILE')`, and the file is removed when the server shuts down:
on SIGINT/SIGTERM in headless mode, when the window is closed in the
viewer (which does not handle signals), never after a crash or SIGKILL.
`--mcp-port` must be between 1 and 65535, and `--mcp-token` /
`--mcp-token-file` are refused together with `--mcp-stdio`, which has no
token.

*Tokens…* next to the server URL in the status bar opens the access-token
list. It starts with the startup token (labelled `startup`); *Add…* creates
another one with an optional label, *Delete* revokes one (a client using it
gets 401 from its next request), and the copy buttons put the token or the
whole `claude mcp add` command on the clipboard. Values are masked unless
*Show values* is checked; *Last used* is the time of the token's last
accepted request. Tokens live only as long as the viewer: none are saved,
and a restart starts again from a single startup token. Deleting every
token is allowed (after a warning): the status bar then reads *no access
tokens* and every request is refused until a token is added. The
`--mcp-token-file` file always holds the startup token, even after it has
been deleted.

The viewer follows the project of the agent's last tool call. *Pause agent*
in the status bar makes every tool call fail until resumed; the person may
also orbit the 3D view with the mouse (the agent's camera remains the
reference and the view snaps back on its next camera or view action) and
click a file in the tree to look at it (folders collapse and expand;
`libraries` starts collapsed). A double-click on a `.scad` file previews
that file alone in the 3D view, marked in the status bar as your
selection; the agent's own model is not touched and comes back on its
next compile, camera or view action. Each panel has a close button;
the toggle buttons in the status bar bring panels back, and *View only*
(or `F11`) hides every panel so the 3D view fills the window, then
restores the same panels. A hidden panel whose content changed shows a
dot on its button, red when a compile failed or a tool call errored. The
panel layout is remembered between starts. The classic OpenSCAD GUI is
still available with `openscad --classic` for debugging; it has no agent
server.

## Headless HTTP

```bash
openscad --mcp-port 7645 --mcp-headless --project /path/to/project
```

prints the URL, the token and the `claude mcp add` command on stderr (with
`--mcp-token-file`, the file path instead of the token; see above). A
launch without a display behaves the same way on the default port.

The server answers every request with `Connection: close`. It receives
requests while a call runs, but runs calls one at a time in the order of
arrival; when 16 are waiting or running, further ones get status 503. A
client that takes more than 30 seconds to send a request or to read the
reply is disconnected; the call itself may take longer.

## Other clients

Any MCP client that speaks stdio or Streamable HTTP (POST JSON-RPC to
`/mcp`, `Authorization: Bearer <token>`) works. `tests/agentic/e2e_client.py`
is a minimal standard-library client and doubles as an example.

## Requirements and environment

- `view_capture` needs an offscreen OpenGL context. Which one depends on
  the build: with GLEW (the default when OpenSCAD is linked against a
  system OpenCSG older than 1.6) only GLX works, even when
  `OPENSCAD_OFFSCREEN_CONTEXT=egl`, so a server without a display needs an
  X server such as Xvfb (Mesa's llvmpipe is enough; this is the tested
  setup). Builds with GLAD (OpenCSG 1.6 or newer, e.g.
  `-DUSE_BUILTIN_OPENCSG=ON`) try EGL first, then GLX; OSMesa only if built
  with `-DENABLE_OSMESA=ON`. Captures through EGL without an X server and
  through OSMesa are not covered by the agentic tests.
- `docs_update` and `library_install` need network access to openscad.org
  and the forges; everything else is offline. Downloads honour
  `https_proxy`/`HTTPS_PROXY` (HTTPS through an HTTP CONNECT tunnel) and
  `no_proxy`/`NO_PROXY` (host names and domain suffixes, or `*`). The proxy
  must be an `http://` URL without credentials. Libraries installed with
  `git clone` use git's own proxy settings.
- Download rules, for everything the server fetches (`docs_update`,
  `library_install`, `library_registry_add` and the registries in the
  project configuration):
  - only `https://` URLs, and redirects only to `https://`; an `http://`
    URL or a redirect to one is refused with an error naming the URL;
  - `file://` URLs and local paths outside the project are refused. A zip
    archive or registry file may be given as a path inside the project
    (relative, or absolute but inside it);
  - a download larger than `AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB` megabytes
    (default 64; the BOSL2 archive is about 8 MB) is aborted once it passes
    the limit;
  - a registry entry may carry `"sha256"` (64 hex digits, the SHA-256 of
    its archive). The downloaded archive must match it, and such an entry
    is never installed with `git clone`, which cannot be checked. Pin
    `ref` to a tag so the archive stays the same. Entries without
    `sha256` are not checked;
  - `git clone` (for hosts without a known archive URL) accepts only
    `https://` repositories and runs with git's `protocol.allow=never`,
    `protocol.https.allow=always`, so redirects and anything git fetches on
    its own stay on https.
- `AGENTIC_OPENSCAD_DOCS_CACHE` overrides the documentation cache folder.
- `AGENTIC_CAPABILITIES_OFF` switches capabilities off for the whole
  process. It is a comma-separated list, read once at server start; empty
  and unknown names are ignored, and nothing the agent or the project
  configuration does can switch a capability back on. `status` reports the
  set as `capabilitiesOff`. Names:
  - `network`: `library_install`, `library_registry_add`,
    `library_catalog` and `docs_update` are not registered, so they are
    missing from `tools/list` and a call fails with `Unknown tool`. The
    `library-usage` prompt then reads only the bundled catalogue, and any
    other download is refused before it connects. Installed libraries and
    the documentation cache stay usable.
  - `code`: accepted; it turns nothing off, because no tool runs code other
    than the OpenSCAD language.

  For example `AGENTIC_CAPABILITIES_OFF=network openscad --mcp-stdio
  --project DIR` gives an offline server.
- Set `OPENSCADPATH` for extra global library folders; project libraries
  (`<project>/libraries`) are always searched first.

## Project configuration

`.openscad-project.json` is created on first open:

```json
{
  "main": "main.scad",
  "autoPreview": true,
  "libraries": {"dir": "libraries", "installed": {}},
  "registries": []
}
```

`main` is the file previewed, rendered and exported by default
(`project_set` changes it); `autoPreview` previews in the viewer after each
write to the main file; `registries` lists extra library catalogs.

## Writes into the project

Every write the server makes in the project folder replaces its target in
one step, so a reader (for example a sync of the folder while the server
runs) sees the old or the new content, never a partial file, and a failed
or killed write leaves the old content in place:

- files written by `file_write` (content or edits), `.openscad-project.json` and
  export outputs are written to a hidden sibling
  `.<name>.agentic-tmp-<8 hex>` and renamed over the target;
- a library install unpacks (or `git clone`s) into a hidden sibling folder
  `libraries/.<name>.agentic-tmp-<8 hex>`; an existing
  `libraries/<name>` is renamed to `libraries/.<name>.agentic-old-<8 hex>`,
  the new folder is renamed into place, and the old one is deleted. Between
  those two renames `libraries/<name>` is briefly absent.

Writes are not fsynced: they are atomic for readers and against the
process being killed, not against a power loss. A process killed mid-write
can leave such hidden entries behind; they are safe to delete and should
be skipped when syncing (`.*.agentic-tmp-*`, `.*.agentic-old-*`). File
listings already skip names starting with `.`.
