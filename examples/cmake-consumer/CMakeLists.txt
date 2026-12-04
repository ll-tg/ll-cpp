cmake_minimum_required(VERSION 3.16)
project(llcpp_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Install ll-cpp first; CMake's config package supplies its transitive
# Threads/OpenSSL requirements. OpenSSL is also used directly by this app.
find_package(lazygram CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)

add_executable(llcpp-consumer main.cpp)
target_link_libraries(llcpp-consumer PRIVATE llcpp::llcpp OpenSSL::Crypto)
