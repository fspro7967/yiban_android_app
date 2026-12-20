# Use the same resource aliases and singleton flags as the app. No hardware or pairing key.
find_package(Qt6 REQUIRED COMPONENTS Test)
set(overlay_sources ${VM_SOURCES} ${BOARD_SOURCES})
list(REMOVE_ITEM overlay_sources src/comm/ble_link.cpp include/devicehandler.h src/devicehandler.cpp)
if(NOT YIBAN_SKIP_BLE)
    list(APPEND overlay_sources src/comm/ble_link_stub.cpp)
endif()
qt_add_executable(tst_overlay tests/tst_overlay.cpp)
qt_add_qml_module(tst_overlay
    URI SmartGlasses VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/SmartGlasses"
    NO_CACHEGEN
    QML_FILES ${QML_FILES}
    SOURCES ${overlay_sources})
target_include_directories(tst_overlay PRIVATE src/vm src/comm src/platform src/voice include src)
target_compile_definitions(tst_overlay PRIVATE YIBAN_NO_BLUETOOTH YIBAN_VERSION="${PROJECT_VERSION}")
target_link_libraries(tst_overlay PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Qml Qt6::Test
    Qt6::TextToSpeech Qt6::Network Qt6::Sql Qt6::Concurrent)
add_test(NAME overlay_clicks COMMAND tst_overlay)
set_tests_properties(overlay_clicks PROPERTIES TIMEOUT 45
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic")
