#pragma once

#include <optional>
#include <string>

#include "mcp/json_lite.hpp"

namespace oaiof {

class McpServer {
public:
    McpServer() = default;

    // Handle a single JSON-RPC 2.0 line; returns std::nullopt for notifications
    std::optional<std::string> handle_request_json(const std::string& raw_json);
    std::optional<Json> handle_request(const Json& req);

    // Expose tool list for inspection & testing
    Json list_tools_payload() const;
    Json call_tool(const std::string& name, const Json& arguments, bool& is_error);
};

// Run blocking JSON-RPC 2.0 stdio loop on stdin/stdout
int run_mcp_stdio_server();

} // namespace oaiof
