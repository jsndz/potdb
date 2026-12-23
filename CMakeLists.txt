cmake_minimum_required(VERSION 3.18)
project(potdb C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(POTDB_ENGINE_SRCS
    src/core/crc32.c
    src/core/codec.c
    src/index/index.c
    src/index/spatial_index.c
    src/engine/writer.c
    src/engine/reader.c
    src/lifecycle/compact.c
    src/lifecycle/lifecycle.c
)

set(POTDB_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/index
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle
)

if(ANDROID)
    # Build JNI shared library for Android NDK (arm64-v8a, armeabi-v7a, x86_64)
    add_library(ptdb_jni SHARED
        ${POTDB_ENGINE_SRCS}
        bindings/android/ptdb_jni.c
    )
    target_include_directories(ptdb_jni PRIVATE ${POTDB_INCLUDE_DIRS})
    target_compile_definitions(ptdb_jni PRIVATE
        _GNU_SOURCE
        _FILE_OFFSET_BITS=64
    )
    target_compile_options(ptdb_jni PRIVATE -Wall -Wextra -O3)
    # Android 15+ (Google Play) 16 KB page-size alignment requirement
    target_link_options(ptdb_jni PRIVATE "-Wl,-z,max-page-size=16384")
else()
    # Host static library build
    add_library(ptdb STATIC ${POTDB_ENGINE_SRCS})
    target_include_directories(ptdb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include PRIVATE ${POTDB_INCLUDE_DIRS})
    target_compile_definitions(ptdb PRIVATE _GNU_SOURCE)
    target_compile_options(ptdb PRIVATE -Wall -Wextra)
endif()
