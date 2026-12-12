/**
SPM.cu
=======


SPM::merge_partial_select_async
    Uses merge_partial_select and non-blockingly returns SPM_future<T>

SPM::merge_partial_select
    Flagmask select hits from input photons and merge the hits by (id,timebucket)
    with incremented counts. Obviously this requires the photons and hits to
    simultaneously fit into VRAM.

SPM::copy_device_to_host_async

SPM::free

SPM::free_async



Background on async CUDA
--------------------------

"Safe, Seamless, And Scalable Integration Of Asynchronous GPU Streams In PETSc"
    https://arxiv.org/pdf/2306.17801

"CUDA C/C++ Streams and Concurrency, Steve Rennich, NVIDIA"
    https://developer.download.nvidia.com/CUDA/training/StreamsAndConcurrencyWebinar.pdf


par_nosync is quite recent (Feb 9, 2022)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

https://github.com/NVIDIA/thrust/blob/main/examples/cuda/explicit_cuda_stream.cu
    par_nosync does not stop sync when that is needed for correctness,
    ie to return num_selected to the host.

https://github.com/NVIDIA/thrust/issues/1515
https://github.com/petsc/petsc/commit/0fa675732414ab06118e41f905207ba3ccea9c4e


https://github.com/NVIDIA/thrust/discussions/1616
    Feb 9, 2022
    Thrust 1.16.0 provides a new “nosync” hint



**/

#include "CUDA_CHECK.h"
#include "SPM.hh"
#include <cassert>
#include <fstream>
#include <iostream>
#include <thrust/copy.h>
#include <thrust/count.h>
#include <thrust/device_ptr.h>
#include <thrust/execution_policy.h>
#include <thrust/merge.h>
#include <thrust/reduce.h>
#include <thrust/sort.h>
#include <vector>

using namespace thrust::placeholders;

namespace
{
// Keep scratch allocations alive until their last use on this stream, including
// when a Thrust operation throws. Only a successful merge transfers ownership.
template <typename T>
struct MergeBuffer
{
    explicit MergeBuffer(cudaStream_t stream) :
        stream(stream)
    {
    }
    MergeBuffer(const MergeBuffer&) = delete;
    MergeBuffer& operator=(const MergeBuffer&) = delete;

    ~MergeBuffer()
    {
        if (ptr)
            CUDA_CHECK_NOEXCEPT(cudaFreeAsync(ptr, stream));
    }

    void allocate(size_t count)
    {
        CUDA_CHECK(cudaMallocAsync(&ptr, count * sizeof(T), stream));
    }

    void reset()
    {
        if (ptr)
            CUDA_CHECK(cudaFreeAsync(ptr, stream));
        ptr = nullptr;
    }

    T* release()
    {
        T* result = ptr;
        ptr = nullptr;
        return result;
    }

    cudaStream_t stream;
    T*           ptr = nullptr;
};
} // namespace

template<typename T>
SPM_future<T> SPM::merge_partial_select_async(
    const T*          d_in,
    size_t            num_in,
    unsigned select_flagmask,
    float        time_window,
    cudaStream_t      stream )
{
    SPM_future<T> result  ;

    if (num_in == 0 )
    {
        result.count = 0;
        result.ptr   = nullptr;
    }
    else
    {
        merge_partial_select<T>(
                d_in,
                num_in,
                &result.ptr,
                &result.count,
                select_flagmask,
                time_window,
                stream );
    }

    cudaEventCreateWithFlags(&result.ready, cudaEventDisableTiming);
    cudaEventRecord(result.ready, stream);
    // Record event immediately after last operation

    return result ;
}


template SPM_future<sphotonlite> SPM::merge_partial_select_async( const sphotonlite* d_in, size_t num_in, unsigned select_flagmask, float time_window, cudaStream_t stream );
template SPM_future<sphoton>     SPM::merge_partial_select_async( const sphoton*     d_in, size_t num_in, unsigned select_flagmask, float time_window, cudaStream_t stream );


/**
SPM::merge_partial_select
-------------------------

Flagmask select hits from input photons and merge the hits by (id,timebucket)
with incremented counts. Obviously this requires the photons and hits to
simultaneously fit into VRAM.

0. apply selection using count_if, allocate, copy_if
1. special case time_window:0.f to just return selected without merging
2. allocate `(uint64_t*)d_keys`
3. populate d_keys using T::key_functor and d_selected using copy_n
4. sort_by_key arranging d_selected hits with same (id, timebucket) together
5. allocate d_out_key d_out_val with space for num_in [HMM, COULD DOUBLE PASS TO REDUCE MEMORY PERHAPS?]
6. reduce_by_key merging contiguous equal (id,timebucket) hits
7. get number of merged hits
8. allocate d_final to fit merged hits, d2d copy d_final from d_out_val
9. free temporary buffers
10. set d_out and num_out

final merge special case
~~~~~~~~~~~~~~~~~~~~~~~~~~

With the final merge of the concatenated per-launch select+merge results
the selection has been done already and hence does not need to be repeated.
As d_selected is then the same as d_in the free is skipped as d_in belongs
to the caller.

**/

