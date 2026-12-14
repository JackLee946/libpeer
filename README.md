# libpeer - Portable WebRTC Library for IoT/Embedded Device

![build](https://github.com/sepfy/pear/actions/workflows/build.yml/badge.svg)

libpeer is a WebRTC implementation written in C, developed with BSD socket. The library aims to integrate IoT/Embedded device video/audio streaming with WebRTC, such as ESP32 and Raspberry Pi

### Features

- Video/Audio Codec
  - H264
  - G.711 PCM (A-law)
  - G.711 PCM (µ-law)
  - OPUS
- DataChannel
- STUN/TURN
- IPV4/IPV6
- Signaling
  - [WHIP](https://www.ietf.org/archive/id/draft-ietf-wish-whip-01.html)
  - MQTT

### Dependencies

* [mbedtls](https://github.com/Mbed-TLS/mbedtls)
* [libsrtp](https://github.com/cisco/libsrtp)
* [usrsctp](https://github.com/sctplab/usrsctp)
* [cJSON](https://github.com/DaveGamble/cJSON.git)
* [coreHTTP](https://github.com/FreeRTOS/coreHTTP)
* [coreMQTT](https://github.com/FreeRTOS/coreMQTT)

### Building with the helper scripts

`scripts/` contains a wrapper per platform. Both use `build/` as the CMake build
tree and `out/` for deliverables, and create either directory when missing.
`out/` is recreated on each run, so it never holds stale artifacts.

| | Linux / macOS | Windows |
|---|---|---|
| default | `./scripts/build.sh` | `scripts\build.bat` |
| architecture | host default | `-Arch Win32` / `-Arch x64` |
| debug | `--debug` | `-Config Debug` or `-Debug` |
| skip tests | `--no-tests` | `-NoTests` |
| skip example | `--no-examples` | `-NoExamples` |
| P2P only | `--no-signaling` | `-NoSignaling` |
| clean | `--clean` | `-Clean` |
| extra CMake args | passed through | `-DNAME=VALUE` |

Resulting layout:

```
out/lib/       peer.lib (Windows) or libpeer.so / libpeer.a
out/bin/       peer.dll (Windows shared builds), sample, test_* binaries
out/include/   peer.h, peer_connection.h, peer_signaling.h
```

Both scripts pick a Python interpreter for mbedtls code generation in this
order: the one you pass explicitly (`-Python <path>` on Windows, `PYTHON_EXE`
on Unix), then the system Python if it already has `jsonschema` and `Jinja2`,
then a virtual environment created inside the repository
(`.venv-win` / `.venv-linux`) with the packages installed into it. No global
setup is required either way.

Python is not used by libpeer itself: mbedtls 4.x generates several sources
(`error.c`, `psa_crypto_driver_wrappers.h`, ...) at build time, and those
generator scripts need `jsonschema` and `Jinja2`. The interpreter chosen by the
scripts is forwarded to every dependency sub-build via
`-DLIBPEER_PYTHON_EXECUTABLE`, so a vendor SDK's Python found in `/opt` cannot
be picked instead.

### Getting Started with Generic Example
- Copy URL from the test [website](https://sepfy.github.io/libpeer)
- Build and run the example
```bash
$ sudo apt -y install git cmake wget ffmpeg
$ git clone https://github.com/sepfy/libpeer
$ cd libpeer
$ cmake -S . -B build && cmake --build build
$ wget -O sample.mp4 \
    https://download.samplelib.com/mp4/sample-30s.mp4
$ ffmpeg -i sample.mp4 \
    -map 0:v:0 -vf fps=25 -c:v libx264 -profile:v baseline -pix_fmt yuv420p \
    -x264-params bframes=0:keyint=25:min-keyint=25:scenecut=0:repeat-headers=1 \
    -f h264 test.264 \
    -map 0:a:0 -ac 1 -ar 8000 -c:a pcm_alaw -f wav test.wav
$ ./build/examples/generic/sample -u <URL>
```
- Click Connect button on the website

### Examples for Platforms
- [ESP32](https://github.com/sepfy/libpeer/tree/main/examples/esp32): MJPEG over datachannel
- [PICO](https://github.com/sepfy/libpeer/tree/main/examples/pico): Ping pong with datachannel
- [Raspberry Pi](https://github.com/sepfy/libpeer/tree/main/examples/raspberrypi): Video and two-way audio stream

### Windows (MSVC)

Windows is supported through a separate CMake path that builds the dependencies
as subprojects instead of via `ExternalProject`. Both Win32 (x86) and x64 are
tested with Visual Studio 2019.

The dependencies under `third_party/` are tracked in this repository, so a
plain `git clone` is enough; there are no submodules to initialise.

mbedtls 4.x keeps its crypto implementation in the vendored TF-PSA-Crypto tree and
generates a few sources at build time, which requires Python packages:

```bat
git clone https://github.com/sepfy/libpeer
cd libpeer
python -m pip install "jsonschema>=3.2.0" "Jinja2>=2.10.3"
cmake -S . -B build -G "Visual Studio 16 2019" -A x64 -DENABLE_TESTS=ON
cmake --build build --config Release
build\tests\Release\test_peer_connection_loop.exe
```

`test_peer_connection_loop` is a self-contained regression test: it connects two
`PeerConnection`s over loopback host candidates and drives ICE, DTLS-SRTP and
SCTP end to end, so it needs no signaling server and no external network.

Notes:

- `GEN_FILES=ON` is set by the build because it defaults to `OFF` on Windows
  hosts; without it mbedtls' generated sources are missing and its targets end up
  empty.
- Pass `-DPython3_EXECUTABLE=<path>` if CMake picks up a different interpreter
  than the one the packages were installed into.
- `-DLIBPEER_ENABLE_SIGNALING=OFF` builds only the peer-to-peer stack, without
  the MQTT/HTTP signaling code (and without needing coreHTTP's llhttp sources).
- `test_peer_connection` (the older pthread-based test) is skipped on Windows;
  `test_peer_connection_loop` covers the same path there.

