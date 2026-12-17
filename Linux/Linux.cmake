# Linux (clang + libc++ + Ninja) build settings and dependencies. Included from the root CMakeLists.txt only when the
# compiler is not MSVC; the Windows build never reads this file.
#
# Configure inside the flake's dev shell (`nix develop path:./Linux`), which sets the OC_* variables read below:
#   cmake -B Build-Linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
#   cmake --build Build-Linux --target App
#
# The library CMakeLists.txt files link the Windows .lib names (EASTL$<$<CONFIG:Debug>:d>, vulkan-1, Ws2_32, ...). Every
# such name is defined here as a target, mapped to its Linux library, or to an empty INTERFACE target for the Windows
# system libraries. A library that is not in nixpkgs, or whose vendored headers are pinned to one upstream revision, is
# built here from that revision (flake inputs) against the vendored headers in Dependencies/Include.

if(NOT CMAKE_GENERATOR MATCHES "Ninja")
	message(FATAL_ERROR "The Linux build needs a Ninja generator (C++ modules): cmake -G Ninja")
endif()

enable_language(C) # box3d is C

foreach(var OC_EASTL_SRC OC_IMGUI_SRC OC_BOX3D_SRC OC_MESHOPTIMIZER_SRC OC_PHONON_LIB OC_ONNXRUNTIME_LIB OC_LIBCXX_MODULES OC_NIX_INCLUDES)
	if("$ENV{${var}}" STREQUAL "")
		message(FATAL_ERROR "${var} is not set: configure from inside `nix develop path:./Linux`")
	endif()
	set(${var} "$ENV{${var}}")
endforeach()

# project() picks clang-scan-deps from PATH. It must be the flake's wrapped one (clang-tools over libcxxClang): the
# unwrapped scanner does not see the libc++ / glibc include paths that the clang wrapper adds.
if(NOT "$ENV{OC_CLANG_SCAN_DEPS}" STREQUAL "" AND NOT CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS STREQUAL "$ENV{OC_CLANG_SCAN_DEPS}")
	message(WARNING "clang-scan-deps is ${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}, not the flake's $ENV{OC_CLANG_SCAN_DEPS}: "
		"delete the build folder and configure again from inside `nix develop path:./Linux`")
endif()

# Searched first: Linux/Include holds the stand-ins for MSVC-only headers (<intrin.h>, ...).
set(OC_LINUX_INCLUDES "${ROOT_DIR}/Linux/Include")

# Dependencies/Include WITHOUT the folders of the libraries that link from nixpkgs. clang drops a -I folder that the nix
# wrapper also passes as -isystem, so the nixpkgs headers can never come BEFORE Dependencies/Include, and its Windows
# copies (glslang 16.3, SDL3, ...) would be compiled against the nixpkgs libraries (seen: a crash in GlslangToSpv).
# apply_compile_settings puts this folder of symlinks in place of Dependencies/Include on every target.
set(OC_NIXPKGS_HEADER_DIRS glslang shaderc spirv-tools assimp SDL3 openxr) # onnxruntime stays: the binary is 1.24 too
set(OC_VENDORED_INCLUDE "${CMAKE_BINARY_DIR}/VendoredInclude")
file(REMOVE_RECURSE "${OC_VENDORED_INCLUDE}")
file(GLOB OC_VENDORED_ENTRIES RELATIVE "${ROOT_DIR}/Dependencies/Include" "${ROOT_DIR}/Dependencies/Include/*")
# Warnings inside third-party headers are theirs: each vendored folder is a system-header prefix. (Not an -isystem folder:
# that would put it after the nixpkgs -isystem folders, and nixpkgs' vulkan-headers would win over the vendored ones.)
set(OC_VENDORED_HEADER_FLAGS "")
foreach(entry ${OC_VENDORED_ENTRIES})
	if(NOT entry IN_LIST OC_NIXPKGS_HEADER_DIRS)
		file(MAKE_DIRECTORY "${OC_VENDORED_INCLUDE}")
		file(CREATE_LINK "${ROOT_DIR}/Dependencies/Include/${entry}" "${OC_VENDORED_INCLUDE}/${entry}" SYMBOLIC)
		list(APPEND OC_VENDORED_HEADER_FLAGS "--system-header-prefix=${entry}/")
	endif()
endforeach()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

