cmake_minimum_required(VERSION 3.16)

# `chain-psitri` is a side-by-side dual-backend library that mirrors every
# Antelope `db_*` host call onto a psitri-backed contract database, so we can
# detect divergence between chainbase and psitri while syncing a real chain.
#
# Phase 1 builds out of tree against a `~/psitri-merge` checkout via
# `-DPSITRI_ROOT=...`. Antelope itself does not yet add this directory to its
# build; that wiring lands in Phase 1.4 (dual_backend dispatcher).

# Pick up Homebrew clang on macOS (AppleClang lags on C++23 features).
# Must happen before project().
if(NOT DEFINED PROJECT_NAME)
    if(APPLE AND NOT CMAKE_CXX_COMPILER)
        set(CMAKE_CXX_COMPILER "/opt/homebrew/opt/llvm/bin/clang++")
        set(CMAKE_C_COMPILER   "/opt/homebrew/opt/llvm/bin/clang")
    endif()
    project(chain_psitri VERSION 0.1.0 LANGUAGES CXX)
endif()

if(NOT DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

option(CHAIN_PSITRI_BUILD_TESTS "Build chain-psitri tests" ON)

set(PSITRI_ROOT "" CACHE PATH "Path to a psitri-merge checkout (provides target 'psitri').")
if(NOT TARGET psitri)
    if(NOT PSITRI_ROOT)
        message(FATAL_ERROR
            "chain-psitri: PSITRI_ROOT is unset and target 'psitri' is not defined. "
            "Re-run cmake with -DPSITRI_ROOT=/path/to/psitri-merge.")
    endif()
    set(BUILD_TESTS OFF CACHE BOOL "Disable psitri's own tests when used as subdirectory" FORCE)
    set(BUILD_DUCKDB OFF CACHE BOOL "" FORCE)
    set(BUILD_ROCKSDB_BENCH OFF CACHE BOOL "" FORCE)
    set(BUILD_TIDESDB_BENCH OFF CACHE BOOL "" FORCE)
    # Don't use psitri-merge's DISABLE_NEON workaround — its `-include`
    # path uses CMAKE_SOURCE_DIR which becomes spring's root when nested.
    # Instead we keep psitri's NEON path live and rely on the
    # `psitri_glue.cpp` PIMPL boundary to keep <arm_neon.h> out of
    # softfloat-using TUs.
    add_subdirectory(${PSITRI_ROOT} ${CMAKE_BINARY_DIR}/_psitri EXCLUDE_FROM_ALL)
endif()

add_library(chain_psitri INTERFACE)
target_include_directories(chain_psitri INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(chain_psitri INTERFACE psitri)

if(CHAIN_PSITRI_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
