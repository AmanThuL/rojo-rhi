-- Bootstrap for a standalone configure of this component: the vendored dependencies its targets
-- compile and run against, at the same pins a host project uses. A host has a setup task of its
-- own and never includes this file, so exactly one `setup` task exists per project root.
--
-- Everything lands in <project root>/ThirdParty, which is the directory the targets default to
-- when no host overrides it.
local metalcpp_pin = "release/metal-cpp_macOS26.4_iOS26.4"
local metalcpp_commit = "c595afef4a5dc388f4047cd0c69f9e7f9468d9ed"
-- Dear ImGui, the docking branch (1.93.0 WIP), at the same commit as the consumer's pin. It is test-only: the
-- adapter's cases compile its core files, and nothing else links it. Git verifies the commit.
local imgui_pin = "83f668625ad45364de71d385aeb6a5dd04bee02e"
-- The Vulkan headers a vulkan build compiles against, fetched on Windows and x86-64 Linux by the commit of tag
-- v1.4.363, the header version of the Vulkan SDK the floor was measured with. Git verifies the commit. The backend
-- links no Vulkan library, so a build needs no SDK.
local vulkan_headers_tag = "v1.4.363"
local vulkan_headers_pin = "6802bb4733b63ed5efd3adb308a6c885ef180ea1"
-- Fetched only with --android, on any host: the NDK an Android build compiles with and the Khronos validation layer a
-- run on an Android device loads. The NDK has one archive for each host, each checked by its own SHA-256, and the
-- revision is checked again in its source.properties. Of the layer's libraries only the two 64-bit ones are kept. The
-- Vulkan headers above are fetched too.
local android_ndk_pin = "r30"
local android_ndk_revision = "30.0.16248370"
local android_ndk_sha256 = {
    darwin = "d125634de97b26deb1e1bb1a562f9d839aa5803d1784a1e414485f5ccbe6739f",
    linux = "753611f410d002cfcd3f3dc2ef49aad532089d3180b436c060a90bf0fcb64df2",
    windows = "b830098aaf18b67a42eb831c404e15e5f2990a474f054ac145b0bc957ac6d729",
}
local android_layers_pin = "1.4.363.1"
local android_layers_sha256 = "2c17b00a95b18fd63244b27332ef86f45c9269769f798a6261ce80b869c41af4"
local android_layers_abis = {"arm64-v8a", "x86_64"}
-- Every downloaded archive is checked by its SHA-256 before anything is extracted from it, and the
-- Slang compiler binary is checked again by its own hash after extraction. metal-cpp is pinned by
-- commit, which git verifies.
local slang_pin    = "v2026.14.1"
local slang_sha256 = "a1c5ecae0d2425b13fe7f616686f2df7cc7028d3f6a85fb717497cf98bee3d0a"
local slang_macos_archive_sha256 = "2976c3a9a6f4d77b5734d00b5d841d1ff087d9965d9006b9b4d73edd0062cb7d"
-- The Windows archive's compiler, checked by the hash of bin/slangc.exe.
local slang_windows_sha256 = "b9f786a651569aa4f968e4014d04b6e2f4f1a6c9584f47ea9f4ccc841fdeeeeb"
local slang_windows_archive_sha256 = "5ed0a59d650a0af0aca45d5db4e083b3d8fb5cea05748747dd95dfbe9c580658"
-- The Linux x86-64 archive's compiler, checked by the hash of bin/slangc and of the two libraries a compile loads from
-- the archive: the one slangc links and the GLSL module it opens for every target. The Null backend builds on Linux,
-- and on x86-64 so does the Vulkan backend (whose device creation refuses there); their shader rule needs Slang.
local slang_linux_files = {
    {path = "bin/slangc", sha256 = "a77714aea1b997c7919c7796066f207e10a8a9cbff3fdff56c6aadd51f26fc3d"},
    {path = "lib/libslang-compiler.so.0.2026.14.1",
     sha256 = "b1090648853ef4ca4a7e76b329572030d595587af4a707cb4cf27d6d9543958a"},
    {path = "lib/libslang-glsl-module-2026.14.1.so",
     sha256 = "70f720815d5a0fbcfb37318b3732e6dd2e8d3623b1270966411c06cd058fb8c8"},
}
local slang_linux_archive_sha256 = "d7c02e044b5f2f4ceb8e220a2cf8f7d053418db1877da2656fb59e1ce545f8dd"
-- The shader compiler Slang loads to produce DXIL on Windows, placed beside slangc.exe.
local dxc_pin    = "v1.9.2607"
local dxc_archive = "dxc_2026_07_29.zip"
local dxc_sha256 = "a1dfb116ba3eeae6a1582291b53a8e7bf65ad760676bd3194685c8f7367cd241"
-- The D3D12 runtime a Windows executable loads from beside itself: the Agility SDK (its headers and
-- D3D12Core.dll with the debug layer) and WARP, the software adapter for a machine with no GPU. Each
-- pin is the SHA-256 of the NuGet package, checked before anything is extracted from it.
local agility_pin    = "1.619.6"
local agility_sha256 = "08f0489281401aa430fc37322d6c3fc98a8025175aacd714c10d562f4963f1e9"
local warp_pin       = "1.0.21"
local warp_sha256    = "ea44b77eb30eec14427193e20f40cdb2e4c31ed11ab39cb880538fdf4bac2681"
-- The FidelityFX SDK's upscaler runtime a D3D12 executable loads from beside itself, and the API headers that declare
-- it: raw files of the tag (commit 60f4ea81909200d8542eca14dccb2628b763a9a3), each checked by the SHA-256 of the file
-- downloaded. The headers keep their layout under Kits/FidelityFX, which ffx_upscale.h's relative includes need; the
-- DLLs are the AMD-signed ones of signedbin/, under the binary licence in license.md.
local fidelityfx_pin = "v2.3.0"
local fidelityfx_files = {
    {from = "Kits/FidelityFX/api/include/ffx_api.h", to = "include/api/include/ffx_api.h",
     sha256 = "e1a9d1b559eaf75f4cb401f1c43a66e2f3dc9621abfeb58b9c6fac56443177fd"},
    {from = "Kits/FidelityFX/api/include/ffx_api.hpp", to = "include/api/include/ffx_api.hpp",
     sha256 = "e1fab07fa9ab489db74813e6b754fc91dad6ded68870ab558002e92b6a32566a"},
    {from = "Kits/FidelityFX/api/include/ffx_api_loader.h", to = "include/api/include/ffx_api_loader.h",
     sha256 = "18d1901dbbc881e8131b91c65ad44bb3b4a1de6c31435d5b75236f16727ba80e"},
    {from = "Kits/FidelityFX/api/include/ffx_api_types.h", to = "include/api/include/ffx_api_types.h",
     sha256 = "cc0adc0ffc804dd7cd03c39c15581b575e416383177ffe95060201d52cc0fc49"},
    {from = "Kits/FidelityFX/api/include/dx12/ffx_api_dx12.h", to = "include/api/include/dx12/ffx_api_dx12.h",
     sha256 = "c9afbc3c4c673723e9e5369a666f0ff54560543b5a93537f8ff453bf1c3bf530"},
    {from = "Kits/FidelityFX/api/include/dx12/ffx_api_dx12.hpp", to = "include/api/include/dx12/ffx_api_dx12.hpp",
     sha256 = "31972deed9c5b94243eb72c97e24c1b4e1a0171ae0d0109f7fe842b6efdeddc7"},
    {from = "Kits/FidelityFX/upscalers/include/ffx_upscale.h", to = "include/upscalers/include/ffx_upscale.h",
     sha256 = "65be36d5653eb71c10379e0204f7bb7cd6a8aeec96e6f8cffc5f59ffeb1f89bf"},
    {from = "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_dx12.dll", to = "bin/amd_fidelityfx_loader_dx12.dll",
     sha256 = "e2d85aa05a9bd9ed8b38935fdf5199372cca6f74c12015143bb6f945ee1608aa"},
    {from = "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_dx12.dll", to = "bin/amd_fidelityfx_upscaler_dx12.dll",
     sha256 = "d0dcccc74a43c44ba435b7a369b456e0970d8a4464e4bd683119b374f2c9fb46"},
    {from = "Kits/FidelityFX/docs/license.md", to = "license.md",
     sha256 = "6757f2fec461238da6f84f83536ec195e8c036b1773a06f6f34301b9ed8c0963"},
}
-- Fetched only with --rojorhi_dlss=y: the DLSS SDK's NGX headers, the NGX static libraries the D3D12 backend links (static
-- and dynamic CRT, release and debug CRT), the release DLSS runtime a D3D12 executable loads from beside itself, and
-- NVIDIA's licence: raw files of the tag (commit 9981c6350dc58c0ce21f024fd65e31e851c31689), each checked by the SHA-256
-- of the file downloaded. NGX finds the driver's NGX core itself; the DLL is NVIDIA's signed binary, under the licence in
-- LICENSE.txt.
local dlss_pin = "v310.9.16"
local dlss_files = {
    {from = "include/nvsdk_ngx.h", to = "include/nvsdk_ngx.h",
     sha256 = "dc38e7467cf415379c9d12ae1b6e4a494c453ed92720fb53e92aecb523e7b848"},
    {from = "include/nvsdk_ngx_defs.h", to = "include/nvsdk_ngx_defs.h",
     sha256 = "ea23f33497cd274860d1c25a97644fce807dcb0037c594547203343103fad03e"},
    {from = "include/nvsdk_ngx_params.h", to = "include/nvsdk_ngx_params.h",
     sha256 = "943bc8cc5cdae03b6303016fbad3183636f2335ae27a2d18776798c3b4efabbc"},
    {from = "include/nvsdk_ngx_helpers.h", to = "include/nvsdk_ngx_helpers.h",
     sha256 = "5bcbadfe7478b802cf6d3aca4dc5ddd7d0889b99726e69c63f9e9bd555f44471"},
    {from = "include/nvsdk_ngx_helpers_d3d.h", to = "include/nvsdk_ngx_helpers_d3d.h",
     sha256 = "ec75224f36ed6580baaf250fa83620405ad81a1d98c2c436654a0c9cf6a6b8ba"},
    {from = "include/nvsdk_ngx_helpers_cuda.h", to = "include/nvsdk_ngx_helpers_cuda.h",
     sha256 = "f2851a76107bdf4fbcb7b261f3c35573c312d8ecb4bc18fb02d9e2cec7705042"},
    {from = "lib/Windows_x86_64/x64/nvsdk_ngx_s.lib", to = "lib/nvsdk_ngx_s.lib",
     sha256 = "7b9a5239c1145af5f645ab472aa066f9ea79db36ac819562312aae69d65f3765"},
    {from = "lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib", to = "lib/nvsdk_ngx_s_dbg.lib",
     sha256 = "d4beb60cfd83468ea1f58ac885c3e826011a1199e358ba159e7fa0604ace290e"},
    {from = "lib/Windows_x86_64/x64/nvsdk_ngx_d.lib", to = "lib/nvsdk_ngx_d.lib",
     sha256 = "bc43df9ec032004fde681d3e3afd01cde239e03a0125b822e88674c84287f99c"},
    {from = "lib/Windows_x86_64/x64/nvsdk_ngx_d_dbg.lib", to = "lib/nvsdk_ngx_d_dbg.lib",
     sha256 = "3f804d50b0323baa2c4976c4c94e2454c4a3f9c6c04e7d1f2302392d5add0009"},
    {from = "lib/Windows_x86_64/rel/nvngx_dlss.dll", to = "bin/nvngx_dlss.dll",
     sha256 = "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e"},
    {from = "LICENSE.txt", to = "LICENSE.txt",
     sha256 = "d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0"},
}
-- Fetched only with --rojorhi_xess=y: the XeSS SDK's API headers, the XeSS runtime a D3D12 executable loads from beside
-- itself, Intel's licence and the third-party notices it names: raw files of the tag (commit
-- 8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0), each checked by the SHA-256 of the file downloaded. The headers keep their
-- layout under xess/, which xess_d3d12.h's include of xess.h needs; the DLL is Intel's signed binary, under the licence in
-- LICENSE.txt.
local xess_pin = "v3.0.2"
local xess_files = {
    {from = "inc/xess/xess.h", to = "include/xess/xess.h",
     sha256 = "98dc435f5aed252d83a161fc1f86223f20c67eb863214fe3b5cb215a3f6e3319"},
    {from = "inc/xess/xess_d3d12.h", to = "include/xess/xess_d3d12.h",
     sha256 = "a582a60c3e39ee6fd6aa4871e23082cfb5ec510f98a19fc04acf7a7edb2f6b6c"},
    {from = "bin/libxess.dll", to = "bin/libxess.dll",
     sha256 = "251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7"},
    {from = "LICENSE.txt", to = "LICENSE.txt",
     sha256 = "784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df"},
    {from = "third-party-programs.txt", to = "third-party-programs.txt",
     sha256 = "e8d8899dbfc4de0e8ca25560be9358e03c1405d7c956d20a1838c3c709b9b51c"},
}

