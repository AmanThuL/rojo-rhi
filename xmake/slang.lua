-- Slang -> MSL, SPIR-V, HLSL, a Null shader library and, where the host can, .metallib and DXIL for the shader
-- entry files of a target in the new interface tree. This comment is the rule's consumer interface. A target opts
-- in with add_rules("rojorhi.slang") plus add_files(<entry files>), and sets these values. Every path value is
-- truly absolute, because the project root differs between this component's own root and a host that mounts it,
-- and target:values() expands no `$(projectdir)` or other variable: build each path from os.scriptdir(), as
-- path.join(os.scriptdir(), "Shaders/Modules").
--
--   slang.slangc         required: the pinned Slang compiler (slangc.exe on Windows)
--   slang.moduledir      required: RojoRHI's Shaders/RojoRHI, passed first as -I; its grandparent locates
--                        xmake/slang.lua and Tools/
--   slang.includedirs    optional: directories of shared modules, passed as -I after moduledir in the given
--                        order and scanned for staleness; each must be an existing absolute directory.
--                        rojorhi.shader_layout honours them too
--   slang.embed          optional: a bare header file name, such as "ImGuiShaders.h", never a path; the header
--                        is written into the generated header directory below. Renaming it leaves the header
--                        of the old name there until the build directory is cleaned
--   slang.embed_files    optional: basenames of the entry files to embed; default every entry file
--   slang.precise_files  optional: basenames of the entry files compiled with precise floating point, exactly
--                        as add_files names them minus `.slang`; default none. Every entry of a named file
--                        gets Slang `-fp-mode precise` on every target, DXIL also DXC's `-Gis` and the
--                        metallib `-fno-fast-math -ffp-contract=off`. A name that is not an entry file of
--                        the target fails the build before any compile
--   slang.sets           optional: true also compiles every entry file for the module's sets lowering
--                        (ROJORHI_TARGET_SPIRV_SETS, without spvDescriptorHeapEXT) to <name>.sets.spv, and each
--                        entry of a file of several alone to <name>.<entry>.sets.spv, and checks each module with
--                        Tools/check_spirv_sets.py; a module that fails fails the build. Only a sets build's library,
--                        <name>.sets.vklib, holds them
--
-- Inputs: every add_files input declares at least one [shader("<stage>")] entry outside comments, or the build
-- fails; shared modules are reached through slang.includedirs, never listed. Outputs are flat, so basenames are
-- unique case-insensitively, no two entry files write one output name (a file of several entries writes
-- <name>.<entry>.dxil, which a file named <name>.<entry> also writes), and no entry is named `main` (the MSL compile
-- would rename it). Basenames are checked per target only, so two targets sharing a targetdir must not reuse an
-- entry basename.
--
-- Outputs land in <targetdir>/Shaders/, per entry file <name>: <name>.metal, <name>.metal.json (the reflection of
-- the MSL compile), <name>.spv (and <name>.<entry>.spv, each entry alone, for a file of several entries),
-- <name>.vklib, <name>.hlsl and <name>.nulllib on every host; <name>.metallib and <name>.metal4lib with the Metal
-- toolchain; <name>.dxil (or <name>.<entry>.dxil for a file of several entries) and <name>.d3d12lib with a DXC
-- beside slangc. A d3d12 configure requires DXIL and fails without that DXC. Tools/shader_library.py packages each
-- library from the reflection: the .metal4lib is the metallib behind a text header with the
-- ROJORHI_SHADER_ABI_VERSION stamp and each entry's stage and threadgroup size (read from the file's SPIR-V module),
-- the .d3d12lib the same around each entry's signed DXIL (with its size read from PSV0, or the SPIR-V module when PSV0
-- cannot tell it), the .vklib the same around each entry's SPIR-V module, compiled alone, with a `drawid` line naming
-- the entries that read DrawIndex, and the .nulllib the text header alone (a compute entry's size from the file's
-- SPIR-V module, so it may differ from a .d3d12lib's), with the .vklib's `drawid` line, which the Null backend loads;
-- the .d3d12lib's `drawid` line is read from each entry's PSV0 (chapter 05 part 4); the .metal4lib carries a
-- `noposition` line for each vertex entry that returns nothing in the MSL (chapter 05 part 6); every library
-- carries a `colorreads` line for each fragment entry taking `[[color(i)]]` inputs in the MSL (chapter 05 part 5); the
-- .nulllib's packaging warns, on every host, of a mesh vertex output that no fragment
-- stage can read on Metal 4 (chapter 05 part 3). SPIR-V compiles with `-capability spvDescriptorHeapEXT`, so it
-- binds through the two descriptor heaps and holds no descriptor set or binding. Under slang.sets the build also
-- writes the sets lowering's <name>.sets.spv and <name>.<entry>.sets.spv, on every host. Metallibs target the
-- macOS 26 deployment floor. Where an entry of a file of several would not get its own lane count or lane index in
-- that .metal, which the pinned Slang declares on the first entry that reads it alone, Tools/metal_wave_entries.py
-- replaces the .metal by each entry compiled alone, in a namespace of its own; the reflection stays the whole file's.
-- Tools/metal_readonly_buffers.py then rewrites each .metal before anything reads it, restoring `const` on the four
-- reserved ByteAddressBuffers that the pinned Slang (2026.14.1) lowers to a writable `uint32_t device*`, which makes
-- the Metal compiler warn on every non-void vertex function, and failing the build on any other writable
-- `[[buffer(N)]]` parameter; a Slang pin bump must re-prove it.
-- A 16-bit stage input or output refuses a Vulkan library. A vulkan configure fails on it. Any other warns, writes
-- no <name>.vklib, removes an earlier build's <name>.vklib and <name>.sets.vklib, leaves an empty
-- <name>.vklib.refused, so that a build with nothing changed packages nothing, and builds the other libraries.
-- Requirements: Python 3 on every host (python3, else python, on PATH), the Metal toolchain for metallibs, a DXC
-- for DXIL.
--
-- Generated headers land in $(builddir)/rojorhi/<target>/, which the rule adds to that target's include path
-- only, and are rewritten only when their text changes, so a no-op build recompiles nothing:
--
--   ShaderList.h     `kConformanceShaders`, the entry basenames sorted, for a test to enumerate, with
--                    `kMetalLibrariesBuilt` and `kD3D12LibrariesBuilt` saying whether the .metal4lib and
--                    .d3d12lib files exist, and `kNullLibrariesBuilt`, always true
--   <slang.embed>    namespace rojoRHI::embedded holding `inline constexpr std::byte k<Name>Library[]` for
--                    each embedded entry file: the configured backend's library (metal4 .metal4lib, d3d12
--                    .d3d12lib, null .nulllib), written by Tools/embed_library.py, ready for
--                    Device::loadShaderLibrary. A library the build did not produce fails the build. The
--                    embed step runs on every build, so a backend switch takes effect, and rewrites the
--                    header only when its text changes.
--
-- Any failed compile fails the build with the compiler's own output, and a successful compile's warnings,
-- `metal`'s included, are printed.
--
-- Rule "rojorhi.shader_layout", declared below, checks C++ struct layouts against the reflection of a probe.
--
-- The work runs in before_build so the generated headers exist before the target's C++ compiles. Each output is
-- skipped while it is newer than every entry, every module under moduledir and slang.includedirs, the compiler
-- and this rule. A shader library is also rebuilt when its metallib or DXIL, MSL, reflection, SPIR-V or the packaging
-- tool is newer. Each entry file's compile policy (the target's full name, namespace included, the compiler's
-- path and version, the -I directories in order, the Metal compiler and macOS SDK where the Metal toolchain
-- probe passed, whether the DXIL probe passed, the names and SHA-256 hashes of dxcompiler and dxil where the DXIL
-- probe passed (`unknown` for a missing library, or for the whole line where neither is found beside slangc on
-- Windows or in `../lib` of the resolved slangc on Linux and macOS; a library path variable can still name another
-- copy, which the record does not see), the content of the three scripts that shape a library's bytes, the sets
-- flags where the sets modules are compiled, and the precision flags) is recorded in <name>.precision: a record
-- that is missing or names another policy removes every name the file writes first, so a changed policy, a Metal
-- compiler replaced by an Xcode update, a replaced DXC or a probe that flips between builds rebuilds the whole file
-- under one policy, even when the build that changed it failed partway. The first build after the record was
-- introduced, or after it gained the probes, the target, the outputs, the Metal compiler, the scripts or the DXC
-- libraries (DXIL builds only), rebuilds every file once. xmake/metal_compiler.lua says what names that compiler.
--
-- The record also lists, one `output` line each, the outputs of the file. Before a file's first compile its
-- record lists what the build writes and what it still owns of the last listing, starting `pending` under a
-- changed policy so that a failed build resets the file again, and it is rewritten after each output is
-- published, so every published output is listed and never newer than its record. After the file's last
-- compile the record lists exactly its outputs. A record is written under Shaders/.partial/ and moved into
-- place, and only its lines that end in a newline are read.
--
-- Before any compile, and before the DXIL probe, every record of this target has each output it owns removed that no
-- current entry file writes, and the record of a file that is no longer an entry file goes with them, so a removed
-- entry's DXIL and a deleted file's outputs go. A record owns a listed output only while the output is no newer than
-- the record: one written since came from another producer, such as another rule or target writing into Shaders/, and
-- is kept. Names compare folded on macOS and Windows hosts and exactly elsewhere. A record naming no target, as written
-- before outputs were listed, or another target is left alone, with the files it names, so a target that is renamed
-- leaves its old records and outputs in place for good. Each compiler and packaging step, the DXIL probe included,
-- writes into Shaders/.partial/ and its output is moved into place only when it succeeds, so no step that fails or is
-- cut short leaves an output. Two limits remain. Times are whole seconds, so a file another producer writes in the same
-- second as a record reads as that record's and can be removed. A build stopped between moving an output into place and
-- rewriting its record leaves the output newer than the record, so it is kept for good: a leak, never a wrong removal.

