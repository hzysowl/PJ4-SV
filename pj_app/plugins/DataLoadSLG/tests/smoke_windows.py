"""Check an installed SLG plugin through PJ4's live MCP interface.

Launch the desired PlotJuggler4.exe with --mcp and give this script its PID.
Optionally pass the CD35 log_28 sample to check its real barometer series.
"""
import argparse
import itertools
import json
import os
from pathlib import Path
import struct
import tempfile
import urllib.request


def record(tag, data):
    return struct.pack("<Hc", len(data), tag.encode()) + data


def fixture():
    return b"".join((
        b"SLog\x02\x13\x36\x02" + bytes(8),
        record("F", b"nested:float[2] sample;uint8_t[4] _padding0;"),
        record("F", b"telemetry:uint64_t timestamp;nested inner;int16_t reading;uint8_t[6] _padding0;"),
        record("F", b"vehicle_status:uint64_t timestamp;uint8_t nav_state;uint8_t arming_state;bool failsafe;"),
        record("P", b"\x0cint32_t GAIN" + struct.pack("<i", 14)),
        record("Q", b"\x01\x0cint32_t GAIN" + struct.pack("<i", 19)),
        record("A", struct.pack("<BH", 0, 257) + b"telemetry"),
        record("A", struct.pack("<BH", 1, 258) + b"telemetry"),
        record("A", struct.pack("<BH", 0, 259) + b"vehicle_status"),
        record("D", struct.pack("<HQff4xh", 257, 1_000_000, 8, 9, -123)),
        record("D", struct.pack("<HQff4xh", 257, 1_100_000, 10, 11, 321)),
        record("D", struct.pack("<HQffh", 258, 1_050_000, 12, 13, 444)),
        record("D", struct.pack("<HQBBB", 259, 1_000_000, 0, 1, 0)),
        record("D", struct.pack("<HQBBB", 259, 1_200_000, 12, 2, 0)),
        record("L", b"4" + struct.pack("<Q", 1_075_000) + b"test event"),
    ))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int)
    parser.add_argument("--sample", type=Path)
    parser.add_argument("--second-sample", type=Path)
    parser.add_argument("--bin", action="append", type=Path, default=[])
    parser.add_argument("--evidence", type=Path)
    args = parser.parse_args()
    instance = Path(os.environ["LOCALAPPDATA"], "PlotJuggler", "PlotJuggler4",
                    "mcp-instances", f"{args.pid}.json")
    access = json.loads(instance.read_text(encoding="utf-8-sig"))
    ids = itertools.count(1)
    trace = []

    def rpc(method, params):
        payload = dict(jsonrpc="2.0", id=next(ids), method=method, params=params)
        request = urllib.request.Request(
            f"http://127.0.0.1:{access['port']}/mcp", json.dumps(payload).encode(),
            {"Content-Type": "application/json", "Accept": "application/json",
             "Authorization": f"Bearer {access['token']}"})
        with urllib.request.urlopen(request, timeout=45) as response:
            reply = json.load(response)
        trace.append(dict(request=payload, reply=reply))
        return reply["result"]

    def tool(name, arguments, expect_error=False):
        result = rpc("tools/call", dict(name=name, arguments=arguments))
        text = result["content"][0]["text"]
        assert result.get("isError", False) == expect_error, (name, text)
        return text if expect_error else json.loads(text)

    def load(path, expect_error=False):
        return tool("open_file", {"path": str(path.resolve()), "ask_user": False}, expect_error)

    def read(path, mode="stats", **window):
        return tool("read_series", {"paths": [path], "mode": mode, **window})

    try:
        info = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                  "clientInfo": {"name": "slg-smoke", "version": "1"}})
        assert info["serverInfo"]["version"] in {"4.1.0", "4.2.1"}, info
        # Use a fresh session so the fixture's display axis is unambiguous.
        with tempfile.TemporaryDirectory() as temporary:
            test = Path(temporary, "packed-test.slog")
            test.write_bytes(fixture())
            bad = Path(temporary, "truncated.slg")
            bad.write_bytes(fixture()[:-2])
            # MCP summarizes loader failures; Detailed Diagnostics keeps the
            # source's concrete "Truncated SLog record payload" reason.
            load(bad, expect_error=True)
            assert load(test)["loaded"]
            prefix = test.name + ":SLG/"
            assert read(prefix + "telemetry/reading")["stats"]["min"] == -123
            assert read(prefix + "telemetry/reading")["stats"]["max"] == 321
            assert read(prefix + "telemetry/#1/reading")["stats"]["min"] == 444
            assert read(prefix + "telemetry/inner/sample.01")["stats"]["max"] == 11
            assert read(prefix + "Parameters/GAIN")["stats"]["min"] == 14
            assert any(field["field"] == "message" for field in tool(
                "describe_topic", {"topic": prefix + "Events/Log"})["fields"])
            timeline = tool("describe_topic", {"topic": prefix + "Events/Timeline"})
            assert any(field["field"] == "label" for field in timeline["fields"]), timeline
            assert read(prefix + "Events/Timeline/severity")["stats"]["count"] >= 5
            assert read(prefix + "vehicle_status/nav_state")["stats"]["count"] == 2
        if args.sample:
            assert load(args.sample)["loaded"]
            path = args.sample.name + ":SLG/vehicle_air_data/baro_alt_meter"
            stats = read(path)["stats"]
            assert stats["count"] == 319, stats
            assert abs(stats["duration_s"] - (77.045718 - 13.654491)) < 1e-5, stats
            first = stats["t_start_display_s"]
            one = read(path, t_start_s=first - 1e-6, t_end_s=first + 1e-6)["stats"]
            assert one["count"] == 1 and one["min"] == -45.02512741088867, one
        if args.second_sample:
            assert load(args.second_sample)["loaded"]
            path = args.second_sample.name + ":SLG/vehicle_air_data/baro_alt_meter"
            assert read(path)["stats"]["count"] == 466
        for path in args.bin:
            assert load(path)["loaded"]
            read(path.name + ":APM/Parameters/PTCH_RATE_P")
        print("SLG synthetic + malformed inputs passed; optional real inputs:", args.sample, len(args.bin))
    finally:
        if args.evidence:
            args.evidence.write_text(json.dumps(trace, ensure_ascii=False, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
