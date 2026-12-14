# Glyphscape: native ASCII 3D renderer

For the next track, see the [Purdue campus plan](CAMPUS_PLAN.md). This file records the renderer milestones.

Build a C17 software renderer that turns indexed 3D meshes into a grid of ASCII glyphs and, when enabled, colors. Prove that the same renderer handles unrelated models. The finished demo opens an imported model in a browser and lets you move the camera and scrub from day to night. A campus is one possible scene, not a renderer requirement.

**Stack.** C17 and the standard library, with `libm` where the toolchain requires it. A small Makefile drives the native build. Start with a native executable that writes one plain ASCII frame. Build the browser target with Clang and `wasm-ld`, and draw the glyphs with Canvas 2D and plain JavaScript. No graphics framework, editor, or engine runtime. Web tooling must not become a native build dependency.

**Core contract.** The caller owns an indexed triangle mesh, instance transforms, camera, cell dimensions and aspect ratio, and output/scratch buffers. The renderer writes a frame into those buffers without allocating during steady-state rendering. It owns visibility and shading, not windowing, input, or file I/O. Empty cells and shadowed surfaces are distinct. Add color output when PR-2 needs it.

## Landing order

| PR | Branch from | Files it may touch | Operator review before merge |
|---|---|---|---|
| PR-1: Native rasterizer | Trunk; independent | `Makefile`, `glyphscape.h`, `glyphscape.c`, `demo.c`, `test_renderer.c`, `bench.c` | Yes: first native frames |
| PR-2: Lighting and color | Trunk after PR-1 | PR-1 files | Yes: visible lighting and shadow |
| PR-3: External meshes | Trunk after PR-2 | `Makefile`, `mesh.h`, `mesh.c`, `demo.c`, `test_mesh.c`, `tests/fixtures/` | Yes: model input and errors |
| PR-4: Browser viewer | Trunk after PR-3 | `Makefile`, `web/`, `README.md` | Yes: grid density and legibility |
| PR-5: Explore and relight | Trunk after PR-4 | `web/`, `README.md` | Yes: navigation and time controls |
| PR-6: Rename & core cleanup | Trunk after PR-5 | `Makefile`, `ttyworld.{h,c}`, `demo.c`, `bench.c`, `test_*.c`, `web/`, `README.md`, `AGENTS.md` | Yes: clean rename + green native/WASM build |
| PR-7: Sub-cell shape matching & FG/BG color | Trunk after PR-6 | `ttyworld.{h,c}`, `font_shapes.h`, `tools/font_bake.py`, `demo.c`, `test_renderer.c`, `web/` | Yes: shape-matched filled ASCII + dual color |
| PR-8: Depth & atmosphere (SSAO, fog, bloom) | Trunk after PR-7 | `ttyworld.{h,c}`, `demo.c`, `test_renderer.c`, `web/` | Yes: depth separation, crevice AO, bloom halos |
| PR-9: Material grammars & world-space ASCII | Trunk after PR-8 | `ttyworld.{h,c}`, `mesh.{h,c}`, `demo.c`, `web/` | Yes: material-distinct glyphs + zero shower-door slide |
| PR-10: Temporal coherence & motion-blur glyphs | Trunk after PR-9 | `ttyworld.{h,c}`, `demo.c`, `test_renderer.c`, `web/` | Yes: smooth non-flickering camera pan + streak blur |
| PR-11: Neural perceptual glyph codec | Trunk after PR-10 | `tools/neural_codec/`, `ttyworld_codec.h`, `ttyworld.c`, `bench.c`, `web/` | Yes: perceptual A/B vs analytical + C17 `int8` speed |
| PR-12: Style manifold & VLM art director | Trunk after PR-11 | `tools/art_director/`, `ttyworld.{h,c}`, `web/` | Yes: live style morphing + scene vibe presets |

Dependencies: `trunk → PR-1 → PR-2 → PR-3 → PR-4 → PR-5 → PR-6 → PR-7 → PR-8 → PR-9 → PR-10 → PR-11 → PR-12`. Each PR needs its unit, live, and performance checks plus operator review. Open each PR with the result that the user can inspect. Do not begin implementation until the operator approves the relevant phase.

## Measurement rules

Run reference checks on the same Linux machine, with release flags and the compiler version recorded. Use a fixed 160×90 grid and a deterministic camera path. Time 120 frames after 20 warm-up frames. Record p95, triangle count, and grid dimensions. Use a monotonic clock. Time native rendering without I/O; measure file import and browser drawing separately. Record the trunk result first, or state when no equivalent baseline exists. The thresholds below are acceptance targets, not measured results. Do not silently change the workload or threshold to make a PR pass.

