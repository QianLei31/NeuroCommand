# Offline Measured Noise

The folder icon in Chip Diagnostics imports a `.nnoise` archive for the existing
noise and software spike workflow. It does not read/write SPI or start a stream.
Import is asynchronous, cancellable, and preserves the previous result on error.
The file supplies the frame rate and scalar input-equivalent gain. No channels
are excluded. Source metadata is exported under `measured_noise_source`.

Use `tools/prepare_measured_noise.py` with a NumPy archive containing
`volts[frames, 256]` in ADC-output volts. Required arguments are `--fs` and `--gain`.
The default startup skip is 1024 frames. `--no-excitation-confirmed` should only
be passed when supported by the original acquisition record. The script rejects
data off the original `1.8/4096 V` grid and never overwrites its input or output.

File layout:

- Eight ASCII bytes `NLNOISE1`.
- Little-endian uint32 metadata byte length (1-65536).
- UTF-8 JSON: schema `nl-measured-noise-v1`, encoding
  `u16le_adc12_frame_major`, `frames`, `channels=256`, `sample_rate_hz`, `gain`,
  `payload_sha256`, and provenance fields.
- Frame-major little-endian uint16 ADC codes, each in 0-4095. Exact payload size
  and SHA256 are checked. No synthesized timestamps are treated as source evidence.

Current limits: 12000-65536 Hz, 1-30 seconds, 8192-1000000 frames, 256 non-TDM
channels, gain in (0, 10000]. Noise uses the existing bounded Hann estimator;
the spike probe uses the final up-to-one-second window and existing detector.
The unfiltered AC view subtracts the original probe record mean and divides by
gain; it does not alter detector inputs. Only the bandpass view shows a threshold.

Do not add ADC/AFE noise a second time or re-filter measured background through
an analog transfer model. Historical scalar gain is not per-channel/current-chip
calibration. Software spike insertion does not model the true analog frequency
response or establish spike-sorting accuracy.

`ccv2_chip_diagnostics_test measured FILE OUTPUT_DIRECTORY` runs the actual panel
and detector on all channels, writes reports/screenshots, and tests failed import
and cancellation. `measured_view FILE` opens an isolated interactive panel.
`chip_diagnostics_measured_file` is a self-contained CTest format/integrity test.

## Selectable Population Noise Floor

The background selector offers original channel, population median RMS, and
population arithmetic mean RMS. Statistics use each valid channel's input-
equivalent integrated RMS in the configured noise band (not the detector band).
Invalid/missing/nonfinite/zero-power rows are excluded; warnings alone do not
exclude a row. Both middle values are averaged for an even-sized median.

Population modes retain the selected channel's temporal shape, subtract its
probe-record DC, scale its AC component and recenter at 0.9 V ADC output.
The background is quantized to the original 12-bit grid before spike insertion.
A bounded scale search minimizes in-band RMS error using up to eight Hann
windows spread across the retained probe. The UI reports target and achieved
values; quantization means arbitrary targets need not be exactly attainable.
No channels are averaged sample-by-sample and no independent noise is added.
These modes are normalized synthetic backgrounds, not new measurements.

Source lane, statistic, included/excluded population counts, band, target,
achieved RMS and scale are exported in `software_spike_probe.background_source`.
The array map and original-background ASD remain measurements, not normalized
statistics. `chip_diagnostics_population_background` tests median/mean formulas,
invalid-channel exclusion, even median, quantization and source immutability.

## Synthetic Spike Shape And Colors

The existing template is a synthetic two-Gaussian biphasic pulse, not a recorded
neuron or a standardized benchmark waveform. For normalized time t in [0,1),
its unnormalized shape is `-exp(-(t-.22)^2/(2*.06^2)) +
.35*exp(-(t-.52)^2/(2*.12^2))`. Discrete negative-peak normalization sets the
requested input amplitude. Template duration (formerly labeled width) is the
full support length, not the negative peak's FWHM. The detector's causal
bandpass (default 300-6000 Hz) changes the visible shape; the template itself is unchanged.

The time plot uses gray for background, cyan for mixture, orange for known
injection windows, and purple for the optional ideal pure template. Orange is
ground-truth timing, NOT successful detection. Filtered windows include a 2 ms
tail; unfiltered windows cover the original template support. The purple trace
has no noise or ADC clipping: it is filtered in bandpass view, unfiltered in AC
view, and gain-scaled plus the original background DC in ADC-voltage view.
The display checkbox does not change detector input or results. Exported reports
include the template model, duration definition, injection start samples, and
both unfiltered and filtered ideal input-equivalent template sequences.

Relevant primary research on filter-induced spike waveform distortion:
[Quian Quiroga, 2009](https://pubmed.ncbi.nlm.nih.gov/18983872/).

## V6.0.5 Diagnostic Controls

Capture sample rate, duration (1-30 s), FFT length and raw-noise integration band
are visible on the main page. Duration and FFT changes apply to the next capture.
Integration-band edits recompute RMS from the saved raw PSD immediately, without
recapturing or modifying samples; invalid ranges leave the previous result active.
The acquisition PSD remains the original bounded up-to-eight-window estimator.

Separate highpass, lowpass, order-per-HP/LP-section (2/4/6/8), and off/50/60 Hz
notch controls drive the existing SpikeProcessor for the current probe. Lowpass
is capped at 0.45 x lane sample rate and actual cutoff is reported. HP must be
at least 50 Hz and below actual LP. Settling exclusion grows for low/high-order
filters and enabled notch; insufficient records fail explicitly.

The default chart is input-equivalent ASD. After a probe completes, the raw
and filtered BACKGROUND spectra use identical retained-record windows after
settling (up to eight symmetric Hann windows). These do not include injected
spikes; normalized backgrounds are labeled. Before a valid probe is available,
only the acquisition PSD is displayed. Population RMS remains raw-acquisition
band integration, not filtered-probe RMS. Time waveform, noise distribution and
spike alignment are separate tabs so charts remain readable on smaller windows.
The report records requested/actual cutoff, per-section order and notch setting.
