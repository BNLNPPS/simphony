"""Compare charged optical transport with and without multi-event launches."""

import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import numpy as np


REPO = Path(__file__).resolve().parents[1]


def run(binary, directory, percent, batch, *, compact=False, slots=100000, timing=True):
    directory.mkdir()
    config = json.loads((REPO / "config/dev_timing.json").read_text())
    config["torch"].update(pos=[0, 0, 0], mom=[0, 0.2, 0.8])
    config["event"].update(event_mode="Minimal", max_genstep=10000, maxslot=slots,
                           output_dir=str(directory))
    if compact:
        config["event"].update(mode_lite="Lite", mode_merge="Merged")
    if not timing:
        del config["event_timing"]
    (directory / "batch.json").write_text(json.dumps(config))
    # This geometry emits both Cherenkov light and two scintillation components.
    # Disable multiple scattering to keep Geant4 worker assignments immaterial.
    (directory / "run.mac").write_text(
        "/process/optical/boundary/setInvokeSD false\n/run/initialize\n"
        "/run/eventModulo 1\n/process/inactivate msc\n/run/beamOn 7\n")
    args = [binary, "--gdml", REPO / "tests/geom/opticks_raindrop_with_scintillation.gdml",
            "-c", "batch", "-m", "run.mac", "--threads", "4", "--gpu-dispatch", "threads",
            "--particle", "e-", "--momentum-gev-c", "0.0014219697254161214",
            "--multiplicity", "2", "--seed", "42", "--gpu-batch-events", str(batch)]
    shares = percent if isinstance(percent, list) else [percent]
    if percent is not None:
        args.extend(["--optical-cpu-percent", *map(str, shares)])
    device = os.environ.get("CUDA_VISIBLE_DEVICES", "0").split(",")[0]
    env = dict(os.environ, OPTICKS_HOME=str(REPO), SIMPHONY_CONFIG_DIR=str(directory),
               CUDA_VISIBLE_DEVICES=device)
    result = subprocess.run(args, cwd=directory, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=120)
    assert result.returncode == 0, result.stdout[-4000:]
    gpu, cpu, index = (np.load(directory / name) for name in ("s_hits.npy", "g_hits.npy", "hit_index.npy"))
    assert index.shape == (7, 5)
    np.testing.assert_array_equal(index[:, 0], np.arange(7))
    for offset, hits in ((1, gpu), (3, cpu)):
        counts = index[:, offset + 1]
        np.testing.assert_array_equal(index[:, offset], counts.cumsum() - counts)
        assert counts.sum() == len(hits)
    assert gpu.shape[1:] == ((4,) if compact else (4, 4))
    arrays = (gpu.view(np.uint32), cpu.view(np.uint32), index)
    if not timing:
        return arrays, None

    path = directory / "events.csv"
    manifest = json.loads((directory / "events.manifest.json").read_text())
    if percent is not None:
        assert manifest["optical_cpu_percent"] == shares
    subprocess.run([sys.executable, REPO / "tests/check_simg4ox_timing.py", path,
                    "--events", "7", "--threads", "4", "--particle", "e-"], check=True)
    with path.open() as stream:
        rows = list(csv.DictReader(stream))
    totals = []
    sizes = []
    for row, (_, _, gpu_count, _, cpu_count) in zip(rows, index):
        assert (int(row["num_gpu_hits"]), int(row["num_g4_hits"])) == (gpu_count, cpu_count)
        cpu_photons = int(row["num_cpu_photons"])
        gpu_photons = int(row["num_photons"])
        total = cpu_photons + gpu_photons
        share = shares[int(row["event_id"]) % len(shares)]
        assert total > 0 and cpu_photons == total * (share or 0) // 100
        assert int(row["optical_cpu_percent"]) == (-1 if share is None else share)
        assert bool(gpu_photons) == (int(row["gpu_device_id"]) >= 0)
        # Optical descendants may also hit the detector. Count the original
        # charged-step yield separately from the number of sensor hits.
        assert bool(cpu_photons) == bool(cpu_count)
        totals.append(total)
        if int(row["event_id"]) == int(row["gpu_batch_id"]):
            sizes.append(int(row["gpu_batch_size"]))
    if isinstance(percent, list):
        assert sorted(sizes) == [2, 3]
    elif percent == 100:
        assert not sizes and not len(gpu)
    elif slots == 100000 and batch == 3:
        assert sorted(sizes) == [1, 3, 3]
    else:
        assert sizes == [1] * 7
    return arrays, totals


def main(binary):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        gpu, all_gpu = run(binary, root / "gpu", 0, 3)
        cpu, all_cpu = run(binary, root / "cpu", 100, 3)
        reference, split = run(binary, root / "single", 50, 1)
        assert all_gpu == all_cpu == split
        assert len(reference[0]) and len(reference[1])
        mixed, totals = run(binary, root / "mixed", [0, 50, 100], 3)
        assert totals == split
        # Even when CPU-only events skip the queue, both hit slices must agree
        # with that event in the corresponding fixed-share run.
        for event, row in enumerate(mixed[2]):
            fixed = (gpu, reference, cpu)[event % 3]
            for source, column in enumerate((1, 3)):
                start, count = row[column:column + 2]
                offset, expected_count = fixed[2][event, column:column + 2]
                assert count == expected_count
                np.testing.assert_array_equal(mixed[source][start:start + count],
                                              fixed[source][offset:offset + count])
        for name, options in (("batched", {}), ("no-timing", {"timing": False}),
                              ("capacity", {"slots": 1500})):
            actual, _ = run(binary, root / name, 50, 3, **options)
            for expected, observed in zip(reference, actual):
                np.testing.assert_array_equal(observed, expected, err_msg=name)

        # The fast all-GPU path also supports batching and compact, merged hits.
        reference, _ = run(binary, root / "compact", None, 1, compact=True)
        actual, _ = run(binary, root / "compact-batch", None, 3, compact=True)
        assert len(reference[0])
        for expected, observed in zip(reference, actual):
            np.testing.assert_array_equal(observed, expected)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
