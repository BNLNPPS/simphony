#pragma once

#include <array>
#include <cassert>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <cuda_runtime_api.h>

#include "G4BooleanSolid.hh"
#include "G4Cerenkov.hh"
#include "G4DynamicParticle.hh"
#include "G4Event.hh"
#include "G4EventManager.hh"
#include "G4Exception.hh"
#include "G4GDMLParser.hh"
#include "G4LogicalVolumeStore.hh"
#include "G4OpBoundaryProcess.hh"
#include "G4OpticalParameters.hh"
#include "G4OpticalPhoton.hh"
#include "G4ParticleTable.hh"
#include "G4PhysicalConstants.hh"
#include "G4PrimaryParticle.hh"
#include "G4PrimaryVertex.hh"
#include "G4Run.hh"
#include "G4RunManager.hh"
#include "G4SDManager.hh"
#include "G4Scintillation.hh"
#include "G4ScintillationTrackInformation.hh"
#include "G4SteppingManager.hh"
#include "G4SubtractionSolid.hh"
#include "G4SystemOfUnits.hh"
#include "G4Threading.hh"
#include "G4ThreeVector.hh"
#include "G4Track.hh"
#include "G4TrackStatus.hh"
#include "G4TrackVector.hh"
#include "G4TrackingManager.hh"
#include "G4UserEventAction.hh"
#include "G4UserRunAction.hh"
#include "G4UserStackingAction.hh"
#include "G4UserSteppingAction.hh"
#include "G4UserTrackingAction.hh"
#include "G4VPhysicalVolume.hh"
#include "G4VProcess.hh"
#include "G4VUserActionInitialization.hh"
#include "G4VUserDetectorConstruction.hh"
#include "G4VUserEventInformation.hh"
#include "G4VUserPrimaryGeneratorAction.hh"

#include "CSGFoundry.h"
#include "EventBuffer.h"
#include "GpuDirectory.h"
#include "GpuEventPool.h"
#include "GpuThreadPool.h"
#include "RunOutput.h"
#include "simphony.h"
#include "sysrap/NP.hh"
#include "sysrap/SEvt.hh"
#include "sysrap/STrackInfo.h"
#include "sysrap/spho.h"
#include "sysrap/sphoton.h"
#include "u4/U4.hh"
#include "u4/U4Genstep.h"
#include "u4/U4Random.hh"
#include "u4/U4StepPoint.hh"
#include "u4/U4Touchable.h"
#include "u4/U4Track.h"

#include "config.h"
#include "sysrap/EventTiming.hh"
#include "torch.h"

struct PrimaryParticleConfig
{
    bool          enabled{false};
    std::string   particle{"mu-"};
    double        momentum_gev_c{5.0};
    int           multiplicity{1};
    G4ThreeVector position_mm{0.0, 0.0, 0.0};
    G4ThreeVector direction{0.0, 0.2, 0.8};
    // Called once per event on its Geant4 worker. Return a CPU percentage in [0, 100].
    std::function<unsigned(int run_id, int event_id)> split_optical;
};

struct PhotonHit : public G4VHit
{
    PhotonHit() = default;

    PhotonHit(G4double energy, G4double time, G4ThreeVector position, G4ThreeVector direction,
              G4ThreeVector polarization) :
        photon()
    {
        photon.pos = {static_cast<float>(position.x()), static_cast<float>(position.y()),
                      static_cast<float>(position.z())};
        photon.time = time;
        photon.mom = {static_cast<float>(direction.x()), static_cast<float>(direction.y()),
                      static_cast<float>(direction.z())};
        photon.pol = {static_cast<float>(polarization.x()), static_cast<float>(polarization.y()),
                      static_cast<float>(polarization.z())};
        photon.wavelength = h_Planck * c_light / (energy * CLHEP::eV);
    }

    void Print() override
    {
        G4cout << photon << G4endl;
    }

    sphoton photon;
};

using PhotonHitsCollection = G4THitsCollection<PhotonHit>;

// NumPy hit arrays use the sphoton (4, 4) float layout.
static_assert(sizeof(sphoton) == 16 * sizeof(float));
static_assert(std::is_trivially_copyable_v<sphoton>);

inline std::unique_ptr<NP> MakePhotonArray(const std::vector<sphoton>& photons)
{
    const size_t        num_floats = photons.size() * 4 * 4;
    const float*        data = reinterpret_cast<const float*>(photons.data());
    std::unique_ptr<NP> array(NP::MakeFromValues<float>(data, num_floats));
    array->reshape({static_cast<int64_t>(photons.size()), 4, 4});
    return array;
}

struct PhotonSD : public G4VSensitiveDetector
{
    PhotonHitsCollection* photon_hit_collection{nullptr};
    G4int                 fHCID;

    PhotonSD(G4String name) :
        G4VSensitiveDetector(name),
        fHCID(-1)
    {
        G4String HCname = name + "_HC";
        collectionName.insert(HCname);
        G4cout << "PhotonSD::PhotonSD: name: " << name << ", collection: " << HCname << ", size: " << collectionName.size() << G4endl;
    }

    void Initialize(G4HCofThisEvent* hce) override
    {
        photon_hit_collection = new PhotonHitsCollection(SensitiveDetectorName, collectionName[0]);
        if (fHCID < 0)
        {
            G4cout << "PhotonSD::Initialize:  " << SensitiveDetectorName << "   " << collectionName[0] << G4endl;
            fHCID = G4SDManager::GetSDMpointer()->GetCollectionID(collectionName[0]);
        }
        hce->AddHitsCollection(fHCID, photon_hit_collection);
    }

