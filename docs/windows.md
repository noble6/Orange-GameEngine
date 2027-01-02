# Windows

The editor, the player, exported games and the relay run on Windows 10 (1903) and later, with a graphics driver that has Vulkan 1.3. Unpack the archive anywhere and start `orange_editor.exe`. Nothing has to be installed.

So far this was only tested with Wine, not on a real Windows. Please report what does not work.

## Building

On Linux, with MinGW and the development files of SDL2 for MinGW from its [releases](https://github.com/libsdl-org/SDL/releases):

```bash
sudo apt install g++-mingw-w64-x86-64-posix cmake ninja-build glslc
cmake -S . -B build-windows -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw.cmake \
    -DSDL2_DIR=/path/to/SDL2-2.32.10/x86_64-w64-mingw32/lib/cmake/SDL2 -DORANGE_BUILD_LEGACY=OFF
cmake --build build-windows
cd build-windows && cpack
```

The Vulkan SDK is not needed. With `-DCMAKE_CROSSCOMPILING_EMULATOR=wine`, `ctest` runs the tests with Wine.

## What is different

* The program file of an exported game carries the icon of the engine. Its window uses `icon.png` of the project.
* **Export Game** makes a game for the system that the editor runs on. For the other one too, unpack its Orange of the same version into a folder `systems` beside the editor, so that `systems/orange-engine-3.0.0-Windows-x86_64/orange_player.exe` is there. The dialog then offers it. Games for Linux that were exported on Windows have to be made executable first: `chmod +x`.
* The first time a game is hosted, Windows asks whether others may reach it.
* Blender is found in `Program Files\Blender Foundation` or in `PATH`. Name another one in the variable `ORANGE_BLENDER`.
* Shaders are only rebuilt while the editor runs if `glslc` was found when it was built, at the same place.
* Recordings and games with several players go together with those from Linux.