# The MSVC flags, translated:
#   /arch:AVX2       -> -march=x86-64-v3 (AVX2 + BMI1/2 + LZCNT + FMA: Core.OcBit treats TZCNT/LZCNT as baseline)
#   /fp:fast         -> the -ffast-math parts that MSVC's /fp:fast also has. NOT -ffinite-math-only: /fp:fast keeps
#                       inf/NaN semantics, and the engine tests for them.
#   /FI              -> command-line macros (OC_FORCEINCLUDE_DEFINES below). clang rejects ANY -include in front of
#                       `module;` / a module declaration, even a header that holds only macros.
#   /GS-             -> -fno-stack-protector
#   /Zc:threadSafeInit- -> -fno-threadsafe-statics (the same standing rule: see .claude/CLAUDE.md)
#   /Gw              -> -fdata-sections -ffunction-sections + --gc-sections
#   /GT              -> no flag. clang may cache a TLS address across a fiber switch; Threading reads its worker context
#                       through a non-inlined accessor on Linux instead (see Threading).
#   /Zc:tlsGuards-   -> no flag; clang has no equivalent switch (the guards stay).
set(COMPILE_OPTIONS
	"-march=x86-64-v3"
	"-fno-math-errno" "-fno-trapping-math" "-fno-signed-zeros" "-freciprocal-math" "-fassociative-math" "-ffp-contract=fast"
	"-fno-stack-protector"
	"-fno-threadsafe-statics"
	"-fdata-sections" "-ffunction-sections"
	# Warnings: /W4's counterpart, with the same exceptions as the root CMakeLists (/wd...) plus the ones the port itself
	# causes. Everything else stays on: a new warning is fixed, not silenced.
	"-Wall" "-Wextra"
	"-ftabstop=4"                           # the sources are written with Visual Studio's 4-column tabs (-Wmisleading-indentation)
	"-Wno-unused-parameter"                 # /wd4100
	"-Wno-deprecated-literal-operator"      # /wd5311 (EASTL's string.h)
	"-Wno-unknown-pragmas"                  # the MSVC #pragma warning / init_seg lines, which clang does not know
	"-Wno-reserved-module-identifier"       # libc++'s own std / std.compat modules
	"-Wno-include-angled-in-module-purview" # the port's `export extern "C++" { #include }` wrappers (by design)
	"-Wno-macro-redefined"                  # the command-line offsetof / assert meet the system headers' own
	"-Wno-unused-command-line-argument"     # the nix clang wrapper adds its -L / -Wl, / -stdlib flags to every compile
	# clang's x86 intrinsic headers declare every intrinsic `static __inline__` (always inlined): an exported inline
	# function or a template that calls one (_mm_*, _tzcnt_u64, _pdep_u32, ...) "exposes a TU-local entity". Every hit
	# is an intrinsic; no engine entity is TU-local.
	"-Wno-TU-local-entity-exposure"
	"-Wno-reference-tu-local-entity-in-other-tu"
	# Captures clang calls unnecessary (a reference bound to a global, a constant) are ones MSVC requires (C3493).
	"-Wno-unused-lambda-capture"
	# The engine's designated initializers leave members out on purpose (value-initialized); /W4 has no counterpart.
	"-Wno-missing-field-initializers"
	"-Wno-missing-designated-field-initializers"
)
# lld through its nix wrapper (OC_LLD, from the flake): the wrapper writes the runpath of every nix library the binary
# links. A bare -fuse-ld=lld bypasses it and App then cannot find libc++.so at start. Without OC_LLD: the default linker.
set(LINK_OPTIONS "-Wl,--gc-sections" "-pthread")
if(NOT "$ENV{OC_LLD}" STREQUAL "")
	list(APPEND LINK_OPTIONS "--ld-path=$ENV{OC_LLD}")
endif()

