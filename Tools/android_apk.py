#!/usr/bin/env python3
"""Make a signed debug APK that runs an example's Android shared library as a NativeActivity.

    python Tools/android_apk.py build/android/arm64-v8a/debug/examples/02_Triangle/lib02_Triangle.so \\
        --add ThirdParty/android-layers/arm64-v8a/libVkLayer_khronos_validation.so

The APK holds no Java code: the activity loads the library, which carries the NDK's android_native_app_glue. It is
debuggable, and `--add` packages further libraries beside the app's: Android's Vulkan loader finds a layer there, so a
build that enables the validation layer needs it added. Every library must be of one ABI and aligned to 16 KiB pages.

It needs the Android SDK (ANDROID_HOME, or where Android Studio installs it) with build-tools and a platform, and a JDK
(JAVA_HOME, or java and keytool on PATH). The newest of each is used, a final release before its previews. The first APK
leaves its debug key beside it; it is a throwaway key, so it stays in the build output.

Exit codes: 0 the APK was written and verified, 2 the command refused or a tool failed.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Callable

ABIS = {183: "arm64-v8a", 62: "x86_64"}
PAGE = 16384
MIN_SDK = 34  # The API level the NDK builds for.
TARGET_SDK = 36
KEY_PASSWORD = "android"
PT_LOAD = 1
EXIT_OK, EXIT_REFUSED = 0, 2

Runner = Callable[[list[str], "dict[str, str]"], "tuple[int, str]"]


class Refusal(Exception):
    """The command cannot go on. The message says why."""


def run_tool(argv: list[str], env: dict[str, str]) -> tuple[int, str]:
    try:
        done = subprocess.run(argv, env=env, stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8",
                              errors="replace")
    except OSError as error:
        return 127, str(error)
    return done.returncode, done.stdout + done.stderr


def elf_facts(path: Path) -> tuple[str, int]:
    """The ABI of a 64-bit Android library and the smallest alignment of its loadable segments."""
    try:
        with path.open("rb") as file:
            header = file.read(64)
            if len(header) < 64 or header[:6] != b"\x7fELF\x02\x01":
                raise Refusal(f"not a 64-bit little-endian ELF library: {path}")
            machine = struct.unpack_from("<H", header, 18)[0]
            if machine not in ABIS:
                raise Refusal(f"{path} is for ELF machine {machine}; the ABIs are {', '.join(ABIS.values())}")
            offset = struct.unpack_from("<Q", header, 32)[0]
            size, count = struct.unpack_from("<HH", header, 54)
            aligns = []
            for index in range(count):
                file.seek(offset + index * size)
                segment = file.read(56)
                if len(segment) < 56:
                    raise Refusal(f"{path} is cut short in its program headers")
                if struct.unpack_from("<I", segment)[0] == PT_LOAD:
                    aligns.append(struct.unpack_from("<Q", segment, 48)[0])
    except OSError as error:
        raise Refusal(f"cannot read {path}: {error}") from error
    if not aligns:
        raise Refusal(f"{path} has no loadable segment")
    return ABIS[machine], min(aligns)


def app_name(library: Path) -> str:
    match = re.fullmatch(r"lib([A-Za-z0-9_-]+)\.so", library.name)
    if not match:
        raise Refusal(f"the app's library must be named lib<name>.so, not {library.name}")
    return match[1]


def package_name(name: str) -> str:
    """A Java package for the example `name`: its leading number and what no identifier holds are left out."""
    segment = re.sub(r"^[^a-z]+", "", re.sub(r"[^a-z0-9_]", "_", name.lower()))
    return "org.rojorhi.example." + (segment or "app")


def manifest(package: str, name: str) -> str:
    # `configChanges` keeps the activity through a rotation, so the program sees its window change size. `singleTask`
    # keeps a second launch from starting a second copy of the program in the process.
    return f"""<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="{package}" android:versionCode="1" android:versionName="1">
    <uses-sdk android:minSdkVersion="{MIN_SDK}" android:targetSdkVersion="{TARGET_SDK}" />
    <application android:label="{name}" android:debuggable="true" android:hasCode="false"
        android:extractNativeLibs="false">
        <activity android:name="android.app.NativeActivity" android:exported="true" android:launchMode="singleTask"
            android:theme="@android:style/Theme.NoTitleBar.Fullscreen"
            android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboard|keyboardHidden|density|uiMode">
            <meta-data android:name="android.app.lib_name" android:value="{name}" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
"""


def tool_file(tool: str) -> str:
    """The file name of an SDK or JDK tool on this host."""
    return tool + ".exe" if sys.platform == "win32" else tool


def version_key(name: str) -> tuple[list[int], bool, list[int]]:
    """Orders the SDK's version folders: 35.0.0-rc1 comes before 35.0.0, and android-36 before android-36-ext18."""
    base, preview, number = re.fullmatch(r"(.*?)(-(?:rc|alpha|beta)(.*))?", name).groups()
    return numbers(base), preview is None, numbers(number or "")


def numbers(text: str) -> list[int]:
    return [int(part) for part in re.findall(r"\d+", text)]


def newest(directory: Path, *holding: str) -> Path:
    """The entry of `directory` with the highest version among those that hold every file of `holding`."""
    found = [entry for entry in directory.glob("*") if all((entry / file).is_file() for file in holding)]
    if not found:
        raise Refusal(f"nothing under {directory} holds {', '.join(holding)}: install it with the SDK manager")
    return max(found, key=lambda entry: version_key(entry.name))


