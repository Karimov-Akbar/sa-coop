cmake_minimum_required(VERSION 3.20)

project(SACoopLinuxLauncher VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(sa-coop-launcher main.cpp)

target_link_libraries(sa-coop-launcher PRIVATE Qt6::Widgets)

include(GNUInstallDirs)

file(
    RELATIVE_PATH SA_COOP_TOOLS_RELATIVE
    "${CMAKE_INSTALL_FULL_BINDIR}"
    "${CMAKE_INSTALL_FULL_DATADIR}/sa-coop-linux"
)

target_compile_definitions(
    sa-coop-launcher PRIVATE
    SA_COOP_TOOLS_RELATIVE="${SA_COOP_TOOLS_RELATIVE}"
)

install(
    TARGETS sa-coop-launcher
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

install(
    PROGRAMS
        ../run.sh
        ../install.py
        ../verify.py
        ../update.py
        ../uninstall.py
        ../doctor.py
    DESTINATION "${CMAKE_INSTALL_DATADIR}/sa-coop-linux"
)

install(
    FILES sa-coop-launcher.desktop
    DESTINATION "${CMAKE_INSTALL_DATADIR}/applications"
)
