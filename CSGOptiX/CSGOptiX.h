#pragma once

#include <vector>
#include <string>
#include <glm/fwd.hpp>

#include <optix.h>

#include "plog/Severity.h"
#include "sframe.h"

#include "CSGOPTIX_API_EXPORT.hh"

struct SMeta ;
struct NP ;
struct quad4 ;
struct quad6 ;
struct qat4 ;
struct float4 ;
struct uchar4 ;

struct scontext ;
struct SGLM ;
struct SSim ;

struct CSGFoundry ;
struct CSGDeviceGeometry;

template <typename T> struct Tran ;
struct QSim ;
struct QEvt ;

struct Params ;
class Opticks ;
class Composition ;

struct Ctx ;
struct PIP ;
struct SBT ;
struct Frame ;

#include "SSimulator.h"

/**
 * @brief Launches OptiX rendering, geometry probes (simtrace), and photon transport.
 *
 * PIP builds the pipeline from the PTX compiled from `CSGOptiX.cu`.
 * SBT builds acceleration structures for the CSGFoundry geometry and binds
 * analytic primitives and triangle meshes to their hit programs. Params
 * carries the traversable handle and mode-specific inputs to the device.
 * Rendering writes pixels to Frame. For photon transport, QSim prepares
 * the event through QEvt and invokes the simulation launch.
 */
struct CSGOPTIX_API CSGOptiX : public SSimulator
{
    friend struct QSim ;

    static constexpr const char* RELDIR = "CSGOptiX" ;
    static const plog::Severity LEVEL ;
    static CSGOptiX*   INSTANCE ;
    static CSGOptiX*   Get();
    static int         Version();

    /// Render one image (CSGOptiXRMTest).
    static int RenderMain();
    /// Trace geometry intersections for event zero (CSGOptiXTMTest).
    static int SimtraceMain();
    /// Simulate the configured number of events (CSGOptiXSMTest).
    static int SimulateMain();

    static const char* Desc();

    SGLM*             sglm ;

    const char*       flight ;
    const CSGFoundry* foundry ;
    const char*       outdir ;
    const char*       optixpath ;
    float             tmin_model ;
    plog::Severity    level = plog::debug ;   // quell prolific logging using level instead of LEVEL

    std::vector<unsigned>  solid_selection ;
    std::vector<double>    kernel_times ;
    std::vector<int64_t>   kernel_times_ ;
    int                    kernel_count ;

    int               raygenmode ;
    Params*           params  ;
    Params*           device_params = nullptr;

    Ctx* ctx ;
    PIP* pip ;
    SBT* sbt ;

    Frame* framebuf ;
    SMeta* meta ;
    double kernel_dt ;   // execution time of prior kernel

    scontext*    sctx ;
    QSim*        sim ;
    QEvt*        qev ;

    const char* desc() const ;

private:
    static Params* InitParams( int raygenmode, const SGLM* sglm  ) ;
    static void InitEvt(  CSGFoundry* fd  );
    static void InitMeta();
    static void InitSim(  SSim* ssim );
    static CSGDeviceGeometry InitGeo(CSGFoundry* fd);

  public:
    static CSGOptiX* Create(CSGFoundry* foundry );


    virtual ~CSGOptiX();
    CSGOptiX(const CSGFoundry* foundry );
    CSGOptiX(const CSGOptiX&) = delete;
    CSGOptiX& operator=(const CSGOptiX&) = delete;

  private:
    CSGOptiX(const CSGFoundry* foundry, const CSGDeviceGeometry& geometry);
    void init(const CSGDeviceGeometry& geometry);
    void initMeta();
    void initCtx();
    void initPIP();
    void initSBT();
    void initCheckSim();
    void initStack();
    void initParams();
    void initGeometry(const CSGDeviceGeometry& geometry);
    void initSimulate();
    void initRender();
    void initPIDXYZ();
 public:
    void setExternalDevicePixels(uchar4* _d_pixel );
    void destroy();
 public:

    void setFrame();
    void setFrame(const char* moi);
    void setFrame(const float4& ce);
    void setFrame(const sframe& fr_);

    static constexpr const char* _prepareParamRender_DEBUG = "CSGOptiX__prepareParamRender_DEBUG" ;
    void prepareParamRender();
    void prepareParamSimulate();
    void prepareParam();

 private:
    double launch();
 private:
    const char* getRenderStemDefault() const ;
 public:

    bool handle_snap(int wanted_snap);

    double render(const char* stem_=nullptr);
    void   render_save(const char* stem_=nullptr);
    void   render_save_inverted(const char* stem_=nullptr);
    void   render_save_(const char* stem_=nullptr, bool inverted=false);

    double simtrace(int eventID);
    double simulate(int eventID, bool reset);
    void   reset(int eventID);

    NP* simulate(const NP* gs, int eventID);



    // these launch  methods fulfil SCSGOptix protocal base
    // the latter two get invoked from QSim::simtrace QSim::simulate following genstep uploading
 public:
    double render_launch();
 private:
    double simtrace_launch();
    double simulate_launch();

 public:
    const CSGFoundry* getFoundry() const ;
    static std::string AnnotationTime( double dt, const char* extra=nullptr );
    const char* getDefaultSnapPath() const ;
    void snap(const char* path, bool inverted);

#ifdef WITH_FRAME_PHOTON
    void writeFramePhoton(const char* dir, const char* name);
#endif
    int  render_flightpath();

    void saveMeta(const char* path) const;

    static constexpr const char* CTX_LOGNAME = "CSGOptiX__Ctx.log"  ;
    void write_Ctx_log(const char* dir=nullptr) const ;

    static int   _OPTIX_VERSION() ;
};
