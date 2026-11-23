#include "SGpuWorkerLocal.hh"
#include <cassert>
#include <memory>
#include <sstream>

#include "QBase.hh"
#include "QBnd.hh"
#include "QCerenkov.hh"
#include "QProp.hh"
#include "QU.hh"
#include "qcerenkov.h"
#include "scuda.h"
#include "squad.h"

const QCerenkov* QCerenkov::INSTANCE = nullptr;
const QCerenkov* QCerenkov::Get()
{
    return SGpuWorkerLocal::get<QCerenkov>(INSTANCE);
}

qcerenkov* QCerenkov::MakeInstance() // static
{
    const QBase* base = QBase::Get();
    assert(base);

    const QBnd* bnd = QBnd::Get();
    assert(bnd);

    const QProp<float>* prop = QProp<float>::Get();
    // assert(prop);

    qcerenkov* ck = new qcerenkov;
    ck->base = base->d_base;
    ck->bnd = bnd->d_qb;
    ck->prop = prop ? prop->d_prop : nullptr;
    return ck;
}

QCerenkov::~QCerenkov()
{
    if (Get() == this)
        SGpuWorkerLocal::get<QCerenkov>(INSTANCE) = nullptr;
    delete cerenkov;
}

QCerenkov::QCerenkov() :
    cerenkov(nullptr),
    d_cerenkov(nullptr)
{
    std::unique_ptr<qcerenkov> owner(MakeInstance());
    d_cerenkov = QU::UploadArray<qcerenkov>(owner.get(), 1, "QCerenkov::QCerenkov/d_cerenkov.0");
    cerenkov = owner.release();
    SGpuWorkerLocal::get<QCerenkov>(INSTANCE) = this;
}

std::string QCerenkov::desc() const
{
    std::stringstream ss;
    ss << "QCerenkov"
       << " cerenkov " << cerenkov
       << " d_cerenkov " << d_cerenkov;
    return ss.str();
}