    G4bool ProcessHits(G4Step* aStep, G4TouchableHistory*) override
    {
        G4Track* track = aStep->GetTrack();

        // Only process optical photons
        if (track->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
            return false;

        // Create a new hit
        PhotonHit* hit = new PhotonHit(
            track->GetTotalEnergy(), track->GetGlobalTime(), aStep->GetPostStepPoint()->GetPosition(),
            aStep->GetPostStepPoint()->GetMomentumDirection(), aStep->GetPostStepPoint()->GetPolarization());

        photon_hit_collection->insert(hit);
        track->SetTrackStatus(fStopAndKill);

        return true;
    }

    void EndOfEvent(G4HCofThisEvent*) override
    {
        G4int num_g4_hits = photon_hit_collection->entries();
        G4cout << "PhotonSD::EndOfEvent: number of Geant4 hits: " << num_g4_hits << G4endl;
    }
};

struct DetectorConstruction : G4VUserDetectorConstruction
{
    std::filesystem::path     gdml_file_;
    G4GDMLParser              parser_;
    const simphony::Config&   config_;
    bool                      use_threads_;
    simphony::GpuPoolOptions* gpu_options_;

    DetectorConstruction(std::filesystem::path gdml_file, const simphony::Config& config, bool use_threads,
                         simphony::GpuPoolOptions* gpu_options) :
        gdml_file_(std::move(gdml_file)),
        config_(config),
        use_threads_(use_threads),
        gpu_options_(gpu_options)
    {
    }

    G4VPhysicalVolume* Construct() override
    {
        try
        {
            if (gpu_options_ && !gpu_options_->geometry.empty())
            {
                std::filesystem::remove_all(gpu_options_->geometry);
                gpu_options_->geometry.clear();
            }
            parser_.Read(gdml_file_.string(), false);
            G4VPhysicalVolume*        world = parser_.GetWorldVolume();
            simphony::GeometryOptions options;
            if (gpu_options_ || use_threads_)
                options.gpu = simphony::GpuRequirement::Disabled;
            simphony::initialize(world, options);
            if (gpu_options_)
            {
                // GDML parsing can abort inside Geant4. Allocate the private
                // snapshot only once the world has been translated successfully.
                gpu_options_->geometry = simphony::CreateUniqueDirectory(
                    std::filesystem::temp_directory_path() / "simg4ox-geometry-XXXXXX");
                gpu_options_->config_file = gpu_options_->geometry / "config.json";
                config_.WriteSnapshot(gpu_options_->config_file);
                CSGFoundry::Get()->saveSnapshot(gpu_options_->geometry.c_str());
            }
            return world;
        }
        catch (...)
        {
            if (gpu_options_ && !gpu_options_->geometry.empty())
            {
                std::error_code ignored;
                std::filesystem::remove_all(gpu_options_->geometry, ignored);
            }
            throw;
        }
    }

    void ConstructSDandField() override
    {
        G4SDManager* SDman = G4SDManager::GetSDMpointer();
        size_t       sensitive_index = 0;

        const G4GDMLAuxMapType* auxmap = parser_.GetAuxMap();
        for (auto const& [logVol, listType] : *auxmap)
        {
            for (auto const& auxtype : listType)
            {
                if (auxtype.type == "SensDet")
                {
                    G4cout << "DetectorConstruction::ConstructSDandField: Attach sensitive detector to logical volume: " << logVol->GetName() << G4endl;
                    G4String  name = logVol->GetName() + "_" + std::to_string(sensitive_index++) + "_PhotonDetector";
                    PhotonSD* aPhotonSD = new PhotonSD(name);
                    SDman->AddNewDetector(aPhotonSD);
                    logVol->SetSensitiveDetector(aPhotonSD);
                }
            }
        }
    }
};

struct EventBufferInfo : G4VUserEventInformation
{
    simphony::EventBuffer buffer;

    EventBufferInfo(int event_id, simphony::EventBuffer::Records records) :
        buffer(event_id, std::move(records))
    {
    }

    void Print() const override
    {
    }

    static simphony::EventBuffer& Get(const G4Event* event)
    {
        auto* info = dynamic_cast<EventBufferInfo*>(event->GetUserInformation());
        if (!info)
            throw std::runtime_error("Missing optical event buffer");
        return info->buffer;
    }
};

struct PrimaryGenerator : G4VUserPrimaryGeneratorAction
{
    simphony::Config      cfg;
    SEvt*                 sev;
    PrimaryParticleConfig primary;
    EventTimingRecorder*  timing;
    std::unique_ptr<NP>   input_photon;

    PrimaryGenerator(const simphony::Config& cfg, SEvt* sev, const PrimaryParticleConfig& primary,
                     EventTimingRecorder* timing) :
        cfg(cfg),
        sev(sev),
        primary(primary),
        timing(timing)
    {
    }

