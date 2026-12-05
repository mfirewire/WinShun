# Win顺 as an MCP server (Model Context Protocol): AI clients (Claude
# Desktop, Claude Code, Cursor, VS Code) start WinShunMcp.exe over stdio,
# which relays the JSON-RPC messages to the running WinShun over a named
# pipe, where the protocol and the tools live (McpServer, McpTools). The
# command line ws.exe (src/cli) talks on the same pipe.
#
# wsmcp: the server side, on top of the search engine (wscore).
qt_add_library(wsmcp STATIC
    Aside.cpp Aside.h
    IsoTime.cpp IsoTime.h
    McpServer.cpp McpServer.h
    McpTools.cpp McpTools.h
    PipeServer.cpp PipeServer.h
    Visibility.cpp Visibility.h
)
target_include_directories(wsmcp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}) # McpTools.h, for the plugin runner's tool layer
target_link_libraries(wsmcp PUBLIC wscore wspipe PRIVATE user32) # user32: GetLastInputInfo

# WinShunMcp.exe: the stdio relay the AI clients run (see relay/main.cpp).
# A console program, as MCP's stdio transport wants; runs as the invoker, not
# elevated like WinShun. Launch.cpp (is Win顺 running, starting it) is
# Qt-free: ws.exe builds it in again.
qt_add_executable(WinShunMcp relay/main.cpp Launch.cpp Launch.h ${PROJECT_SOURCE_DIR}/resources/WinShunMcp.rc)
set_target_properties(WinShunMcp PROPERTIES WIN32_EXECUTABLE OFF)
target_include_directories(WinShunMcp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}) # Launch.h, beside the relay
target_link_libraries(WinShunMcp PRIVATE wspipe)

install(TARGETS WinShunMcp RUNTIME DESTINATION .)
