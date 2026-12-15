# syntax=docker/dockerfile:1
FROM debian:bookworm-slim AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
    gcc make libssh-dev pkg-config python3 python3-numpy ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work
COPY Makefile ./
COPY src ./src
COPY tools/geometry.py tools/build_cuboulder.py ./tools/
COPY campus/cuboulder ./campus/cuboulder

# Bake the campus mesh + scene sidecar from the pinned OSM extract, then build the server.
RUN python3 tools/build_cuboulder.py && make ssh

FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends libssh-4 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=build /work/ttyworld-ssh ./ttyworld-ssh
COPY --from=build /work/scenes ./scenes

EXPOSE 2222

# Mount a volume at /data to keep the same host key across deploys (avoids ssh host-key warnings).
CMD ["sh", "-c", "mkdir -p /data && exec ./ttyworld-ssh --port ${SSH_PORT:-2222} --key /data/ttyworld_host_ed25519_key"]
