#include <cuda_runtime_api.h>
#include <dlfcn.h>
#include <iostream>
#include <memory>
#include <set>
#include <utility>

#include "NP.hh"
#include "QEvt.hh"
#include "QUDA_CHECK.h"
#include "SEventConfig.hh"
#include "sphoton.h"
#include "sphotonlite.h"
#include "srec.h"

#include "sevent.h" // Requires the photon and record types above.

namespace
{
bool fail_sync;
bool fail_destroy;
enum class MergeFault
{
    None,
    Sync,
    Allocate,
    Copy,
    Download
};
MergeFault         merge_fault = MergeFault::None;
size_t             sync_calls, alloc_calls, copy_calls;
size_t             fail_call;
std::set<void*>    allocated;
bool               observe_merge;
cudaEvent_t        completion;
bool               destroyed;
thread_local void* downloaded_hits;
thread_local bool  hits_freed;
} // namespace

extern "C" cudaError_t CUDARTAPI cudaMemcpyAsync(void* dst, const void* src, size_t size, cudaMemcpyKind kind, cudaStream_t stream)
{
    const auto copy = reinterpret_cast<decltype(&cudaMemcpyAsync)>(dlsym(RTLD_NEXT, "cudaMemcpyAsync"));
    if (observe_merge && kind == cudaMemcpyDeviceToDevice && ++copy_calls == fail_call && merge_fault == MergeFault::Copy)
        return cudaErrorUnknown;
    if (kind == cudaMemcpyDeviceToHost)
    {
        downloaded_hits = dst;
        if (merge_fault == MergeFault::Download && size == 4 * sizeof(sphoton))
            return cudaErrorUnknown;
    }
    return copy(dst, src, size, kind, stream);
}

