cmake_minimum_required(VERSION 3.21)
project(kin VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The server image builds with this off: the same program and commands without
# the window, so it runs with qt6-base alone. A binary linked against Qt Quick
# needs those libraries just to start, even when it never opens a window.
option(KIN_WINDOW "Build the window" ON)
include(CTest)

find_package(Qt6 REQUIRED COMPONENTS Core Network)
if(BUILD_TESTING)
  find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

# The window's own sources; everything else in src/ is the core, shared by the
# window, the commands, the server and the tests. A new core file needs no line here.
set(kin_window_names backend portalfilepicker theme translator)
file(GLOB kin_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM kin_sources ${CMAKE_SOURCE_DIR}/src/main.cpp ${CMAKE_SOURCE_DIR}/src/kingraph.cpp)
set(kin_window_sources)
foreach(name IN LISTS kin_window_names)
  list(APPEND kin_window_sources ${CMAKE_SOURCE_DIR}/src/${name}.cpp ${CMAKE_SOURCE_DIR}/src/${name}.h)
endforeach()
list(REMOVE_ITEM kin_sources ${kin_window_sources})

add_library(kin_core STATIC ${kin_sources} src/core.qrc)
target_include_directories(kin_core PUBLIC src)
target_link_libraries(kin_core PUBLIC Qt6::Core Qt6::Network)
target_compile_options(kin_core PUBLIC -Wall -Wextra)
target_compile_definitions(kin_core PUBLIC KIN_VERSION="${PROJECT_VERSION}")

if(KIN_WINDOW)
  find_package(Qt6 REQUIRED COMPONENTS Gui Qml Quick QuickControls2 DBus)
  add_library(kin_window STATIC ${kin_window_sources})
  target_link_libraries(kin_window PUBLIC kin_core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
  add_executable(kin src/main.cpp src/resources.qrc)
  target_link_libraries(kin PRIVATE kin_window)
  target_compile_definitions(kin PRIVATE KIN_WINDOW)
else()
  add_executable(kin src/main.cpp)
  target_link_libraries(kin PRIVATE kin_core)
endif()

# The program that sends through Microsoft Graph, for [mail] command.
add_executable(kin-graph src/kingraph.cpp)
target_link_libraries(kin-graph PRIVATE kin_core)

if(BUILD_TESTING)
  # The same program with a fake Graph on this computer; never installed.
  add_executable(kin-graph-test src/kingraph.cpp)
  target_link_libraries(kin-graph-test PRIVATE kin_core)
  target_compile_definitions(kin-graph-test PRIVATE KIN_GRAPH_TEST)
  add_library(slow_lookup MODULE tests/slow_lookup.cpp)

  # The core without a window: files, writes, undo, the server's parts.
  add_executable(core_tests tests/core_tests.cpp)
  target_link_libraries(core_tests PRIVATE kin_core Qt6::Test)
  target_compile_definitions(core_tests PRIVATE KIN_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME core_tests COMMAND core_tests)

  if(KIN_WINDOW)
    # The tests load the real Main.qml, so they carry the resources too.
    add_executable(kin_tests tests/kin_tests.cpp src/resources.qrc)
    target_link_libraries(kin_tests PRIVATE kin_window Qt6::Test)
    target_compile_definitions(kin_tests PRIVATE KIN_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures" KIN_BINARY="$<TARGET_FILE:kin>")
    add_dependencies(kin_tests kin)
    add_test(NAME kin_tests COMMAND kin_tests)
    set_tests_properties(kin_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
  endif()

  # The command line, MCP and the server, driven the way an agent drives them,
  # with no display. Every tests/test_*.py runs against the built binary.
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  file(GLOB kin_python_tests CONFIGURE_DEPENDS tests/test_*.py)
  foreach(test IN LISTS kin_python_tests)
    get_filename_component(name ${test} NAME_WE)
    add_test(NAME ${name} COMMAND ${Python3_EXECUTABLE} ${test} $<TARGET_FILE:kin>)
  endforeach()
endif()

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS kin kin-graph RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(KIN_WINDOW)
  install(FILES share/kin.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES share/kin.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/kin)
