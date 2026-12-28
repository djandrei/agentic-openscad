# Tracking upstream OpenSCAD

Agentic-OpenSCAD is a fork of https://github.com/openscad/openscad that merges
upstream `master` periodically. To keep merges cheap, fork code lives in its own
directories and touches upstream files only at a small, documented set of hook
points. Keep this list current whenever a hook is added or removed.

## Branches

- `master` mirrors upstream OpenSCAD exactly and never holds fork commits.
  It is only ever fast-forwarded to `upstream/master`, so it is always the
  merge base of the fork.
- `agentic` holds all fork work and is the default branch of the fork on
  GitHub. It was created from upstream `a81e86305` (2026-11-05).
- Both branches are pushed to both remotes (`github`, `hoder`). The
  `upstream` remote points at https://github.com/openscad/openscad.git.
- What the fork changes: `git diff master...agentic` (add `--stat` or
  `-- <path>`); the fork's commits: `git log master..agentic`.
- Fork CI (`agentic-ci.yml`) runs on pushes and pull requests to `agentic`.
  Upstream workflows trigger on `master`; pushing the mirror can run them,
  unless they are disabled in the fork's GitHub Actions settings.

## Fork-only locations (no upstream conflicts expected)

| Path | Purpose |
|---|---|
| `src/mcp/` | MCP server: protocol, transports, sessions (GUI and headless) |
| `src/mcp/viewer/` | the agent viewer (Qt): entry point, server bridge, window |
| `tests/agentic/` | Fixture projects and the end-to-end client |
| `doc/agentic/` | Fork documentation |
| `.github/workflows/agentic-ci.yml` | Fork CI |
| `.github/workflows/agentic-release.yml` | Fork releases: a pushed `agentic-YYYY.MM.N` tag publishes the source tarball and AppImage |
| `scripts/agentic/` | Release scripts used by `agentic-release.yml` (they also run locally) |

## Hook points in upstream files

| File | Hook | Stage |
|---|---|---|
| `CMakeLists.txt` | `option(ENABLE_MCP ...)` next to the other options | 0 |
| `CMakeLists.txt` | `include(src/mcp/sources.cmake)` after the `ENABLE_PYTHON` source block | 0 |
| `CMakeLists.txt` | `src/mcp/*_test.cc` appended to `TEST_SOURCES` | 0 |
| `cmake/Modules/info.cmake` | one `message(STATUS "MCP server: ...")` line | 0 |
| `src/openscad.cc` | includes of `mcp/Options.h` and `mcp/headless/HeadlessMain.h` | 1 |
| `src/openscad.cc` | `--mcp-stdio`, `--mcp-port`, `--mcp-headless`, `--mcp-token`, `--mcp-token-file`, `--project` options after the `run-all-gui-tests` block | 1 |
| `src/openscad.cc` | `mcp::Options` filled and validated (port range, no token options with `--mcp-stdio`) and `mcp::runHeadless()` dispatched before the `cmdlinemode` decision | 1 |
| `src/openscad.cc` | `--classic` option; GUI branch runs `mcp::runViewerApp()` unless `--classic`; no-display branch runs headless | V0 |
| `src/utils/printutils.{h,cc}` | `add_output_listener` / `remove_output_listener` and one call in `PRINT_NOCACHE` (structured message capture) | 3 |
| `src/core/parsersettings.{h,cc}` | `add_librarydir_front` / `remove_librarydir` (project library folders on the search path) | 6 |
| `src/core/EvaluationTick.h` | new file, fork-only: `evaluation_tick()`, which calls a handler when one is set and is empty without `ENABLE_MCP` | time limits |
| `src/core/Expression.cc` | include, and one `evaluation_tick();` in each of `FunctionCall::evaluate`, `doForEach` and `LcForC::evaluate`. A new loop or call construct upstream needs one too | time limits |
| `src/core/UserModule.cc` | include, and one `evaluation_tick();` in `UserModule::instantiate` | time limits |
| `CMakeLists.txt` | `add_subdirectory(tests/agentic)` under `ENABLE_MCP` after the tests subdirectory | 8 |
| `src/glview/OffscreenContextGLX.cc` | bug fix, not a hook: all offscreen contexts share one X connection (`sharedDisplay()`, opened on first use, never closed) and each context frees its own colormap, window and GLX context. Reconnecting per context made captures fail at random under load. A candidate for upstream; drop this row if upstream takes it | fix |
| `README.md` | the "Agentic-OpenSCAD" section at the top | 8 |

Source hooks are wrapped in `#ifdef ENABLE_MCP` (`evaluation_tick()` inside its
header); the CMake ones in
`if(ENABLE_MCP)`. Since Stage V0 the classic GUI (`openscad_gui.cc`,
`MainWindow`, `TabManager`, `ParameterWidget`) is untouched and only
reachable with `--classic`; agent mode has its own window in
`src/mcp/viewer/`.

## Merge procedure

Merge at the end of a stage, never in the middle of one. Merge, do not
rebase: published history is never rewritten.

```bash
git remote add upstream https://github.com/openscad/openscad.git   # once
git fetch upstream
git switch agentic
git merge upstream/master
# resolve conflicts; the table above tells you which hunks are ours
git fetch . upstream/master:master       # fast-forward the mirror (refuses anything else)
git submodule update --init --recursive
cmake --build build && ./build/OpenSCADUnitTests
cmake --build build-headless && ./build-headless/OpenSCADUnitTests
./scripts/beautify.sh --check                     # checks every file in the tree
```

Then run the end-to-end agent test (Stage 8) before pushing both branches
(`git push github agentic master`, likewise for `hoder`).

## Rules

- Do not modify or delete upstream workflows under `.github/workflows/`; disable
  the ones you do not want in the fork's GitHub Actions settings instead.
- `tests/agentic/CMakeLists.txt` disables `render-cgal_example017` (upstream
  issue #5158, a CGAL face lost in non-experimental builds that shows up in the
  fork's CI binary). After a merge, drop that block if upstream fixed the issue.
- The upstream experimental AI Chat dock (`src/core/AIService.*`, `src/gui/ai/`)
  is left as is.
- Prefer adding a new file over editing an upstream one. When an upstream edit is
  unavoidable, keep it to a few lines that call into fork code.
