cmake_minimum_required(VERSION 3.13)

project(codecrafters-http-server)

file(GLOB_RECURSE C_SOURCES CONFIGURE_DEPENDS src/*.c)

set(CMAKE_C_STANDARD 23) # Enable the C23 standard

add_executable(http-server ${C_SOURCES})

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
target_link_libraries(http-server PRIVATE ZLIB::ZLIB Threads::Threads)
