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

add_executable(test_rmgr_format_and_buffer
    Replay/test_rmgr_format_and_buffer.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
)

set_target_properties(test_rmgr_format_and_buffer PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_rmgr_format_and_buffer PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_rmgr_format_and_buffer PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_rmgr_format_and_buffer)
add_test(NAME test_rmgr_format_and_buffer COMMAND test_rmgr_format_and_buffer)

add_executable(test_rmgr_writer
    Replay/test_rmgr_writer.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
)

set_target_properties(test_rmgr_writer PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_rmgr_writer PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_rmgr_writer PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_rmgr_writer)
add_test(NAME test_rmgr_writer COMMAND test_rmgr_writer)

find_package(Threads REQUIRED)

add_executable(test_file_publish
    Replay/test_file_publish.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/FilePublish.cpp
)

set_target_properties(test_file_publish PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_file_publish PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

target_link_libraries(test_file_publish PRIVATE Threads::Threads)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_file_publish PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_file_publish)
add_test(NAME test_file_publish COMMAND test_file_publish)

find_package(ZLIB REQUIRED)

add_executable(test_async_file_writer
    Replay/test_async_file_writer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/FilePublish.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/AsyncFileWriter.cpp
)

set_target_properties(test_async_file_writer PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_async_file_writer PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

target_link_libraries(test_async_file_writer PRIVATE
    ZLIB::ZLIB
    Threads::Threads
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_async_file_writer PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_async_file_writer)
add_test(NAME test_async_file_writer COMMAND test_async_file_writer)

add_executable(test_smash64_memory
    Replay/test_smash64_memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
)

set_target_properties(test_smash64_memory PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_memory PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_memory PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_memory)
add_test(NAME test_smash64_memory COMMAND test_smash64_memory)

add_executable(test_smash64_world_memory
    Replay/test_smash64_world_memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
)

set_target_properties(test_smash64_world_memory PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_world_memory PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_world_memory PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_world_memory)
add_test(NAME test_smash64_world_memory COMMAND test_smash64_world_memory)

add_executable(test_smash64_remix_memory
    Replay/test_smash64_remix_memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
)

set_target_properties(test_smash64_remix_memory PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_remix_memory PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_remix_memory PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_remix_memory)
add_test(NAME test_smash64_remix_memory COMMAND test_smash64_remix_memory)

add_executable(test_smash64_format
    Replay/test_smash64_format.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
)

set_target_properties(test_smash64_format PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_format PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_format PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_format)
add_test(NAME test_smash64_format COMMAND test_smash64_format)

add_executable(test_smash64_frame_sampler
    Replay/test_smash64_frame_sampler.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64FrameSampler.cpp
)

set_target_properties(test_smash64_frame_sampler PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_frame_sampler PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_frame_sampler PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_frame_sampler)
add_test(NAME test_smash64_frame_sampler COMMAND test_smash64_frame_sampler)

add_executable(test_smash64_match_prelude
    Replay/test_smash64_match_prelude.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64MatchPrelude.cpp
)

set_target_properties(test_smash64_match_prelude PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_match_prelude PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_match_prelude PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_match_prelude)
add_test(NAME test_smash64_match_prelude COMMAND test_smash64_match_prelude)

add_executable(test_smash64_recorder
    Replay/test_smash64_recorder.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64FrameSampler.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64MatchPrelude.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Recorder.cpp
)

set_target_properties(test_smash64_recorder PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_smash64_recorder PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_smash64_recorder PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_smash64_recorder)
add_test(NAME test_smash64_recorder COMMAND test_smash64_recorder)

add_executable(test_pending_match_queue
    Replay/test_pending_match_queue.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64FrameSampler.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64MatchPrelude.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Recorder.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/PendingMatchQueue.cpp
)

set_target_properties(test_pending_match_queue PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_pending_match_queue PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_pending_match_queue PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_pending_match_queue)
add_test(NAME test_pending_match_queue COMMAND test_pending_match_queue)

add_executable(test_rollback_recorder
    Replay/test_rollback_recorder.cpp
    Replay/TestAllocFail.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64FrameSampler.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64MatchPrelude.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Recorder.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/PendingMatchQueue.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RollbackRecorder.cpp
)

set_target_properties(test_rollback_recorder PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_rollback_recorder PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_rollback_recorder PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_rollback_recorder)
add_test(NAME test_rollback_recorder COMMAND test_rollback_recorder)

add_executable(test_save_source
    Replay/test_save_source.cpp
)

set_target_properties(test_save_source PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_save_source PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/3rdParty/mupen64plus-core/src
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_save_source PRIVATE -Wall -Wextra)
endif()

add_dependencies(replay_tests test_save_source)
add_test(NAME test_save_source COMMAND test_save_source)

add_executable(test_replay_session
    Replay/test_replay_session.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrFormat.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/EventBuffer.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RmgrWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/FilePublish.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/AsyncFileWriter.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Memory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64RemixMemory.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Format.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64FrameSampler.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64MatchPrelude.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/Smash64Recorder.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/PendingMatchQueue.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/RollbackRecorder.cpp
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay/ReplaySession.cpp
)

set_target_properties(test_replay_session PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_include_directories(test_replay_session PRIVATE
    ${CMAKE_SOURCE_DIR}/Source/RMG-Core
)

target_link_libraries(test_replay_session PRIVATE
    ZLIB::ZLIB
    Threads::Threads
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_replay_session PRIVATE -Wall -Wextra)
endif()

target_compile_definitions(test_replay_session PRIVATE RMGK_HAVE_P2P_TRANSPORT)

add_dependencies(replay_tests test_replay_session)
add_test(NAME test_replay_session COMMAND test_replay_session)
