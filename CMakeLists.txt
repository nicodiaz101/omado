cmake_minimum_required(VERSION 3.21)
project(omado VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick QuickControls2 Network Sql DBus Concurrent)
find_package(Qt6Keychain REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_path(QRENCODE_INCLUDE_DIR qrencode.h REQUIRED)
find_library(QRENCODE_LIBRARY qrencode REQUIRED)

if(COMMAND qt_policy)
    qt_policy(SET QTP0001 OLD)
    qt_policy(SET QTP0004 OLD)
endif()

add_library(omado_lib STATIC
    src/core/ThemeReader.cpp
    src/core/Database.cpp
    src/core/HybridLogicalClock.cpp
    src/core/NotificationService.cpp
    src/core/ReminderService.cpp
    src/core/DaemonService.cpp
    src/core/KeychainStore.cpp
    src/core/MeshCrypto.cpp
    src/core/QrImageProvider.cpp
    src/core/AvahiDiscoveryService.cpp
    src/core/MeshPeerSession.cpp
    src/core/SyncEngine.cpp
    src/models/LocalRepository.cpp
    src/models/TaskListModel.cpp
    src/models/TaskModel.cpp
    src/core/TaskInputParser.cpp
    src/core/Translator.cpp
    src/core/CliRunner.cpp
    src/core/UpdateService.cpp
    src/core/WeatherService.cpp
    src/core/SettingsBridge.cpp
    src/core/SmartEntityDetector.cpp
    src/core/McpServer.cpp
    src/models/TimelineModel.cpp
)

qt_add_resources(omado_lib "omado_resources"
    PREFIX "/qt/qml/OmaDo/resources"
    BASE "src/resources"
    FILES
        src/resources/SKILL.md
)

qt_add_resources(omado_lib "omado_i18n"
    PREFIX "/qt/qml/OmaDo/i18n"
    BASE "src/i18n"
    FILES
        src/i18n/ar.json
        src/i18n/bg.json
        src/i18n/bn.json
        src/i18n/ca.json
        src/i18n/cs.json
        src/i18n/da.json
        src/i18n/de.json
        src/i18n/el.json
        src/i18n/en.json
        src/i18n/es-MX.json
        src/i18n/es.json
        src/i18n/et.json
        src/i18n/fa.json
        src/i18n/fi.json
        src/i18n/fil.json
        src/i18n/fr.json
        src/i18n/ga.json
        src/i18n/he.json
        src/i18n/hi.json
        src/i18n/hr.json
        src/i18n/hu.json
        src/i18n/id.json
        src/i18n/is.json
        src/i18n/it.json
        src/i18n/ja.json
        src/i18n/ko.json
        src/i18n/lt.json
        src/i18n/lv.json
        src/i18n/ms.json
        src/i18n/nl.json
        src/i18n/no.json
        src/i18n/pl.json
        src/i18n/pt-BR.json
        src/i18n/pt.json
        src/i18n/ro.json
        src/i18n/ru.json
        src/i18n/si.json
        src/i18n/sk.json
        src/i18n/sl.json
        src/i18n/sr.json
        src/i18n/sv.json
        src/i18n/sw.json
        src/i18n/ta.json
        src/i18n/th.json
        src/i18n/tr.json
        src/i18n/uk.json
        src/i18n/ur.json
        src/i18n/uz.json
        src/i18n/vi.json
        src/i18n/zh-CN.json
        src/i18n/zh-TW.json
)
target_include_directories(omado_lib PUBLIC src/ ${QRENCODE_INCLUDE_DIR})
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(omado_lib PUBLIC -Wall -Wextra -fstack-protector-strong -Wformat -Wformat-security
        $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2>
    )
    target_link_options(omado_lib PUBLIC -Wl,-z,relro -Wl,-z,now)
endif()
target_link_libraries(omado_lib PUBLIC
    Qt6::Core Qt6::Gui Qt6::Quick Qt6::Network Qt6::Sql Qt6::DBus Qt6::Concurrent
    Qt6Keychain::Qt6Keychain
    OpenSSL::Crypto
    ${QRENCODE_LIBRARY}
)

qt_add_executable(omado src/main.cpp)

qt_add_qml_module(omado
    URI "OmaDo"
    VERSION "1.0"
    QML_FILES
        src/qml/Main.qml
        src/qml/SidePanel.qml
        src/qml/TaskView.qml
        src/qml/TaskDetail.qml
        src/qml/InputBar.qml
        src/qml/TaskDelegate.qml
        src/qml/QuickAddWindow.qml
        src/qml/SnoozeWindow.qml
        src/qml/components/AppIcon.qml
        src/qml/components/CheckCircle.qml
        src/qml/components/SectionSeparator.qml
        src/qml/components/DatePickerPopup.qml
        src/qml/components/TimePickerPopup.qml
        src/qml/components/DraftRemindersPopup.qml
        src/qml/components/DraftStepsPopup.qml
        src/qml/components/RecurrencePopup.qml
        src/qml/components/ListContextMenu.qml
        src/qml/components/ListIconPickerPopup.qml
        src/qml/components/ListRenameDialog.qml
        src/qml/components/MyDaySuggestionsPopup.qml
        src/qml/components/ShortcutHelpOverlay.qml
        src/qml/components/QuickAddGuideDialog.qml
        src/qml/components/UpdateDialog.qml
        src/qml/components/TimelineListView.qml
        src/qml/components/TimelineEventDelegate.qml
        src/qml/components/TimelineTaskDelegate.qml
        src/qml/components/MeshPairingDialog.qml
        src/qml/components/SettingsDialog.qml
        src/qml/components/SmartEntityChips.qml
    RESOURCES
        fonts/iAWriterMono-Regular.ttf
        fonts/iAWriterMono-Bold.ttf
        icons/alarm.svg
        icons/alert-triangle.svg
        icons/arrow-down-up.svg
        icons/calendar.svg
        icons/close.svg
        icons/copy.svg
        icons/external-link.svg
        icons/eye.svg
        icons/eye-off.svg
        icons/folder.svg
        icons/list.svg
        icons/mail.svg
        icons/map-pin.svg
        icons/omado.svg
        icons/phone.svg
        icons/plus.svg
        icons/qr-code.svg
        icons/repeat.svg
        icons/settings.svg
        icons/sparkles.svg
        icons/star.svg
        icons/star-filled.svg
        icons/steps.svg
        icons/sun.svg
        icons/tasks.svg
        icons/trash.svg
        icons/weather-cloud.svg
        icons/weather-moon.svg
        icons/weather-rain.svg
        icons/weather-snow.svg
        icons/weather-storm.svg
        icons/weather-sun.svg
)

target_link_libraries(omado PRIVATE omado_lib Qt6::QuickControls2)

# Installation targets
include(GNUInstallDirs)
install(TARGETS omado RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES icons/omado.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES omado.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES systemd/omado.service DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/user OPTIONAL)
install(FILES systemd/50-omado.preset DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/user-preset OPTIONAL)
install(FILES dbus/io.omarchy.OmaDo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/interfaces OPTIONAL)
install(FILES dbus/io.omarchy.OmaDo.service DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services OPTIONAL)

option(BUILD_TESTING "Build the testing tree." ON)
if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
