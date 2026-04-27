find_package(Catch2 3 REQUIRED)

add_executable(chain-psitri-tests
    key_codec_tests.cpp
    iterator_cache_tests.cpp
    contract_db_tests.cpp
    dual_backend_tests.cpp
    secondary_index_tests.cpp
)
target_link_libraries(chain-psitri-tests
    PRIVATE
        chain_psitri
        Catch2::Catch2WithMain
)
set_target_properties(chain-psitri-tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_test(NAME chain-psitri-tests COMMAND chain-psitri-tests)
