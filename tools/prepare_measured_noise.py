"""Package archived ADC volts for the offline noise / Spike page (no filtering)."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

import numpy as np


def prepare(source, output, fs, gain, skip=1024, quiet=False):
    source, output = Path(source).resolve(), Path(output).resolve()
    if source == output or output.exists():
        raise ValueError("Output must be a new file, distinct from the archive")
    if not (12000 <= fs <= 65536 and 0 < gain <= 10000):
        raise ValueError("Unsupported sample rate or gain")
    with np.load(source, allow_pickle=False) as archive:
        volts = archive["volts"]
        if volts.ndim != 2 or volts.shape[1] != 256 or not 0 <= skip < len(volts):
            raise ValueError("Expected frames x 256 ADC volts and a valid skip count")
        volts = volts[skip:]
        if not (1 <= len(volts) / fs <= 30 and 8192 <= len(volts) <= 1000000):
            raise ValueError("Record must contain 1-30 seconds, 8192-1000000 frames")
        if not np.all(np.isfinite(volts)):
            raise ValueError("Non-finite ADC volts")
        codes_float = volts.astype(np.float64) * (4096 / 1.8)
        rounded = np.rint(codes_float)
        residual = float(np.max(np.abs(codes_float - rounded)))
        if rounded.min() < 0 or rounded.max() > 4095 or residual > 0.001:
            raise ValueError("Not original 12-bit ADC volts; refusing requantization")
        payload = rounded.astype("<u2").tobytes()
        embedded = str(archive["metadata_json"].item()) if "metadata_json" in archive else ""
    with source.open("rb") as file:
        sha = hashlib.file_digest(file, "sha256").hexdigest()
    metadata = {
        "schema": "nl-measured-noise-v1", "encoding": "u16le_adc12_frame_major",
        "frames": len(volts), "channels": 256, "sample_rate_hz": fs, "gain": gain,
        "source_npz": str(source), "source_sha256": sha,
        "payload_sha256": hashlib.sha256(payload).hexdigest(),
        "test_id": source.parent.parent.parent.name,
        "acquisition_label": source.parent.parent.parent.name,
        "state": source.parent.name, "source_metadata_json": embedded,
        "skipped_source_frames": skip, "max_code_roundtrip_residual": residual,
        "no_excitation_confirmed": quiet, "source_timestamp_valid": False,
        "gain_basis": "user_supplied_historical_scalar_not_current_chip_calibration",
        "sample_rate_basis": "inherited_calibration_not_independently_verified",
        "processing": "recover_original_codes_only_no_filter_no_gain_scaling_no_dc_removal",
        "limitations": ["includes AFE, ADC and readout noise", "source continuity unverified",
                        "all channels retained including low-frequency bursts",
                        "no analog frequency-response model for injected spikes"],
    }
    header = json.dumps(metadata, ensure_ascii=True).encode("utf-8")
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("xb") as file:
        file.write(b"NLNOISE1" + struct.pack("<I", len(header)) + header + payload)
    return metadata


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--fs", type=float, required=True)
    parser.add_argument("--gain", type=float, required=True)
    parser.add_argument("--skip", type=int, default=1024)
    parser.add_argument("--no-excitation-confirmed", action="store_true")
    args = parser.parse_args()
    print(json.dumps(prepare(args.source, args.output, args.fs, args.gain, args.skip,
                             args.no_excitation_confirmed), indent=2))
