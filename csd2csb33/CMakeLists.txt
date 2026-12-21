cmake_minimum_required(VERSION 3.16)
project(csd2csb33 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Bundled cocos2d-x subset (tinyxml2 + flatbuffers runtime). The 3.3 schema
# header lives locally in schema33/ so it does not depend on any engine checkout.
set(_BUNDLED "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cocos2d-x")
set(COCOS2DX_ROOT "${_BUNDLED}" CACHE PATH "cocos2d-x root for tinyxml2/flatbuffers")

add_library(csd2csb33_lib STATIC
    src/XmlUtils.cpp
    src/SerializeContext.cpp
    src/TimelineSerializer.cpp
    src/CsdSerializer.cpp
    src/CsdJsonSerializer.cpp
    src/CsdLinter.cpp
    src/BatchRunner.cpp
    src/readers/BaseReaders.cpp
    src/readers/NodeReaders.cpp
    src/readers/BasicWidgetReaders.cpp
    src/readers/TextWidgetReaders.cpp
    src/readers/ContainerReaders.cpp
    "${COCOS2DX_ROOT}/external/tinyxml2/tinyxml2.cpp"
)

target_include_directories(csd2csb33_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/bridge"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/schema33"
    "${COCOS2DX_ROOT}/cocos"
    "${COCOS2DX_ROOT}/external"
    "${COCOS2DX_ROOT}/external/tinyxml2"
)

# Drop-in alias: the GUI links `csd2csb_lib` and includes `csd2csb/*.h`.
# When this subdirectory is chosen as the backend, `csd2csb_lib` resolves to
# the 3.3 serializer and the bridge/ headers satisfy those includes. Only one
# backend subdirectory is added at a time, so the alias never collides.
add_library(csd2csb_lib ALIAS csd2csb33_lib)

if(MSVC)
    target_compile_options(csd2csb33_lib PRIVATE /W3 /permissive-)
    target_compile_definitions(csd2csb33_lib PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(csd2csb33 src/main.cpp)
target_link_libraries(csd2csb33 PRIVATE csd2csb33_lib)
if(MSVC)
    target_compile_options(csd2csb33 PRIVATE /W3 /permissive-)
    target_compile_definitions(csd2csb33 PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()
