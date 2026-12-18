cmake_minimum_required(VERSION 3.16)
project(GaussianViewer C CXX)
set(CMAKE_CXX_STANDARD 17)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(OpenGL REQUIRED COMPONENTS EGL)
find_package(X11 REQUIRED)

add_library(glad STATIC glad/src/glad.c)
target_include_directories(glad PUBLIC glad/include)

add_executable(gsview src/main.cpp)
target_include_directories(gsview PRIVATE src)
target_link_libraries(gsview glad OpenGL::EGL X11::X11 ${CMAKE_DL_LIBS})
