# Open Ephys-compatible filter
The optional bandpass mode uses the unmodified MIT-licensed DspFilters code
from Open Ephys GUI v1.0.2, commit c91afebcfb0678a667fb93f6312ed33c56ec640f:
https://github.com/open-ephys/plugin-GUI/tree/c91afebcfb0678a667fb93f6312ed33c56ec640f/Source/Processors/Dsp

DspFilters copyright (c) 2009 by Vincent Falco.
The full copyright, permission and warranty notices are retained in each source
file in src/third_party/open_ephys/Dsp. The adjacent OpenEphysPlugin.h supplies
only an empty host-export macro; no JUCE or Open Ephys plugin processor code is
incorporated.

The mode uses SmoothedFilterDesign<Butterworth::Design::BandPass<2>,1,DirectFormII>
with transition length 1, a float input/output buffer, and per-channel state.
This is the filter implementation, not the complete Open Ephys GUI signal chain
or its peak-aligned spike detector. Our upstream reference, gain calibration,
boundary reset and detector guards remain explicit, separate operations.
The legacy highpass/lowpass cascade remains the default.

On mode changes and source discontinuities the application starts a new filter
segment. OE zero-state startup is preserved in the plotted samples. Detection
is inhibited for at least 32 samples or five highpass-cutoff periods after reset,
so the zero-state startup response is not retained as a biological spike.
Unlike the filter, the detector and its threshold-crossing alignment are NOT
an Open Ephys implementation. The UI reprocesses the retained window after an
overlay cutoff change; it is not a recording of the live upstream GUI's parameter
change history. For a numerical comparison match input samples, per-slot Fs,
cutoffs, units, gain, reference and notch, and compare the same reset segment.
