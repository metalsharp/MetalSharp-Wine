set(TESTS
  Allocator
  ArgumentParser
  Arm64ECFastLeaves
||||||| parent of cbfcb8dc3 (CodeBuffer: align JIT buffers to PMD huge-page boundaries with trailing guard)
  ExtendedVolatileMetadata
  fextl_function
  FileMappingBaseAddress
  Filesystem
  InterruptableConditionVariable
  LazyAFP
  RegisterAllocationSpillSlots
  StringUtils
  WildcardMatcher)

list(APPEND LIBS Common FEXCore FEXCore_Base JemallocLibs)

foreach(API_TEST ${TESTS})
  add_executable(${API_TEST} ${API_TEST}.cpp)
  target_link_libraries(${API_TEST} PRIVATE ${LIBS} Catch2::Catch2WithMain)
  if(${API_TEST} STREQUAL "RegisterAllocationSpillSlots")
    target_include_directories(${API_TEST} PRIVATE "${CMAKE_SOURCE_DIR}/FEXCore/Source")
  endif()

  catch_discover_tests(${API_TEST}
    TEST_SUFFIX ".${API_TEST}.APITest")
endforeach()

if (ENABLE_VIXL_DISASSEMBLER OR ENABLE_VIXL_SIMULATOR)
  target_link_libraries(Arm64ECFastLeaves PRIVATE vixl::vixl)
endif()
if (ENABLE_VIXL_SIMULATOR)
  target_compile_definitions(Arm64ECFastLeaves PRIVATE VIXL_SIMULATOR=1)
endif()

add_custom_target(api_tests
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
  USES_TERMINAL
  COMMAND "ctest" "--output-on-failure" "--timeout" "302" ${TEST_JOB_FLAG} "-R" "\.*.APITest")

foreach(API_TEST ${TESTS})
  add_dependencies(api_tests ${API_TEST})
endforeach()
