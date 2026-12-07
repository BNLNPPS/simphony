#pragma once
/**
SOPTIX_Accel.h : builds acceleration structure GAS or IAS from the buildInputs
===============================================================================

Used by::

    SBT::createGAS
    SOPTIX_MeshGroup.h for GAS 
    SOPTIX_Scene.h for IAS 

Q: Is the buildInputs reference going to stay valid ? 
A: Each SOPTIX_MeshGroup holds the buildInputs vector for GAS
A: SOPTIX_Scene.h (used for triangulated rendering) holds buildInputs vector for IAS, with single entry  

**/

#include <memory>

#include "SOPTIX_Desc.h"
#include "SOPTIX_BuildInput.h"
#include "SOPTIX_Options.h"

struct SOPTIX_Accel
{
    static int Initialize(); 
    int irc ; 
    CUdeviceptr buffer ;
    OptixTraversableHandle handle ; 

    OptixBuildFlags buildFlags = {} ; 
    OptixAccelBufferSizes accelBufferSizes = {} ;
    size_t compacted_size ;
    bool                  compacted;

    std::vector<const SOPTIX_BuildInput*> bis;
    std::vector<OptixBuildInput>          buildInputs;

    SOPTIX_Accel(const SOPTIX_Accel&) = delete;
    SOPTIX_Accel& operator=(const SOPTIX_Accel&) = delete;
    ~SOPTIX_Accel()
    {
        if (buffer)
            CUDA_CHECK_NOEXCEPT(cudaFree(reinterpret_cast<void*>(buffer)));
    }

    std::string desc() const ;
    static SOPTIX_Accel* Create(OptixDeviceContext& context, const SOPTIX_BuildInput* _bi );  
    static SOPTIX_Accel* Create(OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis );  
private:
    SOPTIX_Accel( OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis );  
    void init(    OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis ); 


};


inline int SOPTIX_Accel::Initialize()
{
    if(SOPTIX_Options::Level()>0) std::cout << "-SOPTIX_Accel::Initialize\n" ; 
    return 0 ; 
}


inline std::string SOPTIX_Accel::desc() const
{
    std::stringstream ss ; 
    ss << "[SOPTIX_Accel::desc\n" 
       << " buildInputs.size " << buildInputs.size() << "\n"
       << " compacted " << ( compacted ? "YES" : "NO " ) << "\n" 
       << " compacted_size " << compacted_size << "\n" 
       << SOPTIX_Desc::AccelBufferSizes(accelBufferSizes) << "\n"  
       << "]SOPTIX_Accel::desc\n"
       ; 
    std::string str = ss.str(); 
    return str ; 
}


inline SOPTIX_Accel* SOPTIX_Accel::Create( OptixDeviceContext& context, const SOPTIX_BuildInput* bi )
{
    std::vector<const SOPTIX_BuildInput*> _bis ; 
    _bis.push_back(bi); 
    return new SOPTIX_Accel( context, _bis  ); 
}

inline SOPTIX_Accel* SOPTIX_Accel::Create( OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis )
{
    return new SOPTIX_Accel( context, _bis  ); 
}

/**
SOPTIX_Accel::SOPTIX_Accel
---------------------------

1. collect SOPTIX_BuildInput:bi into bis and bi->buildInput into buildInputs. 
   The names of all the SOPTIX_BuildInput in the bis vector are required to match.

2. create the acceleration structure from the buildInputs 

**/


inline SOPTIX_Accel::SOPTIX_Accel( OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis )     
    :
    irc(Initialize()),
    buffer(0), 
    handle(0), 
    compacted_size(0),
    compacted(false)
{ 
    init(context, _bis); 
}

