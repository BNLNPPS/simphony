# Performance and debugging

This guide covers the existing performance-study workflow and the
`optiphy/ana/photon_history_summary.py` analysis script.

## Performance studies

To quantify the speed-up achieved by Simphony compared to Geant4, the
repository provides Python tooling that runs the same Geant4 simulation with
and without tracking optical photons in G4. The difference between those runs
approximates the time required to simulate photons in Geant4, while the same
photons are simulated on the GPU with Simphony and the GPU simulation time is
saved.

```shell
cd simphony/

mkdir -p /tmp/out/develop
docker build -t simphony:develop --target=develop .
docker run --rm -t -v /tmp/out:/tmp/out simphony:develop \
    run-performance -g tests/geom/opticks_raindrop.gdml -o /tmp/out/develop

mkdir -p /tmp/out/release
docker build -t simphony:release --target=release .
docker run --rm -t -v /tmp/out:/tmp/out simphony:release \
    run-performance -g tests/geom/opticks_raindrop.gdml -o /tmp/out/release
```

To benchmark the experimental CSGOptiX RNG-state rebuild variant, see the
[`SIMPHONY_RNG_REBUILD` CMake option](getting-started.md#cmake-build-options).
It is a compile-time choice, so reconfigure and rebuild the PTX target before
measuring each variant.

### Shader execution reordering (SER)

`SIMPHONY_ENABLE_SER` defaults to `ON`. With OptiX 8 or newer, this compiles a
reorder call into the photon propagation loop. Older SDKs exclude that code.
The JSON configuration controls its execution:

```json
{ "ser": { "interval": 0, "hint": "none" } }
```

`interval` defaults to zero. A positive value executes reordering every N
bounces, including bounce zero; zero disables execution. `hint` defaults to
`none` and accepts `none` or `bounce`. The `none` mode supplies no application
hint bits, leaving ordering to OptiX. The `bounce` mode supplies the low four
bits of the bounce index divided by the interval. Other values are rejected.

Retaining a dormant reorder intrinsic can change OptiX dispatch even when
`interval` is zero. To remove SER from the compiled program, rebuild with:

```shell
cmake -S . -B build -DSIMPHONY_ENABLE_SER=OFF
cmake --build build --target csgoptix_ptx
```

This rebuilds the build-tree PTX; reinstall when using an installed copy.
With SER compiled out, the JSON SER settings have no effect.

Performance depends on the workload. Tests of an entry-call control on an
RTX 4090 with OptiX 9 showed substantial gains for large DUNE showers, but
regressions in some pfRICH workloads and rendering. Compare compiled-out,
compiled-in with interval zero, and active reordering on representative
jobs with identical seeds, slot limits, and output settings. Check output
agreement and whole-job throughput before choosing a production setting.

### Interpreting `simg4ox` MT timings

`simg4ox --threads N` parallelizes Geant4 CPU tracking of its configured torch
photons or charged primaries selected with `--particle`. The direct backend
serializes launches in event-ID order within its process-wide GPU context.
With multiple visible GPUs, automatic dispatch uses separate helpers and can
process different events concurrently. An end-to-end wall-clock measurement
includes CPU generation, queueing, optical transport, and output work; it is
not a pure GPU speed-up measurement. The diagram below shows the direct backend.

![Serial and multithreaded simg4ox event-processing timelines](assets/simg4ox-event-processing.svg)

Use `--no-cpu-recorder` with the optical torch source to compare serial and MT
execution with the same CPU recording behavior. Both paths then omit the full
CPU SEvt history/stepping recorder while retaining normal Geant4 tracking,
velocity handling, and sensitive-detector hit collection. MT always uses this
recording mode. The flag is rejected with `--particle`. In direct mode, charged MT workers collect
Cerenkov/scintillation gensteps in event-local buffers and transfer them to EGPU
only after acquiring the GPU gate. Each worker waits for its event's GPU result;
other workers can continue charged tracking. Genstep staging under that gate is
included in host-observed GPU service time. Serial charged collection retains
its existing direct-to-EGPU path.

For example, run 20 GeV/c electrons in pfRICH with four CPU workers:

```bash
simg4ox -g tests/geom/pfrich_min_FINAL.gdml -c pfrich \
    -m tests/run_mt.mac --particle e- --momentum-gev-c 20 \
    --multiplicity 10 --threads 4 --seed 42
```

To compare CPU worker counts, run the same geometry, source configuration, and
event macro with `--threads 1`, `2`, `4`, or `8`. Use a separate working directory
or `event.output_dir` for each run. Enable `event_timing.output` to record the
per-event CPU/GPU timelines described below. Keep the source settings, event
count, random seeds, and GPU configuration fixed when comparing runs.

Torch input generation uses seed zero for each event. The timing manifest
records `torch_seed: 0` and labels these as fixed-input timing repeats. The
`--seed` option controls Geant4 transport; GPU random streams are configured
separately. Changing worker counts does not imply identical photon histories.

The supplied `tests/run_mt.mac` contains only five low-statistics events and is
an integration check, not a benchmark. The integration script
`tests/test_simg4ox_multithread.sh` also accepts `THREADS=1` for the matched
serial control and validates the per-event photon counts and GPU gate.

## Per-event CPU/GPU timelines

`simg4ox` can write event-level timing data suitable for CPU/GPU scheduling
studies. Set `event_timing.output` in the selected JSON configuration to enable
a CSV with one row per event and a JSON run manifest beside it; omit it or set
it to an empty string to disable the recorder. The typed event recorder is
independent of the optional detailed process profiler, which is controlled by
`event_timing.profile.enabled`. The event CSV records:

- the basket-forming Geant4 interval before GPU dispatch and the CPU
  collection/reset interval afterward;
- GPU submission, start, completion, and dispatch-gate release timestamps,
  including transfers and synchronization; gate release follows GPU hit
  collection/reset and splits lock-held from remaining CPU post work;
- wall-clock, process-CPU, and event-thread CPU durations; and
- generated genstep/photon counts and CPU/GPU hit counts.

The recorder samples the monotonic, process-CPU, and calling-thread CPU clocks
at the run origin and six event boundaries: event start, GPU submission, GPU
start, GPU end, GPU gate release, and event end. It does not inspect `/proc`.
All timeline offsets use one monotonic run-local origin and are intended for
interval comparison within one run, not as timestamps shared across jobs.
In MT execution each worker owns a recorder initialized from the master's
exact origin; the master merges completed rows once and sorts them by event
ID. A recorder instance must not be called concurrently. Merge rejects
incomplete events, duplicate event IDs, and different run origins.

The appended `worker_id` column is the Geant4 worker index in MT and `-1` in
serial execution; `num_threads` records the configured worker count. The
manifest also records `num_threads`, `cpu_recorder_enabled`, `torch_seed`, and
`run_origin_steady_ns`. Serial dispatch is `blocking`. MT dispatch with the direct or helper backend is
`synchronous` because workers remain occupied through the GPU queue and
GPU-dependent post work. In the direct backend, GPU launches and lock-held cleanup
remain serialized in event-ID order. With the CPU recorder disabled, host input-photon setup is
performed after gate acquisition and included in the measured GPU service.

With `--gpu-dispatch threads`, the manifest reports `dispatch_mode=asynchronous`.
The interval from `gpu_submit_time_offset_s` to `cpu_end_time_offset_s` measures
the producer’s wait for queue space. GPU service runs from `gpu_service_start_offset_s`
to `gpu_service_end_offset_s`, followed by hit collection and reset through
`gpu_cleanup_end_offset_s`. Empty events leave those three fields blank.

Thread CPU intervals cover the Geant4 worker before submission and the GPU
thread after transport for queued events. Other events use the calling worker. Process CPU intervals
include concurrent work by other threads and must not be summed as independent
per-event CPU demand in MT runs.

The exact event CSV header is:

```text
scenario,dispatch_mode,event_id,start_time,end_time,cpu_start_time,cpu_end_time,cpu_pre_start_time,cpu_pre_end_time,gpu_submit_time,gpu_start_time,gpu_end_time,gpu_wait_start_time,gpu_wait_end_time,cpu_post_start_time,cpu_post_end_time,start_offset_s,end_offset_s,cpu_start_time_offset_s,cpu_end_time_offset_s,cpu_pre_start_time_offset_s,cpu_pre_end_time_offset_s,gpu_submit_time_offset_s,gpu_start_time_offset_s,gpu_end_time_offset_s,gpu_wait_start_time_offset_s,gpu_wait_end_time_offset_s,cpu_post_start_time_offset_s,cpu_post_end_time_offset_s,runtime_s,cpu_pre_runtime_s,cpu_post_runtime_s,cpu_runtime_s,gpu_queue_delay_s,gpu_runtime_s,gpu_wait_runtime_s,primary_particle,primary_momentum_gev_c,primary_multiplicity,num_gensteps,num_photons,num_gpu_hits,num_g4_hits,process_cpu_pre_s,process_cpu_post_s,process_cpu_s,thread_cpu_pre_s,thread_cpu_post_s,thread_cpu_s,gpu_release_time,gpu_release_time_offset_s,cpu_post_locked_runtime_s,cpu_post_unlocked_runtime_s,gpu_gate_runtime_s,worker_id,num_threads,gpu_device_id,gpu_uuid,gpu_service_start_offset_s,gpu_service_end_offset_s,gpu_cleanup_end_offset_s,gpu_dispatch
```

All `*_time`, `*_offset_s`, `*_runtime_s`, `*_delay_s`, and CPU values are
seconds derived from monotonic or CPU clocks. Momentum is GeV/c; the remaining
workload columns are counts.

Set `event_timing.profile.enabled` to `true` when lifecycle-level timestamps
and memory samples are also needed. Each detailed mark captures wall time in
microseconds, monotonic time in nanoseconds, and virtual/resident memory in KiB. This path
queries `/proc`, appends to synchronized in-memory storage, and periodically
rewrites the crash-safe profile snapshot, so it has more overhead than the
five-boundary event recorder. Its exact CSV header is:

```text
name,wall_time_us,steady_time_ns,vm_kb,rss_kb,metadata
```

The default filename is `event_timing_profile.csv`. Relative timing paths are
resolved beneath `event.output_dir`. Configure a literal path or an indexed
path with one safe integer conversion:

```json
"event_timing": {
  "output": "events.csv",
  "profile": {
    "enabled": true,
    "output": "event_timing_profile_%05d.csv",
    "path_index": 7
  }
}
```

`sreport` reads `event_timing_profile.csv` from a selected run directory by
default. For a configured custom or indexed filename, pass the actual profile
path while creating the directory report:

```bash
build/sysrap/tests/sreport /tmp/pfrich --event-timing-profile /tmp/pfrich/event_timing_profile_00007.csv
```

It can also analyze only a profile, without loading an event directory:

```bash
build/sysrap/tests/sreport --event-timing-profile /tmp/pfrich/event_timing_profile.csv
```

The bundled pfrich baseline runs three single-threaded Geant4 events with one
negative muon at 5 GeV/c per event. Its position and forward direction come
from [`config/pfrich.json`](../config/pfrich.json). Optical secondaries are not
placed on the Geant4 stack; their Cerenkov/scintillation gensteps are captured
and transported by Simphony on the GPU.

```bash
cmake --build build --target simg4ox
SIMG4OX_BIN="$PWD/build/src/simg4ox" scripts/run_pfrich_timing.sh

# Add the optional lifecycle/memory profile by selecting its JSON config.
SIMG4OX_BIN="$PWD/build/src/simg4ox" \
scripts/run_pfrich_timing.sh /tmp/simphony-pfrich-profiled pfrich_profiled
```

The runner creates `pfrich_timing/events.csv`,
`pfrich_timing/events.manifest.json`, and `pfrich_timing/simg4ox.stdout.log`.
The CSV records `scenario`, `dispatch_mode`, event and CPU phase boundaries, GPU
submit/start/end and wait boundaries, run-local offsets, and measured durations.
Producer-specific particle, genstep, photon, and hit columns are retained.

For an MT timeline, group CPU generation and post-processing intervals by
`worker_id` and plot GPU service intervals on a separate lane. Queue and GPU
wait intervals describe workers waiting for results; they are not CPU busy
time. Keep each run's monotonic origin separate when comparing independent
processes.

Initial events include CUDA, OptiX, and worker warm-up effects. Preserve the raw
data and report any exclusions explicitly when comparing steady-state timings.
This small run matches the table's pfrich particle and momentum, but not its
`10^5`-muon statistics.

## Debug analysis with `optiphy/ana/photon_history_summary.py`

The script analyzes GPU optical photon simulation output to debug where
photons went and why: which were detected, absorbed, scattered, or trapped
bouncing until the configured limit, and whether wavelength shifting and
energy conservation behaved as expected.

For the authoritative event folder layout, file schemas, `record.npy`
quad layout, `q3` bit packing, `seq.npy` nibble encoding, and hitmask rules,
see [Simulation inputs and outputs](inputs-outputs.md#output-protocol).

### Prerequisites

The selected JSON configuration must set `event.event_mode` to a mode that
saves output arrays. The default mode, `Minimal`, gathers hits into memory but
does not write `.npy` event arrays.

Use `HitPhoton` for final photon/hit summaries:

```json
{
  "event": {
    "event_mode": "HitPhoton"
  }
}
```

Use `DebugLite` when you need `record.npy` for step-by-step traces:

```json
{
  "event": {
    "event_mode": "DebugLite"
  }
}
```

`HitPhotonSeq` saves `seq.npy` without `record.npy`; `DebugHeavy` saves the
same primary debug arrays as `DebugLite` plus additional low-level diagnostic
arrays. See the event-mode table in the output protocol for the full save
matrix.

### Running a simulation with output saving

```bash
GPUPhotonSourceMinimal -g tests/geom/wls_test.gdml -c wls_test -m tests/run.mac -s 42
```

Here `config/wls_test.json` supplies the event mode. Copy or edit a named
configuration when a different persistence mode is needed. See
[Runtime configuration](configuration.md) for configuration discovery,
defaults and the event schema. Legacy `OPTICKS_*` event settings are ignored.

### Output file location

GPU event arrays are written under JSON `event.output_dir` and
`event.event_reldir`:

    <output_base>/ALL0/A000/

The script also accepts the parent folder and auto-selects `A000` when it
contains the GPU event. The exact path construction and configurable segments
are defined in the [output protocol](inputs-outputs.md#event-directory).

### Running the analysis

```bash
# Basic summary tables:
python optiphy/ana/photon_history_summary.py <event_folder>

# Auto-resolves A000 subfolder:
python optiphy/ana/photon_history_summary.py /tmp/$USER/opticks/GEOM/GEOM/GPUPhotonSourceMinimal/ALL0

# Show step-by-step trace for specific photons, when record.npy is present:
python optiphy/ana/photon_history_summary.py <path> --trace 0,227,235

# Show all non-detected photons with traces when record.npy is present:
python optiphy/ana/photon_history_summary.py <path> --lost

# Filter by terminal flag:
python optiphy/ana/photon_history_summary.py <path> --flag BULK_ABSORB

# Show per-photon detail for first 20 photons:
python optiphy/ana/photon_history_summary.py <path> --detail 20
```

### Output tables

The script prints tables for photon outcomes by terminal flag, cumulative
flagmask histories, wavelength statistics, and position/time statistics.
When `seq.npy` is present it also prints ranked step-sequence histories. When
`record.npy` is present it prints step-count distributions and the detail
commands include per-step positions, wavelengths, boundaries, and flags.

## Multiple GPUs in one Geant4 MT job

`simg4ox` discovers the devices visible to CUDA. With `--threads` greater than one,
its default `--gpu-dispatch auto` starts one GPU helper process per visible device
when more than one device is visible. For example, this job uses eight Geant4
workers and automatically dispatches to the GPUs visible on the host.

```sh
simg4ox --threads 8 --gdml geom.gdml --macro run.mac
```

To run transport in the same process, select native GPU threads explicitly.

```sh
simg4ox --threads 8 --gpu-dispatch threads --gdml geom.gdml --macro run.mac
```

This mode starts one service thread per visible GPU. Each Geant4 worker queues
its event and can start the next event as soon as the queue accepts it. The
queue holds one waiting event per GPU in addition to the events in service.
The run drains the queue before publishing hits in event-ID order.

Each helper runs the same `simg4ox` executable in an internal GPU worker mode.
The parent owns the Geant4 event simulation. Its workers produce event-local
gensteps or optical-photon inputs, wait for an available helper, and receive
their own event's hits. Different helpers can run
concurrently. Each helper has its own geometry, CUDA/OptiX state, and event buffers.
Helpers load a temporary snapshot of the translated CSG geometry and simulation
arrays. This does not re-export the Geant4 world to GDML, so nested assemblies
remain supported.

Use `simg4ox --list-gpus` to inspect the visible device ordinals and UUIDs.
`CUDA_VISIBLE_DEVICES` limits the pool to devices assigned to the job; discovery
does not reserve GPUs or determine whether another process is using them.
With one visible GPU, auto mode keeps the existing direct backend. Serial
`--threads 1` jobs also keep the direct backend. `--gpu-dispatch direct` selects
the first visible GPU even when several are visible. `--gpu-dispatch pool`
requires MT and forces helpers, including with one visible GPU, for an overhead
control. `--gpu-timeout` sets the positive helper startup/request/finalization deadline in
seconds (default 3600). A failed or stalled helper fails the job rather than
silently dropping an event.
After all helpers exit successfully, the master stages the merged hits, event
timings, and profile before publishing them. If publication fails, it restores
outputs from the previous run.

There is at most one outstanding request per helper. Waiting Geant4 workers hold
their own event payload, bounding the number of pending payloads by the worker
count. Keeping every GPU busy requires at least as many Geant4 workers as GPUs
and enough events ready for optical transport. Events can finish out of order.
Final hit arrays are assembled in event-ID order. Event and photon RNG identities
are preserved when changing devices. GPU
helpers are restarted for each `beamOn` run and always use the configuration
document loaded by the parent at startup. Each pool job creates a unique directory
under the expanded `event.output_dir` and prints its path at startup. Each helper
writes its diagnostics beneath `gpu-workers-<suffix>/run-<run-id>/gpu-<ordinal>/`.
Nested and tokenized `event.event_reldir` paths are supported. Each
expanded path must stay inside the worker's directory and contain no parent
(`..`) components. Each helper reports its launch capacity at startup. A torch
event needs a helper that fits all its input photons. For a charged event the
largest individual genstep must fit, and the backend can process the event in
multiple launches on that helper.

The event timing CSV includes device UUID/ordinal and separate GPU-backend
service and cleanup intervals. In helper mode the parent GPU-call interval
includes request/reply transfer and helper cleanup. In direct mode the existing
GPU-call boundary precedes hit copying and reset. Compare the explicit backend
service/cleanup fields across modes. CPU counters always belong to the parent
Geant4 worker/process; helper CPU consumption is not included in those counters.
All helper monotonic timestamps use the same Linux host clock as the parent.
Host service includes transfers and synchronization, so overlapping service
intervals are evidence of concurrent backend activity, not a measurement of SM
utilization. Use kernel profiling when kernel overlap is the question.
