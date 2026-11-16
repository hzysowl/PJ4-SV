#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Verify SmartTune's frequency axis and dBFS spectrum with a known tone."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np

from smarttune.analyzers.fft_analyzer import FFTAnalyzer
from smarttune.services.analysis import analyze_fft, load_flight_data


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--expected-hz", type=float, required=True)
    parser.add_argument("--tolerance-hz", type=float, default=2.0)
    args = parser.parse_args()

    _, flight_data = load_flight_data(args.log)
    analyzer = FFTAnalyzer()
    analyzer._load_from_flight_data(flight_data)
    analyzer._compute_sample_rates()
    analyzer._compute_fft_from_gyro()
    index = int(np.argmax(analyzer._magnitudes))
    observed_hz = float(analyzer._freqs[index])
    amplitude_db = float(analyzer._magnitudes[index])
    media_floor_db = float(np.median(analyzer._magnitudes))
    service = analyze_fft(args.log)
    result = {
        "expected_hz": args.expected_hz,
        "observed_spectrum_max_hz": round(observed_hz, 6),
        "amplitude_db": round(amplitude_db, 6),
        "median_spectrum_db": round(media_floor_db, 6),
        "sample_rate_hz": round(float(analyzer._gyro_sample_rate), 6),
        "frequency_unit": "Hz",
        "amplitude_unit": "dBFS (SmartTune compute_fft dbfs scaling)",
        "service_significant_peak_count": len(service.get("peaks", [])),
    }
    print(json.dumps(result, ensure_ascii=False))
    return 0 if abs(observed_hz - args.expected_hz) <= args.tolerance_hz else 1


if __name__ == "__main__":
    raise SystemExit(main())
