#
# Rosalie's Mupen GUI CMakeLists.txt
#
cmake_minimum_required(VERSION 3.15)

option(PORTABLE_INSTALL "Portable Installation" ON)
option(UPDATER          "Enables updater" ${WIN32})
option(APPIMAGE_UPDATER "Enables AppImage updater" OFF)
option(KCA_DRAG_DROP    "Enables drag and drop using KCoreAddons" OFF) # https://bugreports.qt.io/browse/QTBUG-91357
option(NETPLAY          "Enables netplay" ON)
option(SCRIPTING        "Enables JavaScript scripting support" ON)
option(USE_CCACHE       "Enables usage of ccache when ccache has been found" ON)
option(NO_ASM           "Disables the usage of assembly in the mupen64plus-core" OFF)
option(USE_ANGRYLION    "Enables building angrylion-rdp-plus which uses a non-GPL compliant license" OFF)
option(INSTALL_CHEATS   "Installs bundled cheat files" ON)
option(RMGK_BUILD_TESTS "Build standalone RMG-Core unit tests" OFF)
set(KAILLERA_APP_VERSION_OVERRIDE "" CACHE STRING "Override Kaillera app version string advertised by RMG-K (dev/testing)")

project(RMG)

if (SCRIPTING)
    add_definitions(-DSCRIPTING_ENABLED)
endif()

# Keep the rolling test package on the test channel even at a tagged commit.
set(RMGK_TEST_BUILD_NUMBER "$ENV{RMGK_TEST_BUILD_NUMBER}")
if (NOT RMGK_TEST_BUILD_NUMBER STREQUAL "" AND NOT RMGK_TEST_BUILD_NUMBER MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "RMGK_TEST_BUILD_NUMBER must be a positive integer")
endif()

