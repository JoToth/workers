add_executable(workers_tests
  main.cpp

  test_Message.cpp
  test_MpmcQueue.cpp
  test_Affinity.cpp
  test_ThreadPool.cpp

  test_Connector_Abstract.cpp
  test_Registry.cpp
  test_InprocConnector.cpp

  
  

  
  
)

workers_set_target_output(workers_tests tests)

# Embedded cpptest shim header
target_include_directories(workers_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cpptest
)

target_link_libraries(workers_tests PRIVATE Workers)
target_compile_features(workers_tests PRIVATE cxx_std_20)

# Feature toggles (controlled from top-level options)
target_compile_definitions(workers_tests PRIVATE
  WORKERS_ENABLE_STRESS_TESTS=$<BOOL:${WORKERS_ENABLE_STRESS_TESTS}>
  WORKERS_ENABLE_HEAVY_MATH_TESTS=$<BOOL:${WORKERS_ENABLE_HEAVY_MATH_TESTS}>
  WORKERS_ENABLE_BOOST_MP=$<BOOL:${WORKERS_ENABLE_BOOST_MP}>
)

add_test(NAME workers_tests COMMAND $<TARGET_FILE:workers_tests>)

# Windows: ensure Workers DLL is discoverable when CTest runs from build/tests.
if (WIN32)
  add_custom_command(TARGET workers_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:Workers>
            $<TARGET_FILE_DIR:workers_tests>
    COMMENT "Copy Workers DLL next to workers_tests"
  )
endif()

# Never allow the test runner to hang forever.
set_tests_properties(workers_tests PROPERTIES TIMEOUT 180)


# Stress/soak executable (built optionally, not registered with CTest)
if (WORKERS_BUILD_STRESS)
  add_executable(workers_stress
    main.cpp
    system_QueueStress.cpp
    system_ThreadPoolStress.cpp
  )
  workers_set_target_output(workers_stress tests)
  target_link_libraries(workers_stress PRIVATE Workers)
  target_include_directories(workers_stress PRIVATE ${PROJECT_SOURCE_DIR}/third_party/cpptest)
  workers_copy_runtime_deps(workers_stress)
endif()
