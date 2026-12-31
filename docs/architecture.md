# How Simphony transports light

Simphony models how light travels through a detector and which photons reach
its sensors. Geant4 describes the detector and manages the events. On
an NVIDIA GPU, OptiX finds the next boundary along each photon's path, and
Simphony's optical physics determines what happens along the way. An *event* is
one set of primary particles and the particles they produce. The same detector
geometry is reused across events.

## Follow one event

The `simg4ox` application can send the same pulse of light through a detector
twice, once with Geant4 on the CPU and once with Simphony on the GPU. The
two-sphere example uses three input files.

| Input | What it controls in this run |
|---|---|
| [GDML detector](../tests/geom/opticks_two_spheres.gdml) | This Geant4 geometry file describes two water spheres in air, their optical surfaces, and the volumes that record detections. |
| [JSON configuration](../config/dev.json) | The *torch* is a source of photons with a chosen position, direction, and wavelength. The `dev` preset starts 100 photons at 420 nm and writes results to the working directory. |
| [Geant4 macro](../tests/run.mac) | This file of Geant4 commands initializes the detector and requests one event with `/run/beamOn 1`. |

After [building Simphony](getting-started.md), run this from the repository
root on a machine with a CUDA-capable NVIDIA GPU. Running inside the build
directory keeps the results together.

```shell
cd build
SIMPHONY_CONFIG_DIR=../config ./src/simg4ox \
    -g ../tests/geom/opticks_two_spheres.gdml -c dev \
    -m ../tests/run.mac -s 42
```

At the end of the run, `simg4ox` prints a hit count for each engine. A *hit*
in this example is a photon detected at a sensor. The file `s_hits.npy`
contains Simphony's GPU hits and `g_hits.npy` contains Geant4's CPU hits.
You can count the rows from a Python session in the same directory.

```python
import numpy as np

for filename in ("s_hits.npy", "g_hits.npy"):
    print(filename, len(np.load(filename)))
```

