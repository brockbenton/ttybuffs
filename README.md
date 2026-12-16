# ttybuffs

Walk around CU Boulder's main campus in your terminal, over SSH, with other people.

```sh
ssh -p 2222 localhost      # after starting a server (see below)
```

You spawn on Norlin Quad facing the Flatirons. The campus is built at 1:1 scale from OpenStreetMap outlines and building heights measured from aerial LiDAR. That covers sandstone walls, red tile roofs, Folsom Field, and about 2,000 other buildings around the quad. Up to 64 people can walk around and chat in the same world.

## Controls

| Action | Keys |
| :--- | :--- |
| Walk / strafe | `WASD` (double-tap `W` to sprint) |
| Look | Arrows, `IJKL`, or mouse drag |
| Jump / fly | `Space` (3× to fly), `C` / `F` to descend / land |
| Warp | `5` Norlin Quad · `6` Old Main · `7` Folsom Field · `8` UMC · `9` Engineering Center · `0` Farrand Field |
| Map | `M` (right-click the map to teleport) |
| Time / weather / look | `1`–`4` day / sunset / night / live · `U` weather · `V` render mode · `P` palette · `O` lighting |
| Chat / quit | `Enter` / `Q` |

Use a truecolor terminal. Kitty, WezTerm, Ghostty, and iTerm2 work best, and Kitty's keyboard protocol makes movement smoother.

## Run a server

You need a C compiler, libssh, and Python 3 with numpy.

```sh
# macOS
brew install libssh pkg-config
python3 -m pip install numpy

# Debian / Ubuntu
sudo apt install gcc make libssh-dev pkg-config python3 python3-numpy
```

```sh
make scene                  # bake scenes/cuboulder.obj + .scene (~20 s)
make                        # build ./ttyworld-ssh
./ttyworld-ssh --port 2222  # creates a host key on first run
```

Add `--bind 127.0.0.1` to keep the server local-only. Run `./ttyworld-ssh --help` for the other options.

### Deploy

**Any Debian/Ubuntu machine (homelab, VPS, cloud VM).** `deploy/install.sh` installs the build tools, clones the repo to `/opt/ttybuffs`, bakes the campus, builds the server, and runs it as a locked-down `ttybuffs` systemd service. The service restarts on crashes and reboots and keeps its host key in `/var/lib/ttybuffs`. Re-run the same script to update to the latest `main`. On machines with under 3 GB of RAM it adds 2 GB of swap, because the bake peaks just under 1 GB.

```sh
curl -fsSLO https://raw.githubusercontent.com/brockbenton/ttybuffs/main/deploy/install.sh
sudo PORT=2222 bash install.sh          # PORT=22 works too if the machine's own sshd is elsewhere
journalctl -u ttybuffs -f               # live join/leave logs
```

