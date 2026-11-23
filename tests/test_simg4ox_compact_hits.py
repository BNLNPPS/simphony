"""Check run-wide compact GPU hits against the selected per-event component."""

import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import tempfile

import numpy as np


def check(binary, threads, mode, merge, empty, output, dispatch="threads"):
    repo = Path(__file__).resolve().parents[1]
    config = json.loads((repo / "config/dev_timing.json").read_text())
    config["event"].update(event_mode="Hit", mode_lite=mode, mode_merge=merge, maxslot=4096,
                           max_genstep=32, output_dir=str(output))
    (output / "compact.json").write_text(json.dumps(config))
    (output / "run.mac").write_text("/run/initialize\n/run/beamOn 4\n")
    command = [str(binary), "-c", "compact", "-g", str(repo / "tests/geom/opticks_raindrop.gdml"),
               "-m", "run.mac", "--threads", str(threads), "--seed", "42"]
    if threads > 1:
        command.extend(["--gpu-dispatch", dispatch])
    if empty:
        command.extend(["--particle", "geantino"])
    else:
        command.append("--no-cpu-recorder")
    result = subprocess.run(command, cwd=output, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=90,
                            env=dict(os.environ, OPTICKS_HOME=str(repo), SIMPHONY_CONFIG_DIR=str(output)))
    if dispatch == "pool" and not empty:
        assert result.returncode != 0, result.stdout[-5000:]
        assert "compact GPU hits cannot be read as full photon records" in result.stdout, result.stdout[-5000:]
        assert not (output / "s_hits.npy").exists()
        return
    assert result.returncode == 0, result.stdout[-5000:]
    with (output / "events.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    assert [int(row["event_id"]) for row in rows] == list(range(4))
    count = sum(int(row["num_gpu_hits"]) for row in rows)
    assert (count == 0) == empty
    hits = np.load(output / "s_hits.npy")
    expected = (np.float32, (count, 4, 4)) if dispatch == "pool" else (np.uint32, (count, 4))
    assert (hits.dtype, hits.shape) == expected, (hits.dtype, hits.shape)
    if not empty:
        component = "hitlitemerged.npy" if merge == "Merged" else "hitlite.npy"
        event_hits = [np.load(output / "ALL0" / f"A{event:03d}" / component)
                      for event, row in enumerate(rows) if int(row["num_gpu_hits"])]
        np.testing.assert_array_equal(hits, np.concatenate(event_hits))
    g4_hits = np.load(output / "g_hits.npy")
    g4_count = sum(int(row["num_g4_hits"]) for row in rows)
    assert (g4_hits.dtype, g4_hits.shape) == (np.float32, (g4_count, 4, 4))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("threads", type=int)
    args = parser.parse_args()
    for mode, merge, empty in [
        ("Lite", "Separate", True),
        ("Lite", "Separate", False),
        ("DebugCompare", "Merged", False),
    ]:
        with tempfile.TemporaryDirectory() as tmp:
            check(args.binary.resolve(), args.threads, mode, merge, empty, Path(tmp))
    if args.threads > 1:
        for empty in (True, False):
            with tempfile.TemporaryDirectory() as tmp:
                check(args.binary.resolve(), args.threads, "Lite", "Separate", empty, Path(tmp), dispatch="pool")
