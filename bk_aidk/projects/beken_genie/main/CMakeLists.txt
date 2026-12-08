set(incs . include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../common_components/dual_screen_avi_play
)
set(srcs)

list(APPEND srcs
    app_main.c
)

if (CONFIG_SYS_CPU0)
list(APPEND srcs
    audio_para.c
    weather_app.c
    tweetnacl.c
    miniz_tinfl.c
)
set_source_files_properties(tweetnacl.c miniz_tinfl.c PROPERTIES COMPILE_FLAGS "-w")
endif()

if (CONFIG_OVERRIDE_FLASH_PARTITION)
    list(APPEND srcs
        vendor_flash.c
    )
endif()

if (CONFIG_HTTP_CONFIG_SERVER AND CONFIG_SYS_CPU0)
    list(APPEND srcs
        http_config_server.c
    )
endif()

if (CONFIG_HTTP_CONFIG_SERVER AND CONFIG_HTTP_CAMERA AND CONFIG_SYS_CPU0)
    list(APPEND srcs
        http_camera.c
    )
endif()

armino_component_register(SRCS "${srcs}" 
    INCLUDE_DIRS "${incs}" 
    PRIV_REQUIRES bk_init lwip_intf_v2_1 agora-iot-sdk media_service multimedia avdk_utils mbedtls json wanson 
    bk_wanson_asr bk_factory_config bk_nfc bk_app_event bk_countdown bk_led_blink bk_motor bk_boarding_service 
    bk_smart_config bk_bt bk_key_app asr audio_engine video_engine network_transfer
    bk_wifi bk_netif bk_batt_monitor ota bk_system bk_rtos webclient psa_mbedtls easy_flash bk_vfs
)
