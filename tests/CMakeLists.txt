# 端上 facade 的离线单测：只依赖 host Qt，不需要 Android 设备。
#
# 这些测试锁的是"接口形状 + 状态机"，不是 UI 像素：
#   * occurrenceId / planId 编码规则
#   * 确认、推迟（3 次上限）、撤销、升级的迁移与错误码
#   * rule 校验与 createPlan/deletePlan 的返回值
#   * 事件日志：重复点按同一状态不会重复记账
# 后端（B1）替换 AppCore 内部实现后，这些用例必须原样通过。

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Test Sql)

qt_add_executable(tst_app_core
    tst_app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.h
)

target_include_directories(tst_app_core PRIVATE ${CMAKE_SOURCE_DIR}/src/vm)
target_link_libraries(tst_app_core PRIVATE Qt6::Core Qt6::Qml Qt6::Test Qt6::Sql)

add_test(NAME facade_app_core COMMAND tst_app_core)
# 用构建目录里的独立库文件，别碰用户 %APPDATA% 下的真实数据；
# 每条用例自己会 resetStorage()，但文件位置仍要隔离。
set_tests_properties(facade_app_core PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_app_core.sqlite")

# B1 数据层新增行为：I1 同步队列、I2 升级链、跨天归档。
qt_add_executable(tst_data_layer
    tst_data_layer.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
)
target_include_directories(tst_data_layer PRIVATE ${CMAKE_SOURCE_DIR}/src/vm)
target_link_libraries(tst_data_layer PRIVATE Qt6::Core Qt6::Qml Qt6::Test Qt6::Sql)

add_test(NAME data_layer COMMAND tst_data_layer)
set_tests_properties(data_layer PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_data_layer.sqlite")

# 跨进程重启：10 次"启动 → 校验 → 写一条 → 退出"，验证落盘和恢复。
qt_add_executable(tst_restart
    tst_restart.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
)
target_include_directories(tst_restart PRIVATE ${CMAKE_SOURCE_DIR}/src/vm)
target_link_libraries(tst_restart PRIVATE Qt6::Core Qt6::Qml Qt6::Test Qt6::Sql)

add_test(NAME restart_persistence COMMAND tst_restart)
set_tests_properties(restart_persistence PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_restart.sqlite")

# B1-1 统计趋势（I4）：序列长度、空日补 0、跨天窗口、记录变化刷新。
qt_add_executable(tst_trends
    tst_trends.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
    ${CMAKE_SOURCE_DIR}/src/vm/record_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/record_vm.h
)
target_include_directories(tst_trends PRIVATE ${CMAKE_SOURCE_DIR}/src/vm)
target_link_libraries(tst_trends PRIVATE Qt6::Core Qt6::Qml Qt6::Test Qt6::Sql)

add_test(NAME trends COMMAND tst_trends)
set_tests_properties(trends PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_trends.sqlite")

# B1-2 暂停模式：暂停期不弹/不升级/不算漏服，恢复后照常调度。
qt_add_executable(tst_pause
    tst_pause.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
)
target_include_directories(tst_pause PRIVATE ${CMAKE_SOURCE_DIR}/src/vm)
target_link_libraries(tst_pause PRIVATE Qt6::Core Qt6::Qml Qt6::Test Qt6::Sql)

add_test(NAME pause_mode COMMAND tst_pause)
set_tests_properties(pause_mode PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_pause.sqlite")

# 管理后台"测试连接"的探测逻辑：用本机假服务器覆盖各种应答，不需要外网。
find_package(Qt6 REQUIRED COMPONENTS Network)

qt_add_executable(tst_connection_probe
    tst_connection_probe.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/connection_probe.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/connection_probe.h
)

target_include_directories(tst_connection_probe PRIVATE ${CMAKE_SOURCE_DIR}/src/comm)
target_link_libraries(tst_connection_probe PRIVATE Qt6::Core Qt6::Network Qt6::Test)

add_test(NAME connection_probe COMMAND tst_connection_probe)
set_tests_properties(connection_probe PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# 外设板链路的分行与解析（一行一条 JSON）：只测 DeviceLink 基类，不需要蓝牙。
qt_add_executable(tst_device_link
    tst_device_link.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/device_link.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/device_link.h
)

target_include_directories(tst_device_link PRIVATE ${CMAKE_SOURCE_DIR}/src/comm)
target_link_libraries(tst_device_link PRIVATE Qt6::Core Qt6::Test)

add_test(NAME device_link COMMAND tst_device_link)
set_tests_properties(device_link PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# B2：平台层与设置持久化。桌面构建下平台层必须是安全空实现，
# 这条用例就是防止某次改动把它变成"在 PC 上直接崩"。
qt_add_executable(tst_platform
    tst_platform.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/app_settings.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/app_settings.h
    ${CMAKE_SOURCE_DIR}/src/platform/platform.cpp
    ${CMAKE_SOURCE_DIR}/src/platform/platform.h
)

target_include_directories(tst_platform PRIVATE
    ${CMAKE_SOURCE_DIR}/src/comm
    ${CMAKE_SOURCE_DIR}/src/platform
)
target_link_libraries(tst_platform PRIVATE Qt6::Core Qt6::Test)

add_test(NAME platform_bridge COMMAND tst_platform)

# B2：同步链路（SyncVM + AppCore 队列接口）。假 HttpClient 回放 canned
# 响应，不联网；锁的是规范 §8/§9 的上传/拉取/游标语义。
qt_add_executable(tst_sync
    tst_sync.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
    ${CMAKE_SOURCE_DIR}/src/vm/sync_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/sync_vm.h
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.h
    ${CMAKE_SOURCE_DIR}/src/vm/facade_errors.h
    ${CMAKE_SOURCE_DIR}/src/comm/app_settings.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/app_settings.h
    ${CMAKE_SOURCE_DIR}/src/comm/http_client.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/http_client.h
)

target_include_directories(tst_sync PRIVATE
    ${CMAKE_SOURCE_DIR}/src/vm
    ${CMAKE_SOURCE_DIR}/src/comm
)
target_link_libraries(tst_sync PRIVATE Qt6::Core Qt6::Qml Qt6::Network Qt6::Test Qt6::Sql)

add_test(NAME sync_flow COMMAND tst_sync)
# AppCore 落 SQLite 之后（S1）同步测试也会开库：同样隔离到构建目录。
set_tests_properties(sync_flow PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_sync.sqlite")

# B2-9：语音确认意图判定（纯逻辑，无 Android / 麦克风依赖）。
# 锁的是"明确命中才动作、疑问句/无关话不误确认"的白名单语义。
qt_add_executable(tst_voice
    tst_voice.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/voice_intent.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/voice_intent.h
)
target_include_directories(tst_voice PRIVATE ${CMAKE_SOURCE_DIR}/src/comm)
target_link_libraries(tst_voice PRIVATE Qt6::Core Qt6::Test)

add_test(NAME voice_intent COMMAND tst_voice)
set_tests_properties(voice_intent PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# AG1（W1/W2/W3 review 2026-12-16）：文字建计划意图+槽位、关怀话术包、
# 人设 prompt。全是纯逻辑，桌面 / Android 都能跑。
qt_add_executable(tst_ag1_assistant
    tst_ag1_assistant.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/plan_intent.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/plan_intent.h
    ${CMAKE_SOURCE_DIR}/src/voice/care_phrase_pack.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/care_phrase_pack.h
    ${CMAKE_SOURCE_DIR}/src/msgsender.cpp
    ${CMAKE_SOURCE_DIR}/include/msgsender.h
)
target_include_directories(tst_ag1_assistant PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/comm
    ${CMAKE_SOURCE_DIR}/src/voice
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(tst_ag1_assistant PRIVATE Qt6::Core Qt6::Network Qt6::Test)
target_compile_definitions(tst_ag1_assistant PRIVATE
    AG1_CASES_PATH="${CMAKE_SOURCE_DIR}/tests/eval/ag1/cases.json")

add_test(NAME ag1_assistant COMMAND tst_ag1_assistant)
set_tests_properties(ag1_assistant PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# W2-1 危机接线回归（2026-12-19 review）：AssistantVM 此前不在任何测试目标里。
# 验证危机句请求次数为 0、crisisDetected 只发一次、忙时也先判危机。
qt_add_executable(tst_assistant_vm
    tst_assistant_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/assistant_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/assistant_vm.h
    ${CMAKE_SOURCE_DIR}/src/vm/local_intent.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/local_intent.h
    ${CMAKE_SOURCE_DIR}/src/vm/plan_tools.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/plan_tools.h
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/app_core.h
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/profile_vm.h
    ${CMAKE_SOURCE_DIR}/src/msgsender.cpp
    ${CMAKE_SOURCE_DIR}/include/msgsender.h
    ${CMAKE_SOURCE_DIR}/src/comm/plan_intent.cpp
    ${CMAKE_SOURCE_DIR}/src/comm/plan_intent.h
    ${CMAKE_SOURCE_DIR}/src/voice/care_phrase_pack.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/care_phrase_pack.h
)
target_include_directories(tst_assistant_vm PRIVATE
    ${CMAKE_SOURCE_DIR}/src/vm
    ${CMAKE_SOURCE_DIR}/src/comm
    ${CMAKE_SOURCE_DIR}/src/voice
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(tst_assistant_vm PRIVATE Qt6::Core Qt6::Qml Qt6::Network Qt6::Test Qt6::Sql)
add_test(NAME assistant_vm COMMAND tst_assistant_vm)
# W1-5 确认流程会写库做断言，隔离到构建目录，绝不碰用户 %APPDATA% 的真实数据。
set_tests_properties(assistant_vm PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_assistant_vm.sqlite")

# AG2 · S4：唤醒词/呼救词的纯逻辑（不依赖 sherpa / Android）。
# 锁的是"哪句话该进 SOS"：KWS 的显示词要精确匹配，整句里出现才算。
qt_add_executable(tst_kws
    tst_kws.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/utterance_gate.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/utterance_gate.h
    ${CMAKE_SOURCE_DIR}/src/voice/kws_logic.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/kws_logic.h
)
target_include_directories(tst_kws PRIVATE ${CMAKE_SOURCE_DIR}/src/voice)
target_link_libraries(tst_kws PRIVATE Qt6::Core Qt6::Test)

add_test(NAME kws_logic COMMAND tst_kws)
set_tests_properties(kws_logic PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# 离线播报的文字处理：变调、多音字、量词前的数字。
# 顺带拿仓库里的 lexicon.txt 核对替换字的读音，换模型时能发现对不上。
qt_add_executable(tst_tts_text
    tst_tts_text.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/tts_text.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/tts_text.h
)
target_include_directories(tst_tts_text PRIVATE ${CMAKE_SOURCE_DIR}/src/voice)
target_link_libraries(tst_tts_text PRIVATE Qt6::Core Qt6::Test)
target_compile_definitions(tst_tts_text PRIVATE
    TTS_LEXICON_PATH="${CMAKE_SOURCE_DIR}/android/assets/models/tts-vits-icefall-zh-aishell3/lexicon.txt")

add_test(NAME tts_text COMMAND tst_tts_text)
set_tests_properties(tts_text PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

qt_add_executable(tst_board_ble tst_board_ble.cpp ../src/comm/ble_link.h
    ../src/comm/device_link.cpp ../src/vm/app_core.cpp ../src/vm/board_vm.cpp)
target_include_directories(tst_board_ble PRIVATE ../src/vm ../src/comm ../src/platform)
target_compile_definitions(tst_board_ble PRIVATE YIBAN_NO_BLUETOOTH)
target_link_libraries(tst_board_ble PRIVATE Qt6::Core Qt6::Qml Qt6::Sql Qt6::Test)
add_test(NAME board_ble COMMAND tst_board_ble)
set_tests_properties(board_ble PROPERTIES ENVIRONMENT
    "YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_board_ble.sqlite")

if(YIBAN_WIFI_BOARD AND NOT TARGET Qt6::HttpServer)
    find_package(Qt6 QUIET COMPONENTS HttpServer)
endif()
if(YIBAN_WIFI_BOARD AND TARGET Qt6::HttpServer)
    qt_add_executable(tst_wifi tst_wifi.cpp
        ../src/comm/device_link.cpp ../src/comm/wifi_link.cpp)
    target_include_directories(tst_wifi PRIVATE ../src/comm)
    target_compile_definitions(tst_wifi PRIVATE YIBAN_WIFI_TEST)
    target_link_libraries(tst_wifi PRIVATE Qt6::Core Qt6::Network Qt6::HttpServer Qt6::Test)
    add_test(NAME wifi_board COMMAND tst_wifi)

    qt_add_executable(tst_board_flow tst_board_flow.cpp
        ../src/vm/app_core.cpp ../src/vm/reminder_vm.cpp ../src/vm/board_vm.cpp
        ../src/comm/device_link.cpp ../src/comm/wifi_link.cpp)
    target_include_directories(tst_board_flow PRIVATE ../src/vm ../src/comm ../src/platform)
    target_compile_definitions(tst_board_flow PRIVATE YIBAN_WIFI_TEST YIBAN_WIFI_BOARD YIBAN_NO_BLUETOOTH)
    target_link_libraries(tst_board_flow PRIVATE Qt6::Core Qt6::Qml Qt6::Sql
        Qt6::Network Qt6::HttpServer Qt6::Test)
    add_test(NAME board_flow COMMAND tst_board_flow)
    set_tests_properties(board_flow PROPERTIES ENVIRONMENT
        "YIBAN_APP_DB=${CMAKE_CURRENT_BINARY_DIR}/tst_board_flow.sqlite")
endif()

# AG2 · B-11：VoiceVM 的状态机单测（假引擎，不依赖 sherpa / Android / 麦克风）。
# 锁的是：唤醒应答播完才听一句、关开关/暂停期间不偷听、暂停按来源计数、
# 整句里含"救命"不算呼救、麦克风打不开进 no_mic。
qt_add_executable(tst_voice_vm
    tst_voice_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/voice_vm.cpp
    ${CMAKE_SOURCE_DIR}/src/vm/voice_vm.h
    ${CMAKE_SOURCE_DIR}/src/voice/voice_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/voice_engine.h
    ${CMAKE_SOURCE_DIR}/src/voice/kws_logic.cpp
    ${CMAKE_SOURCE_DIR}/src/voice/kws_logic.h
    ${CMAKE_SOURCE_DIR}/src/platform/platform.cpp
    ${CMAKE_SOURCE_DIR}/src/platform/platform.h
)
target_include_directories(tst_voice_vm PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/vm
    ${CMAKE_SOURCE_DIR}/src/voice
    ${CMAKE_SOURCE_DIR}/src/platform
)
target_link_libraries(tst_voice_vm PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Test)

add_test(NAME voice_vm COMMAND tst_voice_vm)
set_tests_properties(voice_vm PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
