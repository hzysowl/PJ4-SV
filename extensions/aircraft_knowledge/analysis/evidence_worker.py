#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Bounded ArduPilot DataFlash evidence worker.

The worker only parses a log path supplied by the trusted C++ router. It never
executes workflow code: workflow JSON selects a small whitelist of fixed
operations. stdout contains exactly one UTF-8 JSON response.
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import math
import statistics
import sys
import traceback
from pathlib import Path
from typing import Any


PROTOCOL_VERSION = 2
EVIDENCE_SEMANTICS_VERSION = 1
PARSER_VERSION = "pymavlink.DFReader/evidence-worker-1"
ALGORITHM_VERSION = "bounded-evidence-1"
MAX_SIGNALS = 4096
MAX_EVENTS = 200
MAX_SIGNAL_IDS = 8
MAX_POINTS = 2000
DEFAULT_POINTS = 600


class WorkerError(Exception):
    def __init__(self, code: str, message: str, hint: str = "") -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.hint = hint


def emit(payload: dict[str, Any]) -> None:
    encoded = (
        json.dumps(payload, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
        + "\n"
    ).encode("utf-8")
    stream = getattr(sys.__stdout__, "buffer", sys.__stdout__)
    stream.write(encoded)
    stream.flush()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def finite(value: Any) -> float | None:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    return number if math.isfinite(number) else None


def signal_instance(message: Any) -> str:
    instance_field = getattr(message.fmt, "instance_field", None)
    if not instance_field:
        return "-"
    value = getattr(message, instance_field, None)
    return str(value) if value is not None else "-"


def signal_id(message: Any, field: str) -> str:
    return f"{message.get_type()}.{field}@{signal_instance(message)}"


def time_seconds(message: Any, base_us: int) -> float | None:
    time_us = finite(getattr(message, "TimeUS", None))
    if time_us is None:
        return None
    return (time_us - base_us) / 1_000_000.0


def load_reader(path: Path) -> tuple[Any, Any, str]:
    if path.suffix.lower() != ".bin":
        raise WorkerError(
            "unsupported_log_format",
            "v0.6 真实字段取证当前只支持 ArduPilot DataFlash .bin",
            "质量/FFT 仍可使用 SmartTune 支持的格式；字段窗口工具不会猜测其他格式。",
        )
    try:
        import pymavlink
        from pymavlink.DFReader import DFReader_binary
    except Exception as exc:
        raise WorkerError("parser_missing", f"无法加载 pymavlink DFReader：{exc}") from exc
    try:
        reader = DFReader_binary(str(path))
    except Exception as exc:
        raise WorkerError("log_parse_failed", f"无法打开 ArduPilot BIN：{exc}") from exc
    return reader, pymavlink, str(getattr(pymavlink, "__version__", "unknown"))


def scan_signals(
    path: Path,
) -> tuple[dict[str, Any], dict[str, dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]]]:
    reader, pymavlink, parser_version = load_reader(path)
    stats: dict[str, dict[str, Any]] = {}
    events: list[dict[str, Any]] = []
    min_time_us = float("inf")
    max_time_us = 0.0
    record_count = 0
    while True:
        message = reader.recv_msg()
        if message is None:
            break
        message_type = message.get_type()
        if message_type in {"FMT", "FMTU", "UNIT", "MULT"}:
            continue
        record_index = record_count
        record_count += 1
        time_us = finite(getattr(message, "TimeUS", None))
        if time_us is not None:
            min_time_us = min(min_time_us, time_us)
            max_time_us = max(max_time_us, time_us)
        units = getattr(message.fmt, "units", []) or []
        for index, field in enumerate(message.get_fieldnames()):
            if field == "TimeUS":
                continue
            sid = signal_id(message, field)
            value = getattr(message, field, None)
            numeric = finite(value) is not None
            unit = ""
            if index < len(units):
                unit = str(units[index] or "")
            item = stats.setdefault(
                sid,
                {
                    "signal_id": sid,
                    "message": message_type,
                    "field": field,
                    "instance": signal_instance(message),
                    "unit": unit,
                    "numeric": numeric,
                    "count": 0,
                    "first_us": None,
                    "last_us": None,
                },
            )
            item["count"] += 1
            if time_us is not None:
                if item["first_us"] is None or time_us < item["first_us"]:
                    item["first_us"] = time_us
                if item["last_us"] is None or time_us > item["last_us"]:
                    item["last_us"] = time_us
        if message_type in {"EV", "ERR", "MSG", "MODE"} and len(events) < MAX_EVENTS:
            details = {
                name: getattr(message, name, None)
                for name in message.get_fieldnames()
                if name != "TimeUS"
            }
            events.append(
                {
                    "index": record_index,
                    "message": message_type,
                    "time_s": time_seconds(message, int(min_time_us))
                    if min_time_us != float("inf")
                    else None,
                    "details": {
                        key: (value.decode("utf-8", "replace") if isinstance(value, bytes) else value)
                        for key, value in details.items()
                    },
                }
            )
    if min_time_us == float("inf"):
        min_time_us = 0.0
    signal_list: list[dict[str, Any]] = []
    for item in stats.values():
        if item["first_us"] is not None:
            item["start_s"] = (item["first_us"] - min_time_us) / 1_000_000.0
            item["end_s"] = (item["last_us"] - min_time_us) / 1_000_000.0
        else:
            item["start_s"] = None
            item["end_s"] = None
        item.pop("first_us", None)
        item.pop("last_us", None)
        signal_list.append(item)
    priority = {
        "RATE": 0,
        "ATT": 1,
        "BAT": 2,
        "POWR": 3,
        "IMU": 4,
        "MODE": 5,
        "ERR": 6,
        "EV": 7,
        "MSG": 8,
    }
    signal_list.sort(
        key=lambda item: (
            priority.get(item["message"], 50),
            item["message"],
            item["instance"],
            item["field"],
        )
    )
    for event in events:
        if event["time_s"] is None:
            continue
        event["time_s"] = round(event["time_s"], 6)
    metadata = {
        "parser": {
            "name": "pymavlink.DFReader",
            "pymavlink_version": parser_version,
            "version": PARSER_VERSION,
        },
        "time_basis": "seconds since the first logged TimeUS in this file",
        "duration_s": (max_time_us - min_time_us) / 1_000_000.0
        if max_time_us >= min_time_us
        else None,
        "message_count": record_count,
        "signal_count": len(signal_list),
        "truncated": len(signal_list) > MAX_SIGNALS,
    }
    return metadata, stats, signal_list[:MAX_SIGNALS], events


