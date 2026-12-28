-- What the rules that compile MSL share: the target OS (macOS, iOS device or iOS simulator), its SDK, deployment
-- floor, minimum-version flag and metallib target byte, and the identity of the Metal compiler behind
-- `xcrun -sdk <sdk> metal`. A rule imports this module from this directory, on a macOS host with the toolchain only.
--
-- Every compile passes target_info().min_flag, so what it builds targets the hardware floor, 26.0, whatever macOS
-- builds it; without the flag the AIR targets the build host's OS.
--
-- Calling the module returns the identity, as one line, which the rules record beside their outputs, so that another
-- compiler, SDK, target OS or floor builds them again.
--
-- It is the first line of `metal --version`, the compiler's version and build, and the target SDK's version, which the
-- compiler writes into its AIR and metallibs. The other lines of `--version` are left out: the target names the host's
-- system and the install directory is a mount point that changes with no change of compiler. The Metal standard library
-- is the toolchain's own, so the version covers it. A probe that fails or prints nothing fails the build. The target OS
-- and floor come last. MACOSX_DEPLOYMENT_TARGET is left out: min_flag overrides it.

-- The oldest macOS or iOS the compiled Metal code loads on.
function floor()
    return "26.0"
end

function target_info(plat, appledev, arch)
    import("core.project.config")
    plat = plat or config.get("plat")
    if plat == "iphoneos" then
        appledev = appledev or config.get("appledev")
        arch = arch or config.get("arch")
        local simulator = appledev == "simulator" or arch == "x86_64" or arch == "i386"
        if simulator then
            return {sdk = "iphonesimulator", name = "iOS simulator", os_byte = 0x87,
                    min_flag = "-mios-simulator-version-min=" .. floor()}
        end
        return {sdk = "iphoneos", name = "iOS", os_byte = 0x82,
                min_flag = "-miphoneos-version-min=" .. floor()}
    end
    return {sdk = "macosx", name = "macOS", os_byte = 0x81,
            min_flag = "-mmacosx-version-min=" .. floor()}
end

function minimum_flag(info)
    return (info or target_info()).min_flag
end

-- A metallib starts with `MTLB`, names its target OS at byte 11 (0x81 macOS, 0x82 iOS, 0x87 iOS simulator), and holds
-- its version at bytes 12 to 15, major then minor, little-endian; bytes are counted from 0.
function require_target(library, info)
    info = info or target_info()
    local data = os.isfile(library) and io.readfile(library, {encoding = "binary"}) or nil
    local head = data and data:sub(1, 16) or ""
    local found = "no metallib header"
    if #head == 16 and head:sub(1, 4) == "MTLB" then
        local system = head:byte(12) == info.os_byte and info.name or format("OS 0x%02x", head:byte(12))
        found = format("%s %d.%d", system, head:byte(13) + 256 * head:byte(14),
                       head:byte(15) + 256 * head:byte(16))
    end
    local expected = info.name .. " " .. floor()
    if found ~= expected then
        return false, format("%s targets %s, not %s", library, found, expected)
    end
    return true
end

function main(info)
    info = info or target_info()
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
    return format("%s, SDK %s, minimum %s %s", probe({"-sdk", info.sdk, "metal", "--version"}),
                  probe({"-sdk", info.sdk, "--show-sdk-version"}), info.name, floor())
end
