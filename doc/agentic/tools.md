# Agentic-OpenSCAD tool reference

Generated from `tools/list` of `openscad --mcp-stdio` (41 tools). Arguments marked * are required. Every project-scoped tool accepts an optional `project` argument (the project folder); it defaults to the current project.

## Hints for clients

Every tool carries the four MCP annotations, so that a client can approve
harmless calls by itself and ask about the others. They describe the tool as
a whole, not one call: `view_capture` counts as writing because `path` can
replace an image.

| Tools | `readOnlyHint` | `destructiveHint` | `idempotentHint` | `openWorldHint` |
|---|---|---|---|---|
| `version` `status` `project_list` `project_info` `file_list` `file_read` `check` `preview` `render` `ast_dump` `csg_tree_dump` `csg_products_dump` `log_get` `camera_get` `geometry_info` `printability_check` `params_get` `params_presets_list` `library_installed` `library_files` `library_registry_list` `docs_search` `docs_page` `docs_builtin` `docs_status` | true | false | true | false |
| `library_catalog` | true | false | true | true |
| `project_open` `project_set` `camera_set` `view_options` `params_set` | false | false | true | false |
| `export` `view_capture` `params_preset_save` `file_rename` `file_delete` `library_remove` | false | true | true | false |
| `file_write` | false | true | false | false |
| `library_install` | false | true | false | true |
| `library_registry_add` `docs_update` | false | false | false | true |

## Output schemas

These tools carry an `outputSchema` that describes `structuredContent`:
`project_open` `project_info` `file_list` `file_read` `file_write` `check`
`preview` `render` `view_capture` `geometry_info` `printability_check`
`export` `params_get` `params_set`. The other tools reply with structured
content too, but have no schema, which keeps the tool list small.

A field is required only when every reply has it. Replies can have fields that
the schema does not name, and later versions can add more. An error can have
structured content as well: after a conflict, `file_write` reports `path`,
`currentVersion` and `baseVersion`, so its schema requires only `path`.

## Time limits and cancelling

`timeoutSeconds` covers the script, the geometry and, for `view_capture`,
drawing the model. A compile that runs out of time reports `timedOut: true`
and an error message; a capture fails.

A client can also stop a call with `notifications/cancelled`. Over HTTP it
sends that on a second connection, with the token the call was made with.

- A compile stops and reports `cancelled: true`; a capture fails. The next
  call can follow at once.
- A call that still waits for its turn is not carried out.
- Other calls, such as a file write or a download, run to their end.
- Over stdio a cancelled call gets no reply, as MCP asks. Over HTTP every
  request gets one. Closing the connection does not cancel a call.

Both are checked between steps: function calls, loop iterations and nodes of
the geometry tree. One long step runs to its end first, so a `minkowski()` or
the conversion of a very detailed mesh can take much longer than the limit.
Where a hard limit is needed, end the process.

## Progress

A client that puts a `progressToken` in a request's `_meta` gets
`notifications/progress` while the geometry of a `preview`, `render` or dump
is evaluated: the number of finished nodes and their total, at most once a
second. Nodes take different amounts of time, so this is not a share of the
time. The script itself, which runs first, has no known total and reports
nothing.

Over HTTP the reply becomes a `text/event-stream` with the notifications and
then the result, if the client accepts that type and the call lasts long
enough to report something. Otherwise it is one JSON body.

## Project and session

### `version`

Report the OpenSCAD version, the MCP server name and protocol version, and the run mode.


### `status`

Report the run mode, the open projects and which one is current.


### `project_open`

Open a folder as a project (creating .openscad-project.json if missing) and make it the current project. In GUI mode this shows the project in a window. Returns the project info.

| argument | type | description |
|---|---|---|
| `path`* | string | Absolute path of the project folder (must exist). |

### `project_list`

List the open projects.


### `project_info`

Describe a project: root folder, main file, and the contents of .openscad-project.json.


### `project_set`

Change project settings in .openscad-project.json: the main file (the one previewed and rendered by default) and autoPreview (GUI: preview after each write to the main file).

| argument | type | description |
|---|---|---|
| `autoPreview` | boolean |  |
| `main` | string | Main .scad file, relative to the root. |

## Files

### `file_list`

List the files of the project (paths relative to the project root) with size and version. Hidden entries are skipped unless includeHidden is set.

| argument | type | description |
|---|---|---|
| `dir` | string | Sub-folder to list; default is the project root. |
| `includeHidden` | boolean | Default false. |
| `recursive` | boolean | Default true. |

