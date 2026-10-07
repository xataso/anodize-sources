cmake_minimum_required(VERSION 3.22.1)

project("galdachanger")

# An executable, not a shared library: the engine has to run in its own root
# process. Naming the output libengine.so is what gets AGP to package it under
# jniLibs, and useLegacyPackaging in app/build.gradle is what makes the
# installer extract it to nativeLibraryDir as a real file with the exec bit -
# the one directory an app is still allowed to exec from on Android 10+.
add_executable(engine engine.cpp)

set_target_properties(engine PROPERTIES
        OUTPUT_NAME "engine.so"
        PREFIX "lib")

target_compile_options(engine PRIVATE -O2 -Wall)
# Android 15 ships 16 KB pages on some devices and the installer warns about any
# .so whose LOAD segments are 4 KB aligned. Harmless for a binary that only ever
# runs as its own exec'd process, but the warning dialog lands in the user's face
# every time the app opens.
target_link_options(engine PRIVATE "-Wl,-z,max-page-size=16384")

# ---------------------------------------------------------------- view model
# The second half of the app. The engine writes dwords from outside; the view
# model has to *call* Camera.set_fieldOfView on a managed object, which only code
# living inside the game can do. So this pair: a real shared library that gets
# loaded into the game, and the ptrace injector that puts it there.
add_library(viewmodel SHARED viewmodel.cpp)
# il2cpp.hpp is a wall of inline variables, which is C++17. Without this the build
# still works but buries every real warning under 93 -Wc++17-extensions notes.
target_compile_features(viewmodel PRIVATE cxx_std_17)
# Outline atomics pull in compiler-rt's CPU probe, which imports the bionic
# strncmp IFUNC that our manual loader cannot bind. ARMv8 LL/SC needs no probe.
target_compile_options(viewmodel PRIVATE -O2 -Wall -fno-rtti -fno-exceptions -mno-outline-atomics)
target_link_libraries(viewmodel dl log)
target_link_options(viewmodel PRIVATE "-Wl,-z,max-page-size=16384")

# Same executable-disguised-as-a-library trick as engine, for the same reason:
# it has to be exec'd, and nativeLibraryDir is the only place that is allowed.
add_executable(inj inj.cpp)
set_target_properties(inj PROPERTIES
        OUTPUT_NAME "inj.so"
        PREFIX "lib")
target_compile_options(inj PRIVATE -O2 -Wall)
target_link_options(inj PRIVATE "-Wl,-z,max-page-size=16384")

# External ESP/aim worker. Boxes and skeletons remain read-only; aim opens
# a separate write descriptor only when enabled. Chams loads the Unity payload.
add_executable(esp esp.cpp)
target_compile_features(esp PRIVATE cxx_std_17)
set_target_properties(esp PROPERTIES OUTPUT_NAME "esp.so" PREFIX "lib")
target_compile_options(esp PRIVATE -O2 -Wall)
target_link_options(esp PRIVATE "-Wl,-z,max-page-size=16384")
