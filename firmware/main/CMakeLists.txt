idf_component_register(
    SRCS "app_main.c" "p4_ui.c" "p4_drawing.c" "p4_svg_draw.c" "p4_music.c" "p4_speech.c" "p4_video.c" "p4_video_rgb.c" "p4_signage.c" "p4_settings.c"
         "p4_standby.c" "p4_panel.c" "p4_touch.c" "p4_touch_lp.c" "p4_report.c" "p4_profile.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES mame_tts mu_render svg_renderer
                  esp_lcd esp_driver_jpeg esp_driver_ppa esp_driver_gpio esp_driver_gptimer esp_driver_ledc esp_driver_uart
                  esp_driver_usb_serial_jtag esp_driver_i2c esp_driver_i2s esp_audio_codec esp_h264 esp_hw_support esp_mm esp_partition esp_pm esp_psram
                  esp_rom esp_timer esp_vfs_console mbedtls nvs_flash ulp vfs)

# These touch every pixel of a picture.
set_source_files_properties("p4_video.c" "p4_video_rgb.c" PROPERTIES COMPILE_OPTIONS "-O3")

# The H.264 decoder's memory: see p4_video.c.
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=heap_caps_malloc_prefer" "-Wl,--wrap=heap_caps_calloc_prefer")

# Received bytes got lost whenever something was sent over USB: see p4_usb_fix.h.
idf_component_get_property(usb_lib esp_driver_usb_serial_jtag COMPONENT_LIB)
target_compile_options(${usb_lib} PRIVATE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/p4_usb_fix.h\"")

# tools/idf.ps1 -SignageBench: play each signage page for a few seconds and log its speed.
if(SIGNAGE_BENCH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_SIGNAGE_BENCH)
endif()

# The LP program is compiled with the include directories of this component; its SDK headers need these.
target_include_directories(${COMPONENT_LIB} INTERFACE
    "${IDF_PATH}/components/esp_driver_uart/include" "${IDF_PATH}/components/esp_driver_i2s/include"
    "${IDF_PATH}/components/esp_adc/include" "${IDF_PATH}/components/esp_adc/esp32p4/include")
ulp_embed_binary(p4_touch_wake_lp "p4_touch_lp_program.c" "p4_touch_lp.c")
