# Glyphscape: walkable Purdue campus

Build a map-aligned, walkable outdoor Purdue West Lafayette campus in the browser. Keep the C17 renderer, depth and silhouette rules, glyphs, and viewport behavior unchanged. First make the current viewer measurable, then bake and walk the Bell Tower to Engineering Fountain pilot, then measure and ship the static campus. Crowds, weather, and learned roofs are separate tracks, not prerequisites for campus coverage.

This is an execution plan, not approval to start any phase or publish a site. [PLAN.md](PLAN.md) remains the renderer plan. Phase IDs denote review units, not existing pull requests.

## Landing order

| Phase | Depends on | Result | Operator review before landing |
|---|---|---|---|
| CAMP-00 | Current viewer | Reproducible browser replay, local telemetry, and baseline | No interaction change |
| CAMP-01 | Current renderer and viewer | Pinned map input, coverage boundary, and a verified pilot route | Route, boundary, and data terms |
| CAMP-02 | CAMP-01 | A repeatable map-to-mesh bake with collision and path data | Landmark placement and silhouettes |
| CAMP-03 | CAMP-02 and CAMP-00 | Walkable Bell Tower to Engineering Fountain scene | First browser walk |
| CAMP-04 | CAMP-03 | Synthetic passing-period crowd on that route | Crowd timing and appearance |
| CAMP-05 | CAMP-04 | Day, night, and weather on one simulation clock | Weather readability and controls |
| CAMP-06 | CAMP-01 | Trained roof classifier and spatially held-out evaluation | Data rights, labels, and results |
| CAMP-07 | CAMP-03 and successful CAMP-06 | Blinded comparison of rule-based and ML roofs | Decide whether to ship the predictions |
| CAMP-08 | CAMP-03 | Baseline bake covering the approved outdoor campus | Coverage and connected routes |
| CAMP-08P | CAMP-08 | Static campus meets scale budgets; change submission or residence only if needed | Seam traversal, visual parity, and performance |
| CAMP-10S | CAMP-08P | Static campus release candidate | Release review; separate publication approval |
| CAMP-09 | CAMP-08P and CAMP-05 | Campus-wide weekday and weekend schedules | Passing periods across multiple areas |
| CAMP-10 | CAMP-09 | Simulation release candidate and reproducible asset build | Release review; separate publication approval |

```mermaid
flowchart LR
    B0[CAMP-00: replay and baseline] --> C
    A[CAMP-01: sources and route] --> B[CAMP-02: offline bake]
    B --> C[CAMP-03: walk]
    C --> H[CAMP-08: all campus assets]
    H --> P[CAMP-08P: verify and tune scale]
    P --> S[CAMP-10S: static release candidate]
    C --> D[CAMP-04: crowd]
    D --> E[CAMP-05: weather]
    E --> J[CAMP-09: full-day circulation]
    A --> F[CAMP-06: train and evaluate]
    C --> G[CAMP-07: roof comparison]
    F --> G
    P --> J
    J --> I[CAMP-10: release candidate]
```

Prioritize `CAMP-00 → CAMP-01 → CAMP-02 → CAMP-03 → CAMP-08 → CAMP-08P → CAMP-10S`. CAMP-00 and CAMP-01 can start independently. Simulation and ML are deferred from this track. CAMP-06 may later branch from CAMP-01 into `ml/`; CAMP-07 can rebake accepted roofs and rerun the same scale probes without blocking the static release.

## Contracts to keep

