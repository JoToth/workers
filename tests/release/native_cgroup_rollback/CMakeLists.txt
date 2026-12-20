cmake_minimum_required(VERSION 3.25)
project(WorkersNativeCgroupRollbackContract LANGUAGES CXX)
find_package(Workers 1.0.0 EXACT CONFIG REQUIRED)
add_executable(native_cgroup_rollback_contract main.cpp faults.cpp)
target_compile_features(native_cgroup_rollback_contract PRIVATE cxx_std_20)
target_compile_options(native_cgroup_rollback_contract PRIVATE -Wall -Wextra -Wpedantic)
# Only this installed consumer exports the test interposers. No preload or
# Workers source/build flags; production library is the normal Release install.
set_target_properties(native_cgroup_rollback_contract PROPERTIES ENABLE_EXPORTS ON)
target_link_libraries(native_cgroup_rollback_contract PRIVATE Workers::Workers ${CMAKE_DL_LIBS})
