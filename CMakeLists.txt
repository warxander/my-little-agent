cmake_minimum_required(VERSION 3.20)

project(my-little-agent VERSION 1.0.0 LANGUAGES CXX)

if(NOT UNIX)
	message(FATAL_ERROR "Supports only Unix-like targets.")
endif()

option(MLA_BUILD_CLI "Build the command-line application" ON)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Boost REQUIRED CONFIG COMPONENTS json process url)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

configure_file(include/mla/version.hpp.in generated/mla/version.hpp @ONLY)

set(MLA_WARNINGS
	-Wall
	-Wextra
	-Wpedantic
	-Wshadow
	-Wnon-virtual-dtor
	-Wconversion
	-Wsign-conversion
	-Wnull-dereference
	-Wdouble-promotion)

add_library(mla
	src/agent.cpp
	src/api_client.cpp
	src/bash_runner.cpp
	src/bash_tool.cpp
	src/utf8.cpp)
add_library(mla::mla ALIAS mla)

target_compile_features(mla PUBLIC cxx_std_20)
target_compile_options(mla PRIVATE ${MLA_WARNINGS})
target_include_directories(mla PUBLIC
	include
	"${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(mla
	PUBLIC
		Boost::json
		Boost::url
	PRIVATE
		Boost::process
		OpenSSL::SSL
		Threads::Threads)

if(MLA_BUILD_CLI)
	find_package(Boost REQUIRED CONFIG COMPONENTS program_options)

	add_executable(my-little-agent
		apps/cli/console_ui.cpp
		apps/cli/main.cpp)

	target_compile_options(my-little-agent PRIVATE ${MLA_WARNINGS})
	target_link_libraries(my-little-agent PRIVATE
		mla::mla
		Boost::program_options
		Threads::Threads)
endif()
