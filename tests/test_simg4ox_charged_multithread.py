#!/usr/bin/env python3
"""Exercise charged MT collection, timing, and deterministic event isolation."""

import argparse
import csv
import json
import os
import re
from pathlib import Path
import subprocess
import sys

import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("case", choices=("cerenkov", "scintillation", "zero", "oversized", "worker_failure", "genstep_slices"))
    parser.add_argument("--dispatch", choices=("direct", "threads"), default="threads")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[1]
    particle = "geantino" if args.case == "zero" else "e-"
    scintillation = args.case == "scintillation"
    geometry = repo / "tests/geom" / (
        "opticks_raindrop_with_scintillation.gdml" if scintillation else "pfrich_min_FINAL.gdml"
    )
    failure_pattern = {
        "oversized": r"Event \d+ requires a launch larger than any visible GPU",
        "worker_failure": r"GPU \d+ event \d+: The launch has zero genstep capacity",
    }.get(args.case)
    baseline = {}
    configurations = [(2, None)] if failure_pattern else [(2, None), (4, None)]
    if args.case == "genstep_slices":
        configurations = [(2, None), (2, 64)]
    for threads, genstep_limit in configurations:
        suffix = f"-maxgs{genstep_limit}" if genstep_limit else ""
        output = Path.cwd() / f"{args.case}-t{threads}{suffix}"
        output.mkdir(exist_ok=True)
        config_dir = output / "config"
        config_dir.mkdir(exist_ok=True)
        config = json.loads((repo / "config/dev_timing.json").read_text())
        config["torch"].update(pos=[0, 0, 0], mom=[0, 0.2, 0.8])
        config["event"].update(event_mode="Minimal", output_dir=str(output))
        if args.case == "oversized":
            # The backend slices between charged gensteps. A single step exceeding
            # every device's launch capacity must fail before the run publishes hits.
            config["event"]["maxslot"] = 1
        if args.case == "worker_failure":
            # A charged event fits the slot limit but cannot upload even one genstep.
            config["event"]["max_genstep"] = 0
        if args.case == "genstep_slices":
            # A zero merge window preserves the selected hits across launch boundaries.
            config["event"].update(mode_merge="Merged", merge_window=0.0)
        if genstep_limit is not None:
            config["event"]["max_genstep"] = genstep_limit
        (config_dir / "charged.json").write_text(json.dumps(config))
        macro = output / "run.mac"
        # Repeating a run must reset event-local buffers, GPU ordering, and timing.
        artifacts = ("events.csv", "events.manifest.json", "s_hits.npy", "g_hits.npy")
        run_outputs = [] if failure_pattern else [output / f"run-{run}" for run in range(2)]
        for directory in (output, *run_outputs):
            directory.mkdir(exist_ok=True)
            for name in artifacts:
                (directory / name).unlink(missing_ok=True)
        macro_lines = ["/run/verbose 0", "/run/initialize", "/run/eventModulo 1"]
        if scintillation:
            # Geant4 11.4.2 multiple scattering changes first-run counts with
            # worker count. Isolate collection so every event can be compared.
            macro_lines.append("/process/inactivate msc")
        failure_events = 32
        if failure_pattern:
            macro_lines.append(f"/run/beamOn {failure_events}")
        for run_output in run_outputs:
            macro_lines.extend((
                "/run/beamOn 12",
                f"/control/shell mv {' '.join(artifacts)} {run_output.name}",
            ))
        macro.write_text("\n".join(macro_lines) + "\n")
        env = dict(os.environ, OPTICKS_HOME=str(repo), SIMPHONY_CONFIG_DIR=str(config_dir))
        if failure_pattern:
            # One service thread can take one event and queue one more before the failure.
            env["CUDA_VISIBLE_DEVICES"] = env.get("CUDA_VISIBLE_DEVICES", "0").split(",")[0]
        if scintillation:
            # Positive counts must come from the scintillation collector.
            env["U4__CollectGenstep_G4Cerenkov_modified_DISABLE"] = "1"
        command = [str(args.binary.resolve()), "--gdml", str(geometry), "--config", "charged",
                   "--macro", str(macro), "--threads", str(threads), "--gpu-dispatch", args.dispatch, "--particle", particle,
                   "--momentum-gev-c", "0.0014219697254161214" if scintillation else "20",
                   "--multiplicity", "2" if scintillation else "10", "--seed", "42"]
        with (output / "stdout.log").open("w") as log:
            result = subprocess.run(command, cwd=output, env=env, stdout=log,
                                    stderr=subprocess.STDOUT, timeout=300)
        if failure_pattern:
            assert result.returncode == 1, f"{args.case} did not fail cleanly"
            log = (output / "stdout.log").read_text()
            assert re.search(failure_pattern, log), "Missing GPU failure context"
            tracked = re.findall(r"EndOfEventAction: Event (\d+): Collected G4  hits", log)
            # Once the pool fails, each producer can only finish its current event.
            limit = threads if args.case == "oversized" else threads + 2
            assert 0 < len(tracked) <= limit, f"Geant4 tracked {len(tracked)} events (expected at most {limit})"
            assert not any((output / name).exists() for name in artifacts), "Failed run published partial results"
            return
        if result.returncode:
            raise AssertionError(f"Charged {threads}-worker run failed:\n"
                                 + (output / "stdout.log").read_text()[-5000:])
        for run, run_output in enumerate(run_outputs):
            manifest = json.loads((run_output / "events.manifest.json").read_text())
            assert manifest["run_id"] == run, "Incorrect Geant4 run number"
            validation = [sys.executable, str(repo / "tests/check_simg4ox_timing.py"),
                          str(run_output / "events.csv"), "--events", "12", "--threads", str(threads),
                          "--particle", particle]
            if args.case != "zero":
                validation.append("--require-photons")
            subprocess.run(validation, check=True)
            with (run_output / "events.csv").open() as stream:
                rows = list(csv.DictReader(stream))
            counts = [tuple(int(row[key]) for key in
                            ("num_gensteps", "num_photons", "num_gpu_hits", "num_g4_hits"))
                      for row in rows]
            assert all(count[3] == 0 for count in counts), "Optical secondaries reached the CPU stack"
            if args.case == "zero":
                assert all(count == (0, 0, 0, 0) for count in counts), "Zero-work event leaked gensteps"
            else:
                assert all(count[0] > 0 and count[1] > 0 for count in counts)
            if args.case == "genstep_slices":
                assert all(count[0] > 64 for count in counts), "Expected multi-launch events at the smaller limit"
                assert sum(count[2] for count in counts) > 0, "Expected hits to compare across launch limits"
            # The timing validator checks configured threads and worker IDs. Geant4
            # need not assign an event to every worker in a short, zero-work run.
            hits = np.load(run_output / "s_hits.npy")
            assert hits.shape == (sum(count[2] for count in counts), 4, 4)
            assert np.load(run_output / "g_hits.npy").shape == (0, 4, 4)
            if run not in baseline:
                baseline[run] = counts, hits.view(np.uint32)
            else:
                assert counts == baseline[run][0], f"Run {run}: counts changed between configurations"
                assert np.array_equal(hits.view(np.uint32), baseline[run][1]), (
                    f"Run {run}: GPU event inputs were mixed"
                )
    print(f"Charged MT {args.case}: repeat-run counts, hit arrays, and timing passed")


if __name__ == "__main__":
    main()
