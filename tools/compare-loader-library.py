"""Capture two non-emulating loader probes against an explicit library manifest."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

def capture(probe, inputs, output):
    output.mkdir(parents=True, exist_ok=True)
    records = {}
    with tempfile.TemporaryDirectory() as profile:
        env = {**os.environ, "XDG_DATA_HOME": profile, "XDG_CACHE_HOME": profile,
               "XDG_CONFIG_HOME": profile, "QT_QPA_PLATFORM": "offscreen"}
        for name in inputs:
            run = subprocess.run([probe, name], env=env, capture_output=True, text=True)
            if run.returncode:
                raise RuntimeError(f"{name}: exit {run.returncode}\n{run.stderr[-3000:]}")
            records[name] = json.loads(run.stdout)
            print(name, flush=True)
    (output / "records.json").write_text(json.dumps(records, indent=2) + "\n")

def compare(base, candidate):
    if base.keys() != candidate.keys():
        raise ValueError("Input list changed between snapshots")
    return {name: {mode: {field: [old.get(field), new.get(field)]
                          for field in sorted(old.keys() | new.keys())
                          if old.get(field) != new.get(field)}
                   for mode, old in modes.items() if (new := candidate[name][mode]) != old}
            for name, modes in base.items()}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="action", required=True)
    snap = subs.add_parser("capture")
    for arg in ("probe", "inputs", "output"):
        snap.add_argument(arg, type=Path)
    diff = subs.add_parser("compare")
    for arg in ("main", "candidate", "output"):
        diff.add_argument(arg, type=Path)
    diff.add_argument("--accepted", type=Path,
                      help="Reviewed per-input and per-mode delta hashes with a reason")
    args = parser.parse_args()
    if args.action == "capture":
        capture(args.probe.resolve(), json.loads(args.inputs.read_text()), args.output)
    else:
        result = compare(json.loads(args.main.read_text()), json.loads(args.candidate.read_text()))
        args.output.write_text(json.dumps(result, indent=2) + "\n")
        accepted = json.loads(args.accepted.read_text()) if args.accepted else {}
        unreviewed = []
        for name, modes in result.items():
            for mode, delta in modes.items():
                fingerprint = hashlib.sha256(json.dumps(delta, sort_keys=True).encode()).hexdigest()
                decision = accepted.get(name, {}).get(mode, {})
                if decision.get("sha256") != fingerprint or not decision.get("reason"):
                    unreviewed.append(f"{name} [{mode}] {fingerprint}")
        if unreviewed:
            raise SystemExit("Unreviewed loader differences:\n" + "\n".join(unreviewed))

if __name__ == "__main__":
    main()
