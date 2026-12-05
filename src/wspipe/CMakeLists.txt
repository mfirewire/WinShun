# The message framing and the pipe's name and security, shared by Win顺, the
# plugin runner and the relay: Qt Core and Win32 only, so the small programs
# stay small and start fast. PipeClient.cpp is Qt-free: ws.exe and the plugin
# runner build it in again (see their CMakeLists).
qt_add_library(wspipe STATIC
    JsonRpc.cpp JsonRpc.h
    LineChannel.cpp LineChannel.h
    Pipe.cpp Pipe.h
    PipeClient.cpp PipeClient.h
)
target_include_directories(wspipe PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(wspipe PUBLIC Qt6::Core winshun_options PRIVATE advapi32)
