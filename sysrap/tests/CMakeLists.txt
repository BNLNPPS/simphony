set(name SysRapTest)

find_package(CUDAToolkit REQUIRED)

set(TEST_SOURCES

   PythonImportTest.cc
   SArTest.cc
   SEnvTest.cc
   SSysTest.cc
   SSys2Test.cc
   SSys3Test.cc
   SPathTest.cc
   SVecTest.cc

   SCFTest.cc
   
   PLogTest.cc 
   SLOG_Test.cc 
   SLOGTest.cc 
   SYSRAP_LOG_Test.cc 
   SYSRAP_LOG_FileAppenderTest.cc

   SYSRAP_OPTICKS_LOG_Test.cc
   SYSRAP_OPTICKS_LOG_NULL_Test.cc 
   SOPTICKS_LOG_Test.cc 

   OPTICKS_LOG_Test.cc
   sLOG_MACRO_Test.cc
   SLOG_exename_Test.cc
   SLOG_Banner_Test.cc 
    
   reallocTest.cc
   OpticksCSGTest.cc
   hash_define_without_value.cc
   SDirectTest.cc 

   ArrayTest.cc
   SBacktraceTest.cc
   SStackFrameTest.cc

   SSetTest.cc
   SBitTest.cc
   SBitSetTest.cc
   SBitFromStringTest.cc
   CheckGeoTest.cc

   SGLMTest.cc

   CastTest.cc

   SRngTest.cc 
   SDirTest.cc

   stranTest.cc
   stranRotateTest.cc

   SCenterExtentGenstepTest.cc
   SFrameGenstep_MakeCenterExtentGensteps_Test.cc

   SEventTest.cc
   SThetaCutTest.cc
   SPhiCutTest.cc
   scanvasTest.cc 

   OpticksPhotonTest.cc
   GenstepTest.cc
   SUTest.cc
   SEventConfigTest.cc
   SEventDeviceConfigTest.cc
   SEventRangeTest.cc
   SFrameConfigTest.cc
   SGeoConfigTest.cc

   SEvtTest.cc
   SEvtLoadTest.cc
   SEvt__UU_BURN_Test.cc

   SEvt_Lifecycle_Test.cc
   SEvt__HasInputPhoton_Test.cc 
   SEvt_AddEnvMeta_Test.cc

   SNameTest.cc

   EventTimingSampleTest.cc
   EventTimingProfileTest.cc
   EventTimingRecorderTest.cc
   EventTimingProfileReportTest.cc
   sreport_test.cc
   ConfigTest.cc

   SEvt_test.cc
   smath_test.cc
   s_time_test.cc
   sseq_index_test.cc

   ssys_test.cc
   srng_test.cc

   SEvt__createInputGenstep_configuredTest.cc
)

set(STREE_GDML_TEST_SOURCE
   stree_load_test.cc
)

set(REPORT_SOURCES
   sreport.cc
   NPFold_clear_test.cc
   NP_delete_test.cc
   sleak.cc
)

set(BASH_RUN_TEST_SOURCES
    SEnvTest_PASS.cc
    SSimTest.cc
    SBndTest.cc

    SSceneLoadTest.cc
)

if(NLJSON_FOUND)
   list(APPEND TEST_SOURCES SMetaTest.cc)
endif()

foreach(SRC ${TEST_SOURCES})
    get_filename_component(TGT ${SRC} NAME_WE)
    add_executable(${TGT} ${SRC})
    target_link_libraries(${TGT} SysRap CUDA::cudart)
    add_test(${name}.${TGT} ${TGT})
endforeach()