def default_sdk() -> Path:
    for variable in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.environ.get(variable):
            return Path(os.environ[variable])
    if sys.platform == "win32":
        return Path(os.environ.get("LOCALAPPDATA", "")) / "Android" / "Sdk"
    return Path.home() / ("Library/Android/sdk" if sys.platform == "darwin" else "Android/Sdk")


def find_jdk_tool(tool: str, java_home: str | None) -> str:
    if java_home:
        path = Path(java_home) / "bin" / tool_file(tool)
        if path.is_file():
            return str(path)
    elif found := shutil.which(tool):
        return found
    raise Refusal(f"no {tool}: set JAVA_HOME to a JDK, such as the jbr folder of Android Studio")


def build(library: Path, extra: list[Path], out: Path, package: str, sdk: Path, java_home: str | None,
          runner: Runner) -> None:
    name = app_name(library)
    if out.is_dir():
        raise Refusal(f"--out names a directory: {out}")
    abi = ""
    names: set[str] = set()
    for path in (library, *extra):
        if path.name in names:
            raise Refusal(f"two libraries are named {path.name}, and the APK holds one of a name")
        names.add(path.name)
        found, align = elf_facts(path)
        abi = abi or found
        if found != abi:
            raise Refusal(f"{path} is for {found}, and {library.name} is for {abi}")
        if align < PAGE:
            raise Refusal(f"{path} is aligned to {align} bytes; a device with 16 KiB pages needs {PAGE}")
    # apksigner's own launcher is a batch file on Windows, which mishandles paths with spaces, so java runs its jar.
    signer = Path("lib") / "apksigner.jar"
    build_tools = newest(sdk / "build-tools", tool_file("aapt2"), tool_file("zipalign"), str(signer))
    jar = newest(sdk / "platforms", "android.jar") / "android.jar"
    java, keytool = find_jdk_tool("java", java_home), find_jdk_tool("keytool", java_home)
    env = dict(os.environ)
    if java_home:
        env["JAVA_HOME"] = java_home
        env["PATH"] = str(Path(java_home) / "bin") + os.pathsep + env.get("PATH", "")

    def run(tool: str | Path, *args: str | Path, name: str = "") -> None:
        code, output = runner([str(tool), *map(str, args)], env)
        if code != 0:
            raise Refusal(f"{name or Path(tool).stem} failed with exit {code}:\n{output.strip()}")

    def apksigner(*args: str | Path) -> None:
        run(java, "-jar", build_tools / signer, *args, name="apksigner")

    out.parent.mkdir(parents=True, exist_ok=True)
    out.unlink(missing_ok=True)
    kept_key = out.parent / "debug.keystore"
    with tempfile.TemporaryDirectory() as scratch:
        work = Path(scratch)
        source, unaligned = work / "AndroidManifest.xml", work / "unaligned.apk"
        aligned, signed = work / "aligned.apk", work / "signed.apk"
        source.write_text(manifest(package, name), encoding="utf-8")
        run(build_tools / tool_file("aapt2"), "link", "--manifest", source, "-I", jar, "-o", unaligned)
        with zipfile.ZipFile(unaligned, "a", zipfile.ZIP_STORED) as archive:
            for path in (library, *extra):
                archive.write(path, f"lib/{abi}/{path.name}")
        zipalign = build_tools / tool_file("zipalign")
        run(zipalign, "-P", "16", "-f", "4", unaligned, aligned)
        run(zipalign, "-c", "-P", "16", "4", aligned)
        # A new key is kept only once an APK signed with it verifies.
        new_key = None if kept_key.is_file() else work / "debug.keystore"
        if new_key:
            run(keytool, "-genkeypair", "-keystore", new_key, "-storepass", KEY_PASSWORD, "-keypass", KEY_PASSWORD,
                "-alias", "debug", "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000",
                "-dname", "CN=Android Debug")
        apksigner("sign", "--ks", new_key or kept_key, "--ks-pass", f"pass:{KEY_PASSWORD}", "--ks-key-alias", "debug",
                  "--v4-signing-enabled", "false", "--out", signed, aligned)
        apksigner("verify", signed)
        if new_key:
            shutil.move(new_key, kept_key)
        shutil.move(signed, out)


def main(argv: list[str] | None = None, runner: Runner = run_tool) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("library", type=Path, help="the app's shared library, lib<name>.so")
    parser.add_argument("--add", type=Path, action="append", default=[],
                        help="another shared library to package, such as the validation layer; repeats")
    parser.add_argument("--out", type=Path, help="the APK to write; <name>.apk beside the library by default")
    parser.add_argument("--package", help="the application's package; org.rojorhi.example.<name> by default")
    parser.add_argument("--sdk", type=Path, help="the Android SDK")
    parser.add_argument("--java-home", default=os.environ.get("JAVA_HOME"), help="the JDK; JAVA_HOME by default")
    options = parser.parse_args(argv)
    try:
        name = app_name(options.library)
        out = options.out or options.library.parent / f"{name}.apk"
        package = options.package or package_name(name)
        build(options.library, options.add, out, package, options.sdk or default_sdk(), options.java_home, runner)
    except (Refusal, OSError) as refusal:
        print(f"android_apk: {refusal}", file=sys.stderr)
        return EXIT_REFUSED
    print(f"wrote {out}, package {package}")
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