// Observe destruction of the NP payload passed to the actual download.
void operator delete(void* ptr) noexcept
{
    if (ptr && ptr == downloaded_hits)
    {
        hits_freed = true;
        downloaded_hits = nullptr;
    }
    // Forward to the allocator used by the C++ library.
    static const auto deallocate = reinterpret_cast<void (*)(void*)>(dlsym(RTLD_NEXT, "_ZdlPv"));
    deallocate(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    ::operator delete(ptr);
}

// Deliver a deferred error after the actual CUDA operation has completed.
extern "C" cudaError_t CUDARTAPI cudaEventSynchronize(cudaEvent_t event)
{
    const auto sync = reinterpret_cast<decltype(&cudaEventSynchronize)>(dlsym(RTLD_NEXT, "cudaEventSynchronize"));
    completion = event;
    const auto status = sync(event);
    return fail_sync && status == cudaSuccess ? cudaErrorUnknown : status;
}

extern "C" cudaError_t CUDARTAPI cudaEventDestroy(cudaEvent_t event)
{
    const auto destroy = reinterpret_cast<decltype(&cudaEventDestroy)>(dlsym(RTLD_NEXT, "cudaEventDestroy"));
    const auto status = destroy(event);
    if (event == completion && status == cudaSuccess)
    {
        destroyed = true;
        if (fail_destroy)
            return cudaErrorUnknown;
    }
    return status;
}

extern "C" cudaError_t CUDARTAPI cudaMallocAsync(void** ptr, size_t size, cudaStream_t stream)
{
    if (observe_merge && ++alloc_calls == fail_call && merge_fault == MergeFault::Allocate)
        return cudaErrorMemoryAllocation;
    const auto allocate = reinterpret_cast<decltype(&cudaMallocAsync)>(dlsym(RTLD_NEXT, "cudaMallocAsync"));
    const auto status = allocate(ptr, size, stream);
    if (observe_merge && status == cudaSuccess)
        allocated.insert(*ptr);
    return status;
}

extern "C" cudaError_t CUDARTAPI cudaFreeAsync(void* ptr, cudaStream_t stream)
{
    const auto release = reinterpret_cast<decltype(&cudaFreeAsync)>(dlsym(RTLD_NEXT, "cudaFreeAsync"));
    const auto status = release(ptr, stream);
    if (observe_merge && status == cudaSuccess)
        allocated.erase(ptr);
    return status;
}

extern "C" cudaError_t CUDARTAPI cudaStreamSynchronize(cudaStream_t stream)
{
    const auto sync = reinterpret_cast<decltype(&cudaStreamSynchronize)>(dlsym(RTLD_NEXT, "cudaStreamSynchronize"));
    const auto status = sync(stream);
    if (observe_merge && ++sync_calls == fail_call && merge_fault == MergeFault::Sync && status == cudaSuccess)
        return cudaErrorUnknown;
    return status;
}

int main()
{
    QUDA_CHECK(cudaSetDevice(0));
    const std::unique_ptr<NP> input(sphoton::zeros(4));
    for (bool sync_error : {true, false})
    {
        fail_sync = sync_error;
        fail_destroy = !sync_error;
        completion = nullptr;
        destroyed = false;
        hits_freed = false;
        try
        {
            const std::unique_ptr<NP> result(QEvt::FinalMerge<sphoton>(input.get(), nullptr));
        }
        catch (const QUDA_Exception&)
        {
            if (destroyed && hits_freed)
                continue;
        }
        std::cerr << "Expected a merge error to release the hits and completion event\n";
        return 1;
    }
    fail_sync = fail_destroy = false;
    SEventConfig::SetMergeWindow(1.f);
    for (int i = 0; i < 4; ++i)
    {
        auto& photon = reinterpret_cast<sphoton*>(input->bytes())[i];
        photon.set_identity(i);
        photon.set_hitcount(1);
        photon.set_flagmask(SEventConfig::HitMask());
    }

    // Discover the final call of each kind so earlier Thrust operations complete normally.
    observe_merge = true;
    const std::unique_ptr<NP> control(QEvt::FinalMerge<sphoton>(input.get(), nullptr));
    const size_t              final_sync = sync_calls, final_alloc = alloc_calls, final_copy = copy_calls;
    if (control->num_items() != 4 || !allocated.empty() || !final_sync || !final_alloc || !final_copy)
        return 1;
    for (const auto& [fault, call] : {std::pair{MergeFault::Sync, final_sync},
                                      std::pair{MergeFault::Allocate, final_alloc},
                                      std::pair{MergeFault::Copy, final_copy}})
    {
        merge_fault = fault;
        fail_call = call;
        sync_calls = alloc_calls = copy_calls = 0;
        try
        {
            const std::unique_ptr<NP> result(QEvt::FinalMerge<sphoton>(input.get(), nullptr));
        }
        catch (const std::exception&)
        {
            if (allocated.empty())
                continue;
        }
        std::cerr << "Expected the failed merge to throw and release every device allocation\n";
        return 1;
    }
    // A failed per-launch download must clear the event's previous count and free its selected hits.
    SEventConfig::SetMergeWindow(0.f);
    sevent event{};
    event.num_photon = 4;
    event.num_hitmerged = 97;
    QUDA_CHECK(cudaMalloc(reinterpret_cast<void**>(&event.photon), 4 * sizeof(sphoton)));
    const std::unique_ptr<sphoton, decltype(&cudaFree)> source(event.photon, cudaFree);
    QUDA_CHECK(cudaMemcpy(event.photon, input->bytes(), 4 * sizeof(sphoton), cudaMemcpyHostToDevice));
    merge_fault = MergeFault::Download;
    hits_freed = false;
    try
    {
        const std::unique_ptr<NP> result(QEvt::PerLaunchMerge<sphoton>(&event, nullptr));
    }
    catch (const QUDA_Exception&)
    {
        if (!event.hitmerged && !event.num_hitmerged && hits_freed && allocated.empty())
            return 0;
    }
    std::cerr << "Expected a failed per-launch download to clear the event and release its hits\n";
    return 1;
}
