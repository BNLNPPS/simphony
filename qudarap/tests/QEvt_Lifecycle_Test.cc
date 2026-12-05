#include <csignal>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include <cuda_runtime.h>

#include "NP.hh"
#include "OPTICKS_LOG.hh"
#include "QEvt.hh"
#include "QSim.hh"
#include "QUDA_CHECK.h"
#include "SEvent.hh"
#include "SEventConfig.hh"
#include "SEvt.hh"
#include "SGenstep.h"
#include "sphotonlite.h"
#include "ssys.h"

struct QEvt_Lifecycle_Test
{
    static int EventLoop();
};

static int CheckSlotCapacity()
{
    SEventConfig::SetMaxSlot(1000);
    SEventConfig::SetMaxGenstep(2);
    SEventConfig::SetNothing();
    SEvt* sev = SEvt::Create_EGPU();
    QSim* sim = QSim::Create();
    QEvt* event = sim->qev;
    SEventConfig::SetDeviceMaxSlot(2000);

    const std::unique_ptr<NP> oversized(SEvent::MakeCountGenstep({1500}, nullptr));
    sev->addGenstep(oversized.get());
    try
    {
        sim->simulate(1, false);
        throw std::runtime_error("Simulation accepted a 1500-photon genstep into a 1000-slot event");
    }
    catch (const std::length_error&)
    {
        if (sev->haveGenstepVec() || event->upload_count != 0)
            throw std::runtime_error("Rejected simulation retained gensteps or uploaded data");
    }

    const std::unique_ptr<NP> fitting(SEvent::MakeCountGenstep({1000, 200, 150, 150}, nullptr));
    sev->addGenstep(fitting.get());
    sim->simulate(2, false);
    if (event->upload_count != 3 || event->getNumPhoton() != 150)
        throw std::runtime_error("Simulation failed to respect the captured slot and genstep capacities");

    const NP* accepted = event->getGenstep();
    try
    {
        event->setGenstepUpload_NP(oversized.get());
        throw std::runtime_error("Upload accepted 1500 photons into a 1000-slot event");
    }
    catch (const std::length_error&)
    {
        if (event->getGenstep() != accepted || event->get_photon_slot_offset() != 1350)
            throw std::runtime_error("Rejected upload replaced the accepted gensteps or slice offset");
        const std::unique_ptr<NP> uploaded(event->gatherGenstepFromDevice());
        if (uploaded->shape[0] != 1 || SGenstep::GetNumPhoton(uploaded.get(), 0) != 150)
            throw std::runtime_error("Rejected upload changed the device gensteps");
    }
    const sslice empty{1, 1, 1000, 0};
    if (event->setGenstepUpload_NP(fitting.get(), &empty) == 0 || event->upload_count != 3)
        throw std::runtime_error("An empty slice changed the accepted upload");
    event->clear();
    return 0;
}

template <typename T>
static void CheckFinalMerge(float window)
{
    SEventConfig::SetMergeWindow(window);
    const std::unique_ptr<NP> expected(T::zeros(4));
    auto*                     hits = reinterpret_cast<T*>(expected->bytes());
    for (unsigned i = 0; i < 4; ++i)
    {
        hits[i].set_identity(i % 2);
        hits[i].time = 0.1f * i;
        hits[i].set_hitcount(i + 1);
    }

    // Produce the input on the same non-default stream as the merge.
    const std::unique_ptr<NP> input(T::zeros(4));
    const size_t              bytes = input->data.size();
    cudaStream_t              stream;
    void*                     device;
    QUDA_CHECK(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking));
    QUDA_CHECK(cudaMalloc(&device, bytes));
    QUDA_CHECK(cudaMemcpy(device, expected->bytes(), bytes, cudaMemcpyHostToDevice));
    QUDA_CHECK(cudaHostRegister(input->bytes(), bytes, cudaHostRegisterDefault));
    QUDA_CHECK(cudaMemcpyAsync(input->bytes(), device, bytes, cudaMemcpyDeviceToHost, stream));

    const std::unique_ptr<NP> output(QEvt::FinalMerge<T>(input.get(), stream));
    const std::unique_ptr<NP> empty(T::zeros(0));
    const NP_future           empty_merge = QEvt::FinalMerge_async<T>(empty.get(), stream);
    const std::unique_ptr<NP> empty_output(empty_merge.arr);
    QUDA_CHECK(cudaEventSynchronize(empty_merge.ready));
    QUDA_CHECK(cudaEventDestroy(empty_merge.ready));
    if (!empty_output || empty_output->shape != empty->shape || !empty_output->data.empty())
        throw std::runtime_error("An empty merge must return an empty array in the input hit layout");
    QUDA_CHECK(cudaGetLastError());
    QUDA_CHECK(cudaHostUnregister(input->bytes()));
    QUDA_CHECK(cudaFree(device));
    QUDA_CHECK(cudaStreamDestroy(stream));
    if (window == 0.f)
    {
        if (output->shape != expected->shape || output->data != expected->data)
            throw std::runtime_error("A zero merge window must preserve every hit byte in order");
    }
    else
    {
        const auto* merged = reinterpret_cast<const T*>(output->bytes());
        if (output->num_items() != 2 || merged[0].hitcount() != 4 || merged[1].hitcount() != 6)
            throw std::runtime_error("Expected hits sharing an identity and time bucket to be merged");
    }
}

