cmake_minimum_required(VERSION 3.20)

project(SACoopLinuxLauncher VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(sa-coop-launcher main.cpp)

target_link_libraries(sa-coop-launcher PRIVATE Qt6::Widgets)
