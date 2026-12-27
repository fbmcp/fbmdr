#!/usr/bin/env python3
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Integration tests: fbmdr-cli end to end (standard library only).

Checks XLSX structure (zip CRCs, well-formed XML, sheet rollover), CSV via
stdin streaming, and the HTTP reporter against tests/http_server.py:
batching, row-grouped URLs, gzip, auth, retries, failure policies.
"""

import argparse
import csv
import json
import os
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
import zipfile

FAILS = []


def check(cond, msg):
    if not cond:
        FAILS.append(msg)
        print("  FAIL:", msg)


def run_cli(args, cfg, stdin=None, expect_ok=True):
    path = os.path.join(A.tmp, "it_cfg.json")
    with open(path, "w") as f:
        json.dump(cfg, f)
    p = subprocess.run(
        [A.cli, "-c", path, "--json-stats", "-q"] + args, input=stdin, capture_output=True
    )
    if expect_ok and p.returncode != 0:
        print(p.stderr.decode())
    check((p.returncode == 0) == expect_ok, f"cli exit code {p.returncode} for {args}")
    try:
        return json.loads(p.stdout.decode().strip().splitlines()[-1]), p
    except Exception:
        return None, p


FIELDS = [
    {"name": "id", "type": "int64"},
    {"name": "name", "path": "$.user.name"},
    {"name": "ts", "type": "timestamp"},
    {"name": "amount", "type": "float64"},
    {"name": "active", "type": "bool"},
    {"name": "tag", "path": "$.tags[0]"},
    {"name": "note"},
]


def test_xlsx(data):
    print("xlsx")
    out = os.path.join(A.tmp, "it.xlsx")
    cfg = {
        "input": {"records": "$.data.items[*]", "fields": FIELDS},
        "reporters": [{"type": "xlsx", "path": out, "max_rows_per_sheet": 4000}],
    }
    st, _ = run_cli(["-i", data], cfg)
    check(st and st["rows_out"] == 10000, "xlsx rows")
    z = zipfile.ZipFile(out)
    check(z.testzip() is None, "xlsx zip CRCs")
    names = z.namelist()
    sheets = sorted(n for n in names if n.startswith("xl/worksheets/"))
    check(len(sheets) == 3, f"xlsx sheet rollover: {sheets}")
    rows = 0
    for s in sheets:
        root = ET.fromstring(z.read(s))  # raises if not well-formed
        ns = {"m": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
        rows += len(root.findall(".//m:sheetData/m:row", ns)) - 1  # header
    check(rows == 10000, f"xlsx data rows {rows}")
    for n in ["[Content_Types].xml", "xl/workbook.xml", "xl/styles.xml", "_rels/.rels"]:
        ET.fromstring(z.read(n))
    wb = ET.fromstring(z.read("xl/workbook.xml"))
    check(
        len(list(wb.iter("{http://schemas.openxmlformats.org/spreadsheetml/2006/main}sheet"))) == 3,
        "workbook lists sheets",
    )


def test_stdin_csv(data_nd):
    print("stdin csv")
    out = os.path.join(A.tmp, "it_stdin.csv")
    cfg = {
        "input": {"fields": FIELDS},
        "reporters": [{"type": "csv", "path": out, "delimiter": ";"}],
    }
    with open(data_nd, "rb") as f:
        st, _ = run_cli(["--stdin"], cfg, stdin=f.read())
    check(st and st["rows_out"] == 10000, "stdin rows")
    with open(out, newline="") as f:
        r = list(csv.reader(f, delimiter=";"))
    check(len(r) == 10001 and r[0] == [x["name"] for x in FIELDS], "csv header")
    check(r[1][0] == "1" and r[1][-1] == 'row 1 says "hi", ok', f"csv first row {r[1]}")


def start_server():
    port_file = os.path.join(A.tmp, "port.txt")
    log = os.path.join(A.tmp, "http.log")
    for p in (port_file, log):
        if os.path.exists(p):
            os.remove(p)
    srv = subprocess.Popen([sys.executable, A.server, port_file, log])
    for _ in range(100):
        if os.path.exists(port_file) and open(port_file).read().strip():
            break
        time.sleep(0.05)
    return srv, int(open(port_file).read()), log


def read_log(log):
    if not os.path.exists(log):
        return []
    return [json.loads(line) for line in open(log)]


def test_http(data_nd):
    print("http")
    srv, port, log = start_server()
    try:
        base = f"http://127.0.0.1:{port}"
        os.environ["FBMDR_IT_TOKEN"] = "tok123"
        # 1) batching + grouping + gzip + auth + retries through /flaky
        cfg = {
            "input": {"fields": FIELDS},
            "reporters": [
                {
                    "type": "http",
                    "url": base + "/flaky/{{active}}",
                    "concurrency": 4,
                    "auth": {"type": "bearer", "token": "${env:FBMDR_IT_TOKEN}"},
                    "headers": {"X-Source": "fbmdr-it"},
                    "query": {"v": "1"},
                    "body": {"format": "ndjson"},
                    "batch": {"max_rows": 500},
                    "compression": "gzip",
                    "retry": {"max": 2, "backoff_ms": 5},
                }
            ],
        }
        st, _ = run_cli(["-i", data_nd], cfg)
        check(st and st["reporters"][0]["rows_written"] == 10000, f"http rows {st}")
        entries = [e for e in read_log(log) if e["status"] == 200]
        rows = sum(e["body"].count("\n") for e in entries)
        check(rows == 10000, f"http delivered rows {rows}")
        check(all(len(e["body"].splitlines()) <= 500 for e in entries), "max_rows respected")
        check(
            all(e["headers"].get("authorization") == "Bearer tok123" for e in entries),
            "bearer auth",
        )
        check(all(e["headers"].get("content-encoding") == "gzip" for e in entries), "gzip header")
        check(all(e["query"].get("v") == "1" for e in entries), "query param")
        for e in entries:
            active = e["path"].split("/")[-1]
            ok = all(
                json.loads(line)["active"] == (active == "true") for line in e["body"].splitlines()
            )
            check(ok, "rows grouped by URL template")
        check(any(e["status"] == 503 for e in read_log(log)), "retries happened")

        # 2) permanent failure: fail vs dead_letter
        os.remove(log)
        bad = {
            "input": {"fields": FIELDS},
            "reporters": [
                {
                    "type": "http",
                    "url": base + "/status/500",
                    "retry": {"max": 1, "backoff_ms": 1},
                    "batch": {"max_rows": 5000},
                }
            ],
        }
        st, p = run_cli(["-i", data_nd], bad, expect_ok=False)
        check(b"HTTP 500" in p.stderr, f"failure message: {p.stderr[:200]}")
        dl = os.path.join(A.tmp, "dead.ndjson")
        if os.path.exists(dl):
            os.remove(dl)
        bad["reporters"][0].update({"on_failure": "dead_letter", "dead_letter_path": dl})
        st, _ = run_cli(["-i", data_nd], bad)
        check(st and st["reporters"][0]["failures"] == 10000, "dead letter failures counted")
        lines = open(dl).read().splitlines()
        check(len(lines) == 2 and json.loads(lines[0])["status"] == 500, "dead letter file")

        # 3) per_row with a body template
        os.remove(log)
        per = {
            "input": {"fields": FIELDS},
            "reporters": [
                {
                    "type": "http",
                    "method": "PUT",
                    "url": base + "/items/{{id}}",
                    "body": {
                        "mode": "per_row",
                        "template": '{"n": {{name}}, "at": {{ts}}, "amount": {{amount}}}',
                    },
                }
            ],
        }
        small = os.path.join(A.tmp, "small.ndjson")
        subprocess.run([A.gen, "--rows", "20", "--out", small], check=True)
        st, _ = run_cli(["-i", small], per)
        entries = read_log(log)
        check(len(entries) == 20 and all(e["method"] == "PUT" for e in entries), "per_row requests")
        body = json.loads(sorted(entries, key=lambda e: int(e["path"].split("/")[-1]))[0]["body"])
        check(
            body["n"].startswith("user_") and body["at"].startswith("2026-"),
            f"template body {body}",
        )

        # 4) only http and https: a file:// url must not read or write a local file
        target = os.path.join(A.tmp, "proto.txt")
        if os.path.exists(target):
            os.remove(target)
        proto = {
            "input": {"fields": FIELDS},
            "reporters": [
                {"type": "http", "method": "PUT", "url": "file://" + target, "retry": {"max": 0}}
            ],
        }
        st, p = run_cli(["-i", small], proto, expect_ok=False)
        check(not os.path.exists(target), "file:// url wrote a local file")
        check(b"rotocol" in p.stderr, f"protocol refusal message: {p.stderr[:200]}")
    finally:
        srv.terminate()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli")
    ap.add_argument("--gen")
    ap.add_argument("--tmp")
    ap.add_argument("--server")
    ap.add_argument("--have-http", default="1")
    A = ap.parse_args()
    os.makedirs(A.tmp, exist_ok=True)
    data = os.path.join(A.tmp, "it.json")
    data_nd = os.path.join(A.tmp, "it.ndjson")
    subprocess.run([A.gen, "--rows", "10000", "--format", "json", "--out", data], check=True)
    subprocess.run([A.gen, "--rows", "10000", "--format", "ndjson", "--out", data_nd], check=True)
    test_xlsx(data)
    test_stdin_csv(data_nd)
    if A.have_http == "1":
        test_http(data_nd)
    print("integration:", "FAILED" if FAILS else "OK", f"({len(FAILS)} failures)")
    sys.exit(1 if FAILS else 0)
