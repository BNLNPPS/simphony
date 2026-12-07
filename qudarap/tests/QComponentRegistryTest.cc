#include <cuda_runtime.h>
#include <dlfcn.h>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include "NPFold.h"
#include "QBase.hh"
#include "QBnd.hh"
#include "QCerenkov.hh"
#include "QDebug.hh"
#include "QMultiFilm.hh"
#include "QOptical.hh"
#include "QPMT.hh"
#include "QProp.hh"
#include "QRng.hh"
#include "QScint.hh"
#include "QUDA_CHECK.h"
#include "QWls.hh"
#include "SGpuWorkerLocal.hh"

namespace
{
bool fail_pmt_descriptor;
}

extern "C" cudaError_t CUDARTAPI cudaMemcpy(void* dst, const void* src, size_t size, cudaMemcpyKind kind)
{
    // Only the final descriptor has this size in the PMT fixture.
    if (fail_pmt_descriptor && kind == cudaMemcpyHostToDevice && size == sizeof(qpmt<float>))
    {
        fail_pmt_descriptor = false;
        return cudaErrorInvalidValue;
    }
    static const auto copy = reinterpret_cast<decltype(&cudaMemcpy)>(dlsym(RTLD_NEXT, "cudaMemcpy"));
    return copy(dst, src, size, kind);
}

template <typename T, typename... Args>
void check_registry(const char* name, Args... args)
{
    auto first = std::make_unique<T>(args...);
    {
        T replacement(args...);
        first.reset();
        if (T::Get() != &replacement)
            throw std::runtime_error(std::string(name) + " lost the replacement registration");
    }
    if (T::Get())
        throw std::runtime_error(std::string(name) + " still points to a destroyed component");
}

void check_components()
{
    check_registry<QBase>("QBase");
    check_registry<QRng>("QRng");

    NP optical("<u4", {4, 4});
    check_registry<QOptical>("QOptical", &optical);
    QOptical uploaded(&optical);
    NP       input("<f4", {1, 4, 2, 2, 4});
    input.names = {"Water///LS"};
    input.set_meta<float>("domain_high", 1.f);
    input.set_meta<float>("domain_step", 1.f);
    input.set_meta<float>("domain_range", 1.f);
    check_registry<QBnd>("QBnd", &input);
    QBnd  boundary(&input);
    QBase base;
    check_registry<QDebug>("QDebug");
    check_registry<QCerenkov>("QCerenkov");

    NP icdf("<f4", {3, 4096, 1});
    NP material_map("<i4", {1});
    NP time_constants("<f4", {1});
    check_registry<QScint>("QScint", &icdf, 20);
    check_registry<QWls>("QWls", &icdf, &material_map, &time_constants, 20);

    NP lut("<f4", {3, 2, 128, 256, 4});
    lut.names = {"kPMT_NNVT", "kPMT_NNVT_HighQE", "kPMT_Hamamatsu"};
    check_registry<QMultiFilm>("QMultiFilm", &lut);

    NP property("<f4", {1, 2, 2});
    check_registry<QProp<float>>("QProp", &property);

    NPFold pmt;
    pmt.add("rindex", NP::Make<float>(3, 4, 2, 2, 2));
    pmt.add("thickness", NP::Make<float>(3, 4, 1));
    for (const char* key : {"qeshape", "cetheta", "cecosth", "s_qeshape"}) pmt.add(key, NP::Make<float>(3, 2, 2));
    check_registry<QPMT<float>>("QPMT", &pmt);
    QProp<float> active(&property);
    fail_pmt_descriptor = true;
    try
    {
        QPMT<float> rejected(&pmt);
        throw std::runtime_error("PMT accepted its rejected descriptor upload");
    }
    catch (const QUDA_Exception&)
    {
        if (fail_pmt_descriptor || QPMT<float>::Get() || QProp<float>::Get() != &active)
            throw std::runtime_error("failed PMT upload displaced a live property");
    }
    pmt.clear();
}

int main()
{
    try
    {
        check_components();
        NP           property("<f4", {1, 2, 2});
        QProp<float> process_property(&property);
        SGpuWorkerLocal::active = true;
        check_components();
        SGpuWorkerLocal::active = false;
        if (QProp<float>::Get() != &process_property)
            throw std::runtime_error("worker rollback displaced the process property");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
