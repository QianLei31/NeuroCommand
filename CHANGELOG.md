# Changelog

All notable engineering updates to **NeuroCommand (Neural Signal Command Center V6)** are documented below.

## Version 6.0.39 (2026-11-27)

- Start-up check page redesigned. One header row carries the page name, provenance, the capture summary, protocol options (in their own dialog), report export and a More menu (import measured noise, read-only scan, save or load a baseline). Capture settings stay on the page in one row. Three step cards 鈥?configuration, background noise, spike check 鈥?each show their status, result and action; progress appears inside the running step. Charts take most of the height and open on the background spectrum; filter and gain settings sit in one row under the charts, and spike-injection settings fold into a one-line summary that expands on demand.
- The start-up array map uses the sidebar's colour ramp with its own legend; invalid ADCs are hatched. Attention items are grouped per ADC. Units are 碌V; background spectra are plotted in nV/鈭欻z.
- Spin boxes show quiet chevrons in every theme, control group titles are neutral, and the receive status no longer shows a doubled dot. Fractional settings hide trailing zeros; stored precision is unchanged.
- The realtime Spike page has a title; its footer and the Spike retention footer report routine state without coloured boxes.
- New installations open the realtime page in AC with per-row ranges and a 0.5 s window, the raw overlay with automatic Y, and the realtime Spike page with a 0.05 V ADC-side span. Saved settings are not changed.
- No changes to acquisition, recording, file formats, detection, filtering or hardware commands.

## Version 6.0.38 (2026-11-26)

- Spike retention shows the most-triggered source channels and their counts directly above the grid. Up to four shortcuts fit according to available width; the full list remains accessible on narrow screens. In dense overview mode, threshold lines appear on hover or selection; individual detail views keep their threshold.

## Version 6.0.37 (2026-11-26)

- Spike retention shows the TDM mapping check above the grid. The triggered-channel menu lists retained counts across every page, using source ADC and relative slot IDs. Choosing a result locates the ADC and opens its retained waveform; page badges count channels with at least one retained snippet.

## Version 6.0.36 (2026-11-26)

- The array spectrum page opens directly on the 256/1024-channel overlay. Its controls use the same sidebar as Raw Overlay. Select a single ADC to compare its slots on the same plot; hovering shows their values at one frequency. No heatmap or second plot. While waiting, only source/window status is shown.

## Version 6.0.35 (2026-11-26)

- Packed U16 and grouped /28 live ingress coalesce into 64-frame blocks; complete tail frames are released after a short (8 ms target) wait even while the socket stays connected.
- Live mode controls and recording settings show the automatic TDM evidence budget, destination and stop conditions. Playback does not create an evidence archive.
- Spike grids only fetch visible snippets; changing pages redraws from the full retained store. Large channel analyzer plots preserve per-pixel extrema for drawing without reducing measurement data.

## Version 6.0.34 (2026-11-26)

- Both analyzer views share three spectrum units: dBFS (coherent-gain-corrected tone spectrum), dBV/鈭欻z (one-sided voltage density in dB), and nV/鈭欻z (physical voltage density). The nV axis defaults to logarithmic spacing with physical tick values, with an optional zero-based linear scale. The dB modes use equally spaced decibel ticks, never a second logarithm. The heatmap, overlay, selected ADC, and hover readings use the same conversion.
- The ADC reference for 0 dBFS is a sine with 1.8 V peak-to-peak. Density modes can show either ADC output or input-equivalent voltage using the explicit gain. Changing units re-renders cached data; it does not change the measurement or FFT statistics.

## Version 6.0.33 (2026-11-26)

- Analyzer / All-channel spectrum: a common-scale frequency heatmap and a full overlay of all 256 ADCs or all 1024 TDM slots. Select a heatmap cell to compare ADC-side or input-referred spectra for that ADC (R0鈥揜3 together in TDM). The overlay includes unselected lanes, not just a summary curve.
- Each row uses raw ADC codes, mean removal, a symmetric Hann window and one-sided PSD. Non-overlapping windows are averaged in linear power. Minimum/default FFT length is 2048 samples **per lane**; 4096, 8192 and 16384 are available, with at most 32768 samples/lane across averages. Input density is sqrt(PSD) divided by the displayed gain.
- Both plots use the same contiguous source frames. TDM uses source-relative slots and frame-rate/4, not a physical-electrode calibration. Missing/insufficient data clears the spectrum; switching heat/overlay, inspecting another ADC, or changing display units reuses the snapshot.

## Version 6.0.32 (2026-11-25)

