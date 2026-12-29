cmake_minimum_required(VERSION 3.18)
project(EarRinging CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB AML_SOURCES ${CMAKE_SOURCE_DIR}/include/mod/*.cpp)

# --- Ear Ringing + death animations ---
add_library(EarRinging SHARED main.cpp ${AML_SOURCES})
target_include_directories(EarRinging PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party)
target_compile_options(EarRinging PRIVATE -O2 -Wno-unused-function)
target_link_libraries(EarRinging log dl m OpenSLES)

# --- My HUD (custom HUD layout) ---
add_library(MyHUD SHARED main_hud.cpp ${AML_SOURCES})
target_include_directories(MyHUD PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(MyHUD PRIVATE -O2 -Wno-unused-function)
target_link_libraries(MyHUD log dl m)

# --- SanVive (extra weapon animation groups) ---
add_library(SanVive SHARED main_sanvive.cpp ${AML_SOURCES})
target_include_directories(SanVive PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(SanVive PRIVATE -O2 -Wno-unused-function)
target_link_libraries(SanVive log dl m)

# --- SleekMove (shoulder camera + shake) ---
add_library(SleekMove SHARED main_sleek.cpp ${AML_SOURCES})
target_include_directories(SleekMove PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(SleekMove PRIVATE -O2 -Wno-unused-function)
target_link_libraries(SleekMove log dl m)

# --- EarShot (weapon sounds, phase 1: AK-47) ---
add_library(EarShot SHARED main_earshot.cpp ${AML_SOURCES})
target_include_directories(EarShot PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(EarShot PRIVATE -O2 -Wno-unused-function)
target_link_libraries(EarShot log dl m)

# --- BulletTime (slow motion + adrenaline bar, phase 1) ---
add_library(BulletTime SHARED main_bullettime.cpp ${AML_SOURCES})
target_include_directories(BulletTime PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(BulletTime PRIVATE -O2 -Wno-unused-function)
target_link_libraries(BulletTime log dl m)

# --- BloodStains (blood where a ped is hit, phase 1) ---
add_library(BloodStains SHARED main_blood.cpp ${AML_SOURCES})
target_include_directories(BloodStains PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(BloodStains PRIVATE -O2 -Wno-unused-function)
target_link_libraries(BloodStains log dl m)

# --- WeaponChange (weapon change animation like GTA 5) ---
add_library(WeaponChange SHARED main_weapchange.cpp ${AML_SOURCES})
target_include_directories(WeaponChange PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(WeaponChange PRIVATE -O2 -Wno-unused-function)
target_link_libraries(WeaponChange log dl m)

# --- CombatFX (Combat FX Upgrade particle effects) ---
add_library(CombatFX SHARED main_combatfx.cpp ${AML_SOURCES})
target_include_directories(CombatFX PRIVATE
    ${CMAKE_SOURCE_DIR}/include)
target_compile_options(CombatFX PRIVATE -O2 -Wno-unused-function)
target_link_libraries(CombatFX log dl m z)

# --- RealVision (timecyc.dat colours of the PC mod Real Vision) - built only if its source file is in the repository ---
if(EXISTS ${CMAKE_SOURCE_DIR}/main_realvision.cpp)
  add_library(RealVision SHARED main_realvision.cpp ${AML_SOURCES})
  target_include_directories(RealVision PRIVATE ${CMAKE_SOURCE_DIR}/include)
  target_compile_options(RealVision PRIVATE -O2 -Wno-unused-function)
  target_link_libraries(RealVision log dl m)
else()
  message(STATUS "main_realvision.cpp not found - RealVision skipped")
endif()

# --- ENBLook (post-process: bloom, sharpen, colour grade, vignette) - accepts main_enblook.cpp or main_enbook.cpp ---
set(ENBLOOK_SRC "")
if(EXISTS ${CMAKE_SOURCE_DIR}/main_enblook.cpp)
  set(ENBLOOK_SRC main_enblook.cpp)
elseif(EXISTS ${CMAKE_SOURCE_DIR}/main_enbook.cpp)
  set(ENBLOOK_SRC main_enbook.cpp)
endif()
if(ENBLOOK_SRC)
  add_library(ENBLook SHARED ${ENBLOOK_SRC} ${AML_SOURCES})
  target_include_directories(ENBLook PRIVATE ${CMAKE_SOURCE_DIR}/include)
  target_compile_options(ENBLook PRIVATE -O2 -Wno-unused-function)
  target_link_libraries(ENBLook log dl m)
else()
  message(STATUS "ENBLook source not found - ENBLook skipped")
endif()

# --- GunHeat (weapon heat: more muzzle smoke the longer you shoot) ---
if(EXISTS ${CMAKE_SOURCE_DIR}/main_gunheat.cpp)
  add_library(GunHeat SHARED main_gunheat.cpp ${AML_SOURCES})
  target_include_directories(GunHeat PRIVATE ${CMAKE_SOURCE_DIR}/include)
  target_compile_options(GunHeat PRIVATE -O2 -Wno-unused-function)
  target_link_libraries(GunHeat log dl m)
else()
  message(STATUS "main_gunheat.cpp not found - GunHeat skipped")
endif()