    void GeneratePrimaries(G4Event* event) override
    {
        if (timing)
            timing->BeginEvent(event->GetEventID());

        if (primary.enabled)
        {
            if (!sev)
            {
                event->SetUserInformation(new EventBufferInfo(event->GetEventID(), std::vector<quad6>{}));
                if (primary.split_optical)
                {
                    const int      run_id = G4RunManager::GetRunManager()->GetCurrentRun()->GetRunID();
                    const unsigned percent = primary.split_optical(run_id, event->GetEventID());
                    if (percent > 100)
                        throw std::invalid_argument("CPU optical percentage must be in [0, 100]");
                    EventBufferInfo::Get(event).cpu_percent = percent;
                }
            }
            G4ParticleDefinition* definition = G4ParticleTable::GetParticleTable()->FindParticle(primary.particle);
            if (!definition)
                throw std::runtime_error("Unknown Geant4 particle: " + primary.particle);

            const G4double      momentum = primary.momentum_gev_c * GeV;
            const G4double      mass = definition->GetPDGMass();
            const G4double      kinetic_energy = std::sqrt(momentum * momentum + mass * mass) - mass;
            const G4ThreeVector direction = primary.direction.unit();

            for (int i = 0; i < primary.multiplicity; ++i)
            {
                G4PrimaryVertex*   vertex = new G4PrimaryVertex(primary.position_mm, 0.0);
                G4PrimaryParticle* particle = new G4PrimaryParticle(definition);
                particle->SetKineticEnergy(kinetic_energy);
                particle->SetMomentumDirection(direction);
                vertex->SetPrimary(particle);
                event->AddPrimaryVertex(vertex);
            }
            return;
        }

        std::vector<sphoton> sphotons = generate_photons(cfg.torch);

        for (const sphoton& p : sphotons)
        {
            G4ThreeVector position_mm(p.pos.x, p.pos.y, p.pos.z);
            G4double      time_ns = p.time;
            G4ThreeVector direction(p.mom.x, p.mom.y, p.mom.z);
            G4double      wavelength_nm = p.wavelength;
            G4ThreeVector polarization(p.pol.x, p.pol.y, p.pol.z);

            G4PrimaryVertex* vertex = new G4PrimaryVertex(position_mm, time_ns);
            G4double         kineticEnergy = h_Planck * c_light / (wavelength_nm * nm);

            G4PrimaryParticle* particle = new G4PrimaryParticle(G4OpticalPhoton::Definition());
            particle->SetKineticEnergy(kineticEnergy);
            particle->SetMomentumDirection(direction);
            particle->SetPolarization(polarization);

            vertex->SetPrimary(particle);
            event->AddPrimaryVertex(vertex);
        }

        // The serial CPU recorder uses a process-wide event instance.
        // MT workers keep the input photons on the G4Event until GPU submission.
        if (sev)
        {
            input_photon = MakePhotonArray(sphotons);
            SEvt::SetInputPhoton(input_photon.get());
        }
        else
            event->SetUserInformation(new EventBufferInfo(event->GetEventID(), std::move(sphotons)));
    }
};

struct Simg4oxRun : G4Run
{
    struct EventHits
    {
        std::shared_ptr<const NP> gpu;
        std::vector<sphoton> g4;
    };

    std::map<G4int, EventHits> hits_by_event;

    void AddEvent(G4int event_id, std::unique_ptr<NP> gpu_hits, std::vector<sphoton> g4_hits)
    {
        hits_by_event.insert_or_assign(event_id, EventHits{std::move(gpu_hits), std::move(g4_hits)});
    }

    void Merge(const G4Run* run) override
    {
        const auto* local_run = static_cast<const Simg4oxRun*>(run);
        for (const auto& [event_id, hits] : local_run->hits_by_event)
            hits_by_event.emplace(event_id, hits);

        G4Run::Merge(run);
    }

    // Join the two sorted result sets once. Each row indexes both hit layouts,
    // including events with no GPU submission or no detected photons.
    std::pair<std::unique_ptr<NP>, std::unique_ptr<NP>> GPUHitsAndIndex(
        bool helper_pool, const std::map<int, simphony::GpuEventResult>& queued) const
    {
        std::vector<const NP*> arrays;
        std::unique_ptr<NP>    index(NP::Make<int64_t>(hits_by_event.size(), 5));
        auto*                  row = index->values<int64_t>();
        int64_t                gpu_offset = 0;
        int64_t                cpu_offset = 0;
        auto                   result = queued.begin();
        for (const auto& [event_id, hits] : hits_by_event)
        {
            const NP* gpu = hits.gpu.get();
            if (result != queued.end() && result->first == event_id)
            {
                gpu = result->second.hits.get();
                ++result;
            }
            if (gpu && gpu->shape[0])
                arrays.push_back(gpu);
            row[0] = event_id;
            row[1] = gpu_offset;
            row[2] = gpu ? gpu->shape[0] : 0;
            row[3] = cpu_offset;
            row[4] = hits.g4.size();
            gpu_offset += row[2];
            cpu_offset += row[4];
            row += 5;
        }
        if (result != queued.end())
            throw std::logic_error("GPU result has no corresponding Geant4 event");
        auto gpu = helper_pool && arrays.empty() ? std::unique_ptr<NP>(sphoton::zeros(0))
                                                 : simphony::ConcatenateGpuHits(arrays);
        return {std::move(gpu), std::move(index)};
    }

    std::vector<sphoton> G4Hits() const
    {
        size_t total = 0;
        for (const auto& [event_id, hits] : hits_by_event)
            total += hits.g4.size();

        std::vector<sphoton> flattened;
        flattened.reserve(total);
        for (const auto& [event_id, hits] : hits_by_event)
            flattened.insert(flattened.end(), hits.g4.begin(), hits.g4.end());
        return flattened;
    }
};

struct Simg4oxSharedState
{
    std::mutex              gpu_mutex;
    std::condition_variable gpu_turn;
    std::unique_ptr<NP>     input_photon;
    G4int                   next_gpu_event{0};
    bool                                              split_optical{false};
    std::optional<simphony::GpuPoolOptions>           gpu_options;
    std::unique_ptr<simphony::GpuEventPool>           gpu_pool;
    std::unique_ptr<simphony::GpuThreadPool>          thread_pool;
    std::vector<simphony::GpuDevice>                  gpu_devices;
    std::once_flag                                    gpu_snapshot_cleanup;
    EventTimingRecorder*                              master_timing{nullptr};
    std::mutex                                        timing_mutex;
    std::vector<std::unique_ptr<EventTimingRecorder>> worker_timings;

