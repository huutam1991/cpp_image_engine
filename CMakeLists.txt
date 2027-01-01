cmake_minimum_required(VERSION 3.21)
project(image_generation_cpp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs video videoio)
find_package(spdlog REQUIRED)

set(SD_ROOT "${PROJECT_SOURCE_DIR}/third_party/install")
find_path(SD_INCLUDE_DIR stable-diffusion.h HINTS "${SD_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
find_library(SD_LIBRARY NAMES stable-diffusion HINTS "${SD_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)

# Header-only web server dependencies installed by install_library.sh.
find_path(HTTPLIB_INCLUDE_DIR NAMES httplib.h HINTS "${SD_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
find_path(NLOHMANN_JSON_INCLUDE_DIR NAMES nlohmann/json.hpp HINTS "${SD_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

file(GLOB_RECURSE SRC_FILES CONFIGURE_DEPENDS
    core/*.cpp core/*.c
    server_app/*.cpp server_app/*.c
    image_app/*.cpp image_app/*.c
)
if(EXISTS "${PROJECT_SOURCE_DIR}/main.cpp")
    list(APPEND SRC_FILES "${PROJECT_SOURCE_DIR}/main.cpp")
endif()

if(NOT SRC_FILES)
    message(FATAL_ERROR "Add your C++ sources (e.g. image_app/main.cpp) first.")
endif()

add_executable(${PROJECT_NAME} ${SRC_FILES})
target_include_directories(${PROJECT_NAME} PRIVATE
    core
    server_app
    image_app
    "${SD_INCLUDE_DIR}"
    "${HTTPLIB_INCLUDE_DIR}"
    "${NLOHMANN_JSON_INCLUDE_DIR}"
    ${OpenCV_INCLUDE_DIRS}
)
target_link_libraries(${PROJECT_NAME} PRIVATE
    "${SD_LIBRARY}"
    ${OpenCV_LIBS}
    spdlog::spdlog
    Threads::Threads
)
target_compile_options(${PROJECT_NAME} PRIVATE
    "$<$<CONFIG:Release>:-O3;-g;-march=native;-mtune=native>"
)