# ---- What Code/Core/Private/forceinclude.h gives every Windows TU ----
# assert with no #include: (void)sizeof in non-Debug, exactly like forceinclude.h; a trap in Debug. A TU that includes
# <cassert> itself gets glibc's assert from there on.
#
# OC_INIT_SEG expands to NOTHING: ELF has no init_seg, and clang ignores [[gnu::init_priority]] on a variable in a module
# interface (it runs its initializer inside the module's initializer; tried, no .init_array.N section is emitted), which
# is where every engine global is defined. Neither the link order nor the module import order reproduces InitSeg.h's
# teardown (seen under gdb: ~EntityAllocator ran before ~World, and ~World crashed). So on Linux main() ends in _Exit and
# the global destructors do not run at all - see the end of Code/App/main.cpp.
#
# __debugbreak and __int64 are MSVC keywords that need no header there; offsetof arrives through forceinclude.h's
# <cstdlib> on MSVC.
list(APPEND COMPILE_OPTIONS
	"-DOC_INIT_SEG(seg)="
	"-D__debugbreak()=__builtin_debugtrap()"
	"-D__int64=long long"
	"-D__stdcall="
	"-D_alloca=__builtin_alloca"
	"-D_fseeki64=fseeko"
	# the C limit macros forceinclude.h's <cstdlib> carries into every Windows TU (no macro crosses `import std`)
	"-DSIZE_MAX=__SIZE_MAX__"
	"-DUSHRT_MAX=0xffff"
	"-DINT_MAX=__INT_MAX__"
	"-DINT_MIN=(-__INT_MAX__-1)"
	"-DMAX_PATH=260"
	"-DSEEK_SET=0"
	"-DSEEK_CUR=1"
	"-DSEEK_END=2"
	"-DEOF=(-1)"
	"-DNAN=__builtin_nanf(\"\")"
	"-DOC_NOINLINE=__attribute__((noinline))"
	"-DOC_FORCEINLINE=inline __attribute__((always_inline))"
	"-Doffsetof(type,member)=__builtin_offsetof(type,member)"
	"$<IF:$<CONFIG:Debug>,-Dassert(e)=((e) ? (void)0 : __builtin_debugtrap()),-Dassert=(void)sizeof>")

# ---- fwd_attach: clang compiles a COPY of each module unit (Docs/Context/Linux/FwdAttach.md) ----
# The copy adds `extern "C++"` to every declaration of a type that must be attached to the global module (forward-declared
# in another module), and to the out-of-class definitions of its members. The scan finds those names (names.txt, written
# only when it changes); apply_compile_settings swaps each module unit of a target for its copy (oc_fwd_attach_copy).
cmake_policy(SET CMP0118 NEW) # names.txt and the copies are GENERATED in every directory, not only where they are made
set(OC_FWD_DIR "${CMAKE_BINARY_DIR}/FwdAttach")
set(OC_FWD_NAMES "${OC_FWD_DIR}/names.txt")
set(OC_FWD_EXTRA "${ROOT_DIR}/Linux/FwdAttach/global-names.txt")
add_executable(oc_fwd_attach "${ROOT_DIR}/Linux/FwdAttach/fwd_attach.cpp")
target_compile_options(oc_fwd_attach PRIVATE "-O2")
set_target_properties(oc_fwd_attach PROPERTIES FOLDER "_Deps" CXX_SCAN_FOR_MODULES OFF)
file(GLOB_RECURSE OC_FWD_SOURCES CONFIGURE_DEPENDS "${ROOT_DIR}/Code/*.ixx" "${ROOT_DIR}/Code/*.cpp")
# The stamp is the output (always touched); names.txt is a byproduct, so Ninja re-stats it: an unchanged name set
# rewrites no copy.
add_custom_command(
	OUTPUT "${OC_FWD_DIR}/names.stamp"
	BYPRODUCTS "${OC_FWD_NAMES}"
	COMMAND oc_fwd_attach scan "${ROOT_DIR}/Code" "${OC_FWD_NAMES}" "${OC_FWD_EXTRA}"
	COMMAND "${CMAKE_COMMAND}" -E touch "${OC_FWD_DIR}/names.stamp"
	DEPENDS oc_fwd_attach ${OC_FWD_SOURCES} "${OC_FWD_EXTRA}"
	COMMENT "fwd_attach: the names attached to the global module"
	VERBATIM)
add_custom_target(oc_fwd_names DEPENDS "${OC_FWD_DIR}/names.stamp")
set_target_properties(oc_fwd_names PROPERTIES FOLDER "_Deps")

# The copy of one module unit for `target` (each target its own: ScriptEditorSim compiles UI sources too), in out_var.
function(oc_fwd_attach_copy target source out_var)
	cmake_path(NORMAL_PATH source)
	file(RELATIVE_PATH rel "${ROOT_DIR}" "${source}")
	set(copy "${OC_FWD_DIR}/${target}/${rel}")
	add_custom_command(
		OUTPUT "${copy}"
		COMMAND oc_fwd_attach rewrite "${OC_FWD_NAMES}" "${source}" "${copy}"
		DEPENDS oc_fwd_attach "${source}" "${OC_FWD_NAMES}"
		VERBATIM)
	add_dependencies(${target} oc_fwd_names)
	set(${out_var} "${copy}" PARENT_SCOPE)
endfunction()

# ---- import std (libc++'s own std.cppm / std.compat.cppm) ----
add_library(oc_std STATIC)
target_sources(oc_std PUBLIC FILE_SET CXX_MODULES BASE_DIRS "${OC_LIBCXX_MODULES}"
	FILES "${OC_LIBCXX_MODULES}/std.cppm" "${OC_LIBCXX_MODULES}/std.compat.cppm")
