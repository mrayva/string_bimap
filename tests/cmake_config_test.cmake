# A backend switched OFF must not be advertised by the installed package, even
# when an earlier configure left its paths in the cache.
set(build_dir "${BINARY_DIR}/cmake-config-test")
file(REMOVE_RECURSE "${build_dir}")
execute_process(
    COMMAND
        "${CMAKE_COMMAND}" -S "${SOURCE_DIR}" -B "${build_dir}"
        "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}"
        -DSTRING_BIMAP_BUILD_EXAMPLES=OFF -DSTRING_BIMAP_BUILD_TOOLS=OFF
        -DSTRING_BIMAP_BUILD_TESTS=OFF -DSTRING_BIMAP_BUILD_BENCHMARKS=OFF
        -DSTRING_BIMAP_USE_XCDAT=OFF -DSTRING_BIMAP_USE_MARISA=OFF
        -DSTRING_BIMAP_USE_HAT_TRIE=OFF -DSTRING_BIMAP_USE_ARRAY_HASH=OFF
        -DSTRING_BIMAP_USE_PTHASH=OFF
        -DSTRING_BIMAP_XCDAT_INCLUDE_DIR=/stale -DSTRING_BIMAP_MARISA_INCLUDE_DIR=/stale
        -DSTRING_BIMAP_MARISA_LIBRARY=/stale -DSTRING_BIMAP_HAT_TRIE_INCLUDE_DIR=/stale
        -DSTRING_BIMAP_ARRAY_HASH_INCLUDE_DIR=/stale
    RESULT_VARIABLE result
    OUTPUT_QUIET
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "configure failed")
endif()
file(READ "${build_dir}/string_bimapConfig.cmake" config)
if(config MATCHES "if\\(TRUE\\)")
    message(FATAL_ERROR "disabled backend is still advertised")
endif()
file(REMOVE_RECURSE "${build_dir}")