    explicit Simg4oxSharedState(EventTimingRecorder* master_timing = nullptr) :
        master_timing(master_timing)
    {
    }

    EventTimingRecorder* MakeWorkerTiming()
    {
        if (!master_timing)
            return nullptr;
        auto recorder = std::make_unique<EventTimingRecorder>(master_timing->output());
        recorder->SetWorkerId(G4Threading::G4GetThreadId());
        auto*           result = recorder.get();
        std::lock_guard lock(timing_mutex);
        worker_timings.push_back(std::move(recorder));
        return result;
    }

    void MergeTimings()
    {
        std::lock_guard lock(timing_mutex);
        for (auto& worker : worker_timings)
            master_timing->Merge(*worker);
    }

    ~Simg4oxSharedState()
    {
        gpu_pool.reset();
        RemoveGpuSnapshot();
    }

    void RemoveGpuSnapshot(const char* failure = nullptr) noexcept
    {
        // Concurrent failed workers must all wait for one complete removal
        // before any of them can escape into Geant4's termination path.
        std::call_once(gpu_snapshot_cleanup, [&] {
            if (gpu_options)
            {
                std::error_code ignored;
                std::filesystem::remove_all(gpu_options->geometry, ignored);
            }
            // Several workers may throw the same pool failure. Publish its
            // diagnosis before any can enter std::terminate concurrently.
            if (failure)
                std::cerr << "simg4ox GPU failure: " << failure << std::endl;
        });
    }

    void BeginRun(int run_id)
    {
        std::lock_guard lock(gpu_mutex);
        next_gpu_event = 0;
        if (gpu_options)
        {
            auto options = *gpu_options;
            options.run_id = run_id;
            options.output /= "run-" + std::to_string(run_id);
            try
            {
                gpu_pool = std::make_unique<simphony::GpuEventPool>(std::move(options));
            }
            catch (const std::exception& error)
            {
                RemoveGpuSnapshot(error.what());
                throw;
            }
        }
    }
};

struct EventAction : G4UserEventAction
{
    SEvt*                               sev;
    std::shared_ptr<Simg4oxSharedState> shared_state;
    bool                                order_gpu_events;
    bool                                particle_source;
    EventTimingRecorder*                timing;

    EventAction(SEvt* sev, std::shared_ptr<Simg4oxSharedState> shared_state, bool order_gpu_events,
                bool particle_source, EventTimingRecorder* timing) :
        sev(sev),
        shared_state(std::move(shared_state)),
        order_gpu_events(order_gpu_events),
        particle_source(particle_source),
        timing(timing)
    {
    }

    void BeginOfEventAction(const G4Event* event) override
    {
        // Generated optical gensteps are collected before QSim owns the EGPU
        // begin-of-event transition. The torch comparison still needs the ECPU
        // event opened before Geant4 transports its input photons.
        if (sev && !particle_source)
            sev->beginOfEvent(event->GetEventID());
    }

    static std::vector<sphoton> CollectG4Hits(const G4Event* event)
    {
        G4HCofThisEvent* hce = event->GetHCofThisEvent();
        size_t           num_g4_hits = 0;

        if (hce)
        {
            for (G4int i = 0; i < hce->GetNumberOfCollections(); i++)
            {
                PhotonHitsCollection* hc = dynamic_cast<PhotonHitsCollection*>(hce->GetHC(i));
                if (hc)
                    num_g4_hits += static_cast<size_t>(hc->entries());
            }
        }

        std::vector<sphoton> g4_hits;
        g4_hits.reserve(num_g4_hits);

        if (hce)
        {
            for (G4int i = 0; i < hce->GetNumberOfCollections(); i++)
            {
                PhotonHitsCollection* hc = dynamic_cast<PhotonHitsCollection*>(hce->GetHC(i));
                if (!hc)
                    continue;

                for (PhotonHit* hit : *hc->GetVector())
                    g4_hits.push_back(hit->photon);
            }
        }

        return g4_hits;
    }

    std::unique_ptr<NP> SimulateOnGPU(int event_id, bool has_gpu_work, std::optional<simphony::EventBuffer> input)
    {
        if (shared_state->gpu_pool)
        {
            if (!has_gpu_work)
            {
                if (timing)
                {
                    timing->BeginGpu();
                    timing->EndGpu();
                    timing->ReleaseGpu();
                }
                return {};
            }
            simphony::GpuPayload payload;
            payload.event_id = event_id;
            payload.charged = particle_source;
            if (particle_source)
                payload.gensteps = std::move(std::get<std::vector<quad6>>(input->records));
            else
                payload.photons = std::move(std::get<std::vector<sphoton>>(input->records));
            try
            {
                auto lease = shared_state->gpu_pool->Acquire(std::move(payload));
                if (timing)
                    timing->BeginGpu();
                auto result = lease.Simulate();
                if (timing)
                {
                    timing->EndGpu();
                    timing->SetGpuService(lease.device().ordinal, lease.device().uuid,
                                          result.service_start_ns, result.service_end_ns, result.cleanup_end_ns);
                    timing->ReleaseGpu();
                }
                return result.hits.empty() ? nullptr : MakePhotonArray(result.hits);
            }
            catch (const std::exception& error)
            {
                // Geant4 may terminate on a worker exception instead of unwinding
                // the master's shared state. Helpers already loaded the snapshot.
                shared_state->RemoveGpuSnapshot(error.what());
                throw;
            }
        }
        std::unique_lock lock(shared_state->gpu_mutex);
        if (order_gpu_events)
            shared_state->gpu_turn.wait(lock, [&] { return event_id == shared_state->next_gpu_event; });

        if (timing)
            timing->BeginGpu();

        simphony::GpuEventResult result;
        if (has_gpu_work)
        {
            result = simphony::SimulateGpuEvent(event_id, input ? &*input : nullptr, shared_state->input_photon, timing);
            G4cout << "EventAction::SimulateOnGPU: Event " << event_id
                   << ": Simulated GPU photons: " << result.photons << G4endl;
        }
        else if (timing)
            timing->EndGpu();

        if (order_gpu_events)
            ++shared_state->next_gpu_event;
        if (timing)
        {
            if (has_gpu_work && !shared_state->gpu_devices.empty())
                timing->SetGpuDevice(shared_state->gpu_devices.front().ordinal, shared_state->gpu_devices.front().uuid);
            timing->ReleaseGpu();
        }
        lock.unlock();
        if (order_gpu_events)
            shared_state->gpu_turn.notify_all();

        return std::move(result.hits);
    }