### `file_read`

Read a project file. Returns the content (or a window of lines when startLine/lineCount are given) and the file version to pass as baseVersion to file_write.

| argument | type | description |
|---|---|---|
| `lineCount` | integer | Number of lines to return. |
| `path`* | string | File path relative to the project root. |
| `startLine` | integer | First line (1-based). |

### `file_write`

Create or replace a project file. Pass either `content` (the whole file) or `edits` (exact text replacements applied in order; each `old` must occur exactly once unless replaceAll). Pass `baseVersion` from file_read to fail safely if the file changed meanwhile. The viewer shows the file with the changed lines highlighted.

| argument | type | description |
|---|---|---|
| `baseVersion` | string | Version the edit is based on. |
| `content` | string | Whole new content. |
| `edits` | array |  |
| `path`* | string | File path relative to the project root; folders are created. |

### `file_rename`

Rename or move a project file (the target must not exist).

| argument | type | description |
|---|---|---|
| `from`* | string | Current path relative to the project root. |
| `to`* | string | New path relative to the project root. |

### `file_delete`

Delete a project file.

| argument | type | description |
|---|---|---|
| `path`* | string | File path relative to the project root. |

## Compiling

### `check`

Parse a file without evaluating it. Fast syntax check; returns parser errors with line and column.

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |

### `preview`

