-- The backends' own kernels, compiled at build time and embedded in the library as bytes. A target opts in with one rule and
-- its own add_files; only the backend the rule serves does, so another build never reads the kernels and needs none of the
-- toolchain. Two rules live here:
--
--   rojorhi.metal4_kernels  MSL -> AIR -> one .metallib for the Metal 4 backend, from add_files("<dir>/*.metal")
--   rojorhi.d3d12_kernels   HLSL -> one signed DXIL container per file for the D3D12 backend, from add_files("<dir>/*.hlsl")
--
-- rojorhi.metal4_kernels compiles each .metal file to <builddir>/rojorhi/Metal4Kernels/<name>.air, links the AIR files into
-- Metal4Kernels.metallib there, and writes its bytes to <builddir>/rojorhi/Metal4KernelLibrary.h as
-- `rojoRHI::metal4::kKernelLibrary`. Without a Metal toolchain the build fails: the backend cannot run without its kernels.
-- The kernels target macOS 26, the backend's floor (xmake/metal_compiler.lua). Before the header is written, the library,
-- linked by this build or kept from an earlier one, must state that target in its own header, or the build fails and
-- removes it and the record, so the next build compiles every kernel again. The version the header states is that of the
-- first AIR file, and one command compiles them all.
--
-- rojorhi.d3d12_kernels compiles each .hlsl file with the DXC the target value `rojorhi.dxc` names (an absolute path, since
-- the project root differs between this component and a host that mounts it) as a cs_6_6 kernel with entry `main`, HLSL 2021
-- and warnings as errors, to <builddir>/rojorhi/D3D12Kernels/<name>.dxil. DXC signs the container through the dxil.dll beside
-- it. The bytes of each file go to <builddir>/rojorhi/D3D12KernelLibrary.h as `rojoRHI::d3d12::k<name>Kernel`. A missing DXC
-- fails the build, naming `xmake setup`, which fetches the pinned one. A DXC newer than a .dxil, as a new pin brings, compiles
-- that kernel again.
--
-- In both rules the flags do not depend on the build mode, because Debug and Release share these outputs. A header is
-- rewritten only when its content changes, so an unchanged kernel recompiles no C++. The work runs in before_build so the
-- header exists before the target's C++ compiles. Each step is skipped while its output is newer than its inputs and this
-- file.
--
-- rojorhi.metal4_kernels also asks for the Metal compiler on every build (xmake/metal_compiler.lua says what names it).
-- Metal4Kernels.compiler beside the outputs records the one that built them, and the floor, and is written once the
-- library and the header are complete: a missing or different record removes every AIR file there and the library, so
-- another compiler or floor compiles every kernel again. Each output is built under Metal4Kernels/.partial/ and moved
-- into place, so a step cut short leaves none under its own name. After a link the header's content is compared,
-- whatever the times say.