    void EndOfEventAction(const G4Event* event) override
    {
        const G4int event_id = event->GetEventID();
        std::int64_t num_gensteps = 0;
        std::int64_t num_photons = 0;
        std::optional<simphony::EventBuffer> input;
        if (!sev)
        {
            input.emplace(std::move(EventBufferInfo::Get(event)));
            num_gensteps = static_cast<std::int64_t>(input->genstepCount());
            num_photons = static_cast<std::int64_t>(input->photonCount());
            if (shared_state->split_optical && input->produced_photons != input->cpu_photons + num_photons)
                throw std::runtime_error("Optical gensteps do not account for the GPU share of the event");
        }
        else if (particle_source)
        {
            num_gensteps = sev->getNumGenstepFromGenstep();
            num_photons = sev->getNumPhotonFromGenstep();
        }
        else
        {
            sev->addEventConfigArray();
            sev->gather();
            num_gensteps = sev->getNumGenstepFromGenstep();
            num_photons = sev->getNumPhotonCollected();
            sev->endOfEvent(event_id);
        }

        auto g4_hits = CollectG4Hits(event);
        if (timing)
        {
            const auto cpu_photons = input ? input->cpu_photons : 0;
            const int  percent = shared_state->split_optical ? static_cast<int>(input->cpu_percent) : -1;
            timing->SubmitGpu(num_gensteps, num_photons, cpu_photons, percent);
        }

        const bool   has_gpu_work = particle_source ? num_gensteps > 0 : num_photons > 0;
        auto*        run = static_cast<Simg4oxRun*>(G4RunManager::GetRunManager()->GetNonConstCurrentRun());
        const size_t num_g4_hits = g4_hits.size();
        G4cout << "EventAction::EndOfEventAction: Event " << event_id
               << ": Collected G4  hits: " << num_g4_hits << G4endl;
        if (shared_state->thread_pool && has_gpu_work)
        {
            run->AddEvent(event_id, {}, std::move(g4_hits));
            shared_state->thread_pool->Submit(std::move(*input), num_photons, num_g4_hits, timing);
        }
        else
        {
            auto         gpu_hits = SimulateOnGPU(event_id, has_gpu_work, std::move(input));
            const size_t num_gpu_hits = gpu_hits ? gpu_hits->shape[0] : 0;
            G4cout << "EventAction::EndOfEventAction: Event " << event_id
                   << ": Collected GPU hits: " << num_gpu_hits << G4endl;
            run->AddEvent(event_id, std::move(gpu_hits), std::move(g4_hits));
            if (timing)
                timing->EndEvent(num_gpu_hits, num_g4_hits);
        }

        // Each Geant4 worker stops at its event boundary. FinishRun reports the original GPU error.
        if (shared_state->thread_pool && shared_state->thread_pool->Failed())
            G4RunManager::GetRunManager()->AbortRun(true);
    }
};

struct OpticalStackingAction : G4UserStackingAction
{
    G4ClassificationOfNewTrack ClassifyNewTrack(const G4Track* track) override
    {
        if (track->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
            return fUrgent;
        // Keep optical transport from consuming random draws during charged tracking.
        // SteppingAction marks the photons represented by GPU gensteps for removal.
        return track->GetTrackStatus() == fStopAndKill ? fKill : fWaiting;
    }
};

struct SteppingAction : G4UserSteppingAction
{
    SEvt* sev;
    bool  collect_gensteps;
    bool  split_optical;

    SteppingAction(SEvt* sev, bool collect_gensteps, bool split_optical) :
        sev(sev),
        collect_gensteps(collect_gensteps),
        split_optical(split_optical)
    {
    }

