set(FIXTURES_DIR ${CMAKE_SOURCE_DIR}/tests/fixtures)

# Tests use assert() for both setup and checks — ensure NDEBUG is never set
# so asserts are always active, even in Release builds.
# remove_definitions is a no-op on per-target flags added by CMake, so we
# strip them from the Release flags directly.
if(MSVC)
    string(REPLACE "/DNDEBUG" "" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
    string(REPLACE "/DNDEBUG" "" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
else()
    string(REPLACE "-DNDEBUG" "" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
    string(REPLACE "-DNDEBUG" "" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

# ULog parser tests
add_executable(test_ulog_parser test_ulog_parser.c)
target_link_libraries(test_ulog_parser PRIVATE hawkeye-core)
target_compile_definitions(test_ulog_parser PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
add_test(NAME ulog_parser COMMAND test_ulog_parser)

# ULog replay tests
add_executable(test_ulog_replay test_ulog_replay.c)
target_link_libraries(test_ulog_replay PRIVATE hawkeye-core)
target_compile_definitions(test_ulog_replay PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
add_test(NAME ulog_replay COMMAND test_ulog_replay)

# ULog extractor tests (the web build's up-front decoder, built natively here)
add_executable(test_ulog_extractor
    test_ulog_extractor.c
    ${CMAKE_SOURCE_DIR}/src/wasm/ulog_extractor.c
    ${CMAKE_SOURCE_DIR}/src/wasm/ulog_timeline.c
)
target_link_libraries(test_ulog_extractor PRIVATE hawkeye-core)
target_compile_definitions(test_ulog_extractor PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
add_test(NAME ulog_extractor COMMAND test_ulog_extractor)

# Data source integration tests
add_executable(test_data_source test_data_source.c)
target_link_libraries(test_data_source PRIVATE hawkeye-core)
target_compile_definitions(test_data_source PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
add_test(NAME data_source COMMAND test_data_source)

# Algorithm tests (CUSUM takeoff detection, Pearson correlation, home tier)
add_executable(test_algorithms test_algorithms.c)
target_link_libraries(test_algorithms PRIVATE hawkeye-core)
target_compile_definitions(test_algorithms PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
add_test(NAME algorithms COMMAND test_algorithms)

# UI logic tests (vehicle selection, edge-indicator math — no Raylib needed)
add_executable(test_ui_logic test_ui_logic.c)
target_include_directories(test_ui_logic PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(UNIX AND NOT APPLE)
    target_link_libraries(test_ui_logic PRIVATE m)
endif()
add_test(NAME ui_logic COMMAND test_ui_logic)

# Live marker parser tests (inbox .live "<millis> <port>" — no Raylib needed)
add_executable(test_live_marker test_live_marker.c)
target_include_directories(test_live_marker PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME live_marker COMMAND test_live_marker)

# MAVLink receiver over UDP loopback (no Raylib needed)
add_executable(test_mavlink_receiver test_mavlink_receiver.c ${CMAKE_SOURCE_DIR}/src/mavlink_receiver.c)
target_include_directories(test_mavlink_receiver PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${MAVLINK_DIR}
    ${MAVLINK_DIR}/common
)
target_compile_definitions(test_mavlink_receiver PRIVATE MAVLINK_COMM_NUM_BUFFERS=256)
if(WIN32)
    target_link_libraries(test_mavlink_receiver PRIVATE ws2_32)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(test_mavlink_receiver PRIVATE m)
endif()
add_test(NAME mavlink_receiver COMMAND test_mavlink_receiver)

# OBJ model validation (catches missing texcoords that crash Raylib)
add_executable(test_obj_models test_obj_models.c)
target_compile_definitions(test_obj_models PRIVATE MODELS_DIR="${CMAKE_SOURCE_DIR}/models")
add_test(NAME obj_models COMMAND test_obj_models)

# Wheel-menu gesture state machine tests (tap-and-hold -- no Raylib needed)
add_executable(test_wheel_gesture test_wheel_gesture.c)
target_include_directories(test_wheel_gesture PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(UNIX AND NOT APPLE)
    target_link_libraries(test_wheel_gesture PRIVATE m)
endif()
add_test(NAME wheel_gesture COMMAND test_wheel_gesture)

# Theme parser + trail LOD tests (need raylib headers for Color/Vector3)
if(TARGET raylib)
    add_executable(test_theme test_theme.c ${CMAKE_SOURCE_DIR}/src/theme.c ${CMAKE_SOURCE_DIR}/src/asset_path.c)
    target_include_directories(test_theme PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(test_theme PRIVATE raylib)
    target_compile_definitions(test_theme PRIVATE FIXTURES_DIR="${FIXTURES_DIR}")
    add_test(NAME theme COMMAND test_theme)
endif()
