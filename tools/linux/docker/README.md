# SA:COOP Native Linux Dedicated Server

Experimental Linux x86-64 server distribution based on
SA:COOP v0.3.5, protocol 67.

## Build

From the repository root:

    docker build -f tools/linux/docker/Dockerfile -t sa-coop-linux:0.5.0-alpha .

Alternatively, using rootless Podman:

    podman build --format docker --jobs 1 -f tools/linux/docker/Dockerfile -t sa-coop-linux:0.5.0-alpha .

## Deployment

Edit compose.yml to match your server IP address.
Edit server.ini to configure the host and game settings.

    docker compose -f tools/linux/docker/compose.yml up -d --no-build

Connect using the SA:COOP Join menu, UDP port 7788.

## Runtime

- Ubuntu 24.04 base image.
- Native Linux x86-64 executable.
- No Wine or GTA installation required on the server.
- Unprivileged UID/GID 10001.
- Persistent data volume mounted at /data.
- Read-only server configuration.
- Graceful SIGTERM shutdown.
- Internet discovery disabled by default.

## Validation

- Native build and CTest smoke tests passed.
- Podman image successfully imported into Docker.
- LAN client connection and host session passed.
- Graceful shutdown and restart passed.
- Log persistence across restart passed.

## Limitations

Experimental alpha release.
Containerized world/profile persistence has not been fully exercised.
WAN connectivity, NAT traversal, TURN and Windows regression
testing remain pending.
