cmake_minimum_required(VERSION 3.20)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(oaiof VERSION 0.2.0 LANGUAGES CXX)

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

    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(WV2_ARCH "x64")
    else()
        set(WV2_ARCH "x86")
    endif()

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
