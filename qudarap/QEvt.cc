#include "SGpuWorkerLocal.hh"
#include <csignal>
#include <cuda_runtime.h>
#include <limits>
#include <sstream>
#include <stdexcept>

#include "SEvt.hh"

#include "scuda.h"
#include "squad.h"

#include "sphoton.h"
#include "sphotonlite.h"

#include "sslice.h"

#ifndef PRODUCTION
#include "srec.h"
#include "sseq.h"
#include "stag.h"
#endif

#include "sevent.h"
#include "salloc.h"
#include "sstamp.h"
#include "ssys.h"

#include "sqat4.h"
#include "stran.h"

#include "SU.hh"
#include "SPM.hh"

#include "SComp.h"
#include "SGenstep.h"
#include "SEvent.hh"
#include "SEvt.hh"
#include "SEventConfig.hh"
#include "NP.hh"
#include "SLOG.hh"

#include "OpticksGenstep.h"

#include "QEvt.hh"
#include "QBuf.hh"
#include "QBuf.hh"
#include "QU.hh"


template struct QBuf<quad6> ;

bool QEvt::LIFECYCLE = ssys::getenvbool(QEvt__LIFECYCLE) ;

const plog::Severity QEvt::LEVEL = SLOG::EnvLevel("QEvt", "DEBUG");
QEvt* QEvt::INSTANCE = nullptr ;
QEvt* QEvt::Get()
{
    return SGpuWorkerLocal::get<QEvt>(INSTANCE);
}

const bool QEvt::SEvt_NPFold_VERBOSE  = ssys::getenvbool("QEvt__SEvt_NPFold_VERBOSE") ;

std::string QEvt::Desc() // static
{
    std::stringstream ss ;
    ss << "QEvt::Desc" << std::endl
       << " QEvt__SEvt_NPFold_VERBOSE     : " << ( SEvt_NPFold_VERBOSE     ? "YES" : "NO " ) << std::endl
       ;

    std::string str = ss.str();
    return str ;
}



sevent* QEvt::getDevicePtr() const
{
    return d_evt ;
}

/**
QEvt::QEvt
----------------

Canonical QEvt instance resides within QSim and is instanciated by QSim::QSim.
Instanciation allocates device buffers with sizes configured by SEventConfig


Holds:

* SEvt.hh:sev
* sevent.h:evt
* sevent.h:d_evt
* NP.hh:gs
* NP.hh:input_photon


Q: Where is the SEvt::EGPU instanciated ?

**/

QEvt::QEvt() :
    sev(SEvt::Get_EGPU()),
    photon_selector(sev ? sev->photon_selector : nullptr),
    photonlite_selector(sev ? sev->photonlite_selector : nullptr),
    evt(sev ? sev->evt : nullptr),
    d_evt(QU::device_alloc<sevent>(1, "QEvt::QEvt/sevent")),
    gs(nullptr),
    photon_slot_offset(0),
    input_photon(nullptr),
    upload_count(0)
{
    LOG(LEVEL);
    LOG_IF(info, LIFECYCLE) ;
    SGpuWorkerLocal::get<QEvt>(INSTANCE) = this;
    init();
}

/**
QEvt::init
--------------

Only configures limits, no allocation yet. Allocation happens in QEvt::setGenstep QEvt::setNumPhoton

HMM: hostside sevent.h instance could reside in SEvt together with photon_selector then hostside setup
can be common between the branches

**/

void QEvt::init()
{
    LOG_IF(fatal, !sev) << "QEvt instanciated before SEvt instanciated : this is not going to fly " ;

    assert(sev);
    assert(evt);
    assert(photon_selector);
    assert(photonlite_selector);

    LOG(LEVEL) << " QEvt::init calling SEvt/setCompProvider " ;
    sev->setCompProvider(this);

    init_SEvt();
}

void QEvt::init_SEvt()
{
    if(SEvt_NPFold_VERBOSE)
    {
        LOG(info) << " QEvt__SEvt_NPFold_VERBOSE : setting SEvt:setFoldVerbose " ;
        sev->setFoldVerbose(true);
    }
}


std::string QEvt::desc() const
{
    std::stringstream ss ;
    ss << evt->desc() << std::endl ;
    std::string s = ss.str();
    return s ;
}

std::string QEvt::desc_alloc() const
{
    salloc*           alloc = QU::GetAlloc();
    std::stringstream ss ;
    ss << "[QEvt::desc_alloc " << std::endl ;
    ss << ( alloc ? "salloc::desc" : "NO-salloc" ) << std::endl ;
    ss << ( alloc ? alloc->desc() : "" ) << std::endl ;
    ss << "]QEvt::desc_alloc " << std::endl ;
    std::string s = ss.str();
    return s ;
}



/**
QEvt::setGenstepUpload_NP
------------------------------

Canonically invoked from QSim::simulate and QSim::simtrace just prior to cx->launch

**/
int QEvt::setGenstepUpload_NP(const NP* gs_ )
{
    LOG_IF(info, SEvt::LIFECYCLE) << "[" ;
    int rc = setGenstepUpload_NP(gs_, nullptr );
    LOG_IF(info, SEvt::LIFECYCLE) << "]" ;
    return rc ;
}

/**
QEvt::setGenstepUpload_NP
-----------------------------

Uploads all OR a slice of the gensteps

**/

extern void QEvt_checkSeedCapacity(size_t num_seed, size_t max_slot); // QEvt.cu

int QEvt::setGenstepUpload_NP(const NP* gensteps, const sslice* gss)
{
    SGenstep::Check(gensteps);
    if (gensteps == nullptr)
        return 1;
    LOG(LEVEL) << " gs " << gensteps->sstr() << SGenstep::Desc(gensteps, 10);

    const size_t num_gs = gensteps->shape[0];
    const size_t gs_start = gss ? gss->gs_start : 0;
    const size_t gs_stop = gss ? gss->gs_stop : num_gs;
    if (gs_stop > num_gs || gs_start > gs_stop || gs_stop > std::numeric_limits<int>::max())
        throw std::out_of_range("Invalid genstep upload slice");
    if (gs_start == gs_stop)
        return 1;
    if (gs_stop - gs_start > evt->max_genstep)
        throw std::length_error("Genstep upload exceeds the event genstep capacity");

    // Validate the input before overwriting any part of the previous launch.
    const size_t num_seed = SGenstep::GetPhotonTotal(gensteps, gs_start, gs_stop);
    QEvt_checkSeedCapacity(num_seed, evt->max_slot);

    const auto* qq = reinterpret_cast<const quad6*>(gensteps->bytes());
    const int   rc = setGenstepUpload(qq, gs_start, gs_stop);
    if (rc != 0)
        return rc;

    gs = gensteps;
    photon_slot_offset = gss ? gss->ph_offset : 0;
    if(gss == nullptr) return rc ;


    bool gss_consistent = gss->ph_count == evt->num_photon ;
    LOG_IF(fatal, !gss_consistent )
        << " gss.desc " << gss->desc() << "\n"
        << " gss->ph_count " << gss->ph_count << "\n"
        << " evt->num_photon " << evt->num_photon << "\n"
        << " gss_consistent " << ( gss_consistent ? "YES" : "NO " ) << "\n"
        ;

    size_t last_rng_state_idx = gss->ph_offset + gss->ph_count ;
    bool in_range = last_rng_state_idx <= evt->max_curand ;

    LOG_IF(fatal, !in_range)
        << " gss.desc " << gss->desc() << "\n"
        << " gss->ph_offset " << gss->ph_offset << "\n"
        << " gss->ph_count " << gss->ph_count << "\n"
        << " gss->ph_offset + gss->ph_count " << last_rng_state_idx << "(last_rng_state_idx) must be <= max_curand for valid rng_state access\n"
        << " evt->max_curand " << evt->max_curand << "\n"
        << " evt->num_curand " << evt->num_curand << "\n"
        << " evt->max_slot " << evt->max_slot << "\n"
        ;

    assert( gss_consistent );
    assert( in_range );

    return rc ;
}

