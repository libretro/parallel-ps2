# Extra preprocessor definitions that will be added to all pcsx2 builds
set(PCSX2_DEFS "")

execute_process(
    COMMAND git rev-parse --short HEAD
    OUTPUT_VARIABLE GIT_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
add_definitions(-DGIT_VERSION="${GIT_VERSION}")

#-------------------------------------------------------------------------------
# Misc option
#-------------------------------------------------------------------------------
option(LIBRETRO "Enables building the libretro core" ON)
option(NINTENDO_SWITCH2 "Build for Nintendo Switch 2 (libounce)" OFF)
set(CMAKE_BUILD_PO FALSE)
set(USE_SYSTEM_LIBS OFF)
add_definitions(-D__LIBRETRO__)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
option(LTO_PCSX2_CORE "Enable LTO/IPO/LTCG on the subset of pcsx2 that benefits most from it but not anything else")
# iOS and tvOS are Apple but not macOS, and the difference decides what can be
# found on the host: no desktop libGL, no GLX, no framework layer meant for a
# desktop. CMake tells them apart by system name - APPLE is true for all three.
if(APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
	set(APPLE_EMBEDDED TRUE)
else()
	set(APPLE_EMBEDDED FALSE)
endif()

# webOS is a Linux, and CMAKE_SYSTEM_NAME says so, but its buildroot ships EGL
# and GLES and no desktop GL - so the renderer takes the route Android and the
# Apple embedded systems take, with every entry point coming from the frontend
# and nothing linked against libGL. The SDK's compiler triple
# (aarch64-webos-linux-gnu) is what gives it away; -DWEBOS=ON also works for
# anyone driving the build by hand.
if(NOT WEBOS AND CMAKE_C_COMPILER MATCHES "webos")
	set(WEBOS TRUE)
endif()

#-------------------------------------------------------------------------------
# Graphical option
#-------------------------------------------------------------------------------
option(USE_OPENGL "Enable OpenGL GS renderer" ON)
option(USE_VULKAN "Enable Vulkan GS renderer" ON)
# The Switch's deko3d, the Switch 2's drako3d. The library is the frontend's
# (GSDekoLibrary.h): a core links with none, and one of its own would be
# without a GPU.
set(DEKO3D_INCLUDE_DIR "" CACHE PATH "Where <deko3d.h> or <drako3d.h> is, if the toolchain does not find it")
set(USE_DEKO3D_DEFAULT OFF)
if(NINTENDO_SWITCH2)
	if(DEKO3D_INCLUDE_DIR)
		set(USE_DEKO3D_DEFAULT ON)
	else()
		# on where the toolchain has the header (compiled, not linked: a core is
		# no program of its own)
		include(CheckIncludeFile)
		set(deko3d_try_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
		set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
		check_include_file(drako3d.h HAVE_DRAKO3D_H)
		set(CMAKE_TRY_COMPILE_TARGET_TYPE "${deko3d_try_type}")
		if(HAVE_DRAKO3D_H)
			set(USE_DEKO3D_DEFAULT ON)
		endif()
	endif()
endif()
option(USE_DEKO3D "Enable the deko3d/drako3d GS renderer (Nintendo Switch, Switch 2)" ${USE_DEKO3D_DEFAULT})
# Metal, on Apple's systems. It is C, on the Objective-C runtime alone;
# METAL_INCLUDE_DIR and METAL_LIBRARIES are for a stand-in of that
# (tests/mtlsim).
if(APPLE)
	set(USE_METAL_DEFAULT ON)
	set(METAL_LIBRARIES_DEFAULT objc)
else()
	set(USE_METAL_DEFAULT OFF)
	set(METAL_LIBRARIES_DEFAULT "")
endif()
option(USE_METAL "Enable the Metal GS renderer (macOS, iOS, tvOS)" ${USE_METAL_DEFAULT})
set(METAL_INCLUDE_DIR "" CACHE PATH "Where the Objective-C runtime's headers are, if the toolchain does not find them")
set(METAL_LIBRARIES "${METAL_LIBRARIES_DEFAULT}" CACHE STRING "What the Metal renderer links to")

#-------------------------------------------------------------------------------
# Path and lib option
#-------------------------------------------------------------------------------
if(APPLE)
	option(OSX_USE_DEFAULT_SEARCH_PATH "Don't prioritize system library paths" OFF)
	option(SKIP_POSTPROCESS_BUNDLE "Skip postprocessing bundle for redistributability" OFF)
endif()

#-------------------------------------------------------------------------------
# Compiler extra
#-------------------------------------------------------------------------------
option(USE_ASAN "Enable address sanitizer")

if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
	set(USE_CLANG_CL TRUE)
	message(STATUS "Building with Clang-CL.")
elseif(CMAKE_C_COMPILER_ID STREQUAL "Clang" OR CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
	set(USE_CLANG TRUE)
	message(STATUS "Building with Clang/LLVM.")
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
	set(USE_GCC TRUE)
	message(STATUS "Building with GNU GCC")
elseif(MSVC)
	message(STATUS "Building with MSVC")
else()
	message(FATAL_ERROR "Unknown compiler: ${CMAKE_C_COMPILER_ID}")
endif()

#-------------------------------------------------------------------------------
# if no build type is set, use Devel as default
# Note without the CMAKE_BUILD_TYPE options the value is still defined to ""
# Ensure that the value set by the User is correct to avoid some bad behavior later
#-------------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE MATCHES "Debug|Devel|MinSizeRel|RelWithDebInfo|Release")
	set(CMAKE_BUILD_TYPE Devel)
	message(STATUS "BuildType set to ${CMAKE_BUILD_TYPE} by default")
endif()
# Add Devel build type
set(CMAKE_C_FLAGS_DEVEL "${CMAKE_C_FLAGS_RELWITHDEBINFO}"
	CACHE STRING "Flags used by the C compiler during development builds" FORCE)
set(CMAKE_LINKER_FLAGS_DEVEL "${CMAKE_LINKER_FLAGS_RELWITHDEBINFO}"
	CACHE STRING "Flags used for linking binaries during development builds" FORCE)
set(CMAKE_MODULE_LINKER_FLAGS_DEVEL "${CMAKE_LINKER_FLAGS_RELWITHDEBINFO}"
	CACHE STRING "Flags used for linking modules during development builds" FORCE)
set(CMAKE_SHARED_LINKER_FLAGS_DEVEL "${CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO}"
	CACHE STRING "Flags used for linking shared libraries during development builds" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_DEVEL "${CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO}"
	CACHE STRING "Flags used for linking executables during development builds" FORCE)
if(CMAKE_CONFIGURATION_TYPES)
	list(INSERT CMAKE_CONFIGURATION_TYPES 0 Devel)
endif()
mark_as_advanced(CMAKE_C_FLAGS_DEVEL CMAKE_LINKER_FLAGS_DEVEL CMAKE_MODULE_LINKER_FLAGS_DEVEL CMAKE_SHARED_LINKER_FLAGS_DEVEL CMAKE_EXE_LINKER_FLAGS_DEVEL)

#-------------------------------------------------------------------------------
# Select the architecture
#-------------------------------------------------------------------------------
# DISABLE_ADVANCE_SIMD=ON builds the GS/IPU/SPU2 MultiISA sources once per
# tier (sse2/sse4/avx/avx2) and selects the best path per-CPU at runtime via
# libretro-common features_cpu,
# instead of baking a single advanced-SIMD level into the whole build. A CPU
# without SSE4.1 takes the sse2 tier. Defaulted ON to match the Makefile's
# ENABLE_MULTI_ISA=1 default; set OFF for a single-ISA build.
option(DISABLE_ADVANCE_SIMD "Disable advance use of SIMD (SSE2+ & AVX)" ON)

# Print if we are cross compiling.
if(CMAKE_CROSSCOMPILING)
	message(STATUS "Cross compilation is enabled.")
else()
	message(STATUS "Cross compilation is disabled.")
endif()

# Architecture bitness detection
include(TargetArch)
target_architecture(PCSX2_TARGET_ARCHITECTURES)
if(${PCSX2_TARGET_ARCHITECTURES} MATCHES "x86_64")
	message(STATUS "Compiling a ${PCSX2_TARGET_ARCHITECTURES} build on a ${CMAKE_HOST_SYSTEM_PROCESSOR} host.")

	# x86_64 requires -fPIC
	set(CMAKE_POSITION_INDEPENDENT_CODE ON)

	if(NOT DEFINED ARCH_FLAG AND NOT MSVC)
		if (DISABLE_ADVANCE_SIMD)
			set(ARCH_FLAG "-msse -msse2 -mfxsr")
		else()
			# Can't use march=native on Apple Silicon.
			if(NOT APPLE OR "${CMAKE_HOST_SYSTEM_PROCESSOR}" STREQUAL "x86_64")
				set(ARCH_FLAG "-march=native")
			endif()
		endif()
	endif()
	list(APPEND PCSX2_DEFS _ARCH_64=1 _M_X86=1)
	set(_ARCH_64 1)
	set(_M_X86 1)

	# The baseline is plain SSE2: code that gains from SSE4.1 and wider is
	# built once per tier (pcsx2/CMakeLists.txt) and picked at run time.
elseif(${PCSX2_TARGET_ARCHITECTURES} MATCHES "aarch64")
	# NEON is baseline in ARMv8; x86 SIMD flags do not apply.
	message(STATUS "Compiling a ${PCSX2_TARGET_ARCHITECTURES} build on a ${CMAKE_HOST_SYSTEM_PROCESSOR} host.")

	# The libretro core is a shared object; needs -fPIC.
	set(CMAKE_POSITION_INDEPENDENT_CODE ON)

	# Don't define _M_ARM64 (an MSVC-only predefined macro); the code keys arm64
	# off __aarch64__ too, and defining _M_ARM64 on GCC/Clang leaks into 3rdparty
	# code that treats it as "MSVC ARM64" and pulls intrin.h/__umulh.
	list(APPEND PCSX2_DEFS _ARCH_64=1)
	set(_ARCH_64 1)
	set(_M_ARM64 1)
else()
	message(FATAL_ERROR "Unsupported architecture: ${PCSX2_TARGET_ARCHITECTURES}")
endif()
string(REPLACE " " ";" ARCH_FLAG_LIST "${ARCH_FLAG}")
add_compile_options("${ARCH_FLAG_LIST}")

#-------------------------------------------------------------------------------
# Set some default compiler flags
#-------------------------------------------------------------------------------
option(USE_PGO_GENERATE "Enable PGO optimization (generate profile)")
option(USE_PGO_OPTIMIZE "Enable PGO optimization (use profile)")

if(NOT MSVC)
	add_compile_options(-pipe -fvisibility=hidden -pthread)
	if(NOT APPLE)
		# -fno-semantic-interposition matches the Makefile build: the core is
		# a shared object that never relies on symbol interposition, and
		# without it the compiler must assume its own definitions can be
		# replaced at load time, which blocks direct binding and cross-TU
		# constant folding. It is an ELF concept; Mach-O has no interposition
		# to disable, and Apple clang warns -Wunused-command-line-argument on
		# every single compile -- once per TU across the whole macOS log.
		add_compile_options(-fno-semantic-interposition)
	endif()
	if(NOT APPLE AND NOT WIN32)
		# Unreferenced code and data stay out of the core, as in the
		# Makefile build: one section per function and data item, and the
		# linker keeps what the exports reach. Apple gets -dead_strip below;
		# MinGW cannot drop functions (its linker keeps every .pdata unwind
		# entry, which names each one) and MSVC has /OPT:REF.
		add_compile_options(-ffunction-sections -fdata-sections)
		add_link_options(-Wl,--gc-sections)
	endif()
endif()

set(CONFIG_REL_NO_DEB $<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>)
set(CONFIG_ANY_REL $<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>,$<CONFIG:RelWithDebInfo>>)

if(WIN32)
	list(APPEND PCSX2_DEFS _UNICODE UNICODE)
endif()

# Enable debug information in release builds for Linux.
# Makes the backtrace actually meaningful.
if(UNIX AND NOT APPLE)
	add_compile_options($<$<CONFIG:Release>:-g1>)
endif()

if(MSVC)
	# Enable PDB generation in release builds
	add_compile_options(
		$<${CONFIG_REL_NO_DEB}:/Zi>
	)
	add_link_options(
		$<${CONFIG_REL_NO_DEB}:/DEBUG>
		$<${CONFIG_REL_NO_DEB}:/OPT:REF>
		$<${CONFIG_REL_NO_DEB}:/OPT:ICF>
	)
endif()

if(USE_OPENGL)
	list(APPEND PCSX2_DEFS ENABLE_OPENGL)
endif()

if(USE_VULKAN)
	list(APPEND PCSX2_DEFS ENABLE_VULKAN)
endif()

if(USE_DEKO3D)
	list(APPEND PCSX2_DEFS ENABLE_DEKO3D)
endif()

if(USE_METAL)
	list(APPEND PCSX2_DEFS ENABLE_METAL)
endif()

# The renderers build their pipelines and shaders on worker threads only
# under HAVE_THREADS; without it every one is compiled on the render
# thread. The make build defines it unless NEED_THREADING=0, and this
# build -- the one the buildbot ships for Windows, macOS and Android --
# has to as well. Keep in step with Makefile.common.
option(NEED_THREADING "Build the renderers' pipeline and shader worker threads" ON)
if(NEED_THREADING)
	list(APPEND PCSX2_DEFS WANT_THREADING HAVE_THREADS)
endif()

# -Wno-attributes: "always_inline function might not be inlinable" <= real spam (thousand of warnings!!!)
# -Wno-missing-field-initializers: standard allow to init only the begin of struct/array in static init. Just a silly warning.
# Note: future GCC (aka GCC 5.1.1) has less false positive so warning could maybe put back
# -Wno-unused-function: warn for function not used in release build
# -Wno-unused-value: lots of warning for this kind of statements "0 && ...". There are used to disable some parts of code in release/dev build.
# -Wno-format*: Yeah, these need to be taken care of, but...
# -Wno-stringop-truncation: Who comes up with these compiler warnings, anyways?
# -Wno-stringop-overflow: Probably the same people as this one...
# -Wno-maybe-uninitialized: Lots of gcc warnings like "‘test.GSVector8i::<anonymous>.GSVector8i::<unnamed union>::m’ may be used uninitialized" if this is removed.

if (MSVC)
	set(DEFAULT_WARNINGS)
else()
	set(DEFAULT_WARNINGS -Wall -Wextra -Wno-attributes -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers -Wno-format -Wno-format-security -Wno-unused-value)
endif()

# An undeclared call in a C file is an error on Clang and GCC 14, a warning
# on older GCC. Make it an error everywhere so no lane waves one through.
if (NOT MSVC)
	add_compile_options($<$<COMPILE_LANGUAGE:C>:-Werror=implicit-function-declaration>)
endif()

if (USE_GCC)
	list(APPEND DEFAULT_WARNINGS -Wno-stringop-truncation -Wno-stringop-overflow -Wno-maybe-uninitialized )
endif()

if (USE_PGO_GENERATE OR USE_PGO_OPTIMIZE)
	add_compile_options("-fprofile-dir=${CMAKE_SOURCE_DIR}/profile")
endif()

if (USE_PGO_GENERATE)
	add_compile_options(-fprofile-generate)
endif()

if(USE_PGO_OPTIMIZE)
	add_compile_options(-fprofile-use)
endif()

list(APPEND PCSX2_DEFS
	"$<$<CONFIG:Debug>:PCSX2_DEBUG;_DEBUG>"
	"$<$<CONFIG:Devel>:_DEVEL>")

if (USE_ASAN)
	add_compile_options(-fsanitize=address)
	add_link_options(-fsanitize=address)
	list(APPEND PCSX2_DEFS ASAN_WORKAROUND)
endif()

if(USE_CLANG AND TIMETRACE)
	add_compile_options(-ftime-trace)
endif()

set(PCSX2_WARNINGS ${DEFAULT_WARNINGS})

#-------------------------------------------------------------------------------
# MacOS-specific things
#-------------------------------------------------------------------------------

# macOS only, and only when nothing else has said which version to target: this
# used to be set unconditionally, so a caller that asked for a target got 10.13
# anyway. On iOS and tvOS that number is not even a version of the system being
# built for - the core came out stamped "minimum iOS 10.13" - and it decided the
# aligned-allocation question below for those platforms as well.
if(NOT CMAKE_GENERATOR MATCHES "Xcode" AND CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
	# Assume Xcode builds aren't being used for distribution
	# Helpful because Xcode builds don't build multiple metallibs for different macOS versions
	# Also helpful because Xcode's interactive shader debugger requires apps be built for the latest macOS
	set(CMAKE_OSX_DEPLOYMENT_TARGET 10.13)
endif()

# CMake defaults the suffix for modules to .so on macOS but wx tells us that the
# extension is .dylib (so that's what we search for)
if(APPLE)
	set(CMAKE_SHARED_MODULE_SUFFIX ".dylib")
endif()

if(CMAKE_SYSTEM_NAME MATCHES "Darwin")
	if(NOT OSX_USE_DEFAULT_SEARCH_PATH)
		# Hack up the path to prioritize the path to built-in OS libraries to
		# increase the chance of not depending on a bunch of copies of them
		# installed by MacPorts, Fink, Homebrew, etc, and ending up copying
		# them into the bundle.  Since we depend on libraries which are not
		# part of OS X (wx, etc.), however, don't remove the default path
		# entirely.  This is still kinda evil, since it defeats the user's
		# path settings...
		# See http://www.cmake.org/cmake/help/v3.0/command/find_program.html
		list(APPEND CMAKE_PREFIX_PATH "/usr")
	endif()

	add_link_options(-Wl,-dead_strip,-dead_strip_dylibs)
endif()
