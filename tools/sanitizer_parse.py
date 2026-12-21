#!/usr/bin/env python3
"""Sanitizer (ASan/UBSan/LSan), assertion, and fatal-signal detection helpers.

Used by seed_runner.py, shrink_runner.py, and causim_cli.py so memory bugs,
undefined behavior, and aborts caught by compiler sanitizers are automatically
classified, enriched into causim.report.v1 JSON reports, and minimized via
Delta Debugging without requiring hand-written C oracles.
"""

from __future__ import annotations

import json
import os
import re
import signal
from dataclasses import dataclass
from pathlib import Path
from typing import Any

# AddressSanitizer: "ERROR: AddressSanitizer: heap-buffer-overflow on address ..."
_ASAN_RE = re.compile(r"ERROR:\s*AddressSanitizer:\s*([A-Za-z0-9_-]+(?:\s+on\s+unknown\s+address)?)")
_ASAN_SUMMARY_RE = re.compile(r"SUMMARY:\s*AddressSanitizer:\s*([^\r\n]+)")
_ASAN_FRAME_RE = re.compile(r"#0\s+0x[0-9a-fA-F]+\s+in\s+([^\r\n]+)")

# LeakSanitizer: "ERROR: LeakSanitizer: detected memory leaks"
_LSAN_RE = re.compile(r"ERROR:\s*LeakSanitizer:\s*([^\r\n]+)")

# UndefinedBehaviorSanitizer: "path/file.c:42:15: runtime error: signed integer overflow: ..."
_UBSAN_RE = re.compile(r"(?m)^([^\r\n:]+:\d+(?::\d+)?):\s*runtime error:\s*([^\r\n]+)")

# Zephyr __ASSERT / C assert()
_ZEPHYR_ASSERT_RE = re.compile(r"ASSERTION FAIL\s*\[([^\]]+)\]\s*@\s*([^\r\n]+)")
_C_ASSERT_RE = re.compile(r"Assertion\s+[`']([^']+)'\s+failed")

_SIGNAL_NAMES = {
    signal.SIGSEGV: "SIGSEGV",
    signal.SIGABRT: "SIGABRT",
    signal.SIGBUS: "SIGBUS",
    signal.SIGFPE: "SIGFPE",
    signal.SIGILL: "SIGILL",
}


@dataclass(frozen=True)
class CrashInfo:
    tool: str         # "ASan" | "UBSan" | "LSan" | "ASSERT" | "SIGNAL"
    kind: str         # Stable short category (e.g. "heap-buffer-overflow")
    summary: str      # Human-readable single-line summary
    location: str     # File:line or top frame if available
    match_token: str  # Stable token for pinning ddmin shrinking (e.g. "ASan: heap-buffer-overflow")

    def to_dict(self, returncode: int) -> dict[str, Any]:
        return {
            "tool": self.tool,
            "kind": self.kind,
            "summary": self.summary,
            "location": self.location,
            "match_token": self.match_token,
            "returncode": returncode,
        }


def _normalize_ubsan_kind(detail: str) -> str:
    low = detail.lower()
    if "index" in low and "out of bounds" in low:
        return "index-out-of-bounds"
    if "signed integer overflow" in low:
        return "signed-integer-overflow"
    if "shift exponent" in low or "left shift" in low or "shift" in low:
        return "invalid-shift"
    if "null pointer" in low:
        return "null-pointer-dereference"
    if "misaligned" in low:
        return "misaligned-address"
    if "division by zero" in low:
        return "division-by-zero"
    if "load of value" in low and "not a valid value" in low:
        return "invalid-bool-or-enum"
    # Fallback: take prefix before first colon, normalized
    head = detail.split(":", 1)[0].strip()
    return re.sub(r"\s+", "-", head.lower())[:48] or "undefined-behavior"


def _merge_opt_string(existing: str, defaults: dict[str, str]) -> str:
    parsed: dict[str, str] = {}
    order: list[str] = []
    for part in existing.split(":"):
        part = part.strip()
        if not part:
            continue
        if "=" in part:
            k, v = part.split("=", 1)
            parsed[k] = v
            if k not in order:
                order.append(k)
        else:
            parsed[part] = ""
            if part not in order:
                order.append(part)
    for k, v in defaults.items():
        if k not in parsed:
            parsed[k] = v
            order.append(k)
    return ":".join(f"{k}={parsed[k]}" if parsed[k] != "" else k for k in order)


