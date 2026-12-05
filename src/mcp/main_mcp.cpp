#include <cstring>
#include <iostream>

#include "mcp/mcp_server.hpp"

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-v") == 0) {
            std::cout << "oaiof-mcp 0.2.0 (Native C++20 MCP Server)\n";
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::cout << "oaiof-mcp - Native C++20 Model Context Protocol (MCP) stdio server for Office documents\n"
                      << "Usage: oaiof-mcp [--version | --help]\n"
                      << "Speaks JSON-RPC 2.0 (MCP 2024-11-05) over stdin/stdout.\n";
            return 0;
        }
    }
    return oaiof::run_mcp_stdio_server();
}
