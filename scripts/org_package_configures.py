"""Configures the ORG packages the way other projects use them, and checks what comes out. Nothing is compiled.

  python scripts/org_package_configures.py --toolchain <vcpkg.cmake> --installed <vcpkg_installed> [--chainload <file>] [--only <text>] [--keep]

Cases: each package on its own; all of them in a small host, whose tests must be only its own; and builds with a dependency missing,
which must stop with an error that names the package, the dependency and the variable to set. --installed is a folder of packages vcpkg already
installed for this repository's manifest (SARP's build/<preset>/vcpkg_installed), so nothing is downloaded.
"""
import argparse, concurrent.futures, os, pathlib, re, shutil, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
PLUGINS = ROOT / "Plugins"
OMS, ORG = ROOT / "ORGModuleServices", ROOT / "OpenRenderGraph"
NOWHERE = "C:/no/such/folder" if os.name == "nt" else "/no/such/folder"
MODULES = ["ClusterLOD", "VirtualShadows", "Transparency", "CORTAO", "DepthPyramid", "StochasticLighting", "Terrain", "Materials", "Hair"]
# Only one dependency variable is needed when the base repositories lie side by side, as here.
SERVICES = [f"-DORG_MODULE_SERVICES_DIR={OMS.as_posix()}"]
OPENPBR = [f"-DSLABCORE_OPENPBR_BSDF_DIR={(ROOT / 'openpbr-bsdf').as_posix()}"]
MATERIALX = [f"-DORGMATERIALS_MATERIALX_DIR={(ROOT / 'ThirdParty/MaterialX').as_posix()}", "-DORGMATERIALS_BUILD_MATERIALX_LOADER=ON"]
STATE_GRAPH = ["-DORG_MODULE_SERVICES_ENABLE_ASYNC_STATE_GRAPH=ON"]


def cases():
    for module in MODULES:
        extra = list(SERVICES)
        if module == "ClusterLOD":
            extra = [f"-DORG_BASIC_TELEMETRY_DIR={(ROOT / 'BasicTelemetry').as_posix()}",
                     f"-DORGCLUSTERLOD_MESHOPTIMIZER_DIR={(ROOT / 'ThirdParty/meshoptimizer1.3').as_posix()}"]
        if module == "Materials":
            extra += STATE_GRAPH + OPENPBR + MATERIALX
        yield f"alone {module}", PLUGINS / module, extra, None, "+ "
    yield ("alone ClusterLOD runtime", PLUGINS / "ClusterLOD",
           SERVICES + ["-DCLOD_BUILD_RUNTIME=ON", f"-DORGCLUSTERLOD_MESHOPTIMIZER_DIR={(ROOT / 'ThirdParty/meshoptimizer1.3').as_posix()}",
                       f"-DORG_VIRTUAL_SHADOW_MAPS_DIR={(PLUGINS / 'VirtualShadows').as_posix()}",
                       f"-DORG_TRANSPARENCY_DIR={(PLUGINS / 'Transparency').as_posix()}"], None, "+ ")
    yield "alone Materials Core", PLUGINS / "Materials", ["-DORGMATERIALS_BUILD_ORG=OFF"] + OPENPBR, None, "+ "
    host = "".join(f'add_subdirectory("{(PLUGINS / m).as_posix()}" "{m}")\n' for m in MODULES)
    base = f'add_subdirectory("{ORG.as_posix()}" ORG)\nset(ORG_MODULE_SERVICES_ENABLE_ASYNC_STATE_GRAPH ON)\nadd_subdirectory("{OMS.as_posix()}" OMS)\n'
    mesh = f'add_subdirectory("{(ROOT / "ThirdParty/meshoptimizer1.3").as_posix()}" meshoptimizer)\n'
    yield "host with every package", base + mesh + "set(CLOD_BUILD_RUNTIME ON)\n" + host, OPENPBR, None, "0"
    # A host that adds neither base library itself, only names one folder.
    yield "host naming one folder", f'add_subdirectory("{(PLUGINS / "DepthPyramid").as_posix()}" DepthPyramid)\n', SERVICES, None, "0"
    yield "missing ORGModuleServices", PLUGINS / "DepthPyramid", [], ["ORGDepthPyramid", "ORGModuleServices", "ORG_MODULE_SERVICES_DIR"], None
    yield "missing ORGModuleServices, Hair", PLUGINS / "Hair", [], ["ORGHair", "ORG_MODULE_SERVICES_DIR"], None
    yield "missing ORGModuleServices, Materials", PLUGINS / "Materials", [], ["ORGMaterials", "ORG_MODULE_SERVICES_DIR"], None
    yield ("wrong OpenRenderGraph", PLUGINS / "Terrain", SERVICES + [f"-DORG_OPENRENDERGRAPH_DIR={NOWHERE}"],
           ["ORGTerrain", "OpenRenderGraph", "ORG_OPENRENDERGRAPH_DIR", NOWHERE], None)
    yield "wrong BasicRHI", PLUGINS / "CORTAO", SERVICES + [f"-DORG_BASICRHI_DIR={NOWHERE}"], ["BasicRHI", "ORG_BASICRHI_DIR", NOWHERE], None
    yield "missing BasicTelemetry", PLUGINS / "ClusterLOD", [], ["ORGClusterLOD", "ORG_BASIC_TELEMETRY_DIR"], None
    yield ("missing ORG-VirtualShadowMaps", PLUGINS / "ClusterLOD", SERVICES + ["-DCLOD_BUILD_RUNTIME=ON"],
           ["ORGClusterLOD", "ORG_VIRTUAL_SHADOW_MAPS_DIR", "CLOD_WITH_VIRTUAL_SHADOWS"], None)
    yield ("missing package", PLUGINS / "Hair", SERVICES + ["-DCMAKE_DISABLE_FIND_PACKAGE_Alembic=ON"], ["ORGHair", "Alembic", "alembic"], None)


