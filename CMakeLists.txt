cmake_minimum_required(VERSION 3.16)
project(beast_ssl_example LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Boost 1.75 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_library(sse_client STATIC
    sse_parser.cpp
    sse_client.cpp
)
target_link_libraries(sse_client PUBLIC
    Boost::headers
    OpenSSL::SSL
    OpenSSL::Crypto
    Threads::Threads
)

add_executable(beastsse main.cpp)
target_link_libraries(beastsse PRIVATE sse_client)