## PR-1: Native rasterizer

- [ ] **Depends on:** trunk only. Files: `Makefile`, `glyphscape.h`, `glyphscape.c`, `demo.c`, `test_renderer.c`, `bench.c`.
- [ ] **Build:** transform indexed triangles into camera space. Clip at the near plane before projection. Rasterize at cell centers with a consistent shared-edge rule, bounded writes, and reciprocal-depth interpolation. Use caller-owned character and depth buffers. Supply a cube and a distinct sloped mesh in the demo, not in renderer code.
- [ ] **Result:** `make` builds the renderer and `./glyphscape --scene cube` and `./glyphscape --scene wedge` print different rectangular ASCII frames through the same renderer. Redirecting stdout produces plain text.
- [ ] **Unit:** `make test` checks intersecting triangles whose visible winner changes across the frame, reversed submission order, a triangle crossing the near plane, a triangle fully behind the camera, off-screen triangles, and a shared edge with no holes. On reference Linux, make the test fail on heap allocation inside a render call after buffers are ready.
- [ ] **Live:** inspect both meshes in a terminal and pipe a frame to a file. Pass if their silhouettes differ, the projected surfaces are filled, and the file has one rectangular frame with no escape codes. Terminal output is a correctness check, not the final presentation.
- [ ] **Perf:** trunk has no C renderer. Measure the same grid clear as a reference floor, then measure the rasterizer on the two built-in meshes at 160×90. Fail above 8 ms p95. Separately report clean build and incremental rebuild after changing one C translation unit; provisional reference-machine caps are 5 s and 2 s, respectively.

## PR-2: Lighting and color

- [ ] **Depends on:** PR-1 landed. Files: PR-1 files only.
- [ ] **Build:** map face brightness to a glyph ramp and add optional RGB output. Add ambient light, a directional sun, and an optional point light for night. Use a directional-light depth pass for hard sun shadows, reusing triangle coverage and depth logic. Keep the shadow buffer caller-owned. Point lights do not cast shadows in this phase. Leave plain ASCII stdout as the default, with explicit ANSI color for a terminal preview.
- [ ] **Result:** `./glyphscape --scene cube --sun high|low|night` shows meaningful changes in lighting. Low sun casts a longer shadow than high sun without turning ground into empty space. `--color` adds color without changing visibility.
- [ ] **Unit:** assert that high and low sun change the shadow classification of a known ground cell while its surface stays visible. Check that the edge and underside of a lit mesh do not shadow themselves on the test fixture, that night has no direct sun, and that rendering still allocates nothing after setup.
- [ ] **Live:** compare high, low, and night frames in the same terminal, in plain text and with `--color`. Pass if the floor and the shadow are distinguishable without color, the low shadow extends farther, and color output resets the terminal style.
- [ ] **Perf:** measure PR-1 on the same camera path and meshes first. Record the added cost of lighting and the directional depth pass separately. At 160×90 with a 128×128 shadow map, fail above 12 ms render p95 or if unlit rendering regresses by more than 20% on the reference machine.

## PR-3: External meshes

- [ ] **Depends on:** PR-2 landed. Files: `Makefile`, `mesh.h`, `mesh.c`, `demo.c`, `test_mesh.c`, `tests/fixtures/`.
- [ ] **Build:** parse a documented OBJ subset: vertex positions and triangle faces with positive, one-based position indices. Validate finite coordinates, index bounds, numeric overflow, and input size at load time. Recognize non-geometry metadata separately from unsupported geometry. Parse and allocate outside rendering. No modeling editor, texture pipeline, or implicit triangulation.
- [ ] **Result:** `./glyphscape --obj PATH` renders a centered external mesh using the existing transform and lighting path. An invalid or unsupported model fails with a useful diagnostic and no partial frame.
- [ ] **Unit:** exercise a valid triangle-only model, index zero, out-of-range and overflowing indices, non-finite coordinates, non-triangle faces, oversized input, and a partial final record. Check that rejected input leaves no loaded mesh.
- [ ] **Live:** render two unrelated OBJ files with one binary and no source change. Use a malformed file and check the exit status and error. Pass if the models produce distinct silhouettes and the rejected file writes no frame.
- [ ] **Perf:** trunk has no importer; record file-reading time for the fixed fixture as a floor. Compare the built-in render probe with PR-2 to catch accidental work in the frame loop. For a deterministic 10,000-triangle OBJ fixture, fail above 100 ms p95 to read and parse on the reference machine or above 20% regression on built-in render p95.

