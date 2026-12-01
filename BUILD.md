# How to Build OnvifServerEmulator

## Run Without Building

To use the emulator, download the public runtime image instead of installing
the build dependencies below. No repository checkout or registry login is needed:

```bash
docker pull ghcr.io/abay11/onvif_server_emulator:latest
docker run -d --init --network host \
  -e ONVIF_ADVERTISED_IPV4=192.168.1.10 \
  -e ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10 \
  --name onvif-emulator \
  ghcr.io/abay11/onvif_server_emulator:latest
```

This command targets Docker Engine on native Linux (`linux/amd64`). Replace both
IPv4 values with the host's LAN interface address. The image includes the
executable, `/app/server_configs`, fonts and GStreamer runtime plugins.
Host networking uses TCP 8080/8443/8554, UDP 3702 and UDP 50000–50199 by default;
do not add port mappings. On Windows, first follow the
[WSL2 mirrored networking and firewall guide](docs/WSL2.md).

See [README: Run the Published Docker Image](README.md#run-the-published-docker-image)
for a local TCP-only command, macOS limitations, configuration extraction/mounts,
updates and rollback. The root [compose.yaml](compose.yaml) runs the published
image without a build; `docker/compose.mirrored.yaml` below is for source builds.

## Getting the Source

This project is [hosted on GitHub](https://github.com/Abay11/onvif_server_emulator). You can clone this project directly using this command:
```
git clone https://github.com/Abay11/onvif_server_emulator.git
```

# Dependencies

To build OnvifServerEmulator:

* OpenSSL libcrypto, libssl and development headers (`libssl-dev`)
* cmake 3.16 or later to generate build files
* C++ compiler with decent C++20 support
* Python 3 with jsonschema 4.18+ and referencing for pre-write configuration validation
  (also required at runtime; transitive packages include attrs,
  jsonschema-specifications and rpds-py)
* Simple-Web-Server v3.1.1, provided by the Git submodule
* Boost libraries 1.72 or later:
	- system
	- date_time
	- regex
	- thread
	- asio
	- property-tree
	- signals2
	- test (optional, for unit-test purposes)
* GStreamer libraries and plugins 1.20 or later:
	- core
	- pango plugin
	- plugins-base
	- plugins-good
	- plugins-ugly
	- plugins-bad
	- x264

Audio backchannel uses the RTSP session snapshot API available since GStreamer
**1.20**. The default enabled metadata feature needs the pinned gst-plugins-rs
ONVIF plugin **0.13.7**.
Building that plugin requires Rust 1.71+ and Cargo; the documented Docker build
provides them. CMake requires the RTSP Server, app, video, RTSP, RTP and SDP
development libraries. Streaming additionally uses GLib/GObject, Pango/Cairo and fonts;
AAC/G726 encoding and file decoding use gst-libav/FFmpeg. The Dockerfile installs
the base/good/bad/ugly/x/libav plugin packages and DejaVu fonts explicitly.

Boost.Test is needed for CTest. Optional XML checks use lxml, xmlschema,
elementpath and, for the Python metadata server, PyGObject/introspection.
Browser checks use Selenium with Chromium/ChromeDriver; these browser tools are
not installed by the normal `dev` target.

See the [complete dependency inventory](docs/DEPENDENCIES.md) for actual use,
licenses, optional tools and build-specific dependency inventories. In particular, the
current x264 and inspected FFmpeg build introduce GPL distribution obligations;
GStreamer's LGPL license does not cover every codec loaded through its plugins.

The application uses GPL-3.0-only. Before distributing a binary or image, follow
[the source and notice packaging instructions](docs/DISTRIBUTION.md). The Docker
`source-bundle` target exports exact dependency sources separately from the
runtime, and tag releases must publish that companion before pushing the image.

# Building

### Supported platforms

Builds target Linux only. On Windows use WSL2 and the Linux container. For
Windows-host and LAN clients, including WS-Discovery and UDP media, follow the
[WSL2 mirrored networking and firewall guide](docs/WSL2.md).

### Building on Linux

**Step 0.** Update package indexes:

```bash
sudo apt update
```

**Step 1.** Install toolchain and build tools:

```bash
sudo apt install -y build-essential cmake pkg-config git python3 python3-jsonschema libssl-dev
```

**Step 2.** Install GStreamer libraries:

For Debian Trixie (and later):
```bash
sudo apt install -y \
  libgstreamer1.0-dev \
  libgstreamer-plugins-base1.0-dev \
  libgstreamer-plugins-bad1.0-dev \
  gstreamer1.0-rtsp \
  libgstrtspserver-1.0-dev \
  gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad \
  gstreamer1.0-plugins-ugly \
  gstreamer1.0-x \
  gstreamer1.0-libav \
  gstreamer1.0-tools
```

Install `fonts-dejavu-core` for overlays and build/install the pinned metadata
plugin as described in [the metadata guide](docs/RTSP_METADATA.md), or use the
documented `dev` container, which includes both. The apt package list alone does
not install the Rust metadata payloader required by the default configuration.

**Step 3.** Install Boost libraries:

```bash
sudo apt install -y \
  libboost-system-dev libboost-date-time-dev libboost-regex-dev \
  libboost-thread-dev libboost-filesystem-dev \
  libboost-test-dev libboost-serialization-dev
```

**Step 4.** Clone repository (if not already) and create build directory:

```bash
git clone https://github.com/Abay11/onvif_server_emulator.git
cd onvif_server_emulator
mkdir -p build && cd build
```

**Step 5.** Configure and build:

```bash
cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo ..
cmake --build . -- -j$(nproc)
```

**Step 6.** Run tests from the repository root (optional):

```bash
cmake -S . -B build -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

**Optional:** If your distro has different package names, substitute accordingly (e.g., Fedora/RHEL use `dnf`/`yum`).

The application validates configuration writes with the bundled JSON Schema
checker. CMake checks Python imports and stages `build/config_validation/`.
Keep that directory alongside a distributed executable; Docker packages it
automatically. For a Python virtual environment, install `schemas/requirements.txt`
and pass `-DPython3_EXECUTABLE=/absolute/path/to/venv/bin/python` when configuring.
The selected interpreter must also exist in the runtime environment. See
[configuration validation](schemas/README.md#server-save-gate-and-webui-errors).

### Building Docker

This section is for building your own image from source. For the published image,
use [Run Without Building](#run-without-building) above.

Initialize the bundled Simple-Web-Server submodule before building. The Docker
build context excludes `.git`, so CMake cannot download the submodule inside the
image:

```bash
git submodule update --init --recursive
```

Build the application image from the repository root:

```bash
docker build -f docker/Dockerfile -t osrv-image:latest .
```

The default `runtime` stage includes the executable, default `server_configs`,
fonts, and the GStreamer plugins used for live streaming and replay. Compiler,
headers, source files, and diagnostic tools stay in the build stages. It uses
Debian Trixie Slim and installs packages without recommendations.

For full network operation on native Linux, select the LAN IPv4 and interface:

```bash
docker run --rm --init --network host \
    -e ONVIF_ADVERTISED_IPV4=192.168.1.10 \
    -e ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10 \
    osrv-image:latest
```

Replace the example address with an IPv4 on the Docker Engine host. On Windows,
use **Docker Engine inside WSL2 mirrored**, with the
[documented Windows/Hyper-V firewall rules](docs/WSL2.md); Docker Desktop host
networking is not equivalent to this profile.

To customize configuration, mount the complete directory:

```bash
docker run --rm --init --network host \
    -e ONVIF_ADVERTISED_IPV4=192.168.1.10 \
    -e ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10 \
    -v "$(pwd)/server_configs:/app/server_configs:ro" \
    --name onvif-server-emul osrv-image:latest
```

This read-only example is for scenarios without SOAP profile changes. Remove
`:ro` and ensure write access when profile changes must persist to
`media_profiles.config`; see [custom configuration](README.md#custom-configuration-and-persistence).

For a local-only TCP test with manual device registration:

```bash
docker run --rm --init \
    -p 127.0.0.1:8080:8080 -p 127.0.0.1:8443:8443 -p 127.0.0.1:8554:8554 \
    osrv-image:latest
```

In this last profile use `127.0.0.1` URLs and RTP interleaved over RTSP/TCP.
These three port mappings do not provide multicast discovery or UDP media to LAN
clients. Default UDP server media ports in the full profile are 50000–50199.

GStreamer diagnostics are opt-in; add `-e 'GST_DEBUG=*:3'` to `docker run` when
needed.

The build type defaults to `Debug` for a quick development build. To produce an
optimized executable:

```bash
docker build -f docker/Dockerfile \
    --build-arg CMAKE_BUILD_TYPE=Release -t osrv-image:release .
```

Parallel compilation defaults to the available CPU count. On machines with
limited RAM, add `--build-arg BUILD_JOBS=2` to reduce peak memory usage.

BuildKit caches the CMake build directory and ccache data on the current builder.
Cache mounts use exclusive access to prevent simultaneous builds from modifying
the same build tree. Clearing the builder cache removes these accelerators.

#### Reusable development environment

Build the `dev` target once. It includes the compiler, CMake, Git, ccache, and
`gst-inspect-1.0` / `gst-launch-1.0`, the metadata payloader and Python metadata
validation tools. It does not copy or compile the application:

```bash
docker build -f docker/Dockerfile --target dev -t osrv-dev:latest .
```

Mount the repository to build interactively. Named volumes retain build output
and ccache data independently of the container:

```bash
docker run --rm -it \
    -v "$(pwd)":/workspace \
    -v osrv-dev-build:/workspace/build \
    -v osrv-dev-ccache:/root/.cache/ccache \
    osrv-dev:latest
```

The `dev` image includes the same pinned metadata payloader as the runtime image.
The application runs with the default `rtsp_metadata.enabled=true` setting. See
[RTSP metadata](docs/RTSP_METADATA.md) for configuration and receiver checks.

Inside the container:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
cmake --build build --parallel "$(nproc)"
./build/main ./server_configs
```

Do not share the development build volume between concurrent build containers.
To run network services from this development container, add Linux host networking and the advertised/discovery environment variables
shown above (or the local-only TCP mappings for a limited test).

For onboarding across machines, publish the development image to your team's
registry after building it, then let developers pull it instead of reinstalling
the toolchain. Replace the registry and namespace with your own:

```bash
docker tag osrv-dev:latest registry.example.com/team/osrv-dev:trixie
docker push registry.example.com/team/osrv-dev:trixie
# On another machine:
docker pull registry.example.com/team/osrv-dev:trixie
```

Use the pulled image name in the development `docker run` command. Rebuild and
republish it when dependencies change. Publishing is a separate, explicit step;
a local Docker build does not upload an image.

### Network smoke test

For the isolated RTSP metadata transport checks, including the pinned upstream
payloader build, runtime dependency probe and offline TCP/UDP receiver checks,
see [the metadata experiment](experiments/rtsp_metadata/README.md).
The `dev` and normal application runtime images include the same pinned plugin.
The plugin requires GStreamer 1.20+; the documented Trixie environment uses
GStreamer 1.26.2. See
[live RTSP metadata](docs/RTSP_METADATA.md) for configuration/profile control and the
`unit_tests/rtsp_metadata_smoke.py` receiver checks.

With a running emulator, Python 3 can check the default SOAP service configuration,
returned URLs, snapshot retrieval, unicast and multicast discovery, and live video
and audio RTP over both TCP and UDP:

```bash
python3 unit_tests/network_smoke.py \
    --host 192.168.1.10 --advertised-ip 192.168.1.10 \
    --multicast-interface 192.168.1.20
```

Here `--host` is the emulator address and `--multicast-interface` is a local IPv4
on the **test client's** LAN adapter. Replace both example addresses. For a test
in the server's own Linux network namespace use `--host 127.0.0.1` and select the
interface joined by discovery. This automated test complements the Windows/VMS
acceptance steps in [the mirrored guide](docs/WSL2.md); it does not configure
firewalls. The test assumes authentication is disabled and creates a short-lived
PullPoint subscription. The bundled configuration enables `digest/ws-security`,
so set `authentication` to `none` in a separate test configuration before starting
the server. The Docker distribution CI mounts a temporary `common.config` with
this override for its network check; the built and published image retains the
bundled authentication setting.

After changing event delivery, also run `python3 unit_tests/event_delivery_smoke.py`
against the same source-built server. It checks two independent PullPoints,
matching live notifications, message limits, synchronization and unsubscribe.
See [shared event delivery](docs/EVENT_DELIVERY.md) for the pinned XML validation
command and subscription simulation limits.

HTTPS is enabled by default on TCP 8443 alongside HTTP 8080. See
[HTTPS](docs/HTTPS.md) for certificate settings and
`python3 unit_tests/https_smoke.py --binary build/main` for the transport matrix.

For RTSP/RTP over the HTTP/HTTPS listeners, run
`python3 unit_tests/rtsp_http_smoke.py --binary build/main --network-smoke` in the
dev container. See [RTSP tunnel validation](docs/RTSP_HTTP.md).

Run `python3 unit_tests/rtsp_backchannel_smoke.py --binary build/main` in the
dev container for tagged receive and capture checks. Add `--speaker` after
connecting the default audio device. See [audio backchannel](docs/RTSP_BACKCHANNEL.md).

For live audio, create a disposable multichannel configuration and run the
source-built emulator against it. Run the receiver checks in the same Linux
network namespace or publish the required loopback ports. The receiver needs
the FFmpeg command-line decoder.

```bash
python3 unit_tests/rtsp_forward_audio_smoke.py --config /tmp/osrv-live-audio --configure
ONVIF_DISCOVERY_INTERFACE_IPV4=127.0.0.1 ./build/main /tmp/osrv-live-audio
# In another terminal, with the emulator running:
python3 unit_tests/rtsp_forward_audio_smoke.py --config /tmp/osrv-live-audio
```

Use a new fixture path and add `--metadata-disabled` to the configure command
for a metadata-disabled run. To schema-check the SOAP messages, prepare the
[pinned ONVIF cache](docs/NVR_PROTOCOL.md) and pass its directory as
`--contract` to the receiver. Run the receiver with `--browser` in the
Chromium/Selenium validation environment to exercise the editor against a
fresh fixture.
