cmake_minimum_required(VERSION 3.20)

project(my-little-agent LANGUAGES CXX)

if(NOT UNIX)
	message(FATAL_ERROR "Supports only Unix-like targets.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED  ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Boost REQUIRED CONFIG COMPONENTS json process program_options url)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_executable(my-little-agent
	src/agent.cpp
	src/agent_request.cpp
	src/agent_session.cpp
	src/api_client.cpp
	src/compact_tool.cpp
	src/console_ui.cpp
	src/main.cpp
	src/shell_runner.cpp
	src/shell_tool.cpp
	src/utf8.cpp)

target_compile_options(my-little-agent PRIVATE
	-Wall
	-Wextra
	-Wpedantic
	-Wshadow
	-Wnon-virtual-dtor
	-Wconversion
	-Wsign-conversion
	-Wnull-dereference
	-Wdouble-promotion)

target_include_directories(my-little-agent PRIVATE include)
target_link_libraries(my-little-agent PRIVATE
	Boost::json
	Boost::process
	Boost::program_options
	Boost::url
	OpenSSL::SSL
	Threads::Threads)
