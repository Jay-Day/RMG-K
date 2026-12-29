#
# RMG-Input CMakeLists.txt
#
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# disable lib prefix
set(CMAKE_SHARED_LIBRARY_PREFIX "")

find_package(Qt6 COMPONENTS Gui Widgets Core Svg REQUIRED)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUSB1 REQUIRED libusb-1.0)

# some architectures need libatomic for std::atomic, only link
# to it when needed because it isn't always installed with GCC
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
#include <atomic>
#include <cstdint>
static std::atomic<bool> testFlag{false};
static std::atomic<std::uint8_t> testByte{0};
static std::atomic<std::int64_t> testTime{0};
int main()
{
    testByte.store(1);
    testTime.store(1);
    return testFlag.exchange(true) + testByte.load() + static_cast<int>(testTime.load());
}
" RMG_INPUT_GCA_ATOMICS_WITHOUT_LIBATOMIC)

set(RMG_INPUT_GCA_SOURCES
    Adapter.hpp
    GCInput.hpp
    UserInterface/MainDialog.cpp
    UserInterface/MainDialog.hpp
    UserInterface/MainDialog.ui
    main.cpp
)

add_library(RMG-Input-GCA SHARED ${RMG_INPUT_GCA_SOURCES})

target_link_libraries(RMG-Input RMG-Core)

target_include_directories(RMG-Input-GCA PRIVATE 
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../
    ${LIBUSB1_INCLUDE_DIRS}
)

if (APPLE)
    # Homebrew libraries aren't in the default linker search path
    set(RMG_INPUT_GCA_PKG_LIBS ${LIBUSB1_LINK_LIBRARIES})
else(APPLE)
    set(RMG_INPUT_GCA_PKG_LIBS ${LIBUSB1_LIBRARIES})
endif(APPLE)

target_link_libraries(RMG-Input-GCA 
    RMG-Core 
    ${RMG_INPUT_GCA_PKG_LIBS} 
    Qt6::Gui Qt6::Widgets Qt6::Svg 
)

if (NOT RMG_INPUT_GCA_ATOMICS_WITHOUT_LIBATOMIC)
    target_link_libraries(RMG-Input-GCA atomic)
endif()