- **Pilot geography.** Start near the Bell Tower, follow the public pedestrian connection confirmed in CAMP-01, enter Purdue Mall, and end at the Engineering Fountain. Purdue places the Bell Tower by Hovde Hall and the fountain on Purdue Mall. Confirm the precise path from source geometry rather than inferring it from those descriptions. No teleport or invented shortcut on the reference walk.
- **Campus coverage.** Use the Purdue West Lafayette campus map to inventory named outdoor areas. Propose a boundary covering the academic core, residence areas, athletics, and Discovery Park, with a named connector checklist. Explicitly decide whether the airport, Purdue Research Park inset, and other outlying sites are in or out. Record disconnected public areas separately. Do not invent pedestrian connections, interiors, or access through restricted sites.
- **One coordinate system.** Preserve input coordinates and source IDs in the offline snapshot. Bake all meshes, paths, collision, and landmarks into a shared local metric frame with east as `+X`, up as `+Y`, and north as `+Z`. Record the projection and origin. Use a standard offline projection tool when the sources require it. Mark estimated heights and edits separately from surveyed or tagged data.
- **Offline bake, small runtime.** A Python tool reads a pinned GeoJSON extract and emits the existing triangulated OBJ format plus a small scene manifest. The manifest owns bounds, the spawn pose, landmark anchors, collision footprints, and a walk graph with metric edge lengths. Derive mesh walls and collision from the same footprints. Start with one mesh inside the current loader limits. Only add multiple resident chunks when coverage or measurement requires them. The browser fetches baked assets; it does not fetch map tiles, imagery, or a model at runtime.
- **Source priority.** Use authored landmark overrides and verified source tags before any prediction. Extrude the rest using a documented height rule and flat roofs as the baseline. Keep the Bell Tower and fountain recognizable by hand. The ML model can select a roof template for an eligible ordinary building; it cannot move a building or modify navigation.
- **Ownership.** The browser owns input, the world clock, route sampling, and loaded assets. Pass geometry and visible pedestrian positions to C/Wasm for depth and lighting. Keep allocation, file I/O, and Purdue-specific names out of `glyphscape.c`. Keep the observatory, beacon, and local OBJ viewer working.
- **Synthetic population.** Use published class time blocks if a reusable source is available, otherwise use a labeled synthetic timetable. Origins, destinations, people counts, and individual trips are synthetic. Do not ingest rosters, student IDs, personal timetables, or live locations. Weather starts with labeled simulated conditions, not a live feed.

## Sources and open checks