Evaluate a file the way F5 does: parse, run the script and build the CSG tree. Returns every message of the run (errors, warnings, echo output) with file/line, counts and timing. In GUI mode the result is shown in the 3D view.

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |
| `timeoutSeconds` | number | Seconds before evaluation is cancelled. Default 120. See [Time limits and cancelling](#time-limits-and-cancelling). |

### `render`

Evaluate a file the way F6 does: full geometry evaluation. Slower than preview but yields the final mesh; the result includes a geometry summary (dimension, facets, bounding box) besides the messages. In GUI mode the mesh is shown in the 3D view.

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |
| `timeoutSeconds` | number | Seconds before evaluation is cancelled. Default 120. See [Time limits and cancelling](#time-limits-and-cancelling). |

### `ast_dump`

Return the parsed abstract syntax tree of a file as OpenSCAD source text.

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |

### `csg_tree_dump`

Evaluate a file and return the resulting CSG tree (the .csg export: every primitive with its resolved parameters and transforms).

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |
| `timeoutSeconds` | number | Seconds before evaluation is cancelled. Default 120. See [Time limits and cancelling](#time-limits-and-cancelling). |

### `csg_products_dump`

Evaluate a file and return the normalized CSG products (the .term export) used for preview.

| argument | type | description |
|---|---|---|
| `file` | string | File to compile, relative to the project root. Defaults to the project's main file. |
| `timeoutSeconds` | number | Seconds before evaluation is cancelled. Default 120. See [Time limits and cancelling](#time-limits-and-cancelling). |

### `log_get`

Return OpenSCAD's log messages with sequence numbers greater than `since` (all modes, all projects), oldest first. Use the last `seq` you saw to page.

| argument | type | description |
|---|---|---|
| `limit` | integer | Default 500. |
| `since` | integer | Default 0. |

## View, captures, geometry, export

### `camera_get`

Return the current camera: vpt (target), vpr (rotation), vpd (distance), fov, projection. A fitted camera is reported as fitted to the last previewed or rendered model.


### `camera_set`

Change the camera. Any subset of preset, vpt, vpr, vpd, fov, projection and viewAll may be given; a preset or viewAll fits the model into view, and the view stays fitted until vpt or vpd is set. Returns the new camera; run preview or render first to get the fitted vpt and vpd.

| argument | type | description |
|---|---|---|
| `fov` | number | Field of view in degrees (as $vpf). |
| `preset` | string (back, bottom, diagonal, front, iso, left, right, top) | Named orientation; fits the whole model into view. |
| `projection` | string (perspective, orthogonal) |  |
| `viewAll` | boolean | Fit the whole model into view. |
| `vpd` | number | Distance (as $vpd). |
| `vpr` | array | Rotation in degrees (as $vpr). |
| `vpt` | array | Camera target (as $vpt). |

### `view_options`

Get or set view options: edges, axes, crosshairs, scales, colorScheme, and the view mode (preview = F5 look, render = F6 mesh, thrownTogether). Without arguments it only reports the current values and the available color schemes.

| argument | type | description |
|---|---|---|
| `axes` | boolean |  |
| `colorScheme` | string | One of the names reported by view_options. |
| `crosshairs` | boolean |  |
| `edges` | boolean |  |
| `mode` | string (preview, render, thrownTogether) |  |
| `scales` | boolean | Scale markers on the axes. |

### `view_capture`

Capture PNG images of the model from one or more views and return them as image content. The images are always drawn offscreen from the session's last preview or render with the agent's camera, in viewer and headless mode alike (preview or render look). Use render mode after `render` to see the final mesh. Edge/axis/color overrides apply to the capture only.

| argument | type | description |
|---|---|---|
| `axes` | boolean |  |
| `colorScheme` | string | One of the names reported by view_options. |
| `crosshairs` | boolean |  |
| `edges` | boolean |  |
| `height` | integer | Default 600. |
| `keep` | boolean | Keep the last captured view's camera afterwards. |
| `mode` | string (preview, render, thrownTogether) | What to draw; default is the current view mode. |
| `path` | string | Also save the image to this .png file, relative to the project root. An existing file is replaced. Needs exactly one view. |
| `scales` | boolean | Scale markers on the axes. |
| `timeoutSeconds` | number |  |
| `views` | array | Views to capture: "current", a preset name (top, bottom, left, right, front, back, diagonal/iso), or a camera spec object (optionally with a name). Default ["current"]. |
| `width` | integer | Default 800. |

### `geometry_info`

Statistics of the last rendered geometry (call render first): dimension, bounding box, facet and vertex counts, manifoldness, volume and surface area (3D) or area and contours (2D).


### `printability_check`

Measure what matters for 3D printing in the last rendered geometry (call render first), built upwards along Z with its lowest point on the bed: the area touching the bed, the overhangs, surfaces that lean out from the vertical by more than overhangAngle (bridges between two supports included), and walls thinner than minWall. Walls are measured at 20000 points spread over the surface, so a small thin spot can be missed. Lengths in mm, areas in mm2.

| argument | type | description |
|---|---|---|
| `minWall` | number | Report walls thinner than this. Default 0.8. |
| `overhangAngle` | number | Degrees a surface may lean out from the vertical (0 = wall, 90 = flat ceiling) before it is reported. Default 45. |
| `timeoutSeconds` | number | Default 60. |

The reply has:

- `bedContactArea`.
- `overhangs`: the total `area`, the number of connected `regions` and the 20
  `largest`, each with `area`, `steepestAngle` and `boundingBox`.
- `walls`: the `thinnest` wall measured, with its `thickness` and `position`,
  whether or not it is below the limit; and what is below it: `thinArea`, the
  number of `regions` and the 20 `largest`. The two sides of a wall are
  separate regions. Areas are estimates: each point stands for
  `areaPerSample`, and a thin spot smaller than that can be missed.

A wall is measured straight inwards from one side to the other, where the two
sides face away from each other within 30 degrees, so ordinary edges are not
reported. Knife edges are. A wall less than 1 % under the limit is accepted,
since round walls are made of flat facets.

The model must be 3D and closed (`manifold: true` in `geometry_info`). It is
measured as it stands: rotate it in the script to check another orientation.

### `export`

Write the last rendered geometry (call render first) to a file inside the project. Formats: stl (ascii), binstl, obj, off, wrl, 3mf, pov (3D); svg, dxf, pdf (2D); png (image of the current camera). Options use OpenSCAD's export settings, e.g. {"export-pdf/paper-size": "a4"}.

| argument | type | description |
|---|---|---|
| `format`* | string (stl, asciistl, binstl, obj, off, wrl, 3mf, pov, svg, dxf, pdf, png) |  |
| `options` | object | Export settings as section/key: value. |
| `path`* | string | Target path relative to the project root. |

## Customizer

### `params_get`

List the customizer parameters a file declares (top-level assignments with their customizer comments: caption, group, range/step or options) with their current values, the active overrides and the preset names.

| argument | type | description |
|---|---|---|
| `file` | string | File relative to the project root; defaults to the project's main file. |

### `params_set`

Set customizer parameter values for a file (numbers, booleans, strings or vectors by parameter name), select a saved preset, or reset to the design defaults. The values apply to the next preview/render; in GUI mode the Customizer panel shows them. Returns the params_get reply with only the parameters that were given or whose value changed; full: true lists them all.

| argument | type | description |
|---|---|---|
| `file` | string | File relative to the project root; defaults to the project's main file. |
| `full` | boolean | List every parameter in the reply. Default false. |
| `preset` | string | Preset to load before applying values. |
| `reset` | boolean | Drop all overrides first. |
| `values` | object | Parameter name to value. |

### `params_presets_list`

List the customizer presets stored next to a file (<file>.json) with their values.

| argument | type | description |
|---|---|---|
| `file` | string | File relative to the project root; defaults to the project's main file. |

### `params_preset_save`

Save the current parameter values as a named preset in <file>.json (replacing a preset of the same name).

| argument | type | description |
|---|---|---|
| `file` | string | File relative to the project root; defaults to the project's main file. |
| `name`* | string |  |

## Libraries

### `library_catalog`

List the OpenSCAD libraries available for installation (bundled registry seeded from openscad.org plus the project's registries) with description, repository, docs URL and the include/use line to write. `installed` tells whether the project already has it.

| argument | type | description |
|---|---|---|
| `query` | string | Substring of name or description. |

### `library_installed`

List the libraries installed in the project's libraries folder.


### `library_install`

Install a library into <project>/libraries/<name> so `use <name/file.scad>` works. `library` is a catalog name (e.g. BOSL2), a git repository URL on GitHub/GitLab/Codeberg (archive download) or elsewhere (git clone), or a zip (https URL or a path inside the project). Only https downloads are allowed. Reinstalls if already present.

| argument | type | description |
|---|---|---|
| `dirName` | string | Folder name under libraries/. |
| `library`* | string | Catalog name, repository URL or zip. |
| `ref` | string | Branch or tag; default main/master. |

### `library_remove`

Remove an installed library folder and forget it in the project config.

| argument | type | description |
|---|---|---|
| `name`* | string |  |

### `library_files`

List the files of an installed library. With `describe`, parse its .scad files and report the top-level modules and functions with their parameter names (use `filter` to narrow to a file).

| argument | type | description |
|---|---|---|
| `describe` | boolean |  |
| `filter` | string | Substring of the file path. |
| `name`* | string |  |

### `library_registry_list`

List the library registries the project consults.


### `library_registry_add`

Add a registry (https URL or project-relative path of a JSON file with {"name", "libraries": [{name, repository, description, ref, docs, usage, sha256}]}) to the project; its entries extend or override the bundled catalog. An entry's sha256 is checked against its downloaded archive.

| argument | type | description |
|---|---|---|
| `location`* | string |  |

## Documentation

### `docs_search`

Search the OpenSCAD documentation: builtin reference (signatures and semantics), the offline User Manual and cheat sheet (downloaded once with docs_update), and the README/markdown files of the project's installed libraries. Returns ranked hits with snippets; read a hit with docs_page.

| argument | type | description |
|---|---|---|
| `limit` | integer | Default 8. |
| `query`* | string |  |
| `scope` | string (all, manual, cheatsheet, builtins, libraries) |  |

### `docs_page`

Read a documentation page by id: 'builtins' (all builtins), 'builtins/<name>', 'cheatsheet', 'manual' (list of pages), 'manual/<Page>' (e.g. manual/Primitive_Solids) or 'library/<name>/<file>' for an installed library's documentation.

| argument | type | description |
|---|---|---|
| `id`* | string |  |
| `maxChars` | integer | Default 40000. |

### `docs_builtin`

Reference for one builtin module, function, keyword or special variable: call signatures, a summary of its semantics, and the best matching manual sections.

| argument | type | description |
|---|---|---|
| `name`* | string |  |

### `docs_status`

Report what documentation is available locally and where it is cached.


### `docs_update`

Download the offline User Manual and the cheat sheet from openscad.org into the local cache (network access) and rebuild the search index. Needed once before manual searches work.

| argument | type | description |
|---|---|---|
| `force` | boolean | Re-download even if cached. |

## Resources

- `openscad://docs/builtins`: Signatures and semantics of every builtin module, function and special variable
- `openscad://docs/cheatsheet`: The openscad.org cheat sheet as text (after docs_update)
- `openscad://docs/manual`: List of the offline manual pages (after docs_update)
- `openscad://docs/manual/{page}`: One page of the offline User Manual
- `openscad://docs/builtins/{name}`: Signatures and semantics of one builtin
- `openscad://library/{name}/{file}`: README or markdown file of an installed library

## Prompts

- `openscad-language-rules`: Rules of the OpenSCAD language that commonly trip up generated code
- `openscad-workflow`: How to iterate on a model with this server's tools
- `library-usage` (name): How to use a library from the catalog (include line, docs, README excerpt when installed)