find_package(Threads REQUIRED)
target_link_libraries(SEventDeviceConfigTest Threads::Threads)
add_test(NAME ${name}.SEventDeviceConfigTest.single COMMAND SEventDeviceConfigTest --single-device)
add_test(NAME ${name}.SEventDeviceConfigTest.no_device COMMAND SEventDeviceConfigTest --no-device)
set_tests_properties(${name}.SEventDeviceConfigTest.no_device PROPERTIES ENVIRONMENT "CUDA_VISIBLE_DEVICES=")
set_tests_properties(${name}.SEventDeviceConfigTest ${name}.SEventDeviceConfigTest.single
    PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

target_compile_definitions(EventTimingProfileReportTest PRIVATE
    EVENT_TIMING_PROFILE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/EventTimingProfileFixture.csv"
)

get_filename_component(
    SIMPHONY_CONFIG_FIXTURE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../config"
    ABSOLUTE
)
target_compile_definitions(ConfigTest PRIVATE
    SIMPHONY_SOURCE_CONFIG_DIR="${SIMPHONY_CONFIG_FIXTURE_DIR}"
)

add_test(
    NAME ${name}.SUTest.presized
    COMMAND ${CMAKE_COMMAND} -E env TEST=presized $<TARGET_FILE:SUTest>
)

foreach(SRC ${REPORT_SOURCES})
    get_filename_component(TGT ${SRC} NAME_WE)
    add_executable(${TGT} ${SRC})
    target_link_libraries(${TGT} SysRap)
endforeach()

target_compile_definitions(sreport_test PRIVATE
    SREPORT_EXECUTABLE="$<TARGET_FILE:sreport>"
    EVENT_TIMING_PROFILE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/EventTimingProfileFixture.csv"
)
add_dependencies(sreport_test sreport)

add_executable(sleak_test sleak_test.cc)
target_link_libraries(sleak_test SysRap)
add_dependencies(sleak_test sleak)
add_test(
    NAME ${name}.sleak_test
    COMMAND sleak_test
            $<TARGET_FILE:sleak>
            ${CMAKE_CURRENT_SOURCE_DIR}/EventTimingProfileFixture.csv
)

set(TEST_COLORS 
    red
    green
    blue
)

foreach(COLOR ${TEST_COLORS})
    set(TGT SEnvTest)
    set(TEST ${name}.${TGT}.${COLOR})
    add_test(${TEST} ${TGT} SEnvTest_C --info )  # arguments for the executable, the envvar prefix and debug level
    set_tests_properties(${TEST} PROPERTIES ENVIRONMENT "SEnvTest_COLOR=${COLOR}")
endforeach()

foreach(SRC ${BASH_RUN_TEST_SOURCES})
    get_filename_component(TGT ${SRC} NAME_WE)
    add_executable(${TGT} ${SRC})
    target_link_libraries(${TGT} SysRap)
    add_test(
       NAME ${name}.${TGT} 
       COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/STestRunner.sh ${CMAKE_CURRENT_BINARY_DIR}/${TGT}  
    )
endforeach()

foreach(SRC ${STREE_GDML_TEST_SOURCE})
    get_filename_component(TGT ${SRC} NAME_WE)
    set(STREE_LOAD_TEST_GDML_PATH "${PROJECT_SOURCE_DIR}/tests/geom/sphere_leak.gdml")
    add_executable(${TGT} ${SRC})
    target_compile_definitions(${TGT} PRIVATE STREE_LOAD_TEST_DEFAULT_GDML="${STREE_LOAD_TEST_GDML_PATH}")
    target_link_libraries(${TGT} U4 CUDA::cudart)
    add_test(${name}.${TGT} ${TGT} desc "${STREE_LOAD_TEST_GDML_PATH}")
    add_test(${name}.${TGT}.ALL ${TGT} ALL "${STREE_LOAD_TEST_GDML_PATH}")
    set_tests_properties(${name}.${TGT}.ALL PROPERTIES
        ENVIRONMENT "MOI=-1;LVID=0;NDID=0;IIDX=0;FIDX=0;RIDX=0;RORD=0;TMPFOLD=${CMAKE_CURRENT_BINARY_DIR}/${TGT}_output"
    )
endforeach()

set_tests_properties(${name}.SBndTest PROPERTIES DISABLED TRUE)
