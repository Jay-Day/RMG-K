#
# Rosalie's Mupen GUI CMakeLists.txt
#
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.2 COMPONENTS Gui Widgets Core Svg LinguistTools REQUIRED)

if (NOT WIN32 AND NOT APPLE)
    find_package(Qt6 REQUIRED COMPONENTS DBus)
endif(NOT WIN32 AND NOT APPLE)

if (PORTABLE_INSTALL)
    add_definitions(-DPORTABLE_INSTALL)
endif(PORTABLE_INSTALL)

if (RMGK_TEST_BUILD)
    add_definitions(-DRMGK_TEST_BUILD)
    option(RMGK_USE_PRODUCTION_LOBBY "Use the production lobby in this development build" OFF)
    if (NOT RMGK_USE_PRODUCTION_LOBBY)
        set_property(SOURCE UserInterface/Dialog/Lobby/LobbyConnectDialog.cpp
            APPEND PROPERTY COMPILE_DEFINITIONS RMGK_USE_TEST_LOBBY)
    endif()
endif(RMGK_TEST_BUILD)

if (UPDATER)
    find_package(Qt6 COMPONENTS Network REQUIRED)
    add_definitions(-DUPDATER)
endif(UPDATER)

if (APPIMAGE_UPDATER)
    add_definitions(-DAPPIMAGE_UPDATER)
endif(APPIMAGE_UPDATER)

if (KCA_DRAG_DROP)
    find_package(KF6CoreAddons REQUIRED)
    add_definitions(-DKCA_DRAG_DROP)
endif(KCA_DRAG_DROP)

if (NETPLAY)
    find_package(Qt6 COMPONENTS WebSockets Network Concurrent REQUIRED)
    add_definitions(-DNETPLAY)
endif(NETPLAY)

find_package(SDL3 REQUIRED)
if (WIN32 AND NETPLAY)
    find_package(OpenGL REQUIRED)
endif()

# hidapi for raphnet adapter input test dialog
find_package(PkgConfig REQUIRED)
if (WIN32 OR APPLE)
    pkg_check_modules(HIDAPI REQUIRED hidapi)
else()
    pkg_check_modules(HIDAPI REQUIRED hidapi-hidraw)
endif()
pkg_check_modules(LIBUSB1 REQUIRED libusb-1.0)

set(RMG_SOURCES
    UserInterface/MainWindow.cpp
    UserInterface/MainWindow.ui
    UserInterface/MainWindowChrome.cpp
    UserInterface/AppTheme.cpp
    UserInterface/Dialog/Lobby/LobbyTheme.cpp
    UserInterface/Dialog/Lobby/LobbyWidgets.cpp
    UserInterface/Widget/RomBrowser/RomBrowserWidget.cpp
    UserInterface/Widget/RomBrowser/RomBrowserItems.cpp
    UserInterface/Widget/RomBrowser/RomLibrary.cpp
    UserInterface/Widget/RomBrowser/RomBrowserListViewWidget.cpp
    UserInterface/Widget/RomBrowser/RomBrowserGridViewWidget.cpp
    UserInterface/Widget/RomBrowser/RomBrowserLoadingWidget.cpp
    UserInterface/Widget/RomBrowser/RomBrowserEmptyWidget.cpp
    UserInterface/Widget/RomBrowser/RomBrowserEmptyWidget.ui
    UserInterface/Widget/Render/DummyWidget.cpp
    UserInterface/Widget/Render/OGLWidget.cpp
    UserInterface/Widget/Render/VKWidget.cpp
    UserInterface/Widget/KeybindButton.cpp
    UserInterface/Widget/EditableComboBox.cpp
    UserInterface/Dialog/SettingsDialog.cpp
    UserInterface/Dialog/SettingsDialog.ui
    UserInterface/Dialog/Cheats/CheatsCommon.cpp
    UserInterface/Dialog/Cheats/CheatsDialog.cpp
    UserInterface/Dialog/Cheats/CheatsDialog.ui
    UserInterface/Dialog/Cheats/AddCheatDialog.cpp
    UserInterface/Dialog/Cheats/AddCheatDialog.ui
    UserInterface/Dialog/Cheats/ChooseCheatOptionDialog.cpp
    UserInterface/Dialog/Cheats/ChooseCheatOptionDialog.ui
    UserInterface/Dialog/UnifiedInputDialog.cpp
    UserInterface/Dialog/RomInfoDialog.cpp
    UserInterface/Dialog/RomInfoDialog.ui
    UserInterface/Dialog/AboutDialog.cpp
    UserInterface/Dialog/AboutDialog.ui
    UserInterface/Dialog/LogDialog.cpp
    UserInterface/Dialog/LogDialog.ui
    UserInterface/Dialog/ScriptingConsoleDialog.cpp
    UserInterface/NoFocusDelegate.cpp
    UserInterface/EventFilter.cpp
    UserInterface/WheelGuard.cpp
    UserInterface/UIResources.rc
    UserInterface/UIResources.qrc
    UserInterface/Flags.qrc
    UserInterface/LobbyResources.qrc
    Thread/RomSearcherThread.cpp
    Thread/EmulationThread.cpp
    Utilities/QtKeyToSdl3Key.cpp
    Utilities/QtMessageBox.cpp
    Utilities/Translation.cpp
    Utilities/GpuSelect.cpp
    Utilities/MacVulkanDriver.cpp
    OnScreenDisplay.cpp
    Callbacks.cpp
    VidExt.cpp
    main.cpp
    ../RMG-Input/UserInterface/Widget/ControllerImageWidget.cpp
    ../RMG-Input/UserInterface/UICommon.cpp
    ../RMG-Input/UserInterface/OptionsDialog.cpp
    ../RMG-Input/UserInterface/HotkeysDialog.cpp
    ../RMG-Input/UserInterface/Widget/HotkeyButton.cpp
    ../RMG-Input/Utilities/Sdl3ButtonLabelToString.cpp
)