| Source | Use | Check before it enters the build |
|---|---|---|
| [Purdue printable campus map, August 2026](https://www.purdue.edu/campus-map/graphics/campusmap.pdf) and [landmark guide](https://www.purdue.edu/brand-studio/toolbox/campus-landmarks/) | Building names, anchor and boundary review, and coverage inventory | Reference only unless reuse terms permit more. Do not ship copied map tiles or photos by default. |
| [OpenStreetMap data and license](https://www.openstreetmap.org/copyright) | Candidate building footprints and pedestrian paths | Check campus completeness, access and grade-separation tags, and ODbL attribution and database distribution obligations. Keep derived map data and authored assets separately identifiable. |
| [Indiana imagery access](https://imagery.gio.in.gov/pages/access) and [Indiana orthoimagery catalog](https://registry.opendata.aws/in-imagery/) | Spot-check roofs and newer buildings. The state lists 2025 six-inch imagery and a one-foot stereo surface model for Tippecanoe County. | Verify exact tiles, dates, alignment, and product-specific terms. The surface model includes trees and buildings; do not use it as walking elevation. |
| [USGS 3DEP](https://www.usgs.gov/3d-elevation-program) | Bare-earth terrain for significant grades, if verified | Check local tile availability, acquisition dates, resolution, and vertical datum. Only compare with the surface model after aligning grids and datums. |

Record the URL, source date, exact extract or tile ID, coordinate system, license, and checksum for every input we use. A catalog entry proves a source exists; it does not prove adequate walkable coverage or a usable training set.

## Verification rules

Use a fixed camera pose replay and fixed **120×40 character grid** for diagnostics. At four by six depth samples per glyph, that is 115,200 samples, within the current 131,072-sample cap. This is a probe configuration, not a new viewer default. Pin the scene and route hashes, build flags, browser version, OS, viewport, and sample grid in each result. Keep the historical Canvas benchmark separate.

Separate cache-disabled cold load from warm replay. For an optimization claim, use 20 warm-up and 120 recorded frames per run, alternate baseline and candidate five times, and report each run’s p95 and the range. Mark a difference within run-to-run noise inconclusive. Use a short deterministic correctness replay for checks, not timing thresholds on unpinned CI hardware. Existing timing budgets are review targets on the pinned reference host, not measured FPS.

Time asset fetch and parse, visibility/submission, Wasm rasterization, contour generation, and DOM text assignment separately. DOM assignment does not include browser paint. Use a separate browser trace for style/layout/paint and presented-frame cadence during motion. For browser changes, run `make test`, `make web`, and affected Node checks. Keep a screenshot and the benchmark JSON for each browser review gate.

## CAMP-00: Baseline the current viewer

- [ ] **Depends on:** the current Wasm silhouette viewer. **Scope:** `web/viewer.js`, `tools/bench/`, browser replay fixtures, `Makefile`, and usage instructions.
- [ ] **Build:** one local command runs the real viewer on a pinned Chromium build using the Observatory walk and Taj Mahal orbit. Use the production draw path with opt-in diagnostics and no per-frame logging, collection service, or third-party telemetry. Output versioned JSON with cold first walkable frame, transferred bytes, stage p50/p95, submitted triangles, sample count, frame changes, failures, logical live/staging asset bytes, and reserved Wasm pages reported separately.
- [ ] **Result:** the same command and fixture can replay later campus routes. A warm replay with no rendered frames, errors, or mismatched fixture metadata is not a passing benchmark.
- [ ] **Unit:** pin expected frame count, camera poses, and a few nonblank frame hashes. Reject invalid metrics, scene-load failures, and a replay that never moves. Keep perf timing apart from deterministic correctness assertions.
- [ ] **Live:** run the existing viewer before and after instrumentation. Confirm frame parity at fixed poses, successful movement and orbit, and a JSON artifact with measured work. Check that the normal viewer does not collect diagnostics.
- [ ] **Perf:** capture an uninstrumented baseline with browser tracing first. In an alternating run on the same route, fail if opt-in instrumentation adds over **1 ms p95** CPU; spot-check the trace to distinguish assignment time from paint. Do not set a performance claim for Purdue until its replay exists.

## CAMP-01: Freeze the route and source inputs

- [ ] **Depends on:** current renderer and viewer. **Scope:** `campus/purdue/` source manifest, pinned route extract, coverage polygon, and anchor review notes; `tools/campus/` source checks.
- [ ] **Build:** freeze one bounded OSM extract with buildings, pedestrian paths, access, crossings, and bridge/tunnel/level metadata. Validate the Bell Tower route and audit named areas against Purdue’s map. Report footprint and path counts, missing heights, disconnected connectors, and map mismatches by area before choosing a runtime asset layout. Do not connect crossing centerlines without evidence of a shared junction and level.
- [ ] **Result:** approved boundary and named area checklist, pinned and attributable input, and a connected pilot route. Record gaps and which elevation tiles are actually usable. Mark uncertain access as unknown rather than filling holes by inference.
- [ ] **Unit:** reject missing source metadata, swapped coordinate axes, disconnected anchors, and a fixture where paths cross at different levels.
- [ ] **Live:** compare the exported pilot with the official campus map. Pass when the operator can trace the Bell Tower, intermediate connection, Purdue Mall, and fountain in the expected order and identify any source gap.
- [ ] **Perf:** there is no route validator on trunk. Measure a local read of the pinned pilot as a floor. Fail if local validation takes over **2 s** on the reference machine or the normalized pilot input exceeds **2 MiB**. Do not count network download time in this limit.

## CAMP-02: Bake the pilot from map data

- [ ] **Depends on:** CAMP-01. **Scope:** `tools/campus/`, `campus/purdue/`, `web/scenes/purdue/`, and compiler tests.
- [ ] **Build:** convert building polygons and path geometry into a metric OBJ and scene manifest. Use a vetted offline polygon triangulator if the inspected rings need concave polygons or holes. Do not fill holes, drop malformed features, or accept unsupported geometry silently. Use a flat terrain plane where the pilot supports it. Author low-poly Bell Tower and fountain overrides from references; use derived footprints and documented heights for surrounding buildings.
- [ ] **Result:** one reproducible bake produces both scene and walking data. `./glyphscape --obj` can render the generated mesh before there is a Purdue browser scene.
- [ ] **Unit:** test concavity, a courtyard hole, units and axis orientation, a bad ring, source height precedence, aligned collision walls, and stable output for identical inputs.
- [ ] **Live:** render the pilot OBJ from a tower-side and fountain-side viewpoint through the native core or existing OBJ viewer. Pass if the source map and inspection frames agree on placement and the two landmarks have distinguishable silhouettes.
- [ ] **Perf:** no compiler exists on trunk. Measure the frozen input read time first. Fail if a cached pilot bake takes over **5 s**, or if the result exceeds the existing limits of **1 MiB per OBJ, 20,000 positions, or 20,000 triangles**. Simplify background geometry rather than relaxing the loader blindly.

## CAMP-03: Walk the real route in the viewer

- [ ] **Depends on:** CAMP-02 and CAMP-00. **Scope:** `web/viewer.js`, `web/viewer.c`, `web/walk.mjs`, `web/index.html`, campus assets, movement and browser tests, and `README.md`.
- [ ] **Build:** add Purdue to the scene picker. Load its mesh in world coordinates and drive walking collision from scene data rather than the observatory’s hard-coded bounds. Use a camera radius and test movement against footprint edges. Keep fullscreen layout, glyph rules, controls, and OBJ orbit mode unchanged.
- [ ] **Result:** start outside the Bell Tower and walk to the Engineering Fountain without changing scenes.
- [ ] **Unit:** cover wall and corner collisions, legal gaps, route reset, out-of-bounds movement, and an invalid manifest that leaves the previous scene usable.
- [ ] **Live:** the operator walks both directions and recognizes both landmarks without a map. Try walking through a building and across a legal opening. Check the observatory and local OBJ modes afterward.
- [ ] **Perf:** record the trunk observatory replay and the native pilot inspection result first. Freeze the browser pilot replay for later phases. Fail if pilot combined CPU p95 exceeds **30 ms** or the identical observatory probe regresses more than **15%** with the same settings.

## CAMP-04: Simulate a passing period

- [ ] **Depends on:** CAMP-03. **Scope:** `web/` simulation, controls and generic depth-tested pedestrian drawing; `campus/purdue/` schedule preset; deterministic simulator tests.
- [ ] **Build:** generate trips from a seeded demand profile with departures around one passing period. Reuse paths between the same origins and destinations; use shortest-path search only where the pilot graph branches. Precompute cumulative segment lengths. Sample each trip by elapsed time and walking speed so seeking does not replay the whole day. Offset lanes inside verified path widths. Do not add a steering solver for the first crowd. Draw a cheap depth-tested silhouette per visible pedestrian. Keep the simulation independent of frame rate and visibility; a person must not disappear simply because the player looks away.
- [ ] **Result:** the route looks quiet, busy, then quiet again when seeking before, during, and after class change. Controls identify the simulation and any synthetic schedule.
- [ ] **Unit:** fixed seed and time give the same agents and positions in either seek direction. No route crosses a solid footprint. A disconnected destination is rejected. Verify counts rise and fall and a solid occluder hides a pedestrian.
- [ ] **Live:** view the same walkway five minutes before the peak, at the peak, and five minutes after. Pass if the crowd forms, follows believable routes, clears, and does not block player movement or appear through walls.
- [ ] **Perf:** record CAMP-03’s fixed replay first. Run the same route with **64 active pedestrians** at the peak. Fail above **3 ms p95** for simulation and pedestrian preparation or **33.3 ms p95** for total CPU work. Report the peak active and drawn counts separately.

## CAMP-05: Add weather to the simulation clock

- [ ] **Depends on:** CAMP-04. **Scope:** `web/` clock, lighting controls and weather presentation; weather tests and `README.md`.
- [ ] **Build:** use the same clock for sky light, sun direction, class changes, and weather. Provide reproducible clear, overcast, and rain presets. Convey rain with a bounded glyph overlay and lighting changes, not a weather API or fluid simulation. Keep rain and sky effects separate from collision and routes. Reuse the static shadow map when the light parameters and shadow casters have not changed.
- [ ] **Result:** the same authored route supports bright daylight, overcast, rain, and night without loading another model or reducing glyph density.
- [ ] **Unit:** fixed seed and clock give the same weather sample after seeking backward. Rain does not affect collision or route progress. Night has no direct sun. Scrubbing within an unchanged light state does not rebuild the shadow map.
- [ ] **Live:** compare the same tower and fountain views at noon, under rain, and at night, then move through each state. Pass if conditions are recognizable, paths and people stay legible, and returning to a preset recovers the same view at a fixed camera.
- [ ] **Perf:** record CAMP-04 with the same scene, input replay, and count. Fail if the additional weather draw costs over **2 ms p95** or if the combined weather and crowd replay exceeds **33.3 ms p95**. Include day-to-night transitions in the probe instead of timing only the cached state.

## CAMP-06: Train and evaluate the roof classifier

- [ ] **Depends on:** CAMP-01. **Scope:** `ml/` data recipe, labels, split manifest, training code and evaluation; no viewer changes or runtime model dependency.
- [ ] **Build:** align small, licensed RGB crops to known building footprints. Label `flat`, `gabled`, or `hipped` from reviewed imagery or an independently checked height product. Exclude mixed, occluded, demolished, or ambiguous examples instead of inventing ground truth. Record provenance and audit class balance. Hold out geographic blocks; keep neighboring crops of the same building, alternate years, and augmentation variants in one split. Train a small CPU-first CNN in Python. Compare against an always-flat predictor and a cheap footprint-only baseline. Use validation, not test, to choose the confidence cutoff. Keep raw imagery out of the browser build.
- [ ] **Result:** a repeatable training run produces a checkpoint, a confusion matrix, held-out predictions, and coverage versus precision. A negative result still produces an experiment report. If source terms or the label count fail, stop before calling a model trained or evaluated.
- [ ] **Unit:** reject overlapping split groups, repeated building IDs across splits, invalid classes, out-of-bounds crops, and predictions that overwrite tagged or authored roofs. Test a cold start from the pinned training recipe.
- [ ] **Live:** inspect held-out crops and overlays at their real ground scale. Require **at least 15 held-out examples per class**, from blocks not used in training. To advance to CAMP-07, require macro-F1 at least **0.10 absolute** above the stronger baseline and **80% precision on accepted predictions at 25% or greater coverage**. Report the sample counts and class failures; do not present those thresholds as statistical certainty.
- [ ] **Perf:** record the footprint baseline’s time on the same crops before training. Cap the experiment at **100,000 parameters**, **20 minutes** for one CPU training run on the reference host, and **2 s** to score a fixed set of 100 cached crops. Do not add a GPU, cloud spend, or browser inference to make the first experiment pass.

## CAMP-07: Decide whether learned roofs belong in the world

- [ ] **Depends on:** CAMP-03 and passing CAMP-06. **Scope:** the bake step in `tools/campus/`, roof prediction manifest, browser comparison fixtures, and the evaluation report.
- [ ] **Build:** feed accepted predictions into the offline bake as roof-template choices. Keep the original height and footprint rules, collision, and graph. Do not let the model override an authored or tagged roof. Generate rule-based and predicted variants from the same map snapshot. No runtime ML toggle is required in the release build.
- [ ] **Result:** a review can see whether learned roofs matter in actual Glyphscape, not just in a classification table.
- [ ] **Unit:** low-confidence records keep the flat baseline. The same prediction manifest produces the same geometry. Colliders, source anchors, and route connectivity match between the two bakes.
- [ ] **Live:** compare six fixed route viewpoints at the unchanged glyph density, with variant labels hidden and order mixed. Approve the learned roofs only if at least four views are visibly more faithful to the reference and none introduces an obvious landmark or adjacent-building error. If there is no visible win, keep the rule-based scene and retain the training report.
- [ ] **Perf:** record the rule-based bake and same camera replay first. Reject the learned bake if it adds more than **15%** triangles or **10%** CPU p95 on the fixed route, exceeds the pilot asset cap, or breaks the **33.3 ms** overall CPU gate.

## CAMP-08: Bake the full static campus

- [ ] **Depends on:** CAMP-03. **Scope:** `campus/purdue/`, `tools/campus/`, generated assets, world loading and generic mesh submission only as required, and route fixtures.
- [ ] **Build:** expand the offline bake to the approved boundary. Extrude tagged footprints and use documented height estimates for the rest; hand-model only key landmarks. Use checked bare-earth elevation where grades affect walking. Derive ground height, collision, and the walk graph from the same scene data. Preserve source IDs and public access. Try one mesh if it fits; otherwise emit spatial chunks in shared coordinates, start with all resident and all submitted, and retain stable face IDs in a shared depth pass. Do not raise the OBJ cap indiscriminately or require in-browser map parsing.
- [ ] **Result:** static coverage of every approved outdoor area, with a named inventory of exclusions, source gaps, approximate geometry, and disconnected public locations. No crowds, weather, or ML required.
- [ ] **Unit:** replay the bake twice and match asset hashes. Check collision alignment, route connectivity, chunk seams, grade-separated paths, and duplicate source IDs. Keep render-irrelevant geometry out of the runtime payload.
- [ ] **Live:** traverse each approved connector and visit each named area. Freeze one dense long-sightline replay and one rapid turn and return across a boundary. Pass if landmarks remain recognizable and collision matches the visible world.
- [ ] **Perf:** run CAMP-00 against the pilot and then the full world. Record a rejected single-OBJ load as a failed baseline if the cap blocks it. Record the all-submitted baseline before culling or streaming. Exceeding a budget here is evidence for CAMP-08P, not a reason to shrink the world or the glyph grid.

## CAMP-08P: Meet the fixed-grid scale budgets

- [ ] **Depends on:** CAMP-08. **Scope:** measured bottlenecks in world loading, generic submission, or browser presentation; tests and replay reports. Keep the C core independent of Purdue, file I/O, and variable glyph quality.
- [ ] **Build:** if submission dominates, compare all-submitted against conservative bounding-box frustum culling with the same resident set. Clear depth once per frame and keep face IDs stable across chunks. If cold load or world residency exceeds budget, test prefetch plus a bounded neighborhood around the player, including behind them. Separate load and eviction radii. Keep collision valid independently of camera direction. If contours or paint dominate, profile that stage before touching world loading. Skip any optimization not justified by the baseline.
- [ ] **Unit:** require frame parity for the same poses and assets, including a cross-chunk occluder. If streaming is added, test late and missing chunks, bounded residency including staging, turns, and no movement into unloaded collision.
- [ ] **Live:** walk and turn through the dense and boundary routes with cold starts and a return trip. Pass if there are no disappearing walls, visible seam holes, or unsafe steps. Verify the original viewer and OBJ imports still work.
- [ ] **Perf:** compare against the corresponding CAMP-08 replay. Require **≤33.3 ms p95** combined frame CPU, **≤8 MiB** transferred before the first walkable frame, and **≤128 MiB** peak tracked world geometry and navigation memory including staging. Report reserved Wasm memory and presentation cadence separately. Keep an optimization only if its intended metric improves beyond noise without a material regression elsewhere.

## CAMP-10S: Deliver the static campus

- [ ] **Depends on:** CAMP-08P. **Scope:** static bundle, source attribution, reproducible build instructions, and release smoke checks.
- [ ] **Unit:** build from the pinned inputs and verify checksums, manifest references, and attribution.
- [ ] **Live:** serve the static bundle locally. Load Purdue in Chromium and Firefox, traverse a seam, then open a local OBJ without uploading it.
- [ ] **Perf:** compare against CAMP-08P and keep its budgets. On the pinned cold test at 50 Mbps and 50 ms RTT, first walkable input must be usable within **4 s**. No hosted publication without separate approval.

## CAMP-09: Extend circulation through the day

- [ ] **Depends on:** CAMP-08P and CAMP-05. **Scope:** aggregate demand profiles in `campus/purdue/`, schedule indexing and clock controls in `web/`, and simulator replays.
- [ ] **Build:** expand the pilot to multiple class blocks, overnight quiet periods, and a separate weekend profile. Pin the published term and time block source if available; otherwise keep all times labeled synthetic. Set trip demand across connected campus areas. Index trips by time window and reuse routes between repeated destinations. Do not run pathfinding every frame or tie departure times to chunk loads.
- [ ] **Result:** a whole-day scrub changes activity across campus, with distinguishable weekday passing periods and quiet hours.
- [ ] **Unit:** check multiple class blocks, the midnight wrap, weekday versus weekend, stable arrivals and departures after backward seeks, and continuity on trips that cross loaded areas.
- [ ] **Live:** sample a morning peak, a later passing period, and late night from two different areas. Pass if crowds start and finish on connected paths, the two peaks are distinguishable, late night is quieter, and the same time and place produces the same crowd after seeking.
- [ ] **Perf:** record the CAMP-08 dense route with the pilot demand first. Freeze a stress fixture with **256 simultaneously active trips** across the covered regions. Fail above **4 ms p95** for schedule sampling and pedestrian preparation or **33.3 ms p95** total CPU on the dense replay. Report total, active, and drawn trip counts.

## CAMP-10: Prepare a static release candidate

- [ ] **Depends on:** CAMP-09. **Scope:** `Makefile`, release build tooling, asset attribution, `README.md`, and smoke tests. No hosted rollout without explicit approval.
- [ ] **Build:** produce a static bundle with the same C/Wasm core, campus assets, version-matched manifest, and visible data credits. Separate code and authored art from derived data packages as their terms require. Include source and license links, selected-model status, controls, coverage boundaries, and what is simulated. Confirm local OBJ imports still stay on-device. Provide a clean rebuild path without browser or ML dependencies in the native build.
- [ ] **Result:** a reviewer can serve the bundle locally, walk the campus, and understand which features are measured, approximate, or synthetic. Preserve a previously verified bundle for rollback if publication is later approved.
- [ ] **Unit:** check generated asset paths, checksums, attribution links, stale manifest rejection, runtime dependency isolation, and a load failure that keeps the controls usable.
- [ ] **Live:** serve a clean build with caching disabled. Load Purdue directly, walk across a seam, scrub day and weather, select the observatory, and open a local OBJ. Repeat the entry scenario in Chromium and Firefox. Check keyboard controls and viewport coverage at desktop and phone widths. Use a visible disclosure where movement requires a keyboard.
- [ ] **Perf:** compare the local bundle with CAMP-09 on the same replay. On a cold local static serve at 50 Mbps and 50 ms RTT, fail if initial route input is not usable within **4 s**. Fail if the warm dense-route replay exceeds **33.3 ms p95** or regresses more than **10%**. Record browser versions, settings, and transferred bytes.

## Stop points

- After **CAMP-00**, review the reproducible baseline before changing the renderer or loading.
- After **CAMP-03**, review the first map-aligned walk. Fix geography or readability before expanding.
- After **CAMP-08**, review full static coverage and the measured bottleneck before approving any optimization.
- After **CAMP-10S**, hand over the verified static campus. Population, weather, and learned roofs are separate decisions.
- After **CAMP-10**, hand over the simulation release candidate plus verification evidence. If publication is approved, publish that exact bundle to a static host, rerun the entry and import smoke checks there, and restore the previous bundle if either fails.

Unproven: the approved boundary, actual path and footprint coverage, usable elevation tiles, full-world asset size, and which stage limits the current and campus replays. No implementation or timing run is implied by this plan.
