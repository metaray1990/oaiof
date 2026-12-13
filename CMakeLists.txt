cmake_minimum_required(VERSION 3.20)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(oaiof VERSION 0.3.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Embed ui_web/index.html into generated/oaiof_ui_html.hpp
set(OAIOF_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(OAIOF_UI_HPP "${OAIOF_GEN_DIR}/oaiof_ui_html.hpp")
add_custom_command(
    OUTPUT "${OAIOF_UI_HPP}"
    COMMAND "${CMAKE_COMMAND}"
        "-DINPUT_HTML=${CMAKE_CURRENT_SOURCE_DIR}/ui_web/index.html"
        "-DOUTPUT_HPP=${OAIOF_UI_HPP}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_ui.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui_web/index.html" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_ui.cmake"
    COMMENT "Embedding ui_web/index.html into C++ header"
)
add_custom_target(oaiof_embed_ui DEPENDS "${OAIOF_UI_HPP}")

# Cross-platform core engine (zero OS UI dependencies)
add_library(oaiof_core STATIC
    src/core/document_model.cpp
    src/core/oaiof_c_api.cpp
    src/io/zip_io.cpp
    src/io/converter.cpp
    src/io/media.cpp
    src/io/office_formats.cpp
    src/io/document_io.cpp
    src/io/pdf.cpp
    src/io/pdf_font.cpp
    src/io/pdf_font_data.cpp
    src/mcp/json_lite.cpp
    src/mcp/mcp_server.cpp
)
target_include_directories(oaiof_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
if(MSVC)
    target_compile_options(oaiof_core PUBLIC /utf-8 /W3 /EHsc)
    target_compile_definitions(oaiof_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(oaiof_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(CMAKE_VS_PLATFORM_NAME MATCHES "^[Aa][Rr][Mm]64$" OR
   (NOT CMAKE_VS_PLATFORM_NAME AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64)$"))
    set(OAIOF_ARCH arm64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(OAIOF_ARCH x64)
else()
    set(OAIOF_ARCH x86)
endif()
include(cmake/pdfium.cmake)

# Keep PDF export self-contained, including in a headless or PDFium-free build.
set(OAIOF_FONT_FILE "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/OaiofSans.ttf")
if(WIN32)
    file(MAKE_DIRECTORY "${OAIOF_GEN_DIR}")
    configure_file(cmake/pdf_font.rc.in "${OAIOF_GEN_DIR}/pdf_font.rc" @ONLY)
    target_sources(oaiof_core INTERFACE "${OAIOF_GEN_DIR}/pdf_font.rc")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OAIOF_FONT_FILE}")
    file(SIZE "${OAIOF_FONT_FILE}" OAIOF_FONT_SIZE)
    set_source_files_properties(src/io/pdf_font_data.cpp PROPERTIES
        COMPILE_DEFINITIONS "OAIOF_FONT_FILE=\"${OAIOF_FONT_FILE}\";OAIOF_FONT_SIZE=${OAIOF_FONT_SIZE}"
        OBJECT_DEPENDS "${OAIOF_FONT_FILE}")
endif()

# ---------------------------------------------------------------------------
# Windows 11 Target (WebView2 + Win32 RichEdit fallback)
# ---------------------------------------------------------------------------
if(WIN32)
    add_library(oaiof_win_fallback STATIC
        src/ui/richedit_bridge.cpp
        src/ui/dialogs.cpp
        src/ui/main_window.cpp
    )
    target_link_libraries(oaiof_win_fallback PUBLIC
        oaiof_core
        user32
        gdi32
        comctl32
        comdlg32
        shell32
        winspool
        ole32
        uuid
        uxtheme
    )

    # Locate or auto-download Microsoft.Web.WebView2 NuGet SDK
    set(WV2_ROOT "${CMAKE_BINARY_DIR}/_deps/webview2")
    if(NOT EXISTS "${WV2_ROOT}/build/native/include/WebView2.h")
        file(MAKE_DIRECTORY "${WV2_ROOT}")
        message(STATUS "Downloading Microsoft.Web.WebView2 SDK...")
        file(DOWNLOAD
            "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40"
            "${WV2_ROOT}/webview2.zip"
            TIMEOUT 30
            STATUS WV2_DL_STATUS
        )
        list(GET WV2_DL_STATUS 0 WV2_DL_RC)
        if(WV2_DL_RC EQUAL 0)
            file(ARCHIVE_EXTRACT INPUT "${WV2_ROOT}/webview2.zip" DESTINATION "${WV2_ROOT}")
        else()
            message(WARNING "WebView2 NuGet download failed (${WV2_DL_STATUS}); building with Win32 RichEdit UI.")
        endif()
    endif()

    set(WV2_ARCH "${OAIOF_ARCH}")

    add_executable(oaiof WIN32
        platforms/windows/main_win.cpp
        platforms/windows/webview2_window.cpp
        res/oaiof.rc
        res/oaiof.manifest
    )
    add_dependencies(oaiof oaiof_embed_ui)
    target_include_directories(oaiof PRIVATE "${OAIOF_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/platforms/windows")
    target_link_libraries(oaiof PRIVATE oaiof_win_fallback)

    if(EXISTS "${WV2_ROOT}/build/native/include/WebView2.h" AND EXISTS "${WV2_ROOT}/build/native/${WV2_ARCH}/WebView2LoaderStatic.lib")
        message(STATUS "WebView2 SDK enabled (${WV2_ARCH})")
        target_compile_definitions(oaiof PRIVATE OAIOF_HAS_WEBVIEW2=1)
        target_include_directories(oaiof PRIVATE "${WV2_ROOT}/build/native/include")
        target_link_libraries(oaiof PRIVATE "${WV2_ROOT}/build/native/${WV2_ARCH}/WebView2LoaderStatic.lib" version shlwapi)
    endif()

    add_executable(oaiof-mcp
        src/mcp/main_mcp.cpp
        res/oaiof.rc
        res/oaiof.manifest
    )
    target_link_libraries(oaiof-mcp PRIVATE oaiof_core)

    enable_testing()
    add_executable(oaiof_tests
        tests/test_oaiof.cpp
        res/oaiof.manifest
    )
    target_link_libraries(oaiof_tests PRIVATE oaiof_win_fallback)
    add_test(NAME oaiof_unit_and_integration COMMAND oaiof_tests)

# ---------------------------------------------------------------------------
# Linux Ubuntu 22.04+ Target (GTK3 + WebKit2GTK)
# ---------------------------------------------------------------------------
elseif(UNIX AND NOT APPLE AND NOT ANDROID)
    add_executable(oaiof-mcp src/mcp/main_mcp.cpp)
    target_link_libraries(oaiof-mcp PRIVATE oaiof_core)

    enable_testing()
    add_executable(oaiof_tests tests/test_oaiof.cpp)
    target_link_libraries(oaiof_tests PRIVATE oaiof_core)
    add_test(NAME oaiof_unit_and_integration COMMAND oaiof_tests)

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(GTK3 QUIET gtk+-3.0)
        pkg_check_modules(WEBKIT2 QUIET webkit2gtk-4.1)
        if(NOT WEBKIT2_FOUND)
            pkg_check_modules(WEBKIT2 QUIET webkit2gtk-4.0)
        endif()
    endif()

    if(GTK3_FOUND AND WEBKIT2_FOUND)
        message(STATUS "Building Linux WebKit2GTK GUI target (oaiof)")
        add_executable(oaiof platforms/linux/main_linux.cpp)
        add_dependencies(oaiof oaiof_embed_ui)
        target_include_directories(oaiof PRIVATE "${OAIOF_GEN_DIR}" ${GTK3_INCLUDE_DIRS} ${WEBKIT2_INCLUDE_DIRS})
        target_link_libraries(oaiof PRIVATE oaiof_core ${GTK3_LIBRARIES} ${WEBKIT2_LIBRARIES})
        target_compile_options(oaiof PRIVATE ${GTK3_CFLAGS_OTHER} ${WEBKIT2_CFLAGS_OTHER})
    else()
        message(STATUS "gtk+-3.0 / webkit2gtk-4.1 not found; building oaiof_core and oaiof_tests only (CLI/headless ready).")
    endif()
endif()

foreach(test_name IN ITEMS word_roundtrip office_formats formats)
    if(TARGET oaiof_tests)
        add_executable(test_${test_name} tests/test_${test_name}.cpp)
        target_link_libraries(test_${test_name} PRIVATE oaiof_core)
        add_test(NAME ${test_name} COMMAND test_${test_name})
    endif()
endforeach()

if(TARGET oaiof_pdfium)
    if(TARGET test_formats)
        target_link_libraries(test_formats PRIVATE oaiof_pdfium)
    endif()
    if(WIN32)
        set(runtime_dir "${CMAKE_CURRENT_BINARY_DIR}")
        if(CMAKE_CONFIGURATION_TYPES)
            string(APPEND runtime_dir "/$<CONFIG>")
        endif()
        add_custom_target(oaiof_runtime
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${runtime_dir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:oaiof_pdfium>" "${runtime_dir}/pdfium.dll")
        add_dependencies(oaiof_core oaiof_runtime)
    elseif(UNIX)
        foreach(exe IN ITEMS oaiof oaiof-mcp)
            if(TARGET ${exe})
                set_property(TARGET ${exe} APPEND PROPERTY BUILD_RPATH "$ORIGIN/../lib/oaiof")
            endif()
        endforeach()
    endif()
endif()
