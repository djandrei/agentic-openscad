Agentic-OpenSCAD is a fork of [OpenSCAD](https://openscad.org) built for AI agents: an agent drives OpenSCAD through a [Model Context Protocol](https://modelcontextprotocol.io) (MCP) server, and a person can watch it work in the viewer or run everything headless. It is based on upstream OpenSCAD `a81e86305` (2026-11-05).

## New since agentic-2026.12.3

**Changed**

- **`timeoutSeconds` covers the whole call.** It used to stop only the geometry stage, so an endless script never ended. It now also stops the script, and drawing in `view_capture`. A model that finished before only because its script was not counted can now time out; give it a larger `timeoutSeconds`.

**New**

- **Cancelling.** A client stops a call with `notifications/cancelled`, over stdio and HTTP. A stopped compile has the new field `cancelled: true`, and the next call can follow at once.
- **Progress.** With a `progressToken`, `preview`, `render` and the dumps report how many nodes of the geometry are done. Over HTTP the reply then becomes a `text/event-stream`.
- **`printability_check`.** Measures the area on the print bed, overhangs beyond an angle (default 45 degrees) and walls thinner than a limit (default 0.8 mm), each with its position. Walls are sampled, so a very small thin spot can be missed.
- **Tool hints.** Every tool states whether it only reads, may destroy data, can be repeated safely and uses the network, so that clients can approve harmless calls by themselves.
- **Output schemas** for the 14 most used tools.

**Fixed**

- **An idle HTTP connection no longer blocks the server.** One client that connected and sent nothing used to keep all others waiting for good. Such connections are now closed after 30 seconds, and others are served meanwhile.

**Limits**

- One long step, such as a `minkowski()`, still runs to its end before a timeout or a cancel takes effect. Where a hard limit is needed, end the process.
- The HTTP server accepts 64 connections and 16 unfinished calls; further calls get status 503.

## What the fork provides

- An MCP server over stdio and HTTP, headless or alongside the agent viewer: 41 tools for project files, compiling (check, preview, render, dumps), camera and captures, geometry measurements, a printability check, export, customizer parameters, per-project libraries and documentation.
- The agent viewer, the fork's default window: a read-only monitor of the agent with a 3D view, file tree, code, parameters, messages, activity log and change stream.
- Session-only HTTP access tokens, managed from the viewer's status bar or a token file.
- Downloads only over https, local sources only from inside the project, a size cap (`AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB`, default 64), sha256 checks for registry entries, and `https_proxy`/`no_proxy` support.
- Atomic writes for project files, exports and library installs.

Documentation: [`doc/agentic/README.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.4/doc/agentic/README.md), client setup in [`client-setup.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.4/doc/agentic/client-setup.md) and the tool reference in [`tools.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.4/doc/agentic/tools.md).

## Files

| File | What it is |
|---|---|
| `agentic-openscad-2026.12.4-x86_64.AppImage` | Linux x86_64, GUI (viewer) and headless in one file |
| `agentic-openscad-2026.12.4-src.tar.gz` | The complete source, including the submodules that GitHub's "Source code" archives leave out |
| `SHA256SUMS` | SHA-256 checksums of both files |

The files are not signed. Check them against `SHA256SUMS`:

```bash
sha256sum -c SHA256SUMS --ignore-missing
```

There are no Windows or macOS builds; build those from the source tarball.

## Running the AppImage

```bash
chmod +x agentic-openscad-2026.12.4-x86_64.AppImage

# Headless, for Claude Code:
claude mcp add openscad -- /path/to/agentic-openscad-2026.12.4-x86_64.AppImage --mcp-stdio --project /path/to/project

# The viewer (MCP over HTTP on port 7645):
./agentic-openscad-2026.12.4-x86_64.AppImage --project /path/to/project
```

Like other AppImages it uses libraries every desktop system has: fontconfig, freetype, harfbuzz and OpenGL. It mounts itself with FUSE (`fusermount`, no `libfuse2` needed). Where FUSE is not available, such as in a container, set `APPIMAGE_EXTRACT_AND_RUN=1`. `view_capture` needs OpenGL: a display, or Xvfb on a server. Python scripting is not included. `--version` reports `2026.12.4`, the release number in OpenSCAD's version format.

## Building from source

```bash
tar -xzf agentic-openscad-2026.12.4-src.tar.gz
cd agentic-openscad-2026.12.4
cmake -B build -DCMAKE_BUILD_TYPE=Release -DEXPERIMENTAL=ON      # add -DHEADLESS=ON for a build without Qt
cmake --build build -j
```

No `git submodule update` is needed. Install the dependencies first, for example with `scripts/uni-get-dependencies.sh qt6`.
