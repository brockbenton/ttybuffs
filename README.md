# ttybuffs

Walk around the University of Colorado Boulder main campus in your terminal over SSH.

```sh
ssh -p 2222 localhost        # after running the server below
```

You spawn on Norlin Quad facing the Flatirons. The world is built 1:1 in metres from OpenStreetMap: 2,187 building footprints, campus paths, lawns, Varsity Lake, and 1,352 mapped trees. On top of that are hand-placed CU details:

- red clay tile hip roofs on sandstone buildings
- the Folsom Field stands
- Old Main's tower
- Macky Auditorium's twin towers
- the Fiske Planetarium and Sommers-Bausch Observatory domes
- the *Monarch of the Plains* bison

The Flatirons and foothills are drawn as a distant skyline. Up to 64 people can walk around together and chat.

This is a fork of [gl00mt1t4n/ttyworld](https://github.com/gl00mt1t4n/ttyworld) (`ttypurdue`). The C17 software renderer, the SSH server, and the multiplayer system all come from there.

## Controls

| Action | Keys |
| :--- | :--- |
| Walk / strafe | `WASD` (double-tap `W` to sprint) |
| Look | Arrows, `IJKL`, or mouse drag |
| Jump / fly | `Space` (3× to fly), `C`/`F` to descend/land |
| Warp | `5` Norlin Quad · `6` Old Main · `7` Folsom Field · `8` UMC · `9` Engineering Center · `0` Farrand Field |
| Map + help | `M` (right-click the map to teleport) |
| Time / weather / look | `1–4` day/sunset/night/live · `U` weather · `V` render mode · `P` palette · `O` GI |
| Chat / quit | `Enter` / `Q` |

Kitty, WezTerm, Ghostty, and iTerm2 give the best results because they support truecolor and the Kitty keyboard protocol for smooth movement.

## Run it locally

macOS:

```sh
brew install libssh pkg-config
python3 -m pip install numpy        # the bake reads the LiDAR height grid with numpy
python3 tools/build_cuboulder.py   # bakes web/scenes/cuboulder_hd.obj + cuboulder.scene (~15 s)
make ssh
./ttyworld-ssh --port 2222
ssh -p 2222 localhost
```

On Debian or Ubuntu, use `apt install libssh-dev pkg-config python3 python3-numpy gcc make` instead.

## Deploy

The `Dockerfile` bakes the campus during the image build and runs only the SSH server. `fly.toml` targets [Fly.io](https://fly.io) and maps the server to port 22, so players can just run `ssh <app>.fly.dev`:

```sh
fly launch --no-deploy --copy-config      # pick an app name
fly volumes create ttybuffs_data --size 1 # keeps the SSH host key stable across deploys
fly deploy
```

Any small Linux VM works too: build with `make ssh`, then run `./ttyworld-ssh --port 22` under systemd.

## How the campus is built

`tools/build_cuboulder.py` reads two committed inputs:

- `campus/cuboulder/cuboulder_osm.json`, the pinned OpenStreetMap extract (outlines, paths, trees)
- `campus/cuboulder/lidar_1m.npz`, 1 m grids of bare-ground elevation and structure height derived from LiDAR

It writes two files:

- `web/scenes/cuboulder_hd.obj` is the mesh. The origin is the Norlin Quad centroid, with +X east, +Y up, and +Z north.
- `web/scenes/cuboulder.scene` is a small text sidecar holding the spawn point, warp points, and skyline.

The extract covers the bbox `-105.2830,39.9985,-105.2560,40.0135`, fetched on 2026-12-14 as nine OSM API `map` tiles. It contains 48,108 elements, and its SHA-256 is `f54786b2…2c68`.

What's derived from the data and what's authored:

- **From OSM:** footprints, courtyards, paths, lawns, water, trees, and benches.
- **From LiDAR:** for 2,079 of 2,187 buildings, the bake measures inside each footprint to get the eave height, whether the roof is pitched or flat, the ridge height, and any tower or taller section that rises well above the main roof. Taller sections become their own blocks with hip caps. The Folsom Field stands are stepped tiers sampled straight from the surface.
- **Default heights:** the remaining buildings, where the LiDAR is mostly trees or missing, use the upstream rule in `build_purdue.parse_height`.
- **Authored style:** buildings inside the campus boundary get the Tuscan Vernacular look: tan-to-pink Lyons sandstone, limestone trim, and red-orange tile roofs, with colors taken from campus photos. Flat sections get a light membrane roof. The Engineering Center gets its own override: gray board-formed concrete with staggered single-slope tile roofs.
- **Authored landmarks:** low-poly additions placed on their OSM footprints (Old Main, Macky, Fiske, Sommers-Bausch, Folsom Field, the bison).
- **Skyline:** summit positions and elevations are approximate and hand-placed, with heights exaggerated 1.6× because the renderer's ~90° field of view shrinks distant mountains. It's drawn in the sky, so you can't walk to it.

The renderer's only change for this fork is a generic `TtyHorizon` skyline backdrop (`ttyworld.h`). The caller passes a per-azimuth skyline in layers, and the renderer paints it into empty or fully fogged sky. The SSH server recomputes the skyline from the camera position each frame, so the mountains shift with parallax as you walk.

To refresh the map data, fetch the bbox again with the OSM API `map` call, merge the tiles, and run the bake.

### LiDAR

The heights come from the USGS 3DEP DRCOG 2020 LiDAR survey, the same flight the City of Boulder publishes. It's public domain, and the bake reads the `CO_DRCOG_1_2020` copy in the public `usgs-lidar-public` AWS bucket. To regenerate `lidar_1m.npz`:

```sh
python3 -m pip install numpy "laspy[lazrs]"
python3 tools/lidar_fetch.py    # ~115M points for campus into campus/cuboulder/lidar_cache/ (1.1 GB, gitignored, ~9 min)
python3 tools/lidar_derive.py   # writes campus/cuboulder/lidar_1m.npz (~12 MB, committed)
```

The structure-height grid uses single-return points only. That captures roofs and stands while leaving out most tree canopy, which would otherwise read as extra roof height near trees.

## Attribution

Map data © OpenStreetMap contributors, available under the [ODbL](https://opendatacommons.org/licenses/odbl/1-0/). If you publish the baked world, keep this attribution visible.

Engine by the ttyworld authors, used in this fork with the upstream author's permission.
