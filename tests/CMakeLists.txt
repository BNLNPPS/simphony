find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Geant4 REQUIRED OPTIONAL_COMPONENTS multithreaded)
find_program(BASH_EXECUTABLE bash REQUIRED)

add_test(
    NAME Simphony.EventTimingValidator
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_timing_check.py
)
set_tests_properties(Simphony.EventTimingValidator PROPERTIES
    LABELS "unit;timing"
    TIMEOUT 30
)

add_executable(EventBufferTest EventBufferTest.cc)
target_include_directories(EventBufferTest PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(EventBufferTest PRIVATE SysRap)
add_test(NAME Simphony.EventBuffer COMMAND EventBufferTest)
set_tests_properties(Simphony.EventBuffer PROPERTIES
    LABELS "unit"
    TIMEOUT 30
)

add_executable(SimphonyApiTest SimphonyApiTest.cc)
target_link_libraries(SimphonyApiTest PRIVATE simphony::simphony Geant4::G4gdml ${CMAKE_DL_LIBS})

set(SIMPHONY_API_TEST_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/simphony_api")
file(MAKE_DIRECTORY "${SIMPHONY_API_TEST_WORKDIR}")

add_test(
    NAME Simphony.Api
    COMMAND SimphonyApiTest
            "${PROJECT_SOURCE_DIR}/tests/geom/raindrop.gdml"
            "${SIMPHONY_API_TEST_WORKDIR}/geometry"
)
set_tests_properties(Simphony.Api PROPERTIES
    WORKING_DIRECTORY "${SIMPHONY_API_TEST_WORKDIR}"
    LABELS "api"
    TIMEOUT 120
)

add_test(
    NAME Simphony.Api.failed_initialization
    COMMAND SimphonyApiTest
            "${PROJECT_SOURCE_DIR}/tests/geom/raindrop.gdml"
            "${SIMPHONY_API_TEST_WORKDIR}/failed_geometry"
            --fail-translation
)
set_tests_properties(Simphony.Api.failed_initialization PROPERTIES
    WORKING_DIRECTORY "${SIMPHONY_API_TEST_WORKDIR}"
    LABELS "api"
    TIMEOUT 120
)

add_executable(GpuWorkerTest GpuWorkerTest.cc)
target_link_libraries(GpuWorkerTest PRIVATE simphony::simphony Geant4::G4gdml)
set(GPU_WORKER_TEST_DIR "${CMAKE_CURRENT_BINARY_DIR}/gpu_workers")
file(MAKE_DIRECTORY "${GPU_WORKER_TEST_DIR}/thread_exit")
add_test(NAME Simphony.GpuWorkers COMMAND GpuWorkerTest "${PROJECT_SOURCE_DIR}/tests/geom/opticks_raindrop.gdml")
add_test(NAME Simphony.GpuWorkerThreadExit COMMAND GpuWorkerTest "${PROJECT_SOURCE_DIR}/tests/geom/opticks_raindrop.gdml" --thread-exit)
set_tests_properties(Simphony.GpuWorkers Simphony.GpuWorkerThreadExit PROPERTIES
    ENVIRONMENT "SIMPHONY_PTX_DIR=${PROJECT_BINARY_DIR}/ptx"
    LABELS "api;gpu"
    SKIP_RETURN_CODE 77
    TIMEOUT 120
)

set_tests_properties(Simphony.GpuWorkers PROPERTIES WORKING_DIRECTORY "${GPU_WORKER_TEST_DIR}")
set_tests_properties(Simphony.GpuWorkerThreadExit PROPERTIES WORKING_DIRECTORY "${GPU_WORKER_TEST_DIR}/thread_exit")

add_executable(SbtBuildFailureTest SbtBuildFailureTest.cc)
target_link_libraries(SbtBuildFailureTest PRIVATE simphony::simphony Geant4::G4gdml)
add_test(NAME Simphony.SbtBuildFailure COMMAND SbtBuildFailureTest "${PROJECT_SOURCE_DIR}/tests/geom/opticks_raindrop.gdml")
add_test(NAME Simphony.SbtBuildFailure.replacement COMMAND SbtBuildFailureTest "${PROJECT_SOURCE_DIR}/tests/geom/opticks_raindrop.gdml" --replacement)
set_tests_properties(Simphony.SbtBuildFailure Simphony.SbtBuildFailure.replacement PROPERTIES
    ENVIRONMENT "SIMPHONY_PTX_DIR=${PROJECT_BINARY_DIR}/ptx;stree__force_triangulate_solid=G4_WATER_solid" LABELS "api;gpu" SKIP_RETURN_CODE 77 TIMEOUT 120)

add_executable(MeshGroupCleanupTest MeshGroupCleanupTest.cc)
target_link_libraries(MeshGroupCleanupTest PRIVATE SysRap)
add_test(NAME Simphony.MeshGroupCleanup COMMAND MeshGroupCleanupTest)
set_tests_properties(Simphony.MeshGroupCleanup PROPERTIES LABELS "gpu" SKIP_RETURN_CODE 77 TIMEOUT 120)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A non-ELF file makes driver lookup fail before reaching the system library.
    set(DRIVERLESS_LIB_DIR "${SIMPHONY_API_TEST_WORKDIR}/driverless_lib")
    file(MAKE_DIRECTORY "${DRIVERLESS_LIB_DIR}")
    file(WRITE "${DRIVERLESS_LIB_DIR}/libcuda.so.1" "CUDA driver unavailable in this test\n")
    add_test(NAME Simphony.Api.driverless
        COMMAND SimphonyApiTest
                "${PROJECT_SOURCE_DIR}/tests/geom/raindrop.gdml"
                "${SIMPHONY_API_TEST_WORKDIR}/driverless_geometry"
                --driverless)
    set_tests_properties(Simphony.Api.driverless PROPERTIES
        ENVIRONMENT_MODIFICATION "LD_LIBRARY_PATH=path_list_prepend:${DRIVERLESS_LIB_DIR}"
        WORKING_DIRECTORY "${SIMPHONY_API_TEST_WORKDIR}"
        LABELS "api"
        TIMEOUT 120)
endif()

foreach(FRONTEND IN ITEMS GPUCerenkov GPURaytrace)
    foreach(OUTPUT_MODE IN ITEMS normal output_failure)
        set(TEST_NAME "Integration.${FRONTEND}.repeated_runs.${OUTPUT_MODE}")
        set(TEST_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/${FRONTEND}/${OUTPUT_MODE}")
        file(MAKE_DIRECTORY "${TEST_WORKDIR}")
        add_test(
            NAME "${TEST_NAME}"
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/test_frontend_repeated_runs.py
                    $<TARGET_FILE:${FRONTEND}>
                    ${PROJECT_SOURCE_DIR}/tests/geom/opticks_raindrop.gdml
                    ${PROJECT_SOURCE_DIR}/config
                    ${OUTPUT_MODE}
        )
        set_tests_properties("${TEST_NAME}" PROPERTIES
            WORKING_DIRECTORY "${TEST_WORKDIR}"
            LABELS "integration"
            TIMEOUT 120
        )
    endforeach()
endforeach()

set(SIMPHONY_SIMG4OX_TEST_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/simg4ox")

function(add_simg4ox_integration_test TEST_CASE)
    set(TEST_NAME "Integration.simg4ox.${TEST_CASE}")
    set(TEST_WORKDIR "${SIMPHONY_SIMG4OX_TEST_WORKDIR}/${TEST_CASE}")
    file(MAKE_DIRECTORY "${TEST_WORKDIR}")

    add_test(
        NAME "${TEST_NAME}"
        COMMAND ${CMAKE_COMMAND} -E env
                REPO_DIR=${PROJECT_SOURCE_DIR}
                PYTHON=${Python3_EXECUTABLE}
                SIMG4OX_BIN=$<TARGET_FILE:simg4ox>
                ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox.sh "${TEST_CASE}"
    )

    set_tests_properties("${TEST_NAME}" PROPERTIES
        WORKING_DIRECTORY "${TEST_WORKDIR}"
        LABELS "integration"
        TIMEOUT 120
    )
endfunction()

add_simg4ox_integration_test(raindrop)
add_simg4ox_integration_test(dune_mock_wls_detector_box)
add_simg4ox_integration_test(8x8SiPM_w_CSI_optial_grease)
add_simg4ox_integration_test(opticks_two_spheres)
add_simg4ox_integration_test(drich_direct_sensor)
add_simg4ox_integration_test(drich_aerogel)
add_simg4ox_integration_test(drich_mirror)
add_simg4ox_integration_test(sibling_pair)
add_simg4ox_integration_test(preinit_macro)
add_simg4ox_integration_test(finite_rise_time)
add_simg4ox_integration_test(optical_particle_rejected)
add_simg4ox_integration_test(zero_genstep_profile)
add_simg4ox_integration_test(particle_stacking_rejected)

if(Geant4_multithreaded_FOUND)
    function(add_charged_mt_test SUITE CHARGED_CASE DISPATCH)
        set(CHARGED_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/${SUITE}/${CHARGED_CASE}")
        file(MAKE_DIRECTORY "${CHARGED_WORKDIR}")
        add_test(
            NAME "Integration.${SUITE}.${CHARGED_CASE}"
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_charged_multithread.py
                    $<TARGET_FILE:simg4ox> "${CHARGED_CASE}" --dispatch "${DISPATCH}"
        )
        set_tests_properties("Integration.${SUITE}.${CHARGED_CASE}" PROPERTIES
            WORKING_DIRECTORY "${CHARGED_WORKDIR}"
            LABELS "integration;multithread;timing"
            # Allow two sequential runs (300 seconds each), plus validation.
            TIMEOUT 660
        )
    endfunction()
    foreach(CHARGED_CASE IN ITEMS cerenkov scintillation zero)
        add_charged_mt_test(simg4ox_charged_mt "${CHARGED_CASE}" direct)
    endforeach()
    foreach(CHARGED_CASE IN ITEMS cerenkov scintillation zero oversized worker_failure genstep_slices)
        add_charged_mt_test(simg4ox_charged_threads "${CHARGED_CASE}" threads)
    endforeach()
    add_test(NAME Integration.simg4ox_charged_threads.optical_batches
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_optical_batches.py
                $<TARGET_FILE:simg4ox>)
    set_tests_properties(Integration.simg4ox_charged_threads.optical_batches PROPERTIES
        LABELS "integration;multithread;timing" TIMEOUT 600)
    add_test(
        NAME Integration.simg4ox_charged_threads.debug_record_slices
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_record_slices.py
                $<TARGET_FILE:simg4ox> "$<IF:$<CONFIG:Release>,record,record$<SEMICOLON>prd>"
        COMMAND_EXPAND_LISTS
    )
    set_tests_properties(Integration.simg4ox_charged_threads.debug_record_slices PROPERTIES
        LABELS "integration;multithread"
        TIMEOUT 200
    )
endif()

set(SIMPHONY_SIMG4OX_MULTIEVENT_TEST_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/simg4ox_multievent")
file(MAKE_DIRECTORY "${SIMPHONY_SIMG4OX_MULTIEVENT_TEST_WORKDIR}")

add_test(
    NAME Integration.simg4ox_multievent
    COMMAND ${CMAKE_COMMAND} -E env
            REPO_DIR=${PROJECT_SOURCE_DIR}
            PYTHON=${Python3_EXECUTABLE}
            SIMG4OX_BIN=$<TARGET_FILE:simg4ox>
            ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_multievent.sh
)

set_tests_properties(Integration.simg4ox_multievent PROPERTIES
    WORKING_DIRECTORY "${SIMPHONY_SIMG4OX_MULTIEVENT_TEST_WORKDIR}"
    LABELS "integration"
    TIMEOUT 120
)

add_dependencies(simg4ox csgoptix_rng_rebuild_ptx)

set(SIMPHONY_RNG_REBUILD_TEST_WORKDIR
    "${CMAKE_CURRENT_BINARY_DIR}/simg4ox_rng_rebuild")

function(add_simg4ox_rng_rebuild_run MODE PTX_DIR)
    set(TEST_NAME "Integration.simg4ox_rng_rebuild.${MODE}")
    set(TEST_WORKDIR "${SIMPHONY_RNG_REBUILD_TEST_WORKDIR}/${MODE}")
    set(TEST_PTX "${PTX_DIR}/CSGOptiX.ptx")
    file(MAKE_DIRECTORY "${TEST_WORKDIR}")

    add_test(
        NAME "${TEST_NAME}"
        COMMAND ${CMAKE_COMMAND} -E env
                REPO_DIR=${PROJECT_SOURCE_DIR}
                PYTHON=${Python3_EXECUTABLE}
                SIMG4OX_BIN=$<TARGET_FILE:simg4ox>
                SIMPHONY_PTX_DIR=${PTX_DIR}
                SIMG4OX_SEED=42
                ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_multievent.sh
    )

    set_tests_properties("${TEST_NAME}" PROPERTIES
        WORKING_DIRECTORY "${TEST_WORKDIR}"
        LABELS "integration;rng-rebuild"
        REQUIRED_FILES "${TEST_PTX}"
        TIMEOUT 120
    )
endfunction()

add_simg4ox_rng_rebuild_run(off "${SIMPHONY_RNG_REBUILD_PTX_OFF_DIR}")
add_simg4ox_rng_rebuild_run(on "${SIMPHONY_RNG_REBUILD_PTX_ON_DIR}")

set(SIMPHONY_RNG_REBUILD_OFF_WORKDIR "${SIMPHONY_RNG_REBUILD_TEST_WORKDIR}/off")
set(SIMPHONY_RNG_REBUILD_ON_WORKDIR "${SIMPHONY_RNG_REBUILD_TEST_WORKDIR}/on")
set(SIMPHONY_RNG_REBUILD_RUN_TESTS
    "Integration.simg4ox_rng_rebuild.off;Integration.simg4ox_rng_rebuild.on")
set(SIMPHONY_RNG_REBUILD_OFF_PTX
    "${SIMPHONY_RNG_REBUILD_PTX_OFF_DIR}/CSGOptiX.ptx")
set(SIMPHONY_RNG_REBUILD_ON_PTX
    "${SIMPHONY_RNG_REBUILD_PTX_ON_DIR}/CSGOptiX.ptx")

set(SIMPHONY_RNG_REBUILD_COMPARE_PTX [=[
for file in "$1" "$2"
do
    if [[ ! -r "${file}" ]]
    then
        echo "Missing or unreadable PTX file: ${file}" >&2
        exit 2
    fi
done

cmp --silent -- "$1" "$2"
status=$?
if [[ "${status}" -eq 0 ]]
then
    echo "RNG rebuild ON and OFF unexpectedly produced identical PTX" >&2
    exit 1
fi
if [[ "${status}" -eq 1 ]]
then
    exit 0
fi

echo "PTX comparison failed with status ${status}" >&2
exit "${status}"
]=])

add_test(
    NAME Integration.simg4ox_rng_rebuild.ptx_differ
    COMMAND ${BASH_EXECUTABLE} -c
            "${SIMPHONY_RNG_REBUILD_COMPARE_PTX}"
            rng-rebuild-ptx-compare
            "${SIMPHONY_RNG_REBUILD_OFF_PTX}"
            "${SIMPHONY_RNG_REBUILD_ON_PTX}"
)
set_tests_properties(Integration.simg4ox_rng_rebuild.ptx_differ PROPERTIES
    DEPENDS "${SIMPHONY_RNG_REBUILD_RUN_TESTS}"
    LABELS "integration;rng-rebuild"
    REQUIRED_FILES "${SIMPHONY_RNG_REBUILD_OFF_PTX};${SIMPHONY_RNG_REBUILD_ON_PTX}"
)

add_test(
    NAME Integration.simg4ox_rng_rebuild.counts_match
    COMMAND ${CMAKE_COMMAND} -E compare_files
            "${SIMPHONY_RNG_REBUILD_OFF_WORKDIR}/simg4ox-multievent-summary.txt"
            "${SIMPHONY_RNG_REBUILD_ON_WORKDIR}/simg4ox-multievent-summary.txt"
)
set_tests_properties(Integration.simg4ox_rng_rebuild.counts_match PROPERTIES
    DEPENDS "${SIMPHONY_RNG_REBUILD_RUN_TESTS}"
    LABELS "integration;rng-rebuild"
)

add_test(
    NAME Integration.simg4ox_rng_rebuild.hits_match
    COMMAND ${CMAKE_COMMAND} -E compare_files
            "${SIMPHONY_RNG_REBUILD_OFF_WORKDIR}/s_hits.npy"
            "${SIMPHONY_RNG_REBUILD_ON_WORKDIR}/s_hits.npy"
)
set_tests_properties(Integration.simg4ox_rng_rebuild.hits_match PROPERTIES
    DEPENDS "${SIMPHONY_RNG_REBUILD_RUN_TESTS}"
    LABELS "integration;rng-rebuild"
)

function(add_simg4ox_worker_timing_test TEST_NAME THREAD_COUNT)
    set(TEST_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/${TEST_NAME}")
    file(MAKE_DIRECTORY "${TEST_WORKDIR}")

    add_test(
        NAME "${TEST_NAME}"
        COMMAND ${CMAKE_COMMAND} -E env
                REPO_DIR=${PROJECT_SOURCE_DIR}
                PYTHON=${Python3_EXECUTABLE}
                SIMG4OX_BIN=$<TARGET_FILE:simg4ox>
                THREADS=${THREAD_COUNT}
                ${BASH_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_multithread.sh
    )

    set_tests_properties("${TEST_NAME}" PROPERTIES
        WORKING_DIRECTORY "${TEST_WORKDIR}"
        LABELS "integration;timing"
        PROCESSORS ${THREAD_COUNT}
        TIMEOUT 120
    )
endfunction()

function(add_simg4ox_compact_hits_test threads)
    set(name "Integration.simg4ox_compact_hits.${threads}")
    add_test(NAME ${name} COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_compact_hits.py $<TARGET_FILE:simg4ox> ${threads})
    set_tests_properties(${name} PROPERTIES LABELS "integration;gpu" TIMEOUT 300)
endfunction()

add_simg4ox_compact_hits_test(1)
add_simg4ox_worker_timing_test(Integration.simg4ox_serial_control 1)
if(Geant4_multithreaded_FOUND)
    add_simg4ox_compact_hits_test(2)
    add_simg4ox_worker_timing_test(Integration.simg4ox_multithread 2)
    foreach(source IN ITEMS torch cerenkov scintillation zero)
        set(test_name "Integration.simg4ox_native_multi_gpu.${source}")
        add_test(NAME ${test_name}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_multi_gpu.py
                    $<TARGET_FILE:simg4ox> ${source} --native)
        set_tests_properties(${test_name} PROPERTIES
            LABELS "integration;multi-gpu" SKIP_RETURN_CODE 77 RUN_SERIAL TRUE TIMEOUT 600)
    endforeach()
endif()

add_executable(GpuWorkerProtocolTest GpuWorkerProtocolTest.cc)
target_link_libraries(GpuWorkerProtocolTest PRIVATE simg4ox_gpu_pool)
add_test(NAME Simphony.GpuWorkerProtocol COMMAND GpuWorkerProtocolTest)
set_tests_properties(Simphony.GpuWorkerProtocol PROPERTIES LABELS "unit;multi-gpu" TIMEOUT 30)

add_test(NAME Simphony.GpuDispatch.options
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_gpu_options.py $<TARGET_FILE:simg4ox> options)
set_tests_properties(Simphony.GpuDispatch.options PROPERTIES LABELS "unit;multi-gpu" TIMEOUT 60)

set_tests_properties(Simphony.Api PROPERTIES FIXTURES_SETUP gpu_worker_geometry)
add_test(NAME Simphony.GpuWorkerProtocol.parent_death
    COMMAND GpuWorkerProtocolTest --parent-death $<TARGET_FILE:simg4ox>
            "${SIMPHONY_API_TEST_WORKDIR}/geometry" "${PROJECT_SOURCE_DIR}/config/dev.json")
set_tests_properties(Simphony.GpuWorkerProtocol.parent_death PROPERTIES
    FIXTURES_REQUIRED gpu_worker_geometry LABELS "integration;multi-gpu"
    SKIP_RETURN_CODE 77 TIMEOUT 120)

add_test(NAME Simphony.GpuWorkerProtocol.finalization
    COMMAND GpuWorkerProtocolTest --finalization $<TARGET_FILE:simg4ox>
            "${SIMPHONY_API_TEST_WORKDIR}/geometry")
set_tests_properties(Simphony.GpuWorkerProtocol.finalization PROPERTIES
    FIXTURES_REQUIRED gpu_worker_geometry LABELS "integration;multi-gpu"
    SKIP_RETURN_CODE 77 TIMEOUT 120)

if(Geant4_multithreaded_FOUND)
    add_test(NAME Integration.simg4ox_multi_gpu.directories
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_gpu_options.py $<TARGET_FILE:simg4ox> directories)
    set_tests_properties(Integration.simg4ox_multi_gpu.directories PROPERTIES
        LABELS "integration;multi-gpu" SKIP_RETURN_CODE 77 TIMEOUT 90)
    foreach(MULTI_GPU_CASE IN ITEMS cerenkov scintillation zero torch nested frozen_config)
        set(MULTI_GPU_WORKDIR "${CMAKE_CURRENT_BINARY_DIR}/simg4ox_multi_gpu/${MULTI_GPU_CASE}")
        file(MAKE_DIRECTORY "${MULTI_GPU_WORKDIR}")
        add_test(NAME "Integration.simg4ox_multi_gpu.${MULTI_GPU_CASE}"
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_multi_gpu.py
                    $<TARGET_FILE:simg4ox> "${MULTI_GPU_CASE}")
        set_tests_properties("Integration.simg4ox_multi_gpu.${MULTI_GPU_CASE}" PROPERTIES
            WORKING_DIRECTORY "${MULTI_GPU_WORKDIR}"
            LABELS "integration;multithread;multi-gpu;timing"
            SKIP_RETURN_CODE 77 TIMEOUT 720 RUN_SERIAL TRUE)
    endforeach()
    foreach(FAILURE_PHASE IN ITEMS startup request finalization parent_hits parent_timing parent_profile geometry_parse geometry_save filtered_snapshot native_shutdown)
        add_test(NAME "Integration.simg4ox_gpu_failure.${FAILURE_PHASE}"
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_gpu_failure.py
                    $<TARGET_FILE:simg4ox> "${FAILURE_PHASE}")
        set_tests_properties("Integration.simg4ox_gpu_failure.${FAILURE_PHASE}" PROPERTIES
            LABELS "integration;multi-gpu" TIMEOUT 60 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    endforeach()

    add_library(FailGpuWorkerShutdown MODULE FailGpuWorkerShutdown.cc)
    set_tests_properties(Integration.simg4ox_gpu_failure.native_shutdown PROPERTIES
        ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:FailGpuWorkerShutdown>")

    foreach(DIAGNOSTIC IN ITEMS metadata igs igs_directory_link igs_file_link traversal token_traversal symlink_traversal nested_token)
        add_test(NAME Integration.simg4ox_multi_gpu.diagnostics.${DIAGNOSTIC}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_gpu_diagnostics.py
                    $<TARGET_FILE:simg4ox> ${DIAGNOSTIC})
        set_tests_properties(Integration.simg4ox_multi_gpu.diagnostics.${DIAGNOSTIC} PROPERTIES
            LABELS "integration;multi-gpu" SKIP_RETURN_CODE 77 TIMEOUT 120)
    endforeach()
endif()

add_test(NAME Simphony.GpuWorkerProtocol.truncated_header
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_simg4ox_gpu_diagnostics.py
            $<TARGET_FILE:simg4ox> truncated "${SIMPHONY_API_TEST_WORKDIR}/geometry")
set_tests_properties(Simphony.GpuWorkerProtocol.truncated_header PROPERTIES
    FIXTURES_REQUIRED gpu_worker_geometry LABELS "integration;multi-gpu"
    SKIP_RETURN_CODE 77 TIMEOUT 60)
