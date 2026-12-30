cmake_minimum_required(VERSION 3.20)
project(screen_probe LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_C_STANDARD 11)
add_compile_options(-Os -ffunction-sections -fdata-sections
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti> $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>)
add_compile_definitions(LV_CONF_INCLUDE_SIMPLE LV_LVGL_H_INCLUDE_SIMPLE)
include_directories("${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")

file(GLOB_RECURSE lv_sources "${DEPS}/lvgl/src/*.c")
if(FASTBEE_DESKTOP)
    add_library(desktop STATIC ${lv_sources})
    target_include_directories(desktop BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../include/screen/lvgl" "${DEPS}/lvgl")
    target_compile_definitions(desktop PRIVATE LV_KCONFIG_IGNORE)
    return()
endif()

add_library(lvgl STATIC ${lv_sources})
target_include_directories(lvgl PUBLIC "${DEPS}/lvgl")
set(CONFIG_ESP_BROOKESIA_CONF_ENABLE_GUI ON)
set(CONFIG_ESP_BROOKESIA_CONF_ENABLE_SYSTEMS ON)
set(CONFIG_ESP_BROOKESIA_CONF_SYSTEMS_ENABLE_PHONE ON)
add_compile_definitions(ESP_BROOKESIA_CONF_FILE_SKIP)
# The SDK-only thread wrapper requires esp_pthread.h even outside IDF.
# The single-threaded Phone launcher only links the library's log and memory code.
file(READ "${DEPS}/esp-lib-utils/src/esp_lib_utils.h" umbrella)
string(REPLACE "#include \"thread/esp_utils_thread.hpp\"" "" umbrella "${umbrella}")
file(CONFIGURE OUTPUT esp_lib_utils.h CONTENT "@umbrella@" @ONLY)
file(GLOB_RECURSE utils_sources "${DEPS}/esp-lib-utils/src/log/*.cpp" "${DEPS}/esp-lib-utils/src/memory/*.c")
add_library(esp-lib-utils STATIC ${utils_sources})
target_include_directories(esp-lib-utils PUBLIC "${DEPS}/esp-lib-utils/src")
target_compile_definitions(esp-lib-utils PUBLIC ESP_UTILS_KCONFIG_IGNORE)
add_subdirectory("${DEPS}/esp-brookesia" phone)

if(MINGW)
    # The MinGW 16 libstdc++ import library lacks the out-of-line string move
    # constructor emitted by -Os. Inline it only on this host toolchain.
    target_compile_options(esp-brookesia PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2>)
endif()

foreach(profile s3 p4)
    foreach(engine lvgl phone slim)
        set(probe ${profile}-${engine})
        add_executable(${probe} probe.cpp)
        target_compile_definitions(${probe} PRIVATE
            PROBE_P4=$<STREQUAL:${profile},p4> PROBE_PHONE=$<NOT:$<STREQUAL:${engine},lvgl>>
            PROBE_SLIM=$<STREQUAL:${engine},slim>)
        if(NOT engine STREQUAL "lvgl")
            target_link_libraries(${probe} PRIVATE esp-brookesia)
        else()
            target_link_libraries(${probe} PRIVATE lvgl)
        endif()
        if(CMAKE_CROSSCOMPILING)
            # Relocatable reachability comparison. No fabricated board or OS stubs.
            target_link_options(${probe} PRIVATE -nostdlib -Wl,-r,--gc-sections,-u,main)
        else()
            target_compile_definitions(${probe} PRIVATE PROBE_HOST=1)
            if(MINGW)
                target_link_options(${probe} PRIVATE -static)
            endif()
        endif()
    endforeach()
endforeach()