## PR-4: Browser viewer

- [ ] **Depends on:** PR-3 landed. Files: `Makefile`, `web/`, `README.md`.
- [ ] **Build:** use `make web` to compile the same C renderer and OBJ parser to WebAssembly. Use a static Canvas 2D page to present the frame, with local OBJ selection and two selectable grid densities. Keep grid dimensions and cell aspect separate from device pixel ratio. No JavaScript implementation of the rendering math and no server-side model upload.
- [ ] **Result:** open the viewer from a local static server, select either shipped fixture or a local OBJ, and compare two densities at the same display size.
- [ ] **Unit:** compare a small browser render with the native frame for a fixture whose geometry avoids coverage and glyph thresholds. Check cell aspect after resize and verify that loading an invalid model leaves the current frame usable.
- [ ] **Live:** use both density settings in a real browser at the same displayed size. Pass if the higher density reveals geometry without sacrificing readable glyphs, the shadow does not look like a hole, and the lower density remains available. If neither looks good, stop for operator review instead of adding movement.
- [ ] **Perf:** record PR-3's native result on the same scene and camera path first. Browser baseline is absent. At 160×90, time WebAssembly rendering and Canvas drawing separately in a foreground tab. Fail if combined CPU submission p95 exceeds 25 ms on the reference browser. Do not label this visible display latency.

## PR-5: Explore and relight

- [ ] **Depends on:** PR-4 landed. Files: `web/`, `README.md`.
- [ ] **Build:** add keyboard movement, camera look, and a time-of-day slider. Use the viewer's camera and light parameters rather than encoding knowledge of specific objects. A walkable reference scene can use flat ground and simple collision bounds; arbitrary models can use free camera movement. Keep the import path and both grid densities.
- [ ] **Result:** walk through a small reference scene, then open an unrelated model without rebuilding. Scrubbing from day to night changes sun direction and ambient lighting, and reveals a warm local light where one is configured.
- [ ] **Unit:** check that moving changes the camera instead of the model, solid test bounds stop the walking camera, and scrubbing time changes light parameters without reloading or modifying the geometry.
- [ ] **Live:** follow a short route, turn back, scrub to night, and load a different mesh. Pass if landmarks and the ground stay distinguishable after the light change, camera controls remain usable, and the second mesh uses the same viewer.
- [ ] **Perf:** record PR-4 at the same grid size and on the same fixture before adding controls. Replay a deterministic camera and time sequence; fail if combined render and Canvas CPU submission p95 exceeds 25 ms at 160×90 or if controls push the fixed PR-4 probe more than 20% slower. Record browser version and triangle count.

**Unproven:** native and browser timings, shadow-map quality, and readability at larger grids. The native kernel and a small browser comparison must earn any move to tiling, SIMD, or a GPU. Do not add campus-specific logic to the renderer.

---

# Track 2: `ttyworld` — Next-Generation ASCII Presentation & Neural Glyph Pipeline

All phases below preserve the core contract: **native-first C17**, caller-owned output and scratch buffers, **zero steady-state heap allocations**, and strict separation between offline Python/ML/web tooling and the native C17 build.

## PR-6: Rename & core cleanup (`glyphscape` → `ttyworld`)

- [ ] **Depends on:** PR-5 landed. Files: `Makefile`, `ttyworld.{h,c}` (via `git mv glyphscape.{h,c}`), `demo.c`, `bench.c`, `test_renderer.c`, `test_mesh.c`, `web/`, `README.md`, `AGENTS.md`, KG hub note.
- [ ] **Build:** rename source files, public types/functions (`Glyph*`/`glyph_*` → `Tty*`/`tty_*`), build targets (`ttyworld`, `web/ttyworld.wasm`), internal variable names, and documentation/signalling references. Clean up stale build artifacts.
- [ ] **Result:** `make && make test && make web` all pass with zero warnings (`-Wall -Wextra -Wpedantic`), git history preserved via `git mv`, and pushed cleanly to `gl00mt1t4n/ttyworld`.
- [ ] **Unit & Live:** all existing renderer and mesh tests pass unchanged; browser viewer loads `web/ttyworld.wasm` and renders identically to pre-rename baseline.
- [ ] **Perf:** zero regression vs PR-5 baseline.

## PR-7: Supersampled sub-cell shape matching & joint FG/BG color

