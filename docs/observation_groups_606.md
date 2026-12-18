# Observation Groups, Zoom And TDM Limits

The page-tab row has a sidebar arrow. It hides/shows the persistent hardware and
storage pane without interrupting acquisition; visibility is saved under UI.

Realtime Spike supports dragging a rectangle across a continuous region of the
sweep. This opens a frozen sample snapshot, not an enlarged screenshot. A
64 MiB float cache bounds memory; selections older than the retained cache or
crossing the sweep cursor/gap are rejected. Large selections preserve extrema
in time-ordered bins. Right-click, double-click, Esc or the back icon exits zoom.
Receiving/recording continue. Snapshot time is relative to the selected interval,
not a certified hardware timestamp or absolute physical TDM phase anchor.

## Workflow

- Page 5: choose ADC or relative R index and use the fixed-observation icon.
- Page 6: single click selects; Fixed Selected appends the selected member;
  Observation Group opens the shared comparison window. Double click opens
  a detailed threshold inspector instead of changing the pinned group.
- Group editor accepts ordered comma lists and ascending ranges. Empty clears;
  duplicates are removed, invalid input preserves the group, maximum 128 IDs.
- 8/16/32 visible members per page; nonvisible pinned members continue detection.
- Left traces and right snippets use the SAME SpikeDetectWorker processed stream,
  gain, reference and filter settings. Colors and labels are paired.
- Remove icons affect only membership, not acquisition. Synchronous Freeze stops
  both drawing surfaces; left-only rectangle zoom allows right snippets to update.
- ADC and TDM groups are saved separately; mapping-use confirmation is never saved.
- Raw full-frame files remain unchanged. J7/J6 and selected-reference experiments
  are still separate, not merged into this formal build.

## TDM Identity Is Not Guaranteed

The hardware test chat verified a 120-second/7.5-million-frame run with 13 phase
changes INSIDE one connection and zero PL-counter errors. The high 20 bits are
incremented on PL accepted frames (`start && valid && ready`), not on every ASIC
conversion. There is no confirmed source phase_id in the protocol. Timestamp
continuity cannot establish physical electrode identity. A 0/2 to 1/3 change
may be a real source slip, not merely a GUI page-selection error.

The observation worker uses shared source frame indices/epoch, complete four-
frame cycles, and an optional manual phase offset `(frameIndex + offset) % 4`.
Page 5 exposes relative R=ADC*4+relative_phase. Pin/focus conversions honor the
observer's offset in both directions. `E?` means tentative mapped electrode,
not confirmed physical identity. Relative p/r labels and the warning remain.

TDM observation requires explicit use of the current manual mapping. Reconnect,
timeline reset/seek, TDM-mode change, or offset change revokes this use and clears
the retained group data. Enabling it does not certify hardware phase stability.
The guarded observer stops on repeated/skipped/reversed/invalid counters,
intra-frame mismatch or source-index discontinuity. It does NOT auto-rotate raw
data or claim to fix the source. Old zero-counter firmware cannot run guarded
TDM observation; raw recording and other relative views remain available.

Payload-only phase rotation with an otherwise continuous counter is deliberately
included as an unobservable counterexample in regression tests. Its physical
identity remains unknown. Guaranteed recovery needs a trustworthy ASIC phase
marker or an externally validated reference/protocol; neural waveforms alone
are not used to silently relabel electrodes.

Evidence handoff (local):
`E:/vivado/NSSAR_SGCPA_5P5/TDM_PHASE_GUI_EVIDENCE_HANDOFF_20261110.md`.
No hardware, FPGA, SPI, stimulation or new physical measurement is performed by
this software update.
