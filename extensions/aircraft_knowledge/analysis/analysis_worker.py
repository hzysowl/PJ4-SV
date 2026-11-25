#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Offline JSON worker for aircraft knowledge log analysis.

stdout is reserved for exactly one JSON response. All library output and
diagnostics are redirected to stderr so QProcess can validate stdout strictly.
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import logging
import os
import sys
from pathlib import Path
from typing import Any


PROTOCOL_VERSION = 1
ANALYSIS_SEMANTICS_VERSION = 2
SMARTTUNE_VERSION = "3.5.0"
SMARTTUNE_COMMIT = "a8eb189bd0e65280aea245580aa6e385af44a290"


class WorkerError(Exception):
    def __init__(self, code: str, message: str, hint: str = "") -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.hint = hint


def emit(payload: dict[str, Any]) -> None:
    encoded = (
        json.dumps(payload, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n"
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


def rules_fingerprint(smarttune_module: Any) -> tuple[str, list[str]]:
    package_root = Path(smarttune_module.__file__).resolve().parent
    knowledge_root = package_root / "knowledge"
    files = sorted(
        [
            *knowledge_root.glob("rules/**/*.json"),
            *knowledge_root.glob("params/*.json"),
        ],
        key=lambda path: path.as_posix(),
    )
    digest = hashlib.sha256()
    relative_paths: list[str] = []
    for path in files:
        relative = path.relative_to(package_root).as_posix()
        relative_paths.append(relative)
        digest.update(relative.encode("utf-8"))
        digest.update(b"\0")
        digest.update(path.read_bytes())
        digest.update(b"\0")
    return digest.hexdigest(), relative_paths


def validate_request(request: dict[str, Any]) -> tuple[str, str, Path]:
    if request.get("schema_version") != PROTOCOL_VERSION:
        raise WorkerError("invalid_request", "Unsupported analysis request schema")
    run_id = str(request.get("run_id") or "")
    action = str(request.get("action") or "")
    if not run_id or action not in {"quality", "fft"}:
        raise WorkerError("invalid_request", "Missing run_id or unsupported analysis action")
    log = request.get("log") or {}
    log_path_text = str(log.get("path") or "")
    if not log_path_text:
        raise WorkerError("invalid_request", "The analysis request has no log path")
    path = Path(log_path_text)
    if not path.is_file():
        raise WorkerError("log_not_found", f"日志文件不存在：{path}")
    expected_size = log.get("size_bytes")
    if expected_size is not None and int(expected_size) != path.stat().st_size:
        raise WorkerError("log_changed", "日志文件在任务启动前已发生变化，请重新发起分析")
    return run_id, action, path


def main() -> int:
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--request", required=True)
    args = parser.parse_args()

    request_path = Path(args.request)
    run_id = ""
    try:
        with request_path.open("r", encoding="utf-8-sig") as stream:
            request = json.load(stream)
        run_id = str(request.get("run_id") or "")
        run_id, action, log_path = validate_request(request)

        vendor_path = os.environ.get("PJ_AIRCRAFT_KNOWLEDGE_SMARTTUNE_PATH")
        if vendor_path:
            sys.path.insert(0, vendor_path)

        logging.basicConfig(
            level=logging.INFO,
            stream=sys.stderr,
            format="[smarttune] %(levelname)s %(name)s: %(message)s",
        )

        with contextlib.redirect_stdout(sys.stderr):
            import smarttune
            from smarttune.errors import SmartTuneError
            from smarttune.services.analysis import analyze_fft, get_log_quality

        if getattr(smarttune, "__version__", "") != SMARTTUNE_VERSION:
            raise WorkerError(
                "engine_version_mismatch",
                f"需要 SmartTune {SMARTTUNE_VERSION}，实际为 {getattr(smarttune, '__version__', 'unknown')}",
            )

        fingerprint_before = sha256_file(log_path)
        size_before = log_path.stat().st_size
        with contextlib.redirect_stdout(sys.stderr):
            if action == "quality":
                analysis = get_log_quality(log_path, platform="auto")
            else:
                analysis = analyze_fft(log_path, platform="auto", max_recommendations=20)
        fingerprint_after = sha256_file(log_path)
        size_after = log_path.stat().st_size
        if fingerprint_before != fingerprint_after or size_before != size_after:
            raise WorkerError(
                "log_changed",
                "日志文件在分析过程中发生变化；结果未保存，请确认文件稳定后重试",
            )

        rules_sha256, rules_files = rules_fingerprint(smarttune)
        duration = analysis.get("duration_s")
        response = {
            "schema_version": PROTOCOL_VERSION,
            "analysis_semantics_version": ANALYSIS_SEMANTICS_VERSION,
            "run_id": run_id,
            "status": "ok",
            "action": action,
            "engine": {
                "name": "smarttune",
                "version": getattr(smarttune, "__version__", "unknown"),
                "commit": SMARTTUNE_COMMIT,
                "entrypoint": (
                    "smarttune.services.analysis.get_log_quality"
                    if action == "quality"
                    else "smarttune.services.analysis.analyze_fft"
                ),
                "rules_sha256": rules_sha256,
                "rules_files": rules_files,
            },
            "platform": analysis.get("platform", "unknown"),
            "display_name": analysis.get("display_name", ""),
            "log": {
                "path": str(log_path.resolve()),
                "name": log_path.name,
                "size_bytes": size_after,
                "sha256": fingerprint_after,
            },
            "analysis_scope": {
                "kind": "whole_log",
                "start_s": 0.0 if duration is not None else None,
                "duration_s": duration,
                "end_s": duration,
                "manual_log_interval_applied": False,
            },
            "result": analysis,
        }
        emit(response)
        return 0
    except WorkerError as exc:
        emit(
            {
                "schema_version": PROTOCOL_VERSION,
                "analysis_semantics_version": ANALYSIS_SEMANTICS_VERSION,
                "run_id": run_id,
                "status": "error",
                "error": {"code": exc.code, "message": exc.message, "hint": exc.hint},
            }
        )
        return 2
    except Exception as exc:
        # Import lazily so request/input failures do not depend on SmartTune.
        try:
            from smarttune.errors import SmartTuneError
        except Exception:
            SmartTuneError = ()  # type: ignore[assignment,misc]
        if SmartTuneError and isinstance(exc, SmartTuneError):
            emit(
                {
                    "schema_version": PROTOCOL_VERSION,
                    "analysis_semantics_version": ANALYSIS_SEMANTICS_VERSION,
                    "run_id": run_id,
                    "status": "error",
                    "error": {
                        "code": getattr(exc, "code", "smarttune_error"),
                        "message": getattr(exc, "message", str(exc)),
                        "hint": getattr(exc, "hint", ""),
                    },
                }
            )
            return 2
        logging.exception("Unexpected analysis worker failure")
        emit(
            {
                "schema_version": PROTOCOL_VERSION,
                "analysis_semantics_version": ANALYSIS_SEMANTICS_VERSION,
                "run_id": run_id,
                "status": "error",
                "error": {
                    "code": "unexpected_worker_error",
                    "message": f"{type(exc).__name__}: {exc}",
                    "hint": "请查看诊断输出，并使用支持的日志格式重新尝试",
                },
            }
        )
        return 3


if __name__ == "__main__":
    raise SystemExit(main())
