#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Create a valid DataFlash BIN with a known 80 Hz gyro component."""

from __future__ import annotations

import argparse
import math
import random
import struct
from pathlib import Path


HEAD = b"\xa3\x95"
FMT_ID = 128
IMU_ID = 1
RATE_ID = 2
BAT_ID = 3
MODE_ID = 4
EV_ID = 5
ATT_ID = 6


def fmt_record(name: str, format_text: str, labels: str, message_id: int, length: int) -> bytes:
    return struct.pack(
        "<BBBBB4s16s64s",
        HEAD[0],
        HEAD[1],
        FMT_ID,
        message_id,
        length,
        name.encode("ascii"),
        format_text.encode("ascii"),
        labels.encode("ascii"),
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--frequency-hz", type=float, default=80.0)
    parser.add_argument("--sample-rate-hz", type=float, default=512.0)
    parser.add_argument("--duration-s", type=float, default=10.0)
    parser.add_argument("--amplitude-deg-s", type=float, default=100.0)
    parser.add_argument("--noise-amplitude", type=float, default=1e-7)
    parser.add_argument(
        "--waveform", choices=("sine", "square", "impulse", "burst", "single_burst"), default="sine"
    )
    parser.add_argument("--drop-imu", action="store_true")
    parser.add_argument(
        "--evidence-fixtures",
        action="store_true",
        help="Add RATE/BAT/MODE/EV/ATT records for v0.6 evidence tests.",
    )
    args = parser.parse_args()

    labels = "TimeUS,GyrX,GyrY,GyrZ,AccX,AccY,AccZ"
    record_length = 3 + struct.calcsize("<Qffffff")
    rng = random.Random(35)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("wb") as stream:
        stream.write(fmt_record("IMU", "Qffffff", labels, IMU_ID, record_length))
        if args.evidence_fixtures:
            rate_labels = "TimeUS,RDes,R,PDes,P,YDes,Y"
            rate_length = 3 + struct.calcsize("<Qffffff")
            bat_labels = "TimeUS,I,Volt,Curr,RemPct"
            bat_length = 3 + struct.calcsize("<Qffff")
            mode_labels = "TimeUS,ModeNum"
            mode_length = 3 + struct.calcsize("<QH")
            ev_labels = "TimeUS,Id"
            ev_length = 3 + struct.calcsize("<QH")
            att_labels = "TimeUS,Roll"
            att_length = 3 + struct.calcsize("<Qf")
            stream.write(fmt_record("RATE", "Qffffff", rate_labels, RATE_ID, rate_length))
            stream.write(fmt_record("BAT", "Qffff", bat_labels, BAT_ID, bat_length))
            stream.write(fmt_record("MODE", "QH", mode_labels, MODE_ID, mode_length))
            stream.write(fmt_record("EV", "QH", ev_labels, EV_ID, ev_length))
            stream.write(fmt_record("ATT", "Qf", att_labels, ATT_ID, att_length))
            stream.write(HEAD + bytes([MODE_ID]) + struct.pack("<QH", 0, 2))
        if args.drop_imu:
            return 0
        samples = int(round(args.sample_rate_hz * args.duration_s)) + 1
        for index in range(samples):
            time_s = index / args.sample_rate_hz
            phase = math.sin(2.0 * math.pi * args.frequency_hz * time_s)
            if args.waveform == "square":
                signal = args.amplitude_deg_s * (1.0 if phase >= 0.0 else -1.0)
            elif args.waveform == "impulse":
                period_position = (time_s * args.frequency_hz) % 1.0
                signal = args.amplitude_deg_s * (100.0 if period_position < 1.0 / args.sample_rate_hz else 0.01)
            elif args.waveform == "burst":
                signal = args.amplitude_deg_s * phase if (time_s % 1.0) < 0.2 else 0.0
            elif args.waveform == "single_burst":
                signal = args.amplitude_deg_s * phase if time_s < 0.2 else 0.0
            else:
                signal = args.amplitude_deg_s * phase
            noise = rng.uniform(-args.noise_amplitude, args.noise_amplitude)
            stream.write(
                HEAD
                + bytes([IMU_ID])
                + struct.pack(
                    "<Qffffff",
                    int(round(time_s * 1_000_000.0)),
                    signal + noise,
                    rng.uniform(-args.noise_amplitude, args.noise_amplitude),
                    rng.uniform(-args.noise_amplitude, args.noise_amplitude),
                    rng.uniform(-args.noise_amplitude, args.noise_amplitude),
                    rng.uniform(-args.noise_amplitude, args.noise_amplitude),
                    9.81 + rng.uniform(-args.noise_amplitude, args.noise_amplitude),
                )
            )
            if args.evidence_fixtures:
                evidence_decimation = max(1, int(round(args.sample_rate_hz / 10.0)))
                if index % evidence_decimation == 0:
                    if not 2.0 <= time_s < 5.0:
                        stream.write(
                            HEAD
                            + bytes([BAT_ID])
                            + struct.pack(
                                "<Qffff",
                                int(round(time_s * 1_000_000.0)),
                                0.0,
                                12.6 - time_s * 0.01,
                                10.0,
                                95.0,
                            )
                        )
                    desired = 0.0
                    actual = 0.0
                    if abs(time_s - 5.0) <= 0.051:
                        desired = 80.0
                        actual = 2.0
                    stream.write(
                        HEAD
                        + bytes([RATE_ID])
                        + struct.pack(
                            "<Qffffff",
                            int(round(time_s * 1_000_000.0)),
                            desired,
                            actual,
                            0.0,
                            0.0,
                            0.0,
                            0.0,
                        )
                    )
                if index % int(round(args.sample_rate_hz)) == 0:
                    roll = 179.0 if time_s < 5.0 else -179.0
                    stream.write(
                        HEAD
                        + bytes([ATT_ID])
                        + struct.pack(
                            "<Qf",
                            int(round(time_s * 1_000_000.0)),
                            roll,
                        )
                    )
                if index == int(round(5.0 * args.sample_rate_hz)):
                    stream.write(
                        HEAD
                        + bytes([EV_ID])
                        + struct.pack(
                            "<QH",
                            int(round(time_s * 1_000_000.0)),
                            10,
                        )
                    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
