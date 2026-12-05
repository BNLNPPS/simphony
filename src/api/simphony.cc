#include "simphony.h"

#include <atomic>
#include <cuda.h>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

#include "CSGFoundry.h"
#include "CSGOptiX.h"
#include "QSim.hh"
#include "SEventConfig.hh"
#include "SEvt.hh"
#include "SGpuWorkerLocal.hh"
#include "SLOG.hh"
#include "SSim.hh"
#include "U4GDML.h"
#include "U4Tree.h"

namespace
{
struct Transport
{
    std::mutex         mutex;
    CSGOptiX*          backend = nullptr;
    std::optional<int> pending_event;
};

struct Worker : Transport
{
    CUcontext context = nullptr;
    int       ordinal = -1;
};

thread_local Worker worker;

struct Runtime : Transport
{
    std::atomic<bool>         initialized{false};
    std::atomic<bool>         gpu_available{false};
    const G4VPhysicalVolume*  world = nullptr;
    simphony::GeometryOptions options;
    U4Tree*                   tree = nullptr;
    CSGFoundry*               foundry = nullptr;
    std::set<int>             worker_devices;
    bool                      initialization_failed = false;
};

Runtime& runtime()
{
    static Runtime instance;
    return instance;
}

bool same_options(
    const simphony::GeometryOptions& lhs,
    const simphony::GeometryOptions& rhs) noexcept
{
    return lhs.sensor_identifier == rhs.sensor_identifier && lhs.gpu == rhs.gpu;
}

void require_initialized(const Runtime& state)
{
    if (!state.initialized.load(std::memory_order_acquire))
        throw std::logic_error("simphony is not initialized");
}

Transport& event_transport()
{
    require_initialized(runtime());
    if (SGpuWorkerLocal::active)
        return worker;
    return runtime();
}

void require_gpu(const Transport& state)
{
    if (state.backend == nullptr)
        throw std::logic_error("simphony has no GPU backend");
}

void check_cuda(CUresult result, const char* operation)
{
    if (result == CUDA_SUCCESS)
        return;
    const char* detail = nullptr;
    cuGetErrorString(result, &detail);
    throw std::runtime_error(std::string(operation) + ": " + (detail ? detail : "CUDA driver error"));
}

// Called on the owning thread while its private CUDA context is current.
void release_worker(Runtime& state)
{
    delete worker.backend;
    worker.backend = nullptr;
    QSim::ReleaseWorkerComponents();
    delete SEvt::Get_EGPU();
    SEvt::Set(SEvt::EGPU, nullptr);
    const CUresult result = cuCtxDestroy(worker.context);
    state.worker_devices.erase(worker.ordinal);
    worker.context = nullptr;
    worker.ordinal = -1;
    worker.pending_event.reset();
    SGpuWorkerLocal::active = false;
    check_cuda(result, "cuCtxDestroy");
}
} // namespace