-- Script scope does not see this file's locals, so the helpers live inside the callback.
rule("rojorhi.slang")
    set_extensions(".slang")

    on_load(function (target)
        target:add("includedirs", path.join("$(builddir)", "rojorhi", target:name()))
    end)

    before_build(function (target)
        import("core.project.config")
        import("lib.detect.find_program")
        -- Entry points of a source file, read from its [shader("stage")] attributes with comments removed.
        -- Each result is {name = <function>, stage = <stage>}. A file with several attributes compiles every
        -- entry; a file with none is not an entry file and fails the build before any compile.
        local function entry_points(source)
            local text = io.readfile(source):gsub("/%*.-%*/", ""):gsub("//[^\n]*", "")
            local entries = {}
            local init = 1
            while true do
                local first, last, stage = text:find("%[%s*shader%s*%(%s*\"(%w+)\"%s*%)%s*%]", init)
                if not first then break end
                -- After the attribute come further bracketed attributes, then the declaration: the return
                -- type, which may hold spaces (`vector<float, 4>`), and the function name, the identifier
                -- right before the first `(`.
                local tail = text:sub(last + 1)
                local stripped = tail:gsub("^%s*%b[]", "")
                while stripped ~= tail do
                    tail = stripped
                    stripped = tail:gsub("^%s*%b[]", "")
                end
                local declaration = tail:match("^([^(;{}]*)%(")
                local name = declaration and declaration:match("%S%s+([%a_][%w_]*)%s*$")
                if not name then
                    os.raise("rojorhi.slang: no function declaration (return type, name, `(`) follows the "
                             .. "[shader(\"%s\")] attribute in %s", stage, source)
                end
                table.insert(entries, {name = name, stage = stage})
                init = last + 1
            end
            return entries
        end

        -- Runs `program` (slangc, xcrun or Python) and raises with its own output, under `label`, when it
        -- fails. `stdout_file` captures standard output into a file, which is how the HLSL target delivers
        -- every entry point of a file in one text. Returns whether it succeeded plus the error text, when
        -- `soft` asks to handle the failure. A successful run's own warnings are printed, not hidden.
        local function run_tool(program, label, args, stdout_file, soft)
            local errfile = os.tmpfile()
            local ok = try {function ()
                os.execv(program, args, {stdout = stdout_file, stderr = errfile})
                return true
            end}
            local err = os.isfile(errfile) and io.readfile(errfile) or ""
            os.tryrm(errfile)
            if not ok and not soft then
                if stdout_file then os.tryrm(stdout_file) end
                os.raise("rojorhi.slang: %s failed for %s\n%s", label, table.concat(args, " "), err)
            end
            if ok and not soft and err:find("%S") then
                cprint("${yellow}%s", err)
            end
            return ok and true or false, err
        end

        -- Python 3 runs the packaging tools. Windows installs from python.org ship python.exe and no
        -- python3.exe, so `python` is the fallback; the check rejects a Python 2 and the Windows Store stub.
        local python_check = {"-c", "import sys; sys.exit(sys.version_info[0] < 3)"}
        local python = find_program("python3", {check = python_check})
                       or find_program("python", {check = python_check})
        if not python then
            os.raise("rojorhi.slang: no Python 3 found as python3 or python on PATH")
        end

        local moduledir = assert(target:values("slang.moduledir"),
                                 "rojorhi.slang: set_values(\"slang.moduledir\", <dir>)")
        local slangc = assert(target:values("slang.slangc"),
                              "rojorhi.slang: set_values(\"slang.slangc\", <slangc>)")
        assert(os.isfile(slangc), format("rojorhi.slang: %s is missing; run `xmake setup`", slangc))
        local includedirs = table.wrap(target:values("slang.includedirs"))
        for _, dir in ipairs(includedirs) do
            if not path.is_absolute(dir) or not os.isdir(dir) then
                os.raise("rojorhi.slang: slang.includedirs entry '%s' is not an existing absolute directory", dir)
            end
        end

        -- Layout probes (see rojorhi.shader_layout) have no entry point of their own to ship, so they are not
        -- conformance shaders.
        local probes = {}
        for _, probe in ipairs(table.wrap(target:values("slang.layout_probe"))) do
            probes[path.absolute(probe)] = true
        end
        local batch = target:sourcebatches()["rojorhi.slang"]
        local sources = {}
        for _, source in ipairs(table.unique(table.wrap(batch and batch.sourcefiles))) do
            if not probes[path.absolute(source)] then
                table.insert(sources, source)
            end
        end
        table.sort(sources)

        if #sources == 0 then
            os.raise("rojorhi.slang: target '%s' has no .slang entry files", target:name())
        end

        -- Outputs are flat while sources may be nested, and the default macOS file system folds
        -- case, so two entries sharing a basename would overwrite each other's artifacts.
        local names, owners = {}, {}
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            local key = name:lower()
            if owners[key] then
                os.raise("rojorhi.slang: '%s' and '%s' share output basename '%s'",
                         owners[key], source, name)
            end
            owners[key] = source
            table.insert(names, name)
        end

        -- Every input is an entry file; a shared module listed by mistake would compile to empty outputs.
        local entries_of = {}
        for _, source in ipairs(sources) do
            entries_of[source] = entry_points(source)
            if #entries_of[source] == 0 then
                os.raise("rojorhi.slang: %s declares no [shader(\"...\")] entry point; pass only entry files to "
                         .. "add_files and reach shared modules through slang.includedirs", source)
            end
        end

        -- Precision belongs to an entry file, so a name must be one of this target's entry files, as for embedding.
        local precise = {}
        local entry_names = {}
        for _, name in ipairs(names) do
            entry_names[name] = true
        end
        for _, name in ipairs(table.wrap(target:values("slang.precise_files"))) do
            if not entry_names[name] then
                os.raise("rojorhi.slang: slang.precise_files names '%s', which is not an entry file of target '%s'",
                         tostring(name), target:name())
            end
            precise[name] = true
        end

        -- Metallibs and the shader libraries around them need the Metal toolchain, which only macOS has.
        local has_metal = is_host("macosx") and try {function ()
            os.runv("xcrun", {"-f", "metal"}); return true
        end}
        if has_metal then
            cprint("${green}slang: metallib enabled (xcrun metal)")
        elseif is_host("macosx") then
            cprint("${yellow}slang: metallib skipped, `xcrun -f metal` found no Metal toolchain")
        else
            cprint("${yellow}slang: metallib skipped, the host is not macOS")
        end

        -- Anything a compile reads: the entries, every module under each -I directory, the compiler, and this rule
        -- for its flags, and the two tools that rewrite its MSL. The rule sits in xmake/ beside Shaders/, as Tools/
        -- does.
        local root = path.directory(path.directory(moduledir))
        local rule_file = path.join(root, "xmake", "slang.lua")
        assert(os.isfile(rule_file), format("rojorhi.slang: %s is missing", rule_file))
        local readonly_tool = path.join(root, "Tools", "metal_readonly_buffers.py")
        assert(os.isfile(readonly_tool), format("rojorhi.slang: %s is missing", readonly_tool))
        local waves_tool = path.join(root, "Tools", "metal_wave_entries.py")
        assert(os.isfile(waves_tool), format("rojorhi.slang: %s is missing", waves_tool))
        local newest = math.max(os.mtime(slangc), os.mtime(rule_file), os.mtime(readonly_tool), os.mtime(waves_tool))
        -- A sets build of the Vulkan backend loads <name>.sets.vklib, so it takes the sets modules whatever the
        -- target asks.
        local vulkan_backend = get_config("rojorhi_backend") == "vulkan"
        local sets_binding = vulkan_backend and get_config("rojorhi_vulkan_binding") == "sets"
        local sets = sets_binding or target:values("slang.sets")
        local sets_tool = path.join(root, "Tools", "check_spirv_sets.py")
        assert(not sets or os.isfile(sets_tool), format("rojorhi.slang: %s is missing", sets_tool))
        local modules = os.files(path.join(moduledir, "**.slang"))
        for _, dir in ipairs(includedirs) do
            table.join2(modules, os.files(path.join(dir, "**.slang")))
        end
        for _, file in ipairs(table.join(sources, modules)) do
            newest = math.max(newest, os.mtime(file))
        end
        local function stale(output)
            return not os.isfile(output) or os.mtime(output) < newest
        end

        local outdir = path.join(target:targetdir(), "Shaders")
        local partial = path.join(outdir, ".partial")
        os.mkdir(partial)
        -- Output names compare as the host's default file system compares them: folded on macOS and Windows,
        -- exactly elsewhere, where a case-only rename leaves two spellings to tell apart.
        local fold = is_host("macosx", "windows")
        local function key(name)
            return fold and name:lower() or name
        end
        -- The names an entry file writes: its record, one per extension, its DXIL, <name>.dxil for a file of
        -- one entry and <name>.<entry>.dxil for each entry of a file of several, and in a file of several, each
        -- entry's SPIR-V module, <name>.<entry>.spv. No two entry files may write one name, which a file of several
        -- entries and a file named after one of them would.
        local extensions = {"metal", "metal.json", "spv", "vklib", "vklib.refused", "hlsl", "nulllib", "metallib",
                            "metal4lib", "d3d12lib"}
        local function dxil_names(name, entries)
            if #entries == 1 then
                return {name .. ".dxil"}
            end
            local result = {}
            for _, entry in ipairs(entries) do
                table.insert(result, format("%s.%s.dxil", name, entry.name))
            end
            return result
        end
        -- Vulkan takes each entry compiled alone: in a module of several entries the pinned Slang fills the
        -- draw index's copy only in the first entry that reads it (chapter 05).
        -- A file of one entry compiles to one module, <name>.spv, which is that entry's.
        local function spirv_names(name, entries)
            local result = {}
            if #entries == 1 then
                return result
            end
            for _, entry in ipairs(entries) do
                table.insert(result, format("%s.%s.spv", name, entry.name))
            end
            return result
        end
        -- The sets lowering's modules, as the SPIR-V ones: the file's, <name>.sets.spv, and in a file of several,
        -- each entry's, <name>.<entry>.sets.spv, and in a sets build their library, <name>.sets.vklib. Only a target
        -- that opts in, or a sets build, owns the modules' names, and only a sets build the library's.
        local function sets_names(name, entries)
            local result = {}
            if not sets then
                return result
            end
            table.insert(result, name .. ".sets.spv")
            for _, module_file in ipairs(spirv_names(name, entries)) do
                table.insert(result, (module_file:gsub("%.spv$", ".sets.spv")))
            end
            if sets_binding then
                table.insert(result, name .. ".sets.vklib")
            end
            return result
        end
        local produced, writers = {}, {}
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            local own = {name .. ".precision"}
            for _, extension in ipairs(extensions) do
                table.insert(own, name .. "." .. extension)
            end
            for _, output in ipairs(table.join(own, dxil_names(name, entries_of[source]),
                                               spirv_names(name, entries_of[source]),
                                               sets_names(name, entries_of[source]))) do
                if writers[output:lower()] then
                    os.raise("rojorhi.slang: %s and %s both write %s", writers[output:lower()], source, output)
                end
                writers[output:lower()] = source
                produced[key(output)] = source
            end
        end

        -- A record holds its policy lines, the target's full name among them, an optional `msl <sha256>` line,
        -- per-entry `dxil-entry <entry> <stage> <mode> <dxil-sha256>` lines, then one `output <file>` line per
        -- output. Only lines ending in a newline are read, so a write cut short names no output it did not finish.
        local function read_record(record)
            local policy, msl_policy, dxil_policy, outputs, owner = {}, {}, {}, {}, nil
            for line in io.readfile(record):gmatch("([^\n]*)\n") do
                local output = line:match("^output (.+)$")
                if output then
                    table.insert(outputs, output)
                elseif line:startswith("msl ") then
                    table.insert(msl_policy, line .. "\n")
                elseif line:startswith("dxil-entry ") then
                    table.insert(dxil_policy, line .. "\n")
                elseif line ~= "" then
                    owner = owner or line:match("^target (.+)$")
                    table.insert(policy, line .. "\n")
                end
            end
            return table.concat(policy), outputs, owner, table.concat(dxil_policy), table.concat(msl_policy)
        end
        -- A record is written under .partial/ and moved into place, so it is never seen half written. POSIX
        -- rename replaces the old record in one step; Windows may refuse an existing destination, so it is
        -- removed first there.
        local function write_record(record, text)
            local staging = path.join(partial, path.filename(record))
            io.writefile(staging, text)
            os.mv(staging, record, {force = is_host("windows")})
        end
        -- The listed outputs a record proves this rule wrote: each is rewritten before its record, so one newer
        -- than the record was written since by another producer, another rule or target writing into Shaders/,
        -- and is not this rule's to remove.
        local function owned(record, outputs)
            local result = {}
            local written = os.mtime(record)
            for _, output in ipairs(outputs) do
                local file = path.join(outdir, output)
                if output == path.filename(output) and output ~= "." and output ~= ".." and os.isfile(file)
                   and os.mtime(file) <= written then
                    table.insert(result, output)
                end
            end
            return result
        end
        -- Before any compile or probe, each record of this target has every output it owns removed that no
        -- current entry file writes, and the record of a file that is no longer an entry file goes with them.
        for _, record in ipairs(os.files(path.join(outdir, "*.precision"))) do
            local _, outputs, owner = read_record(record)
            if owner == target:fullname() then
                for _, output in ipairs(owned(record, outputs)) do
                    if not produced[key(output)] then
                        os.rm(path.join(outdir, output))
                    end
                end
                if not produced[key(path.filename(record))] then
                    os.rm(record)
                end
            end
        end

        -- DXIL needs a DXC the compiler can load, so one known-good compile decides, once per build,
        -- whether DXIL is attempted at all. Without a DXC, slangc (v2026.14.1, macOS) exits non-zero
        -- with, among other lines: "error[E00100]: failed to load downstream compiler 'dxc'". Only
        -- this probe may turn a failure into a skip: when it succeeds, every DXIL failure on a real
        -- shader fails the build. A d3d12 configure has no skip: the probe failing fails the build.
        local probe = path.join(partial, "DxilProbe.slang")
        io.writefile(probe, "[shader(\"compute\")]\n[numthreads(1, 1, 1)]\nvoid probeMain() {}\n")
        local dxil_available, probe_err = run_tool(slangc, "slangc", {probe, "-D", "ROJORHI_TARGET_HLSL",
            "-target", "dxil", "-entry", "probeMain", "-stage", "compute",
            "-o", path.join(partial, "DxilProbe.dxil")}, nil, true)
        os.tryrm(probe)
        os.tryrm(path.join(partial, "DxilProbe.dxil"))
        if not dxil_available then
            local reason = probe_err:match("[^\n]*failed to load[^\n]*") or probe_err:match("[^\n]+") or "unknown"
            if get_config("rojorhi_backend") == "d3d12" then
                raise("slang: the DXIL probe compile failed (%s); a d3d12 build requires DXIL; run xmake setup, "
                      .. "which places the pinned DXC beside slangc", reason)
            end
            cprint("${yellow}slang: DXIL skipped, the probe compile failed (%s)", reason)
        else
            cprint("${green}slang: DXIL enabled (dxc probe ok)")
        end
        -- The header lists the entry files and whether their shader libraries exist, written once the DXIL
        -- probe has decided; rewritten only when it changes, so a no-op build does not recompile the test.
        local lines = {"// Generated by rojorhi.slang; do not edit.", "#pragma once", "",
                       "#include <string_view>", "",
                       "inline constexpr std::string_view kConformanceShaders[] = {"}
        for _, name in ipairs(names) do
            table.insert(lines, format("    \"%s\",", name))
        end
        table.insert(lines, "};")
        table.insert(lines, "")
        table.insert(lines, format("inline constexpr bool kMetalLibrariesBuilt = %s;", has_metal and "true" or "false"))
        table.insert(lines, format("inline constexpr bool kD3D12LibrariesBuilt = %s;",
                                   dxil_available and "true" or "false"))
        table.insert(lines, "inline constexpr bool kNullLibrariesBuilt = true;")
        local header = path.join(config.builddir(), "rojorhi", target:name(), "ShaderList.h")
        local content = table.concat(lines, "\n") .. "\n"
        if not os.isfile(header) or io.readfile(header) ~= content then
            os.mkdir(path.directory(header))
            io.writefile(header, content)
        end

        -- Every host packages a Null library, so the module (for the ABI stamp) and the tool are always needed.
        local module = path.join(moduledir, "RojoRHI.slang")
        assert(os.isfile(module), format("rojorhi.slang: %s is missing", module))
        local tool = path.join(root, "Tools", "shader_library.py")
        assert(os.isfile(tool), format("rojorhi.slang: %s is missing", tool))
        local include_args = {"-I", moduledir}
        for _, dir in ipairs(includedirs) do
            table.join2(include_args, {"-I", dir})
        end
        -- Each file's record names the target, the compiler, its version, the -I directories, the Metal compiler,
        -- the DXIL probe and, where DXIL is built, the `dxil-dxc` line besides its precision flags, so a probe that
        -- flips or a replaced DXC rebuilds every output of the file, not only those it gates.
        local version_out, version_err = os.iorunv(slangc, {"-version"})
        local version = ((version_out or "") .. (version_err or "")):trim()
        -- The SPIR-V flags bind through the descriptor heaps; the record names them, so a module built
        -- under other bindings is rebuilt, whatever its time.
        local spirv_flags = {"-fvk-use-scalar-layout", "-fvk-use-entrypoint-name",
                             "-capability", "spvDescriptorHeapEXT"}
        -- The sets lowering binds through one descriptor set, so it takes no heap capability.
        local sets_flags = {"-fvk-use-scalar-layout", "-fvk-use-entrypoint-name"}
        local metal = has_metal and import("metal_compiler", {rootdir = path.join(root, "xmake")})
        local metal_info = metal and metal.target_info(target:plat(), config.get("appledev"), target:arch())
        local metallib_policy = metal and metal(metal_info) or "no"
        -- The record names the content of the three scripts that shape a library's bytes, so a changed one rebuilds
        -- each file once, also where a kept output is no older than the script.
        local scripts = format("shader_library.py %s\nmetal_readonly_buffers.py %s\nmetal_wave_entries.py %s\n",
                               hash.sha256(tool), hash.sha256(readonly_tool), hash.sha256(waves_tool))
        local common_policy = format("target %s\nslangc %s %s\nincludes %s\nmetallib %s\ndxil %s\nspirv %s\n%s",
                                     target:fullname(), path.absolute(slangc), version, table.concat(include_args, " "),
                                     metallib_policy, dxil_available and "yes" or "no",
                                     table.concat(spirv_flags, " "), scripts)
        -- Only where the DXIL probe passed, so builds without DXIL keep their records.
        -- Windows loads DXC beside slangc. On Linux Slang looks in `../lib` of the resolved slangc (RUNPATH
        -- `$ORIGIN/../lib:$ORIGIN`) and never beside it; macOS is taken to do the same, which is not verified. A
        -- library path variable comes before both. Only file names and SHA-256 hashes are recorded, never paths.
        if dxil_available then
            local slang_path = path.absolute(slangc)
            if not is_host("windows") then
                slang_path = os.iorunv("realpath", {slang_path}):trim()
            end
            local slang_dir = path.directory(slang_path)
            local lib_dir = is_host("windows") and slang_dir
                            or path.join(path.directory(slang_dir) or "/", "lib")
            local lib_names = is_host("windows") and {"dxcompiler.dll", "dxil.dll"}
                              or (is_host("macosx") and {"libdxcompiler.dylib", "libdxil.dylib"}
                                  or {"libdxcompiler.so", "libdxil.so"})
            local entries, found_any = {}, false
            for _, lib in ipairs(lib_names) do
                local candidate = path.join(lib_dir, lib)
                local found = os.isfile(candidate) and candidate or nil
                if found then
                    found_any = true
                end
                table.insert(entries, lib .. " " .. (found and hash.sha256(found) or "unknown"))
            end
            common_policy = common_policy .. "dxil-dxc "
                            .. (found_any and table.concat(entries, " ") or "unknown") .. "\n"
        end
        -- Only where the sets modules are compiled, so the records of other builds stay as they are.
        if sets then
            common_policy = common_policy .. format("sets %s\n", table.concat(sets_flags, " "))
        end

        -- A compile writes its outputs under .partial/, by the same names, and they replace the outputs only once
        -- it succeeds; the outputs are removed first, so a failed compile leaves none. `compile` receives the
        -- partial paths in the order of `outputs`. slangc (v2026.14.1) leaves an -o file untouched when its new
        -- text is identical, which would keep it stale on every later build, so the partial paths are removed
        -- too; os.rm raises when a file exists and cannot be removed. With `optional`, the compile need not write
        -- every output.
        local function staged(outputs, compile, optional)
            local paths = {}
            for _, output in ipairs(outputs) do
                os.rm(output)
                local staging = path.join(partial, path.filename(output))
                os.rm(staging)
                table.insert(paths, staging)
            end
            local failure
            try {function () compile(table.unpack(paths)) end, catch {function (errors) failure = errors end}}
            if failure then
                for _, staging in ipairs(paths) do
                    os.tryrm(staging)
                end
                raise("%s", tostring(failure))
            end
            for index, output in ipairs(outputs) do
                if not optional or os.isfile(paths[index]) then
                    os.mv(paths[index], output)
                end
            end
        end
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            local entries = entries_of[source]
            local slang_args = precise[name] and {"-fp-mode", "precise"} or {}
            local dxc_args = precise[name] and {"-Xdxc", "-Gis"} or {}
            local metal_args = precise[name] and {"-fno-fast-math", "-ffp-contract=off"} or {}
            local base = table.join({source}, include_args, slang_args)

            -- No output's time says which flags built it, so the record does: a missing or different record
            -- removes every name the file writes, and the per-output checks below rebuild them all.
            local record = path.join(outdir, name .. ".precision")
            local policy = common_policy .. format("fp-mode %s\ndxc %s\nmetal %s\n", table.concat(slang_args, " "),
                                                   table.concat(dxc_args, " "), table.concat(metal_args, " "))
            local old_text, old_policy, old_dxil_policy, old_msl_policy, kept = nil, "", "", "", {}
            if os.isfile(record) then
                local outputs
                old_text = io.readfile(record)
                old_policy, outputs, _, old_dxil_policy, old_msl_policy = read_record(record)
                kept = owned(record, outputs)
            end
            local recorded = old_policy == policy
            local recorded_msl = nil
            if recorded and old_msl_policy ~= "" then
                local seen_msl = false
                for line in old_msl_policy:gmatch("([^\n]+)\n") do
                    local digest = line:match("^msl ([0-9a-f]+)$")
                    if not seen_msl and digest and #digest == 64 then
                        seen_msl = true
                        recorded_msl = digest
                    else
                        recorded_msl = nil
                        break
                    end
                end
            end
            local recorded_dxil, dxil_policy_changed = {}, false
            if dxil_available and recorded then
                local known_entries, seen_dxil = {}, {}
                for _, entry in ipairs(entries) do
                    known_entries[entry.name] = entry.stage
                end
                for line in old_dxil_policy:gmatch("([^\n]+)\n") do
                    local entry_name, stage, mode, out_hash =
                        line:match("^dxil%-entry ([^ \r\n]+) ([^ \r\n]+) ([^ \r\n]+) ([0-9a-f]+)$")
                    if entry_name and (mode == "-O0" or mode == "default") and #out_hash == 64 then
                        if known_entries[entry_name] and not seen_dxil[entry_name] then
                            seen_dxil[entry_name] = true
                            recorded_dxil[entry_name] = {
                                stage = stage,
                                mode = mode,
                                dxil_hash = out_hash,
                            }
                        else
                            if entry_name then
                                seen_dxil[entry_name] = true
                                recorded_dxil[entry_name] = nil
                            end
                            dxil_policy_changed = true
                        end
                    else
                        local maybe_name = line:match("^dxil%-entry ([^ \r\n]+)")
                        if maybe_name then
                            seen_dxil[maybe_name] = true
                            recorded_dxil[maybe_name] = nil
                        end
                        dxil_policy_changed = true
                    end
                end
            end
            if not recorded then
                for _, extension in ipairs(extensions) do
                    os.rm(path.join(outdir, name .. "." .. extension))
                end
                for _, output in ipairs(table.join(dxil_names(name, entries), spirv_names(name, entries),
                                                   sets_names(name, entries))) do
                    os.rm(path.join(outdir, output))
                end
            end
            -- The outputs this build writes, by the probes; each is listed in the record before it is compiled.
            local writes = table.join({name .. ".metal", name .. ".metal.json", name .. ".spv", name .. ".vklib",
                                       name .. ".hlsl", name .. ".nulllib"}, spirv_names(name, entries),
                                      sets_names(name, entries))
            if has_metal then
                table.join2(writes, {name .. ".metallib", name .. ".metal4lib"})
            end
            if dxil_available then
                table.join2(writes, dxil_names(name, entries))
                table.insert(writes, name .. ".d3d12lib")
            end
            local function record_text(head, outputs)
                local lines = {}
                for _, output in ipairs(table.unique(outputs)) do
                    table.insert(lines, "output " .. output .. "\n")
                end
                table.sort(lines)
                return head .. table.concat(lines)
            end
            -- Before any compile the record lists what this build writes and what it still owns of its last
            -- listing, so an output a build publishes before it fails is listed somewhere. Under another policy
            -- the record starts `pending`, which matches no policy, so the next build resets the file again.
            local listed = table.copy(writes)
            for _, output in ipairs(kept) do
                if produced[key(output)] == source and os.isfile(path.join(outdir, output)) then
                    table.insert(listed, output)
                end
            end
            local msl_head = (recorded and recorded_msl ~= nil) and old_msl_policy or ""
            local dxil_head = recorded and old_dxil_policy or ""
            local pending = record_text((recorded and "" or "pending\n") .. policy .. msl_head .. dxil_head, listed)
            if pending ~= old_text then
                write_record(record, pending)
            end
            -- The record is rewritten after each output is published, so it is never older than an output it lists.
            local function publish(outputs, compile, optional)
                staged(outputs, compile, optional)
                write_record(record, pending)
            end
            -- The source is named once, before its first stale output is rebuilt, so a no-op build prints none.
            local announced = false
            local function run(...)
                if not announced then
                    cprint("${color.build.object}slang %s", source)
                    announced = true
                end
                return run_tool(...)
            end

            -- The reflection gives the shader library its entry names and stages. Slang renames an entry
            -- named `main` in MSL and warns with E40100 while the reflection keeps `main`, so that warning
            -- is an error: every target keeps the source name.
            local msl = path.join(outdir, name .. ".metal")
            local reflection = path.join(outdir, name .. ".metal.json")
            local reflection_built = false
            if stale(msl) or stale(reflection) then
                -- Clear the recorded MSL hash before republishing so a stopped build rebuilds every consumer.
                if msl_head ~= "" then
                    msl_head = ""
                    pending = record_text((recorded and "" or "pending\n") .. policy .. dxil_head, listed)
                    write_record(record, pending)
                end
                publish({msl, reflection}, function (msl_out, reflection_out)
                    local msl_args = table.join(base, {"-D", "ROJORHI_TARGET_METAL", "-target", "metal",
                        "-warnings-as-errors", "40100"})
                    run(slangc, "slangc", table.join(msl_args,
                        {"-reflection-json", reflection_out, "-o", msl_out}))
                    -- In a file of several entries, the pinned Slang gives the lane count and lane index to the first
                    -- entry that reads each, so a later one reads them unset. The tool compiles such a file's entries
                    -- alone, by the same command, and joins them; it leaves every other file's MSL as it is.
                    run(python, "metal_wave_entries",
                        table.join({waves_tool, msl_out, reflection_out, "--", slangc}, msl_args))
                    -- The module's four reserved buffers are ByteAddressBuffer, which nothing can write, but the
                    -- pinned Slang (2026.14.1) lowers them to `uint32_t device*` without `const`, and the Metal
                    -- compiler then warns "writable resources in non-void vertex function" for every vertex
                    -- function. The tool restores `const`, and fails on any other writable `[[buffer(N)]]`
                    -- parameter, since the module owns every binding. It is idempotent, and it runs before the
                    -- MSL is published, so no later step reads the lowering as Slang wrote it. It is verified on
                    -- the pinned Slang only: a Slang pin bump must re-prove it by rebuilding and checking that
                    -- the Metal compiles print no such warning.
                    run(python, "metal_readonly_buffers", {readonly_tool, msl_out})
                end)
                reflection_built = true
            end
            -- Record only the MSL's hash: it is cleared before republishing and written after every consumer builds.
            local msl_hash = hash.sha256(msl)
            local msl_line = format("msl %s\n", msl_hash)
            local msl_hash_matched = recorded and not reflection_built and recorded_msl == msl_hash
            if not msl_hash_matched and msl_head ~= "" then
                msl_head = ""
                pending = record_text((recorded and "" or "pending\n") .. policy .. dxil_head, listed)
                write_record(record, pending)
            end
            local function msl_stale(output)
                return not msl_hash_matched or os.mtime(output) < os.mtime(msl)
            end
            -- The file's SPIR-V module gives the Metal 4 and Null libraries each entry's threadgroup size (Null's
            -- compute size may therefore differ from a .d3d12lib's) and is D3D12's fallback when an entry's PSV0
            -- cannot tell it, by entry name; without the flag a module with one entry names it `main`. Vulkan
            -- packages no part of it.
            local spv = path.join(outdir, name .. ".spv")
            local spv_built = false
            if stale(spv) then
                publish({spv}, function (spv_out)
                    run(slangc, "slangc", table.join(base, {"-D", "ROJORHI_TARGET_SPIRV", "-target", "spirv"},
                        spirv_flags, {"-o", spv_out}))
                end)
                spv_built = true
            end
            -- Each entry compiled alone is the module the Vulkan library carries for it, as for DXIL; a file of
            -- one entry's module is already that.
            local entry_args, entry_files = {}, {}
            for _, entry in ipairs(entries) do
                local module_file = #entries == 1 and spv or path.join(outdir, format("%s.%s.spv", name, entry.name))
                if #entries > 1 and stale(module_file) then
                    publish({module_file}, function (module_out)
                        run(slangc, "slangc", table.join(base, {"-D", "ROJORHI_TARGET_SPIRV", "-target", "spirv",
                            "-entry", entry.name, "-stage", entry.stage}, spirv_flags, {"-o", module_out}))
                    end)
                    spv_built = true
                end
                table.join2(entry_args, {"--spirv-entry", entry.name .. "=" .. module_file})
                table.insert(entry_files, module_file)
            end
            -- The sets lowering's modules: the file's and, for several entries, each entry's alone, as above. The check
            -- runs before a module is published, so one that fails it is not kept and the next build compiles it again.
            local sets_built = false
            local function sets_module(file, entry_flags)
                local module_file = path.join(outdir, file)
                if stale(module_file) or os.mtime(module_file) < math.max(os.mtime(sets_tool), os.mtime(tool)) then
                    publish({module_file}, function (module_out)
                        run(slangc, "slangc", table.join(base, {"-D", "ROJORHI_TARGET_SPIRV_SETS", "-target", "spirv"},
                            entry_flags, sets_flags, {"-o", module_out}))
                        run(python, "check_spirv_sets", {sets_tool, module_out})
                    end)
                    sets_built = true
                end
            end
            if sets then
                sets_module(name .. ".sets.spv", {})
                if #entries > 1 then
                    for _, entry in ipairs(entries) do
                        sets_module(format("%s.%s.sets.spv", name, entry.name),
                                    {"-entry", entry.name, "-stage", entry.stage})
                    end
                end
            end
            -- The Vulkan library is each entry's module behind the header, with its drawid line. Times are whole
            -- seconds, so a module or reflection this build republished repackages it whatever the times say.
            local vklib = path.join(outdir, name .. ".vklib")
            local vk_inputs = math.max(newest, os.mtime(msl), os.mtime(reflection), os.mtime(spv), os.mtime(tool))
            for _, module_file in ipairs(entry_files) do
                vk_inputs = math.max(vk_inputs, os.mtime(module_file))
            end
            local vklib_built = false
            -- Where another backend's build left the library out, this empty file's time stands for the library's. A
            -- vulkan build never reads it, so it fails on what was left out.
            local refused = vklib .. ".refused"
            local packaged = (vulkan_backend or os.isfile(vklib)) and vklib or refused
            if spv_built or reflection_built or not os.isfile(packaged) or os.mtime(packaged) < vk_inputs
                    or not msl_hash_matched then
                publish({vklib, refused}, function (vklib_out, refused_out)
                    local skip = vulkan_backend and {} or {"--skip-refused", source}
                    run(python, "shader_library", table.join({tool, "--format", "vulkan", "--module", module,
                        "--reflection", reflection, "--spirv", spv, "--msl", msl}, entry_args, skip,
                        {"--out", vklib_out}))
                    if not os.isfile(vklib_out) then
                        -- A sets build's library of an earlier source would still load where this one is refused.
                        os.rm(path.join(outdir, name .. ".sets.vklib"))
                        io.writefile(refused_out, "")
                    end
                end, true)
                vklib_built = os.isfile(vklib)
            end
            -- Listed only where it exists, so every other file's record stays as it was.
            if os.isfile(refused) then
                table.insert(writes, name .. ".vklib.refused")
                table.insert(listed, name .. ".vklib.refused")
                pending = record_text((recorded and "" or "pending\n") .. policy .. msl_head .. dxil_head, listed)
            end
            -- A sets build's library is the same container over the sets modules, under its own magic line.
            if sets_binding then
                local sets_lib = path.join(outdir, name .. ".sets.vklib")
                local file_module = path.join(outdir, name .. ".sets.spv")
                local sets_args = {}
                local inputs = math.max(newest, os.mtime(msl), os.mtime(reflection), os.mtime(tool),
                                        os.mtime(file_module))
                for _, entry in ipairs(entries) do
                    local module_file = #entries == 1 and file_module
                                        or path.join(outdir, format("%s.%s.sets.spv", name, entry.name))
                    inputs = math.max(inputs, os.mtime(module_file))
                    table.join2(sets_args, {"--spirv-entry", entry.name .. "=" .. module_file})
                end
                if sets_built or reflection_built or not os.isfile(sets_lib) or os.mtime(sets_lib) < inputs
                        or not msl_hash_matched then
                    publish({sets_lib}, function (lib_out)
                        run(python, "shader_library", table.join({tool, "--format", "vulkan-sets", "--module", module,
                            "--reflection", reflection, "--spirv", file_module, "--msl", msl}, sets_args,
                            {"--out", lib_out}))
                    end)
                end
            end
            -- HLSL has no single-output form for several entries, so its text is the compiler's
            -- standard output, which holds every entry of the file.
            local hlsl = path.join(outdir, name .. ".hlsl")
            if stale(hlsl) then
                publish({hlsl}, function (hlsl_out)
                    run(slangc, "slangc", table.join(base, {"-D", "ROJORHI_TARGET_HLSL", "-target", "hlsl",
                        "-profile", "sm_6_6"}), hlsl_out)
                end)
            end
            -- The Null library lists the reflection's entries, in the order the other two libraries use, with the
            -- Vulkan library's drawid line, from the same SPIR-V modules. Its packaging, which runs on every host, also
            -- warns from the MSL of each mesh output that a fragment stage cannot read on Metal 4 (chapter 05 part 3).
            -- Times are whole seconds, so the MSL, reflection or a module this build republished repackages it
            -- whatever the times say, and a changed MSL hash catches an MSL replaced in the library's own second.
            -- A Vulkan library this build repackaged repackages it too, so a module replaced in the library's own
            -- second cannot leave the two drawid lines apart.
            local nulllib = path.join(outdir, name .. ".nulllib")
            if spv_built or reflection_built or vklib_built or not os.isfile(nulllib) or os.mtime(nulllib) < vk_inputs
                    or not msl_hash_matched then
                publish({nulllib}, function (nulllib_out)
                    run(python, "shader_library", table.join({tool, "--format", "null", "--module", module,
                        "--reflection", reflection, "--spirv", spv, "--msl", msl}, entry_args, {"--out", nulllib_out}))
                end)
            end

            if has_metal then
                local lib = path.join(outdir, name .. ".metallib")
                local lib_built = false
                if reflection_built or stale(lib) or msl_stale(lib) then
                    publish({lib}, function (lib_out)
                        run("xcrun", "metal", table.join({"-sdk", metal_info.sdk, "metal", "-std=metal4.0",
                            metal_info.min_flag}, metal_args, {"-o", lib_out, msl}))
                        local ok, message = metal.require_target(lib_out, metal_info)
                        if not ok then
                            os.raise("rojorhi.slang: %s", message)
                        end
                    end)
                    lib_built = true
                end
                -- As for the Vulkan library, an input this build republished repackages it whatever the times say,
                -- so the MSL and metallib it reads are always the ones the packaging checked.
                local library = path.join(outdir, name .. ".metal4lib")
                local inputs = math.max(newest, os.mtime(lib), os.mtime(msl), os.mtime(reflection), os.mtime(spv),
                                        os.mtime(tool))
                if lib_built or reflection_built or spv_built or not os.isfile(library)
                        or os.mtime(library) < inputs or not msl_hash_matched then
                    publish({library}, function (library_out)
                        run(python, "shader_library", {tool, "--module", module, "--reflection", reflection,
                            "--spirv", spv, "--msl", msl, "--metallib", lib, "--out", library_out})
                    end)
                end
            end

            -- Strict DXBC SFI0 reader (Lua 5.1 / LuaJIT-safe): checks DXBC magic, non-zero digest, declared
            -- container size, contiguous back-to-back part table to end of container, no duplicate parts, and
            -- an 8-byte SFI0 part; returns whether D3D_SHADER_REQUIRES_WAVE_OPS (0x4000) is set. Any missing,
            -- unreadable or malformed file is an error, never "no waves".
            local function read_u32_le(data, pos)
                local b1, b2, b3, b4 = data:byte(pos, pos + 3)
                return b1 + b2 * 256 + b3 * 65536 + b4 * 16777216
            end
            local function dxil_uses_wave_ops(file, entry_name)
                if not os.isfile(file) then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' is missing", file, entry_name)
                end
                local data = io.readfile(file, {encoding = "binary"})
                if not data or #data < 32 or data:sub(1, 4) ~= "DXBC" then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' is not a DXIL container", file, entry_name)
                end
                if data:sub(5, 20) == string.rep("\0", 16) then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' is unsigned", file, entry_name)
                end
                local declared = read_u32_le(data, 25)
                local count = read_u32_le(data, 29)
                if declared ~= #data then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' declares %d bytes but the file has %d",
                             file, entry_name, declared, #data)
                end
                if 32 + 4 * count > #data then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' has a part table that runs past the end",
                             file, entry_name)
                end
                local expected = 32 + 4 * count
                local seen, sfi0_byte1 = {}, nil
                for index = 0, count - 1 do
                    local offset = read_u32_le(data, 33 + 4 * index)
                    if offset ~= expected or offset + 8 > #data then
                        os.raise("rojorhi.slang: %s: the DXIL of entry '%s' has an invalid part %d offset %d",
                                 file, entry_name, index, offset)
                    end
                    local code = data:sub(offset + 1, offset + 4)
                    local size = read_u32_le(data, offset + 5)
                    if offset + 8 + size > #data then
                        os.raise("rojorhi.slang: %s: the DXIL of entry '%s' part %d runs past the end",
                                 file, entry_name, index)
                    end
                    if seen[code] then
                        os.raise("rojorhi.slang: %s: the DXIL of entry '%s' holds duplicate %s parts",
                                 file, entry_name, code)
                    end
                    seen[code] = true
                    if code == "SFI0" then
                        if size ~= 8 then
                            os.raise("rojorhi.slang: %s: the SFI0 part of entry '%s' is %d bytes, not 8",
                                     file, entry_name, size)
                        end
                        -- D3D_SHADER_REQUIRES_WAVE_OPS (0x4000) is bit 6 of byte 1 (0-based) of the little-endian u64.
                        sfi0_byte1 = data:byte(offset + 10)
                    end
                    expected = offset + 8 + size
                end
                if expected ~= #data then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' parts end at byte %d, not %d",
                             file, entry_name, expected, #data)
                end
                if sfi0_byte1 == nil then
                    os.raise("rojorhi.slang: %s: the DXIL of entry '%s' has no SFI0 part", file, entry_name)
                end
                return math.floor(sfi0_byte1 / 64) % 2 == 1
            end

            -- DXC (v1.9.2607, and v1.9.2609), at any optimization level above -Od/-O0, copies a wave
            -- operation that stands between two branches on one per-thread value into both arms of the first
            -- branch, so each arm's lanes reduce alone. Compile each compute entry's DXIL optimized first,
            -- inspect its SFI0 shader feature flags for D3D_SHADER_REQUIRES_WAVE_OPS (0x4000), and recompile
            -- with -O0 (which makes Slang pass -Od to DXC; -Xdxc -Od alone is overridden by Slang's default
            -- -O1) when set. Something the optimizer removed entirely cannot be copied, so deciding from the
            -- optimized build is sound. Remove this when a pinned DXC keeps one call with its optimizer on.
            local wave_entries, dxil_policy = {}, ""
            local dxil_args, dxil_files, dxil_built = {}, {}, false
            if dxil_available then
                local needs_compile, entry_dxil_hashes = {}, {}
                local policy_changed = dxil_policy_changed
                for _, entry in ipairs(entries) do
                    local dxil = path.join(outdir, #entries == 1 and (name .. ".dxil")
                                           or format("%s.%s.dxil", name, entry.name))
                    local rec = recorded_dxil[entry.name]
                    local reusable = false
                    if not stale(dxil) and os.mtime(dxil) <= os.time()
                            and recorded and rec ~= nil and rec.stage == entry.stage then
                        local current_hash = hash.sha256(dxil)
                        if current_hash == rec.dxil_hash then
                            if entry.stage == "compute" then
                                local uses_waves = dxil_uses_wave_ops(dxil, entry.name)
                                if uses_waves == (rec.mode == "-O0") then
                                    wave_entries[entry.name] = uses_waves or nil
                                    entry_dxil_hashes[entry.name] = current_hash
                                    reusable = true
                                end
                            elseif rec.mode == "default" then
                                entry_dxil_hashes[entry.name] = current_hash
                                reusable = true
                            end
                        end
                    end
                    if not reusable then
                        needs_compile[entry.name] = true
                        if recorded then
                            policy_changed = true
                        end
                    end
                end
                if policy_changed then
                    pending = record_text("pending\n" .. policy .. dxil_head, listed)
                    write_record(record, pending)
                    os.rm(path.join(outdir, name .. ".d3d12lib"))
                end
                -- DXIL needs an entry and stage per output; a failure here is a real error. Each entry's DXIL
                -- then goes into the shader library, in the order of the reflection.
                for _, entry in ipairs(entries) do
                    local dxil = path.join(outdir, #entries == 1 and (name .. ".dxil")
                                           or format("%s.%s.dxil", name, entry.name))
                    if needs_compile[entry.name] then
                        publish({dxil}, function (dxil_out)
                            local base_dxil = table.join(base, {"-D", "ROJORHI_TARGET_HLSL", "-target", "dxil",
                                "-profile", "sm_6_6", "-entry", entry.name, "-stage", entry.stage, "-o", dxil_out})
                            run(slangc, "slangc", table.join(base_dxil, dxc_args))
                            if entry.stage == "compute" then
                                local uses_waves = dxil_uses_wave_ops(dxil_out, entry.name)
                                wave_entries[entry.name] = uses_waves or nil
                                if uses_waves then
                                    os.rm(dxil_out)
                                    run(slangc, "slangc", table.join(base_dxil, {"-O0"}, dxc_args))
                                    local unopt_waves = dxil_uses_wave_ops(dxil_out, entry.name)
                                    if unopt_waves ~= uses_waves then
                                        os.raise("rojorhi.slang: %s: the -O0 DXIL of compute entry '%s' disagrees "
                                                 .. "with the optimized pass on D3D_SHADER_REQUIRES_WAVE_OPS "
                                                 .. "(optimized=%s, -O0=%s)",
                                                 dxil, entry.name, tostring(uses_waves), tostring(unopt_waves))
                                    end
                                end
                            end
                        end)
                        entry_dxil_hashes[entry.name] = hash.sha256(dxil)
                        dxil_built = true
                    end
                    table.insert(dxil_args, "--dxil")
                    table.insert(dxil_args, entry.name .. "=" .. dxil)
                    table.insert(dxil_files, dxil)
                end
                local dxil_lines = {}
                for _, entry in ipairs(entries) do
                    local mode = wave_entries[entry.name] and "-O0" or "default"
                    table.insert(dxil_lines, format("dxil-entry %s %s %s %s\n",
                                                    entry.name, entry.stage, mode,
                                                    entry_dxil_hashes[entry.name]))
                end
                dxil_policy = table.concat(dxil_lines)
                local library = path.join(outdir, name .. ".d3d12lib")
                local inputs = math.max(newest, os.mtime(msl), os.mtime(reflection), os.mtime(spv), os.mtime(tool))
                for _, dxil in ipairs(dxil_files) do
                    inputs = math.max(inputs, os.mtime(dxil))
                end
                if dxil_built or reflection_built or spv_built or not os.isfile(library)
                        or os.mtime(library) < inputs or not msl_hash_matched then
                    publish({library}, function (library_out)
                        run(python, "shader_library", table.join({tool, "--format", "d3d12", "--module", module,
                            "--reflection", reflection, "--spirv", spv, "--msl", msl}, dxil_args,
                            {"--out", library_out}))
                    end)
                end
            end
            -- Every compile above raised on failure, so the outputs on disk were all built under this policy, and
            -- the record, which holds the pending text now, is rewritten to list exactly them.
            local final = record_text(policy .. msl_line .. dxil_policy, writes)
            if final ~= pending then
                write_record(record, final)
            end
        end

        -- The embed header holds the configured backend's library of each selected entry file. The tool runs on
        -- every build and writes only when the text changes, so a backend switch rewrites it and a no-op build
        -- does not.
        local embed = target:values("slang.embed")
        if not embed and target:values("slang.embed_files") then
            os.raise("rojorhi.slang: target '%s' sets slang.embed_files without slang.embed", target:name())
        end
        if embed then
            embed = table.concat(table.wrap(embed), " ")
            if embed ~= path.filename(embed) or not embed:endswith(".h") or embed:find("%s") then
                os.raise("rojorhi.slang: slang.embed '%s' must be one bare header file name ending in .h", embed)
            end
            local selected = table.wrap(target:values("slang.embed_files"))
            if #selected == 0 then
                selected = names
            end
            local known = {}
            for _, name in ipairs(names) do
                known[name] = true
            end
            local backend = get_config("rojorhi_backend")
            local embed_format = (backend == "metal4" or backend == "d3d12" or backend == "vulkan") and backend or "null"
            -- A Vulkan library is a .vklib (chapter 05), a sets build's a .sets.vklib; every other format names its
            -- file after itself.
            local vulkan_extension = sets_binding and ".sets.vklib" or ".vklib"
            local extension = embed_format == "vulkan" and vulkan_extension or ("." .. embed_format .. "lib")
            local embed_tool = path.join(root, "Tools", "embed_library.py")
            assert(os.isfile(embed_tool), format("rojorhi.slang: %s is missing", embed_tool))
            local args = {embed_tool, "--out", path.join(config.builddir(), "rojorhi", target:name(), embed),
                          "--format", embed_format}
            for _, name in ipairs(selected) do
                if not known[name] then
                    os.raise("rojorhi.slang: slang.embed_files names '%s', which is not an entry file of target '%s'",
                             name, target:name())
                end
                local library = path.join(outdir, name .. extension)
                if not os.isfile(library) then
                    if embed_format == "metal4" then
                        os.raise("rojorhi.slang: slang.embed needs %s, which the Metal toolchain builds", library)
                    end
                    os.raise("rojorhi.slang: slang.embed needs %s, which this build did not produce", library)
                end
                table.join2(args, {"--library", name .. "=" .. library})
            end
            run_tool(python, "embed_library", args)
        end
    end)


