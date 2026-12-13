cmake_minimum_required(VERSION 3.20)
project(pulsemed_qnx8 C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(pulsemed_core STATIC src/pulsemed_core.c)
target_include_directories(pulsemed_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(pulsemed_core PRIVATE -Wall -Wextra -Werror -Wpedantic -Wconversion)

add_executable(test_safety_kernel tests/test_safety_kernel.c)
target_link_libraries(test_safety_kernel PRIVATE pulsemed_core)
target_compile_options(test_safety_kernel PRIVATE -Wall -Wextra -Werror)

option(PM_ENABLE_HEAP_WRAP "Trap dynamic heap calls with linker --wrap on Linux" OFF)
if(PM_ENABLE_HEAP_WRAP AND UNIX AND NOT APPLE AND NOT QNX)
    target_compile_definitions(test_safety_kernel PRIVATE PM_WRAP_HEAP=1)
    target_link_options(test_safety_kernel PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)
endif()

add_executable(bench_and_trace src/bench_and_trace.c)
target_link_libraries(bench_and_trace PRIVATE pulsemed_core)
target_compile_options(bench_and_trace PRIVATE -Wall -Wextra -Werror)

if(QNX)
    add_executable(pulsemed_resmgr src/qnx8/pulsemed_resmgr.c)
    target_link_libraries(pulsemed_resmgr PRIVATE pulsemed_core secpol)
    target_compile_options(pulsemed_resmgr PRIVATE -Wall -Wextra -Werror)
endif()

enable_testing()
add_test(NAME safety_kernel_iec62304_suite COMMAND test_safety_kernel)
