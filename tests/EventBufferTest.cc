/**
 * @file EventBufferTest.cc
 * @brief Checks photon-slot accounting and ownership transfer at end of event.
 */
#include "EventBuffer.h"

#include <limits>
#include <stdexcept>
#include <type_traits>

namespace
{
void require(bool condition)
{
    if (!condition)
        throw std::runtime_error("unexpected optical event buffer contents");
}
} // namespace

int main()
{
    static_assert(!std::is_copy_constructible_v<simphony::EventBuffer>);
    simphony::EventBuffer torch(7, std::vector<sphoton>{});
    require(torch.photonCount() == 0 && torch.genstepCount() == 0);
    auto& photons = std::get<std::vector<sphoton>>(torch.records);
    photons.resize(3);
    const auto*           data = photons.data();
    simphony::EventBuffer submitted(std::move(torch));
    require(submitted.event_id == 7 && submitted.photonCount() == 3 && submitted.genstepCount() == 1);
    require(std::get<std::vector<sphoton>>(submitted.records).data() == data);

    simphony::EventBuffer charged(8, std::vector<quad6>{});
    require(charged.photonCount() == 0 && charged.genstepCount() == 0);
    auto& steps = std::get<std::vector<quad6>>(charged.records);
    steps.resize(2);
    steps[0].set_numphoton(std::numeric_limits<unsigned>::max());
    steps[1].set_numphoton(1);
    require(charged.photonCount() == static_cast<std::size_t>(std::numeric_limits<unsigned>::max()) + 1);
    require(charged.genstepCount() == 2 && submitted.photonCount() == 3);

    // Successive small yields carry the fractional share across steps and components.
    simphony::EventBuffer split(9, std::vector<quad6>{});
    split.cpu_percent = 50;
    require(split.takeCpuPhotons(1) == 0);
    require(split.takeCpuPhotons(1) == 1);
    require(split.takeCpuPhotons(3) == 1);
    require(split.takeCpuPhotons(0) == 0);
    require(split.takeCpuPhotons(5) == 3);
    require(split.cpu_photons == 5 && split.produced_photons == 10);

    for (unsigned percent : {0u, 7u, 100u})
    {
        simphony::EventBuffer event(10, std::vector<quad6>{});
        event.cpu_percent = percent;
        std::size_t total = 0;
        for (unsigned i = 1; i <= 100; ++i)
        {
            total += event.takeCpuPhotons(1);
            require(total == i * percent / 100);
        }
        require(total == percent && event.produced_photons == 100);
    }
}