- The four full TDM pages are now ADC ranges (0鈥?3, 64鈥?27, 128鈥?91, 192鈥?55). Each page has 64 ADC groups, each with four simultaneous traces: R0/R1 on top and R2/R3 below. Page changes remain display-only.
- The TDM picker mirrors the grouped view. Click a slot to toggle it or click an ADC heading to toggle all four. Direct mode remains a single 256-ADC grid.

## Version 6.0.31 (2026-11-25)

- Direct retention shows one 16-by-16 page, with an ADC number above every trace. Full TDM retention uses the same 256 ADC positions on four relative-slot pages (R0 to R3). Changing page does not reconfigure detection, switch the hardware or clear stored spikes.
- The TDM picker uses the same four pages and keeps selections across them. Small mixed-slot selections still fit in one comparison view; larger selections use slot pages. Detector IDs respect the manual phase offset.

## Version 6.0.30 (2026-11-25)

- Spike retention opens with the entire array: 256 direct channels or all 1024 TDM slots. Shared pins and the display pair no longer silently filter the default grid.
- Choose a subset on the retention page by clicking channel numbers or entering ranges. Custom lists are separate for direct and TDM. Filtering only changes the display, not acquisition, detection, stored amplitudes, or the TDM phase guard.

## Version 6.0.29 (2026-11-25)

- Stimulation shutdown has an explicit target selector outside the scroll area. Pending and transmitted targets are tracked separately by endpoint, block, address and DAC. A missing reply leaves the target uncertain and available for retry. These are software command records, not physical output measurements.
- Record and receive buttons ignore bare Space. A close-in-progress dialog shows elapsed time and lets the user cancel automatic window closure without interrupting queued writes.
- Low space disarms threshold recording and is checked before opening another file. Timed auto-stop and low-space stop report their different outcomes after draining.
- The console splitter frees space on small screens. Oversized queue items are distinguished from retryable backpressure. Axis labels no longer pad insignificant trailing zeros.

## Version 6.0.28 (2026-11-25)

- New recordings identify synthetic ingress padding in each part's optional `gaps` array (zero-based `first_frame` and `count`). The original integer BIN layout is unchanged. Replay skips these frames, marks the intervals on its slider, and preserves the source frame number across seeks and TDM demultiplexing. Real zero codes are not treated as gaps.
- MATLAB exports include a shared byte validity mask (one per phase for TDM). `read_adc_channel(folder,ch,true)` and `read_tdm_ele(folder,ele,true)` return doubles with NaN for known padding. Default sample reads remain integer. Positions of undocumented drops in legacy recordings cannot be recovered from their zero codes.
- Stimulator controls show decimal codes and nominal current, keep legacy binary settings compatible, validate whole batches before sending, and require confirmation for output. Closing uses the last sent or pending target on the same endpoint.
- Normal live stop and recording stop now drain asynchronously. Only the latter leaves live reception running. Closing a recording requires confirmation. Locally skipped display data is distinguished from a source gap.
- Compact startup geometry and a scrollable routing map improve the Channel Map page. The sidebar still uses the same 16-by-16 ADC overview. Spike clipping markers do not change the common observation scale. Downsampled plots preserve extrema; compact stack rows show the actual voltage bounds.

## Version 6.0.27 (2026-11-24)

- Spike retention redraws the affected lane's retained traces and labels on a single scale when auto range changes. The time axis updates with the effective per-lane sample rate.
- Retention detail and fixed-group snapshots show input-equivalent microvolts; the realtime Spike view remains ADC-side V/mV. A 200 microvolt vertical span means -100 to +100 microvolts on fixed scale.
- The software gain remains a manual 60x or 180x setting. Match it to the front-end gain used during acquisition; the display does not calibrate the hardware. No changes to filtering, acquisition, or recorded data.

## Version 6.0.26 (2026-11-20)

- Channel overview uses one 16 脳 16 ADC map, up to 256 pixels square. Each ADC shows one tile in direct mode or four relative slots in TDM. There is no separate overview or slot filter to keep in sync.
- The live "set direct / set TDM" buttons use a global SPI transaction and check the MUX readback before switching all views. Choose the board's 4100 B or 12 B reply profile in Startup Diagnostics. The operation does not issue reset, gain, stimulation, or per-ADC writes.
- While switching, reception pauses. A successful readback resumes a previously running receiver, not an idle one. During recording or diagnosis mode changes are refused. Ambiguous readback after a possible write leaves reception stopped until a successful recheck.
- Replay follows Session metadata or a manual file interpretation with no board writes. MUX readback proves observed rotation or stability at the probe, not absolute ADC-frame-to-electrode mapping.

