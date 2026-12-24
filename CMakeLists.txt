cmake_minimum_required(VERSION 3.22)

option(COPY_BUILD "Deploy build outputs after a successful build." OFF)
option(FTS_LOW_MEMORY_BUILD "Bound concurrent MSVC compiler processes to prevent PCH memory spikes." ON)
set(FTS_MAX_COMPILER_PROCESSES "4" CACHE STRING "Maximum concurrent MSVC compiler processes when FTS_LOW_MEMORY_BUILD=ON")

macro(set_from_environment VARIABLE)
	if(NOT DEFINED ${VARIABLE} AND DEFINED ENV{${VARIABLE}})
		set(${VARIABLE} $ENV{${VARIABLE}})
	endif()
endmacro()

set_from_environment(Fallout4Path)
set_from_environment(VCPKG_ROOT)
set_from_environment(FTS_MOD_DEPLOY_ROOTS)

set(
	FTS_MOD_DEPLOY_ROOTS
	"${FTS_MOD_DEPLOY_ROOTS}"
	CACHE STRING
	"Semicolon-separated mod roots containing F4SE/Plugins and Shaders/XiFeiLi."
)

if(DEFINED VCPKG_ROOT)
	set(CMAKE_TOOLCHAIN_FILE "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")
	set(VCPKG_TARGET_TRIPLET "x64-windows-static-md" CACHE STRING "")
else()
	message(WARNING "Variable VCPKG_ROOT is not set. Continuing without vcpkg.")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "")
set(Boost_USE_STATIC_RUNTIME OFF CACHE BOOL "")
set(Boost_USE_STATIC_LIBS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DEBUG OFF)

project(
	FakeThroughScope
	VERSION 1.0.0
	LANGUAGES CXX
)

if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
	message(FATAL_ERROR "In-source builds are not allowed. Configure into build/ using CMakePresets.json.")
endif()

function(fts_limit_msvc_codegen_parallelism TARGET_NAME)
	if(NOT MSVC OR NOT FTS_LOW_MEMORY_BUILD OR NOT TARGET "${TARGET_NAME}")
		return()
	endif()
	set_property(TARGET "${TARGET_NAME}" APPEND PROPERTY COMPILE_OPTIONS /MP)
	set_property(TARGET "${TARGET_NAME}" PROPERTY VS_GLOBAL_CL_MPCount "${FTS_MAX_COMPILER_PROCESSES}")
	set_property(TARGET "${TARGET_NAME}" PROPERTY INTERPROCEDURAL_OPTIMIZATION FALSE)
endfunction()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
	add_compile_definitions(_AMD64_ _WIN64)
endif()

if(MSVC)
	add_compile_definitions(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
	file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/" FTS_SOURCE_DIR_NATIVE)
	add_compile_options("$<$<CONFIG:RELEASE>:/d1trimfile:${FTS_SOURCE_DIR_NATIVE}>")
endif()

include(cmake/FoundationTargets.cmake)
fts_add_foundation_targets(REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

find_package(spdlog REQUIRED CONFIG)
find_package(nlohmann_json REQUIRED CONFIG)
find_package(minhook REQUIRED CONFIG)

configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/cmake/Version.h.in"
	"${CMAKE_CURRENT_BINARY_DIR}/include/Version.h"
	@ONLY
)
configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.rc.in"
	"${CMAKE_CURRENT_BINARY_DIR}/version.rc"
	@ONLY
)

if(NOT TARGET CommonLibF4)
	include(cmake/CommonLibF4AIO.cmake)
endif()

include(cmake/ImGuiTarget.cmake)
include(cmake/GenerateEmbeddedShaders.cmake)
fts_generate_embedded_shaders("${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/include/EmbeddedShaders.h")
include(cmake/sourcelist.cmake)

set(FTS_SHADER_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${FTS_SHADER_BUILD_DIR}")

add_library(
	${PROJECT_NAME}
	SHARED
	${SOURCES}
	"${CMAKE_CURRENT_BINARY_DIR}/version.rc"
	.clang-format
)

fts_limit_msvc_codegen_parallelism(${PROJECT_NAME})

macro(fts_set_hlsl_properties HLSL_FILE SHADER_TYPE)
	set_source_files_properties(
		${HLSL_FILE}
		PROPERTIES
			VS_SHADER_OBJECT_FILE_NAME "${FTS_SHADER_BUILD_DIR}/$(Configuration)/%(Filename).cso"
			VS_SHADER_TYPE ${SHADER_TYPE}
			VS_SHADER_MODEL 5.0
			VS_SHADER_ENTRYPOINT main
	)
endmacro()

fts_set_hlsl_properties(src/HLSL/ScopeLens_VS.hlsl Vertex)
fts_set_hlsl_properties(src/HLSL/ScopeLens_PS.hlsl Pixel)
fts_set_hlsl_properties(src/HLSL/ScopeCarrier_PS.hlsl Pixel)
fts_set_hlsl_properties(src/HLSL/ScopeCarrierUV_PS.hlsl Pixel)
fts_set_hlsl_properties(src/HLSL/ScopeFullscreen_VS.hlsl Vertex)
fts_set_hlsl_properties(src/HLSL/ScopeTemporal_PS.hlsl Pixel)
fts_set_hlsl_properties(src/HLSL/ScopeReconstruct_PS.hlsl Pixel)
fts_set_hlsl_properties(src/HLSL/ScopeLegacy_PS.hlsl Pixel)

# Exclude .hlsli headers from HLSL standalone compilation in MSBuild
set_source_files_properties(src/HLSL/ScopeCommon.hlsli PROPERTIES HEADER_FILE_ONLY TRUE)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)

