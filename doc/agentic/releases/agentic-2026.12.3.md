Agentic-OpenSCAD is a fork of [OpenSCAD](https://openscad.org) built for AI agents: an agent drives OpenSCAD through a [Model Context Protocol](https://modelcontextprotocol.io) (MCP) server, and a person can watch it work in the viewer or run everything headless. It is based on upstream OpenSCAD `a81e86305` (2026-11-05).

## New since agentic-2026.12.2

**Breaking change**

- **Shorter `params_set` replies.** `parameters` now lists only the parameters given in `values` and those whose value changed through a preset or a reset. Clients that read the whole list from this reply pass `full: true` or call `params_get`, which is unchanged. The other fields and the format of the entries are the same as before.

**New**

- **Save a capture.** `view_capture` takes an optional `path` and saves the image of a single view to that `.png` file in the project. The image is still returned.

**Fixed**

- **Camera replies.** `camera_set` with a preset and `camera_get` report the camera fitted to the last previewed or rendered model. They returned the default target and distance, although images were drawn with the fitted camera.
- **Rotating a fitted view.** Setting only `vpr`, `fov` or `projection` after a preset keeps the model in view. The next image used to be drawn from the default target and distance. Setting only `vpt` keeps the fitted distance.
- **`manifold` for plain meshes.** `geometry_info` reports it for every 3D mesh, including an imported STL. Holes and flipped faces give `false`; self-intersections are not detected.
- **Source tarball.** File permissions no longer depend on the machine that builds it.

## What the fork provides

- An MCP server over stdio and HTTP, headless or alongside the agent viewer: 40 tools for project files, compiling (check, preview, render, dumps), camera and captures, geometry measurements, export, customizer parameters, per-project libraries and documentation.
- The agent viewer, the fork's default window: a read-only monitor of the agent with a 3D view, file tree, code, parameters, messages, activity log and change stream.
- Session-only HTTP access tokens, managed from the viewer's status bar or a token file.
- Downloads only over https, local sources only from inside the project, a size cap (`AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB`, default 64), sha256 checks for registry entries, and `https_proxy`/`no_proxy` support.
- Atomic writes for project files, exports and library installs.

Documentation: [`doc/agentic/README.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.3/doc/agentic/README.md), client setup in [`client-setup.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.3/doc/agentic/client-setup.md) and the tool reference in [`tools.md`](https://github.com/djandrei/agentic-openscad/blob/agentic-2026.12.3/doc/agentic/tools.md).

## Files

| File | What it is |
|---|---|
| `agentic-openscad-2026.12.3-x86_64.AppImage` | Linux x86_64, GUI (viewer) and headless in one file |
| `agentic-openscad-2026.12.3-src.tar.gz` | The complete source, including the submodules that GitHub's "Source code" archives leave out |
| `SHA256SUMS` | SHA-256 checksums of both files |

The files are not signed. Check them against `SHA256SUMS`:

```bash
sha256sum -c SHA256SUMS --ignore-missing
```

There are no Windows or macOS builds; build those from the source tarball.

## Running the AppImage

```bash
chmod +x agentic-openscad-2026.12.3-x86_64.AppImage

# Headless, for Claude Code:
claude mcp add openscad -- /path/to/agentic-openscad-2026.12.3-x86_64.AppImage --mcp-stdio --project /path/to/project

# The viewer (MCP over HTTP on port 7645):
./agentic-openscad-2026.12.3-x86_64.AppImage --project /path/to/project
```

Like other AppImages it uses libraries every desktop system has: fontconfig, freetype, harfbuzz and OpenGL. It mounts itself with FUSE (`fusermount`, no `libfuse2` needed). Where FUSE is not available, such as in a container, set `APPIMAGE_EXTRACT_AND_RUN=1`. `view_capture` needs OpenGL: a display, or Xvfb on a server. Tested on Ubuntu 24.04 and Fedora 45. Python scripting is not included. `--version` reports `2026.12.3`, the release number in OpenSCAD's version format.

## Building from source

```bash
tar -xzf agentic-openscad-2026.12.3-src.tar.gz
cd agentic-openscad-2026.12.3
cmake -B build -DCMAKE_BUILD_TYPE=Release -DEXPERIMENTAL=ON      # add -DHEADLESS=ON for a build without Qt
cmake --build build -j
```

No `git submodule update` is needed. Install the dependencies first, for example with `scripts/uni-get-dependencies.sh qt6`.