    void UserSteppingAction(const G4Step* step)
    {
        if (step->GetTrack()->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
        {
            if (collect_gensteps)
                CollectGensteps(step);
            return;
        }
        if (!sev)
            return; // The sensitive detector still collects hits without the serial recorder.

        const G4Track*      track = step->GetTrack();
        const G4VTouchable* touch = track->GetTouchable();

        const spho* label = STrackInfo::GetRef(track);
        assert(label && label->isDefined() && "all photons are expected to be labelled");
        spho ulabel = *label;

        const G4StepPoint* pre = step->GetPreStepPoint();
        const G4StepPoint* post = step->GetPostStepPoint();
        G4VPhysicalVolume* post_pv = post->GetPhysicalVolume();
        G4VPhysicalVolume* pre_pv = pre->GetPhysicalVolume();
        bool               post_is_sensitive =
            post_pv && post_pv->GetLogicalVolume() && post_pv->GetLogicalVolume()->GetSensitiveDetector();
        bool pre_is_sensitive =
            pre_pv && pre_pv->GetLogicalVolume() && pre_pv->GetLogicalVolume()->GetSensitiveDetector();

        sev->checkPhotonLineage(ulabel);

        sphoton& current_photon = sev->current_ctx.p;

        if (current_photon.flagmask_count() == 1)
        {
            U4StepPoint::Update(current_photon, pre); // populate current_photon with pos, mom, pol, time, wavelength
            sev->pointPhoton(ulabel);                 // copying current into buffers
        }

        bool     tir;
        unsigned flag = U4StepPoint::Flag<G4OpBoundaryProcess>(post, true, tir);
        bool     is_sensitive_detect = post_is_sensitive && flag == SURFACE_SREFLECT;
        bool     is_sensitive_termination = pre_is_sensitive && track->GetTrackStatus() == fStopAndKill;

        if (is_sensitive_termination && current_photon.flag() == SURFACE_DETECT)
            return;

        if (is_sensitive_detect || is_sensitive_termination)
            flag = SURFACE_DETECT;

        bool is_detect_flag = OpticksPhoton::IsSurfaceDetectFlag(flag);

        const int touch_depth = touch ? touch->GetHistoryDepth() : 0;
        current_photon.hitcount_iindex =
            touch_depth > 1
                ? (is_detect_flag ? U4Touchable::ImmediateReplicaNumber(touch)
                                  : U4Touchable::AncestorReplicaNumber(touch))
                : 0;

        U4StepPoint::Update(current_photon, post);

        if (is_sensitive_detect)
        {
            const G4ThreeVector& mom = pre->GetMomentumDirection();
            const G4ThreeVector& pol = pre->GetPolarization();

            current_photon.mom = {static_cast<float>(mom.x()), static_cast<float>(mom.y()), static_cast<float>(mom.z())};
            current_photon.pol = {static_cast<float>(pol.x()), static_cast<float>(pol.y()), static_cast<float>(pol.z())};
        }

        current_photon.set_flag(flag);

        sev->pointPhoton(ulabel);
    }

    // The process list can include processes that did not run on this step.
    // Partition the actual optical secondaries, retaining their emission component.
    static std::array<G4int, 3> SplitSecondaries(const G4Step* step, const G4VProcess* process,
                                                 simphony::EventBuffer& buffer, G4int components = 1)
    {
        std::array<G4int, 3> counts{};
        const auto&          secondaries = *step->GetSecondary();
        auto                 first = secondaries.end() - step->GetNumberOfSecondariesInCurrentStep();
        for (auto it = first; it != secondaries.end(); ++it)
        {
            G4Track* photon = *it;
            if (photon->GetCreatorProcess() != process || buffer.takeCpuPhotons(1))
                continue;
            G4int component = 0;
            if (components != 1)
            {
                const auto* info = dynamic_cast<const G4ScintillationTrackInformation*>(photon->GetUserInformation());
                if (!info || info->GetScintillationType() >= components)
                    throw std::runtime_error("Missing or invalid Geant4 scintillation component");
                component = info->GetScintillationType();
            }
            ++counts[component];
            photon->SetTrackStatus(fStopAndKill);
        }
        return counts;
    }

    void CollectGensteps(const G4Step* step)
    {
        G4EventManager*    event_manager = G4EventManager::GetEventManager();
        auto*              buffer = sev ? nullptr : &EventBufferInfo::Get(event_manager->GetConstCurrentEvent());
        auto*              gensteps = buffer ? &std::get<std::vector<quad6>>(buffer->records) : nullptr;
        G4TrackingManager* tracking_manager = event_manager ? event_manager->GetTrackingManager() : nullptr;
        G4SteppingManager* stepping_manager =
            tracking_manager ? tracking_manager->GetSteppingManager() : nullptr;
        const U4Genstep::ProcessRange process_range = U4Genstep::Processes(stepping_manager);
        if (process_range.processes == nullptr)
            return;

        const G4Track* track = step->GetTrack();

        for (size_t i = 0; i < process_range.count; ++i)
        {
            G4VProcess* process = (*process_range.processes)[i];
            if (!process)
                continue;

            if (process->GetProcessName() == "Cerenkov")
            {
                G4Cerenkov*                cerenkov = dynamic_cast<G4Cerenkov*>(process);
                const G4Material*          material = track->GetMaterial();
                G4MaterialPropertiesTable* properties = material ? material->GetMaterialPropertiesTable() : nullptr;
                G4MaterialPropertyVector*  rindex = properties ? properties->GetProperty(kRINDEX) : nullptr;
                G4int                      num_photons = cerenkov ? cerenkov->GetNumPhotons() : 0;
                if (!cerenkov || !rindex || rindex->GetVectorLength() == 0 || num_photons <= 0)
                    continue;
                const G4double charge = track->GetDynamicParticle()->GetDefinition()->GetPDGCharge();
                const G4double beta1 = step->GetPreStepPoint()->GetBeta();
                const G4double beta2 = step->GetPostStepPoint()->GetBeta();
                const G4double beta = 0.5 * (beta1 + beta2);
                const G4double n_max = rindex->GetMaxValue();
                if (beta <= 0.0 || n_max <= 0.0)
                    continue;
                if (split_optical)
                {
                    num_photons = SplitSecondaries(step, process, *buffer)[0];
                    if (num_photons == 0)
                        continue;
                }
                const G4double beta_inverse = 1.0 / beta;
                const G4double pmin = rindex->Energy(0);
                const G4double pmax = rindex->GetMaxEnergy();
                const G4double max_cos = beta_inverse / n_max;
                const G4double max_sin2 = (1.0 - max_cos) * (1.0 + max_cos);
                const G4double mean1 = cerenkov->GetAverageNumberOfPhotons(charge, beta1, material, rindex);
                const G4double mean2 = cerenkov->GetAverageNumberOfPhotons(charge, beta2, material, rindex);

                U4::CollectGenstep_G4Cerenkov_modified(track, step, num_photons, beta_inverse, pmin, pmax, max_cos,
                                                       max_sin2, mean1, mean2, gensteps);
            }
            else if (process->GetProcessName() == "Scintillation")
            {
                G4Scintillation* scintillation = dynamic_cast<G4Scintillation*>(process);
                const G4int      num_photons = scintillation ? scintillation->GetNumPhotons() : 0;
                if (!scintillation || num_photons <= 0)
                    continue;
                if (!U4Genstep::ValidateScintillation(scintillation, "SteppingAction::CollectGensteps"))
                    return;

                const G4Material*                  material = track->GetMaterial();
                G4MaterialPropertiesTable*         properties = material ? material->GetMaterialPropertiesTable() : nullptr;
                U4Genstep::ScintillationPlan       plan =
                    U4Genstep::Scintillation(track, scintillation, properties, num_photons);
                if (split_optical)
                    plan.counts = SplitSecondaries(step, process, *buffer, plan.num_components);
                for (G4int component = 0; component < plan.num_components; ++component)
                {
                    if (plan.counts[component] <= 0)
                        continue;
                    U4::CollectGenstep_Scintillation(
                        track, step, plan.counts[component], component, plan.times[component], gensteps);
                }
            }
        }
    }
};

struct TrackingAction : G4UserTrackingAction
{
    const G4Track* transient_suspend_track = nullptr;
    SEvt*          sev;