template<typename T> void SPM::merge_partial_select(
    const T*          d_in,
    size_t            num_in,
    T**               d_out,
    size_t*          num_out,
    unsigned select_flagmask,
    float        time_window,
    cudaStream_t      stream )
{
    using select_pred   = typename T::select_pred;
    using reduce_op     = typename T::reduce_op;
    using key_functor   = typename T::key_functor;

    printf("[SPM::merge_partial_select num_in %zu select_flagmask %#x time_window %7.3f \n", num_in, select_flagmask, time_window);

    *d_out = nullptr;
    if (num_out)
        *num_out = 0;
    if (!num_in)
        return;

    auto policy = thrust::cuda::par_nosync.on(stream);
    auto in = thrust::device_ptr<const T>(d_in);

    // Final merging borrows the already-selected input and sorts it in place.
    const bool     apply_selection = select_flagmask != ALREADY_HITMASK_SELECTED;
    MergeBuffer<T> selection(stream);
    T*             selected = const_cast<T*>(d_in);
    size_t         num_selected = num_in;
    if (apply_selection)
    {
        select_pred selector{select_flagmask};
        num_selected = thrust::count_if(policy, in, in + num_in, selector);
        if (!num_selected)
            return;
        selection.allocate(num_selected);
        selected = selection.ptr;
        thrust::copy_if(policy, in, in + num_in, thrust::device_ptr<T>(selected), selector);
    }

    if (time_window == NOMERGE_TIME_WINDOW)
    {
        *d_out = apply_selection ? selection.release() : selected;
        if (num_out)
            *num_out = num_selected;
        return;
    }

    MergeBuffer<uint64_t> keys(stream);
    keys.allocate(num_selected);
    auto keys_begin = thrust::device_ptr<uint64_t>(keys.ptr);
    auto values_begin = thrust::device_ptr<T>(selected);
    auto keys_it = thrust::make_transform_iterator(values_begin, key_functor{time_window});
    thrust::copy(policy, keys_it, keys_it + num_selected, keys_begin);
    thrust::sort_by_key(policy, keys_begin, keys_begin + num_selected, values_begin);

    MergeBuffer<uint64_t> out_keys(stream);
    MergeBuffer<T>        out_values(stream);
    out_keys.allocate(num_selected);
    out_values.allocate(num_selected);
    auto out_keys_begin = thrust::device_ptr<uint64_t>(out_keys.ptr);
    auto ends = thrust::reduce_by_key(policy, keys_begin, keys_begin + num_selected, values_begin,
                                      out_keys_begin, thrust::device_ptr<T>(out_values.ptr),
                                      thrust::equal_to<uint64_t>{}, reduce_op{});
    keys.reset();
    selection.reset();
    CUDA_CHECK(cudaStreamSynchronize(stream));
    const size_t merged = ends.first - out_keys_begin;
    out_keys.reset();

    MergeBuffer<T> final_hits(stream);
    if (merged)
    {
        final_hits.allocate(merged);
        CUDA_CHECK(cudaMemcpyAsync(final_hits.ptr, out_values.ptr, merged * sizeof(T), cudaMemcpyDeviceToDevice, stream));
    }
    out_values.reset();
    *d_out = final_hits.release();
    if (num_out)
        *num_out = merged;

    float select_frac = float(num_selected)/float(num_in);
    float merge_frac = float(merged)/float(num_selected) ;
    printf("]SPM::merge_partial_select select_flagmask %#x time_window %7.3f in %zu selected %zu merged %zu selected/in %7.3f merged/selected %7.3f \n",
                select_flagmask, time_window, num_in, num_selected, merged, select_frac, merge_frac );

}
// sed -n '/^template<typename T> void SPM::merge_partial_select/,/^}/p' ~/o/sysrap/SPM.cu | pbcopy

template void SPM::merge_partial_select<sphotonlite>( const sphotonlite* d_in, size_t num_in, sphotonlite** d_out, size_t* num_out, unsigned select_flagmask, float time_window, cudaStream_t stream );
template void SPM::merge_partial_select<sphoton>(     const sphoton*     d_in, size_t num_in, sphoton**     d_out, size_t* num_out, unsigned select_flagmask, float time_window, cudaStream_t stream );


template<typename T>
int SPM::copy_device_to_host_async( T* h, T* d,  size_t num_items, cudaStream_t stream )
{
    if( d == nullptr ) std::cerr
        << "SPM::copy_device_to_host_async"
        << " ERROR : device pointer is null "
        << std::endl
        ;

    if( d == nullptr ) return 1 ;

    size_t size = num_items*sizeof(T) ;

    cudaMemcpyAsync(h, d, size, cudaMemcpyDeviceToHost, stream);

    return 0 ;
}

template int SPM::copy_device_to_host_async<sphotonlite>( sphotonlite* h, sphotonlite* d,  size_t num_items, cudaStream_t stream );
template int SPM::copy_device_to_host_async<sphoton>(     sphoton* h,     sphoton* d,      size_t num_items, cudaStream_t stream );


void SPM::free( void* d_ptr )   // static
{
    cudaFree(d_ptr);
}

void SPM::free_async(void* d_ptr, cudaStream_t stream)  // static
{
    if (d_ptr) cudaFreeAsync(d_ptr, stream);
}