Both counts should be positive for this example. Each row is one hit. The
integration test for this geometry compares the two samples statistically.
The `dev` preset also saves individual photon histories. With the default
event directory, look in `ALL0/A000/` for the first GPU event and
`ALL0/B000/` for its serial Geant4 counterpart.
[Integration test](../tests/test_simg4ox.sh) · [Output format](inputs-outputs.md#output-protocol)

## From geometry to hits

```mermaid
flowchart TD
    accTitle: Where optical photons come from and where hits are recorded
    accDescr: Torch photons can be tracked on both CPU and GPU. Photons from a file and light generated from charged-particle steps also feed GPU transport.
    world["Geant4 detector geometry"] --> scene["Geometry and optical properties on the GPU"]
    torch["Torch photons"] --> transport["GPU photon transport"]
    torch --> reference["Geant4 optical tracking in simg4ox"]
    reference --> ghits["Geant4 hits"]
    file["Photons from a text file"] --> transport
    primary["Geant4 tracks charged particles"] --> steps["Photon generation steps"]
    steps --> transport
    scene --> transport
    transport --> hits["GPU hits"]
```

1. **Prepare the detector.** The application loads GDML or supplies a complete
   Geant4 world built in C++. The runtime reads the volumes, placements,
   materials, and optical surfaces. It represents supported shapes with exact
   surfaces using constructive solid geometry (CSG), and uses triangle meshes
   for tessellated solids or shapes selected for meshing. OptiX builds a search
   structure to find intersections quickly. To check a detector before running
   photons, use `consgeo` to export the converted geometry without a GPU. [Geometry guide](geometry-requirements.md)
2. **Prepare the light for this event.** With a torch or a file of photons,
   the starting state of each photon is already known. With
   `simg4ox --particle e-`, Geant4 follows the charged particle and records
   *generation steps* (gensteps). Each describes where and how to generate
   a group of Cerenkov or scintillation photons. The GPU generates and tracks
   those photons. In torch mode, `simg4ox` also tracks the same starting
   photons on the CPU for comparison. [Source modes](inputs-outputs.md#photon-source-inputs)
3. **Track photons and collect hits.** For each photon, OptiX finds the next
   boundary. The transport code uses material and surface properties to sample
   interactions such as scattering in the material, reflection, or detection.
   The configured hit mask selects photons to return. The event mode controls
   which additional arrays are saved, such as final photon states or step
   records. [Optical physics](physics.md) · [Runtime configuration](configuration.md)

### How CPU threads and GPUs share events

By default, `simg4ox` runs Geant4 on one CPU thread and uses the first visible
GPU. With `--threads N` greater than one, Geant4 workers can prepare different
events concurrently. Each event owns its photons or gensteps until a GPU is
ready. With one visible GPU, the workers take turns using its runtime in
event-ID order.

With multiple workers and multiple visible GPUs, automatic dispatch starts one
helper process per GPU. Each helper loads a copy of the converted geometry,
processes a whole event, and returns its hits to the waiting worker. Different
GPUs can finish events out of order. The application writes the run-wide hit
arrays in event-ID order. [Device selection and timing](performance-and-debugging.md#multiple-gpus-in-one-geant4-mt-job)

With `--gpu-dispatch threads`, a service thread on each selected GPU performs
transport in the Geant4 process. See [GPU dispatch](inputs-outputs.md#gpu-dispatch)
for device selection and output settings.

In this example, three Geant4 workers have optical work for two GPUs.
Read down each vertical line to follow one worker or helper. A bar on a
helper's line marks the time it spends processing an event.

```mermaid
sequenceDiagram
    accTitle: Three CPU workers send four events to two GPU helpers
    accDescr: Time flows downward. Events 1 and 2 run in parallel while worker C waits. Event 2 finishes first, so GPU 1 takes event 3. When event 1 finishes, GPU 0 takes event 4 from worker B.
    participant A as CPU worker A
    participant B as CPU worker B
    participant C as CPU worker C
    participant G0 as GPU helper 0
    participant G1 as GPU helper 1

    Note over A,G1: Time flows downward ↓
    A->>+G0: Send event 1
    B->>+G1: Send event 2
    Note over G0,G1: Events 1 and 2 run in parallel
    Note over C: Event 3 ready<br/>Wait for a free GPU
    G1-->>-B: Return event 2 hits
    C->>+G1: Send event 3
    Note over B: Prepare event 4
    G0-->>-A: Return event 1 hits
    B->>+G0: Send event 4
    G1-->>-C: Return event 3 hits
    G0-->>-B: Return event 4 hits
```

Worker B uses GPU 1 for event 2 and GPU 0 for event 4. The assignment depends
on which helper is available when the event is ready.

## Use Simphony in a Geant4 application

Link the installed CMake target `simphony::simphony` and include `simphony.h`.
The application owns the Geant4 world. Keep it and any custom sensor identifier
alive for the lifetime of the runtime.

1. Load the named JSON configuration with `simphony::Config` before creating
   event state. Once the world is complete, call `simphony::initialize(world)`.
   Each process uses one geometry. For a geometry-only export, initialize with
   `GpuRequirement::Disabled` and call `simphony::save_geometry(directory)`.
2. For each event, supply input photons with `SEvt::SetInputPhoton` or collect
   gensteps in the event state. Call `simphony::simulate(event_id, false)` to
   retain the results.
3. Copy the hits you need, then call `simphony::reset(event_id)` before the next
   launch. Reset releases the event data and keeps the geometry. Callers that
   share a runtime across threads must serialize input setup, simulation, hit
   retrieval, and reset as one operation.

The public header documents GPU policies, ownership, and error handling. For a
working integration, start with the standalone Geant4 examples. Applications
using DD4hep can use its DDG4 actions to pass a live world to the same runtime.
[Public API](../src/api/simphony.h) · [External application setup](../examples/README.md#building-an-external-application) · [DD4hep examples](../dd4hepplugins/examples)

## Find the code for a change

Start in `src/` for the command-line applications or `src/api/` for the
public runtime. The diagram shows dependencies between the core C++ source
directories. An arrow points to a directory whose code is used. Arrows with
heads at both ends mean the two directories use code from each other.

![Core C++ package dependencies, from the applications and public API to the geometry, GPU transport, and shared data libraries](assets/core-packages.svg)

| If you want to… | Start here |
|---|---|
| Change a source or an event action | [`simg4ox.cpp`](../src/simg4ox.cpp) selects the run mode. [`g4app.h`](../src/g4app.h) constructs the detector, generates primaries, and gathers hits. [`EventBuffer.h`](../src/EventBuffer.h) holds one event's optical input while it waits for dispatch. |
| Choose a standalone program | `GPUCerenkov` and `GPURaytrace` collect gensteps. `GPUPhotonSourceMinimal` launches torch photons and `GPUPhotonFileSource` reads a text file. Both use GPU-only optical transport. `simtox` writes the initial torch photons to `out/photons.npy`. [Example capabilities](../examples/README.md#application-capabilities) |
| Change how a Geant4 detector is translated | [`src/api`](../src/api) coordinates setup. [`U4`](../u4/U4Tree.h) translates the world and its optical properties. [`CSGFoundry`](../CSG/CSGFoundry.h) in the `CSG` library holds the converted detector. |
| Inspect event data or change GPU physics | [`SysRap`](../sysrap) holds host event arrays (`SEvt`) and shared geometry and physics data (`SSim`). [`QUDARap`](../qudarap) manages GPU event buffers (`QEvt`), simulation launches ([`QSim`](../qudarap/QSim.hh)), and [device-side optical physics](../qudarap/qsim.h). |
| Change how OptiX finds a boundary | [`CSGOptiX`](../CSGOptiX/CSGOptiX.h) builds the acceleration structures and connects shapes to GPU programs through the shader binding table. The [device programs](../CSGOptiX/CSGOptiX.cu) test CSG intersections, return the closest boundary or a miss, and call the transport physics. CMake compiles them to PTX for OptiX to load at runtime. |
| Render a triangle mesh | [`SOPTIX`](../sysrap/SOPTIX.h) renders the mesh groups in a scene using the camera and projection from [`SGLM`](../sysrap/SGLM.h). |
| Compare results or investigate a regression | [`optiphy/ana`](../optiphy/ana) has Python readers and comparison tools. [`tests/`](../tests) contains GDML fixtures and end-to-end tests for serial, multithreaded, and multi-GPU runs. |
