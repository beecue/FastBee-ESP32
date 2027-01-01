cmake_minimum_required(VERSION 3.15)
project(jc_gb28181 LANGUAGES CXX)

add_library(jc_gb28181 SHARED endpoint.cpp endpoint.h java_udp.h)
target_compile_features(jc_gb28181 PRIVATE cxx_std_17)
target_include_directories(jc_gb28181 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
set_target_properties(jc_gb28181 PROPERTIES CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)

if(WIN32)
    set_target_properties(jc_gb28181 PROPERTIES PREFIX "")
    target_link_libraries(jc_gb28181 PRIVATE bcrypt ws2_32)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_package(Iconv REQUIRED)
    find_package(Threads REQUIRED)
    target_link_libraries(jc_gb28181 PRIVATE OpenSSL::Crypto Threads::Threads Iconv::Iconv)
endif()