## Version 6.0.25 (2026-11-20)

- Channel overview: the source interpretation can be switched directly between 256 ADCs and four-phase TDM. This is a software control, not a hardware command; switching it here is disabled during recording.
- Direct mode shows a 16 脳 16 grid for ADC 0鈥?55. Empty cells have a neutral fill and no fictitious voltage scale.
- TDM defaults to all 1024 relative slots, four per ADC: R0/R1 above R2/R3. Select a single slot for 256 larger tiles, or choose a 512-slot pair and keep the other waveform pages synchronized. Pair/slot selection does not change the recorded stream.
- No changes to data statistics, BIN format, or physical electrode identification.

## Version 6.0.24 (2026-11-20)

- Analyzer: channel and metric source are above the charts. Time and FFT views share one legend and a resizable vertical split. Metrics and advanced parameters share one optional drawer; showing parameters no longer narrows the charts further.
- Compare up to two local/shared ADCs, or follow a channel/relative slot from the global overview without editing its pinned group. Local edits are applied explicitly; invalid input does not discard the current plots.
- FFT metrics are shown only for the selected output. Changing the inspected slot on an already buffered ADC works while paused. The 256-ADC preview remains under Analysis Parameters and restores the previous analysis on exit.
- No changes to FFT/SNDR formulas, hardware commands, or recording format.

## Version 6.0.23 (2026-11-20)

- The realtime waveform page now opens with display settings folded; the user's explicit choice is remembered. Sample rate per lane, time window, voltage range, reference, source state and loss counts stay in view. Warnings are not hidden by folding.
- Stack view uses one column for up to 16 outputs; 17鈥?2 outputs are split evenly with identical row heights. The axes use the source rate (Fs/4 for TDM), keep partial buffers at their actual duration, and preserve extrema and gaps when rasterizing long traces.
- The 224 脳 224 map retains its metric windows, relative-slot pairs, dynamic scale and click geometry. The focus reading is larger; its corner marks and four-cell guides leave the data colors visible. Click a pinned row to focus; use its pin/menu to remove. Pinning and viewing do not write hardware or change the trigger.
- Channel labels and slot colors match across the monitor, pin list and independent observation window. The latter converts its manually offset detector ID back to an ADC/relative-slot label; spike readouts remain input-referred in microvolts. This is not a physical electrode calibration.
- Replay is explicitly marked read-only. Control-link faults and recording/integrity alerts remain visible. No changes to the BIN format, wire decoder or detection/filter algorithms.

## Version 6.0.22 (2026-11-20)

- Open the left sidebar's channel overview beside the hardware and storage tabs. A square 16-by-16 grid (row base + column) replaces the full-width bottom bar without reducing the signal workspace.
- In TDM mode each ADC cell displays two independent source-relative measurements: top R0 / bottom R2 or top R1 / bottom R3. The pair selector follows the other pages; it does not change acquisition or the recording trigger. A tooltip and the focus readout identify the channel, slot and metric.
- The stats worker, raw BIN format, and wire protocols are unchanged. Relative slots do not establish physical electrode identity.

## Version 6.0.21 (2026-11-20)

- One collapsible channel bar owns the ADC/relative-slot statistics for all pages. Click to focus, pin to keep, or explicitly open an independent observation window. Hardware routing remains separate.
- File playback is read-only for hardware. Busy SPI batches must finish first; opening an invalid file leaves the current session intact. Closing playback restores the live TDM settings.
- Threshold recordings retain the crossing block and following blocks during startup. The manifest records the source frame and file index; the trigger button seeks directly to it. A startup overrun fails explicitly; the wire BIN format is unchanged.
- Recording failures and incomplete-file warnings remain visible across pages until acknowledged. A running Spike detector retains snippets across tab changes.
- MATLAB export uses the exact source clock from the manifest unless edited; metadata records both rates.
- 6.0.20 introduced the optional Open Ephys-compatible bandpass; the original filter remains the default.

## Version 6.0.10 (2026-11-11)

- Live TDM capture automatically starts a new causal four-phase DC reference and native evidence archive. This is session-owned, not page-owned.
- Complete delivered frames are preserved from the start under the recording directory's tdm_phase_evidence folder. The phase journal and window table are separate from raw BIN. Low disk space or an evidence-write failure stops the live session.
- Relative building/unknown/stable/suspected shift states are separate from accepted-frame continuity. No physical phase0/ELE identity or automatic correction is inferred.
- A corroborated global rotation invalidates tentative Spike-observer mapping; raw acquisition continues.

