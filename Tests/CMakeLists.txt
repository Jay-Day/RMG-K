#
# Standalone RMG-Core unit tests (opt-in via -DRMGK_BUILD_TESTS=ON)
#
add_custom_target(replay_tests)

add_executable(test_rdram_view
    Replay/test_rdram_view.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RdramView.cpp
)

set_target_properties(test_rdram_view PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_rdram_view PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_rdram_view PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_rdram_view)
add_test(NAME test_rdram_view COMMAND test_rdram_view)
