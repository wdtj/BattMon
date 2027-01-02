"""Rebuild the Arduino SDK's Bluetooth component with BattMon's link limit."""
from pathlib import Path
import subprocess

Import("env")
platform = env.PioPlatform()
sdk = Path(platform.get_package_dir("framework-arduinoespressif32")) / "tools/sdk/esp32s3"
bt = Path(platform.get_package_dir("framework-espidf")) / "components/bt"
cmake = Path(platform.get_package_dir("tool-cmake")) / "bin/cmake"
out = Path(env.subst("$BUILD_DIR")) / "bluetooth"
out.mkdir(parents=True, exist_ok=True)
subprocess.run([str(cmake), f"-DSDK={sdk.as_posix()}", f"-DBT={bt.as_posix()}",
                f"-DOUT={out.as_posix()}", "-P", "bluetooth_sources.cmake"], check=True)

def entries(name):
    return [item for item in (out / name).read_text().split(";") if item]

component = env.Clone()
component.Prepend(CPPPATH=[str(bt / item) for item in entries("includes.txt")])
component.Append(CFLAGS=["-Wno-implicit-fallthrough", "-Wno-unused-const-variable"])
sources = [f"+<{name}>" for name in entries("sources.txt")]
archive = component.BuildLibrary(str(out / "bt"), str(bt), src_filter=sources)
env.Prepend(LIBPATH=[str(out)])
env.Depends("$BUILD_DIR/${PROGNAME}.elf", archive)
