cmake_minimum_required(VERSION 3.15)

include(proj.conf)

find_package(bouffalo_sdk REQUIRED HINTS $ENV{BL_SDK_BASE})

target_sources(app PRIVATE
                   http_server.c
                   ble_central.c
                   ink_protocol.c
                   render.c
                   ntp.c
                   mqtt_client.c
                   )

sdk_add_include_directories(.)

sdk_set_main_file(main.c)

project(ink_gateway)
