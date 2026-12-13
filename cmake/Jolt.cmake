include_guard(GLOBAL)
include(FetchContent)
# Scope Jolt's generic option names to its subdirectory, not ODE or the game.
function(tto_add_jolt)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  foreach(flag OVERRIDE_CXX_FLAGS INTERPROCEDURAL_OPTIMIZATION ENABLE_ALL_WARNINGS
      GENERATE_DEBUG_SYMBOLS ENABLE_INSTALL DEBUG_RENDERER_IN_DEBUG_AND_RELEASE
      PROFILER_IN_DEBUG_AND_RELEASE FLOATING_POINT_EXCEPTIONS_ENABLED
      USE_SSE4_1 USE_SSE4_2 USE_AVX USE_AVX2 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
    set(${flag} OFF)
  endforeach()
  set(CPP_RTTI_ENABLED ON)
  FetchContent_Declare(jolt
    URL https://codeload.github.com/jrouwe/JoltPhysics/tar.gz/refs/tags/v5.3.0
    URL_HASH SHA256=e7f9621e480646c434150e1fbe3a9410f4ec4b04ffe54791e0678326b741b918
    SOURCE_SUBDIR Build SYSTEM EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(jolt)
  install(FILES "${jolt_SOURCE_DIR}/LICENSE" DESTINATION share/doc/toyota-trafik/third_party RENAME Jolt-LICENSE.txt)
endfunction()
tto_add_jolt()
