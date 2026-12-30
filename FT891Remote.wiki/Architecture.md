# Architecture

## Repository layout

| Folder | Contents |
|---|---|
| `common/` | the control protocol, the CAT description loader, FT-891 helpers (modes, bands, WIDTH table, frequency parser), the audio engine (PortAudio; Oboe on Android), Opus, encryption |
| `common/denoise/` | HamNoise's denoise: the receive-path pipeline, and the C entry points of the core |
| `server/` | the serial link, the FT-891 controller, the network core, the station wiring, the window and the headless daemon, serial port recognition |
| `client/` | the network and audio core, the rigctld port, and `qml/`: the bridge to QML and the pages |
| `data/cat/` | `ft891.json`, the CAT description, and its format |
| `test/` | the simulator, the test programs, the QML tests |
| `packaging/` | Debian packaging, systemd unit, manual pages, AppStream, build dependencies |
| `android/` | the Android manifest, activity and service |
| `installer/` | the Windows installer script |

## The server

```mermaid
flowchart TB
    L[Ft891Link<br/>serial queue] <--> C[Ft891Controller<br/>poll, state, settings, memories]
    C <--> S[ServerCore<br/>network, auth, guards, audio]
    W[ServerWindow or headless] --> ST[Station<br/>wiring, settings]
    ST --> C
    ST --> S
```

- **Ft891Link** owns the serial port. Requests wait in queues by priority —
  operator commands, read-backs, polling, background reads — one request in
  flight at a time. An answer is matched to the request by what it starts
  with, not by the order requests went out; a request may carry its own
  timeout.
- **Ft891Controller** polls frequency, mode, TX state and meters, and one
  front-panel setting per cycle; keeps the radio's state and the value of
  every setting; checks every value against the description before sending
  it and reads it back after; reads the memories one at a time.
- **ServerCore** handles the network: the handshake, the password, the
  commands of the client, the audio, and the guards (dead man, band edges,
  tuner cycle and keyer apart from the PTT).
- **Station** wires them together and loads the settings, for the window and
  the daemon alike.

### The receive path

```
radio ──USB audio──▶ AudioEngine ──▶ Denoiser ──▶ Opus ──▶ UDP ──▶ client
```

The denoise sits between the capture ring and the encoder, so the audio never
leaves the process: HamNoise's core used to run in a browser, writing into a
virtual cable that the server then captured through a second stream, and the
buffers of the two added up to most of the delay. `Denoiser` is the pipeline
that surrounded the core in the browser — 48 kHz down to 9.6 kHz, 96-sample
hops, the dry signal delayed by the model's look-ahead and crossfaded with the
denoised one, back up to 48 kHz — in C++, with the buffer the operator chooses
in front of it.

The core is HamNoise's published `denoise.wasm`: two INT8 networks with their
weights, the kernel, and their own 21 MB of memory, importing nothing at all.
It is embedded in the server as a Qt resource and run by wasm-micro-runtime,
statically linked — a fast interpreter with SIMD, no JIT and no WebView, so the
server stays one executable. `common/denoise/wasmcore.cpp` loads it and
answers the entry points of `common/denoise/core_abi.h`; with
`-DFT891_DENOISE=OFF` a stub is linked instead, the denoiser reports itself
unavailable, and the audio passes untouched.

## The client

- **ClientCore** runs the connection and the audio in its own thread.
- **Ft891Bridge** exposes the radio to QML: state, values, the description
  of every command, and the actions.
- The **QML pages** are drawn from the description: `SettingRow` turns a
  command into a switch, segments, a list, a slider or a text field.
- **RigctldServer** is the rigctld-compatible port.

## The control protocol

TCP carries the control, UDP the audio. The handshake starts with the magic
`F891` — the programs do not talk to RemoteRig — then a challenge, the
client's answer built from the password, and `authOk`. After that, JSON
messages:

| Message | Direction | Meaning |
|---|---|---|
| `state` | server → client | frequency, mode, VFO/memory, TX, meters… |
| `vals` | server → client | settings and memories that changed (deltas) |
| `progress` | server → client | Read all progress |
| `notice`, `error` | server → client | messages for the operator |
| `cmd` | client → server | set a setting, tune, PTT, memory read/write/recall… |
| `ping`, `pong` | both | liveness and round-trip time |

Memories travel as settings named `MEM:<channel>`.

## Changing a setting

1. The client sends `cmd` `set` with the code and the values.
2. The server checks them against the description (and the WIDTH table for
   the current mode), builds the CAT frame and sends it.
3. It reads the setting back, and sends the new value to the client in a
   `vals` delta: the display always shows what the radio kept, not what was
   asked.
