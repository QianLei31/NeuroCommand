<div align="center">

<img src="docs/assets/hero_banner.jpg" alt="NeuroCommand Hero Banner" width="100%" />

# NeuroCommand

**Mission-Control Grade 1,024-Channel Real-Time Neural Electrophysiology & BMI Acquisition Suite**

*High-Throughput C++17 / Qt 6 Desktop Command Center for Live Multi-Channel Acquisition, 4-Phase TDM Demultiplexing, Array-Wide Spectral Diagnostics, Online Spike Sorting/Retention, and Bidirectional Neuromodulation*

[![Release](https://img.shields.io/badge/Release-v6.0.39-00E5FF?style=for-the-badge&logo=github)](https://github.com/QianLei31/NeuroCommand/releases/latest)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)](CMakeLists.txt)
[![Qt 6](https://img.shields.io/badge/Qt-6.5%2B-41CD52?style=for-the-badge&logo=qt&logoColor=white)](https://www.qt.io/)
[![Channels](https://img.shields.io/badge/Array-256%20%2F%201024%20Ch-6366F1?style=for-the-badge)](#core-capabilities)
[![License: MIT](https://img.shields.io/badge/License-MIT-F59E0B?style=for-the-badge)](LICENSE)

[**English**](README.md) · [**简体中文**](README_CN.md) · [**Download Win64 Release**](https://github.com/QianLei31/NeuroCommand/releases/latest) · [**Changelog**](CHANGELOG.md)

</div>

---

## Why NeuroCommand?

Modern high-density Brain–Machine Interface (BMI) ASICs and FPGA acquisition boards stream **tens of megabytes per second** across hundreds to thousands of neural channels. Generic oscilloscopes cannot demultiplex 4-phase TDM neural arrays, compute input-referred noise spectral density in $\mathrm{nV}/\sqrt{\mathrm{Hz}}$, or detect and retain action potentials across 256–1,024 electrodes simultaneously without dropping frames.

**NeuroCommand** (Neural Signal Command Center V6) unifies **hardware bring-up, real-time visualization, full-array spectral characterization, online spike detection, lossless gap-aware recording, multi-part BIN replay, and safety-guarded electrical stimulation** into a single native **C++17 / Qt 6** command center—engineered from the ground up for zero-drop determinism.

| Metric | Specification |
| :--- | :--- |
| **Array Scale** | **256** Direct ADC Channels · **1,024** 4-Phase TDM Electrodes (`R0–R3`) |
| **Sustained Throughput** | **20+ MB/s** (`73.7 GB/h`) zero-drop TCP stream reconstruction at **20 kS/s/ch** |
| **Wire Protocols** | `U32 / count20`, Packed `U16 / count4`, Grouped `/28 B16 A5D Tag20` (32× tag verification) |
| **Integrated Workspaces** | **7** Dedicated Pages + Collapsible **16×16** Live Activity Heatmap & Hardware Sidebar |
| **Signal Processing** | Open Ephys MIT Butterworth Bandpass + Legacy Cascade · SNDR / ENOB / SFDR / THD / FoM · `dBFS` / `dBV/√Hz` / `nV/√Hz` |
| **Zero-Hardware Tryout** | Built-in Multi-Waveform TCP Neural Simulator (`Spike` / `Sine` / `Band-Limited Noise`) |

---

## Visual Tour & Live Interface Showcase

> Every screenshot below is captured live from **NeuroCommand v6.0.39** running at **20 kS/s/ch (~19.7 MB/s)** with **0 dropped frames**.

### 1. Real-Time Multi-Channel Neural Monitor & Live 16×16 Activity Heatmap
Dual-column adaptive stack rendering (up to 32 simultaneous traces per view) paired with an always-accessible **16×16 array AC-RMS / Peak heatmap**, channel pinning, saturation/gap indicators, and frame-exact throughput telemetry.

<p align="center">
  <img src="docs/assets/01_realtime_monitor.png" alt="Real-Time Multi-Channel Neural Monitor" width="100%" />
</p>

### 2. Array-Wide 256 / 1,024-Channel Online Spike Retention (Blackrock-Style Grid)
Dedicated multi-threaded online spike detection across the entire array simultaneously. Displays overlaid threshold-aligned action potentials in **input-referred µV** (60× / 180× gain), top-triggered channel quick-jump pills, temporal trace fading, and non-modal single-channel inspector popouts.

<p align="center">
  <img src="docs/assets/03_spike_retention.png" alt="Array-Wide 256-Channel Spike Retention" width="100%" />
</p>

### 3. Precision Spectral Analysis & Full-Array Spectrum Overlay
<table>
  <tr>
    <td width="50%">
      <img src="docs/assets/04_unified_analyzer.png" alt="Unified Time & FFT SNDR Analyzer" width="100%" />
      <p align="center"><b>Unified Signal Analyzer</b> — Synchronized time/log-FFT plots with real-time <code>SNDR</code>, <code>ENOB</code>, <code>SNR</code>, <code>SFDR</code>, <code>THD</code>, <code>IRN</code>, and <code>FoM</code> telemetry.</p>
    </td>
    <td width="50%">
      <img src="docs/assets/05_array_spectrum.png" alt="256-Channel Array-Wide Spectrum Overlay" width="100%" />
      <p align="center"><b>Array-Wide Spectrum Overlay</b> — Instantaneous 256 / 1,024-channel Hann-averaged PSD overlay with switchable <code>dBFS</code>, <code>dBV/√Hz</code>, and <code>nV/√Hz</code> scales.</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/assets/02_spike_sweep.png" alt="Real-Time Spike Sweep & Raster" width="100%" />
      <p align="center"><b>Real-Time Spike Sweep</b> — 40 Hz sweep oscilloscope with orange threshold-crossing rasters, Open Ephys Butterworth / legacy bandpass, 50/60 Hz notch, and bounded rectangle zoom.</p>
    </td>
    <td width="50%">
      <img src="docs/assets/06_raw_overlay.png" alt="256-Channel Raw Waveform Overlay" width="100%" />
      <p align="center"><b>256-Channel Raw Overlay</b> — High-density extrema-preserving raw voltage envelope across all 256 ADCs simultaneously for instant array-wide glitch & artifact screening.</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/assets/07_startup_diagnostics.png" alt="3-Step Startup Diagnostics & Noise ASD" width="100%" />
      <p align="center"><b>3-Step Startup Diagnostics</b> — Automated link & register scan, full-array input-referred background noise ASD (<code>nV/√Hz</code> before/after filtering), software spike-injection self-test, and JSON report/baseline export.</p>
    </td>
    <td width="50%">
      <img src="docs/assets/08_channel_map.png" alt="1024-Channel Physical Routing Map & SPI/Stimulator Control" width="100%" />
      <p align="center"><b>1024-Ch Routing Map &amp; Bidirectional SPI/Stim</b> — Visual block/electrode selector with batch <code>REC / DAC / CT</code> register programming, 32-bit SPI console, and safety-guarded biphasic stimulator control.</p>
    </td>
  </tr>
</table>

### 4. Four Runtime Themes for Dark-Room & Bright-Lab Workflows
Switch effortlessly at runtime between **Dark**, **Soft-Dark**, **Midnight-Indigo**, and **Light** palettes—complete with harmonious multi-channel waveform color ramps.

<table>
  <tr>
    <td width="50%">
      <img src="docs/assets/09_theme_midnight.png" alt="Midnight-Indigo Theme" width="100%" />
      <p align="center"><b>Midnight-Indigo Theme</b> (Electrophysiology Rig / Low-Glare Mode)</p>
    </td>
    <td width="50%">
      <img src="docs/assets/10_theme_light.png" alt="Light Theme" width="100%" />
      <p align="center"><b>Light Theme</b> (Publication Figures &amp; Bright Lab Environment)</p>
    </td>
  </tr>
</table>

---

## System Architecture

All 7 workspaces consume a **single unified `SessionHub` timeline**, ensuring seamless switching between live TCP hardware acquisition and multi-part `.bin` file replay without tearing down views, losing TDM phase alignment, or interrupting background recording.

```mermaid
flowchart LR
    subgraph Sources ["Data Sources"]
        HW["BMI ASIC / FPGA<br/>(TCP Dual-Port / SPI)"]
        SIM["Built-in Simulator<br/>(Spike / Sine / Noise)"]
        BIN["Multi-Part .bin +<br/>session.json Replay"]
    end

    subgraph Ingress ["Deterministic Ingress & Demux"]
        RX["SocketReceiver<br/>U32 · U16 · /28 A5D Tag20"]
        HUB["SessionHub<br/>Frame-Stamped Coordinates<br/>Causal 4-Phase TDM Tracker"]
    end

    subgraph Consumers ["Parallel Real-Time Engines"]
        RT["Realtime Monitor &<br/>Raw Overlay + 16×16 Map"]
        SPK["SpikeDetectWorker<br/>Open Ephys DSP + SnippetStore<br/>(256 / 1024 Ch Retention)"]
        FFT["SNDR Calculator &<br/>Array-Wide PSD Engine<br/>(dBFS · dBV/√Hz · nV/√Hz)"]
        DIAG["3-Step Chip Diagnostics<br/>Register Verify · Noise ASD"]
        REC["RecordingWorker<br/>Frame-Aligned Split BIN +<br/>Gap Manifest & MATLAB Export"]
    end

    HW --> RX
    SIM --> RX
    RX --> HUB
    BIN --> HUB

    HUB --> RT
    HUB --> SPK
    HUB --> FFT
    HUB --> DIAG
    HUB --> REC
```

---

## Core Capabilities

- **Unified Single-Timeline Acquisition & Replay (`SessionHub`)**
  - Seamlessly switch between live FPGA TCP streams and read-only multi-part `.bin` playback (1× real-time pacing, seek slider with gap & trigger markers, pause/resume) without touching hardware registers.
  - Frame-stamped coordinates preserve exact TDM electrode identity (`R0–R3`) across upstream packet gaps, queue backpressure, page switches, and replay seeks.
- **Multi-Protocol Wire Decoder & Hardware Integrity**
  - Native support for `U32 / count20`, packed `U16 / count4`, and grouped `/28 B16` little-endian streams (32× redundant `A5D:20-bit` tag verification with fail-closed validation).
  - Global SPI `Direct / TDM` hardware mode switching with MUX readback verification and automatic causal 4-phase TDM evidence archiving.
- **Research-Grade DSP & Array Characterization**
  - **Optional Open Ephys-Compatible Bandpass**: Incorporates unmodified MIT-licensed `DspFilters` (`Butterworth::Design::BandPass<2>` DirectFormII) alongside the default cascade filter, with zero-state startup blanking guards.
  - **Precision ADC & Noise Metrics**: Coherent-gain-corrected Hann/Blackman/FlatTop windowed FFT computing `SNDR`, `ENOB`, `SNR`, `SFDR`, `THD (odd/even)`, `IRN`, `FoM`, and physical `nV/√Hz` noise spectral density across all 256/1,024 channels.
- **Loss-Aware Recording & MATLAB / Scientific Export**
  - Frame-aligned multi-part `.bin` splitting with `session.json` metadata manifests recording exact `gaps` arrays (distinguishing synthetic ingress padding from true zero ADC codes) and threshold-triggered capture markers.
  - One-click **MATLAB export** with shared validity masks and `NaN`-aware reader APIs (`read_adc_channel(folder, ch, true)` and `read_tdm_ele(folder, ele, true)`).
- **Bidirectional SPI & Safety-Guarded Electrical Stimulation**
  - Direct 32-bit binary SPI console, customizable quick-command macros, batch `REC / DAC / CT` register configuration on the 1,024-channel topology map, and explicit per-endpoint stimulation target tracking with confirmation & emergency shutdown.

---

## 30-Second Quick Start (No Hardware Required!)

Want to experience live 256-channel neural acquisition, spike detection, and array spectrum analysis right now without a physical BMI board?

1. **Download** the standalone Windows x64 package from [**Releases (v6.0.39)**](https://github.com/QianLei31/NeuroCommand/releases/latest) (`NeuroCommand_v6.0.39_Win64.zip`).
2. **Extract & Run** `NL_CommandCenter_v6_qt.exe` (zero installation, zero license prompts, all Qt 6 runtime DLLs bundled).
3. Click the **Settings (⚙)** icon in the top-right corner → enable **Built-in Local Test Source** (`本机测试 / 内置模拟源`), pick a waveform:
   - `spike` — Realistic 256-channel action potential bursts & background noise (ideal for **Realtime Monitor**, **Spike Sweep**, **Spike Retention**).
   - `sine` — Precision multi-frequency test tones (ideal for **Analyzer SNDR/ENOB** & **Array-Wide Spectrum**).
   - `noise` — Calibrated band-limited front-end noise (ideal for **Startup Diagnostics** `nV/√Hz` ASD).
4. Click **Start Receive (`▶ 开始接收`)** in the top toolbar and explore all 7 workspaces live!

> You can also run the standalone simulator headless from the CLI:
> ```powershell
> .\NL_CommandCenter_v6_qt.exe --dummy-server --waveform spike --port 10086
> ```
> Additional Python test-stream generators are included under [`tools/`](tools/).

---

## Building from Source

NeuroCommand is a **clean, self-contained CMake + Qt 6 project** with **zero external proprietary dependencies** (no OpenSSL or commercial SDK required).

### Prerequisites
- **CMake** ≥ 3.20
- **C++17 Compiler** (MinGW-w64 GCC 11+ / MSVC 2022 on Windows, GCC / Clang on Linux)
- **Qt 6** (`Core`, `Gui`, `Widgets`, `Network`, `OpenGL`, `OpenGLWidgets`, `Concurrent`)

### Build & Run (Windows — MinGW + Qt 6)

```powershell
git clone https://github.com/QianLei31/NeuroCommand.git
cd NeuroCommand

cmake -S . -B build -G "MinGW Makefiles" `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_PREFIX_PATH="C:/Qt/6.5.3/mingw_64"

cmake --build build --target NL_CommandCenter_v6_qt -j 8
.\build\NL_CommandCenter_v6_qt.exe
```

### Run Automated Test Suite

NeuroCommand ships with a comprehensive CTest suite covering wire protocols, TDM frame reconciliation, SNDR/FFT reference parity, spike filtering & retention, multi-part recording/replay, and full offscreen Qt UI workflows:

```powershell
cmake --build build -j 8
ctest --test-dir build --output-on-failure
```

---

## Repository Layout

```text
NeuroCommand/
├── CMakeLists.txt                  # Standalone C++17 / Qt 6 build & CTest configuration
├── NL_CommandCenter_v6_config.ini  # Default plain-text configuration template
├── src/
│   ├── core/                       # Wire protocols, SPI/Stim codecs, TDM & observation models
│   ├── network/                    # TCP receiver, frame sorter, timestamp checker, BIN replay
│   ├── data/                       # Lock-free ring buffers & channel data store
│   ├── signal/                     # SNDR/FFT, Array Spectrum, Spike filter/probe/store, DC tracker
│   ├── service/                    # SessionHub, TDM phase session, SpikeDetectWorker, ChipDiagnostics
│   ├── io/                         # Loss-aware session recorder, JSON manifest, MATLAB exporter
│   ├── ui/                         # 7 Mission-Control panels, widgets, 16×16 map & QSS themes
│   └── third_party/open_ephys/     # Unmodified MIT-licensed DspFilters (Butterworth bandpass)
├── tests/                          # Unit, protocol, DSP, and offscreen full-UI regression tests
├── tools/                          # Python multi-channel & spike TCP stream generators
└── docs/                           # Technical design notes, filter notices & showcase assets
```

---

## Open-Source License & Acknowledgments

- **License**: Released under the [**MIT License**](LICENSE).
- **Third-Party DSP**: Optional Open Ephys-compatible bandpass filtering uses the unmodified MIT-licensed `DspFilters` library by Vincent Falco (via Open Ephys GUI v1.0.2). See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and [`docs/OPEN_EPHYS_FILTER_NOTICE.md`](docs/OPEN_EPHYS_FILTER_NOTICE.md).
- **GUI Framework**: Built with [Qt 6](https://www.qt.io/).

<div align="center">

**Built for Neural Engineering & High-Density BMI Research**  
If NeuroCommand accelerates your electrophysiology or chip bring-up workflow, consider starring the repository!

</div>