inline void SOPTIX_Accel::init( OptixDeviceContext& context, const std::vector<const SOPTIX_BuildInput*>& _bis )
{
    if(SOPTIX_Options::Level()>0) std::cout << "[SOPTIX_Accel::init\n" ; 

    const char* name0 = nullptr ;  

    for(unsigned i=0 ; i < _bis.size() ; i++) 
    {
        const SOPTIX_BuildInput* bi = _bis[i] ; 
        bis.push_back(bi);   
        buildInputs.push_back(bi->buildInput) ; 
      
        if(i == 0) 
        { 
            name0 = bi->name ; 
        }  
        else
        {
            assert( strcmp(bi->name, name0) == 0 );
        }  
    }

    OptixAccelBuildOptions accel_options = {};

    unsigned _buildFlags = 0 ; 
    _buildFlags |= OPTIX_BUILD_FLAG_PREFER_FAST_TRACE  ; 
    _buildFlags |= OPTIX_BUILD_FLAG_ALLOW_COMPACTION ; 
    //_buildFlags |= OPTIX_BUILD_FLAG_ALLOW_RANDOM_VERTEX_ACCESS ; // see optixGetTriangleVertexData
    //_buildFlags |= OPTIX_BUILD_FLAG_ALLOW_RANDOM_INSTANCE_ACCESS ; // see optixGetInstanceTraversableFromIAS

    buildFlags = (OptixBuildFlags)_buildFlags ;

    OptixBuildOperation operation = OPTIX_BUILD_OPERATION_BUILD ; 
    OptixMotionOptions motionOptions = {} ; 

    accel_options.buildFlags = buildFlags ; 
    accel_options.operation  = operation ;
    accel_options.motionOptions = motionOptions ; 

    OPTIX_CHECK( optixAccelComputeMemoryUsage( context, 
                                               &accel_options, 
                                               buildInputs.data(),
                                               buildInputs.size(),
                                               &accelBufferSizes
                                             ) );

    CUstream                      stream = 0;
    const OptixAccelBuildOptions* accelOptions = &accel_options;

    auto allocate = [](size_t bytes) {
        void* ptr = nullptr;
        CUDA_CHECK(cudaMalloc(&ptr, bytes));
        return std::unique_ptr<void, decltype(&cudaFree)>(ptr, cudaFree);
    };
    auto temp = allocate(accelBufferSizes.tempSizeInBytes);

    size_t      compactedSizeOffset = roundUp<size_t>( accelBufferSizes.outputSizeInBytes, 8ull );

    // expand the outputBuffer size by 8 bytes plus any 8-byte alignment padding
    // to give somewhere to write the emitted property

    auto        output = allocate(compactedSizeOffset + 8);
    CUdeviceptr outputBuffer = reinterpret_cast<CUdeviceptr>(output.get());

    OptixAccelEmitDesc emitProperty = {};
    emitProperty.type    = OPTIX_PROPERTY_TYPE_COMPACTED_SIZE;
    emitProperty.result  = ( CUdeviceptr )( (char*)outputBuffer + compactedSizeOffset );
    unsigned numEmittedProperties = 1;

    if (SOPTIX_Options::Level() > 0)
        std::cout << "-[SOPTIX_Accel::init.optixAccelBuild\n";

    OPTIX_CHECK(optixAccelBuild(context,
                                stream,
                                accelOptions,
                                buildInputs.data(),
                                buildInputs.size(),
                                reinterpret_cast<CUdeviceptr>(temp.get()),
                                accelBufferSizes.tempSizeInBytes,
                                outputBuffer,
                                accelBufferSizes.outputSizeInBytes,
                                &handle,
                                &emitProperty,
                                numEmittedProperties));

    if (SOPTIX_Options::Level() > 0)
        std::cout << "-]SOPTIX_Accel::init.optixAccelBuild\n";

    CUDA_CHECK(cudaFree(temp.get()));
    temp.release();

    CUDA_CHECK( cudaMemcpy( &compacted_size, (void*)emitProperty.result, sizeof(size_t), cudaMemcpyDeviceToHost ) );

    if( compacted_size < accelBufferSizes.outputSizeInBytes )
    {
        compacted = true;
        auto compact = allocate(compacted_size);

        // use handle as input and output
        OPTIX_CHECK(optixAccelCompact(context,
                                      stream,
                                      handle,
                                      reinterpret_cast<CUdeviceptr>(compact.get()),
                                      compacted_size,
                                      &handle));

        CUDA_CHECK(cudaFree(output.get()));
        output.release();
        buffer = reinterpret_cast<CUdeviceptr>(compact.release());
    }
    else
    {
        compacted = false;
        buffer = reinterpret_cast<CUdeviceptr>(output.release());
    }
    if(SOPTIX_Options::Level()>0) std::cout << "]SOPTIX_Accel::init\n" ; 
}