target_compile_definitions(
	${PROJECT_NAME}
	PRIVATE
		_UNICODE
		UNICODE
		NOMINMAX
		WIN32_LEAN_AND_MEAN
)

target_include_directories(
	${PROJECT_NAME}
	PRIVATE
		"${CMAKE_CURRENT_BINARY_DIR}/include"
		"${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(
	${PROJECT_NAME}
	PRIVATE
		FakeThroughScope::Foundation
		FakeThroughScope::ImGui
		CommonLibF4::CommonLibF4
		minhook::minhook
		nlohmann_json::nlohmann_json
		spdlog::spdlog_header_only
		d3d11
		dxgi
		d3dcompiler
		imm32
		shlwapi
)

target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)

if(MSVC)
	target_compile_options(
		${PROJECT_NAME}
		PRIVATE
			/sdl
			/utf-8
			/Zi
			/permissive-
			/Zc:preprocessor
			/bigobj
			/W4
			/WX-
			"$<$<CONFIG:RELEASE>:/O2;/Zc:inline;/JMC-;/Ob2>"
	)
	target_link_options(
		${PROJECT_NAME}
		PRIVATE
			"$<$<CONFIG:DEBUG>:/INCREMENTAL;/OPT:NOREF;/OPT:NOICF>"
			"$<$<CONFIG:RELEASE>:/INCREMENTAL:NO;/OPT:REF;/OPT:ICF;/DEBUG:FULL;/PDBALTPATH:$<TARGET_PDB_FILE_NAME:${PROJECT_NAME}>>"
	)
endif()

# ---- Optional Build Deployment ----
if(COPY_BUILD)
	set(FTS_DEPLOY_DATA_ROOTS "")
	if(DEFINED Fallout4Path AND NOT "${Fallout4Path}" STREQUAL "")
		file(TO_CMAKE_PATH "${Fallout4Path}/Data" FTS_GAME_DATA_ROOT)
		list(APPEND FTS_DEPLOY_DATA_ROOTS "${FTS_GAME_DATA_ROOT}")
	endif()

	foreach(FTS_MOD_ROOT IN LISTS FTS_MOD_DEPLOY_ROOTS)
		if(NOT "${FTS_MOD_ROOT}" STREQUAL "")
			if(NOT IS_ABSOLUTE "${FTS_MOD_ROOT}")
				message(FATAL_ERROR "FTS_MOD_DEPLOY_ROOTS entry must be absolute: ${FTS_MOD_ROOT}")
			endif()
			file(TO_CMAKE_PATH "${FTS_MOD_ROOT}" FTS_NORMALIZED_MOD_ROOT)
			list(APPEND FTS_DEPLOY_DATA_ROOTS "${FTS_NORMALIZED_MOD_ROOT}")
		endif()
	endforeach()

	list(REMOVE_DUPLICATES FTS_DEPLOY_DATA_ROOTS)
	if(NOT FTS_DEPLOY_DATA_ROOTS)
		message(WARNING "COPY_BUILD is ON, but neither Fallout4Path nor FTS_MOD_DEPLOY_ROOTS is set.")
	endif()

	foreach(FTS_DATA_ROOT IN LISTS FTS_DEPLOY_DATA_ROOTS)
		set(FTS_PLUGIN_DEPLOY_DIR "${FTS_DATA_ROOT}/F4SE/Plugins")
		set(FTS_SHADER_DEPLOY_DIR "${FTS_DATA_ROOT}/Shaders/XiFeiLi")
		add_custom_command(
			TARGET ${PROJECT_NAME}
			POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E make_directory "${FTS_PLUGIN_DEPLOY_DIR}"
			COMMAND ${CMAKE_COMMAND} -E make_directory "${FTS_PLUGIN_DEPLOY_DIR}/FTS/Languages"
			COMMAND ${CMAKE_COMMAND} -E make_directory "${FTS_PLUGIN_DEPLOY_DIR}/FTS/Fonts"
			COMMAND ${CMAKE_COMMAND} -E make_directory "${FTS_SHADER_DEPLOY_DIR}"
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${PROJECT_NAME}>" "${FTS_PLUGIN_DEPLOY_DIR}/"
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_PDB_FILE:${PROJECT_NAME}>" "${FTS_PLUGIN_DEPLOY_DIR}/"
			COMMAND ${CMAKE_COMMAND} -E copy_directory "${FTS_SHADER_BUILD_DIR}/$<CONFIG>" "${FTS_SHADER_DEPLOY_DIR}"
			COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Languages" "${FTS_PLUGIN_DEPLOY_DIR}/FTS/Languages"
			COMMENT "Deploying FakeThroughScope to ${FTS_DATA_ROOT}"
			VERBATIM
		)
	endforeach()
endif()
