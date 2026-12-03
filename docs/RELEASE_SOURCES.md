# Source bundle for a local build

The emulator uses baseline JPEG over RTP for live video and replay. The project
distributes its original code under GPL-3.0-only. Third-party components retain
their licenses and notices.

Build the runtime image and export its matching source bundle from the same
checkout and build context. Follow the [distribution instructions](DISTRIBUTION.md)
for the Docker commands, checksum verification, and extraction steps.

The source bundle includes the application, the metadata plugin and its Rust
dependencies, the exact Debian source packages and patches, and their original
license notices. `BINARY_SHA256SUMS` and `debian-source-packages.tsv` identify the
runtime build covered by the bundle.
