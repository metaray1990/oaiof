cmake_minimum_required(VERSION 3.20)
if(NOT DEFINED INPUT_HTML OR NOT DEFINED OUTPUT_HPP)
    message(FATAL_ERROR "INPUT_HTML and OUTPUT_HPP must be specified")
endif()

file(READ "${INPUT_HTML}" HTML_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTE_LIST "${HTML_HEX}")

get_filename_component(OUT_DIR "${OUTPUT_HPP}" DIRECTORY)
file(MAKE_DIRECTORY "${OUT_DIR}")

file(WRITE "${OUTPUT_HPP}"
"#pragma once\n\nnamespace oaiof {\n\ninline constexpr unsigned char kEmbeddedUiHtmlBytes[] = {\n${BYTE_LIST}0x00\n};\n\ninline const char* embedded_ui_html_cstr() {\n    return reinterpret_cast<const char*>(kEmbeddedUiHtmlBytes);\n}\n\n} // namespace oaiof\n")
