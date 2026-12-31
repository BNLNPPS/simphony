#pragma once

#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "EventBuffer.h"
#include "sysrap/EventTiming.hh"

struct NP;
namespace simphony
{
struct GpuDevice;

struct GpuEventResult
{
    size_t              photons{};
    std::unique_ptr<NP> hits;

    size_t hitCount() const;
};

/** Combine nonempty event hit arrays in the supplied order, using the configured layout for an empty run. */
std::unique_ptr<NP> ConcatenateGpuHits(const std::vector<const NP*>& hits);

/** Transport one nonempty event on the calling thread's device and collect its hits.
 * A null buffer indicates that the serial recorder already prepared the inputs.
 */
GpuEventResult SimulateGpuEvent(int event_id, const EventBuffer* buffer, std::unique_ptr<NP>& input,
                                EventTimingRecorder* timing);

/** A bounded queue of complete Geant4 events served by one thread per visible GPU. */
class GpuThreadPool
{
  public:
    GpuThreadPool(const std::vector<GpuDevice>& devices, size_t batch_events);
    ~GpuThreadPool();

    /** Start a new run after the previous run has drained. */
    void BeginRun(EventTimingRecorder* master);
    /** Transfer an event at its Geant4 boundary. A full queue applies backpressure. */
    void Submit(EventBuffer buffer, size_t photons, size_t g4_hits, EventTimingRecorder* producer);
    bool Failed();
    /** Drain partial batches, merge GPU timings and return results keyed by event ID. */
    std::map<int, GpuEventResult> FinishRun(EventTimingRecorder* master);
    /** Join all workers after the final run has drained and report shutdown failures. */
    void Close();

  private:
    struct Job
    {
        EventBuffer                                     buffer;
        size_t                                          photons;
        size_t                                          g4_hits;
        size_t                                          required_slots;
        std::optional<EventTimingRecorder::QueuedEvent> timing;
    };

    struct Device
    {
        size_t                             max_slots{};
        std::string                        uuid;
        std::optional<EventTimingRecorder> timing;
    };

    std::vector<Job> TakeBatch(size_t max_slots, size_t max_gensteps);
    static std::vector<GpuEventResult> SimulateBatch(const std::vector<Job>& jobs, EventTimingRecorder* timing);
    void Serve(int ordinal);
    void Stop();
    void Fail(std::exception_ptr error);

    std::vector<Device>           devices_;
    const size_t                  batch_events_;
    std::vector<std::thread>      threads_;
    std::deque<Job>               pending_;
    std::map<int, GpuEventResult> results_;
    std::mutex                    mutex_;
    std::condition_variable       changed_;
    size_t                        ready_{};
    size_t                        active_{};
    bool                          draining_{};
    bool                          stopping_{};
    std::exception_ptr            error_;
};
} // namespace simphony
