# ttybuffs 

CU Boulder's main campus, walkable in your terminal over SSH. Multiplayer, 1:1 scale, built from OpenStreetMap and aerial LiDAR.

```sh
ssh -C -p 2222 ttybuffs.northcentralus.cloudapp.azure.com
```

Use a truecolor terminal (Kitty, WezTerm, Ghostty, iTerm2). `-C` enables compression for smoother frames.

## Controls

| Action | Keys |
| :--- | :--- |
| Move | `WASD` (double-tap `W` to sprint) |
| Look | Arrows, `IJKL`, or mouse drag |
| Jump / fly | `Space` (3× to fly), `C` / `F` descend / land |
| Warp | `5` Norlin · `6` Old Main · `7` Folsom · `8` UMC · `9` Engineering · `0` Farrand |
| Map | `M` (right-click to teleport) |
| Time / weather | `1`–`4` day / sunset / night / live · `U` weather |
| Chat / quit | `Enter` / `Q` |

## Run locally

Requires a C compiler, libssh, pkg-config, and Python 3 with numpy.

```sh
make scene                  # bake the campus (~20 s)
make                        # build ./ttyworld-ssh
./ttyworld-ssh --port 2222
```

## How it's built

- **Terrain:** USGS 3DEP LiDAR bare-earth, smoothed to an 8 m mesh.
- **Buildings:** OSM footprints, with heights and roof shapes measured from LiDAR for 2,079 of 2,187 buildings.
- **Folsom Field:** tiered from the surveyed surface.
- **Style:** Tuscan Vernacular, with sandstone walls and red tile roofs. Landmarks are hand-modelled.
- **Skyline:** the Flatirons are a parallax backdrop.

| Path | Contents |
| :--- | :--- |
| `src/` | Renderer and multiplayer SSH server (C17) |
| `tools/` | Campus bake, LiDAR fetch/derive, trailer renderer |
| `deploy/` | Azure provisioning, installer, systemd unit |
| `campus/cuboulder/` | Pinned OSM extract and 1 m LiDAR grid |
| `tests/` | `make test` |

## Credits

- Engine forked from [gl00mt1t4n/ttyworld](https://github.com/gl00mt1t4n/ttyworld), used with permission.
- Map data © OpenStreetMap contributors ([ODbL](https://opendatacommons.org/licenses/odbl/1-0/)).
- Elevation data: USGS 3D Elevation Program (public domain).
