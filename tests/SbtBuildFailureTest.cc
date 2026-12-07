#include <array>
#include <iostream>

#include <cuda_runtime.h>
#include <optix_stubs.h>

#include "Ctx.h"
#include "G4GDMLParser.hh"
#include "OPTIX_CHECK.h"
#include "Params.h"
#include "SEventConfig.hh"
#include "simphony.h"

// OptiX 8.0 exports the function table under a fixed name.
#ifndef OPTIX_FUNCTION_TABLE_SYMBOL
#define OPTIX_FUNCTION_TABLE_SYMBOL g_optixFunctionTable
#endif

int main(int argc, char** argv)
{
    if (argc != 2 && argc != 3)
        return 1;
    int        count = 0;
    const auto status = cudaGetDeviceCount(&count);
    if (status == cudaErrorNoDevice || status == cudaErrorInsufficientDriver || (status == cudaSuccess && !count))
        return 77;
    if (status != cudaSuccess)
        return 1;

    // Keep the caller's CUDA context alive so its allocator can report which buffers survived the failure.
    Ctx                               context;
    auto&                             build = OPTIX_FUNCTION_TABLE_SYMBOL.optixAccelBuild;
    auto&                             compact = OPTIX_FUNCTION_TABLE_SYMBOL.optixAccelCompact;
    static const auto                 real_build = build;
    static const auto                 real_compact = compact;
    static std::array<CUdeviceptr, 7> buffers{};
    // Simulate a newer owner publishing its allocation before the failed backend unwinds.
    static Params* replacement = nullptr;
    if (argc == 3 && cudaMalloc(&replacement, sizeof(Params)) != cudaSuccess)
        return 1;
    build = [](auto ctx, auto stream, auto options, auto inputs, auto n, auto scratch, auto scratch_size,
               auto output, auto output_size, auto handle, auto props, auto num_props) {
        if (inputs[0].type == OPTIX_BUILD_INPUT_TYPE_INSTANCES)
        {
            buffers[0] = inputs[0].instanceArray.instances;
            buffers[1] = scratch;
            buffers[2] = output;
            buffers[4] = reinterpret_cast<CUdeviceptr>(Params::d_param);
            if (replacement)
                Params::d_param = replacement;
            return OPTIX_ERROR_INVALID_VALUE;
        }
        if (inputs[0].type == OPTIX_BUILD_INPUT_TYPE_TRIANGLES)
        {
            buffers[5] = inputs[0].triangleArray.vertexBuffers[0];
            buffers[6] = inputs[0].triangleArray.indexBuffer;
        }
        buffers[3] = output; // The most recent completed GAS still belongs to the failed backend.
        return real_build(ctx, stream, options, inputs, n, scratch, scratch_size, output, output_size, handle, props, num_props);
    };
    compact = [](auto ctx, auto stream, auto input, auto output, auto bytes, auto handle) {
        buffers[3] = output;
        return real_compact(ctx, stream, input, output, bytes, handle);
    };
    SEventConfig::SetMaxSlot(64);
    SEventConfig::SetMaxPhoton(64);
    G4GDMLParser parser;
    parser.Read(argv[1], false);
    try
    {
        simphony::initialize(parser.GetWorldVolume());
        return 1;
    }
    catch (const OPTIX_Exception&)
    {
        build = real_build;
        compact = real_compact;
    }
    for (auto buffer : buffers)
    {
        cudaPointerAttributes attributes{};
        if (!buffer || cudaPointerGetAttributes(&attributes, reinterpret_cast<void*>(buffer)) != cudaSuccess ||
            attributes.type == cudaMemoryTypeDevice)
        {
            std::cerr << "Failed OptiX build retained CUDA allocation " << buffer << '\n';
            return 1;
        }
    }
    if (Params::d_param != replacement)
    {
        std::cerr << "Failed backend left the wrong launch parameters registered\n";
        return 1;
    }
    return cudaFree(replacement) == cudaSuccess ? 0 : 1;
}
