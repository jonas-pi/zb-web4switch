#!/usr/bin/env python3
"""Read Reasonix Desktop telemetry and push usage stats to the ESP32 LCD."""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request
from datetime import date, datetime
from pathlib import Path

ENV_FILE = Path(os.environ.get("APPDATA", "")) / "reasonix" / ".env"
CONFIG_FILE = Path(os.environ.get("APPDATA", "")) / "reasonix" / "config.toml"
DEFAULT_DATA_DIR = Path(os.environ.get("APPDATA", "")) / "reasonix"
LEGACY_USAGE_FILE = Path.home() / ".reasonix" / "usage.jsonl"
DEFAULT_ESP_IP = os.environ.get("ESP32_IP", "192.168.2.34")
DEFAULT_PROVIDER = os.environ.get("REASONIX_PROVIDER", "deepseek")

SESSION_NAME_RE = re.compile(
    r"^(?P<stamp>\d{8}-\d{6}\.\d+)-(?P<provider>[^-]+)-(?P<model>.+)\.jsonl\.telemetry\.json$"
)


def load_env_file() -> None:
    if not ENV_FILE.exists():
        return
    for line in ENV_FILE.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        key = key.strip()
        value = value.strip().strip('"').strip("'")
        os.environ.setdefault(key, value)


def normalize_currency(value: str | None) -> str:
    if not value:
        return "USD"
    if value in {"¥", "CNY", "RMB"}:
        return "CNY"
    return value


def parse_model_from_filename(path: Path) -> tuple[str, str]:
    match = SESSION_NAME_RE.match(path.name)
    if not match:
        return "", ""
    provider = match.group("provider")
    model = match.group("model")
    return provider, model


def find_telemetry_files(data_dir: Path) -> list[Path]:
    projects = data_dir / "projects"
    if not projects.exists():
        return []
    return sorted(projects.glob("**/sessions/*.jsonl.telemetry.json"))


def pick_session_file(files: list[Path], provider: str | None) -> Path | None:
    if not files:
        return None

    ranked: list[tuple[float, Path]] = []
    for path in files:
        if ".trash" in path.parts:
            continue
        prov, _ = parse_model_from_filename(path)
        if provider and prov.lower() != provider.lower():
            continue
        ranked.append((path.stat().st_mtime, path))

    if not ranked and provider:
        for path in files:
            if ".trash" in path.parts:
                continue
            ranked.append((path.stat().st_mtime, path))

    if not ranked:
        return None
    ranked.sort(key=lambda item: item[0], reverse=True)
    return ranked[0][1]


