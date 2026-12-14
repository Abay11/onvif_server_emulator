# How to Build OnvifServerEmulator

## Getting the Source

This project is [hosted on GitHub](https://github.com/Abay11/onvif_server_emulator). You can clone this project directly using this command:
```
git clone https://github.com/Abay11/onvif_server_emulator.git
```

# Dependencies

To build OnvifServerEmulator:

* OpenSSL 3.0 or newer (libcrypto, libssl) and development headers (`libssl-dev`)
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
	- plugins-bad

Audio backchannel uses the RTSP session snapshot API available since GStreamer
**1.20**. The default enabled metadata feature needs the pinned gst-plugins-rs
ONVIF plugin **0.13.7**.
Building that plugin requires Rust 1.71+ and Cargo; the documented Docker build
provides them. CMake requires the RTSP Server, app, video, RTSP, RTP and SDP
development libraries and Pango/Cairo development headers (`libpango1.0-dev`).
Live Media2 OSDs use GStreamer's `cairooverlay` element, packaged with the
good plugins, and the DejaVu Sans family. Streaming also uses GLib/GObject;
AAC/G726 encoding uses gst-libav/FFmpeg. JPEG input uses GStreamer’s JPEG decoder. The Dockerfile installs
the base/good/bad/x/libav plugin packages and DejaVu fonts explicitly. Debian's
bad and libav plugin packages include additional codecs or depend on their
libraries. The emulator uses baseline JPEG for video.

Boost.Test is needed for CTest. Optional XML checks use lxml, xmlschema,
elementpath and, for the Python metadata server, PyGObject/introspection.
Browser checks use Selenium with Chromium/ChromeDriver; these browser tools are
not installed by the normal `dev` target.

See the [dependency inventory](docs/DEPENDENCIES.md) for licenses and
build-specific dependency inventories. The project publishes source code.
The [distribution notes](docs/DISTRIBUTION.md) describe the source bundle
and the obligations of anyone who redistributes a local build.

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
  libpango1.0-dev \
  libgstreamer-plugins-base1.0-dev \
  libgstreamer-plugins-bad1.0-dev \
  gstreamer1.0-rtsp \
  libgstrtspserver-1.0-dev \
  gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad \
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

Build your image from a local checkout.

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
    --mount type=bind,src=/etc/localtime,dst=/run/onvif-localtime,readonly \
    -e TZ=:/run/onvif-localtime \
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
    --mount type=bind,src=/etc/localtime,dst=/run/onvif-localtime,readonly \
    -e TZ=:/run/onvif-localtime \
    -e ONVIF_ADVERTISED_IPV4=192.168.1.10 \
    -e ONVIF_DISCOVERY_INTERFACE_IPV4=192.168.1.10 \
    -v "$(pwd)/server_configs:/app/server_configs" \
    --name onvif-server-emul osrv-image:latest
```

The shipped initial archive setup writes to the configuration directory.
For a read-only mount with an empty archive, set `recording.initialize_archive`
to `false` before adding `:ro` to the mount. See
[custom configuration](README.md#custom-configuration-and-persistence).

For a local-only TCP test with manual device registration:

```bash
docker run --rm --init \
    --mount type=bind,src=/etc/localtime,dst=/run/onvif-localtime,readonly \
    -e TZ=:/run/onvif-localtime \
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
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DENABLE_UNIT_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/main ./server_configs
```

Do not share the development build volume between concurrent build containers.
To run network services from this development container, add Linux host networking and the advertised/discovery environment variables
shown above (or the local-only TCP mappings for a limited test).

### Video and file input

Live video and replay use baseline JPEG over RTP. Profile dimensions must be
multiples of eight from 8 to 2040 pixels per axis. Profile settings control frame
rate and JPEG quality. Output bandwidth varies with image content.

Set `fileStreaming.enabled=true` and `fileStreaming.filePath` in `common.config`
to a readable JPEG still or a numbered sequence such as `/media/frame%03d.jpeg`.
A sequence uses one `%d` or `%0Nd` placeholder with padding width `N` from 1 to 9.
Number frames consecutively from zero. The server loops the sequence and uses
the configured frame rate. File-backed live feeds keep their existing synthetic
audio and profile tracks. See [configuration upgrade](docs/NVR_CHANNELS.md#upgrade-saved-video-configuration)
for installations with older catalogs or archives.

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
the server.

After changing event delivery, also run `python3 unit_tests/event_delivery_smoke.py`
against the same source-built server. It checks two independent PullPoints,
matching live notifications, message limits, synchronization and unsubscribe.
See [shared event delivery](docs/EVENT_DELIVERY.md) for the pinned XML validation
command and subscription simulation limits.

Run the Recording Control and Receiver regression scenarios with the pinned
ONVIF 26.06 contract cache documented in [NVR protocol](docs/NVR_PROTOCOL.md).
The script starts source-built processes with disposable configuration copies.
It exercises incoming UDP, interleaved TCP, and HTTP-tunneled RTSP, SOAP
lifecycles, priority arbitration, Search and Replay, and PullPoint events.
The decoded timestamp checks in the recording storage and live JPEG scripts
use Python GStreamer bindings and Tesseract with English data. On Trixie,
install `python3-gi`, `gir1.2-gstreamer-1.0`, `tesseract-ocr`, and
`tesseract-ocr-eng` for these checks.

```bash
python3 unit_tests/dynamic_recording_smoke.py --binary build/main --contract /path/to/contract
python3 unit_tests/recording_storage_smoke.py --binary build/main --contract /path/to/contract
```

HTTPS is enabled by default on TCP 8443 alongside HTTP 8080. See
[HTTPS](docs/HTTPS.md) for certificate settings and
`python3 unit_tests/https_smoke.py --binary build/main` for the transport matrix.

For Replay Configuration, start the source-built emulator on loopback with a
fresh configuration copy, `authentication=none` and
`recording.initialize_archive=true`. Pass the same configuration directory to
the replay smoke test.

```bash
python3 unit_tests/replay_configuration_smoke.py --config /tmp/osrv-replay-config
```

Pass `--contract` with the [pinned ONVIF 26.06 cache](docs/NVR_PROTOCOL.md) to
validate Replay SOAP messages against the WSDL and schema imports.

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

Run the Media2 OSD lifecycle and live JPEG checks using the pinned
[ONVIF 26.06 schema cache](docs/NVR_PROTOCOL.md).

```bash
python3 unit_tests/media2_osd_smoke.py --binary build/main --contract /path/to/contract
python3 unit_tests/jpeg_video_smoke.py --binary build/main --contract /path/to/contract
python3 unit_tests/ptz_smoke.py --binary build/main --contract /path/to/contract
```

See [Media2 on-screen display](docs/MEDIA2_OSD.md) for the supported options.
Add `--browser` to `media2_osd_smoke.py` in the Chromium/Selenium environment
to exercise the NVR Channels OSD editor.
