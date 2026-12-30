cmake_minimum_required(VERSION 3.20)
project(robot_ps5 C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra)
endif()


# SDL2-Frontend. Unter Windows kommt SDL2 per vcpkg-Manifest (vcpkg.json),
# auf der PS5 aus dem ps5-payload-sdk (tools/build_ps5.py).
find_package(SDL2 CONFIG QUIET)
if(SDL2_FOUND)

  # Emulator fuer die Original-EXE: x86-Interpreter und Win32-Nachbildung
  add_library(robot_emu_core STATIC src/emu/cpu.c src/emu/emu.c src/emu/w32_kernel.c
    src/emu/w32_user.c src/emu/w32_reg.c src/emu/w32_dx.c src/emu/snap.c src/emu/hle.c)
  target_include_directories(robot_emu_core PUBLIC src/emu)
  target_link_libraries(robot_emu_core PUBLIC SDL2::SDL2)
  add_executable(robot_emu src/frontend/emu_main.c src/frontend/trainer.c src/frontend/map.c
    src/frontend/heft.c)
  target_link_libraries(robot_emu PRIVATE robot_emu_core SDL2::SDL2main)
else()
  message(STATUS "SDL2 nicht gefunden - Frontend wird nicht gebaut")
endif()
