cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()
project(js8decode VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(Boost REQUIRED)

pkg_check_modules(FFTW3F REQUIRED IMPORTED_TARGET fftw3f)
pkg_check_modules(PULSE_SIMPLE REQUIRED IMPORTED_TARGET libpulse-simple)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)

add_executable(js8decode
    src/main.cpp
    src/AudioInput.cpp
    src/DecoderSession.cpp
    src/Formatter.cpp
    src/js8/JS8.cpp
    src/js8/JS8Submode.cpp
    src/js8/decodedtext.cpp
    src/js8/varicode.cpp
    src/js8/jsc.cpp
    src/js8/jsc_list.cpp
    src/js8/jsc_map.cpp
)

target_include_directories(js8decode PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/js8
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor
    ${Boost_INCLUDE_DIRS}
)

target_link_libraries(js8decode PRIVATE
    Qt6::Core
    PkgConfig::FFTW3F
    PkgConfig::PULSE_SIMPLE
    PkgConfig::PULSE
    Threads::Threads
)

target_compile_options(js8decode PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-sign-compare
)

install(TARGETS js8decode RUNTIME DESTINATION bin)
