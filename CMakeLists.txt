cmake_minimum_required (VERSION 3.14)

project(OctEngine CXX)

set(ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}")

# Helpers for the Code/ targets: global properties, source folders, and the per-target compile settings.

function(set_global prop val)
    set_property(GLOBAL PROPERTY ${prop} ${val})
endfunction()

function(get_global prop val)
    get_property(tmp GLOBAL PROPERTY ${prop})
    set(${val} ${tmp} PARENT_SCOPE)
endfunction()

function(append_global list_prop val)
    get_global(${list_prop} tmp)
    list(APPEND tmp ${val})
    set_global(${list_prop} "${tmp}")
endfunction()

function(group_sources_by_folder target)
    get_target_property(file_list ${target} SOURCES)
    set(last_dir "")
    foreach(file ${file_list})
        file(RELATIVE_PATH relative_file "${PROJECT_SOURCE_DIR}" ${file})
        get_filename_component(dir "${relative_file}" PATH)
        if (NOT "${dir}" STREQUAL "${last_dir}")
            if (files)
                source_group("${last_dir}" FILES ${files})
            endif (files)
            set(files "")
        endif (NOT "${dir}" STREQUAL "${last_dir}")
        set(files ${files} ${file})
        set(last_dir "${dir}")
    endforeach()
    if (files)
        source_group("${last_dir}" FILES ${files})
    endif (files)
endfunction()

