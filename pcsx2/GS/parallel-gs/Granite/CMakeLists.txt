# Granite as the libretro core carries it: the Vulkan backend
# (granite-vulkan, with its own Vulkan loader) and the utilities it uses
# (granite-util). Nothing else is vendored, so nothing else is configurable.
cmake_minimum_required(VERSION 3.6)
set(CMAKE_C_STANDARD 99)
project(Granite LANGUAGES C)

# Plain SSE2 on x86, as the rest of the core outside the ISA tiers: Granite
# uses no SSE3.
if (CMAKE_COMPILER_IS_GNUCC OR (${CMAKE_C_COMPILER_ID} MATCHES "Clang"))
    set(GRANITE_C_FLAGS -Wshadow -Wall -Wextra -Wno-comment -Wno-missing-field-initializers -Wno-empty-body)
    if (${CMAKE_C_COMPILER_ID} MATCHES "Clang")
        set(GRANITE_C_FLAGS ${GRANITE_C_FLAGS} -Wno-backslash-newline-escape)
    endif()
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fvisibility=hidden")
elseif (MSVC)
    set(GRANITE_C_FLAGS /D_CRT_SECURE_NO_WARNINGS /wd4267 /wd4244 /wd4309 /wd4005 /MP /fp:precise)
endif()

# Linked into a shared core.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

function(add_granite_internal_lib NAME)
    add_library(${NAME} STATIC ${ARGN})
    target_compile_options(${NAME} PRIVATE ${GRANITE_C_FLAGS})
endfunction()

add_subdirectory(util)
add_subdirectory(vulkan)
