set(SRCS
  src/base_executor.cpp
  src/bitops.cpp
  src/instr.cpp
  src/memory.cpp
  src/syscall.cpp
  src/base_interp_executor.cpp
  src/interp_executor.cpp
  src/thread_executor.cpp
  src/jit_executor.cpp
  src/loader.cpp)

add_library(sim_static 
  STATIC ${SRCS}
)

target_include_directories(sim_static 
  PUBLIC include
)

target_compile_definitions(sim_static
  PUBLIC LOG_FILE=${CMAKE_CURRENT_BINARY_DIR}/sim.log)

target_link_libraries(sim_static 
  PUBLIC 
    sim_flags
    cxxopts::cxxopts
    elfio::elfio
    asmjit::asmjit
)

