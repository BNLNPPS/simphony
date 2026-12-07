"""Compare a DebugHeavy event's photon and intersection histories across launch limits."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import numpy as np


def main(binary, components):
    repo = Path(__file__).resolve().parents[1]
    config = json.loads((repo / "config/dev_timing.json").read_text())
    geometry = repo / "tests/geom/pfrich_min_FINAL.gdml"
    # Compare the same event on the same physical GPU even on multi-device hosts.
    device = os.environ.get("CUDA_VISIBLE_DEVICES", "0").split(",")[0]
    with tempfile.TemporaryDirectory() as temp:
        events = []
        for limit in (20000, 8):
            output = Path(temp) / str(limit)
            output.mkdir()
            config["event"].update(event_mode="DebugHeavy", maxslot=20000, max_genstep=limit, output_dir=str(output))
            (output / "slices.json").write_text(json.dumps(config))
            (output / "run.mac").write_text("/run/initialize\n/run/beamOn 1\n")
            env = dict(os.environ, SIMPHONY_CONFIG_DIR=str(output), OPTICKS_HOME=str(repo), CUDA_VISIBLE_DEVICES=device)
            result = subprocess.run([binary, "--gdml", str(geometry), "--config", "slices", "--macro", "run.mac",
                                     "--threads", "2", "--gpu-dispatch", "threads", "--particle", "e-",
                                     "--momentum-gev-c", "0.2", "--multiplicity", "1", "--seed", "42"],
                                    cwd=output, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    timeout=90)
            assert result.returncode == 0, result.stdout[-5000:]
            event = output / "ALL0/A000"
            assert 8 < len(np.load(event / "genstep.npy")) <= 20000
            events.append(event)
        for component in components:
            reference, sliced = [np.load(event / f"{component}.npy") for event in events]
            assert 0 < len(reference) <= 20000
            np.testing.assert_array_equal(sliced.view(np.uint32), reference.view(np.uint32),
                                          err_msg=f"Genstep slicing changed {component}.npy")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), sys.argv[2:] or ["record"])