unsigned long long QEvt::get_photon_slot_offset() const
{
    return photon_slot_offset;
}


/**
QEvt::clear
--------------

This is called from QSim::reset
The former omission of gs deletion was reported by Ilker Parmaksiz.

**/

QEvt::~QEvt()
{
    clear();
}

void QEvt::clear()
{
    delete gs ;
    gs = nullptr ;
    if (d_event_ranges)
    {
        evt->event_ranges = nullptr;
        evt->num_event_ranges = 0;
    }
    input_photon.reset();
    if (d_input_photon)
    {
        evt->input_photon = nullptr;
        d_input_photon.reset();
    }
    photon_slot_offset = 0;
}

void QEvt::uploadEventRanges(const std::vector<std::pair<int, size_t>>& events, size_t total_photons)
{
    if (total_photons > evt->max_slot || total_photons > std::numeric_limits<unsigned>::max())
        throw std::length_error("Event batch exceeds launch capacity");

    std::vector<SEventRange> ranges;
    ranges.reserve(events.size());
    size_t offset = 0;
    for (const auto& [id, count] : events)
    {
        if (id < 0 || count == 0 || count > total_photons - offset)
            throw std::invalid_argument("Invalid event ID or photon count in GPU batch");
        ranges.push_back({static_cast<unsigned>(offset), SEventConfig::EventIndex(id)});
        offset += count;
    }
    if (offset != total_photons)
        throw std::invalid_argument("GPU batch photon count differs from genstep total");

    const size_t bytes = ranges.size() * sizeof(SEventRange);
    if (event_range_capacity < ranges.size())
    {
        SEventRange* device = nullptr;
        QUDA_CHECK(cudaMalloc(&device, bytes));
        d_event_ranges.reset(device);
        event_range_capacity = ranges.size();
    }
    QUDA_CHECK(cudaMemcpy(d_event_ranges.get(), ranges.data(), bytes, cudaMemcpyHostToDevice));
    evt->event_ranges = d_event_ranges.get();
    evt->num_event_ranges = static_cast<unsigned>(ranges.size());
}





/**
QEvt::setGenstepUpload
---------------------------

Switch to quad6* arg to allow direct from vector upload,

Recall that even with input photon running, still have gensteps.
If the number of gensteps is zero there are no photons and no launch.


1. if not already allocated QEvt::device_alloc_genstep_and_seed
   using configured sevent::max_genstep sevent::max_photon values

2. QU::copy_host_to_device the sevent::num_genstep
   and setting pointer sevent::genstep

3. QU::device_memset zeroing the seed buffer : this is needed
   for each launch, doing at initialization only is not sufficient.
   **This is a documented limitation of sysrap/iexpand.h**

4. QEvt::count_genstep_photons_and_fill_seed_buffer

   * calculates the total number of seeds (and photons) on device
     by adding the photons from each genstep and setting evt->num_seed

   * populates seed buffer using num photons per genstep from genstep buffer,
     which is the way each photon thread refers back to its genstep

5. setNumSimtrace/setInputPhoton/setNumPhoton which may allocate records


**/

int QEvt::setGenstepUpload(const quad6* qq0, int num_gs )
{
    return setGenstepUpload(qq0, 0, num_gs );
}

/**
QEvt::setGenstepUpload
-------------------------

HMM: evt->num_seed comes from summing the genstep photon counts


**/


int QEvt::setGenstepUpload(const quad6* qq0, int gs_start, int gs_stop )
{
    const quad6* qq = qq0 + gs_start ;


    LOG_IF(info, SEvt::LIFECYCLE) << "[" ;
#ifndef PRODUCTION
    sev->t_setGenstep_3 = sstamp::Now();
#endif

    int num_genstep = gs_stop - gs_start ;
    bool zero_genstep = num_genstep == 0 ;

    evt->num_genstep = num_genstep ;
    bool not_allocated = evt->genstep == nullptr && evt->seed == nullptr ;

    LOG_IF(info, LIFECYCLE) << " not_allocated " << ( not_allocated ? "YES" : "NO" ) ;

    LOG(LEVEL)
        << " gs_start " << gs_start
        << " gs_stop " << gs_stop
        << " evt.num_genstep " << evt->num_genstep
        << " not_allocated " << ( not_allocated ? "YES" : "NO" )
        << " zero_genstep " << ( zero_genstep ? "YES" : "NO " )
        ;

    if(not_allocated)
    {
        LOG(LEVEL) << "[ device_alloc_genstep_and_seed " ;
        device_alloc_genstep_and_seed() ;
        LOG(LEVEL) << "] device_alloc_genstep_and_seed " ;
    }


    bool num_gs_allowed = evt->num_genstep <= evt->max_genstep ;
    LOG_IF(fatal, !num_gs_allowed) << " evt.num_genstep " << evt->num_genstep << " evt.max_genstep " << evt->max_genstep ;
    assert( num_gs_allowed );

#ifndef PRODUCTION
    sev->t_setGenstep_4 = sstamp::Now();
#endif

    if( qq != nullptr )
    {
        LOG(LEVEL) << "[ QU::copy_host_to_device " ;
        QU::copy_host_to_device<quad6>( evt->genstep, (quad6*)qq, evt->num_genstep );
        LOG(LEVEL) << "] QU::copy_host_to_device " ;
    }

#ifndef PRODUCTION
    sev->t_setGenstep_5 = sstamp::Now();
#endif

    LOG(LEVEL) << "[ QU::device_memset " ;
    QU::device_memset<int>(   evt->seed,    0, evt->max_slot );  // was max_photon but max_slot makes more sense
    LOG(LEVEL) << "] QU::device_memset " ;

#ifndef PRODUCTION
    sev->t_setGenstep_6 = sstamp::Now();
#endif

    if(num_genstep > 0)
    {
        //count_genstep_photons();   // sets evt->num_seed
        //fill_seed_buffer() ;       // populates seed buffer
        LOG(LEVEL) << "[ count_genstep_photons_and_fill_seed_buffer " ;
        count_genstep_photons_and_fill_seed_buffer();   // combi-function doing what both the above do
        LOG(LEVEL) << "] count_genstep_photons_and_fill_seed_buffer " ;
    }
    else
    {
        LOG(error) << " num_genstep ZERO : proceed anyhow eg for low level QSimTest tests" ;
    }

#ifndef PRODUCTION
    sev->t_setGenstep_7 = sstamp::Now();
#endif

    int gencode0 = SGenstep::GetGencode(qq, 0) ; // gencode of first genstep or OpticksGenstep_INVALID for qq nullptr

    if(OpticksGenstep_::IsFrame(gencode0))   // OpticksGenstep_FRAME  (HMM: Obtuse, maybe change to SIMTRACE ?)
    {
        setNumSimtrace( evt->num_seed );
    }
    else if(OpticksGenstep_::IsInputPhoton(gencode0)) // OpticksGenstep_INPUT_PHOTON  (NOT: _TORCH)
    {
        setInputPhotonAndUpload();
    }
    else if(OpticksGenstep_::IsInputPhotonSimtrace(gencode0)) // OpticksGenstep_INPUT_PHOTON_SIMTRACE
    {
        setInputPhotonSimtraceAndUpload();
    }
    else
    {
        setNumPhoton( evt->num_seed );  // *HEAVY* : photon, rec, record may be allocated here depending on SEventConfig
    }
    upload_count += 1 ;

#ifndef PRODUCTION
    sev->t_setGenstep_8 = sstamp::Now();
#endif
    LOG_IF(info, SEvt::LIFECYCLE) << "]" ;


    int rc = zero_genstep ? 1 : 0 ;
    LOG_IF(error, rc != 0 ) << "No gensteps in SEvt::EGPU : ONLY OK WITH VERY LOW LEVEL TESTING eg QSimTest  " ;

    return rc ;
}






