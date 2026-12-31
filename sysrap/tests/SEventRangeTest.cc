#include "scuda.h"
#include "squad.h"

#include "sphoton.h"
#include "srec.h"

#include "sevent.h"

#include <stdexcept>

int main()
{
    sevent event{};
    event.index = 57;
    auto check = [&](unsigned slot, int event_index, unsigned local_index) {
        const auto range = event.event_range(slot);
        if (range.event_index != event_index || slot - range.photon_begin != local_index)
            throw std::runtime_error("Unexpected event or photon index for launch slot");
    };

    check(8, 57, 8);
    // Completion order can differ from event order. Include a single-photon event.
    const SEventRange ranges[] = {{0, 57}, {4, 51}, {5, 53}, {10, 52}};
    event.event_ranges = ranges;
    event.num_event_ranges = 4;
    check(0, 57, 0);
    check(3, 57, 3);
    check(4, 51, 0);
    check(5, 53, 0);
    check(9, 53, 4);
    check(10, 52, 0);
    check(16, 52, 6);
    event.zero();
    check(10, 0, 10);
}