# The engine's own flags: with any other flags CMake builds a second std BMI for the engine targets (oc_std@synth_0).
target_include_directories(oc_std PRIVATE "${OC_LIBCXX_MODULES}")
target_compile_options(oc_std PRIVATE ${COMPILE_OPTIONS} ${OC_VENDORED_HEADER_FLAGS})
set_target_properties(oc_std PROPERTIES FOLDER "_Deps" CXX_SCAN_FOR_MODULES ON)

# ---- Prebuilt-on-Windows libraries, built from their pinned upstream revision ----
function(oc_dep_settings target)
	target_compile_options(${target} PRIVATE "-march=x86-64-v3" "-w")
	set_target_properties(${target} PROPERTIES FOLDER "_Deps" CXX_SCAN_FOR_MODULES OFF)
endfunction()

file(GLOB OC_EASTL_SOURCES "${OC_EASTL_SRC}/source/*.cpp")
add_library(oc_eastl STATIC ${OC_EASTL_SOURCES})
target_include_directories(oc_eastl PUBLIC "${OC_VENDORED_INCLUDE}")
oc_dep_settings(oc_eastl)

add_library(oc_imgui STATIC
	"${OC_IMGUI_SRC}/imgui.cpp" "${OC_IMGUI_SRC}/imgui_draw.cpp" "${OC_IMGUI_SRC}/imgui_tables.cpp" "${OC_IMGUI_SRC}/imgui_widgets.cpp"
	"${OC_IMGUI_SRC}/backends/imgui_impl_null.cpp" "${OC_IMGUI_SRC}/backends/imgui_impl_sdl3.cpp" "${OC_IMGUI_SRC}/backends/imgui_impl_vulkan.cpp")
target_include_directories(oc_imgui PRIVATE "${ROOT_DIR}/Dependencies/Include/imgui" "${OC_VENDORED_INCLUDE}")
target_link_libraries(oc_imgui PUBLIC "-lSDL3" "-lvulkan")
oc_dep_settings(oc_imgui)

file(GLOB OC_BOX3D_SOURCES "${OC_BOX3D_SRC}/src/*.c")
add_library(oc_box3d STATIC ${OC_BOX3D_SOURCES})
target_include_directories(oc_box3d PRIVATE "${OC_BOX3D_SRC}/include" "${OC_BOX3D_SRC}/src")
set_target_properties(oc_box3d PROPERTIES C_STANDARD 17)
target_link_libraries(oc_box3d PUBLIC m)
oc_dep_settings(oc_box3d)

file(GLOB OC_MESHOPT_SOURCES "${OC_MESHOPTIMIZER_SRC}/src/*.cpp")
add_library(oc_meshoptimizer STATIC ${OC_MESHOPT_SOURCES})
oc_dep_settings(oc_meshoptimizer)

# ---- The Windows link names ----
function(oc_alias name)
	foreach(n ${name} ${name}d)
		if(NOT TARGET ${n})
			add_library(${n} INTERFACE)
			target_link_libraries(${n} INTERFACE ${ARGN})
		endif()
	endforeach()
endfunction()

# "-l<name>" and not the bare name: a bare name equal to the target's own name would link the target to itself.
oc_alias(EASTL oc_eastl)
oc_alias(imgui oc_imgui)
oc_alias(box3d oc_box3d)
oc_alias(meshoptimizer oc_meshoptimizer)
oc_alias(SDL3-static "-lSDL3")
oc_alias(vulkan-1 "-lvulkan")
oc_alias(assimp-vc143-mt "-lassimp")
oc_alias(zlibstatic "-lz")
oc_alias(zstd "-lzstd")
oc_alias(openxr_loader "-lopenxr_loader")
oc_alias(phonon "${OC_PHONON_LIB}/libphonon.so")
oc_alias(onnxruntime "${OC_ONNXRUNTIME_LIB}/libonnxruntime.so") # the GPU (CUDA) binary package, see Linux/flake.nix
oc_alias(glslang "-lglslang")
oc_alias(SPIRV "-lSPIRV")
oc_alias(glslang-default-resource-limits "-lglslang-default-resource-limits")
oc_alias(SPIRV-Tools "-lSPIRV-Tools")
oc_alias(SPIRV-Tools-opt "-lSPIRV-Tools-opt" "-lSPIRV-Tools")
oc_alias(shaderc "-lshaderc_shared")
oc_alias(MachineIndependent) # merged into libglslang on Linux
oc_alias(OSDependent)
oc_alias(GenericCodeGen)
oc_alias(Bcrypt "-lcrypto") # Network's Crypto.cpp: OpenSSL in place of CNG
foreach(winlib ntdll Winmm Setupapi Cfgmgr32 Version Imm32 Ws2_32 wintrust crypt32)
	oc_alias(${winlib})