/**
QEvt::device_alloc_genstep_and_seed
-------------------------------------------

Allocates memory for genstep and seed, keeping device pointers within
the hostside sevent.h "evt->genstep" "evt->seed"

**/

void QEvt::device_alloc_genstep_and_seed()
{
    LOG_IF(info, LIFECYCLE) ;
    LOG(LEVEL)
        << " device_alloc genstep and seed "
        << " evt.max_genstep " << evt->max_genstep
        << " evt.max_slot " << evt->max_slot
        << " evt.max_photon " << evt->max_photon
        ;
    evt->genstep = QU::device_alloc<quad6>( evt->max_genstep, "QEvt::setGenstep/device_alloc_genstep_and_seed:quad6/max_genstep" ) ;
    evt->seed    = QU::device_alloc<int>(   evt->max_slot   , "QEvt::setGenstep/device_alloc_genstep_and_seed:int/max_slot" )  ;
                                     //     ^^^^^^^^^^^^^^^ was max_photon but max_slot now makes more sense

}

/** Upload the event's input photons as full records, including for compact output.
 * QEvt owns the gathered host copy and any separate input buffer until clear().
 */
void QEvt::setInputPhotonAndUpload()
{
    LOG_IF(info, LIFECYCLE) ;
    LOG(LEVEL);
    input_photon.reset(sev->gatherInputPhoton());
    checkInputPhoton();

    int numph = input_photon->shape[0] ;
    if (numph && !evt->with_photon())
    {
        // This event-local buffer is excluded from the persistent allocation history.
        sphoton* staging = nullptr;
        QUDA_CHECK(cudaMalloc(&staging, numph * sizeof(sphoton)));
        d_input_photon.reset(staging);
        evt->input_photon = d_input_photon.get();
    }
    setNumPhoton(numph);
    if (numph)
        QU::copy_host_to_device(evt->photon ? evt->photon : evt->input_photon, input_photon->cvalues<sphoton>(), numph);
}


void QEvt::setInputPhotonSimtraceAndUpload()
{
    LOG_IF(info, LIFECYCLE) ;
    LOG(LEVEL);
    input_photon.reset(sev->gatherInputPhoton());
    checkInputPhoton();

    int numph = input_photon->shape[0] ;
    setNumSimtrace( numph );
    QU::copy_host_to_device<quad4>( evt->simtrace, (quad4*)input_photon->bytes(), numph );
}



void QEvt::checkInputPhoton() const
{
    LOG_IF(fatal, input_photon == nullptr)
        << " INCONSISTENT : OpticksGenstep_INPUT_PHOTON by no input photon array "
        ;

    assert(input_photon);

    bool expected_shape = input_photon->has_shape( -1, 4, 4) ;
    bool expected_ebyte = input_photon->ebyte == 4 ;

    size_t numph = input_photon->shape[0] ;
    bool expected_numph = evt->num_seed == numph ;

    LOG_IF(fatal, !expected_shape) << " !expected_shape " << input_photon->sstr() ;
    LOG_IF(fatal, !expected_ebyte) << " !expected_ebyte " << input_photon->ebyte ;
    LOG_IF(fatal, !expected_numph) << " !expected_numph " << numph << " evt.num_seed " << ( evt ? evt->num_seed : -1 )  ;

    assert(expected_shape);
    assert(expected_ebyte);
    assert(expected_numph);
}




// TODO: how to avoid duplication between QEvt and SEvt ?

bool QEvt::hasGenstep() const { return evt->genstep != nullptr ; }
bool QEvt::hasSeed() const {    return evt->seed != nullptr ; }
bool QEvt::hasPhoton() const {  return evt->photon != nullptr ; }
bool QEvt::hasPhotonLite() const {  return evt->photonlite != nullptr ; }
bool QEvt::hasRecord() const { return evt->record != nullptr ; }
bool QEvt::hasRec() const    { return evt->rec != nullptr ; }
bool QEvt::hasSeq() const    { return evt->seq != nullptr ; }
bool QEvt::hasPrd() const    { return evt->prd != nullptr ; }
bool QEvt::hasTag() const    { return evt->tag != nullptr ; }
bool QEvt::hasFlat() const   { return evt->flat != nullptr ; }
bool QEvt::hasHit() const    { return evt->hit != nullptr ; }
bool QEvt::hasHitLite() const    { return evt->hitlite != nullptr ; }
bool QEvt::hasSimtrace() const  { return evt->simtrace != nullptr ; }




/**
QEvt::count_genstep_photons
------------------------------

thrust::reduce using strided iterator summing over GPU side gensteps

**/

extern "C" unsigned QEvt_count_genstep_photons(sevent* evt) ;
unsigned QEvt::count_genstep_photons()
{
   return QEvt_count_genstep_photons( evt );
}

/**
QEvt::fill_seed_buffer
---------------------------

Populates seed buffer using the number of photons from each genstep

The photon seed buffer is a device buffer containing integer indices referencing
into the genstep buffer. The seeds provide the association between the photon
and the genstep required to generate it.

**/

extern "C" void QEvt_fill_seed_buffer(sevent* evt );
void QEvt::fill_seed_buffer()
{
    LOG_IF(info, LIFECYCLE) ;
    QEvt_fill_seed_buffer( evt );
}

extern "C" void QEvt_count_genstep_photons_and_fill_seed_buffer(sevent* evt );
void QEvt::count_genstep_photons_and_fill_seed_buffer()
{
    LOG_IF(info, LIFECYCLE) ;
    QEvt_count_genstep_photons_and_fill_seed_buffer( evt );
}




