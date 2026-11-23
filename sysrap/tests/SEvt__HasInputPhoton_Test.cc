#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <unistd.h>

#include "SEventConfig.hh"
#include "SEvt.hh"

int main()
{
    const auto path = std::filesystem::temp_directory_path() /
                      ("SEvtInputPhoton-" + std::to_string(::getpid()) + ".npy");
    std::unique_ptr<NP> borrowed(sphoton::make_ephoton_array(1));
    borrowed->values<float>()[0] = 2.f;
    borrowed->save(path.c_str());
    SEventConfig::SetInputPhoton(path.c_str());
    SEvt* evt = SEvt::Create_EGPU();
    std::filesystem::remove(path);
    auto x = [&] {
        const NP* p = evt->getInputPhoton();
        return p->ebyte == 8 ? p->cvalues<double>()[0] : p->cvalues<float>()[0];
    };
    if (!evt->hasInputPhoton() || x() != 2.)
        throw std::runtime_error("Configured input photons were not loaded");

    evt->setFr(sframe::MakeFromTranslateExtent<float>(1.f, 0.f, 0.f, 10.f));
    evt->transformInputPhoton();
    if (x() != 3.)
        throw std::runtime_error("Reapplying the frame changed the input photons");
    evt->setInputPhoton(evt->getInputPhoton());
    if (evt->hasInputPhotonTransformed() || x() != 3.)
        throw std::runtime_error("Reusing the transformed photons invalidated the new input");

    evt->setInputPhoton(borrowed.get());
    evt->transformInputPhoton();
    borrowed->values<float>()[0] = 7.f;
    evt->setInputPhoton(borrowed.get());
    if (evt->getInputPhoton() != borrowed.get() || x() != 7.)
        throw std::runtime_error("Rebinding modified input photons retained a stale transform");
    evt->transformInputPhoton();
    if (x() != 8.)
        throw std::runtime_error("Frame transform ignored the replacement photons");

    delete evt;
    SEvt::Set(SEvt::EGPU, nullptr);
    if (borrowed->cvalues<float>()[0] != 7.f)
        throw std::runtime_error("Destroying the event invalidated caller-owned photons");

    const auto directory = path.parent_path() / path.stem();
    std::filesystem::create_directory(directory);
    const auto          record_path = directory / "record.npy";
    std::unique_ptr<NP> record(NP::Make<float>(1, 2, 4, 4));
    auto*               points = record->values<sphoton>();
    points[0].pos.x = 2.f;
    points[0].mom.y = 1.f;
    points[0].flagmask = TORCH;
    points[1] = points[0];
    points[1].pos.x = 10.f;
    points[1].time = 4.f;
    record->save(record_path.c_str());

    SEventConfig::SetInputPhoton(record_path.c_str());
    SEventConfig::SetInputPhotonRecordTime("[1:2]");
    std::unique_ptr<NP> photons(SEvt::LoadInputPhoton());
    unsetenv("CEGS"); // Simtrace reads records when no sampling grid is configured.
    SEventConfig::SetRGModeSimtrace();
    std::unique_ptr<NP> rays(SEvt::LoadInputPhoton());
    std::filesystem::remove_all(directory);
    if (!photons || !rays || !photons->has_shape(1, 4, 4) || !rays->has_shape(1, 4, 4))
        throw std::runtime_error("Expected one interpolated photon and one simtrace ray");
    const auto& photon = photons->cvalues<sphoton>()[0];
    const auto& ray = rays->cvalues<quad4>()[0];
    if (photon.pos.x != 4.f || photon.mom.y != 1.f || photon.time != 1.f ||
        ray.q0.f.x != 4.f || ray.q1.f.y != 1.f || ray.q0.f.w != 0.f)
        throw std::runtime_error("Record interpolation lost position, direction, or output layout");
}
