#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Compare the JSON worker result with a direct SmartTune service call."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path
from typing import Any


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--action", choices=("quality", "fft"), required=True)
    parser.add_argument("--smarttune-path", type=Path)
    args = parser.parse_args()

    log_path = args.log.resolve(strict=True)
    worker_path = args.worker.resolve(strict=True)
    if args.smarttune_path:
        sys.path.insert(0, str(args.smarttune_path.resolve(strict=True)))

    from smarttune.services.analysis import analyze_fft, get_log_quality

    run_id = f"equivalence-{uuid.uuid4()}"
    request = {
        "schema_version": 1,
        "run_id": run_id,
        "action": args.action,
        "log": {
            "id": "equivalence-log",
            "title": log_path.name,
            "path": str(log_path),
            "size_bytes": log_path.stat().st_size,
        },
        "platform": "auto",
    }
    with tempfile.TemporaryDirectory(prefix="smarttune-equivalence-") as temporary:
        request_path = Path(temporary) / "request.json"
        request_path.write_text(
            json.dumps(request, ensure_ascii=False, separators=(",", ":")),
            encoding="utf-8",
        )
        environment = os.environ.copy()
        environment.update(
            {
                "PYTHONUTF8": "1",
                "PYTHONIOENCODING": "utf-8",
                "PYTHONNOUSERSITE": "1",
            }
        )
        if args.smarttune_path:
            environment["PJ_AIRCRAFT_KNOWLEDGE_SMARTTUNE_PATH"] = str(
                args.smarttune_path.resolve(strict=True)
            )
        process = subprocess.run(
            [
                sys.executable,
                "-I",
                "-B",
                "-u",
                str(worker_path),
                "--request",
                str(request_path),
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
            env=environment,
        )

    worker_stdout = process.stdout.decode("utf-8", errors="strict")
    worker_stderr = process.stderr.decode("utf-8", errors="replace")
    try:
        worker_response: dict[str, Any] = json.loads(worker_stdout)
    except json.JSONDecodeError as exc:
        raise SystemExit(
            f"worker stdout is not valid UTF-8 JSON: {exc}\nstderr:\n{worker_stderr}"
        ) from exc
    if process.returncode != 0 or worker_response.get("status") != "ok":
        raise SystemExit(
            f"worker analysis failed with exit {process.returncode}: "
            f"{worker_response.get('error', {})}\nstderr:\n{worker_stderr}"
        )

    if args.action == "quality":
        direct = get_log_quality(log_path, platform="auto")
    else:
        direct = analyze_fft(log_path, platform="auto", max_recommendations=20)
    result_equal = worker_response.get("result") == direct

    engine = worker_response.get("engine") or {}
    summary = {
        "action": args.action,
        "status": worker_response.get("status"),
        "platform": worker_response.get("platform"),
        "engine_version": engine.get("version"),
        "rules_sha256": engine.get("rules_sha256"),
        "log_sha256": sha256_file(log_path),
        "worker_result_equal_to_direct_api": result_equal,
    }
    print(json.dumps(summary, ensure_ascii=False, separators=(",", ":")))
    return 0 if result_equal else 1


if __name__ == "__main__":
    raise SystemExit(main())