def sanitizer_env(base_env: dict[str, str] | None = None) -> dict[str, str]:
    """Return an env dict with deterministic ASan/UBSan runtime defaults.

    Crucially sets UBSAN_OPTIONS halt_on_error=1 so UndefinedBehaviorSanitizer
    terminates with a non-zero exit code instead of printing a warning and
    exiting 0. Any user-provided ASAN_OPTIONS/UBSAN_OPTIONS entries are preserved.
    """
    env = dict(os.environ if base_env is None else base_env)
    env["UBSAN_OPTIONS"] = _merge_opt_string(
        env.get("UBSAN_OPTIONS", ""),
        {
            "halt_on_error": "1",
            "print_stacktrace": "1",
        },
    )
    env["ASAN_OPTIONS"] = _merge_opt_string(
        env.get("ASAN_OPTIONS", ""),
        {
            "detect_leaks": "0",
            "abort_on_error": "0",
            "symbolize": "1",
        },
    )
    return env


def detect_crash(returncode: int, output: str) -> CrashInfo | None:
    """Inspect process return code and combined output for sanitizer/signal crashes."""
    text = output or ""

    m = _ASAN_RE.search(text)
    if m:
        kind = re.sub(r"\s+", "-", m.group(1).strip().lower())
        loc = ""
        ms = _ASAN_SUMMARY_RE.search(text)
        mf = _ASAN_FRAME_RE.search(text)
        if mf:
            loc = mf.group(1).strip()
        elif ms:
            loc = ms.group(1).strip()
        token = f"ASan: {kind}"
        summary = f"{token} ({loc})" if loc else token
        return CrashInfo(tool="ASan", kind=kind, summary=summary, location=loc, match_token=token)

    m = _UBSAN_RE.search(text)
    if m:
        loc = m.group(1).strip()
        detail = m.group(2).strip()
        kind = _normalize_ubsan_kind(detail)
        token = f"UBSan: {kind}"
        summary = f"{token} at {loc}: {detail}"
        return CrashInfo(tool="UBSan", kind=kind, summary=summary, location=loc, match_token=token)

    m = _LSAN_RE.search(text)
    if m:
        detail = m.group(1).strip()
        token = "LSan: memory-leak"
        return CrashInfo(
            tool="LSan",
            kind="memory-leak",
            summary=f"{token}: {detail}",
            location="",
            match_token=token,
        )

    m = _ZEPHYR_ASSERT_RE.search(text)
    if m:
        expr = m.group(1).strip()
        loc = m.group(2).strip()
        token = f"ASSERT: {expr}"
        return CrashInfo(
            tool="ASSERT",
            kind="zephyr-assert",
            summary=f"{token} @ {loc}",
            location=loc,
            match_token=token,
        )

    m = _C_ASSERT_RE.search(text)
    if m:
        expr = m.group(1).strip()
        token = f"ASSERT: {expr}"
        return CrashInfo(
            tool="ASSERT",
            kind="c-assert",
            summary=token,
            location="",
            match_token=token,
        )

    # Fatal POSIX signal (negative returncode from subprocess, or 128 + signo from shell)
    sig_num = 0
    if returncode < 0:
        sig_num = -returncode
    elif returncode > 128:
        sig_num = returncode - 128
    if sig_num in _SIGNAL_NAMES:
        sig_name = _SIGNAL_NAMES[sig_num]
        token = f"SIGNAL: {sig_name}"
        return CrashInfo(
            tool="SIGNAL",
            kind=sig_name,
            summary=f"{token} (rc={returncode})",
            location="",
            match_token=token,
        )

    return None


