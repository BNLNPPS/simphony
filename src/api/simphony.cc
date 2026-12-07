#include "simphony.h"

#include <atomic>
#include <cudaTypedefs.h>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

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

// Geometry-only clients can run without an installed NVIDIA driver. Resolve
// the worker's driver functions only on first attachment, using the same
// published three-argument cuCtxCreate_v2 ABI across CUDA toolkit versions.
template <typename Function>
Function driver_function(void* library, const char* name)
{
    void* address = dlsym(library, name);
    if (!address)
        throw std::runtime_error(dlerror());
    return reinterpret_cast<Function>(address);
}

struct CudaDriver
{
    struct Close
    {
        void operator()(void* library) const
        {
            dlclose(library);
        }
    };

    CudaDriver()
    {
        if (!library)
            throw std::runtime_error(dlerror());
        init = driver_function<decltype(init)>(library.get(), "cuInit");
        device_get = driver_function<decltype(device_get)>(library.get(), "cuDeviceGet");
        context_create = driver_function<decltype(context_create)>(library.get(), "cuCtxCreate_v2");
        context_destroy = driver_function<decltype(context_destroy)>(library.get(), "cuCtxDestroy_v2");
        context_current = driver_function<decltype(context_current)>(library.get(), "cuCtxGetCurrent");
        context_push = driver_function<decltype(context_push)>(library.get(), "cuCtxPushCurrent_v2");
        context_pop = driver_function<decltype(context_pop)>(library.get(), "cuCtxPopCurrent_v2");
        error_string = driver_function<decltype(error_string)>(library.get(), "cuGetErrorString");
    }

    std::unique_ptr<void, Close> library{dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL)};
    PFN_cuInit_v2000             init;
    PFN_cuDeviceGet_v2000        device_get;
    PFN_cuCtxCreate_v3020        context_create;
    PFN_cuCtxDestroy_v4000       context_destroy;
    PFN_cuCtxGetCurrent_v4000    context_current;
    PFN_cuCtxPushCurrent_v4000   context_push;
    PFN_cuCtxPopCurrent_v4000    context_pop;
    PFN_cuGetErrorString_v6000   error_string;
};

const CudaDriver& driver()
{
    static const CudaDriver instance;
    return instance;
}

void check_cuda(CUresult result, const char* operation)
{
    if (result == CUDA_SUCCESS)
        return;
    const char* detail = nullptr;
    driver().error_string(result, &detail);
    throw std::runtime_error(std::string(operation) + ": " + (detail ? detail : "CUDA driver error"));
}

// cuCtxCreate makes the private context current. An embedding application can
// subsequently bind another context, even on the same device.
template <typename Operation>
void in_transport_context(Operation operation)
{
    if (!SGpuWorkerLocal::active)
        return operation();
    CUcontext current = nullptr;
    check_cuda(driver().context_current(&current), "cuCtxGetCurrent");
    if (current == worker.context)
        return operation();

    check_cuda(driver().context_push(worker.context), "activate GPU worker context");
    CUcontext popped = nullptr;
    try
    {
        operation();
    }
    catch (...)
    {
        const CUresult result = driver().context_pop(&popped);
        if (result != CUDA_SUCCESS)
            LOG(error) << "cuCtxPopCurrent failed: " << result;
        throw;
    }
    check_cuda(driver().context_pop(&popped), "cuCtxPopCurrent");
}

// Destroying the current context also pops it, restoring the previous one.
CUresult release_worker(Runtime& state)
{
    delete worker.backend;
    worker.backend = nullptr;
    QSim::ReleaseWorkerComponents();
    delete SEvt::Get_EGPU();
    SEvt::Set(SEvt::EGPU, nullptr);
    const CUresult result = driver().context_destroy(worker.context);
    state.worker_devices.erase(worker.ordinal);
    worker.context = nullptr;
    worker.ordinal = -1;
    worker.pending_event.reset();
    SGpuWorkerLocal::active = false;
    return result;
}

CUresult release_current_worker()
{
    if (!SGpuWorkerLocal::active)
        return CUDA_SUCCESS;
    Runtime&        state = runtime();
    std::lock_guard lock(state.mutex);
    // cuCtxDestroy pops only the top frame. Remove every reference to the
    // worker before destruction, including a worker buried under caller frames.
    const CUcontext        target = worker.context;
    std::vector<CUcontext> frames;
    CUcontext              current = nullptr;
    CUresult               result;
    while ((result = driver().context_current(&current)) == CUDA_SUCCESS && current)
    {
        try
        {
            frames.push_back(current);
        }
        catch (const std::bad_alloc&)
        {
            result = CUDA_ERROR_OUT_OF_MEMORY;
            break;
        }
        result = driver().context_pop(&current);
        if (result != CUDA_SUCCESS)
        {
            frames.pop_back();
            break;
        }
    }
    if (result == CUDA_SUCCESS)
        result = driver().context_push(target);
    if (result == CUDA_SUCCESS)
        result = release_worker(state);

    // Restore all popped frames if teardown never started. After teardown
    // restore just the caller's frames, in their original order.
    for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame)
    {
        if (*frame == target && !SGpuWorkerLocal::active)
            continue;
        const CUresult restored = driver().context_push(*frame);
        if (result == CUDA_SUCCESS)
            result = restored;
    }
    return result;
}

struct WorkerCleanup
{
    ~WorkerCleanup()
    {
        const CUresult result = release_current_worker();
        if (result != CUDA_SUCCESS)
            LOG(error) << "GPU worker cleanup failed: " << result;
    }
};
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
    check_cuda(driver().init(0), "cuInit");
    check_cuda(driver().device_get(&device, cuda_ordinal), "cuDeviceGet");
    state.worker_devices.insert(cuda_ordinal);
    try
    {
        check_cuda(driver().context_create(&worker.context, 0, device), "cuCtxCreate");
        worker.ordinal = cuda_ordinal;
        SGpuWorkerLocal::active = true;
        SEvt::ResetWorkerRunState();
        worker.backend = CSGOptiX::Create(state.foundry);
        if (!worker.backend)
            throw std::runtime_error("GPU worker backend creation failed");

        // Register after backend construction so cleanup runs before the
        // thread-local component registry and allocation tracker are destroyed.
        static thread_local WorkerCleanup cleanup;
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
    check_cuda(release_current_worker(), "release GPU worker context");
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

    in_transport_context([&] {
        state.backend->simulate(event_id, reset_after);
        if (!reset_after)
            state.pending_event = event_id;
    });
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

    in_transport_context([&] {
        state.backend->reset(event_id);
        state.pending_event.reset();
    });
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