endforeach()

# ---- Relink App when the dev shell's libraries change ----
# The nix wrapper passes the -L / runpath folders of the libraries through the environment (NIX_LDFLAGS), not the command
# line, so Ninja cannot see a flake change: App would keep the runpath of the old store paths. The stamp is rewritten only
# when NIX_LDFLAGS changes, and App's link depends on it.
set(OC_SHELL_STAMP "${CMAKE_BINARY_DIR}/nix-ldflags.stamp")
add_custom_target(oc_shell_stamp
	COMMAND sh -c "printf %s \"$NIX_LDFLAGS\" > \"$0.tmp\" && { cmp -s \"$0.tmp\" \"$0\" || mv \"$0.tmp\" \"$0\"; }" "${OC_SHELL_STAMP}"
	BYPRODUCTS "${OC_SHELL_STAMP}"
	VERBATIM)
set_target_properties(oc_shell_stamp PROPERTIES FOLDER "_Deps")
function(oc_relink_on_shell_change)
	add_dependencies(App oc_shell_stamp)
	set_property(TARGET App APPEND PROPERTY LINK_DEPENDS "${OC_SHELL_STAMP}")
endfunction()
cmake_language(DEFER CALL oc_relink_on_shell_change) # App is defined after this file

# ---- DLSS: libocngx.so (Linux/Include/ocngx.h) ----
# Built with the flake's GCC, not the engine's compiler: the NGX SDK's static loader needs libstdc++, which the shim links
# statically and hides. It lands next to App with the DLSS model, where Streamline.cpp looks for it (the place the Windows
# build copies the Streamline DLLs to). Without the SDK, App runs without DLSS.
if("$ENV{OC_NGX_SDK}" STREQUAL "" OR "$ENV{OC_NGX_CXX}" STREQUAL "")
	message(WARNING "OC_NGX_SDK / OC_NGX_CXX are not set: no DLSS (configure from inside `nix develop path:./Linux`)")
else()
	set(OC_NGX_SDK "$ENV{OC_NGX_SDK}")
	set(OC_NGX_OUT "${CMAKE_BINARY_DIR}/Code/App")
	file(GLOB OC_NGX_MODEL "${OC_NGX_SDK}/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.*")
	get_filename_component(OC_NGX_MODEL_NAME "${OC_NGX_MODEL}" NAME)
	add_custom_command(
		OUTPUT "${OC_NGX_OUT}/libocngx.so"
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${OC_NGX_OUT}"
		COMMAND "$ENV{OC_NGX_CXX}" -std=c++17 -O2 -fPIC -fvisibility=hidden -shared
			-Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers
			"-I${OC_NGX_SDK}/include" "-I${ROOT_DIR}/Dependencies/Include" "-I${ROOT_DIR}/Linux/Include"
			"${ROOT_DIR}/Linux/Ngx/ocngx.cpp" "${OC_NGX_SDK}/lib/Linux_x86_64/libnvsdk_ngx.a"
			-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--no-undefined -ldl
			-Wl,-rpath,/run/opengl-driver/lib # the driver's NGX core (libnvidia-ngx.so.1) on NixOS, with or without the dev shell
			-o "${OC_NGX_OUT}/libocngx.so"
		COMMAND "${CMAKE_COMMAND}" -E rm -f "${OC_NGX_OUT}/${OC_NGX_MODEL_NAME}"
		COMMAND "${CMAKE_COMMAND}" -E copy "${OC_NGX_MODEL}" "${OC_NGX_OUT}/${OC_NGX_MODEL_NAME}"
		COMMAND chmod u+w "${OC_NGX_OUT}/${OC_NGX_MODEL_NAME}" # the store's copy is read-only
		DEPENDS "${ROOT_DIR}/Linux/Ngx/ocngx.cpp" "${ROOT_DIR}/Linux/Include/ocngx.h"
		COMMENT "Building libocngx.so (DLSS)"
		VERBATIM)
	add_custom_target(oc_ngx DEPENDS "${OC_NGX_OUT}/libocngx.so")
	cmake_language(DEFER CALL add_dependencies App oc_ngx) # App is defined after this file
endif()