## Version 6.0.9 (2026-11-11)

- Adds explicit /28 B16 U16 little-endian mode alongside legacy U16/count4 and U32/count20.
- Each 8 channels carry one A5D:20-bit tag nibble-by-nibble (least significant first); all 32 copies must match.
- Realtime receive, native BIN recording, session/bare replay, seek indexing and export distinguish the two U16 protocols. No DMA header or format guessing.
- The accepted-frame counter is not a physical TDM phase marker. Invalid /28 tags fail closed.

## Version 6.0.8 (2026-11-10)

- Select 2-byte or 4-byte sample words on the main page-tab row before starting a session.
- Packed mode is uint16 LE: ADC bits 0-11, PL frame counter bits 12-15, 256 channels per 512-byte frame.
- TCP reconstruction keeps partial words/frames across reads. Raw recording and file rotation use the selected native word width.
- Replay uses session metadata, including when a member part is selected. For a standalone BIN without metadata, set its width manually (default: 4 bytes). There is no length-based guessing.
- Counter checks use modulo 16 or 2^20 as appropriate. A 4-bit counter cannot establish the number of missing whole wraps or physical TDM identity.

## Version 6.0.7 (2026-11-10)

- Observation-window presentation now follows the local ADC_Analyzer reference:
  its dark palette, Segoe UI / Microsoft YaHei typography, compact group-box
  controls and subdued plotting colors.
- Channel headers have guaranteed width rather than collapsing behind statistics.
- Compact observation cells show fewer amplitude/time ticks and unambiguous units.
- No detector, TDM alignment, raw data or observation-group semantics changed.

## Version 6.0.6 (2026-11-10)

- Collapsible persistent control/storage sidebar, with saved visibility.
- Realtime spike rectangle zoom uses a bounded sample cache, not bitmap scaling.
  Zoom freezes the view only; reception and recording remain independent.
- Shared ADC/TDM observation groups (up to 128 pinned IDs), 8/16/32 per page,
  paired continuous traces and detector snippets, stable order/colors and freeze.
- TDM retention stores all four relative phases; changing the 0/2 or 1/3 array
  view no longer replaces pinned members. Manual offset is explicitly tentative.
- Reconnect/seek/mode changes revoke TDM mapping use; counter faults stop the
  observer and clear mixed history. Continuous PL counters cannot detect all
  real ASIC phase slips: there is no physical-electrode identity guarantee.

## Version 6.0.5 (2026-11-10)

- Diagnostic capture duration, sample rate, FFT size and raw-noise integration
  limits are now directly available on the main page.
- Existing spectra can be reintegrated without recapturing the data.
- Diagnostic highpass/lowpass, HP/LP order and 50/60 Hz notch are configurable.
- The default chart compares input-equivalent background ASD before and after
  filtering; time waveforms and other charts have their own tabs.
- The formal Spike retention page includes the shared TDM and phase-pair controls.
- J7/J6 and selected-reference experiments remain separate preview builds.

## Version 6.0.4 (2026-09-29)

- Shared, stamped frame coordinates keep TDM electrode identities stable over
  upstream gaps, page switches, queue drops, replay seeks, and EOF restarts.
- Queued SPI commands are bound to their original endpoint; changing the
  control address cancels outstanding old-device work and ignores stale replies.
- BIN selection now checks session membership; replay and export share part
  validation, and replay reports read errors instead of remaining in play state.
- Replay sample rates no longer overwrite the live acquisition configuration.
- Time-domain zoom uses source coordinates. Invalid FFT metrics are cleared
  while the current spectrum remains available when it can be computed.
- Recording manifests include source frame origin and timestamp integrity
  counters. TDM MATLAB exports include four shared binary time-index files.
- Spike retention is capped at 128 MiB and rejects stale timeline writes.

See [the repair report](docs/v6_6.0.4_fixes_20260929.md) for verification and the
MATLAB time-index API.

## Version 6.0.3 (2026-07-27)

- Spike amplitudes, RMS values, absolute thresholds, and retained snippets are
  now input-referred. The Spike page provides explicit 60x/180x conversion
  gain selection matching the REC register.
- The built-in Spike source now models the hardware's default 60x front-end
  gain instead of the former test-only 256x value.
- Each ADC/TDM electrode can keep an independent draggable threshold.
- Clicking an electrode opens a non-modal single-channel window with its own
  Y range, auto-range, overlay-count, and trace-fade settings.
- Existing output-referred absolute thresholds are migrated once to
  input-referred units.