function(apply_compile_settings target)
    get_target_property(type ${target} TYPE)
    if (${type} STREQUAL "SHARED_LIBRARY")
        target_compile_definitions(${target} PRIVATE   ${target}_EXPORTS)
        target_compile_definitions(${target} INTERFACE ${target}_IMPORTS)
    endif()

    set_target_properties(${PROJECT_NAME} PROPERTIES VS_GLOBAL_PublicModuleDirectories "${CMAKE_CURRENT_LIST_DIR}/Public")
    set_target_properties(${PROJECT_NAME} PROPERTIES VS_GLOBAL_AllProjectBMIsArePublic "false")
    set_target_properties(${PROJECT_NAME} PROPERTIES CXX_SCAN_FOR_MODULES true)

    if(MSVC) # the Windows .libs; on Linux the folder would only end up in the runpath
        target_link_directories(${PROJECT_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/Dependencies/Lib/")
    endif()
    target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_SOURCE_DIR}/Dependencies/Include/")

    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_options(${target} PRIVATE ${COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${LINK_OPTIONS})

    if(NOT MSVC)
        # Ninja needs every module interface in a CXX_MODULES file set (the VS generator finds them by itself), and
        # the nixpkgs headers of the libraries that link from nixpkgs must win over the vendored Windows copies.
        # Every module unit under Code/ compiles from its fwd_attach copy (Linux/Linux.cmake, oc_fwd_attach_copy).
        get_target_property(all_sources ${target} SOURCES)
        set(kept_sources "")
        set(interfaces "")
        foreach(source ${all_sources})
            set(module_unit FALSE)
            set(interface FALSE)
            if(source MATCHES "\\.(ixx|cpp)$" AND source MATCHES "^${ROOT_DIR}/Code/")
                file(READ "${source}" text)
                string(REGEX REPLACE "/\\*.*\\*/" "" text "${text}")
                if(text MATCHES "(^|\n)[^a-zA-Z/\n]*export[ \t]+module[ \t]") # [^a-zA-Z/\n]*: whitespace, or a UTF-8 BOM
                    set(module_unit TRUE)
                    set(interface TRUE)
                elseif(text MATCHES "(^|\n)[^a-zA-Z/\n]*module[ \t]+[A-Za-z_]")
                    set(module_unit TRUE)
                endif()
            endif()
            if(source MATCHES "\\.ixx$" AND NOT interface)
                # An .ixx with no module declaration (a parked, commented-out one) compiles to nothing on MSVC; Ninja
                # rejects it as a module source, so it leaves the target here.
                continue()
            endif()
            if(module_unit)
                oc_fwd_attach_copy(${target} "${source}" source)
            endif()
            if(interface)
                list(APPEND interfaces "${source}")
            else()
                list(APPEND kept_sources "${source}")
            endif()
        endforeach()
        set_property(TARGET ${target} PROPERTY SOURCES ${kept_sources})
        if(interfaces)
            # The copies' folder is a base folder of its own only when it is outside the repo (base folders may not nest).
            set(base_dirs "${ROOT_DIR}")
            cmake_path(IS_PREFIX ROOT_DIR "${OC_FWD_DIR}" NORMALIZE fwd_inside_root)
            if(NOT fwd_inside_root)
                list(APPEND base_dirs "${OC_FWD_DIR}")
            endif()
            target_sources(${target} PUBLIC FILE_SET CXX_MODULES BASE_DIRS ${base_dirs} FILES ${interfaces})
        endif()
        # Dependencies/Include becomes the vendored-header folder of Linux.cmake (a plain -I, so it keeps coming before
        # the nixpkgs -isystem folders; its headers count as system headers through OC_VENDORED_HEADER_FLAGS).
        get_target_property(include_dirs ${target} INCLUDE_DIRECTORIES)
        list(TRANSFORM include_dirs REPLACE "^${CMAKE_SOURCE_DIR}/Dependencies/Include/?$" "${OC_VENDORED_INCLUDE}")
        set_property(TARGET ${target} PROPERTY INCLUDE_DIRECTORIES ${include_dirs})
        target_include_directories(${target} BEFORE PRIVATE ${OC_LINUX_INCLUDES})
        target_compile_options(${target} PRIVATE ${OC_VENDORED_HEADER_FLAGS})
        target_link_libraries(${target} PUBLIC oc_std)
    endif()

    group_sources_by_folder(${target})

endfunction()

function(print_target_properties tgt)
    execute_process(COMMAND cmake --help-property-list OUTPUT_VARIABLE CMAKE_PROPERTY_LIST)
    STRING(REGEX REPLACE ";" "\\\\;" CMAKE_PROPERTY_LIST "${CMAKE_PROPERTY_LIST}")
    STRING(REGEX REPLACE "\n" ";" CMAKE_PROPERTY_LIST "${CMAKE_PROPERTY_LIST}")
    list(FILTER CMAKE_PROPERTY_LIST EXCLUDE REGEX "^LOCATION$|^LOCATION_|_LOCATION$")
    list(REMOVE_DUPLICATES CMAKE_PROPERTY_LIST)
    unset(CMAKE_WHITELISTED_PROPERTY_LIST)
    foreach(prop ${CMAKE_PROPERTY_LIST})
        if(prop MATCHES "^(INTERFACE|[_a-z]|IMPORTED_LIBNAME_|MAP_IMPORTED_CONFIG_)|^(COMPATIBLE_INTERFACE_(BOOL|NUMBER_MAX|NUMBER_MIN|STRING)|EXPORT_NAME|IMPORTED(_GLOBAL|_CONFIGURATIONS|_LIBNAME)?|NAME|TYPE|NO_SYSTEM_FROM_IMPORTED)$")
            list(APPEND CMAKE_WHITELISTED_PROPERTY_LIST ${prop})
        endif()
    endforeach(prop)
    if(NOT TARGET ${tgt})
        message("There is no target named '${tgt}'")
        return()
    endif()
    get_target_property(target_type ${tgt} TYPE)
    if(target_type STREQUAL "INTERFACE_LIBRARY")
        set(PROP_LIST ${CMAKE_WHITELISTED_PROPERTY_LIST})
    else()
        set(PROP_LIST ${CMAKE_PROPERTY_LIST})
    endif()
    foreach (prop ${PROP_LIST})
        string(REPLACE "<CONFIG>" "${CMAKE_BUILD_TYPE}" prop ${prop})
        get_property(propval TARGET ${tgt} PROPERTY ${prop} SET)
        if (propval)
            get_target_property(propval ${tgt} ${prop})
            message ("${tgt} ${prop} = ${propval}")
        endif()
    endforeach(prop)
endfunction()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "_Build")

# /GT (fiber-safe TLS): Threading's job fibers migrate between worker threads across a wait, so
# thread_local addresses must never be cached across calls anywhere job code can run.
#
# The next four trade away checks the engine's shape does not need. /GT is why the two /Zc: ones
# matter more here than in a normal build: it stops the TLS address from being cached across calls,
# so every guard those checks read is a fresh TLS lookup rather than a register.
#   /Gw                    one COMDAT per global, so /OPT:REF can drop unreferenced data (pairs with /GL)
#   /GS-                   no stack-cookie prologue/epilogue; a deliberate mitigation trade
#   /Zc:tlsGuards-         no per-ACCESS on-demand-init check on dynamically initialized thread_locals
#                          (the ~20 hot `thread_local oc::vector` scratch buffers in the entity pass,
#                          Npc/Structures and the Nav A*). Safe because all of it is static TLS in
#                          App.exe, which every thread initializes at creation; the runtime-compiled
#                          script DLLs are built by ScriptHost's own command line and keep their guards.
#   /Zc:threadSafeInit-    no epoch guard around function-local statics. THE ONE WITH TEETH: a local
#                          static first reached from two workers at once is now a race (half-built
#                          object, or the initializer running twice). A local static that job code can
#                          reach must be constant-initialized, or hoisted to namespace scope where
#                          InitSeg.h orders it and no per-access guard exists at all.
if(MSVC)
list(APPEND COMPILE_OPTIONS "/std:c++latest" "/Zc:__cplusplus" "/fp:fast" "/arch:AVX2" "/GT" "/MP" "$<$<NOT:$<CONFIG:DEBUG>>:/GL>" "/Oi" "/Ot" "/W4" "$<$<NOT:$<CONFIG:DEBUG>>:/Ob2>" "$<$<CONFIG:DEBUG>:/JMC>" "$<$<CONFIG:Debug>:/ZI>" "/Gw" "/GS-" "/Zc:tlsGuards-" "/Zc:threadSafeInit-")
list(APPEND LINK_OPTIONS "$<$<NOT:$<CONFIG:DEBUG>>:/LTCG>" "$<$<NOT:$<CONFIG:DEBUG>>:/INCREMENTAL:NO>" "$<$<CONFIG:Debug>:/INCREMENTAL>")

add_definitions(/FI"${ROOT_DIR}/Code/Core/Private/forceinclude.h"
	/wd4100 # unreferenced formal parameter
	/wd5260 # the constant variable 'ai_epsilon' has internal linkage in an included header file context, but external linkage in imported header unit context
	/wd5105 # macro expansion producing 'defined' has undefined behavior
	/wd4324 # structure was padded due to alignment specifier - deliberate cache-line alignment in Threading, re-fires in every importer
	/wd5311 # deprecated literal-operator-id form in EASTL's string.h (third-party), re-fires in every importer of Core
)
else()
	include(Linux/Linux.cmake) # clang + libc++ + Ninja; the same flags, translated
endif()

# Cooked/shipping build: compile the visual scripts straight INTO the engine (the App-Scripts target) so their
# ctx->* calls are whole-program-optimized and inlined against the engine thunks (non-Debug already builds /GL +
# /LTCG above), instead of the default runtime-compiled, hot-reloadable script DLLs. OFF for normal dev. NOTE:
# the .scr files must be regenerated once after enabling (the codegen wraps each script in a self-registering
# class) — this is a deliberate one-time shipping step, not a hot path.
option(SCRIPTS_STATIC "Compile visual scripts statically into the engine (cooked build) instead of runtime DLLs" ON)
if(SCRIPTS_STATIC)
	add_definitions(/DSCRIPTS_STATIC)
endif()

add_subdirectory(Code)

# One-command cooked build: the static-vs-DLL choice is configure-time (it changes which sources App-Scripts
# compiles), so a cooked build wants its own tree. This `cooked` target drives that from the normal tree —
# it configures + builds a sibling Build-Cooked/ with SCRIPTS_STATIC=ON, leaving this tree on hot-reload script
# DLLs. Build it on demand (it's EXCLUDE_FROM_ALL): `cmake --build Build --target cooked`, or pick "cooked" in the
# IDE. Output: Build-Cooked/Code/App/<Config>/App.exe. Only offered in the default tree (not recursively in the
# cooked one).
if(NOT SCRIPTS_STATIC)
	add_custom_target(cooked
		COMMAND ${CMAKE_COMMAND} -S "${ROOT_DIR}" -B "${ROOT_DIR}/Build-Cooked" -G "${CMAKE_GENERATOR}" -DSCRIPTS_STATIC=ON
		COMMAND ${CMAKE_COMMAND} --build "${ROOT_DIR}/Build-Cooked" --config $<CONFIG> --target App
		VERBATIM USES_TERMINAL
		COMMENT "Cooked build: configuring + building the statically-linked-scripts App in Build-Cooked/")
	set_target_properties(cooked PROPERTIES FOLDER "_Build" EXCLUDE_FROM_ALL TRUE)

	# Launch the cooked App from Visual Studio: set `run-cooked` as the Startup Project and hit F5 / Ctrl+F5. VS
	# runs the debugger command below (the cooked App.exe), and building it first cooks via the `cooked` dependency
	# (incremental — a no-op once Build-Cooked/ is up to date). Its own build step is a no-op so nothing launches
	# twice. From the command line, use `cmake --build Build --target cooked` then run the exe under Build-Cooked/.
	add_custom_target(run-cooked COMMAND ${CMAKE_COMMAND} -E true VERBATIM)
	add_dependencies(run-cooked cooked)
	set_target_properties(run-cooked PROPERTIES
		FOLDER "_Build"
		EXCLUDE_FROM_ALL TRUE
		VS_DEBUGGER_COMMAND "${ROOT_DIR}/Build-Cooked/Code/App/$<CONFIG>/App.exe"
		VS_DEBUGGER_WORKING_DIRECTORY "${ROOT_DIR}")
endif()

set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT "App")