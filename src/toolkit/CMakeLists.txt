# The tool layer: ToolHost runs the tools the app offers (search, clipboard,
# screenshots, settings, a plugin's own), and what a caller may see
# (Visibility) and how work goes aside (Aside). The MCP server and the plugin
# host both use it; neither belongs here.
qt_add_library(wstoolhost STATIC
    ToolHost.cpp ToolHost.h
    Aside.cpp Aside.h
    Visibility.cpp Visibility.h
    IsoTime.cpp IsoTime.h
)
target_include_directories(wstoolhost PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(wstoolhost PUBLIC wscore wspipe PRIVATE user32 advapi32) # user32: GetLastInputInfo; advapi32: tokens
