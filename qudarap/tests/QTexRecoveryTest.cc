#include <cuda_runtime.h>
#include <iostream>
#include <stdexcept>
#include <string>

#include "NP.hh"
#include "QBnd.hh"
#include "QTex.hh"
#include "QU.hh"
#include "QUDA_CHECK.h"
#include "squad.h"

void reject_empty_boundary_texture()
{
    // QBnd owns the narrowed copy and its SBnd before CUDA rejects the zero width.
    NP input("<f8", std::vector<NP::INT>{1, 4, 2, 0, 4});
    input.names = {"Water///LS"};
    try
    {
        QBnd boundary(&input);
        throw std::runtime_error("boundary construction accepted a zero-width texture");
    }
    catch (const QUDA_Exception& error)
    {
        if (std::string(error.what()).find("cudaMallocArray") == std::string::npos)
            throw;
    }
    if (QBnd::Get())
        throw std::runtime_error("failed boundary was registered");
}

void reject_failed_upload()
{
    try
    {
        QU::UploadArray<float>(nullptr, 1, "failed transfer");
        throw std::runtime_error("device upload accepted a null source");
    }
    catch (const QUDA_Exception& error)
    {
        if (std::string(error.what()).find("cudaMemcpy") == std::string::npos)
            throw;
    }
}

int main()
{
    try
    {
        reject_empty_boundary_texture();
        reject_failed_upload();
        QUDA_SYNC_CHECK();
        try
        {
            // Allocate a one-texel array, then fail its host-to-device copy.
            QTex<float> invalid(1, 1, nullptr, 'P', false, nullptr);
            throw std::runtime_error("texture construction accepted a null source");
        }
        catch (const QUDA_Exception& error)
        {
            if (std::string(error.what()).find("cudaMemcpy2DToArray") == std::string::npos)
                throw;
        }

        const float      value = 3.5f;
        QTex<float>      texture(1, 1, &value, 'P', false, nullptr);
        cudaResourceDesc resource{};
        QUDA_CHECK(cudaGetTextureObjectResourceDesc(&resource, texture.texObj));
        float result = 0.f;
        QUDA_CHECK(cudaMemcpy2DFromArray(&result, sizeof(result), resource.res.array.array, 0, 0, sizeof(result), 1, cudaMemcpyDeviceToHost));
        QUDA_SYNC_CHECK();
        if (result != value)
            throw std::runtime_error("the next texture contained the wrong texel");

        texture.uploadMeta();
        const quad4* published = texture.d_meta;
        texture.setHDFactor(7);
        texture.uploadMeta();
        quad4 metadata{};
        QUDA_CHECK(cudaMemcpy(&metadata, published, sizeof(metadata), cudaMemcpyDeviceToHost));
        if (metadata.q0.u.w != 7)
            throw std::runtime_error("published texture metadata was stale after its second upload");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