NP* QEvt::getGenstep() const
{
    NP* _gs = const_cast<NP*>(gs) ; // const_cast so can use QEvt::gatherComponent_
    LOG(LEVEL) << " _gs " << ( _gs ? _gs->sstr() : "-" ) ;
    return _gs ;
}
NP* QEvt::getInputPhoton() const
{
    return input_photon.get();
}







/**
QEvt::gatherPhoton(NP* p) :  mutating API
-------------------------------------------

* QU::copy_device_to_host using (sevent)evt->photon/num_photon

  * sevent.h needs changing for each sub-launch


**/

void QEvt::gatherPhoton(NP* p) const
{

    bool expected_shape =  p->has_shape(evt->num_photon, 4, 4) ;
    LOG(expected_shape ? LEVEL : fatal) << "[ evt.num_photon " << evt->num_photon << " p.sstr " << p->sstr() << " evt.photon " << evt->photon ;
    LOG(info) << "[ evt.num_photon " << evt->num_photon << " p.sstr " << p->sstr() << " evt.photon " << evt->photon ;
    assert(expected_shape );

    int rc = QU::copy_device_to_host<sphoton>( (sphoton*)p->bytes(), evt->photon, evt->num_photon );

    LOG_IF(fatal, rc != 0)
         << " QU::copy_device_to_host photon FAILED "
         << " evt->photon " << ( evt->photon ? "Y" : "N" )
         << " evt->num_photon " <<  evt->num_photon
         ;

    if(rc != 0) std::raise(SIGINT) ;

    LOG(LEVEL) << "] evt.num_photon " << evt->num_photon  ;
}

NP* QEvt::gatherPhoton() const
{
    NP* p = sev->makePhoton();
    gatherPhoton(p);
    return p ;
}







void QEvt::gatherPhotonLite(NP* l) const
{
    bool expected_arr =  sphotonlite::expected(l);
    LOG(expected_arr ? LEVEL : fatal) << "[ evt.num_photon " << evt->num_photon << " l.sstr " << l->sstr() << " evt.photon " << evt->photon ;
    LOG(info) << "[ evt.num_photon " << evt->num_photon << " l.sstr " << l->sstr() << " evt.photon " << evt->photon ;
    assert(expected_arr );

    int rc = QU::copy_device_to_host<sphotonlite>( (sphotonlite*)l->bytes(), evt->photonlite, evt->num_photon );

    LOG_IF(fatal, rc != 0)
         << " QU::copy_device_to_host photonlite FAILED "
         << " evt->photonlite " << ( evt->photonlite ? "Y" : "N" )
         << " evt->num_photon " <<  evt->num_photon
         ;

    if(rc != 0) std::raise(SIGINT) ;

    LOG(LEVEL) << "] evt.num_photon " << evt->num_photon  ;
}


NP* QEvt::gatherPhotonLite() const
{
    NP* l = sev->makePhotonLite();
    gatherPhotonLite(l);
    return l ;
}

/**
 * Gensteps originate on host and are uploaded to device. Gathering from the
 * device returns the currently uploaded launch slice.
 */
NP* QEvt::gatherGenstepFromDevice() const
{
    NP* a = NP::Make<float>(evt->num_genstep, 6, 4);
    QU::copy_device_to_host<quad6>((quad6*)a->bytes(), evt->genstep, evt->num_genstep);
    return a;
}

#ifndef PRODUCTION

NP* QEvt::gatherSeed() const
{
    bool has_seed = hasSeed() ;
    LOG_IF(fatal, !has_seed) << " gatherSeed called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_seed) return nullptr ;
    NP* s = NP::Make<int>( evt->num_seed );   // TODO: use SEvt::makeSeed
    QU::copy_device_to_host<int>( (int*)s->bytes(), evt->seed, evt->num_seed );
    return s ;
}

NP* QEvt::gatherDomain() const { return sev ? sev->gatherDomain() : nullptr ; }


void QEvt::gatherSimtrace(NP* t) const
{
    LOG(LEVEL) << "[ evt.num_simtrace " << evt->num_simtrace << " t.sstr " << t->sstr() << " evt.simtrace " << evt->simtrace ;
    assert( t->has_shape(evt->num_simtrace, 4, 4) );
    QU::copy_device_to_host<quad4>( (quad4*)t->bytes(), evt->simtrace, evt->num_simtrace );
    LOG(LEVEL) << "] evt.num_simtrace " << evt->num_simtrace  ;
}
NP* QEvt::gatherSimtrace() const
{
    bool has_simtrace = hasSimtrace();
    LOG_IF(LEVEL, !has_simtrace) << " getSimtrace called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_simtrace) return nullptr ;
    NP* t = NP::Make<float>( evt->num_simtrace, 4, 4);   // TODO: use SEvt::makeSimtrace ?
    gatherSimtrace(t);
    return t ;
}

void QEvt::gatherSeq(NP* seq) const
{
    bool has_seq = hasSeq();
    if(!has_seq) return ;
    LOG(LEVEL) << "[ evt.num_seq " << evt->num_seq << " seq.sstr " << seq->sstr() << " evt.seq " << evt->seq ;
    assert( seq->has_shape(evt->num_seq, 2) );
    QU::copy_device_to_host<sseq>( (sseq*)seq->bytes(), evt->seq, evt->num_seq );
    LOG(LEVEL) << "] evt.num_seq " << evt->num_seq  ;
}
NP* QEvt::gatherSeq() const
{
    bool has_seq = hasSeq();
    LOG_IF(LEVEL, !has_seq) << " gatherSeq called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_seq) return nullptr ;

    NP* seq = sev->makeSeq();

    gatherSeq(seq);
    return seq ;
}



NP* QEvt::gatherPrd() const
{
    bool has_prd = hasPrd();
    LOG_IF(LEVEL, !has_prd) << " gatherPrd called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_prd) return nullptr ;

    NP* prd = sev->makePrd();
    LOG(LEVEL) << " evt.num_prd " << evt->num_prd ;
    QU::copy_device_to_host<quad2>( (quad2*)prd->bytes(), evt->prd, evt->num_prd );
    return prd ;
}

NP* QEvt::gatherTag() const
{
    bool has_tag = hasTag() ;
    LOG_IF(LEVEL, !has_tag) << " gatherTag called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_tag) return nullptr ;

    NP* tag = sev->makeTag();
    LOG(LEVEL) << " evt.num_tag " << evt->num_tag << " tag.desc " << tag->desc() ;
    QU::copy_device_to_host<stag>( (stag*)tag->bytes(), evt->tag, evt->num_tag );
    return tag ;
}

NP* QEvt::gatherFlat() const
{
    bool has_flat = hasFlat();
    LOG_IF(LEVEL, !has_flat) << " gatherFlat called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_flat) return nullptr ;

    NP* flat = sev->makeFlat();
    LOG(LEVEL) << " evt.num_flat " << evt->num_flat << " flat.desc " << flat->desc() ;
    QU::copy_device_to_host<sflat>( (sflat*)flat->bytes(), evt->flat, evt->num_flat );
    return flat ;
}

#endif

