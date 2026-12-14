cmake_minimum_required(VERSION 3.16)
project(GaussianSplat C CXX)
set(CMAKE_CXX_STANDARD 17)

find_package(OpenGL REQUIRED COMPONENTS EGL)
find_package(X11 REQUIRED)

add_library(glad STATIC glad/src/glad.c)
target_include_directories(glad PUBLIC glad/include)

add_executable(splat src/main.cpp)
target_include_directories(splat PRIVATE src)
target_link_libraries(splat glad OpenGL::EGL X11::X11 ${CMAKE_DL_LIBS})