def downsample_points(points: list[list[float]], max_points: int) -> tuple[list[list[float]], bool]:
    if len(points) <= max_points:
        return points, False
    bucket_count = max(1, max_points // 4)
    bucket_size = len(points) / bucket_count
    selected: list[int] = []
    for bucket in range(bucket_count):
        start = int(bucket * bucket_size)
        end = min(len(points), int((bucket + 1) * bucket_size))
        if start >= end:
            continue
        indexes = {start, end - 1}
        minimum = min(range(start, end), key=lambda i: points[i][1])
        maximum = max(range(start, end), key=lambda i: points[i][1])
        indexes.update((minimum, maximum))
        selected.extend(sorted(indexes))
    selected = sorted(set(selected))
    return [points[index] for index in selected[:max_points]], True


def load_window(
    path: Path, requested_ids: list[str], t0: float | None, t1: float | None
) -> tuple[dict[str, Any], list[dict[str, Any]], dict[str, list[list[float]]]]:
    requested = list(dict.fromkeys(requested_ids))
    if not requested:
        raise WorkerError("invalid_request", "至少需要一个 signal_id")
    if len(requested) > MAX_SIGNAL_IDS:
        raise WorkerError("too_many_signals", f"一次最多读取 {MAX_SIGNAL_IDS} 个字段")
    reader, _, parser_version = load_reader(path)
    base_us: int | None = None
    samples: dict[str, list[list[float]]] = {sid: [] for sid in requested}
    units: dict[str, str] = {sid: "" for sid in requested}
    while True:
        message = reader.recv_msg()
        if message is None:
            break
        time_us = finite(getattr(message, "TimeUS", None))
        if time_us is not None and base_us is None:
            base_us = int(time_us)
        if base_us is None or time_us is None:
            continue
        time_s = (time_us - base_us) / 1_000_000.0
        if t0 is not None and time_s < t0:
            continue
        if t1 is not None and time_s > t1:
            continue
        field_names = message.get_fieldnames()
        fmt_units = getattr(message.fmt, "units", []) or []
        for sid in requested:
            prefix = f"{message.get_type()}."
            if not sid.startswith(prefix) or "@" not in sid:
                continue
            field, instance = sid[len(prefix) :].rsplit("@", 1)
            if instance != signal_instance(message) or field not in field_names:
                continue
            value = finite(getattr(message, field, None))
            if value is None:
                continue
            index = field_names.index(field)
            if index < len(fmt_units):
                units[sid] = str(fmt_units[index] or "")
            samples[sid].append([time_s, value])
    if base_us is None:
        raise WorkerError("no_time_base", "日志没有可用的 TimeUS 时间基准")
    series: list[dict[str, Any]] = []
    missing: list[str] = []
    for sid in requested:
        raw = samples[sid]
        if not raw:
            missing.append(sid)
            continue
        points, truncated = downsample_points(raw, DEFAULT_POINTS)
        series.append(
            {
                "signal_id": sid,
                "unit": units[sid],
                "raw_count": len(raw),
                "source_count": len(raw),
                "returned_count": len(points),
                "first_s": raw[0][0],
                "last_s": raw[-1][0],
                "points": [[round(t, 6), v] for t, v in points],
                "downsampled": truncated,
                "downsample_method": "bucket min/max with first/last" if truncated else "none",
            }
        )
    metadata = {
        "parser": {
            "name": "pymavlink.DFReader",
            "version": parser_version,
        },
        "time_basis": "seconds since the first logged TimeUS in this file",
        "requested_t0_s": t0,
        "requested_t1_s": t1,
        "actual_first_s": min((s["first_s"] for s in series), default=None),
        "actual_last_s": max((s["last_s"] for s in series), default=None),
        "missing_signal_ids": missing,
        "complete": not missing,
        "truncated": any(s["downsampled"] for s in series),
    }
    return metadata, series, samples


def arrays_for(samples: dict[str, list[list[float]]], sid: str) -> tuple[list[float], list[float]]:
    values = samples.get(sid, [])
    return [item[0] for item in values], [item[1] for item in values]


def extrema(samples: dict[str, list[list[float]]], sid: str) -> dict[str, Any]:
    times, values = arrays_for(samples, sid)
    if not values:
        return {"status": "missing", "signal_id": sid}
    minimum_index = min(range(len(values)), key=values.__getitem__)
    maximum_index = max(range(len(values)), key=values.__getitem__)
    return {
        "status": "ok",
        "signal_id": sid,
        "count": len(values),
        "min": values[minimum_index],
        "min_time_s": times[minimum_index],
        "max": values[maximum_index],
        "max_time_s": times[maximum_index],
        "first": values[0],
        "last": values[-1],
    }


def delta(samples: dict[str, list[list[float]]], sid: str, angular: bool) -> dict[str, Any]:
    _, values = arrays_for(samples, sid)
    if len(values) < 2:
        return {"status": "missing", "signal_id": sid, "reason": "少于两个样本"}
    change = values[-1] - values[0]
    if angular:
        change = (change + 180.0) % 360.0 - 180.0
    return {
        "status": "ok",
        "signal_id": sid,
        "delta": change,
        "first": values[0],
        "last": values[-1],
        "angular_wrap": angular,
    }


def gaps(samples: dict[str, list[list[float]]], sid: str) -> dict[str, Any]:
    times, values = arrays_for(samples, sid)
    if len(times) < 3:
        return {"status": "missing", "signal_id": sid, "reason": "少于三个样本"}
    intervals = [times[i] - times[i - 1] for i in range(1, len(times)) if times[i] >= times[i - 1]]
    positive = [interval for interval in intervals if interval > 0]
    if not positive:
        return {"status": "missing", "signal_id": sid, "reason": "时间戳无有效间隔"}
    median = statistics.median(positive)
    threshold = max(0.25, median * 5.0)
    found = [
        {"start_s": times[i - 1], "end_s": times[i], "duration_s": times[i] - times[i - 1]}
        for i in range(1, len(times))
        if times[i] - times[i - 1] > threshold
    ]
    return {
        "status": "ok",
        "signal_id": sid,
        "sample_count": len(times),
        "median_interval_s": median,
        "threshold_s": threshold,
        "gap_count": len(found),
        "max_gap_s": max((item["duration_s"] for item in found), default=0.0),
        "gaps": found[:20],
        "scope": "该字段实际采样间隔；不代表整份日志或其他消息完整",
        "_times": times,
        "_values": values,
    }


def expected_actual(
    samples: dict[str, list[list[float]]],
    expected_id: str,
    actual_id: str,
    angular: bool,
    tolerance_s: float,
) -> dict[str, Any]:
    expected_t, expected_v = arrays_for(samples, expected_id)
    actual_t, actual_v = arrays_for(samples, actual_id)
    if len(expected_t) < 2 or len(actual_t) < 2:
        return {
            "status": "missing",
            "expected_signal_id": expected_id,
            "actual_signal_id": actual_id,
        }
    residuals: list[float] = []
    match_times: list[float] = []
    j = 0
    for t, expected in zip(expected_t, expected_v):
        while j + 1 < len(actual_t) and actual_t[j + 1] <= t:
            j += 1
        candidates = [j]
        if j + 1 < len(actual_t):
            candidates.append(j + 1)
        nearest = min(candidates, key=lambda index: abs(actual_t[index] - t))
        if abs(actual_t[nearest] - t) > tolerance_s:
            continue
        residual = actual_v[nearest] - expected
        if angular:
            residual = (residual + 180.0) % 360.0 - 180.0
        residuals.append(residual)
        match_times.append(t)
    if not residuals:
        return {
            "status": "not_aligned",
            "expected_signal_id": expected_id,
            "actual_signal_id": actual_id,
            "time_tolerance_s": tolerance_s,
        }
    abs_values = [abs(value) for value in residuals]
    rms = math.sqrt(sum(value * value for value in residuals) / len(residuals))
    maximum = max(range(len(abs_values)), key=abs_values.__getitem__)
    return {
        "status": "ok",
        "expected_signal_id": expected_id,
        "actual_signal_id": actual_id,
        "matched_samples": len(residuals),
        "expected_samples": len(expected_v),
        "alignment_coverage": len(residuals) / len(expected_v),
        "time_tolerance_s": tolerance_s,
        "angular_wrap": angular,
        "mean_abs_error": sum(abs_values) / len(abs_values),
        "rms_error": rms,
        "max_abs_error": abs_values[maximum],
        "max_error_time_s": match_times[maximum],
        "alignment": "nearest timestamp within tolerance; no interpolation",
    }


def event_list(path: Path, messages: set[str], t0: float | None, t1: float | None) -> dict[str, Any]:
    reader, _, _ = load_reader(path)
    base_us: int | None = None
    items: list[dict[str, Any]] = []
    while True:
        message = reader.recv_msg()
        if message is None:
            break
        time_us = finite(getattr(message, "TimeUS", None))
        if time_us is not None and base_us is None:
            base_us = int(time_us)
        if message.get_type() not in messages or base_us is None or time_us is None:
            continue
        time_s = (time_us - base_us) / 1_000_000.0
        if t0 is not None and time_s < t0:
            continue
        if t1 is not None and time_s > t1:
            continue
        details = {}
        for field in message.get_fieldnames():
            if field == "TimeUS":
                continue
            value = getattr(message, field, None)
            details[field] = value.decode("utf-8", "replace") if isinstance(value, bytes) else value
        items.append({"time_s": time_s, "message": message.get_type(), "details": details})
        if len(items) >= MAX_EVENTS:
            break
    return {
        "status": "ok",
        "messages": sorted(messages),
        "count": len(items),
        "items": items,
        "truncated": len(items) >= MAX_EVENTS,
    }


def analyze_window(
    path: Path,
    signal_ids: list[str],
    t0: float | None,
    t1: float | None,
    operations: list[dict[str, Any]],
) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    metadata, series, samples = load_window(path, signal_ids, t0, t1)
    results: list[dict[str, Any]] = []
    for operation in operations:
        kind = str(operation.get("type") or "")
        if kind == "extrema":
            results.append(extrema(samples, str(operation.get("signal_id") or "")))
        elif kind == "delta":
            results.append(
                delta(
                    samples,
                    str(operation.get("signal_id") or ""),
                    bool(operation.get("angular", False)),
                )
            )
        elif kind == "gaps":
            value = gaps(samples, str(operation.get("signal_id") or ""))
            value.pop("_times", None)
            value.pop("_values", None)
            results.append(value)
        elif kind == "expected_actual":
            results.append(
                expected_actual(
                    samples,
                    str(operation.get("expected_signal_id") or ""),
                    str(operation.get("actual_signal_id") or ""),
                    bool(operation.get("angular", False)),
                    min(0.5, max(0.001, float(operation.get("tolerance_s", 0.05)))),
                )
            )
        else:
            results.append(
                {
                    "status": "rejected",
                    "reason": f"不允许的运算类型：{kind}",
                }
            )
    return (
        {
            **metadata,
            "algorithm_version": ALGORITHM_VERSION,
            "operations": results,
            "note": "统计只对应实际字段、实例和时间窗；未知或缺失不等同于 0。",
        },
        series,
    )


def run_workflow(
    path: Path, workflow: dict[str, Any], t0: float | None, t1: float | None
) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    steps = workflow.get("steps")
    if not isinstance(steps, list) or not steps:
        raise WorkerError("invalid_workflow", "工作流没有可执行步骤")
    all_signal_ids: list[str] = []
    for step in steps:
        for key in ("signal_id", "expected_signal_id", "actual_signal_id"):
            value = str(step.get(key) or "")
            if value and value not in all_signal_ids:
                all_signal_ids.append(value)
        for value in step.get("signal_ids", []):
            value = str(value)
            if value and value not in all_signal_ids:
                all_signal_ids.append(value)
    if not all_signal_ids:
        raise WorkerError("invalid_workflow", "工作流没有声明字段前置条件")
    metadata, series, samples = load_window(path, all_signal_ids[:MAX_SIGNAL_IDS], t0, t1)
    step_results: list[dict[str, Any]] = []
    for step in steps:
        step_type = str(step.get("type") or "")
        result: dict[str, Any]
        if step_type in {"extrema", "delta", "gaps"}:
            sid = str(step.get("signal_id") or "")
            if step_type == "extrema":
                result = extrema(samples, sid)
            elif step_type == "delta":
                result = delta(samples, sid, bool(step.get("angular", False)))
            else:
                result = gaps(samples, sid)
                result.pop("_times", None)
                result.pop("_values", None)
        elif step_type == "expected_actual":
            result = expected_actual(
                samples,
                str(step.get("expected_signal_id") or ""),
                str(step.get("actual_signal_id") or ""),
                bool(step.get("angular", False)),
                min(0.5, max(0.001, float(step.get("tolerance_s", 0.05)))),
            )
        elif step_type == "events":
            result = event_list(
                path,
                {str(value) for value in step.get("messages", [])},
                t0,
                t1,
            )
        else:
            result = {"status": "rejected", "reason": "工作流步骤类型不在白名单"}
        result["step_id"] = step.get("id")
        result["step_title"] = step.get("title")
        step_results.append(result)
    missing = [item["step_id"] for item in step_results if item.get("status") == "missing"]
    not_aligned = [item["step_id"] for item in step_results if item.get("status") == "not_aligned"]
    return (
        {
            **metadata,
            "workflow": {
                "id": workflow.get("id"),
                "version": workflow.get("version"),
                "title": workflow.get("title"),
                "applicability": workflow.get("applicability", []),
                "limitations": workflow.get("limitations", []),
            },
            "workflow_version": workflow.get("version"),
            "algorithm_version": ALGORITHM_VERSION,
            "steps": step_results,
            "missing_step_ids": missing,
            "unaligned_step_ids": not_aligned,
            "criteria": workflow.get("criteria", []),
            "verdict": "待人工复核",
        },
        series,
    )


def validate_request(request: dict[str, Any]) -> tuple[str, str, Path]:
    if request.get("schema_version") != PROTOCOL_VERSION:
        raise WorkerError("invalid_request", "不支持的证据请求 schema_version")
    run_id = str(request.get("run_id") or "")
    action = str(request.get("action") or "")
    if not run_id or action not in {"signals", "window", "analyze", "workflow"}:
        raise WorkerError("invalid_request", "缺少 run_id 或 action 不受支持")
    path = Path(str((request.get("log") or {}).get("path") or ""))
    if not path.is_file():
        raise WorkerError("log_not_found", f"日志文件不存在：{path}")
    expected_size = (request.get("log") or {}).get("size_bytes")
    if expected_size is not None and int(expected_size) != path.stat().st_size:
        raise WorkerError("log_changed", "日志文件在任务启动前已发生变化")
    return run_id, action, path


def main() -> int:
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--request", required=True)
    args = parser.parse_args()
    run_id = ""
    action = ""
    try:
        with Path(args.request).open("r", encoding="utf-8-sig") as stream:
            request = json.load(stream)
        run_id, action, path = validate_request(request)
        before = sha256_file(path)
        with contextlib.redirect_stdout(sys.stderr):
            if action == "signals":
                result, _, signal_list, events = scan_signals(path)
                selected = []
                series = []
            elif action == "window":
                result, selected, _ = load_window(
                    path,
                    [str(value) for value in request.get("signal_ids", [])],
                    finite(request.get("t0")),
                    finite(request.get("t1")),
                )
                series = selected
            elif action == "analyze":
                result, selected = analyze_window(
                    path,
                    [str(value) for value in request.get("signal_ids", [])],
                    finite(request.get("t0")),
                    finite(request.get("t1")),
                    list(request.get("operations", [])),
                )
                series = selected
            else:
                result, selected = run_workflow(
                    path,
                    dict(request.get("workflow") or {}),
                    finite(request.get("t0")),
                    finite(request.get("t1")),
                )
                series = selected
        after = sha256_file(path)
        if before != after:
            raise WorkerError("log_changed", "日志文件在取证过程中发生变化")
        response = {
            "schema_version": PROTOCOL_VERSION,
            "evidence_semantics_version": EVIDENCE_SEMANTICS_VERSION,
            "run_id": run_id,
            "status": "ok",
            "action": action,
            "parser_version": PARSER_VERSION,
            "algorithm_version": ALGORITHM_VERSION,
            "log": {
                "path": str(path.resolve()),
                "name": path.name,
                "size_bytes": path.stat().st_size,
                "sha256": after,
            },
            "time_basis": "seconds since the first logged TimeUS in this file",
            "result": result,
            "series": series,
        }
        if action == "signals":
            response["signals"] = signal_list
            response["event_index"] = {
                "count": len(events),
                "limited_to": MAX_EVENTS,
                "items": events,
                "truncated": len(events) >= MAX_EVENTS,
            }
        emit(response)
        return 0
    except WorkerError as exc:
        emit(
            {
                "schema_version": PROTOCOL_VERSION,
                "evidence_semantics_version": EVIDENCE_SEMANTICS_VERSION,
                "run_id": run_id,
                "action": action,
                "status": "error",
                "error": {"code": exc.code, "message": exc.message, "hint": exc.hint},
            }
        )
        return 2
    except Exception as exc:
        traceback.print_exc(file=sys.stderr)
        emit(
            {
                "schema_version": PROTOCOL_VERSION,
                "evidence_semantics_version": EVIDENCE_SEMANTICS_VERSION,
                "run_id": run_id,
                "action": action,
                "status": "error",
                "error": {
                    "code": "unexpected_evidence_error",
                    "message": f"{type(exc).__name__}: {exc}",
                    "hint": "请确认日志是 ArduPilot DataFlash BIN，并查看 stderr 诊断。",
                },
            }
        )
        return 3


if __name__ == "__main__":
    raise SystemExit(main())
