# The libounce CMake helper, minus the NRO: the build stops at the ELF.
function(ounce_create_library_nro target)
	cmake_parse_arguments(ARG "" "OUTPUT_DIRECTORY" "" ${ARGN})
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${ARG_OUTPUT_DIRECTORY}"
		COMMAND "${CMAKE_COMMAND}" -E touch "${ARG_OUTPUT_DIRECTORY}/$<TARGET_SONAME_FILE_NAME:${target}>"
		VERBATIM)
endfunction()
