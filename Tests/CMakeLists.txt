#
# Standalone RMG-Core unit tests (opt-in via -DRMGK_BUILD_TESTS=ON)
#
add_custom_target(replay_tests)

set(RP ${CMAKE_SOURCE_DIR}/Source/RMG-Core/Replay)

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

# rmgk_add_replay_test(<name>
#     SOURCES <files...>      sources, relative to this directory or absolute
#     [INCLUDES <dirs...>]    extra include directories (RMG-Core is always added)
#     [LIBS <targets...>]     libraries to link
#     [DEFS <defines...>])    compile definitions
function(rmgk_add_replay_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;INCLUDES;LIBS;DEFS" ${ARGN})

    add_executable(${name} ${ARG_SOURCES})
    set_target_properties(${name} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_include_directories(${name} PRIVATE
        ${CMAKE_SOURCE_DIR}/Source/RMG-Core
        ${ARG_INCLUDES}
    )
    if (ARG_LIBS)
        target_link_libraries(${name} PRIVATE ${ARG_LIBS})
    endif()
    if (ARG_DEFS)
        target_compile_definitions(${name} PRIVATE ${ARG_DEFS})
    endif()
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra)
    endif()

    add_dependencies(replay_tests ${name})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

rmgk_add_replay_test(test_rdram_view
    SOURCES
        Replay/test_rdram_view.cpp
        ${RP}/RdramView.cpp
)

rmgk_add_replay_test(test_rmgr_format_and_buffer
    SOURCES
        Replay/test_rmgr_format_and_buffer.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_rmgr_writer
    SOURCES
        Replay/test_rmgr_writer.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_file_publish
    SOURCES
        Replay/test_file_publish.cpp
        ${RP}/FilePublish.cpp
    LIBS Threads::Threads
)

rmgk_add_replay_test(test_async_file_writer
    SOURCES
        Replay/test_async_file_writer.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/FilePublish.cpp
        ${RP}/AsyncFileWriter.cpp
    LIBS ZLIB::ZLIB Threads::Threads
)

rmgk_add_replay_test(test_smash64_memory
    SOURCES
        Replay/test_smash64_memory.cpp
        ${RP}/Smash64Memory.cpp
)

rmgk_add_replay_test(test_smash64_world_memory
    SOURCES
        Replay/test_smash64_world_memory.cpp
        ${RP}/Smash64Memory.cpp
)

rmgk_add_replay_test(test_smash64_remix_memory
    SOURCES
        Replay/test_smash64_remix_memory.cpp
        ${RP}/Smash64RemixMemory.cpp
)

rmgk_add_replay_test(test_smash64_format
    SOURCES
        Replay/test_smash64_format.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Format.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_smash64_frame_sampler
    SOURCES
        Replay/test_smash64_frame_sampler.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64FrameSampler.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_smash64_match_prelude
    SOURCES
        Replay/test_smash64_match_prelude.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64RemixMemory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64MatchPrelude.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_smash64_recorder
    SOURCES
        Replay/test_smash64_recorder.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64RemixMemory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64FrameSampler.cpp
        ${RP}/Smash64MatchPrelude.cpp
        ${RP}/Smash64Recorder.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_pending_match_queue
    SOURCES
        Replay/test_pending_match_queue.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64RemixMemory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64FrameSampler.cpp
        ${RP}/Smash64MatchPrelude.cpp
        ${RP}/Smash64Recorder.cpp
        ${RP}/PendingMatchQueue.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_rollback_recorder
    SOURCES
        Replay/test_rollback_recorder.cpp
        Replay/TestAllocFail.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64RemixMemory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64FrameSampler.cpp
        ${RP}/Smash64MatchPrelude.cpp
        ${RP}/Smash64Recorder.cpp
        ${RP}/PendingMatchQueue.cpp
        ${RP}/RollbackRecorder.cpp
    INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}
)

rmgk_add_replay_test(test_save_source
    SOURCES
        Replay/test_save_source.cpp
    INCLUDES
        ${CMAKE_SOURCE_DIR}/Source/3rdParty/mupen64plus-core/src
)

rmgk_add_replay_test(test_replay_session
    SOURCES
        Replay/test_replay_session.cpp
        ${RP}/RmgrFormat.cpp
        ${RP}/EventBuffer.cpp
        ${RP}/RmgrWriter.cpp
        ${RP}/FilePublish.cpp
        ${RP}/AsyncFileWriter.cpp
        ${RP}/Smash64Memory.cpp
        ${RP}/Smash64RemixMemory.cpp
        ${RP}/Smash64Format.cpp
        ${RP}/Smash64FrameSampler.cpp
        ${RP}/Smash64MatchPrelude.cpp
        ${RP}/Smash64Recorder.cpp
        ${RP}/PendingMatchQueue.cpp
        ${RP}/RollbackRecorder.cpp
        ${RP}/ReplaySession.cpp
    LIBS ZLIB::ZLIB Threads::Threads
    DEFS RMGK_HAVE_P2P_TRANSPORT
)
