cmake_minimum_required(VERSION 3.20)
project(SocketServer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(socket_server
    src/server.cpp
    src/services/SocketServerService.cpp
)

target_include_directories(socket_server PRIVATE ${CMAKE_SOURCE_DIR}/include)

target_compile_options(socket_server PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror=return-type
)

add_executable(socket_client
    src/client.cpp
)

target_include_directories(socket_client PRIVATE ${CMAKE_SOURCE_DIR}/include)

target_compile_options(socket_client PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror=return-type
)

add_executable(server_interface
    src/server_interface.cpp
)

target_compile_options(server_interface PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror=return-type
)

install(TARGETS socket_server socket_client server_interface RUNTIME DESTINATION bin)