namespace simphony
{
void initialize(const G4VPhysicalVolume* world, const GeometryOptions& options)
{
    if (world == nullptr)
        throw std::invalid_argument("simphony::initialize requires a non-null Geant4 world");

    Runtime&        state = runtime();
    std::lock_guard lock(state.mutex);

    if (state.initialization_failed)
        throw std::logic_error("simphony initialization previously failed; restart the process before retrying");

    if (state.initialized.load(std::memory_order_acquire))
    {
        if (state.world == world && same_options(state.options, options))
            return;
        throw std::logic_error("simphony is already initialized with different geometry or options");
    }

    bool create_gpu = false;
    if (options.gpu != GpuRequirement::Disabled)
    {
        SEventConfig::Initialize();
        create_gpu = SEventConfig::HasDevice();
        if (options.gpu == GpuRequirement::Required && !create_gpu)
            throw std::runtime_error("simphony requires a CUDA-capable GPU, but none is available");
    }

    try
    {
        SSim* simulation = SSim::CreateOrReuse();
        if (simulation == nullptr)
            throw std::runtime_error("simphony failed to create its simulation state");

        U4Tree* tree = U4Tree::Create(
            simulation->get_tree(), world, options.sensor_identifier);
        if (tree == nullptr)
            throw std::runtime_error("simphony failed to translate the Geant4 geometry");

        simulation->initSceneFromTree();
        CSGFoundry* foundry = CSGFoundry::CreateFromSim();
        if (foundry == nullptr)
            throw std::runtime_error("simphony failed to create its CSG geometry");

        CSGOptiX* backend = create_gpu ? CSGOptiX::Create(foundry) : nullptr;
        if (create_gpu && backend == nullptr)
            throw std::runtime_error("simphony failed to create its GPU backend");

        state.world = world;
        state.options = options;
        state.tree = tree;
        state.foundry = foundry;
        state.backend = backend;
        state.gpu_available.store(backend != nullptr, std::memory_order_release);
        state.initialized.store(true, std::memory_order_release);
    }
    catch (...)
    {
        state.initialization_failed = true;
        throw;
    }
}

void initialize_gpu_worker(int cuda_ordinal)
{
    if (cuda_ordinal < 0)
        throw std::invalid_argument("CUDA device ordinal must be non-negative");
    Runtime&        state = runtime();
    std::lock_guard lock(state.mutex);
    require_initialized(state);
    if (state.options.gpu != GpuRequirement::Disabled)
        throw std::logic_error("GPU workers require geometry-only initialization");
    if (SGpuWorkerLocal::active || state.worker_devices.count(cuda_ordinal))
        throw std::logic_error("GPU worker thread or CUDA device already in use");

    CUdevice device;
    check_cuda(cuInit(0), "cuInit");
    check_cuda(cuDeviceGet(&device, cuda_ordinal), "cuDeviceGet");
    state.worker_devices.insert(cuda_ordinal);
    try
    {
#if CUDA_VERSION >= 13000
        check_cuda(cuCtxCreate(&worker.context, nullptr, 0, device), "cuCtxCreate");
#else
        check_cuda(cuCtxCreate(&worker.context, 0, device), "cuCtxCreate");
#endif
        worker.ordinal = cuda_ordinal;
        SGpuWorkerLocal::active = true;
        worker.backend = CSGOptiX::Create(state.foundry);
        if (!worker.backend)
            throw std::runtime_error("GPU worker backend creation failed");
    }
    catch (...)
    {
        if (SGpuWorkerLocal::active)
            release_worker(state);
        else
            state.worker_devices.erase(cuda_ordinal);
        throw;
    }
}

void shutdown_gpu_worker()
{
    if (!SGpuWorkerLocal::active)
        return;
    Runtime&        state = runtime();
    std::lock_guard lock(state.mutex);
    release_worker(state);
}

bool is_initialized() noexcept
{
    return runtime().initialized.load(std::memory_order_acquire);
}

bool has_gpu() noexcept
{
    return SGpuWorkerLocal::active || runtime().gpu_available.load(std::memory_order_acquire);
}

void simulate(int event_id, bool reset_after)
{
    if (event_id < 0)
        throw std::invalid_argument("simphony::simulate requires a non-negative event id");

    Transport&      state = event_transport();
    std::lock_guard lock(state.mutex);
    require_gpu(state);

    if (state.pending_event.has_value())
        throw std::logic_error("simphony has an event awaiting reset");

    state.backend->simulate(event_id, reset_after);
    if (!reset_after)
        state.pending_event = event_id;
}

void reset(int event_id)
{
    if (event_id < 0)
        throw std::invalid_argument("simphony::reset requires a non-negative event id");

    Transport&      state = event_transport();
    std::lock_guard lock(state.mutex);
    require_gpu(state);

    if (!state.pending_event.has_value())
        throw std::logic_error("simphony has no event awaiting reset");
    if (*state.pending_event != event_id)
        throw std::logic_error("simphony reset event id does not match the pending event");

    state.backend->reset(event_id);
    state.pending_event.reset();
}

void save_geometry(const std::filesystem::path& directory)
{
    if (directory.empty())
        throw std::invalid_argument("simphony::save_geometry requires a destination directory");

    Runtime&        state = runtime();
    std::lock_guard lock(state.mutex);
    require_initialized(state);

    const std::string base = directory.string();
    U4GDML::Write(state.world, base.c_str(), "origin.gdml");
    state.foundry->save(base.c_str());
}
} // namespace simphony
