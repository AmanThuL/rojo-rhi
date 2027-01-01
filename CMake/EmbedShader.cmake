# rojorhi_shader_target(<out_var>) sets <out_var> to the Tools/package_shaders.py target of this build: ROJORHI_BACKEND,
# or vulkan-sets for a sets build of vulkan (ROJORHI_VULKAN_BINDING). A caller that names its output directories by it
# never reads, after a change of either option, an output that another configuration wrote.
function(rojorhi_shader_target out_var)
    if(ROJORHI_BACKEND STREQUAL "vulkan" AND ROJORHI_VULKAN_BINDING STREQUAL "sets")
        set(${out_var} vulkan-sets PARENT_SCOPE)
    else()
        set(${out_var} "${ROJORHI_BACKEND}" PARENT_SCOPE)
    endif()
endfunction()

# rojorhi_embed_shader(<name> SLANGC <slangc> SOURCE <entry.slang> HEADER <header> LIBRARY_DIR <dir>
#                      [METAL_SDK <sdk>] [METAL_MIN_VERSION <major.minor>]) declares the
# custom target <name>, which packages one Slang entry file into the shader library of this build's
# rojorhi_shader_target, in <dir>, with Tools/package_shaders.py, and embeds that library in <header> as
# rojoRHI::embedded::k<stem>Library with Tools/embed_library.py, <stem> being the entry file's name without its
# extension. On metal4 it checks the generated metallib with CMake/Metal4KernelTarget.cmake before embedding, defaulting
# to macosx and ROJORHI_METAL_FLOOR (26.0), and packages again when the Metal compiler or the SDK that a configure finds
# changes (CMake/Metal4CompilerIdentity.cmake). The library and the header hold the bytes xmake's rojorhi.slang rule
# writes, so a source that includes the header compiles the same under both builds. SOURCE and HEADER are absolute
# paths, and a target that includes the header depends on <name>. Needs Python 3.9 or later.
function(rojorhi_embed_shader name)
    cmake_parse_arguments(PARSE_ARGV 1 shader "" "SLANGC;SOURCE;HEADER;LIBRARY_DIR;METAL_SDK;METAL_MIN_VERSION" "")
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    get_filename_component(tree "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    get_filename_component(stem "${shader_SOURCE}" NAME_WE)
    # package_shaders.py names a library <stem>.<backend>lib, vulkan's <stem>.vklib and a sets build's
    # <stem>.sets.vklib, and embed_library.py takes the backend as its format, as the xmake rule does. On metal4 the
    # packaging needs the Metal toolchain, which the backend needs to build anyway.
    rojorhi_shader_target(target)
    set(checker "")
    if(target STREQUAL "vulkan-sets")
        set(extension sets.vklib)
        # package_shaders.py runs it on each module of the sets binding.
        set(checker "${tree}/Tools/check_spirv_sets.py")
    elseif(target STREQUAL "vulkan")
        set(extension vklib)
    else()
        set(extension ${target}lib)
    endif()
    set(library "${shader_LIBRARY_DIR}/${stem}.${extension}")
    get_filename_component(header_dir "${shader_HEADER}" DIRECTORY)
    set(metal_args "")
    set(metal_check "")
    set(metal_check_command "")
    set(metal_identity "")
    if(target STREQUAL "metal4")
        set(metal_check "${tree}/CMake/Metal4KernelTarget.cmake")
        include("${metal_check}")
        set(metal_sdk macosx)
        if(shader_METAL_SDK)
            set(metal_sdk "${shader_METAL_SDK}")
            list(APPEND metal_args --metal-sdk "${shader_METAL_SDK}")
        endif()
        set(metal_min_version "${ROJORHI_METAL_FLOOR}")
        if(shader_METAL_MIN_VERSION)
            set(metal_min_version "${shader_METAL_MIN_VERSION}")
            list(APPEND metal_args --metal-min-version "${shader_METAL_MIN_VERSION}")
        endif()
        # A kept build folder holds a library of the compiler that packaged it, so the packaging depends on a file that
        # holds the identity of the compiler and SDK this configure finds, and a changed compiler or SDK packages again.
        # A call with the same SDK and floor as an earlier one in this configure reads nothing again, and each target
        # has a file of its own that only a change of the identity writes. The file is named by the target's name, every
        # character outside [A-Za-z0-9._-] replaced by "_", and the first 8 hex digits of the SHA-256 of the exact name,
        # so that names that differ only in case, or in the characters replaced, keep separate files on a
        # case-insensitive disk.
        string(REGEX REPLACE "[^A-Za-z0-9._-]" "_" metal_identity_name "${name}")
        string(SHA256 metal_identity_hash "${name}")
        string(SUBSTRING "${metal_identity_hash}" 0 8 metal_identity_hash)
        include("${tree}/CMake/Metal4CompilerIdentity.cmake")
        rojorhi_metal_compiler_identity(metal_identity NAME "embed-${metal_identity_name}-${metal_identity_hash}"
            SDK "${metal_sdk}" FLOOR "${metal_min_version}")
        # Keep unrelated .air files in shader_LIBRARY_DIR and remove the packaged library alongside a rejected metallib.
        set(metal_check_command
            COMMAND "${CMAKE_COMMAND}" "-DLIBRARY=${shader_LIBRARY_DIR}/${stem}.metallib"
                    "-DFLOOR=${metal_min_version}" "-DSDK=${metal_sdk}"
                    "-DREMOVE_AIRS=OFF" "-DREMOVE_ALSO=${library}" -P "${metal_check}")
    endif()
    # slangc loads DXC from beside itself to produce DXIL, so a replaced DXC packages again, as a replaced slangc does.
    set(compiler "${shader_SLANGC}")
    if(ROJORHI_BACKEND STREQUAL "d3d12")
        get_filename_component(compiler_dir "${shader_SLANGC}" DIRECTORY)
        foreach(dll dxcompiler.dll dxil.dll)
            if(EXISTS "${compiler_dir}/${dll}")
                list(APPEND compiler "${compiler_dir}/${dll}")
            endif()
        endforeach()
    endif()
    # The header and the library are both outputs, so a build writes either again when it is missing, with any
    # generator. embed_library.py leaves an unchanged header alone, so the header is touched: an output older than the
    # command's inputs would run the command on every build. A repackaging that changes no byte therefore recompiles
    # what includes the header once.
    add_custom_command(
        OUTPUT "${shader_HEADER}" "${library}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_LIBRARY_DIR}" "${header_dir}"
        COMMAND "${Python3_EXECUTABLE}" "${tree}/Tools/package_shaders.py"
                --slangc "${shader_SLANGC}" --module-dir "${tree}/Shaders/RojoRHI"
                --target ${target} ${metal_args} --out "${shader_LIBRARY_DIR}" "${shader_SOURCE}"
        ${metal_check_command}
        COMMAND "${Python3_EXECUTABLE}" "${tree}/Tools/embed_library.py"
                --out "${shader_HEADER}" --format ${ROJORHI_BACKEND} --library "${stem}=${library}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${shader_HEADER}"
        DEPENDS "${shader_SOURCE}" "${tree}/Shaders/RojoRHI/RojoRHI.slang" ${compiler}
                "${tree}/Tools/package_shaders.py" "${tree}/Tools/shader_library.py"
                "${tree}/Tools/metal_readonly_buffers.py" "${tree}/Tools/metal_wave_entries.py"
                "${tree}/Tools/embed_library.py" ${checker} ${metal_check} ${metal_identity}
        COMMENT "Packaging ${stem}.slang for ${target}"
        VERBATIM)
    add_custom_target(${name} DEPENDS "${shader_HEADER}" "${library}")
endfunction()
