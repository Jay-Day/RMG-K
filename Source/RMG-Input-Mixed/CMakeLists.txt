#
# RMG-Input-Mixed CMakeLists.txt
#

# disable lib prefix
set(CMAKE_SHARED_LIBRARY_PREFIX "")

add_library(RMG-Input-Mixed SHARED main.cpp)

target_include_directories(RMG-Input-Mixed PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../
)

# RMG-Core's headers need C++17, which isn't every compiler's
# default (Apple's clang defaults to C++98)
target_compile_features(RMG-Input-Mixed PRIVATE cxx_std_17)

target_link_libraries(RMG-Input-Mixed RMG-Core)
