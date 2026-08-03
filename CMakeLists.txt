cmake_minimum_required(VERSION 3.20)
project(overlay-compositor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(overlay-compositor WIN32
  src/main.cpp
  src/capture.cpp
  src/renderer.cpp
)

configure_file(src/resource.rc.in ${CMAKE_BINARY_DIR}/resource.rc @ONLY)
target_sources(overlay-compositor PRIVATE ${CMAKE_BINARY_DIR}/resource.rc)

target_compile_definitions(overlay-compositor PRIVATE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
  _WIN32_WINNT=0x0A00
)

target_include_directories(overlay-compositor PRIVATE src)

target_link_libraries(overlay-compositor PRIVATE
  d3d11 dxgi d3dcompiler
  dcomp
  mfplat mf mfreadwrite mfuuid
)

add_custom_command(TARGET overlay-compositor POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy
    ${CMAKE_SOURCE_DIR}/src/shaders.hlsl
    $<TARGET_FILE_DIR:overlay-compositor>/shaders.hlsl
)

set(SIGNTOOL "" CACHE FILEPATH
  "Optional path to signtool.exe to timestamp-sign the binary after build")
if(SIGNTOOL)
  add_custom_command(TARGET overlay-compositor POST_BUILD
    COMMAND "${SIGNTOOL}" sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256
            $<TARGET_FILE:overlay-compositor>
    COMMENT "Signing binary with signtool"
  )
endif()