find_package(Git)
if (GIT_FOUND)
    # Check if the current commit has an exact tag match
    execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --tags --exact-match --match "v*"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE GIT_TAG_RESULT
        OUTPUT_VARIABLE GIT_TAG_VERSION
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if (${GIT_TAG_RESULT} EQUAL 0 AND NOT RMGK_TEST_BUILD_NUMBER)
        # We're on a tagged commit, use the tag
        set(GIT_VERSION "${GIT_TAG_VERSION}")
        set(GIT_RESULT 0)
    else()
        # No exact tag, use vdev-<commit_count>
        execute_process(
            COMMAND ${GIT_EXECUTABLE} rev-list --count HEAD
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            RESULT_VARIABLE GIT_RESULT
            OUTPUT_VARIABLE GIT_COMMIT_COUNT
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if (${GIT_RESULT} EQUAL 0)
            set(GIT_VERSION "vdev-${GIT_COMMIT_COUNT}")
            # Append the commit so a test build can be traced back to its source
            execute_process(
                COMMAND ${GIT_EXECUTABLE} rev-parse --short=8 HEAD
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
                RESULT_VARIABLE GIT_HASH_RESULT
                OUTPUT_VARIABLE GIT_COMMIT_HASH
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE
            )
            if (${GIT_HASH_RESULT} EQUAL 0)
                set(GIT_VERSION "vdev-${GIT_COMMIT_COUNT}-${GIT_COMMIT_HASH}")
            endif()
        endif()
    endif()
    # The commit, also for a tagged version, and whether it had local changes.
    # Line endings don't count: a checkout with CRLF looks changed to a git
    # that isn't set up for it, such as MSYS2's.
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE GIT_COMMIT_FULL
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    execute_process(
        COMMAND ${GIT_EXECUTABLE} diff --quiet --ignore-cr-at-eol HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE GIT_LOCAL_CHANGES
        ERROR_QUIET
    )
    if (GIT_COMMIT_FULL AND "${GIT_LOCAL_CHANGES}" STREQUAL "1")
        set(GIT_COMMIT_FULL "${GIT_COMMIT_FULL} with local changes")
    endif()
endif(GIT_FOUND)
if (NOT GIT_COMMIT_FULL)
    set(GIT_COMMIT_FULL "unknown")
endif()
if (NOT GIT_FOUND OR NOT ${GIT_RESULT} EQUAL 0)
    # In a worktree .git is a file that points outside this folder, which a
    # sandboxed build can't follow. The VERSION file would be wrong there.
    if (EXISTS "${CMAKE_SOURCE_DIR}/.git" AND NOT IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.git")
        message(FATAL_ERROR "git can't read this worktree, so the version is unknown. Build from a normal clone instead.")
    endif()
    if (NOT ${GIT_RESULT} EQUAL 0)
        message(WARNING "git failed to retrieve the current revision, falling back to VERSION file!")
    endif()
    file(STRINGS "VERSION" GIT_VERSION)
endif()

# vdev builds default to the test lobby, tagged releases to prod.
# Checked before the override below so faking a version doesn't change servers.
if (GIT_VERSION MATCHES "^vdev-")
    set(RMGK_TEST_BUILD ON)
endif()

if (KAILLERA_APP_VERSION_OVERRIDE)
    message(STATUS "Overriding app version for dev testing: ${KAILLERA_APP_VERSION_OVERRIDE}")
    set(GIT_VERSION "${KAILLERA_APP_VERSION_OVERRIDE}")
endif()

if (USE_CCACHE)
    find_program(CCACHE_FOUND ccache)
    if (CCACHE_FOUND)
        set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE ccache)
    else(CCACHE_FOUND)
        set(USE_CCACHE OFF)
    endif(CCACHE_FOUND)
endif(USE_CCACHE)

if (NOT PORTABLE_INSTALL AND WIN32)
    message(WARNING "Not-Portable build not supported on windows, re-enabling PORTABLE_INSTALL!")
    set(PORTABLE_INSTALL ON)
endif()

if (NOT PORTABLE_INSTALL AND UPDATER AND NOT APPIMAGE_UPDATER)
    message(WARNING "Not-Portable builds don't support the updater, disabling UPDATER")
    set(UPDATER OFF)
endif()

if (APPIMAGE_UPDATER AND WIN32)
    message(WARNING "AppImage updater not supported on windows, disabling APPIMAGE_UPDATER!")
    set(APPIMAGE_UPDATER OFF)
endif()

if (UPDATER AND NOT WIN32 AND NOT APPIMAGE_UPDATER)
    message(WARNING "Only AppImage updater is supported on linux, disabling UPDATER!")
    set(UPDATER OFF)
endif()

if (FORCE_XCB AND WIN32)
    message(WARNING "XCB Qt platform not supported on windows, disabling FORCE_XCB!")
    set(FORCE_XCB OFF)
endif()

if (PORTABLE_INSTALL)
    set(CMAKE_INSTALL_PREFIX "")
    set(INSTALL_PATH "Bin/${CMAKE_BUILD_TYPE}")
    set(RMG_INSTALL_PATH "${INSTALL_PATH}")
    set(SYSTEM_LIB_INSTALL_PATH "${INSTALL_PATH}")
    set(LIB_INSTALL_PATH "${INSTALL_PATH}")
    set(CORE_INSTALL_PATH "${INSTALL_PATH}/Core")
    set(PLUGIN_INSTALL_PATH "${INSTALL_PATH}/Plugin")
    set(DATA_INSTALL_PATH "${INSTALL_PATH}/Data")
    set(INSTALL_DESKTOP_FILE OFF)
else()
    include(GNUInstallDirs)
    set(RMG_INSTALL_PATH "${CMAKE_INSTALL_BINDIR}")
    set(SYSTEM_LIB_INSTALL_PATH "${CMAKE_INSTALL_LIBDIR}")
    set(LIB_INSTALL_PATH "${SYSTEM_LIB_INSTALL_PATH}/RMG")
    set(CORE_INSTALL_PATH "${SYSTEM_LIB_INSTALL_PATH}/RMG/Core")
    set(PLUGIN_INSTALL_PATH "${SYSTEM_LIB_INSTALL_PATH}/RMG/Plugin")
    set(DATA_INSTALL_PATH "${CMAKE_INSTALL_DATADIR}/RMG")
    set(INSTALL_DESKTOP_FILE ON)
    set(METAINFO_INSTALL_PATH "${CMAKE_INSTALL_DATADIR}/metainfo/")
    set(DESKTOP_INSTALL_PATH "${CMAKE_INSTALL_DATADIR}/applications")
    set(ICON_INSTALL_PATH "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps/")
endif()

add_subdirectory(Source/3rdParty)
add_subdirectory(Source/3rdParty/lzma)
if (NETPLAY)
    add_subdirectory(Source/n02)
endif()
add_subdirectory(Source/RMG-Core)
if (SCRIPTING)
    add_subdirectory(Source/RMG-Scripting)
endif()
add_subdirectory(Source/RMG)
add_subdirectory(Source/RMG-Audio)
if (NETPLAY)
    add_subdirectory(Source/RMG-Audio-Capture)
endif()
add_subdirectory(Source/RMG-Input)
add_subdirectory(Source/RMG-Input-GCA)
add_subdirectory(Source/RMG-Input-Mixed)
install(TARGETS RMG-Core
    DESTINATION ${SYSTEM_LIB_INSTALL_PATH}
)
install(TARGETS RMG
    DESTINATION ${RMG_INSTALL_PATH}
)
install(TARGETS RMG-Audio
    DESTINATION ${PLUGIN_INSTALL_PATH}/Audio
)
if (NETPLAY)
    install(TARGETS RMG-Audio-Capture
        DESTINATION ${PLUGIN_INSTALL_PATH}/Audio
    )
endif()
install(TARGETS RMG-Input RMG-Input-GCA RMG-Input-Mixed
    DESTINATION ${PLUGIN_INSTALL_PATH}/Input
)

if (WIN32)
    add_subdirectory(Source/Installer)

    add_custom_target(bundle_dependencies
        COMMAND bash "${CMAKE_SOURCE_DIR}/Source/Script/BundleDependencies.sh" "${CMAKE_SOURCE_DIR}/Bin/${CMAKE_BUILD_TYPE}/RMG-K.exe" "${CMAKE_SOURCE_DIR}/Bin/${CMAKE_BUILD_TYPE}"
	)

    # kailleraclient.dll no longer needed - n02 is statically linked
endif(WIN32)

set(LIB_PERMISSIONS OWNER_READ OWNER_EXECUTE OWNER_WRITE
                    GROUP_READ GROUP_EXECUTE
                    WORLD_READ WORLD_EXECUTE)

install(FILES ${MUPEN64PLUSCORE_LIB}
    DESTINATION ${CORE_INSTALL_PATH}
    PERMISSIONS ${LIB_PERMISSIONS}
)
install(FILES ${MUPEN64PLUSCORE_INI} Data/font.ttf
    DESTINATION ${DATA_INSTALL_PATH}
)
install(FILES ${SDL_GAMECONTROLLERDB} ${CMAKE_SOURCE_DIR}/Data/InputProfileDB.json
    DESTINATION ${DATA_INSTALL_PATH}
)
if (SCRIPTING)
    file(GLOB SCRIPT_JS_FILES ${CMAKE_SOURCE_DIR}/Data/Scripts/*.js)
    install(FILES ${SCRIPT_JS_FILES}
        DESTINATION ${DATA_INSTALL_PATH}/DefaultScripts
    )
endif(SCRIPTING)
if (INSTALL_CHEATS)
    file(GLOB GENERATED_CHEAT_FILES ${CMAKE_SOURCE_DIR}/Data/Cheats/Generated/*.cht)
    file(GLOB CUSTOM_CHEAT_FILES ${CMAKE_SOURCE_DIR}/Data/Cheats/Custom/*.cht)
    install(FILES ${GENERATED_CHEAT_FILES} ${CUSTOM_CHEAT_FILES}
        DESTINATION ${DATA_INSTALL_PATH}/Cheats
    )
endif(INSTALL_CHEATS)
# Netplay game options packs, with the README and patch sources beside them.
install(DIRECTORY ${CMAKE_SOURCE_DIR}/Data/GameOptions/
    DESTINATION ${DATA_INSTALL_PATH}/GameOptions
    FILES_MATCHING PATTERN "*.json" PATTERN "*.md" PATTERN "*.asm"
)
# Lockstep frame buffer copies: learned copy code per ROM (MD5), with shipped seed lists.
install(DIRECTORY ${CMAKE_SOURCE_DIR}/Data/fblock/
    DESTINATION ${DATA_INSTALL_PATH}/fblock
    FILES_MATCHING PATTERN "*.seed.txt" PATTERN "README.md"
)
install(FILES ${MUPEN64PLUS_PLUGIN_RSP_CXD4}
    DESTINATION ${PLUGIN_INSTALL_PATH}/RSP
    PERMISSIONS ${LIB_PERMISSIONS}
)
install(FILES ${MUPEN64PLUS_PLUGIN_RSP_HLE}
    DESTINATION ${PLUGIN_INSTALL_PATH}/RSP
    PERMISSIONS ${LIB_PERMISSIONS}
)
install(FILES ${MUPEN64PLUS_PLUGIN_RSP_PARALLEL}
    DESTINATION ${PLUGIN_INSTALL_PATH}/RSP
    PERMISSIONS ${LIB_PERMISSIONS}
)
install(FILES ${MUPEN64PLUS_PLUGIN_INPUT_RAPHNET}
    DESTINATION ${PLUGIN_INSTALL_PATH}/Input
    PERMISSIONS ${LIB_PERMISSIONS}
)
if (USE_ANGRYLION)
    install(FILES ${MUPEN64PLUS_PLUGIN_GFX_ANGRYLION}
        DESTINATION ${PLUGIN_INSTALL_PATH}/GFX
        PERMISSIONS ${LIB_PERMISSIONS}
    )
endif(USE_ANGRYLION)
install(FILES ${MUPEN64PLUS_PLUGIN_GFX_GLIDEN64}
    DESTINATION ${PLUGIN_INSTALL_PATH}/GFX
    PERMISSIONS ${LIB_PERMISSIONS}
)
install(FILES ${MUPEN64PLUS_PLUGIN_GFX_GLIDEN64_DATA}
    DESTINATION ${DATA_INSTALL_PATH}
)
install(FILES ${MUPEN64PLUS_PLUGIN_GFX_PARALLEL}
    DESTINATION ${PLUGIN_INSTALL_PATH}/GFX
    PERMISSIONS ${LIB_PERMISSIONS}
)

if (INSTALL_DESKTOP_FILE)
    install(FILES Package/io.github.jay_day.RMG_K.desktop
        DESTINATION ${DESKTOP_INSTALL_PATH}
    )
    install(FILES Package/io.github.jay_day.RMG_K.svg
        DESTINATION ${ICON_INSTALL_PATH}
    )
    # the release entry is generated so it never goes stale
    set(RMGK_METAINFO_VERSION "${GIT_VERSION}")
    set(RMGK_METAINFO_TYPE "stable")
    if (NOT GIT_VERSION MATCHES "^v[0-9]+(\\.[0-9]+)*$")
        set(RMGK_METAINFO_TYPE "development")
    endif()
    set(RMGK_METAINFO_DATE "")
    if (GIT_FOUND)
        execute_process(
            COMMAND ${GIT_EXECUTABLE} log -1 --format=%cs
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE RMGK_METAINFO_DATE
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
    endif()
    if (NOT RMGK_METAINFO_DATE)
        string(TIMESTAMP RMGK_METAINFO_DATE "%Y-%m-%d" UTC)
    endif()
    configure_file(Package/io.github.jay_day.RMG_K.metainfo.xml.in
        ${CMAKE_CURRENT_BINARY_DIR}/io.github.jay_day.RMG_K.metainfo.xml @ONLY
    )
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.jay_day.RMG_K.metainfo.xml
        DESTINATION ${METAINFO_INSTALL_PATH}
    )
endif(INSTALL_DESKTOP_FILE)

if (RMGK_BUILD_TESTS)
    enable_testing()
    add_subdirectory(Tests)
endif(RMGK_BUILD_TESTS)