NP* QEvt::gatherRecord() const
{
    bool has_record = hasRecord() ;
    LOG_IF(LEVEL, !has_record) << " gatherRecord called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_record) return nullptr ;

    NP* r = sev->makeRecord();

    LOG(LEVEL) << " evt.num_record " << evt->num_record ;
    QU::copy_device_to_host<sphoton>( (sphoton*)r->bytes(), evt->record, evt->num_record );
    return r ;
}

#ifndef PRODUCTION

NP* QEvt::gatherRec() const
{
    NP* r = nullptr ;
    bool has_rec = hasRec();
    LOG_IF(LEVEL, !has_rec ) << " gatherRec called when there is no such array, use SEventConfig::SetCompMask to avoid " ;
    if(!has_rec) return nullptr ;

    r = sev->makeRec();

    LOG(LEVEL)
        << " evt.num_photon " << evt->num_photon
        << " evt.max_rec " << evt->max_rec
        << " evt.num_rec " << evt->num_rec
        << " evt.num_photon*evt.max_rec " << evt->num_photon*evt->max_rec
        ;

    assert( evt->num_photon*evt->max_rec == evt->num_rec );

    QU::copy_device_to_host<srec>( (srec*)r->bytes(), evt->rec, evt->num_rec );
    return r ;
}
#endif

/**
QEvt::getNumHit  TODO:rejig
-----------------------------------

HMM: applies photon_selector to the GPU photon array, thats surprising
for a "get" method... TODO: maybe rearrange to do that once only
at the gatherHit stage and subsequently just get the count from
SEvt::fold

**/


size_t QEvt::getNumHit() const
{
    assert( evt->photon );
    assert( evt->num_photon );
    LOG_IF(info, LIFECYCLE) ;

    evt->num_hit = SU::count_if_sphoton( evt->photon, evt->num_photon, *photon_selector );

    LOG(LEVEL) << " evt.photon " << evt->photon << " evt.num_photon " << evt->num_photon << " evt.num_hit " << evt->num_hit ;
    return evt->num_hit ;
}



size_t QEvt::getNumHitLite() const
{
    assert( evt->photonlite );
    assert( evt->num_photonlite );
    assert( 0 && "WHO CALLS THIS : BETTER TO GET FROM ALREADY GATHERED ?");

    LOG_IF(info, LIFECYCLE) ;

    evt->num_hitlite = SU::count_if_sphotonlite( evt->photonlite, evt->num_photonlite, *photonlite_selector );

    LOG(LEVEL) << " evt.photonlite " << evt->photonlite << " evt.num_photonlite " << evt->num_photonlite << " evt.num_hitlite " << evt->num_hitlite ;
    return evt->num_hitlite ;
}

/**
QEvt::gatherHit
------------------

1. on device count *evt.num_hit* passing the photon *photon_selector*

7. return NP hits array to caller, who becomes owner of the array

Note that the device hits array is allocated and freed for each launch.
This is due to the expectation that the number of hits will vary greatly from launch to launch
unlike the number of photons which is expected to be rather similar for most launches other than
remainder last launches.

The alternative to this dynamic "busy" handling of hits would be to reuse a fixed hits buffer
sized to max_photons : that however seems unpalatable due it always doubling up GPU memory for
photons and hits.

hitmask metadata was formerly placed on the hit array,
subsequently moved to domain_meta as domain should
always be present, unlike hits.

**/

NP* QEvt::gatherHit() const
{
    // hasHit (more correctly "hasHitArray") at this juncture is misleadingly always false,
    // because the hits array is derived (selecting from the photons) by *gatherHit_*

    bool has_photon = hasPhoton();

    LOG_IF(LEVEL, !has_photon) << " gatherHit called when there is no photon array " ;
    if(!has_photon) return nullptr ;

    NP* hit = gatherHit_(evt);

    LOG(LEVEL)
        << " evt.photon " << evt->photon
        << " evt.num_photon " << evt->num_photon
        << " evt.num_hit " << evt->num_hit
        << " hit " << ( hit ? hit->sstr() : "-" )
        << " photon_selector.hitmask " << photon_selector->hitmask
        << " SEventConfig::HitMask " << SEventConfig::HitMask()
        << " SEventConfig::HitMaskLabel " << SEventConfig::HitMaskLabel()
        << " SEventConfig::ModeLite " << SEventConfig::ModeLite()
        << " SEventConfig::ModeMerge " << SEventConfig::ModeMerge()
        ;

    return hit ;
}



















NP* QEvt::gatherHitLite() const
{
    // hasHitLite at this juncture is misleadingly always false,
    // because the hitlite array is derived by *gatherHitLite_* which  selects from the photonlite

    bool has_photonlite = hasPhotonLite();

    LOG_IF(LEVEL, !has_photonlite) << " gatherHitLite called when there is no photonlite array " ;
    if(!has_photonlite) return nullptr ;

    NP* hitlite = gatherHitLite_(evt);

    LOG(LEVEL)
        << " evt.photonlite " << evt->photonlite
        << " evt.num_photonlite " << evt->num_photonlite
        << " evt.num_hitlite " << evt->num_hitlite
        << " hitlite " << ( hitlite ? hitlite->sstr() : "-" )
        << " photonlite_selector.hitmask " << photonlite_selector->hitmask
        << " SEventConfig::HitMask " << SEventConfig::HitMask()
        << " SEventConfig::HitMaskLabel " << SEventConfig::HitMaskLabel()
        << " SEventConfig::ModeLite " << SEventConfig::ModeLite()
        << " SEventConfig::ModeMerge " << SEventConfig::ModeMerge()
        ;

    return hitlite ;
}



/**
QEvt::gatherHitLiteMerged
---------------------------

This selects from photonlite and then merges that
both on GPU before gathering back the merged hits to CPU

NB with multi-launch a further final merge is required,
that is invoked from QSim::simulate



**/

NP* QEvt::gatherHitLiteMerged() const
{
    bool has_photonlite = hasPhotonLite();
    LOG_IF(LEVEL, !has_photonlite) << " gatherHitLiteMerged called when there is no photonlite array " ;
    if(!has_photonlite) return nullptr ;

    cudaStream_t stream = 0 ;
    NP* hitlitemerged = PerLaunchMerge<sphotonlite>(evt, stream);

    LOG(LEVEL)
        << " evt.photonlite " << evt->photonlite
        << " evt.num_photonlite " << evt->num_photonlite
        << " evt.num_hitlitemerged " << evt->num_hitlitemerged
        << " hitlitemerged " << ( hitlitemerged ? hitlitemerged->sstr() : "-" )
        << " photonlite_selector.hitmask " << photonlite_selector->hitmask
        << " SEventConfig::HitMask " << SEventConfig::HitMask()
        << " SEventConfig::HitMaskLabel " << SEventConfig::HitMaskLabel()
        << " SEventConfig::ModeLite " << SEventConfig::ModeLite()
        << " SEventConfig::ModeMerge " << SEventConfig::ModeMerge()
        << " SEventConfig::MergeWindow " << SEventConfig::MergeWindow()
        ;

    return hitlitemerged ;
}

