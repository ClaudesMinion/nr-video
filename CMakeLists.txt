cmake_minimum_required(VERSION 3.22)
project(nr_video CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
set(CMAKE_BUILD_RPATH $ORIGIN)
find_program(GLSLANG glslangValidator REQUIRED)

set(AMDNR_DIR $ENV{HOME}/dev/linux-amdnr-rdna3 CACHE PATH "the Everlit checkout, built")
set(AMDNR_LIB ${AMDNR_DIR}/build/libamdnr_vk.so.0)
if(NOT EXISTS ${AMDNR_LIB})
  message(FATAL_ERROR "${AMDNR_LIB} is missing: build Everlit first, or set AMDNR_DIR")
endif()
# A copy of its own, so that work on the NR project cannot break this one while it runs.
file(COPY_FILE ${AMDNR_LIB} ${CMAKE_BINARY_DIR}/libamdnr_vk.so.0 ONLY_IF_DIFFERENT)

set(GEN ${CMAKE_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
set(SPV)
foreach(s prep half motion dense spatial down compose place change repeat)
  add_custom_command(OUTPUT ${GEN}/${s}_spv.h
    COMMAND ${GLSLANG} -V --target-env vulkan1.3 --vn ${s}_spv -o ${GEN}/${s}_spv.h ${CMAKE_SOURCE_DIR}/src/shaders/${s}.comp
    DEPENDS src/shaders/${s}.comp VERBATIM)
  list(APPEND SPV ${GEN}/${s}_spv.h)
endforeach()

add_library(nrv_core STATIC src/core/vk.cpp src/core/fsr4.cpp src/core/pipeline.cpp src/core/framegen.cpp ${SPV})
target_include_directories(nrv_core PUBLIC src/core src/layer ${AMDNR_DIR}/include PRIVATE ${GEN})
target_link_libraries(nrv_core PUBLIC Vulkan::Vulkan Threads::Threads ${CMAKE_BINARY_DIR}/libamdnr_vk.so.0 ${CMAKE_DL_LIBS})

# Our layer below lsfg-vk: hands its frames to the engine
add_library(nrv-catch SHARED src/layer/catch.cpp)
set_target_properties(nrv-catch PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_options(nrv-catch PRIVATE -Wl,-z,nodelete)
configure_file(src/layer/nrv-catch.json ${CMAKE_BINARY_DIR}/layer/nrv-catch.json COPYONLY)
set_target_properties(nrv-catch PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/layer)
add_dependencies(nrv_core nrv-catch)

add_executable(nrv-bench tests/bench.cpp)
target_include_directories(nrv-bench PRIVATE src/engine)
target_link_libraries(nrv-bench PRIVATE nrv_core)
add_executable(fg_bench tests/fg_bench.cpp)
target_link_libraries(fg_bench PRIVATE nrv_core)

# The engine: window capture, processing, overlay
find_package(PkgConfig REQUIRED)
pkg_check_modules(PW REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(WL REQUIRED IMPORTED_TARGET wayland-client)
pkg_get_variable(WLP wayland-protocols pkgdatadir)
find_program(SCANNER wayland-scanner REQUIRED)
set(PROTO)
foreach(x ${WLP}/stable/presentation-time/presentation-time.xml ${WLP}/stable/viewporter/viewporter.xml ${WLP}/staging/fractional-scale/fractional-scale-v1.xml ${WLP}/staging/color-management/color-management-v1.xml
          ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml ${CMAKE_SOURCE_DIR}/protocols/zkde-screencast-unstable-v1.xml)
  get_filename_component(n ${x} NAME_WE)
  add_custom_command(OUTPUT ${GEN}/${n}.c ${GEN}/${n}-client.h
    COMMAND ${SCANNER} private-code ${x} ${GEN}/${n}.c
    COMMAND ${SCANNER} client-header ${x} ${GEN}/${n}-client.h DEPENDS ${x} VERBATIM)
  list(APPEND PROTO ${GEN}/${n}.c ${GEN}/${n}-client.h)
endforeach()
add_executable(nr-video-engine src/engine/main.cpp src/engine/capture.cpp src/engine/overlay.cpp src/engine/audio.cpp ${PROTO})
target_include_directories(nr-video-engine PRIVATE ${GEN})
target_link_libraries(nr-video-engine PRIVATE nrv_core PkgConfig::PW PkgConfig::WL)

add_executable(hdr_try tests/hdr_try.cpp src/engine/overlay.cpp ${PROTO})
target_include_directories(hdr_try PRIVATE src/engine ${GEN})
target_link_libraries(hdr_try PRIVATE nrv_core PkgConfig::WL)

# The app: settings window, taskbar icon, and the browser's native helper
find_package(Qt6 REQUIRED COMPONENTS Widgets DBus Network Svg)
add_executable(nr-video src/gui/main.cpp src/gui/controller.cpp src/gui/controller.hpp icons/icons.qrc)
set_target_properties(nr-video PROPERTIES AUTOMOC ON AUTORCC ON)
target_compile_definitions(nr-video PRIVATE QT_NO_KEYWORDS)
target_include_directories(nr-video PRIVATE src/core)
target_link_libraries(nr-video PRIVATE Qt6::Widgets Qt6::DBus Qt6::Network Qt6::Svg)
add_executable(nr-video-host src/gui/host.cpp)

enable_testing()
add_executable(delay_test tests/delay_test.cpp src/engine/audio.cpp)
target_include_directories(delay_test PRIVATE src/engine)
target_link_libraries(delay_test PRIVATE PkgConfig::PW)
add_executable(hold_try tests/hold_try.cpp src/engine/audio.cpp)
target_include_directories(hold_try PRIVATE src/engine)
target_link_libraries(hold_try PRIVATE PkgConfig::PW)
add_test(NAME delay COMMAND delay_test)
add_executable(pacer_test tests/pacer_test.cpp)
target_include_directories(pacer_test PRIVATE src/engine)
add_test(NAME pacer COMMAND pacer_test)
add_executable(clock_test tests/clock_test.cpp)
target_include_directories(clock_test PRIVATE src/engine)
add_test(NAME clock COMMAND clock_test)

# operates every control of the settings window
add_executable(gui_test tests/gui_test.cpp src/gui/controller.cpp src/gui/controller.hpp icons/icons.qrc)
set_target_properties(gui_test PROPERTIES AUTOMOC ON AUTORCC ON)
target_compile_definitions(gui_test PRIVATE QT_NO_KEYWORDS)
target_include_directories(gui_test PRIVATE src/gui src/core ${CMAKE_BINARY_DIR}/nr-video_autogen/include)
target_link_libraries(gui_test PRIVATE Qt6::Widgets Qt6::DBus Qt6::Network Qt6::Svg)
add_dependencies(gui_test nr-video)
add_test(NAME gui COMMAND gui_test)