def run(case, work, common):
    name, source, extra, errors, tests = case
    folder = work / re.sub(r"\W+", "_", name)
    folder.mkdir()
    if isinstance(source, str):
        (folder / "src").mkdir()
        text = f"cmake_minimum_required(VERSION 3.25)\nproject(Host LANGUAGES C CXX)\nenable_testing()\n{source}"
        (folder / "src" / "CMakeLists.txt").write_text(text, encoding="utf-8")
        source = folder / "src"
    build = folder / "b"
    done = subprocess.run(["cmake", "-S", str(source), "-B", str(build), *common, *extra], capture_output=True, text=True, errors="replace")
    log = done.stdout + done.stderr
    (folder / "configure.log").write_text(log, encoding="utf-8")
    flat = re.sub(r"\s+", " ", log)
    if errors is not None:
        missing = [e for e in errors if e not in flat]
        message = flat[flat.find("CMake Error"):][:260]
        return name, done.returncode != 0 and not missing, f"error lacks {missing}: {message}" if missing else message
    if done.returncode:
        return name, False, flat[flat.find("CMake Error"):][:500]
    listed = subprocess.run(["ctest", "-N", "-C", "RelWithDebInfo", "--test-dir", str(build)], capture_output=True, text=True, errors="replace").stdout
    count = int(re.search(r"Total Tests: (\d+)", listed).group(1))
    ok = count == 0 if tests == "0" else count > 0
    return name, ok, f"{count} tests" + ("" if ok else ": " + " ".join(re.findall(r"Test +#\d+: (\S+)", listed)[:12]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--toolchain", required=True)
    parser.add_argument("--installed", required=True)
    parser.add_argument("--triplet", default="x64-windows-static-md")
    parser.add_argument("--chainload")
    parser.add_argument("--only", default="", help="run the cases whose name contains this")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--keep", action="store_true", help="keep the build folders and logs")
    args = parser.parse_args()
    common = ["-G", "Ninja Multi-Config", f"-DCMAKE_TOOLCHAIN_FILE={args.toolchain}", "-DVCPKG_MANIFEST_MODE=OFF", "-DCMAKE_CONFIGURATION_TYPES=RelWithDebInfo",
              f"-DVCPKG_INSTALLED_DIR={args.installed}", f"-DVCPKG_TARGET_TRIPLET={args.triplet}"]
    if args.chainload:
        common.append(f"-DVCPKG_CHAINLOAD_TOOLCHAIN_FILE={args.chainload}")
    work = pathlib.Path(tempfile.mkdtemp(prefix="org_configures_"))
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for name, ok, note in pool.map(lambda c: run(c, work, common), [c for c in cases() if args.only in c[0]]):
            failed += not ok
            print(f"[{'PASS' if ok else 'FAIL'}] {name}: {note}", flush=True)
    if args.keep or failed:
        print(f"logs: {work}")
    else:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