-- Script scope does not see this file's locals, so the helpers live inside the callback.
rule("rojorhi.metal4_kernels")
    set_extensions(".metal")

    on_load(function (target)
        target:add("includedirs", path.join("$(builddir)", "rojorhi"))
    end)

    before_build(function (target)
        import("core.project.config")
        local batch = target:sourcebatches()["rojorhi.metal4_kernels"]
        local sources = table.unique(table.wrap(batch and batch.sourcefiles))
        table.sort(sources)
        if #sources == 0 then
            os.raise("rojorhi.metal4_kernels: target '%s' has no .metal kernel files", target:name())
        end

        local rulefile = path.join(os.scriptdir(), "kernels.lua")
        local outdir = path.join(config.builddir(), "rojorhi", "Metal4Kernels")
        local library = path.join(outdir, "Metal4Kernels.metallib")
        local header = path.join(config.builddir(), "rojorhi", "Metal4KernelLibrary.h")
        os.mkdir(outdir)

        local function stale(output, inputs)
            if not os.isfile(output) then
                return true
            end
            local mtime = os.mtime(output)
            for _, input in ipairs(inputs) do
                if os.mtime(input) > mtime then
                    return true
                end
            end
            return false
        end

        -- The list of kernel files is an input of the link, so adding or removing one relinks the library. A changed list
        -- or a compile removes the library, since whole-second times can miss either.
        local list = path.join(outdir, "Metal4Kernels.list")
        local names = table.concat(sources, "\n") .. "\n"
        if not os.isfile(list) or io.readfile(list) ~= names then
            os.rm(library)
            io.writefile(list, names)
        end

        -- The record goes first and comes back last, so a build stopped in between starts over.
        local metal = import("metal_compiler", {rootdir = os.scriptdir()})
        local compiler = metal()
        local record = path.join(outdir, "Metal4Kernels.compiler")
        local reset = not os.isfile(record) or io.readfile(record) ~= compiler
        if reset then
            os.rm(record)
            os.rm(path.join(outdir, "*.air"))
            os.rm(library)
        end
        -- `write` receives a path of the output's own name, which the metallib's bytes depend on.
        local partial = path.join(outdir, ".partial")
        os.mkdir(partial)
        local function staged(output, write)
            local staging = path.join(partial, path.filename(output))
            os.rm(output)
            os.rm(staging)
            write(staging)
            os.mv(staging, output)
        end

        local airs = {}
        for _, source in ipairs(sources) do
            local air = path.join(outdir, path.basename(source) .. ".air")
            if stale(air, {source, rulefile}) then
                cprint("${color.build.object}metal %s", source)
                os.rm(library)
                staged(air, function (staging)
                    os.vrunv("xcrun", {"-sdk", "macosx", "metal", "-std=metal4.0", metal.minimum_flag(), "-c", source,
                                       "-o", staging})
                end)
            end
            table.insert(airs, air)
        end
        -- A metallib starts with `MTLB`, names its target OS at byte 11, 0x81 for macOS, and holds the version of it
        -- at bytes 12 to 15, major then minor, little-endian; the bytes are counted from 0. Without its record the
        -- next build compiles every kernel, so a rejected library or AIR file does not stay.
        local function require_floor()
            local head = io.readfile(library, {encoding = "binary"}):sub(1, 16)
            local found = "no metallib header"
            if #head == 16 and head:sub(1, 4) == "MTLB" then
                local system = head:byte(12) == 0x81 and "macOS" or format("OS 0x%02x", head:byte(12))
                found = format("%s %d.%d", system, head:byte(13) + 256 * head:byte(14),
                               head:byte(15) + 256 * head:byte(16))
            end
            if found ~= "macOS " .. metal.floor() then
                os.rm(record)
                os.rm(library)
                os.raise("rojorhi.metal4_kernels: %s targets %s, not %s", library, found, "macOS " .. metal.floor())
            end
        end
        local linked = stale(library, table.join(airs, {list, rulefile}))
        if linked then
            cprint("${color.build.object}metallib %s", library)
            staged(library, function (staging)
                os.vrunv("xcrun", table.join({"-sdk", "macosx", "metallib"}, airs, {"-o", staging}))
            end)
        end
        require_floor()

        if linked or stale(header, {library, rulefile}) then
            local bytes = io.readfile(library, {encoding = "binary"})
            local lines = {"// Generated by rojorhi.metal4_kernels from the Metal 4 backend's kernels; do not edit.",
                           "#pragma once", "", "namespace rojoRHI::metal4 {",
                           "    /// The backend's kernel library, a metallib of every kernel.",
                           "    inline constexpr unsigned char kKernelLibrary[] = {"}
            local row = {}
            for i = 1, #bytes do
                table.insert(row, format("0x%02x,", bytes:byte(i)))
                if #row == 24 or i == #bytes then
                    table.insert(lines, "        " .. table.concat(row, " "))
                    row = {}
                end
            end
            table.insert(lines, "    };")
            table.insert(lines, "} // namespace rojoRHI::metal4")
            local content = table.concat(lines, "\n") .. "\n"
            -- Unchanged bytes leave the header and its time alone, which would otherwise recompile its includer; the
            -- comparison then repeats on each build until the library changes again, a read of a few kilobytes.
            if not os.isfile(header) or io.readfile(header) ~= content then
                staged(header, function (staging) io.writefile(staging, content) end)
            end
        end
        if reset then
            io.writefile(record, compiler)
        end
    end)