if (UPDATER)
    list(APPEND RMG_SOURCES
        UserInterface/Dialog/Update/UpdateDialog.cpp
        UserInterface/Dialog/Update/UpdateDialog.ui
        UserInterface/Dialog/Update/DownloadUpdateDialog.cpp
        UserInterface/Dialog/Update/DownloadUpdateDialog.ui
        UserInterface/Dialog/Update/InstallUpdateDialog.cpp
        UserInterface/Dialog/Update/InstallUpdateDialog.ui
    )
endif(UPDATER)

if (NETPLAY)
    list(APPEND RMG_SOURCES
        UserInterface/KailleraSessionManager.cpp
        UserInterface/KailleraUIBridge.cpp
        UserInterface/MainWindowStreamViewer.cpp
        UserInterface/StreamViewer/StreamViewerProtocol.cpp
        UserInterface/StreamViewer/StreamViewerHost.cpp
        UserInterface/StreamViewer/StreamViewerClient.cpp
        UserInterface/Dialog/Kaillera/KailleraNetplayDialog.cpp
        UserInterface/Dialog/Kaillera/KailleraPlaybackDialog.cpp
        UserInterface/Dialog/Kaillera/PlaybackTimeline.cpp
        UserInterface/Dialog/Kaillera/KailleraServerBrowserDialog.cpp
        UserInterface/Dialog/Kaillera/KailleraOptionsDialog.cpp
        UserInterface/Dialog/Kaillera/KailleraP2PDialog.cpp
        UserInterface/Dialog/Kaillera/KailleraWaitingGamesDialog.cpp
        UserInterface/Dialog/Lobby/LobbyClient.cpp
        UserInterface/Dialog/Lobby/CustomContent.cpp
        UserInterface/Dialog/Lobby/CustomContentDialog.cpp
        UserInterface/Dialog/Lobby/LobbyLastMile.cpp
        UserInterface/Dialog/Lobby/LobbyPingMemory.cpp
        UserInterface/Dialog/Lobby/LobbyBrowsePanels.cpp
        UserInterface/Dialog/Lobby/LobbyPanelLayout.cpp
        UserInterface/Dialog/Lobby/LobbyRoomWindow.cpp
        UserInterface/Dialog/Lobby/LobbyWatchTracker.cpp
        UserInterface/Dialog/Lobby/LobbySocialWidgets.cpp
        UserInterface/Dialog/Lobby/LobbyChallengeTray.cpp
        UserInterface/Dialog/Lobby/LobbyPrivateChats.cpp
        UserInterface/Dialog/Lobby/LobbySocialDialogs.cpp
        UserInterface/Dialog/Lobby/LobbyConnectDialog.cpp
        UserInterface/Dialog/Lobby/CreateRoomDialog.cpp
        UserInterface/Dialog/Lobby/RollbackLobbyDialog.cpp
        UserInterface/Dialog/Lobby/RollbackLobbySocial.cpp
        UserInterface/Dialog/Lobby/RollbackLobbyIdle.cpp
        UserInterface/Dialog/Lobby/LagStats.cpp
        UserInterface/Dialog/Lobby/LagStatsDialog.cpp
        UserInterface/Dialog/Lobby/NetplaySaveDialogs.cpp
        UserInterface/Dialog/Lobby/GameSettingsDialog.cpp
        UserInterface/Dialog/Lobby/StageListDialog.cpp
        UserInterface/Dialog/Netplay/NetplayCommon.cpp
        UserInterface/Dialog/Netplay/CreateNetplaySessionDialog.cpp
        UserInterface/Dialog/Netplay/CreateNetplaySessionDialog.ui
        UserInterface/Dialog/Netplay/NetplaySessionBrowserDialog.cpp
        UserInterface/Dialog/Netplay/NetplaySessionBrowserDialog.ui
        UserInterface/Dialog/Netplay/NetplaySessionDialog.cpp
        UserInterface/Dialog/Netplay/NetplaySessionDialog.ui
        UserInterface/Dialog/Netplay/NetplaySessionPasswordDialog.cpp
        UserInterface/Dialog/Netplay/NetplaySessionPasswordDialog.ui
        UserInterface/Widget/Netplay/NetplaySessionBrowserWidget.cpp
        UserInterface/Widget/Netplay/NetplaySessionBrowserLoadingWidget.cpp
        UserInterface/Widget/Netplay/NetplaySessionBrowserEmptyWidget.cpp
        UserInterface/Widget/Netplay/NetplaySessionBrowserEmptyWidget.ui
        UserInterface/Widget/Netplay/CreateNetplaySessionWidget.cpp
        UserInterface/Widget/Netplay/CreateNetplaySessionEmptyWidget.cpp
        UserInterface/Widget/Netplay/CreateNetplaySessionEmptyWidget.ui
        Utilities/KailleraExport/ChatOverlay.cpp
        Utilities/KailleraExport/KrecParser.cpp
        Utilities/KailleraExport/KrecMp4Export.cpp
        Utilities/KailleraExport/EmulatorProxy.cpp
        Utilities/KailleraExport/PifReplay.cpp
        Utilities/KailleraExport/FrameCapture.cpp
        Utilities/KailleraExport/FfmpegEncoder.cpp
        Utilities/KailleraExport/VidExtProxy.cpp
    )
