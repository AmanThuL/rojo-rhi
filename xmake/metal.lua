-- Hand-written MSL -> .metallib for the .metal files of a target. A target opts in with
-- add_rules("rojorhi.metal") plus its own add_files("<dir>/*.metal"); the rule needs no other value.
--
-- Each source compiles with `xcrun -sdk <sdk> metal -std=metal4.0`, for OS 26 or later (xmake/metal_compiler.lua),
-- into <targetdir>/Shaders/<name>.metallib, beside the libraries rojorhi.slang writes, so a program loads either kind
-- by name from one directory. Outputs are flat, so two sources sharing a basename fail the build. Without a Metal
-- toolchain (`xcrun -f metal` fails) the rule prints a notice and compiles nothing, and the build still succeeds; a
-- failed compile fails the build with the compiler's own output.
--
-- The work runs in before_build, and each output is skipped while it is newer than its own source and
-- <name>.metallib.compiler beside it names the current Metal compiler and floor (xmake/metal_compiler.lua).
-- Nothing else is compared, so a header the source includes does not rebuild it; delete the .metallib (or the target
-- directory) after editing one. The record is removed before a compile and written once its output is in place, and
-- the compile writes under Shaders/.partial/, so a compile cut short is run again and leaves no partial .metallib.
rule("rojorhi.metal")
    set_extensions(".metal")

    before_build(function (target)
        local batch = target:sourcebatches()["rojorhi.metal"]
        local sources = table.unique(table.wrap(batch and batch.sourcefiles))
        table.sort(sources)
        if #sources == 0 then
            os.raise("rojorhi.metal: target '%s' has no .metal files", target:name())
        end

        -- The default macOS file system folds case, so the basename comparison does too.
        local owners = {}
        for _, source in ipairs(sources) do
            local name = path.basename(source)
            local key = name:lower()
            if owners[key] then
                os.raise("rojorhi.metal: '%s' and '%s' share output basename '%s'", owners[key], source, name)
            end
            owners[key] = source
        end

        local has_metal = is_host("macosx") and try {function ()
            os.runv("xcrun", {"-f", "metal"}); return true
        end}
        if not has_metal then
            cprint("${yellow}metal: metallib skipped, xcrun -f metal found no Metal toolchain")
            return
        end

        import("core.project.config")
        local metal = import("metal_compiler", {rootdir = os.scriptdir()})
        local info = metal.target_info(target:plat(), config.get("appledev"), target:arch())
        local compiler = metal(info)
        local outdir = path.join(target:targetdir(), "Shaders")
        local partial = path.join(outdir, ".partial")
        os.mkdir(partial)
        for _, source in ipairs(sources) do
            local lib = path.join(outdir, path.basename(source) .. ".metallib")
            local record = lib .. ".compiler"
            if not os.isfile(lib) or os.mtime(lib) < os.mtime(source)
                    or not os.isfile(record) or io.readfile(record) ~= compiler then
                cprint("${color.build.object}metal %s", source)
                os.rm(record)
                -- By the output's own name, which the metallib's bytes depend on.
                local staging = path.join(partial, path.filename(lib))
                os.rm(staging)
                os.runv("xcrun", {"-sdk", info.sdk, "metal", "-std=metal4.0", info.min_flag, "-o", staging,
                                  source})
                local ok, message = metal.require_target(staging, info)
                if not ok then
                    os.tryrm(staging)
                    os.raise("rojorhi.metal: %s", message)
                end
                os.mv(staging, lib)
                io.writefile(record, compiler)
            end
        end
    end)
