#include <cstring>
#include <cuda_runtime.h>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>

#include "NPFold.h"
#include "QBnd.hh"
#include "QOptical.hh"
#include "QPMT.hh"
#include "QTex.hh"
#include "QU.hh"
#include "QUDA_CHECK.h"
#include "QWls.hh"
#include "squad.h"

void check_boundary_snapshot()
{
    NP       optical("<u4", std::vector<NP::INT>{4, 4});
    QOptical uploaded(&optical);
    NP       input("<f4", std::vector<NP::INT>{1, 4, 2, 2, 4});
    input.names = {"Water///LS"};
    input.set_meta<float>("domain_high", 1.f);
    input.set_meta<float>("domain_step", 1.f);
    input.set_meta<float>("domain_range", 1.f);
    std::unique_ptr<NPFold> snapshot;
    {
        QBnd boundary(&input);
        snapshot.reset(boundary.serialize());
        if (snapshot->get("src") == boundary.src)
            throw std::runtime_error("serialized boundary shares the live source array");
    }
    if (snapshot->get("src")->shape != input.shape || snapshot->get("dst")->shape != input.shape)
        throw std::runtime_error("serialized boundary did not survive destruction");
    snapshot->clear();
}

void check_pmt_snapshot()
{
    NPFold input;
    input.add("rindex", NP::Make<float>(3, 4, 2, 2, 2));
    input.add("thickness", NP::Make<float>(3, 4, 1));
    for (const char* key : {"qeshape", "cetheta", "cecosth", "s_qeshape"})
        input.add(key, NP::Make<float>(3, 2, 2));
    std::unique_ptr<NPFold> snapshot;
    {
        QPMT<float> pmt(&input);
        const auto  description = pmt.desc();
        if (description.find("lcqs -") == std::string::npos || description.find("s_qescale -") == std::string::npos)
            throw std::runtime_error("PMT description omitted absent optional arrays");
        snapshot.reset(pmt.serialize());
        if (snapshot->get("src_rindex") == input.get("rindex") || snapshot->get("rindex") == pmt.rindex ||
            snapshot->get("rindex_prop_a") == pmt.rindex_prop->a)
            throw std::runtime_error("serialized PMT shares a live property array");
    }
    input.clear();
    if (!snapshot->get("src_rindex")->has_shape(3, 4, 2, 2, 2) || snapshot->get("lcqs") || snapshot->get("s_qescale"))
        throw std::runtime_error("serialized PMT did not preserve its source and optional arrays");
    snapshot->clear();
}

void reject_incomplete_wls_material_map()
{
    NP   icdf("<f8", std::vector<NP::INT>{3, 4096, 1});
    NP   material_map("<i4", std::vector<NP::INT>{1});
    NP   time_constants("<f4", std::vector<NP::INT>{1});
    QWls active(&icdf, &material_map, &time_constants, 20);
    // Keep the material map's shape but omit its payload, as in a metadata-only NP.
    decltype(material_map.data){}.swap(material_map.data);
    // Failed construction must be safe even when the storage was previously used.
    alignas(QWls) unsigned char storage[sizeof(QWls)];
    std::memset(storage, 0xa5, sizeof(storage));
    try
    {
        auto* rejected = new (storage) QWls(&icdf, &material_map, &time_constants, 20);
        std::destroy_at(rejected);
        throw std::runtime_error("WLS accepted a material map without a payload");
    }
    catch (const QUDA_Exception& error)
    {
        if (std::string(error.what()).find("cudaMemcpy") == std::string::npos)
            throw;
    }
    if (QWls::Get() != &active)
        throw std::runtime_error("failed WLS upload displaced the live component");
    QUDA_SYNC_CHECK();
    material_map.data.resize(sizeof(int));
    QWls retry(&icdf, &material_map, &time_constants, 20);
    if (QWls::Get() != &retry)
        throw std::runtime_error("valid WLS retry was not published");
}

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
        check_pmt_snapshot();
        check_boundary_snapshot();
        reject_incomplete_wls_material_map();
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