NP* QEvt::gatherHitMerged() const
{
    bool has_photon = hasPhoton();
    LOG_IF(LEVEL, !has_photon) << " gatherHitMerged called when there is no photon array " ;
    if(!has_photon) return nullptr ;

    cudaStream_t stream = 0 ;
    NP* hitmerged = PerLaunchMerge<sphoton>(evt, stream);

    LOG(LEVEL)
        << " evt.photon " << evt->photon
        << " evt.num_photon " << evt->num_photon
        << " evt.num_hitmerged " << evt->num_hitmerged
        << " hitmerged " << ( hitmerged ? hitmerged->sstr() : "-" )
        << " photon_selector.hitmask " << photon_selector->hitmask
        << " SEventConfig::HitMask " << SEventConfig::HitMask()
        << " SEventConfig::HitMaskLabel " << SEventConfig::HitMaskLabel()
        << " SEventConfig::ModeLite " << SEventConfig::ModeLite()
        << " SEventConfig::ModeMerge " << SEventConfig::ModeMerge()
        << " SEventConfig::MergeWindow " << SEventConfig::MergeWindow()
        ;

    return hitmerged ;
}











/**
QEvt::gatherHit_
--------------------

1. allocate *evt.hit* GPU buffer using *evt.num_hit*
2. SU::copy_if_device_to_device_presized_sphoton from *evt.photon* to *evt.hit* using the *photon_selector*
3. host allocate the NP hits array using *evt.num_hit*
4. copy hits from device to the host NP hits array
5. free *evt.hit* on device


**/



NP* QEvt::gatherHit_(sevent* source) const
{
    LOG_IF(info, LIFECYCLE) ;

    source->num_hit = SU::count_if_sphoton(source->photon, source->num_photon, *photon_selector);
    if (!source->num_hit)
        return nullptr;
    source->hit = QU::device_alloc<sphoton>(source->num_hit, "QEvt::gatherHit_:sphoton");
    SU::copy_if_device_to_device_presized_sphoton(source->hit, source->photon, source->num_photon, *photon_selector);
    NP* hit = sphoton::zeros(source->num_hit);
    QU::copy_device_to_host<sphoton>((sphoton*)hit->bytes(), source->hit, source->num_hit);
    QU::device_free<sphoton>(source->hit);
    source->hit = nullptr;

    LOG(LEVEL) << " hit.sstr " << hit->sstr() ;

    return hit ;
}


NP* QEvt::gatherHitLite_(sevent* source) const
{
    LOG_IF(info, LIFECYCLE) ;

    source->num_hitlite = SU::count_if_sphotonlite(source->photonlite, source->num_photonlite, *photonlite_selector);
    if (!source->num_hitlite)
        return nullptr;
    source->hitlite = QU::device_alloc<sphotonlite>(source->num_hitlite, "QEvt::gatherHitLite_:sphotonlite");
    SU::copy_if_device_to_device_presized_sphotonlite(
        source->hitlite, source->photonlite, source->num_photonlite, *photonlite_selector);
    NP* hitlite = sphotonlite::zeros(source->num_hitlite);
    QU::copy_device_to_host<sphotonlite>((sphotonlite*)hitlite->bytes(), source->hitlite, source->num_hitlite);
    QU::device_free<sphotonlite>(source->hitlite);
    source->hitlite = nullptr;

    LOG(LEVEL) << " hitlite.sstr " << hitlite->sstr() ;

    return hitlite ;
}

NP* QEvt::gatherEventHits(size_t offset, size_t count) const
{
    // Select and merge within event boundaries. Compact hits have no photon
    // index, and even equal sensor/time keys must stay separate across events.
    sevent view{};
    if (SEventConfig::ModeLite())
    {
        view.photonlite = evt->photonlite + offset;
        view.num_photonlite = count;
        return SEventConfig::ModeMerge() ? PerLaunchMerge<sphotonlite>(&view, 0) : gatherHitLite_(&view);
    }
    view.photon = evt->photon + offset;
    view.num_photon = count;
    return SEventConfig::ModeMerge() ? PerLaunchMerge<sphoton>(&view, 0) : gatherHit_(&view);
}



/**
QEvt::PerLaunchMerge
----------------------

Canonical usage from::

    QEvt::gatherHitMerged
    QEvt::gatherHitLiteMerged

Where those get invoked from SEvt::gather called from QSim::simulate

**/

template<typename T>
NP* QEvt::PerLaunchMerge(sevent* evt, cudaStream_t stream ) // static
{
    // below four calls return whats appropriate depending on template type of sphoton OR sphotonlite
    // dealing with either  photonlite/hitlitemerged OR photon/hitmerged

    T* d_in = evt->get_photon_ptr<T>();
    size_t num_in = evt->get_photon_num<T>();

    T** d_out_ref = evt->get_hitmerged_ptr_ref<T>();
    size_t* num_out_ref = evt->get_hitmerged_num_ref<T>();

    SPM::merge_partial_select(
         d_in,
         num_in,
         d_out_ref,
         num_out_ref,
         SEventConfig::HitMask(),
         SEventConfig::MergeWindow(),
         stream);

    std::unique_ptr<NP> out;
    try
    {
        out.reset(T::zeros(*num_out_ref));
        if (*d_out_ref)
        {
            QUDA_CHECK(cudaMemcpyAsync(out->bytes(), *d_out_ref, *num_out_ref * sizeof(T), cudaMemcpyDeviceToHost, stream));
            QUDA_CHECK(cudaFreeAsync(*d_out_ref, stream));
            *d_out_ref = nullptr;
        }
        QUDA_CHECK(cudaStreamSynchronize(stream));
    }
    catch (...)
    {
        if (*d_out_ref)
            cudaFreeAsync(*d_out_ref, stream);
        *d_out_ref = nullptr;
        *num_out_ref = 0;
        cudaStreamSynchronize(stream); // Finish any pending download before releasing its host array.
        throw;
    }
    LOG(LEVEL) << " out.sstr " << out->sstr();
    return out.release();
}

template NP* QEvt::PerLaunchMerge<sphoton>(    sevent* evt, cudaStream_t stream);
template NP* QEvt::PerLaunchMerge<sphotonlite>(sevent* evt, cudaStream_t stream);

/**
QEvt::FinalMerge
----------------

The canonical argument array this is used with is concat_hitlitemerged
invoked from QSim::simulate_final_merge

Conceptually the FinalMerge and PerLaunchMerge use the same processing
with both flagmask selection and hit merging using (identity,timebucket) key
with typical ``event.merge_window`` of 1 ns. However the two cases differ
in their inputs:

+----------------+---------------------------------------+----------------------------------+
| Method         |  Input                                |   Output                         |
+================+=======================================+==================================+
| PerLaunchMerge |  photonlite device array              |  hitlitemerged NP array on host  |
+----------------+---------------------------------------+----------------------------------+
| FinalMerge     |  concat hitlitemerge NP array on host |  ditto                           |
+----------------+---------------------------------------+----------------------------------+

**/