endif(NETPLAY)

set_source_files_properties(${IMGUI_SOURCES} PROPERTIES GENERATED TRUE)
list(APPEND RMG_SOURCES ${IMGUI_SOURCES})

if (CMAKE_BUILD_TYPE MATCHES Release)
    add_executable(RMG WIN32 ${RMG_SOURCES})
else()
    add_executable(RMG ${RMG_SOURCES})
endif()

set_target_properties(RMG PROPERTIES OUTPUT_NAME "RMG-K")

target_link_libraries(RMG 
    RMG-Core
    imgui
)

# needed for dynamically linked RMG-Core
if (PORTABLE_INSTALL)
    if (APPLE)
        set_target_properties(RMG PROPERTIES
            INSTALL_RPATH "@executable_path"
        )
    else(APPLE)
        set_target_properties(RMG PROPERTIES
            INSTALL_RPATH "$ORIGIN"
        )
    endif(APPLE)
endif(PORTABLE_INSTALL)

target_include_directories(RMG PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../
    ${CMAKE_CURRENT_SOURCE_DIR}/../RMG-Input
    ${IMGUI_DIR}
    ${HIDAPI_INCLUDE_DIRS}
    ${LIBUSB1_INCLUDE_DIRS}
)

if (APPLE)
    # Homebrew libraries aren't in the default linker search path
    target_link_libraries(RMG Qt6::Gui Qt6::Widgets Qt6::Svg ${HIDAPI_LINK_LIBRARIES} ${LIBUSB1_LINK_LIBRARIES} SDL3::SDL3)
else(APPLE)
    target_link_libraries(RMG Qt6::Gui Qt6::Widgets Qt6::Svg ${HIDAPI_LIBRARIES} ${LIBUSB1_LIBRARIES} SDL3::SDL3)
endif(APPLE)

