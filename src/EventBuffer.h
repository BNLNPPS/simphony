#pragma once

#include <cstddef>
#include <utility>
#include <variant>
#include <vector>

#include "scuda.h"
#include "squad.h"

#include "sphoton.h"

namespace simphony
{
/** Optical work owned by one Geant4 event until end-of-event submission. */
struct EventBuffer
{
    using Records = std::variant<std::vector<sphoton>, std::vector<quad6>>;

    EventBuffer(int event, Records data) :
        event_id(event),
        records(std::move(data))
    {
    }
    EventBuffer(EventBuffer&&) = default;
    EventBuffer& operator=(EventBuffer&&) = default;

    std::size_t photonCount() const
    {
        if (const auto* photons = std::get_if<std::vector<sphoton>>(&records))
            return photons->size();

        std::size_t count = 0;
        for (const auto& step : std::get<std::vector<quad6>>(records))
            count += step.numphoton();
        return count;
    }

    std::size_t genstepCount() const
    {
        if (const auto* steps = std::get_if<std::vector<quad6>>(&records))
            return steps->size();
        // The transport represents a nonempty array of input photons as one genstep.
        return std::get<std::vector<sphoton>>(records).empty() ? 0 : 1;
    }

    // Round the running event total so even one-photon steps share the work.
    std::size_t takeCpuPhotons(std::size_t count)
    {
        produced_photons += count;
        const auto previous = cpu_photons;
        cpu_photons = (produced_photons / 100) * cpu_percent + (produced_photons % 100) * cpu_percent / 100;
        return cpu_photons - previous;
    }

    int     event_id;
    Records records;

    // The CPU fraction is selected once, before tracking the charged primaries.
    unsigned    cpu_percent{};
    std::size_t produced_photons{};
    std::size_t cpu_photons{};
};
} // namespace simphony
