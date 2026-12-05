cmake_minimum_required(VERSION 3.16)
project(adip_finals LANGUAGES CXX)

find_package(OpenCV REQUIRED COMPONENTS core imgcodecs imgproc)

add_executable(adip-finals main.cpp)
target_compile_features(adip-finals PRIVATE cxx_std_17)
target_include_directories(adip-finals SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
target_link_libraries(adip-finals PRIVATE ${OpenCV_LIBS})

add_executable(level3-test level3_test.cpp)
target_compile_features(level3-test PRIVATE cxx_std_17)
target_include_directories(level3-test SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
target_link_libraries(level3-test PRIVATE ${OpenCV_LIBS})

if(MINGW)
    target_link_options(adip-finals PRIVATE -municode)
endif()

if(MSVC)
    target_compile_options(adip-finals PRIVATE /utf-8 /W4)
else()
    target_compile_options(adip-finals PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    add_executable(open-fusion-web WIN32 web/launcher.cpp)
    target_compile_features(open-fusion-web PRIVATE cxx_std_17)
    target_link_libraries(open-fusion-web PRIVATE shell32 winhttp)
    add_dependencies(open-fusion-web adip-finals)
    set_target_properties(open-fusion-web PROPERTIES
        OUTPUT_NAME "Open-Fusion-Web"
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_SOURCE_DIR}>"
    )

    if(MSVC)
        target_compile_options(open-fusion-web PRIVATE /utf-8 /W4)
    else()
        target_compile_options(open-fusion-web PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(MINGW)
        target_link_options(open-fusion-web PRIVATE -municode -static)
    endif()
endif()
