cmake_minimum_required(VERSION 3.20)
project(oaiof_android LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(OAIOF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.." ABSOLUTE)
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")

execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DINPUT_HTML=${OAIOF_ROOT}/ui_web/index.html"
        "-DOUTPUT_HPP=${GEN_DIR}/oaiof_ui_html.hpp"
        -P "${OAIOF_ROOT}/cmake/embed_ui.cmake"
    RESULT_VARIABLE EMBED_RC
)
if(NOT EMBED_RC EQUAL 0)
    message(FATAL_ERROR "Failed to embed ui_web/index.html")
endif()

add_library(oaiof_android SHARED
    oaiof_jni.cpp
    "${OAIOF_ROOT}/src/core/document_model.cpp"
    "${OAIOF_ROOT}/src/core/oaiof_c_api.cpp"
    "${OAIOF_ROOT}/src/io/zip_io.cpp"
    "${OAIOF_ROOT}/src/io/converter.cpp"
    "${OAIOF_ROOT}/src/io/media.cpp"
)

target_include_directories(oaiof_android PRIVATE
    "${OAIOF_ROOT}/src"
    "${OAIOF_ROOT}/include"
    "${GEN_DIR}"
)

target_link_libraries(oaiof_android PRIVATE log android)

if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(OAIOF_ARCH arm64)
elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
    set(OAIOF_ARCH arm)
else()
    set(OAIOF_ARCH x64)
endif()
target_sources(oaiof_android PRIVATE
    "${OAIOF_ROOT}/src/io/document_io.cpp"
    "${OAIOF_ROOT}/src/io/office_formats.cpp"
    "${OAIOF_ROOT}/src/io/pdf_font.cpp"
    "${OAIOF_ROOT}/src/io/pdf.cpp")
include("${OAIOF_ROOT}/cmake/pdfium.cmake")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OAIOF_ROOT}/ui_web/index.html")

# Android ships third-party notices as resources beside the shared libraries.
if(TARGET oaiof_pdfium AND ANDROID_ABI STREQUAL "arm64-v8a")
    file(COPY "${CMAKE_BINARY_DIR}/pdfium-notices"
         DESTINATION "${CMAKE_CURRENT_SOURCE_DIR}/../../../build/generated/oaiof-notices")
endif()
if(ANDROID_ABI STREQUAL "arm64-v8a")
    foreach(file OaiofSans.ttf OFL.txt)
        configure_file("${OAIOF_ROOT}/assets/fonts/${file}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../build/generated/oaiof-notices/${file}" COPYONLY)
    endforeach()
endif()