task("setup")
    -- An explicit (even empty) options table is required for -P to work with this task: a
    -- set_menu with no "options" key rejects -P as an unrecognized option outright.
    set_menu {usage = "xmake setup [--android]", description = "fetch the pinned third-party dependencies",
              options = {{nil, "android", "k", nil,
                          "Also fetch for an Android build: the NDK, the validation layer and the Vulkan headers"}}}
    on_run(function ()
        import("core.base.option")
        import("net.http")
        import("utils.archive")
        import("core.project.config")
        local thirdparty = path.join(os.projectdir(), "ThirdParty")

        -- Downloads a pinned archive and checks its SHA-256 before extracting it. Returns false when
        -- ThirdParty/<name> already holds that archive's files, else the directory it was extracted
        -- to; the caller copies what it keeps into ThirdParty/<name> and then calls finish_pin. The
        -- marker finish_pin writes is the last step, so an interrupted run is fetched again, and the
        -- marker counts only while the sentinel, a file the pin keeps (relative to its directory),
        -- still exists. xmake's own downloader, extractor and hash work the same on every host;
        -- utils.archive picks the extractor by the extension, so a NuGet package is saved under a
        -- .zip name. With unzip set, the system unzip extracts instead.
        local function fetch_pin(name, url, sha256, archive_name, sentinel, unzip)
            local dir = path.join(thirdparty, name)
            local marker = path.join(dir, ".archive-sha256")
            if os.isfile(marker) and io.readfile(marker):trim() == sha256 and os.isfile(path.join(dir, sentinel)) then
                return false
            end
            os.tryrm(dir)
            os.mkdir(thirdparty)
            local download = path.join(thirdparty, archive_name)
            os.tryrm(download)
            http.download(url, download)
            local actual = hash.sha256(download)
            if actual ~= sha256 then
                os.tryrm(download)
                raise("%s checksum mismatch; expected %s, got %s", url, sha256, actual)
            end
            local extract = path.join(thirdparty, ".extract-" .. name)
            os.tryrm(extract)
            if unzip then
                -- utils.archive is not relied on to keep executable bits, which a macOS compiler needs.
                os.mkdir(extract)
                os.execv("unzip", {"-q", "-o", download, "-d", extract})
            else
                archive.extract(download, extract)
            end
            os.rm(download)
            return extract
        end

        local function finish_pin(name, sha256, extract)
            os.rm(extract)
            io.writefile(path.join(thirdparty, name, ".archive-sha256"), sha256 .. "\n")
        end

        -- Fetches a pin made of single files instead of one archive: each file is downloaded and checked by its own
        -- SHA-256, and ThirdParty/<name> is replaced only once every file matched. The marker lists each file's hash and
        -- kept path, so a changed list is fetched again, and it counts only while every file it lists still exists.
        -- Returns the number of files fetched, 0 when ThirdParty/<name> already holds them.
        local function fetch_files(name, base_url, files)
            local dir = path.join(thirdparty, name)
            local marker = path.join(dir, ".archive-sha256")
            local lines = {}
            for _, file in ipairs(files) do
                table.insert(lines, file.sha256 .. "  " .. file.to)
            end
            local expected = table.concat(lines, "\n")
            local kept = os.isfile(marker) and (io.readfile(marker):gsub("\r", "")):trim() == expected
            for _, file in ipairs(files) do
                kept = kept and os.isfile(path.join(dir, file.to))
            end
            if kept then
                return 0
            end
            local fetch = path.join(thirdparty, ".fetch-" .. name)
            os.tryrm(fetch)
            for _, file in ipairs(files) do
                local url = base_url .. "/" .. file.from
                local download = path.join(fetch, file.to)
                os.mkdir(path.directory(download))
                http.download(url, download)
                local actual = hash.sha256(download)
                if actual ~= file.sha256 then
                    os.tryrm(fetch)
                    raise("%s checksum mismatch; expected %s, got %s", url, file.sha256, actual)
                end
            end
            os.tryrm(dir)
            os.mv(fetch, dir)
            io.writefile(marker, expected .. "\n")
            return #files
        end

        -- Fetches Dear ImGui by commit on every host, as metal-cpp is fetched, and checks that the core files are
        -- unmodified. backends/ is not checked: the adapter compiles none of it, and a checkout may carry a
        -- consumer's backend patch.
        local function fetch_imgui()
            local imgui = path.join(thirdparty, "imgui")
            -- A directory without a git HEAD is a fetch that was interrupted: fetch it again.
            if os.isdir(imgui) and not os.isdir(path.join(imgui, ".git")) then
                os.tryrm(imgui)
            end
            if not os.isdir(imgui) then
                os.mkdir(imgui)
                os.execv("git", {"-C", imgui, "init", "-q"})
                os.execv("git", {"-C", imgui, "remote", "add", "origin", "https://github.com/ocornut/imgui.git"})
                os.execv("git", {"-C", imgui, "fetch", "--depth", "1", "origin", imgui_pin})
                os.execv("git", {"-C", imgui, "checkout", "-q", "FETCH_HEAD"})
            end
            local head = os.iorunv("git", {"-C", imgui, "rev-parse", "HEAD"}):trim()
            assert(head == imgui_pin, format("%s is at %s; expected %s", imgui, head, imgui_pin))
            local core = {"imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp", "imgui.h",
                          "imgui_internal.h", "imconfig.h", "imstb_rectpack.h", "imstb_textedit.h", "imstb_truetype.h"}
            local args = {"-C", imgui, "diff", "--quiet", "HEAD", "--"}
            for _, file in ipairs(core) do
                table.insert(args, file)
            end
            local clean = try {function () os.iorunv("git", args); return true end}
            assert(clean, format("%s has modified core files (%s); restore them with git checkout, or delete the directory "
                                 .. "and run xmake setup again", imgui, table.concat(core, ", ")))
        end
        fetch_imgui()

        -- Fetches the Vulkan headers by commit and checks that the checkout is unmodified. The fetch runs in a staging
        -- directory that replaces ThirdParty/vulkan-headers only once its commit is checked out, so an interrupted fetch
        -- leaves nothing a later run would trust, and that run fetches again. A checkout at another commit is replaced
        -- the same way only when it is what an earlier pin left: no file changed, untracked or ignored, and one commit
        -- over HEAD, every ref and every reflog, as setup's depth-1 fetch makes it. Any other one is refused.
        local function fetch_vulkan_headers()
            local headers = path.join(thirdparty, "vulkan-headers")
            local modified = format("%s has modified files; restore them with git checkout, or delete the "
                                    .. "directory and run xmake setup again", headers)
            -- os.tryrm reports a failure only by its result, and os.mv onto a directory that stayed would move into it.
            local function remove(dir)
                os.tryrm(dir)
                assert(not os.exists(dir) and not os.islink(dir),
                       format("setup could not remove %s; close whatever holds a file in it, or delete the "
                              .. "directory, and run xmake setup again", dir))
            end
            local fetch = not os.isdir(path.join(headers, ".git"))
            if not fetch and os.iorunv("git", {"-C", headers, "rev-parse", "HEAD"}):trim() ~= vulkan_headers_pin then
                local status = os.iorunv("git", {"-C", headers, "status", "--porcelain", "--untracked-files=all",
                                                 "--ignored"})
                assert(status:trim() == "", modified)
                local commits = os.iorunv("git", {"-C", headers, "rev-list", "--all", "--reflog", "HEAD",
                                                  "--count"}):trim()
                assert(commits == "1", format("%s is not at %s and holds more than the one commit setup fetches (a "
                                              .. "commit, a branch or a stash of yours, or more history), so setup "
                                              .. "does not replace it; move or delete the directory and run xmake "
                                              .. "setup again", headers, vulkan_headers_pin))
                fetch = true
            end
            if fetch then
                local staging = path.join(thirdparty, ".fetch-vulkan-headers")
                remove(staging)
                os.mkdir(staging)
                os.execv("git", {"-C", staging, "init", "-q"})
                os.execv("git", {"-C", staging, "remote", "add", "origin", "https://github.com/KhronosGroup/Vulkan-Headers.git"})
                os.execv("git", {"-C", staging, "fetch", "--depth", "1", "origin", vulkan_headers_pin})
                os.execv("git", {"-C", staging, "checkout", "-q", "FETCH_HEAD"})
                remove(headers)
                os.mv(staging, headers)
            end
            local head = os.iorunv("git", {"-C", headers, "rev-parse", "HEAD"}):trim()
            assert(head == vulkan_headers_pin, format("%s is at %s; expected %s", headers, head, vulkan_headers_pin))
            local clean = try {function () os.iorunv("git", {"-C", headers, "diff", "--quiet", "HEAD", "--"}); return true end}
            assert(clean, modified)
        end

        -- A vulkan build compiles against the Vulkan headers, fetched on Windows and x86-64 Linux, and on any host with
        -- --android, only where the tree has Source/Backends/Vulkan.
        local has_vulkan = os.isdir(path.join(os.projectdir(), "Source/Backends/Vulkan"))

        -- An Android build is a cross-build from a desktop host, so its inputs are fetched here, before the branches by
        -- host that return early.
        if option.get("android") then
            local ndk_host = is_host("windows") and "windows" or is_host("macosx") and "darwin"
                             or is_host("linux") and os.arch() == "x86_64" and "linux"
            assert(ndk_host, format("xmake setup --android needs the Android NDK, which is published for macOS, "
                                    .. "Windows and x86-64 Linux hosts; this host is %s %s", os.host(), os.arch()))

            local ndk = path.join(thirdparty, "android-ndk")
            local ndk_zip = format("android-ndk-%s-%s.zip", android_ndk_pin, ndk_host)
            local ndk_url = "https://dl.google.com/android/repository/" .. ndk_zip
            -- The system unzip keeps the toolchain's executable bits and symlinks.
            local ndk_extract = fetch_pin("android-ndk", ndk_url, android_ndk_sha256[ndk_host], ndk_zip,
                                          "source.properties", not is_host("windows"))
            if ndk_extract then
                -- The archive holds one directory, which is moved and not copied: it is gigabytes.
                os.mv(path.join(ndk_extract, "android-ndk-" .. android_ndk_pin), ndk)
                finish_pin("android-ndk", android_ndk_sha256[ndk_host], ndk_extract)
            end
            local properties = path.join(ndk, "source.properties")
            local revision = io.readfile(properties):match("Pkg%.Revision%s*=%s*([%w%.%-]+)")
            assert(revision == android_ndk_revision,
                   format("%s is revision %s; expected %s", properties, tostring(revision), android_ndk_revision))

            local layers = path.join(thirdparty, "android-layers")
            local layer_library = "libVkLayer_khronos_validation.so"
            -- The pin counts only while every library is kept; a partial directory is fetched again.
            for _, abi in ipairs(android_layers_abis) do
                if not os.isfile(path.join(layers, abi, layer_library)) then
                    os.tryrm(path.join(layers, ".archive-sha256"))
                end
            end
            local layers_zip = format("android-binaries-%s.zip", android_layers_pin)
            local layers_release = "https://github.com/KhronosGroup/Vulkan-ValidationLayers/releases/download"
            local layers_url = format("%s/vulkan-sdk-%s/%s", layers_release, android_layers_pin, layers_zip)
            local layers_extract = fetch_pin("android-layers", layers_url, android_layers_sha256, layers_zip,
                                             path.join("arm64-v8a", layer_library))
            if layers_extract then
                os.mkdir(layers)
                local binaries = path.join(layers_extract, "android-binaries-" .. android_layers_pin)
                for _, abi in ipairs(android_layers_abis) do
                    os.mv(path.join(binaries, abi), path.join(layers, abi))
                end
                finish_pin("android-layers", android_layers_sha256, layers_extract)
            end

            if has_vulkan then
                fetch_vulkan_headers()
            end
            print("android setup done: ndk %s (%s), validation layer %s%s", android_ndk_pin, android_ndk_revision,
                  android_layers_pin, has_vulkan and format(", vulkan-headers %s", vulkan_headers_tag) or "")
            print('configure with: xmake f -p android -a arm64-v8a --ndk="%s" --ndk_sdkver=34 -m debug '
                  .. "--rojorhi_backend=%s -y", ndk, has_vulkan and "vulkan" or "null")
        end

        if is_host("windows") then
            -- Slang and the D3D12 runtime are fetched on Windows: the shader checks need Slang and
            -- no Metal toolchain, and the D3D12 executables load the Agility SDK and WARP.
            if has_vulkan then
                fetch_vulkan_headers()
            end
            local agility_url = format("https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/%s/microsoft.direct3d.d3d12.%s.nupkg",
                                       agility_pin, agility_pin)
            local agility_extract = fetch_pin("agility", agility_url, agility_sha256, format("agility-%s.zip", agility_pin),
                                              path.join("bin", "D3D12Core.dll"))
            if agility_extract then
                local agility = path.join(thirdparty, "agility")
                os.mkdir(path.join(agility, "bin"))
                os.cp(path.join(agility_extract, "build", "native", "include"), path.join(agility, "include"))
                os.cp(path.join(agility_extract, "build", "native", "bin", "x64", "D3D12Core.dll"), path.join(agility, "bin"))
                os.cp(path.join(agility_extract, "build", "native", "bin", "x64", "d3d12SDKLayers.dll"), path.join(agility, "bin"))
                os.cp(path.join(agility_extract, "LICENSE.txt"), agility)
                finish_pin("agility", agility_sha256, agility_extract)
            end
            local warp_url = format("https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.warp/%s/microsoft.direct3d.warp.%s.nupkg",
                                    warp_pin, warp_pin)
            local warp_extract = fetch_pin("warp", warp_url, warp_sha256, format("warp-%s.zip", warp_pin),
                                           path.join("bin", "d3d10warp.dll"))
            if warp_extract then
                local warp = path.join(thirdparty, "warp")
                os.mkdir(path.join(warp, "bin"))
                os.cp(path.join(warp_extract, "build", "native", "bin", "x64", "d3d10warp.dll"), path.join(warp, "bin"))
                os.cp(path.join(warp_extract, "LICENSE.TXT"), warp)
                finish_pin("warp", warp_sha256, warp_extract)
            end
            local fidelityfx_url = format("https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/%s",
                                          fidelityfx_pin)
            local fidelityfx_fetched = fetch_files("fidelityfx", fidelityfx_url, fidelityfx_files)
            if fidelityfx_fetched > 0 then
                print("fidelityfx %s: %d files fetched, each matched its SHA-256", fidelityfx_pin, fidelityfx_fetched)
            end
            -- DLSS and XeSS are fetched only for a configure that opted into them, --rojorhi_dlss=y or --rojorhi_xess=y;
            -- fetching is accepting the SDK's licence, so a default setup fetches neither.
            config.load()
            local fetched_sdks = {}
            if config.get("rojorhi_dlss") then
                local dlss_fetched = fetch_files("dlss", format("https://raw.githubusercontent.com/NVIDIA/DLSS/%s", dlss_pin), dlss_files)
                if dlss_fetched > 0 then
                    print("dlss %s: %d files fetched, each matched its SHA-256", dlss_pin, dlss_fetched)
                end
                table.insert(fetched_sdks, "dlss " .. dlss_pin)
                print("dlss licence, accepted by --rojorhi_dlss=y: %s", path.join(thirdparty, "dlss", "LICENSE.txt"))
            end
            if config.get("rojorhi_xess") then
                local xess_fetched = fetch_files("xess", format("https://raw.githubusercontent.com/intel/xess/%s", xess_pin), xess_files)
                if xess_fetched > 0 then
                    print("xess %s: %d files fetched, each matched its SHA-256", xess_pin, xess_fetched)
                end
                table.insert(fetched_sdks, "xess " .. xess_pin)
                print("xess licence, accepted by --rojorhi_xess=y: %s", path.join(thirdparty, "xess", "LICENSE.txt"))
            end

            local slang = path.join(thirdparty, "slang")
            local slangc = path.join(slang, "bin", "slangc.exe")
            local slang_zip = format("slang-%s-windows-x86_64.zip", slang_pin:sub(2))
            local slang_url = format("https://github.com/shader-slang/slang/releases/download/%s/%s",
                                     slang_pin, slang_zip)
            local slang_extract = fetch_pin("slang", slang_url, slang_windows_archive_sha256, slang_zip,
                                            path.join("bin", "slangc.exe"))
            if slang_extract then
                os.mkdir(slang)
                os.cp(path.join(slang_extract, "*"), slang)
                finish_pin("slang", slang_windows_archive_sha256, slang_extract)
            end
            local slang_hash = hash.sha256(slangc)
            assert(slang_hash == slang_windows_sha256,
                   format("%s checksum mismatch; expected %s, got %s", slangc, slang_windows_sha256, slang_hash))

            local dxc_url = format("https://github.com/microsoft/DirectXShaderCompiler/releases/download/%s/%s",
                                   dxc_pin, dxc_archive)
            local dxc_extract = fetch_pin("dxc", dxc_url, dxc_sha256, dxc_archive, path.join("bin", "x64", "dxc.exe"))
            -- The pin counts only while all three binaries are kept; a partial directory is fetched again.
            if not dxc_extract then
                for _, file in ipairs({"dxcompiler.dll", "dxil.dll"}) do
                    if not os.isfile(path.join(thirdparty, "dxc", "bin", "x64", file)) then
                        os.tryrm(path.join(thirdparty, "dxc"))
                        dxc_extract = fetch_pin("dxc", dxc_url, dxc_sha256, dxc_archive, path.join("bin", "x64", "dxc.exe"))
                        break
                    end
                end
            end
            if dxc_extract then
                local dxc = path.join(thirdparty, "dxc")
                os.mkdir(path.join(dxc, "bin", "x64"))
                for _, file in ipairs({"dxc.exe", "dxcompiler.dll", "dxil.dll"}) do
                    os.cp(path.join(dxc_extract, "bin", "x64", file), path.join(dxc, "bin", "x64"))
                end
                for _, license in ipairs(os.files(path.join(dxc_extract, "LICENSE*"))) do
                    os.cp(license, dxc)
                end
                finish_pin("dxc", dxc_sha256, dxc_extract)
            end
            -- Slang loads dxcompiler.dll and dxil.dll from beside slangc.exe, so a refetched Slang
            -- gets them again here.
            for _, file in ipairs({"dxc.exe", "dxcompiler.dll", "dxil.dll"}) do
                local from = path.join(thirdparty, "dxc", "bin", "x64", file)
                local to = path.join(slang, "bin", file)
                assert(os.isfile(from), format("%s is missing; delete ThirdParty/dxc and run xmake setup again", from))
                if not os.isfile(to) or hash.sha256(to) ~= hash.sha256(from) then
                    os.cp(from, to)
                end
            end
            print("setup done: slang %s, agility %s, warp %s, dxc %s, fidelityfx %s, %s, imgui %s%s",
                  slang_pin, agility_pin, warp_pin, dxc_pin, fidelityfx_pin,
                  #fetched_sdks > 0 and table.concat(fetched_sdks, ", ") or "no DLSS or XeSS", imgui_pin:sub(1, 8),
                  has_vulkan and format(", vulkan-headers %s", vulkan_headers_tag) or "")
            return
        end
        if is_host("linux") and os.arch() == "x86_64" then
            if has_vulkan then
                fetch_vulkan_headers()
            end
            -- The system unzip keeps slangc's executable bit, as on macOS.
            local slang = path.join(thirdparty, "slang")
            local slangc = path.join(slang, "bin", "slangc")
            local slang_zip = format("slang-%s-linux-x86_64.zip", slang_pin:sub(2))
            local slang_url = format("https://github.com/shader-slang/slang/releases/download/%s/%s",
                                     slang_pin, slang_zip)
            -- Why ThirdParty/slang is not the pin's install, or nil when it is: each checked file present with its
            -- hash, and slangc executable.
            local function slang_fault()
                for _, file in ipairs(slang_linux_files) do
                    local at = path.join(slang, file.path)
                    if not os.isfile(at) then
                        return format("%s is missing", at)
                    end
                    local actual = hash.sha256(at)
                    if actual ~= file.sha256 then
                        return format("%s checksum mismatch; expected %s, got %s", at, file.sha256, actual)
                    end
                end
                if not os.isexec(slangc) then
                    return format("%s is not executable", slangc)
                end
            end
            local slang_extract = fetch_pin("slang", slang_url, slang_linux_archive_sha256, slang_zip,
                                            path.join("bin", "slangc"), true)
            local kept_fault = not slang_extract and slang_fault()
            if kept_fault then
                -- A kept install that fails its checks is fetched again, once.
                print("setup: %s; fetching slang %s again", kept_fault, slang_pin)
                os.rm(path.join(slang, ".archive-sha256"))
                slang_extract = fetch_pin("slang", slang_url, slang_linux_archive_sha256, slang_zip,
                                          path.join("bin", "slangc"), true)
            end
            if slang_extract then
                os.mkdir(slang)
                os.execv("cp", {"-Rp", slang_extract .. "/.", slang})
                -- The layout check compares slangc's time with its stamp, and cp -p keeps the release's older time,
                -- so the installed compiler is dated now: a layout made by another compiler is checked again.
                os.touch(slangc, {atime = os.time(), mtime = os.time()})
                finish_pin("slang", slang_linux_archive_sha256, slang_extract)
            end
            local fault = slang_fault()
            assert(not fault, fault)
            print("setup done: slang %s, imgui %s%s", slang_pin, imgui_pin:sub(1, 8),
                  has_vulkan and format(", vulkan-headers %s", vulkan_headers_tag) or "")
            return
        end
        if is_host("linux") then
            -- The pin has a Linux archive for x86-64 only here; os.arch() is the host's, whatever -a configured.
            print("setup done: imgui %s; no pinned Slang for Linux on %s, so place slangc at %s",
                  imgui_pin:sub(1, 8), os.arch(), path.join(thirdparty, "slang", "bin", "slangc"))
            return
        end
        if not is_host("macosx") then
            print("setup done: imgui %s, nothing else to fetch on %s", imgui_pin:sub(1, 8), os.host())
            return
        end
        local metalcpp = path.join(thirdparty, "metal-cpp")
        local slang = path.join(thirdparty, "slang")
        if not os.isdir(metalcpp) then
            os.mkdir(metalcpp)
            os.execv("git", {"-C", metalcpp, "init", "-q"})
            os.execv("git", {"-C", metalcpp, "remote", "add", "origin",
                             "https://github.com/apple/metal-cpp.git"})
            os.execv("git", {"-C", metalcpp, "fetch", "--depth", "1", "origin", metalcpp_commit})
            os.execv("git", {"-C", metalcpp, "checkout", "-q", "FETCH_HEAD"})
        end
        local metalcpp_head = os.iorunv("git", {"-C", metalcpp, "rev-parse", "HEAD"}):trim()
        assert(metalcpp_head == metalcpp_commit,
               format("%s is at %s; expected %s", metalcpp, metalcpp_head, metalcpp_commit))
        os.execv("git", {"-C", metalcpp, "diff", "--quiet", "HEAD", "--"})

        local slangc = path.join(slang, "bin/slangc")
        local slang_zip = format("slang-%s-macos-aarch64.zip", slang_pin:sub(2))
        local slang_url = format("https://github.com/shader-slang/slang/releases/download/%s/%s",
                                 slang_pin, slang_zip)
        local slang_extract = fetch_pin("slang", slang_url, slang_macos_archive_sha256, slang_zip,
                                        path.join("bin", "slangc"), true)
        if slang_extract then
            os.mkdir(slang)
            os.execv("cp", {"-Rp", slang_extract .. "/.", slang})
            -- As on Linux: cp -p keeps the release's older time, which the layout check compares with its stamp.
            os.touch(slangc, {atime = os.time(), mtime = os.time()})
            try {
                function ()
                    os.execv("xattr", {"-dr", "com.apple.quarantine", slang})
                end
            }
            finish_pin("slang", slang_macos_archive_sha256, slang_extract)
        end
        local slang_hash = hash.sha256(slangc)
        assert(slang_hash == slang_sha256,
               format("%s checksum mismatch; expected %s, got %s", slangc, slang_sha256, slang_hash))

        print("setup done: metal-cpp %s, slang %s, imgui %s", metalcpp_pin, slang_pin, imgui_pin:sub(1, 8))
    end)