static int CheckSimtraceRetry()
{
    SEventConfig::SetMaxSlot(10);
    SEventConfig::SetMaxGenstep(1);
    SEventConfig::SetRGModeSimtrace();
    SEvt* event = SEvt::Create_EGPU();
    QSim* sim = QSim::Create();

    const std::unique_ptr<NP> oversized(NP::Make<float>(12, 4, 4));
    event->setInputPhoton(oversized.get());
    try
    {
        sim->simtrace(1);
        throw std::runtime_error("Simtrace accepted 12 input photons into a 10-slot event");
    }
    catch (const std::length_error&)
    {
    }

    for (int count : {2, 3})
    {
        const std::unique_ptr<NP> photons(NP::Make<float>(count, 4, 4));
        event->setInputPhoton(photons.get());
        sim->simtrace(count);
        if (sim->qev->getNumSimtrace() != static_cast<size_t>(count) || sim->qev->getGenstep() != nullptr)
            throw std::runtime_error("Simtrace failed to process and clear the replacement input");
    }
    return 0;
}

/**
QEvt_Lifecycle_Test::EventLoop
-------------------------------------

Comments are from an input photon centric viewpoint
as those are useful for debugging.

**/

int QEvt_Lifecycle_Test::EventLoop()
{
    SEvt* sev = SEvt::Create_EGPU() ;
    // instanciation may load input_photons if configured
    assert( sev );

    sev->setFramePlaceholder();
    // calls SEvt::setFrame which
    // for non-placeholder frame might transform the input photons
    // using the frame transform



    QEvt* event = new QEvt ; // grabs SEvt::EGPU

    int num_event = SEventConfig::NumEvent() ;
    std::cout << " num_event " << num_event << std::endl ;

    for(int i = 0 ; i < num_event ; i++)
    {
        //std::cout << i << std::endl ;
        // follow pattern of QSim::simulate

        int eventID = i ;

        sev->beginOfEvent(eventID);
        // SEvt::beginOfEvent calls SEvt::setFrameGenstep which creates
        // the input photon genstep and calls SEvt::addGenstep

        NP* igs = sev->makeGenstepArrayFromVector();
        int rc = event->setGenstepUpload_NP(igs);
        assert( rc == 0 );
        if(rc!=0) std::raise(SIGINT);

        // IN REALITY THE LAUNCH WOULD BE HERE
        // propagating the photons, changing GPU side buffers


        sev->endOfEvent(eventID);
        event->clear();
    }
    return 0 ;
}

int main(int argc, char** argv)
{
    OPTICKS_LOG(argc, argv);

    if (argc > 2 && std::string_view(argv[1]) == "--final-merge")
    {
        const float window = std::stof(argv[2]);
        CheckFinalMerge<sphoton>(window);
        CheckFinalMerge<sphotonlite>(window);
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--slot-capacity")
        return CheckSlotCapacity();
    if (argc > 1 && std::string_view(argv[1]) == "--simtrace-retry")
        return CheckSimtraceRetry();

    const char* input_photon = argc > 1 ? argv[1] : "RainXZ_Z230_10k_f8.npy";
    SEventConfig::SetInputPhoton(input_photon);
    SEventConfig::SetMaxSlot(1000000); // cap slots: lifecycle test only needs the 10k input photons, not VRAM-scale

    return QEvt_Lifecycle_Test::EventLoop() ;
}
