#pragma once

#include "SOPTIX_Accel.h"
#include "SOPTIX_Context.h"
#include "SOPTIX_Desc.h"
#include "SOPTIX_MeshGroup.h"
#include "SOPTIX_Module.h"
#include "SOPTIX_Options.h"
#include "SOPTIX_Params.h"
#include "SOPTIX_Pipeline.h"
#include "SOPTIX_Pixels.h"
#include "SOPTIX_SBT.h"
#include "SOPTIX_Scene.h"
#include "config.h"
#include "spath.h"
#include "ssys.h"

/**
 * @brief Renders the triangle meshes in an SGLM scene with OptiX.
 *
 * SOPTIX_Scene uploads each SMeshGroup through SCUDA_MeshGroup.
 * SOPTIX_MeshGroup builds one geometry acceleration structure (GAS) from
 * the triangle build inputs for its mesh parts. SOPTIX_Scene combines
 * their placements in an instance acceleration structure (IAS).
 * `SOPTIX__HANDLE` selects the full IAS by default (-1), or one GAS by index.
 *
 * SOPTIX_Module loads `SOPTIX.ptx` for SOPTIX_Pipeline. SOPTIX_SBT binds
 * its hit programs to the mesh buffers. render() passes the camera and
 * output pixel buffer to the device through SOPTIX_Params.
 */
struct SOPTIX
{
    static constexpr const char* __HANDLE = "SOPTIX__HANDLE" ;
    static int  Initialize();

    int             irc ;
    SGLM&           gm  ;
    std::string     optixpath;

    SOPTIX_Context  ctx ;
    SOPTIX_Options  opt ;
    SOPTIX_Module   mod ;
    SOPTIX_Pipeline pip ;
    SOPTIX_Scene    scn ;
    SOPTIX_SBT      sbt ;
    SOPTIX_Params   par = {} ;
    SOPTIX_Params*  d_param ;

    CUstream stream = 0 ;
    unsigned depth = 1 ;

    int HANDLE ;
    OptixTraversableHandle handle ;

    SOPTIX_Pixels*  pix ;   // optional internally managed pixels

    SOPTIX(SGLM& _gm );
    void init();

    void set_param(uchar4* d_pixels);
    void render(uchar4* d_pixels);
    void render_npy(const char* _path);

    std::string desc() const ;
};


inline int SOPTIX::Initialize()
{
    if(SOPTIX_Options::Level() > 0) std::cout << "[SOPTIX::Initialize\n" ;
    return 0 ;
}

inline SOPTIX::SOPTIX(SGLM& _gm) :
    irc(Initialize()),
    gm(_gm),
    optixpath(simphony::Config::PtxPath("SOPTIX.ptx")),
    mod(ctx.context, opt, optixpath.c_str()),
    pip(ctx.context, mod.module, opt),
    scn(&ctx, gm.scene),
    sbt(pip, scn),
    d_param(SOPTIX_Params::DeviceAlloc()),
    HANDLE(ssys::getenvint(__HANDLE, -1)),
    handle(scn.getHandle(HANDLE)),
    pix(nullptr)
{
    init();
}

inline void SOPTIX::init()
{
    if(SOPTIX_Options::Level() > 0)  std::cout << "]SOPTIX::init \n" ;
    if(SOPTIX_Options::Level() > 1)  std::cout << desc() ;
}


/**
SOPTIX::set_param
------------------

cf CSGOptiX::prepareParamRender

**/


inline void SOPTIX::set_param(uchar4* d_pixels)
{
    par.width = gm.Width() ;
    par.height = gm.Height() ;
    par.pixels = d_pixels ;
    par.tmin = gm.get_near_abs() ;
    par.tmax = gm.get_far_abs() ;
    par.cameratype = gm.cam ;
    par.vizmask = gm.vizmask ;

    SGLM::Copy(&par.eye.x, gm.e );
    SGLM::Copy(&par.U.x  , gm.u );
    SGLM::Copy(&par.V.x  , gm.v );
    SGLM::Copy(&par.W.x  , gm.w );

    SGLM::Copy(&par.WNORM.x, gm.wnorm );
    SGLM::Copy(&par.ZPROJ.x, gm.zproj );


    par.handle = handle ;

    par.upload(d_param);
}

inline void SOPTIX::render(uchar4* d_pixels)
{
    set_param(d_pixels);

    OPTIX_CHECK( optixLaunch(
                 pip.pipeline,
                 stream,
                 (CUdeviceptr)d_param,
                 sizeof( SOPTIX_Params ),
                 &(sbt.sbt),
                 gm.Width(),
                 gm.Height(),
                 depth
                 ) );

    CUDA_SYNC_CHECK();
}

inline void SOPTIX::render_npy(const char* _path)
{
    if (_path == nullptr)
    {
        std::cout << "SOPTIX::render_npy SKIP null path\n";
        return;
    }

    const char* path = spath::Resolve(_path);
    bool        unresolved = path == nullptr || path[0] == '\0' || spath::LooksUnresolved(path, _path);

    std::cout << "SOPTIX::render_npy [" << (path ? path : "-") << "]\n";

    if (unresolved)
    {
        std::cout
            << "SOPTIX::render_npy SKIP unresolved path"
            << " _path [" << (_path ? _path : "-") << "]"
            << " path [" << (path ? path : "-") << "]"
            << "\n";
        return;
    }

    if(!pix) pix = new SOPTIX_Pixels(gm) ;
    render(pix->d_pixels);

    pix->download();

    pix->save_npy(path);
}


inline std::string SOPTIX::desc() const
{
    std::stringstream ss ;
    ss
        << "[SOPTIX::desc\n"
        << " optixpath  [" << optixpath << "]\n"
        << " [" << __HANDLE << "] " << HANDLE << "\n"
        << "]SOPTIX::desc\n"
        ;
    std::string str = ss.str() ;
    return str ;
}