For a homelab, forward the port on your router (or put it behind a VPS or Tailscale if you'd rather not expose your home IP).

**Azure for Students.** The same setup as the original ttyworld deployment: a free-tier `Standard_B2ats_v2` VM (2 vCPU, 1 GB). `deploy/azure.sh` creates the resource group, VM, public DNS name, and firewall rule, then runs the installer on the VM. With `EXPIRE_DAYS`, a systemd timer on the VM deletes the whole resource group on that date using a managed identity scoped to just that group, so it can't eat your credit forever.

```sh
brew install azure-cli && az login
EXPIRE_DAYS=60 bash deploy/azure.sh     # prints: ssh -p 2222 ttybuffs.westus3.cloudapp.azure.com
az group delete --name ttybuffs-rg --yes   # tear down early
```

Change `LOCATION`, `DNS_LABEL`, `VM_SIZE`, or `PORT` through the environment. Student subscriptions sometimes restrict regions. If `westus3` is refused, try `centralus` or `northcentralus`.

**Fly.io.** The `Dockerfile` bakes the campus during the image build and ships only the server and scene. `fly.toml` exposes it on port 22 (`ssh <app>.fly.dev`); it needs a dedicated IPv4 for raw TCP.

```sh
fly launch --no-deploy --copy-config && fly volumes create ttybuffs_data --size 1 && fly deploy
```

### Make a video

`tools/record_video.py` renders an 18 s, 60 fps 1080p trailer as one continuous take: golden hour on Norlin Quad with players walking past, a rising flight over the roofs and down into Folsom Field, then the Engineering Center as night falls, with the title building over the moving shot. It drives the server's headless `--record` mode, so the frames come from the same renderer players see, and it's deterministic.

```sh
make && make scene
python3 -m pip install numpy pillow imageio-ffmpeg   # imageio-ffmpeg bundles ffmpeg; skip it if ffmpeg is on PATH
python3 tools/record_video.py --out ttybuffs.mp4      # ~1 minute
```

## Repo layout

| Path | What it is |
| :--- | :--- |
| `src/ttyworld_ssh.c` | Multiplayer SSH server: sessions, input, chat, warps, map, skyline |
| `src/ttyworld.c`, `src/ttyworld*.h`, `src/font_shapes.h` | The ASCII software renderer (C17, no allocation per frame) |
| `src/mesh.c`, `src/mesh.h` | OBJ loader |
| `tests/` | `make test` (the renderer test only links on Linux) |
| `tools/build_cuboulder.py` | Campus bake: OSM + LiDAR → `scenes/cuboulder.obj` and `scenes/cuboulder.scene` |
| `tools/geometry.py` | Shared mesh helpers (buildings, paths, benches, lamps) |
| `deploy/` | `install.sh` (any Debian/Ubuntu box), `azure.sh` (Azure VM + optional expiry), systemd unit |
| `tools/record_video.py` | Trailer renderer (uses `ttyworld-ssh --record`) |
| `tools/lidar_fetch.py`, `tools/lidar_derive.py` | Rebuild the LiDAR height grid (only needed to refresh it) |
| `campus/cuboulder/` | Committed inputs: the OSM extract and the 1 m LiDAR grid |

`scenes/` (baked world) and `build/` (objects, test binaries) are generated and gitignored.

## How the campus is built

`make scene` reads two committed inputs and writes the world:

- `campus/cuboulder/cuboulder_osm.json` is a pinned OpenStreetMap extract of bbox `-105.2830,39.9985,-105.2560,40.0135`, fetched 2026-12-14. It holds building outlines, courtyards, paths, lawns, water, trees, and benches.
- `campus/cuboulder/lidar_1m.npz` holds 1 m grids of bare-ground elevation and structure height.

The output uses metres with the origin at the Norlin Quad centroid, +X east, +Y up, and +Z north. Y = 0 is the ground at Norlin Quad (1,651 m above sea level).

**The ground comes from LiDAR.** The bare-earth grid is smoothed onto an 8 m terrain mesh, so campus slopes down to the east (Folsom's field sits about 25 m below Norlin Quad) and climbs west toward the Hill and the mesa. Lawns, paths, and water are clipped onto that surface, buildings stand at the average ground under their footprint with walls reaching down to the slope, and the scene file carries the same grid so the server keeps players on the ground.

**Heights and roofs come from LiDAR.** For 2,079 of 2,187 buildings, the bake samples the height grid inside each footprint. From that it gets the eave height, whether the roof is pitched or flat, the ridge height, and any tower or wing that rises well above the main roof. Each of those becomes its own block with a hip cap. The Folsom Field stands are stepped tiers at their surveyed elevations. Folsom is a bowl, so its lower seating is dug into the hillside and counts as ground in the survey; the tiers use the full surface (ground plus structure) so both sides come out at their real height. The other buildings are mostly hidden by tree cover in the data, and they fall back to OSM height tags or a default per building type.

**Style is authored.** Buildings on campus get the Tuscan Vernacular look: tan-to-pink Lyons sandstone, limestone trim, and red-orange clay tile roofs, with colors taken from photos. The Engineering Center gets its own treatment: board-formed concrete, staggered single-slope tile roofs, and concrete towers. Old Main's tower, Macky's towers, the Fiske and Sommers-Bausch domes, the Folsom field markings, and the *Monarch of the Plains* bison are hand-modelled on their real footprints.

**The skyline is approximate.** The Flatirons and foothills are hand-placed silhouettes, drawn in the sky with parallax rather than as walkable geometry. Their heights are exaggerated 1.6× so they read at the renderer's roughly 90° field of view.

**Known gaps:** the terrain is smoothed to 8 m, so stairs, retaining walls, and curbs are ramps rather than steps.

### Refreshing the LiDAR grid

The grid is derived from the USGS 3DEP DRCOG 2020 survey, which is public domain and the same flight the City of Boulder publishes. It's read from the `CO_DRCOG_1_2020` dataset in the public `usgs-lidar-public` S3 bucket. The structure heights use only single-return points, which keeps roofs and stands but drops most tree canopy.

```sh
python3 -m pip install numpy "laspy[lazrs]"
python3 tools/lidar_fetch.py    # ~115M points → campus/cuboulder/lidar_cache/ (1.1 GB, gitignored, ~9 min)
python3 tools/lidar_derive.py   # → campus/cuboulder/lidar_1m.npz (~12 MB, committed)
```

## Credits

- Engine: forked from [gl00mt1t4n/ttyworld](https://github.com/gl00mt1t4n/ttyworld) and used with the author's permission. The renderer, SSH server, and multiplayer system come from there. This fork adds a sky skyline backdrop (`TtyHorizon` in `src/ttyworld.h`), loads warps from the scene file, and adds the CU campus bake.
- Map data: © OpenStreetMap contributors, under the [ODbL](https://opendatacommons.org/licenses/odbl/1-0/). Keep this attribution visible if you publish the baked world.
- Elevation data: USGS 3D Elevation Program, public domain.