# Qt only declares QVulkanInstance (VidExt.cpp) when <vulkan/vulkan.h>
# is available while compiling RMG, so add its directory when it isn't
# in a default include path (i.e Homebrew's vulkan-headers on macOS)
if (APPLE)
    find_path(VULKAN_HEADERS_INCLUDE_DIR vulkan/vulkan.h
        PATHS /opt/homebrew/include /usr/local/include
    )
    if (VULKAN_HEADERS_INCLUDE_DIR)
        target_include_directories(RMG PRIVATE ${VULKAN_HEADERS_INCLUDE_DIR})
    else()
        message(FATAL_ERROR "vulkan/vulkan.h not found, install it with: brew install vulkan-headers")
    endif()
endif(APPLE)

set(RMG_TRANSLATION_TS
    ${CMAKE_CURRENT_SOURCE_DIR}/Translations/rmg_ja_JP.ts
)
qt_add_lupdate(RMG
    TS_FILES ${RMG_TRANSLATION_TS}
    SOURCES ${RMG_SOURCES} Utilities/Translation.hpp
)
if (WIN32 AND CMAKE_GENERATOR STREQUAL "MSYS Makefiles")
    # Qt's Windows tool wrapper is a batch file in the build directory.  The
    # MSYS Makefiles generator does not quote that wrapper when the build path
    # contains spaces, so invoke lrelease directly instead.
    set(RMG_TRANSLATION_QM_FILES)
    foreach(RMG_TRANSLATION_TS_FILE IN LISTS RMG_TRANSLATION_TS)
        get_filename_component(RMG_TRANSLATION_NAME
            "${RMG_TRANSLATION_TS_FILE}" NAME_WE)
        set(RMG_TRANSLATION_QM_FILE
            "${CMAKE_CURRENT_BINARY_DIR}/${RMG_TRANSLATION_NAME}.qm")
        add_custom_command(
            OUTPUT "${RMG_TRANSLATION_QM_FILE}"
            COMMAND Qt6::lrelease "${RMG_TRANSLATION_TS_FILE}"
                -qm "${RMG_TRANSLATION_QM_FILE}"
            DEPENDS Qt6::lrelease "${RMG_TRANSLATION_TS_FILE}"
            VERBATIM
        )
        list(APPEND RMG_TRANSLATION_QM_FILES "${RMG_TRANSLATION_QM_FILE}")
    endforeach()
    add_custom_target(RMG_lrelease DEPENDS ${RMG_TRANSLATION_QM_FILES})
    add_dependencies(RMG RMG_lrelease)
else()
    qt_add_lrelease(RMG
        TS_FILES ${RMG_TRANSLATION_TS}
        QM_FILES_OUTPUT_VARIABLE RMG_TRANSLATION_QM_FILES
    )
endif()
add_custom_command(TARGET RMG POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:RMG>/Data/Translations"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RMG_TRANSLATION_QM_FILES}
        "$<TARGET_FILE_DIR:RMG>/Data/Translations"
    VERBATIM
)
install(FILES ${RMG_TRANSLATION_QM_FILES}
    DESTINATION ${DATA_INSTALL_PATH}/Translations
)

if (WIN32)
    target_link_libraries(RMG opengl32 gdi32 user32 dwrite)
endif(WIN32)

if (APPLE)
    # IOKit keeps the display awake during emulation, CoreText finds
    # installed fonts for the OSD, OpenGL (CGL) swaps buffers off the main thread
    target_link_libraries(RMG "-framework IOKit" "-framework CoreFoundation"
        "-framework CoreText" "-framework OpenGL")
elseif (NOT WIN32)
    find_package(Fontconfig REQUIRED)
    target_link_libraries(RMG Qt6::DBus Fontconfig::Fontconfig)
endif()

if (UPDATER)
    target_link_libraries(RMG Qt6::Network)
endif(UPDATER)

if (KCA_DRAG_DROP)
    target_link_libraries(RMG KF6::CoreAddons)
endif(KCA_DRAG_DROP)

if (NETPLAY)
    target_link_libraries(RMG Qt6::WebSockets Qt6::Network Qt6::Concurrent)
    if (WIN32)
        # ws2_32: LobbyClient calls WSAIoctl directly on the anchor socket.
        target_link_libraries(RMG OpenGL::GL ws2_32)
        target_include_directories(RMG PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../n02
        )
    endif(WIN32)
endif(NETPLAY)

if (SCRIPTING)
    target_link_libraries(RMG RMG-Scripting quickjs RMG-Core)
    target_include_directories(RMG PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../RMG-Scripting
    )
    add_definitions(-DSCRIPTING_ENABLED)
endif(SCRIPTING)
