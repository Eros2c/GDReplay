cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if ("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS" OR IOS)
    set(CMAKE_OSX_ARCHITECTURES "arm64")
else()
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
endif()
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
endif()

project(GDReplay VERSION 1.2.0)

file(GLOB SOURCES src/*.cpp src/encoders/*.cpp)

# The iOS encoder is Objective-C++. It guards itself with #ifdef, so it is safe to
# compile on every Apple target (it is empty on macOS).
if (APPLE)
    enable_language(OBJCXX)
    file(GLOB MM_SOURCES src/encoders/*.mm)
    set_source_files_properties(${MM_SOURCES} PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    list(APPEND SOURCES ${MM_SOURCES})
endif()

add_library(${PROJECT_NAME} SHARED ${SOURCES})

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})

# Android hardware encoder (MediaCodec / MediaMuxer from the NDK)
if (ANDROID)
    target_link_libraries(${PROJECT_NAME} mediandk android)
endif()

# iOS hardware encoder (AVFoundation)
if (GEODE_TARGET_PLATFORM STREQUAL "iOS")
    target_link_libraries(${PROJECT_NAME}
        "-framework AVFoundation"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework Foundation"
    )
endif()