template<typename T>
NP* QEvt::FinalMerge(const NP* all, cudaStream_t stream ) // static
{
    const NP_future     result = FinalMerge_async<T>(all, stream);
    std::unique_ptr<NP> hits(result.arr);
    const cudaError_t   sync_status = cudaEventSynchronize(result.ready);
    if (sync_status != cudaSuccess)
        cudaStreamSynchronize(stream); // Finish any pending download before releasing the host array.
    const cudaError_t destroy_status = cudaEventDestroy(result.ready);
    QUDA_CHECK(sync_status);
    QUDA_CHECK(destroy_status);
    return hits.release();
}

template NP* QEvt::FinalMerge<sphoton>(    const NP* all, cudaStream_t stream);
template NP* QEvt::FinalMerge<sphotonlite>(const NP* all, cudaStream_t stream);






/**
QEvt::FinalMerge_async
-----------------------

**/


template<typename T>
NP_future QEvt::FinalMerge_async(const NP* all, cudaStream_t stream ) // static
{
    const size_t num_all = all->num_items();
    T*           input = nullptr;
    T*           hits = nullptr;
    size_t       count = 0;
    NP_future    result;
    try
    {
        if (num_all)
        {
            QUDA_CHECK(cudaMallocAsync(&input, num_all * sizeof(T), stream));
            QUDA_CHECK(cudaMemcpyAsync(input, all->bytes(), num_all * sizeof(T), cudaMemcpyHostToDevice, stream));
        }
        SPM::merge_partial_select(input, num_all, &hits, &count, SPM::ALREADY_HITMASK_SELECTED, SEventConfig::MergeWindow(), stream);
        if (input && input != hits)
            QUDA_CHECK(cudaFreeAsync(input, stream));
        input = nullptr; // A zero-window merge transfers the input allocation to hits.
        result.arr = T::zeros(count);
        if (hits)
        {
            QUDA_CHECK(cudaMemcpyAsync(result.arr->bytes(), hits, count * sizeof(T), cudaMemcpyDeviceToHost, stream));
            QUDA_CHECK(cudaFreeAsync(hits, stream));
            hits = nullptr;
        }
        QUDA_CHECK(cudaEventCreateWithFlags(&result.ready, cudaEventDisableTiming));
        QUDA_CHECK(cudaEventRecord(result.ready, stream));
        return result;
    }
    catch (...)
    {
        if (input)
            cudaFreeAsync(input, stream);
        if (hits && hits != input)
            cudaFreeAsync(hits, stream);
        if (result.ready)
            cudaEventDestroy(result.ready);
        cudaStreamSynchronize(stream); // Finish any pending copy before the host arrays can be released.
        delete result.arr;
        throw;
    }
}

template NP_future QEvt::FinalMerge_async<sphoton>(const NP* all, cudaStream_t stream);
template NP_future QEvt::FinalMerge_async<sphotonlite>(const NP* all, cudaStream_t stream);

/**
QEvt::getMeta
-----------------

SCompProvider method, canonically used from SEvt::endOfEvent/SEvt::gather_metadata

**/

std::string QEvt::getMeta() const
{
    return sev->meta ;
}

const char* QEvt::getTypeName() const
{
    return TYPENAME ;
}

/**
QEvt::gatherComponent
------------------------

Invoked for example by SEvt::gather_components via the SCompProvider protocol

**/

NP* QEvt::gatherComponent(unsigned cmp) const
{
    LOG(LEVEL) << "[ cmp " << cmp ;
    unsigned gather_mask = SEventConfig::GatherComp();
    bool proceed = (gather_mask & cmp) != 0 ;
    NP* a = proceed ? gatherComponent_(cmp) : nullptr ;
    LOG(LEVEL) << "[ cmp " << cmp << " proceed " << proceed << " a " <<  a ;
    return a ;
}

/**
QEvt::gatherComponent_
-------------------------

Gather downloads from device, get accesses from host

**/

NP* QEvt::gatherComponent_(unsigned cmp) const
{
    if (cmp == SCOMP_INPHOTON)
        return input_photon ? input_photon->copy() : nullptr;

    NP* a = nullptr ;
    switch(cmp)
    {
        case SCOMP_PHOTON:        a = gatherPhoton()            ; break ;
        case SCOMP_PHOTONLITE:    a = gatherPhotonLite()        ; break ;
        case SCOMP_HIT:           a = gatherHit()               ; break ;
        case SCOMP_HITLITE:       a = gatherHitLite()           ; break ;
        case SCOMP_HITLITEMERGED: a = gatherHitLiteMerged()     ; break ;
        case SCOMP_HITMERGED:     a = gatherHitMerged()         ; break ;
        case SCOMP_RECORD:        a = gatherRecord();             break;
        case SCOMP_GENSTEP:
            a = gatherGenstepFromDevice();
            break;
#ifndef PRODUCTION
        case SCOMP_DOMAIN:    a = gatherDomain()      ; break ;
        case SCOMP_REC:       a = gatherRec()      ; break ;
        case SCOMP_SEQ:       a = gatherSeq()      ; break ;
        case SCOMP_PRD:       a = gatherPrd()      ; break ;
        case SCOMP_SEED:      a = gatherSeed()     ; break ;
        case SCOMP_SIMTRACE:  a = gatherSimtrace() ; break ;
        case SCOMP_TAG:       a = gatherTag()      ; break ;
        case SCOMP_FLAT:      a = gatherFlat()     ; break ;
#endif
    }
    return a ;
}

/**
QEvt::setNumPhoton
---------------------

At the first call when evt.photon is nullptr allocation on device is done.

Canonically invoked internally from QEvt::setGenstep but may be invoked
directly from "friendly" photon only tests without use of gensteps.

1. Sets evt->num_photon which asserts that is within allowed *evt->max_photon*
2. allocates buffers for all configured arrays (how heavy depends on configured array sizes)
3. calls *uploadEvt* (lightweight, just counts and pointers)

Per-bounce buffers are zero-initialized on allocation. Before each subsequent
launch, clear the active rows because photons can stop at different bounces.

**/

void QEvt::setNumPhoton(size_t num_photon )
{
    LOG_IF(info, LIFECYCLE) << " num_photon " << num_photon ;
    LOG(LEVEL);

    sev->setNumPhoton(num_photon);

    if (evt->no_photon_or_photonlite_alloc())
        device_alloc_photon();
    else if (num_photon)
    {
        if (evt->record)
            QUDA_CHECK(cudaMemset(evt->record, 0, evt->num_record * sizeof(*evt->record)));
#ifndef PRODUCTION
        if (evt->rec)
            QUDA_CHECK(cudaMemset(evt->rec, 0, evt->num_rec * sizeof(*evt->rec)));
        if (evt->prd)
            QUDA_CHECK(cudaMemset(evt->prd, 0, evt->num_prd * sizeof(*evt->prd)));
#endif
    }

    uploadEvt();
}


void QEvt::setNumSimtrace(size_t num_simtrace)
{
    sev->setNumSimtrace(num_simtrace);
    if( evt->simtrace == nullptr ) device_alloc_simtrace();
    uploadEvt();
}




