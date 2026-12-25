-- What the rules that compile MSL share: the macOS they target, and the identity of the Metal compiler behind
-- `xcrun -sdk macosx metal`. A rule imports this module from this directory, on a macOS host with the toolchain only.
--
-- Every compile passes minimum_flag(), so what it builds targets the hardware floor, macOS 26, whatever macOS
-- builds it; without the flag the AIR targets the build host's macOS.
--
-- Calling the module returns the identity, as one line, which the rules record beside their outputs, so that another
-- compiler, SDK or floor builds them again.
--
-- It is the first line of `metal --version`, the compiler's version and build, and the macOS SDK's version, which the
-- compiler writes into its AIR and metallibs. The other lines of `--version` are left out: the target names the host's
-- system and the install directory is a mount point that changes with no change of compiler. The Metal standard library
-- is the toolchain's own, so the version covers it. A probe that fails or prints nothing fails the build. The floor
-- comes last. MACOSX_DEPLOYMENT_TARGET is left out: minimum_flag() overrides it.

-- The oldest macOS the compiled Metal code loads on.
function floor()
    return "26.0"
end

function minimum_flag()
    return "-mmacosx-version-min=" .. floor()
end

function main()
    local function probe(args)
        local output, failure
        try {function ()
            output = os.iorunv("xcrun", args)
        end, catch {function (errors)
            failure = tostring(errors)
        end}}
        local line = output and output:match("[^\r\n]+")
        line = line and line:trim()
        if not line or line == "" then
            os.raise("metal_compiler: `xcrun %s` %s, so the Metal toolchain cannot be identified; install it with "
                     .. "`xcodebuild -downloadComponent MetalToolchain`", table.concat(args, " "),
                     failure and ("failed (" .. failure .. ")") or "printed nothing")
        end
        return line
    end
    return format("%s, SDK %s, minimum macOS %s", probe({"-sdk", "macosx", "metal", "--version"}),
                  probe({"-sdk", "macosx", "--show-sdk-version"}), floor())
end
