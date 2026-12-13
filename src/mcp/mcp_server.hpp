#pragma once

#include <optional>
#include <filesystem>
#include <memory>
#include <string>

#include "mcp/json_lite.hpp"
#include "core/document_model.hpp"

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
private:
    // One snapshot per stdio connection. Writers always load fresh data.
    std::shared_ptr<const DocumentModel> read_snapshot(const std::string& path, std::string* error);
    std::shared_ptr<const DocumentModel> last_read_;
    std::filesystem::file_time_type last_write_{};
    uintmax_t last_bytes_ = 0;
};

// Run blocking JSON-RPC 2.0 stdio loop on stdin/stdout
int run_mcp_stdio_server();

} // namespace oaiof
