cmake_minimum_required(VERSION 3.21)

project(modbus_mqtt_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# 控制台程序只需要 Core（事件循环/定时器）、Network（QTcpSocket）、Mqtt（发布）
find_package(Qt6 REQUIRED COMPONENTS Core Network Mqtt)

qt_standard_project_setup()

qt_add_executable(modbus_mqtt_gateway
    main.cpp
    modbusclient.cpp
    modbusclient.h
)

target_link_libraries(modbus_mqtt_gateway PRIVATE
    Qt6::Core
    Qt6::Network
    Qt6::Mqtt
)

#每次构建后把config.json拷贝到exe旁边
add_custom_command(TARGET modbus_mqtt_gateway POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/config.json"
    "$<TARGET_FILE_DIR:modbus_mqtt_gateway>/config.json")

if (MSVC)
    target_compile_options(modbus_mqtt_gateway PRIVATE /utf-8)
endif()