-- Script scope does not see this file's locals, so the helpers live inside the callback.
rule("rojorhi.d3d12_kernels")
    set_extensions(".hlsl")

    on_load(function (target)
        target:add("includedirs", path.join("$(builddir)", "rojorhi"))
    end)

    before_build(function (target)
        import("core.project.config")
        local batch = target:sourcebatches()["rojorhi.d3d12_kernels"]
        local sources = table.unique(table.wrap(batch and batch.sourcefiles))
        table.sort(sources)
        if #sources == 0 then
            os.raise("rojorhi.d3d12_kernels: target '%s' has no .hlsl kernel files", target:name())
        end
        local dxc = target:values("rojorhi.dxc")
        if not dxc then
            os.raise("rojorhi.d3d12_kernels: target '%s' sets no rojorhi.dxc, the path of the DXC that compiles its kernels",
                     target:name())
        end

        local rulefile = path.join(os.scriptdir(), "kernels.lua")
        local outdir = path.join(config.builddir(), "rojorhi", "D3D12Kernels")
        local header = path.join(config.builddir(), "rojorhi", "D3D12KernelLibrary.h")
        os.mkdir(outdir)

        local function require_dxc()
            if not os.isfile(dxc) then
                os.raise("rojorhi.d3d12_kernels: %s is missing, which the d3d12 backend needs to compile its kernels; run "
                         .. "`xmake setup`", dxc)
            end
        end
        local function stale(output, inputs)
            if not os.isfile(output) then
                return true
            end
            local mtime = os.mtime(output)
            for _, input in ipairs(inputs) do
                if os.mtime(input) > mtime then
                    return true
                end
            end
            return false
        end

        -- The list of kernel files is an input of the header, so adding or removing one rewrites it.
        local list = path.join(outdir, "D3D12Kernels.list")
        local names = table.concat(sources, "\n") .. "\n"
        if not os.isfile(list) or io.readfile(list) ~= names then
            io.writefile(list, names)
        end

        local kernels = {}
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            if not name:match("^[%a_][%w_]*$") then
                os.raise("rojorhi.d3d12_kernels: %s does not name a C++ identifier, which its kernel's array is named after",
                         source)
            end
            local dxil = path.join(outdir, name .. ".dxil")
            if stale(dxil, {source, rulefile, dxc}) then
                require_dxc()
                cprint("${color.build.object}dxc %s", source)
                os.vrunv(dxc, {"-T", "cs_6_6", "-E", "main", "-HV", "2021", "-WX", "-Fo", dxil, source})
            end
            table.insert(kernels, {name = name, dxil = dxil})
        end

        local inputs = {list, rulefile}
        for _, kernel in ipairs(kernels) do
            table.insert(inputs, kernel.dxil)
        end
        if stale(header, inputs) then
            local lines = {"// Generated by rojorhi.d3d12_kernels from the D3D12 backend's kernels; do not edit.",
                           "#pragma once", "", "namespace rojoRHI::d3d12 {"}
            for _, kernel in ipairs(kernels) do
                local bytes = io.readfile(kernel.dxil, {encoding = "binary"})
                table.insert(lines, format("    /// The signed DXIL of Kernels/%s.hlsl.", kernel.name))
                table.insert(lines, format("    inline constexpr unsigned char k%sKernel[] = {", kernel.name))
                local row = {}
                for i = 1, #bytes do
                    table.insert(row, format("0x%02x,", bytes:byte(i)))
                    if #row == 24 or i == #bytes then
                        table.insert(lines, "        " .. table.concat(row, " "))
                        row = {}
                    end
                end
                table.insert(lines, "    };")
            end
            table.insert(lines, "} // namespace rojoRHI::d3d12")
            local content = table.concat(lines, "\n") .. "\n"
            -- Unchanged bytes leave the header and its time alone, which would otherwise recompile its includer.
            if not os.isfile(header) or io.readfile(header) ~= content then
                io.writefile(header, content)
            end
        end
    end)

-- The benchmark's hand-written Slang uses its own file rule so rojorhi.slang only sees the RojoRHI entries.
-- Publish raw modules beside the executable, where the native arm already looks for them.
rule("rojorhi.vulkan_kernels")
    before_build(function (target)
        import("core.project.config")
        local batch = target:sourcebatches()["rojorhi.vulkan_kernels"]
        local sources = table.unique(table.wrap(batch and batch.sourcefiles))
        table.sort(sources)
        if #sources == 0 then
            os.raise("rojorhi.vulkan_kernels: target '%s' has no .slang kernel files", target:name())
        end
        local slangc = target:values("rojorhi.vulkan_slangc")
        if not slangc or not os.isfile(slangc) then
            os.raise("rojorhi.vulkan_kernels: missing the fetched slangc (%s); run `xmake setup`", slangc or "path unset")
        end

        local rulefile = path.join(os.scriptdir(), "kernels.lua")
        local outdir = path.join(config.builddir(), "rojorhi", "VulkanKernels")
        local partial = path.join(outdir, ".partial")
        local shaders = path.join(target:targetdir(), "Shaders")
        os.mkdir(partial)
        os.mkdir(shaders)

        local owners = {}
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            local key = name:lower()
            if owners[key] then
                os.raise("rojorhi.vulkan_kernels: '%s' and '%s' share output basename '%s'", owners[key], source, name)
            end
            owners[key] = source
        end

        -- Slang infers these additional capabilities for the sampled-texture kernels.
        local sampling_capabilities = "spvDescriptorHeapEXT+SPV_KHR_non_semantic_info+SPV_GOOGLE_user_type"
                                   .. "+spvDerivativeControl+spvImageQuery+spvImageGatherExtended"
                                   .. "+spvSparseResidency+spvMinLod+spvFragmentFullyCoveredEXT"
        for _, source in ipairs(sources) do
            local name = path.basename(source) .. ".spv"
            local output = path.join(outdir, name)
            local mtime = os.isfile(output) and os.mtime(output) or nil
            if not mtime or mtime < os.mtime(source) or mtime < os.mtime(rulefile) or mtime < os.mtime(slangc) then
                local staging = path.join(partial, name)
                local samples = name == "BenchSamplesFixed.spv" or name == "BenchSamplesTable.spv"
                local capabilities = samples and sampling_capabilities or "spvDescriptorHeapEXT"
                os.rm(staging)
                cprint("${color.build.object}slangc %s", source)
                os.vrunv(slangc, {source, "-target", "spirv", "-profile", "spirv_1_6", "-entry", "main", "-stage", "compute",
                                  "-fvk-use-scalar-layout", "-fvk-use-entrypoint-name", "-capability", capabilities,
                                  "-warnings-as-errors", "all", "-o", staging})
                os.rm(output)
                os.mv(staging, output)
            end
            os.cp(output, path.join(shaders, name), {copy_if_different = true})
        end
    end)
