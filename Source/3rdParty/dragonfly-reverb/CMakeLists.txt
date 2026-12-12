#
# dragonfly-reverb CMakeLists.txt
#
add_library(dragonfly-reverb STATIC
    hall/DSP.cpp
    freeverb/allpass.cpp
    freeverb/biquad.cpp
    freeverb/comb.cpp
    freeverb/delay.cpp
    freeverb/delayline.cpp
    freeverb/earlyref.cpp
    freeverb/efilter.cpp
    freeverb/revbase.cpp
    freeverb/slot.cpp
    freeverb/utils.cpp
    freeverb/zrev.cpp
    freeverb/zrev2.cpp
)

# freeverb has dynamic exception specifications, which C++17 removed
set_target_properties(dragonfly-reverb PROPERTIES CXX_STANDARD 14 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(dragonfly-reverb PRIVATE LIBFV3_FLOAT)
target_compile_options(dragonfly-reverb PRIVATE -w)
target_include_directories(dragonfly-reverb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