/**
QEvt::device_alloc_photon
----------------------------

Buffers are allocated on device and the device pointers are collected
into hostside sevent.h "evt"

Q: With multi-launch within an event running, is this called for every launch ?
A: NO IT SHOULD NOT (WOULD BE A LEAK IF IT DID)
   Although QEvt::setNumPhoton is necessarily called for every launch by QEvt::setGenstepUpload
   the noalloc check means that this only gets called the first time which allocs with
   the size of arrays based on max_slot (the maximum possible number of photons in one launch)
   allowing reuse of the same buffers.

::

    BP=QEvt::device_alloc_photon cxs_min.sh

    (gdb) bt
    #0  QEvt::device_alloc_photon (this=0x186569c0) at /home/blyth/opticks/qudarap/QEvt.cc:1370
    #1  0x00007ffff5ec1a37 in QEvt::setNumPhoton (this=0x186569c0, num_photon=257899584) at /home/blyth/opticks/qudarap/QEvt.cc:1337
    #2  0x00007ffff5ebb428 in QEvt::setGenstepUpload (this=0x186569c0, qq0=0x1dba8700, gs_start=0, gs_stop=16) at /home/blyth/opticks/qudarap/QEvt.cc:426
    #3  0x00007ffff5eb9efa in QEvt::setGenstepUpload_NP (this=0x186569c0, gs_=0x1e6a8780, gss_=0x1e6262e0) at /home/blyth/opticks/qudarap/QEvt.cc:225
    #4  0x00007ffff5e716c9 in QSim::simulate (this=0x18656a20, eventID=0, reset_=true) at /home/blyth/opticks/qudarap/QSim.cc:481
    #5  0x00007ffff7e35b54 in CSGOptiX::simulate (this=0x1866b3e0, eventID=0, reset=true) at /home/blyth/opticks/CSGOptiX/CSGOptiX.cc:777
    #6  0x00007ffff7e3255c in CSGOptiX::SimulateMain () at /home/blyth/opticks/CSGOptiX/CSGOptiX.cc:177
    #7  0x0000000000404a95 in main (argc=1, argv=0x7fffffffaf28) at /home/blyth/opticks/CSGOptiX/tests/CSGOptiXSMTest.cc:13
    (gdb)


Q: Are these buffers ever dealloc ?
A: NO, dont think so : same buffers reused for all launches of all events so
   they get "cleaned up" when the CUDA context is reclaimed

**/

void QEvt::device_alloc_photon()
{
    LOG_IF(info, LIFECYCLE) ;
    SetAllocMeta(QU::GetAlloc(), evt); // do this first as memory errors likely to happen in following lines

    bool with_photon     = evt->with_photon();
    bool with_photonlite = evt->with_photonlite();
    bool noalloc = evt->no_photon_or_photonlite_alloc();


    LOG(LEVEL)
        << " evt.max_slot   " << evt->max_slot
        << " evt.max_record " << evt->max_record
        << " evt.max_photon " << evt->max_photon
        << " evt.num_photon " << evt->num_photon
#ifndef PRODUCTION
        << " evt.num_record " << evt->num_record
        << " evt.num_rec    " << evt->num_rec
        << " evt.num_seq    " << evt->num_seq
        << " evt.num_prd    " << evt->num_prd
        << " evt.num_tag    " << evt->num_tag
        << " evt.num_flat   " << evt->num_flat
        << " evt.with_photon " << evt->with_photon()
        << " evt.with_photonlite " << evt->with_photonlite()
        << " evt.noalloc " << noalloc
#endif
        ;

    assert( noalloc );

    bool with_record = SEventConfig::GatherRecord() && evt->max_record > 0;

    evt->photon     = with_photon     ? QU::device_alloc_zero<sphoton>(     evt->max_slot, "QEvt::device_alloc_photon/max_slot*sizeof(sphoton)"     ) : nullptr ;
    evt->photonlite = with_photonlite ? QU::device_alloc_zero<sphotonlite>( evt->max_slot, "QEvt::device_alloc_photon/max_slot*sizeof(sphotonlite)" ) : nullptr ;
    evt->record = with_record ? QU::device_alloc_zero<sphoton>(evt->max_slot * evt->max_record, "max_slot*max_record*sizeof(sphoton)") : nullptr;

#ifndef PRODUCTION
    evt->rec     = evt->max_rec    > 0 ? QU::device_alloc_zero<srec>(    evt->max_slot * evt->max_rec   , "max_slot*max_rec*sizeof(srec)"    ) : nullptr ;
    evt->prd     = evt->max_prd    > 0 ? QU::device_alloc_zero<quad2>(   evt->max_slot * evt->max_prd   , "max_slot*max_prd*sizeof(quad2)"    ) : nullptr ;
    evt->seq     = evt->max_seq   == 1 ? QU::device_alloc_zero<sseq>(    evt->max_slot                  , "max_slot*sizeof(sseq)"    ) : nullptr ;
    evt->tag     = evt->max_tag   == 1 ? QU::device_alloc_zero<stag>(    evt->max_slot                  , "max_slot*sizeof(stag)"    ) : nullptr ;
    evt->flat    = evt->max_flat  == 1 ? QU::device_alloc_zero<sflat>(   evt->max_slot                  , "max_slot*sizeof(sflat)"   ) : nullptr ;
#endif

    LOG(LEVEL) << desc() ;
    LOG(LEVEL) << desc_alloc() ;
}



/**
QEvt::SetAllocMeta
---------------------

Collect metadata from sevent.h into salloc.h

**/


void QEvt::SetAllocMeta(salloc* alloc, const sevent* evt)  // static
{
    if(!alloc) return ;
    if(!evt) return ;
    evt->get_meta(alloc->meta);
}


void QEvt::device_alloc_simtrace()
{
    LOG_IF(info, LIFECYCLE) ;
    evt->simtrace = QU::device_alloc<quad4>( evt->max_slot, "QEvt::device_alloc_simtrace/max_slot" ) ;
    LOG(LEVEL)
        << " evt.num_simtrace " << evt->num_simtrace
        << " evt.max_simtrace " << evt->max_simtrace
        ;
}


/**
QEvt::uploadEvt
--------------------

Uploads lightweight sevent.h instance with counters and pointers for the array.

Copies host side sevent.h *evt* instance (with updated num_genstep and num_photon) to device side  *d_evt*.
Note that the evt->genstep and evt->photon pointers are not updated, so the same buffers are reused for each launch.

**/

void QEvt::uploadEvt()
{
    LOG_IF(info, LIFECYCLE) ;
    LOG(LEVEL) << std::endl << evt->desc() ;
    QU::copy_host_to_device<sevent>(d_evt, evt, 1 );
}

size_t QEvt::getNumPhoton() const
{
    return evt->num_photon ;
}
size_t QEvt::getNumSimtrace() const
{
    return evt->num_simtrace ;
}



extern "C" void QEvt_checkEvt(dim3 numBlocks, dim3 threadsPerBlock, sevent* evt, unsigned width, unsigned height ) ;

void QEvt::checkEvt()
{
    size_t width = getNumPhoton() ;
    size_t height = 1 ;
    LOG(info) << " width " << width << " height " << height ;

    dim3 numBlocks ;
    dim3 threadsPerBlock ;
    QU::ConfigureLaunch( numBlocks, threadsPerBlock, width, height );

    assert( d_evt );
    QEvt_checkEvt(numBlocks, threadsPerBlock, d_evt, width, height );
}