- [ ] **Depends on:** PR-6 landed. Files: `ttyworld.{h,c}`, `font_shapes.h`, `tools/font_bake.py`, `demo.c`, `test_renderer.c`, `web/`.
- [ ] **Build:**
  - **Offline font baker (`tools/font_bake.py`)**: rasterize all 95 printable ASCII glyphs (`0x20`–`0x7E`) in the target monospace font and emit a static C header (`font_shapes.h`) containing normalized 6D–10D sub-cell shape descriptor vectors (staggered circular/regional ink coverage + directional orientation) and an optional compact KD-tree / quantized lookup table.
  - **Sub-cell rasterization**: extend the frame API with optional caller-owned supersampled sub-cell scratch buffers (e.g., 2×4 or 4×8 sub-samples per terminal cell) so each cell captures local geometry, edges, and shading gradients instead of collapsing to a single scalar brightness.
  - **Joint `(glyph, fg_rgb, bg_rgb)` solver**: for each cell, pick both foreground ink color and background paper color alongside the shape-matched ASCII glyph to minimize perceptual error (OKLab / fast approximate perceptual L2) across the cell's sub-samples. Allow plain single-color and pure-ASCII fallback modes.
  - **Silhouette & crease boost**: optionally detect depth (`depth`) and surface-normal discontinuities across neighboring cells to reinforce sharp architectural outlines (`/ \ | _ -`) seamlessly inside the same filled-shape pipeline.
