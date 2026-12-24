include_guard(GLOBAL)

function(fts_add_foundation_targets)
	set(oneValueArgs REPOSITORY_ROOT)
	cmake_parse_arguments(FTS_FOUNDATION "" "${oneValueArgs}" "" ${ARGN})

	if(NOT FTS_FOUNDATION_REPOSITORY_ROOT)
		message(FATAL_ERROR "fts_add_foundation_targets requires REPOSITORY_ROOT")
	endif()
	get_filename_component(
		FTS_FOUNDATION_REPOSITORY_ROOT
		"${FTS_FOUNDATION_REPOSITORY_ROOT}"
		ABSOLUTE
	)

	if(NOT TARGET fts_foundation)
		add_library(fts_foundation INTERFACE)
		add_library(FakeThroughScope::Foundation ALIAS fts_foundation)
		target_compile_features(fts_foundation INTERFACE cxx_std_23)
		target_include_directories(
			fts_foundation
			INTERFACE "${FTS_FOUNDATION_REPOSITORY_ROOT}/src"
		)
	endif()
endfunction()
