cmake_minimum_required(VERSION 3.25)

if(NOT direct STREQUAL "Parity::Core" OR NOT interface STREQUAL "Parity::Core")
    message(FATAL_ERROR "State must link only Core, found '${direct}' and '${interface}'.")
endif()
