#include <array>
#include <iostream>

#include <cuda.h>
#include <cuda_runtime.h>

#include "SCUDA_MeshGroup.h"

int main()
{
    int        count = 0;
    const auto status = cudaGetDeviceCount(&count);
    if (status == cudaErrorNoDevice || status == cudaErrorInsufficientDriver || (status == cudaSuccess && !count))
        return 77;
    if (status != cudaSuccess)
        return 1;

    NP         vertices("<f4", {3, 3});
    NP         normals("<f4", {3, 3});
    NP         indices("<i4", {1, 3});
    SMesh      mesh;
    SMeshGroup group;
    mesh.vtx = &vertices;
    mesh.nrm = &normals;
    mesh.tri = &indices;
    group.subs.push_back(&mesh);
    std::array<void*, 3> buffers;
    {
        SCUDA_MeshGroup uploaded(&group);
        buffers = {uploaded.vtx.data, uploaded.nrm.data, uploaded.idx.data};
    }
    for (void* buffer : buffers)
    {
        cudaPointerAttributes attributes{};
        if (!buffer || cudaPointerGetAttributes(&attributes, buffer) != cudaSuccess || attributes.type == cudaMemoryTypeDevice)
        {
            std::cerr << "Destroyed mesh group retained CUDA allocation " << buffer << '\n';
            return 1;
        }
    }
    return 0;
}
