# Pinned CommonLibF4-AIO source prepared and verified by scripts/prepare_dependencies.py.
set(FTS_COMMONLIB_AIO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/commonlibf4-aio"
	CACHE PATH "Pinned CommonLibF4-AIO checkout")
set(_aio_shared "${FTS_COMMONLIB_AIO_ROOT}/lib/commonlib-shared")
if(NOT EXISTS "${_aio_shared}/src/REX/PCH.h")
	message(FATAL_ERROR "Run 'python scripts/prepare_dependencies.py' before configuring FakeThroughScope.")
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)
execute_process(
	COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/prepare_dependencies.py"
		--verify --external-dir "${CMAKE_CURRENT_SOURCE_DIR}/external"
	RESULT_VARIABLE _deps_verify_result
	OUTPUT_VARIABLE _deps_identity
	ERROR_VARIABLE _deps_verify_error
)
if(NOT _deps_verify_result EQUAL 0)
	message(FATAL_ERROR "Dependency pin verification failed: ${_deps_verify_error}")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/dependencies-identity.json" "${_deps_identity}")

file(GLOB_RECURSE _aio_shared_sources CONFIGURE_DEPENDS "${_aio_shared}/src/*.cpp")
add_library(FTSCommonLibShared STATIC ${_aio_shared_sources})
target_include_directories(FTSCommonLibShared PUBLIC "${_aio_shared}/include")
target_precompile_headers(FTSCommonLibShared PRIVATE "${_aio_shared}/src/REX/PCH.h")
target_compile_features(FTSCommonLibShared PUBLIC cxx_std_23)
target_compile_definitions(FTSCommonLibShared PUBLIC
	COMMONLIB_RUNTIMECOUNT=3
	SPDLOG_WCHAR_TO_UTF8_SUPPORT
	NOMINMAX
	WIN32_LEAN_AND_MEAN
)
target_compile_options(FTSCommonLibShared PUBLIC
	/bigobj
	/permissive-
	/Zc:preprocessor
	/utf-8
	/wd4200
	/wd4201
	/wd4324
)
target_link_libraries(FTSCommonLibShared PUBLIC
	spdlog::spdlog_header_only
	advapi32
	bcrypt
	d3d11
	d3dcompiler
	dbghelp
	dxgi
	ole32
	shell32
	user32
	version
	ws2_32
)
fts_limit_msvc_codegen_parallelism(FTSCommonLibShared)

# Prevent spdlog header-only <windows.h> macros from breaking REX::W32::MAX_PATH and REX::ERROR inside CommonLibF4/API.cpp.
set(_aio_spdlog_shim_dir "${CMAKE_CURRENT_BINARY_DIR}/aio_spdlog_shim")
file(WRITE "${_aio_spdlog_shim_dir}/spdlog/details/windows_include.h"
	"#pragma once\n"
	"#ifndef NOMINMAX\n#define NOMINMAX\n#endif\n"
	"#ifndef WIN32_LEAN_AND_MEAN\n#define WIN32_LEAN_AND_MEAN\n#endif\n"
	"#include <windows.h>\n"
	"#undef MAX_PATH\n"
	"#undef ERROR\n"
)

file(GLOB_RECURSE _aio_sources CONFIGURE_DEPENDS "${FTS_COMMONLIB_AIO_ROOT}/src/*.cpp")
add_library(CommonLibF4 STATIC ${_aio_sources})
add_library(CommonLibF4::CommonLibF4 ALIAS CommonLibF4)
target_include_directories(CommonLibF4 BEFORE PRIVATE "${_aio_spdlog_shim_dir}")
target_include_directories(CommonLibF4 PUBLIC
	"${FTS_COMMONLIB_AIO_ROOT}/include"
	"${FTS_COMMONLIB_AIO_ROOT}/lib/dearmoddingui-api/include"
)
target_link_libraries(CommonLibF4 PUBLIC FTSCommonLibShared)
target_precompile_headers(CommonLibF4 PRIVATE "${FTS_COMMONLIB_AIO_ROOT}/include/F4SE/Impl/PCH.h")
target_compile_definitions(CommonLibF4 PUBLIC FTS_USE_AIO_COMMONLIB=1)
fts_limit_msvc_codegen_parallelism(CommonLibF4)