def enrich_crash_report(
    report_path: str | Path,
    seed: int,
    returncode: int,
    output: str,
) -> CrashInfo | None:
    """Enrich a checkpointed (or missing) causim.report.v1 JSON after a crash.

    When ASan/UBSan/SIGSEGV aborts a target mid-action, the checkpointed JSON on
    disk still holds `passed: true` and the full `scenario.action_script` up to
    the crashing action. This helper marks it failed and attaches structured
    `crash` metadata + `reason` so `shrink_runner.py` can immediately minimize it.
    """
    crash = detect_crash(returncode, output)
    if crash is None:
        return None

    rp = Path(report_path)
    doc: dict[str, Any] = {}
    if rp.is_file() and rp.stat().st_size > 0:
        try:
            doc = json.loads(rp.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            doc = {}

    if not doc:
        doc = {
            "schema": "causim.report.v1",
            "seed": seed,
            "sim_steps": 0,
            "now_ns": 0,
        }

    # Only overwrite status/reason if the process aborted before recording a normal failure
    if doc.get("passed", True) or not doc.get("reason") or doc.get("reason") == "PASS":
        doc["passed"] = False
        doc["status"] = "CRASH"
        doc["reason"] = crash.summary
    doc["crash"] = crash.to_dict(returncode)

    rp.parent.mkdir(parents=True, exist_ok=True)
    tmp_rp = rp.with_suffix(rp.suffix + ".tmp")
    tmp_rp.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    tmp_rp.replace(rp)
    return crash


@dataclass(frozen=True)
class FailureSignature:
    """Canonical failure classification used for multi-bug deduplication & shrinking."""

    bucket_id: str      # Stable dedup key, e.g. 'ASan:heap-buffer-overflow' or 'INVARIANT_VIOLATION:...'
    status: str         # 'CRASH', 'INVARIANT_VIOLATION', 'DEADLOCK', 'FAILED', etc.
    reason: str         # Concrete human-readable reason from this specific failing seed
    match_token: str    # Short stable substring (useful for display / --match-reason)
    is_crash: bool = False


_FAIL_REASON_RE = re.compile(r"reason\s*=\s*(.+)")
_FAIL_COLON_RE = re.compile(r"^\s*reason:\s*(.+)", re.MULTILINE)
_STATUS_RE = re.compile(r"status\s*=\s*([A-Z0-9_]+)")


def canonicalize_reason(reason: str) -> str:
    """Strip volatile per-seed numbers/hex addresses so identical bugs share one bucket_id."""
    s = " ".join((reason or "").strip().split())
    if not s:
        return "UNKNOWN"
    s = re.sub(r"\b0x[0-9a-fA-F]+\b", "0x*", s)
    s = re.sub(r"\b([A-Za-z_][A-Za-z0-9_]*)=-?\d+\b", r"\1=*", s)
    s = re.sub(r"\[\d+\]", "[*]", s)
    s = re.sub(r"\b-?\d+\b", "*", s)
    if len(s) > 120:
        s = s[:120].rstrip()
    return s


def extract_match_token(reason: str) -> str:
    """Extract a concise stable substring from a failure reason."""
    cleaned = re.sub(r"\([^)]*\)", " ", reason or "")
    cleaned = re.sub(r"\b0x[0-9a-fA-F]+\b", "|", cleaned)
    cleaned = re.sub(r"\b[A-Za-z_][A-Za-z0-9_]*=-?\d+\b", "|", cleaned)
    cleaned = re.sub(r"\b-?\d+\b", "|", cleaned)
    segs = [seg.strip(" :,;-") for seg in cleaned.split("|")]
    candidates = [seg for seg in segs if sum(ch.isalpha() for ch in seg) >= 4]
    if not candidates:
        return (reason or "").strip()[:48]
    best = max(candidates, key=len)
    return best[:48]


def classify_failure(
    returncode: int,
    output: str = "",
    report_doc: dict[str, Any] | None = None,
) -> FailureSignature:
    """Classify any failing run into a deterministic deduplication bucket."""
    crash = detect_crash(returncode, output or "")
    if crash is None and isinstance(report_doc, dict) and isinstance(report_doc.get("crash"), dict):
        cdict = report_doc["crash"]
        tool = str(cdict.get("tool") or "CRASH")
        kind = str(cdict.get("kind") or "unknown")
        summary = str(cdict.get("summary") or f"{tool}: {kind}")
        token = str(cdict.get("match_token") or f"{tool}: {kind}")
        return FailureSignature(
            bucket_id=f"{tool}:{kind}",
            status="CRASH",
            reason=summary,
            match_token=token,
            is_crash=True,
        )

    if crash is not None:
        return FailureSignature(
            bucket_id=f"{crash.tool}:{crash.kind}",
            status="CRASH",
            reason=crash.summary,
            match_token=crash.match_token,
            is_crash=True,
        )

    status = ""
    reason = ""
    if isinstance(report_doc, dict) and not report_doc.get("passed", True):
        status = str(report_doc.get("status") or "")
        reason = str(report_doc.get("reason") or "")

    if not status and output:
        m_st = _STATUS_RE.search(output)
        if m_st:
            status = m_st.group(1)

    if (not reason or reason == "PASS") and output:
        m_r = _FAIL_REASON_RE.search(output) or _FAIL_COLON_RE.search(output)
        if m_r:
            reason = m_r.group(1).strip()
        else:
            for line in output.splitlines():
                ls = line.strip()
                if ls and ("FAIL" in ls or "ERROR" in ls or "Error" in ls):
                    reason = ls
                    break
            if not reason:
                non_empty = [ln.strip() for ln in output.splitlines() if ln.strip()]
                reason = non_empty[-1] if non_empty else f"exit_code={returncode}"

    if not status or status == "OK":
        status = "FAILED"
    if not reason:
        reason = f"exit_code={returncode}"

    canon = canonicalize_reason(reason)
    return FailureSignature(
        bucket_id=f"{status}:{canon}",
        status=status,
        reason=reason,
        match_token=extract_match_token(reason),
        is_crash=False,
    )