- [ ] **Result:** roofs, domes, arches, trees, and corners naturally resolve into shape-matched ASCII characters (`7`, `L`, `d`, `P`, `^`, `_`, `/`, `\`, `Y`, etc.) with smooth dual-color (`fg` + `bg`) fills in both ANSI truecolor terminal and Canvas 2D browser viewer.
- [ ] **Unit:** verify zero steady-state allocations, deterministic glyph selection on fixed geometric primitives (diagonal edge, horizontal bar, corner, filled face), and valid FG/BG separation when a bright object sits against a dark background.
- [ ] **Live:** side-by-side comparison of old 9-char ramp vs shape-matched FG/BG output on a cube, wedge, and complex OBJ (e.g., Taj Mahal) at 160×90.
- [ ] **Perf:** measure shape-matching overhead separately from rasterization; target ≤ 16 ms native p95 at 160×90 (and record WASM + Canvas 2D p95).

## PR-8: Screen-space depth & atmosphere (SSAO, distance fog, ASCII bloom, sky gradient)

- [ ] **Depends on:** PR-7 landed. Files: `ttyworld.{h,c}`, `demo.c`, `test_renderer.c`, `web/`.
- [ ] **Build:** pure screen-space post-processing pass over caller-owned `depth`, `fg_rgb`, `bg_rgb`, and scratch buffers:
  - **Depth-buffer SSAO**: sample a small fixed kernel around each cell in `depth` to darken recessed corners, arch interiors, and architectural crevices.
  - **Distance fog & sky/horizon gradient**: blend distant geometry smoothly toward a configurable horizon/sky palette (day, sunset, night) using sparse atmospheric glyphs (`` ` . ' : ``) so scale and positioning read immediately.
  - **ASCII Bloom**: threshold bright specular highlights, sun glints, and point lamps, then spill faint halo glyphs (`.`, `:`, `+`, `*`) and warm glow into neighboring dark cells.
- [ ] **Result:** scenes gain immediate 3D depth separation (foreground pops, corners have grounded ambient occlusion, lamps and sunlit edges glow softly against night/dusk skies).
- [ ] **Unit:** verify recessed corner cells darken under SSAO relative to flat planes, far cells attenuate monotonically toward fog color, bright lamp cells spill non-zero bloom to adjacent dark cells, and zero allocations occur.
- [ ] **Live:** inspect day, golden-hour, and night presets in terminal and browser with SSAO/fog/bloom toggled on vs off.
- [ ] **Perf:** post-process pass ≤ 3 ms native p95 at 160×90.

## PR-9: Material-conditioned glyph grammars & world-space anchored ASCII

- [ ] **Depends on:** PR-8 landed. Files: `ttyworld.{h,c}`, `mesh.{h,c}`, `demo.c`, `test_mesh.c`, `web/`.
- [ ] **Build:**
  - **Material-conditioned glyph alphabets**: attach a lightweight `material_id` per face/group (parsed from OBJ `usemtl` or caller-assigned) mapping to curated ASCII texture grammars:
    - Water/ripples: `~ - = _` (with optional time-phase animation)
    - Foliage/trees: `& @ % * # ; , '`
    - Masonry/stone: `H # [ ] = + :`
    - Glass/specular: `/ \ * + . '`
    - Atmosphere/clouds: `` ` . ' : ``
  - **World-space anchored ASCII (triplanar / UV-locked mipmapped glyphs)**: compute a deterministic, scale-aware glyph bias from the 3D world position `p` and surface normal `n` (triplanar projection with distance-based LOD). As the camera moves closer to a wall or dome, glyphs stay glued to the 3D surface instead of sliding across the viewport ("shower-door" elimination) and smoothly subdivide into finer detail.
- [ ] **Result:** different materials read immediately by their typography alone, and walking/panning past walls keeps character texture locked to world geometry.
- [ ] **Unit:** verify two faces with identical lighting but different `material_id` select from their respective alphabets; verify a tracked 3D point retains a stable world-space hash across small camera translations.
- [ ] **Live:** walk past textured multi-material architecture and water in the browser viewer and confirm zero shower-door sliding.
- [ ] **Perf:** ≤ 10% overhead over PR-8 native p95.

## PR-10: Temporal coherence ("ASCII TAA") & typographic motion blur

- [ ] **Depends on:** PR-9 landed. Files: `ttyworld.{h,c}`, `demo.c`, `test_renderer.c`, `web/`.
- [ ] **Build:**
  - **3D motion-vector reprojection**: supply caller-owned previous-frame buffers (`prev_glyphs`, `prev_depth`, previous camera view). For each occupied cell, reproject its 3D world point `p` into the previous frame to find its prior cell and screen-space velocity `(vx, vy)`.
  - **Anti-flicker hysteresis ("ASCII TAA")**: only switch a cell's glyph if the new candidate beats the reprojected previous glyph by a configurable perceptual margin, or step smoothly along a precomputed visual-similarity neighbor graph between ASCII glyphs.
  - **Typographic motion blur**: when `|(vx, vy)|` exceeds a speed threshold (fast camera pan or moving object), bias glyph selection toward directional streak characters (`-`, `=`, `/`, `\`, `~`, `>`) aligned with the velocity angle.
- [ ] **Result:** slow camera pans and walks look cinema-smooth with virtually zero character boiling/flicker; fast whip-pans exhibit crisp directional typographic motion streaks.
- [ ] **Unit:** verify static or sub-pixel-jittered camera frames produce > 98% frame-to-frame glyph stability; verify synthetic high-velocity horizontal/diagonal motion triggers aligned streak glyphs; verify zero allocations.
- [ ] **Live:** record a smooth orbit and fast pan video in browser and compare boiling rate vs PR-9.
- [ ] **Perf:** reprojection + hysteresis ≤ 2 ms native p95 at 160×90.

## PR-11: Neural perceptual glyph codec (offline PyTorch → native C17 `int8`)

- [ ] **Depends on:** PR-10 landed. Files: `tools/neural_codec/` (Python/PyTorch, completely separate from native build), `ttyworld_codec.h` (exported weights), `ttyworld.c`, `bench.c`, `web/`.
- [ ] **Build:**
  - **Differentiable ASCII renderer (`tools/neural_codec/`)**: render the fixed 95-ASCII-glyph font codebook into differentiable soft-selected patches using **Gumbel-Softmax / Straight-Through Estimator**.
  - **Micro-encoder training**: train a compact neural glyph selector (2-layer MLP or micro-CNN, ~8–32 KB quantized `int8` weights) taking `(sub-cell RGB, depth, normal, prev_glyph)` → `(glyph_id ∈ 0..94, fg_rgb, bg_rgb)`.
  - **Perceptual + temporal loss**: optimize **LPIPS / DINOv2 / CLIP perceptual loss** (not pixel MSE!) between the rendered ASCII frame and the high-res 3D ground truth, plus a temporal-stability penalty across consecutive frames, so the model learns artistic abstraction (rounded domes, crisp spires, readable landmarks).
  - **Differentiable World-for-ASCII (optional offline mode)**: backpropagate the same perceptual ASCII loss into scene lighting angles, albedos, or camera framing to discover optimal ASCII-readable scene configs.
  - **Native C17 `int8` inference**: export quantized weights (or a distilled LUT / decision tree) to a standalone C header (`ttyworld_codec.h`) with a tiny zero-allocation `int8` inference kernel in `ttyworld.c` (compiled cleanly to both native and WASM).
- [ ] **Result:** toggling `--codec neural` (or browser UI switch) runs the trained perceptual glyph codec live in pure C17/WASM with zero external runtime dependencies.
- [ ] **Unit:** verify C17 `int8` inference matches Python reference quantized outputs within tolerance on a fixed test batch; verify zero steady-state heap allocations.
- [ ] **Live:** blind A/B visual comparison of analytical shape-matching (PR-7..10) vs neural perceptual codec on multiple scenes (architectural, organic, high-contrast night).
- [ ] **Perf:** neural pass ≤ 8 ms native p95 at 160×90 (and report WASM p95); document weight footprint in KB.

## PR-12: Typographic style manifold & VLM offline art director

- [ ] **Depends on:** PR-11 landed. Files: `tools/art_director/`, `ttyworld.{h,c}`, `web/`.
- [ ] **Build:**
  - **Live typographic style manifold**: embed all 95 ASCII glyphs in vision-model latent space (DINOv2) offline and export lightweight style bias vectors for distinct visual aesthetics:
    - *Architectural Blueprint* (clean `/ \ | _ - +`)
    - *Painterly Impressionist* (bold `@ # % & * ~` + rich FG/BG harmony)
    - *Cyberpunk / Brutalist* (high-contrast dense symbols)
    - *Roguelike / Iconic* (semantic micro/macro glyphs)
    Expose a live runtime style-blend slider in C17 and the browser viewer.
  - **Offline / load-time VLM Art Director (`tools/art_director/`)**: CLI script that takes a scene screenshot or vibe prompt (e.g. `"Taj Mahal at golden hour"`, `"rainy Tokyo alley"`, `"Purdue campus in autumn"`) and outputs a tiny JSON/C preset (`material_palettes`, `fg/bg` color harmonies, sky gradient, fog, bloom, sun/lamp config, style weights) that the native/WASM renderer loads at startup with zero runtime LLM latency.
- [ ] **Result:** one slider morphs the entire 3D world's typographic style at 60+ FPS, and new scene vibes can be art-directed in seconds via preset JSON/C headers.
- [ ] **Unit:** verify preset parser rejects malformed configs cleanly without partial state; verify style-weight interpolation stays bounded and deterministic.
- [ ] **Live:** morph live between all 4 styles on the same scene and load 2+ VLM-generated vibe presets in the browser viewer.
- [ ] **Perf:** style bias lookup adds ≤ 0.5 ms native p95 at 160×90.

---

# Track 3: Massive Walkable ASCII Worlds & Neural Quality Upgrades

Built on top of Track 2's 100%-parity native C17 / WASM renderer + [CAMPUS_PLAN.md](CAMPUS_PLAN.md):

## PR-13: Minecraft-Style 3D Spatial Chunking & Culling
- **Build:** Partition loaded meshes at load time into a caller-owned 3D spatial chunk grid (`TtyChunkGrid`, zero steady-state allocations). Each chunk stores a tight bounding box enclosing all vertices of its triangles.
- **Frustum culling + skip-near-clip:** Reject off-screen/behind-camera chunks in 6 plane tests before touching their triangles; skip `clip_near` for fully in-front chunks.
- **Chunk-accelerated 3D collision:** `tty_collide_move_chunks` tests only chunks whose tight AABB overlaps the player sphere (~100× faster on 262K-tri Sponza).
- **Result:** 262K-triangle Crytek Sponza jumps dramatically in FPS in both Kitty and Browser with 100.00% visual parity.

## PR-14: Perceptual Neural ASCII Codec (PyTorch + LPIPS → C17 `int8`)
- **Build:** Render high-res patches from Sponza / Taj Mahal / real scenes, train a PyTorch glyph selector with differentiable font rendering + human perceptual vision loss (LPIPS), and export compact `int8` weights into `ttyworld.c` for sharper, calmer Pure ASCII.

## PR-15: Real-Time Neural Global Illumination (Bounce Lighting Shader)
- **Build:** Generate offline path-traced indirect bounce-lighting frames for architectural scenes, train a tiny (< 48 KB `int8`) neural shader predicting bounce light from `(depth, normal, albedo, sun_dir)` in ~1 ms per frame in C17/WASM (e.g., Sponza's red banners casting warm crimson glow onto limestone arches).

## PR-16: Real-World & Procedural Streaming Worlds (Deferred)
- **Build:** Dynamic chunk streaming (`render_distance`) + OpenStreetMap / 3D Tiles / procedural architectural detailing so players can walk through Purdue campus or any real-world city.
