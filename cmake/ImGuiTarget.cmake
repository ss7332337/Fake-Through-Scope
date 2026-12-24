# Latest Dear ImGui (docking branch) static target from external/imgui.
set(FTS_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/imgui"
	CACHE PATH "Pinned latest Dear ImGui docking checkout")

if(NOT EXISTS "${FTS_IMGUI_DIR}/imgui.h")
	message(FATAL_ERROR "ImGui directory not found at ${FTS_IMGUI_DIR}. Run 'python scripts/prepare_dependencies.py'.")
endif()

add_library(fts_imgui STATIC
	"${FTS_IMGUI_DIR}/imgui.cpp"
	"${FTS_IMGUI_DIR}/imgui_draw.cpp"
	"${FTS_IMGUI_DIR}/imgui_tables.cpp"
	"${FTS_IMGUI_DIR}/imgui_widgets.cpp"
	"${FTS_IMGUI_DIR}/backends/imgui_impl_win32.cpp"
	"${FTS_IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
	"${FTS_IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp"
)
add_library(FakeThroughScope::ImGui ALIAS fts_imgui)

target_compile_features(fts_imgui PUBLIC cxx_std_23)
target_include_directories(fts_imgui PUBLIC
	"${FTS_IMGUI_DIR}"
	"${FTS_IMGUI_DIR}/backends"
	"${FTS_IMGUI_DIR}/misc/cpp"
)
target_compile_definitions(fts_imgui PUBLIC
	IMGUI_ENABLE_DOCKING
	NOMINMAX
	WIN32_LEAN_AND_MEAN
)
if(MSVC)
	target_compile_options(fts_imgui PRIVATE /utf-8 /permissive- /Zc:preprocessor /W3)
endif()
if(WIN32)
	target_link_libraries(fts_imgui PUBLIC d3d11 dxgi dwmapi)
endif()
fts_limit_msvc_codegen_parallelism(fts_imgui)
