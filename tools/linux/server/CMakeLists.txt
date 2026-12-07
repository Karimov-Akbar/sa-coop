cmake_minimum_required(VERSION 3.20)

project(SACoopNativeServer LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "This build targets Linux")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

get_filename_component(
    ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
    ABSOLUTE
)

find_package(Threads REQUIRED)
find_package(OpenSSL 3.0 REQUIRED)
find_package(CURL REQUIRED)

set(ENET "${ROOT}/third_party/enet")

add_library(coop-enet STATIC
    "${ENET}/callbacks.c"
    "${ENET}/compress.c"
    "${ENET}/host.c"
    "${ENET}/list.c"
    "${ENET}/packet.c"
    "${ENET}/peer.c"
    "${ENET}/protocol.c"
    "${ENET}/unix.c"
)

target_include_directories(
    coop-enet PUBLIC "${ENET}/include"
)

target_compile_definitions(coop-enet PRIVATE
    HAS_FCNTL=1
    HAS_POLL=1
    HAS_GETADDRINFO=1
    HAS_GETNAMEINFO=1
    HAS_INET_PTON=1
    HAS_INET_NTOP=1
    HAS_MSGHDR_FLAGS=1
    HAS_SOCKLEN_T=1
    HAS_GETHOSTBYNAME_R=1
    HAS_GETHOSTBYADDR_R=1
)

add_executable(enet-smoke enet_smoke.cpp)

target_link_libraries(enet-smoke PRIVATE coop-enet)

enable_testing()

add_test(NAME enet-native-smoke COMMAND enet-smoke)

file(GLOB_RECURSE COMMON_SOURCES CONFIGURE_DEPENDS
    "${ROOT}/src/common/*.cpp"
)

file(GLOB_RECURSE SERVER_SOURCES CONFIGURE_DEPENDS
    "${ROOT}/src/server/*.cpp"
)

add_executable(coop-server
    ${COMMON_SOURCES}
    ${SERVER_SOURCES}
)

target_include_directories(coop-server PRIVATE
    "${ROOT}/src"
    "${ROOT}/src/server"
)

target_compile_definitions(coop-server PRIVATE
    COOP_SERVER
)

target_compile_options(coop-server PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-unused-function
    -Wno-missing-field-initializers
    -fno-strict-aliasing
)

target_link_libraries(coop-server PRIVATE
    coop-enet
    Threads::Threads
    CURL::libcurl
    OpenSSL::Crypto
)

add_executable(common-smoke
    common_smoke.cpp
    "${ROOT}/src/common/lib/util/Util.cpp"
    "${ROOT}/src/common/lib/log/Log.cpp"
)

target_include_directories(common-smoke PRIVATE
    "${ROOT}/src"
)

target_link_libraries(common-smoke PRIVATE
    Threads::Threads
)

add_test(
    NAME common-native-smoke
    COMMAND common-smoke
)