    TrackingAction(SEvt* sev) :
        sev(sev)
    {
    }

    void PreUserTrackingAction_Optical_FabricateLabel(const G4Track* track)
    {
        U4Track::SetFabricatedLabel(track);
        spho* label = STrackInfo::GetRef(track);
        assert(label);
    }

    void LabelOpticalSecondaries(const spho& parent_label)
    {
        G4TrackVector* secondaries = fpTrackingManager ? fpTrackingManager->GimmeSecondaries() : nullptr;
        if (secondaries == nullptr)
            return;

        spho child_label = parent_label.make_nextgen();
        for (G4Track* secondary : *secondaries)
        {
            if (secondary == nullptr || secondary->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
                continue;

            if (STrackInfo::GetRef(secondary) == nullptr)
                STrackInfo::Set(secondary, child_label);
        }
    }

    void PreUserTrackingAction(const G4Track* track) override
    {
        if (track->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
            return;

        if (track->GetDefinition() == G4OpticalPhoton::OpticalPhotonDefinition())
        {
            // Geant4 boundary updates optical velocity via ProposeVelocity, but the
            // track must honor the given velocity for post-boundary timing to match.
            G4Track* mutable_track = const_cast<G4Track*>(track);
            mutable_track->UseGivenVelocity(true);
        }

        if (!sev)
            return;

        if (!STrackInfo::Exists(track))
            PreUserTrackingAction_Optical_FabricateLabel(track);

        const spho* label = STrackInfo::GetRef(track);
        assert(label && label->isDefined() && "all photons are expected to be labelled");
        spho ulabel = *label;

        U4Random::SetSequenceIndex(ulabel.id);

        bool resume_fSuspend = track == transient_suspend_track;

        if (ulabel.gen() == 0)
        {
            if (resume_fSuspend == false)
                sev->beginPhoton(ulabel);
            else
                sev->resumePhoton(ulabel);
        }
        else if (ulabel.gen() > 0)
        {
            if (resume_fSuspend == false)
                sev->rjoinPhoton(ulabel);
            else
                sev->rjoin_resumePhoton(ulabel);
        }
    }

    void PostUserTrackingAction(const G4Track* track) override
    {
        if (!sev || track->GetDefinition() != G4OpticalPhoton::OpticalPhotonDefinition())
            return;

        G4TrackStatus tstat = track->GetTrackStatus();

        bool is_stop_and_kill = tstat == fStopAndKill;
        bool is_suspend = tstat == fSuspend;
        bool is_stop_and_kill_or_suspend = is_stop_and_kill || is_suspend;

        assert(is_stop_and_kill_or_suspend);

        const spho* label = STrackInfo::GetRef(track);
        assert(label && label->isDefined() && "all photons are expected to be labelled");
        spho ulabel = *label;

        LabelOpticalSecondaries(ulabel);

        if (is_stop_and_kill)
        {
            U4Random::SetSequenceIndex(-1);
            sev->finalPhoton(ulabel);
            transient_suspend_track = nullptr;
        }
        else if (is_suspend)
        {
            transient_suspend_track = track;
        }
    }
};

struct RunAction : G4UserRunAction
{
    simphony::Config                    cfg;
    std::shared_ptr<Simg4oxSharedState> shared_state;
    bool                                particle_source;
    EventTimingRecorder*                timing;
    EventTimingMetadata                 timing_metadata;

    RunAction(const simphony::Config& cfg, std::shared_ptr<Simg4oxSharedState> shared_state,
              bool particle_source, EventTimingRecorder* timing, EventTimingMetadata timing_metadata) :
        cfg(cfg),
        shared_state(std::move(shared_state)),
        particle_source(particle_source),
        timing(timing),
        timing_metadata(std::move(timing_metadata))
    {
    }

    G4Run* GenerateRun() override
    {
        return new Simg4oxRun;
    }

    void BeginOfRunAction(const G4Run* run) override
    {
        if (G4Threading::IsWorkerThread())
        {
            if (timing)
                timing->BeginRunFrom(*shared_state->master_timing);
            return;
        }
        G4OpticalParameters* optical = G4OpticalParameters::Instance();
        if (particle_source &&
            (optical->GetCerenkovStackPhotons() != shared_state->split_optical ||
             optical->GetScintStackPhotons() != shared_state->split_optical))
        {
            G4Exception(
                "RunAction::BeginOfRunAction", "ParticleSourceStackPhotons", FatalException,
                shared_state->split_optical
                    ? "CPU optical transport requires Cerenkov and scintillation photon stacking to remain enabled"
                    : "Particle-source mode requires Cerenkov and scintillation photon stacking to remain disabled");
            return;
        }
        shared_state->BeginRun(run->GetRunID());
        if (timing_metadata.gpu_dispatch == "threads" && !shared_state->thread_pool)
            shared_state->thread_pool = std::make_unique<simphony::GpuThreadPool>(
                shared_state->gpu_devices, timing_metadata.gpu_batch_events);
        if (timing)
            timing->BeginRun();
        if (shared_state->thread_pool)
            shared_state->thread_pool->BeginRun(timing);
    }

    static void SaveHits(const std::vector<sphoton>& source, const std::filesystem::path& path)
    {
        std::unique_ptr<NP> hits(NP::Make<float>(source.size(), 4, 4));
        if (!source.empty())
            std::memcpy(hits->bytes(), source.data(), source.size() * sizeof(sphoton));
        hits->save(path.c_str());
    }

    void EndOfRunAction(const G4Run* run) override
    {
        // The master action runs after the worker-completion barrier.
        if (G4Threading::IsWorkerThread())
            return;

        try
        {
            if (shared_state->gpu_pool)
            {
                shared_state->gpu_pool->Finish();
                shared_state->gpu_pool.reset();
            }
            const auto* simg4ox_run = static_cast<const Simg4oxRun*>(run);
            std::map<int, simphony::GpuEventResult> queued;
            if (shared_state->thread_pool)
                queued = shared_state->thread_pool->FinishRun(timing);
            auto [gpu_hits, hit_index] = simg4ox_run->GPUHitsAndIndex(shared_state->gpu_options.has_value(), queued);
            auto        g4_hits = simg4ox_run->G4Hits();

            simphony::RunOutput output;
            gpu_hits->save(output.Stage(cfg.output_dir / "s_hits.npy").c_str());
            SaveHits(g4_hits, output.Stage(cfg.output_dir / "g_hits.npy"));
            hit_index->save(output.Stage(cfg.output_dir / "hit_index.npy").c_str());
            if (timing)
            {
                timing_metadata.run_id = run->GetRunID();
                shared_state->MergeTimings();
                const auto csv = output.Stage(timing->output());
                const auto manifest = output.Stage(timing->ManifestPath());
                timing->WriteStaged(timing_metadata, csv, manifest);
            }
            if (EventTimingProfile::Enabled())
                EventTimingProfile::WriteStaged(output.Stage(EventTimingProfile::Path()));
            output.Publish();

            G4cout << "RunAction::EndOfRunAction: Total GPU hits: " << gpu_hits->shape[0] << G4endl;
            G4cout << "RunAction::EndOfRunAction: Total G4  hits: " << g4_hits.size() << G4endl;
            if (timing)
                G4cout << "RunAction::EndOfRunAction: Event timing: " << timing->output() << G4endl;
        }
        catch (const std::exception& error)
        {
            if (shared_state->gpu_options)
                shared_state->RemoveGpuSnapshot(error.what());
            throw;
        }
    }
};

struct ActionInitialization : G4VUserActionInitialization
{
    simphony::Config                    cfg;
    std::shared_ptr<Simg4oxSharedState> shared_state;
    bool                                multithreaded;
    bool                                cpu_recorder_enabled;
    PrimaryParticleConfig               primary;
    EventTimingRecorder*                timing;
    EventTimingMetadata                 timing_metadata;

    ActionInitialization(
        const simphony::Config&             cfg,
        std::shared_ptr<Simg4oxSharedState> shared_state,
        bool                                multithreaded,
        const PrimaryParticleConfig&        primary,
        EventTimingRecorder*                timing,
        EventTimingMetadata                 timing_metadata,
        bool                                cpu_recorder_enabled = true) :
        cfg(cfg),
        shared_state(std::move(shared_state)),
        multithreaded(multithreaded),
        cpu_recorder_enabled(cpu_recorder_enabled),
        primary(primary),
        timing(timing),
        timing_metadata(std::move(timing_metadata))
    {
    }

    void BuildForMaster() const override
    {
        SetUserAction(new RunAction(cfg, shared_state, primary.enabled, timing, timing_metadata));
    }

    void Build() const override
    {
        // SEvt's CPU instance and its profiling/persistence helpers are
        // process-global. Keep the full CPU history recorder in serial mode;
        // MT workers still perform normal Geant4 tracking and collect SD hits.
        SEvt*                sev = (multithreaded || !cpu_recorder_enabled) ? nullptr
                                                                            : (primary.enabled ? SEvt::CreateOrReuse_EGPU()
                                                                                               : SEvt::CreateOrReuse_ECPU());
        EventTimingRecorder* local_timing = multithreaded ? shared_state->MakeWorkerTiming() : timing;

        SetUserAction(new PrimaryGenerator(cfg, sev, primary, local_timing));
        SetUserAction(new RunAction(cfg, shared_state, primary.enabled, local_timing, timing_metadata));
        SetUserAction(new EventAction(sev, shared_state, multithreaded && timing_metadata.gpu_dispatch != "threads", primary.enabled, local_timing));
        SetUserAction(new TrackingAction(sev));

        if (primary.split_optical)
            SetUserAction(new OpticalStackingAction);
        if (sev || primary.enabled)
            SetUserAction(new SteppingAction(sev, primary.enabled, bool(primary.split_optical)));
    }
};