-- Compares the layout of C++ structs with what Slang reflects for a probe shader on every target, and fails
-- the build on drift. A target opts in with add_rules("rojorhi.shader_layout") and supplies, besides the
-- two values rojorhi.slang reads (slang.slangc, slang.moduledir) and its optional slang.includedirs, passed as -I
-- after moduledir and scanned for staleness:
--
--   slang.layout_probe    the probe .slang file: StructuredBuffer<T> parameters named gRecord_<Name> and
--                         gRoot_<Name> (Tools/shader_layout.py documents them). rojorhi.slang leaves a
--                         probe out of the conformance shaders when the target also uses that rule.
--   slang.layout_map      optional "Name=Type" entries for names that are not rojoRHI::<Name>
--   slang.layout_namespace  optional namespace of the C++ types the map leaves out, default rojoRHI; "::" is the
--                         global namespace (the tool takes an empty one, which an xmake value cannot hold)
--   slang.layout_matrix_type  optional C++ type, such as example::Mat4, that stands for a run of four float4 fields
--                         <base>0 to <base>3 at consecutive 16-byte offsets: the check asserts the one member
--                         <base> at the first offset and that its type is exactly this one, and the type itself
--                         (64 bytes, 16-aligned, trivially copyable, standard layout), once
--   slang.layout_include  optional headers, written as in `#include <...>`, that declare the C++ types
--
-- The generator writes $(builddir)/rojorhi/<target>/ShaderLayout.h, a header of static_asserts for the target's
-- C++ to include, and exits non-zero on a root that breaks the flat root rules.
rule("rojorhi.shader_layout")
    on_load(function (target)
        target:add("includedirs", path.join("$(builddir)", "rojorhi", target:name()))
    end)

    before_build(function (target)
        import("core.project.config")
        import("lib.detect.find_program")
        local moduledir = assert(target:values("slang.moduledir"),
                                 "rojorhi.shader_layout: set_values(\"slang.moduledir\", <dir>)")
        local slangc = assert(target:values("slang.slangc"),
                              "rojorhi.shader_layout: set_values(\"slang.slangc\", <slangc>)")
        local probe = assert(target:values("slang.layout_probe"),
                             "rojorhi.shader_layout: set_values(\"slang.layout_probe\", <file>)")
        assert(os.isfile(slangc), format("rojorhi.shader_layout: %s is missing; run `xmake setup`", slangc))
        local tool = path.join(path.directory(path.directory(moduledir)), "Tools", "shader_layout.py")
        assert(os.isfile(tool), format("rojorhi.shader_layout: %s is missing", tool))

        local outdir = path.join(config.builddir(), "rojorhi", target:name())
        local header = path.join(outdir, "ShaderLayout.h")
        local includedirs = table.wrap(target:values("slang.includedirs"))
        local include_args = {"-I", moduledir}
        for _, dir in ipairs(includedirs) do
            if not path.is_absolute(dir) or not os.isdir(dir) then
                os.raise("rojorhi.shader_layout: slang.includedirs entry '%s' is not an existing absolute directory", dir)
            end
            table.join2(include_args, {"-I", dir})
        end
        assert(os.isfile(probe), format("rojorhi.shader_layout: the probe %s does not exist", probe))

        -- One compile per target, each with its own macro, profile and flags. SPIR-V takes no -profile, as in
        -- rojorhi.slang, so both read the one default. The compiled output is discarded; only the reflection
        -- is read.
        local targets = {
            {name = "metal", define = "ROJORHI_TARGET_METAL", profile = nil},
            {name = "spirv", define = "ROJORHI_TARGET_SPIRV", profile = nil,
             flags = {"-fvk-use-scalar-layout"}},
            {name = "hlsl", define = "ROJORHI_TARGET_HLSL", profile = "sm_6_6"},
        }
        local inputs = {}
        for _, t in ipairs(targets) do
            table.insert(inputs, t.name .. "=" .. path.join(outdir, "layout." .. t.name .. ".json"))
        end
        local tool_args = table.join({tool}, inputs, {"--out", header})
        for _, entry in ipairs(table.wrap(target:values("slang.layout_map"))) do
            table.join2(tool_args, {"--map", entry})
        end
        local namespace = target:values("slang.layout_namespace")
        if namespace then
            table.join2(tool_args, {"--namespace", namespace == "::" and "" or namespace})
        end
        local matrix_type = target:values("slang.layout_matrix_type")
        if matrix_type then
            table.join2(tool_args, {"--matrix-type", matrix_type})
        end
        for _, include in ipairs(table.wrap(target:values("slang.layout_include"))) do
            table.join2(tool_args, {"--include", include})
        end
        local newest = math.max(os.mtime(slangc), os.mtime(tool), os.mtime(probe))
        for _, dir in ipairs(table.join({moduledir}, includedirs)) do
            for _, file in ipairs(os.files(path.join(dir, "**.slang"))) do
                newest = math.max(newest, os.mtime(file))
            end
        end
        -- The generator rewrites the header only when its text changes, so the stamp, written after each run, holds
        -- the signature of the run: the generator's whole argument list (the map, namespace, matrix type and
        -- includes among it) and the hash of the probe. The check is skipped only when the header exists, the stamp
        -- holds the current signature and is strictly newer than every input; whole-second mtimes would let an
        -- equal one miss an edit made in the same second.
        local signature = table.concat(tool_args, "\n") .. "\n" .. hash.sha256(probe)
        local stamp = path.join(outdir, "ShaderLayout.stamp")
        if os.isfile(header) and os.isfile(stamp) and io.readfile(stamp) == signature and os.mtime(stamp) > newest then
            return
        end

        cprint("${color.build.object}slang layout %s", probe)
        os.mkdir(outdir)
        for _, t in ipairs(targets) do
            local json = path.join(outdir, "layout." .. t.name .. ".json")
            local args = table.join({probe}, include_args, {"-D", t.define, "-target", t.name,
                          "-entry", "probeMain", "-stage", "compute",
                          "-o", path.join(outdir, "layout." .. t.name .. ".out"), "-reflection-json", json})
            if t.profile then
                table.insert(args, "-profile")
                table.insert(args, t.profile)
            end
            -- `load<T>` dereferences natural layout, which SPIR-V names scalar layout; without the flag the
            -- reflection reports std430.
            table.join2(args, t.flags or {})
            local errfile = os.tmpfile()
            local ok = try {function () os.execv(slangc, args, {stderr = errfile}); return true end}
            local err = os.isfile(errfile) and io.readfile(errfile) or ""
            os.tryrm(errfile)
            if not ok then
                os.raise("rojorhi.shader_layout: slangc failed for %s\n%s", table.concat(args, " "), err)
            end
        end

        -- As in rojorhi.slang: python3, else a Python 3 named python, as python.org installs it on Windows.
        local python_check = {"-c", "import sys; sys.exit(sys.version_info[0] < 3)"}
        local python = find_program("python3", {check = python_check})
                       or find_program("python", {check = python_check})
        if not python then
            os.raise("rojorhi.shader_layout: no Python 3 found as python3 or python on PATH")
        end
        os.runv(python, tool_args)
        io.writefile(stamp, signature)
    end)