def load_telemetry(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def compute_today_cost(files: list[Path], provider: str | None) -> float:
    today = date.today()
    total = 0.0
    for path in files:
        if ".trash" in path.parts:
            continue
        prov, _ = parse_model_from_filename(path)
        if provider and prov.lower() != provider.lower():
            continue
        modified = datetime.fromtimestamp(path.stat().st_mtime).date()
        if modified != today:
            continue
        usage = load_telemetry(path).get("usage") or {}
        total += float(usage.get("sessionCost") or usage.get("sessionCostUsd") or 0.0)
    return total


def parse_telemetry_session(path: Path) -> dict:
    telemetry = load_telemetry(path)
    usage = telemetry.get("usage") or {}
    provider, model = parse_model_from_filename(path)

    prompt = int(usage.get("promptTokens") or 0)
    completion = int(usage.get("completionTokens") or 0)
    cache_hit = int(usage.get("cacheHitTokens") or 0)
    cache_miss = int(usage.get("cacheMissTokens") or 0)
    cache_hit_pct = -1.0
    if cache_hit + cache_miss > 0:
        cache_hit_pct = cache_hit / (cache_hit + cache_miss)

    currency = normalize_currency(usage.get("sessionCurrency"))
    session_cost = float(usage.get("sessionCost") or usage.get("sessionCostUsd") or 0.0)

    return {
        "provider": provider,
        "model": model,
        "session_cost": session_cost,
        "cost_currency": currency,
        "prompt_tokens": prompt,
        "completion_tokens": completion,
        "cache_hit_pct": cache_hit_pct,
        "source": str(path),
    }


def fetch_deepseek_balance() -> tuple[float | None, str | None]:
    api_key = os.environ.get("DEEPSEEK_API_KEY")
    if not api_key:
        return None, None

    req = urllib.request.Request(
        "https://api.deepseek.com/user/balance",
        headers={"Authorization": f"Bearer {api_key}"},
        method="GET",
    )
    try:
        with urllib.request.urlopen(req, timeout=8) as resp:
            payload = json.loads(resp.read().decode("utf-8"))
    except (urllib.error.URLError, TimeoutError, json.JSONDecodeError):
        return None, None

    infos = payload.get("balance_infos") or []
    if not infos:
        return None, None

    info = infos[0]
    currency = normalize_currency(str(info.get("currency") or "CNY"))
    total = info.get("total_balance")
    if total is None:
        return None, None
    return float(total), currency


def build_payload(data_dir: Path, provider: str | None) -> dict:
    files = find_telemetry_files(data_dir)
    session_file = pick_session_file(files, provider)
    if not session_file:
        raise RuntimeError(
            f"No Reasonix telemetry found under {data_dir / 'projects'}. "
            "Open a session in Reasonix Desktop first."
        )

    session = parse_telemetry_session(session_file)
    today_cost = compute_today_cost(files, provider)

    balance = None
    balance_currency = "CNY"
    if (provider or session["provider"]).lower() == "deepseek":
        balance, balance_currency = fetch_deepseek_balance()

    payload = {
        "sessionCost": session["session_cost"],
        "costCurrency": session["cost_currency"],
        "todayCost": today_cost,
        "promptTokens": session["prompt_tokens"],
        "completionTokens": session["completion_tokens"],
        "cacheHitPct": session["cache_hit_pct"],
        "model": session["model"],
        "provider": session["provider"],
        "updatedMs": int(time.time() * 1000),
        "source": session["source"],
    }
    if balance is not None:
        payload["balance"] = balance
        payload["balanceCurrency"] = balance_currency
    return payload


def push_to_esp32(esp_ip: str, payload: dict) -> None:
    slim = {k: v for k, v in payload.items() if k != "source"}
    url = f"http://{esp_ip}/api/usage"
    data = json.dumps(slim).encode("utf-8")
    req = urllib.request.Request(
        url,
        data=data,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=5) as resp:
        body = resp.read().decode("utf-8", errors="replace")
    print(f"Pushed to {url}: {body}")
    print(f"Source: {payload.get('source')}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Sync Reasonix Desktop usage to ESP32 LCD")
    parser.add_argument("--data-dir", default=str(DEFAULT_DATA_DIR), help="Reasonix data directory")
    parser.add_argument("--provider", default=DEFAULT_PROVIDER, help="Prefer provider, e.g. deepseek")
    parser.add_argument("--esp-ip", default=DEFAULT_ESP_IP, help="ESP32 IP address")
    parser.add_argument("--interval", type=float, default=0.0, help="Loop interval seconds; 0 = once")
    parser.add_argument("--print-only", action="store_true", help="Print payload without pushing")
    args = parser.parse_args()

    load_env_file()
    data_dir = Path(args.data_dir)
    provider = args.provider or None

    if LEGACY_USAGE_FILE.exists():
        print(
            f"Note: ignoring stale CLI file {LEGACY_USAGE_FILE}",
            file=sys.stderr,
        )

    def once() -> int:
        try:
            payload = build_payload(data_dir, provider)
        except RuntimeError as exc:
            print(str(exc), file=sys.stderr)
            return 1
        print(json.dumps(payload, ensure_ascii=False, indent=2))
        if args.print_only:
            return 0
        try:
            push_to_esp32(args.esp_ip, payload)
        except urllib.error.URLError as exc:
            print(f"Push failed: {exc}", file=sys.stderr)
            return 1
        return 0

    if args.interval <= 0:
        return once()

    while True:
        once()
        time.sleep(args.interval)


if __name__ == "__main__":
    raise SystemExit(main())
