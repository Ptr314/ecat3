# The emulator core: Qt free, shared by every build - the windowed and the
# console targets of src/CMakeLists.txt and the browser build of
# src/wasm/CMakeLists.txt. A core file is added here and nowhere else; the two
# hand-kept copies this replaced let a file reach the desktop and break the web
# build only.
#
# Defines ECAT_CORE_SOURCES, absolute paths. With EXTERNAL_Z80 and USE_SDL_AUDIO
# unset the browser gets the built-in Z80 and miniaudio.

set(ECAT_CORE_SOURCES
    emulator/config.cpp emulator/config.h
    emulator/config_ext.cpp emulator/config_ext.h
    platform/encoder_process.cpp platform/encoder_process.h
    platform/host_dir.cpp platform/host_dir.h
    platform/host_serial.cpp platform/host_serial.h
    platform/host_system.cpp platform/host_system.h
    platform/checked_file.cpp platform/checked_file.h
    emulator/cache.cpp emulator/cache.h
    emulator/video_recorder.cpp emulator/video_recorder.h
    emulator/config_fields.cpp emulator/config_fields.h
    emulator/state.cpp emulator/state.h
    emulator/state_save.cpp emulator/state_save.h
    emulator/base64.cpp emulator/base64.h
    emulator/core.cpp emulator/core.h
    emulator/debug.h
    emulator/result.h
    emulator/emulator.cpp emulator/emulator.h
    emulator/emu_key.h
    emulator/thread_compat.h
    emulator/utils.cpp emulator/utils.h
    emulator/files.h emulator/files.cpp
    emulator/renderer.h emulator/frame_blender.h
    emulator/disasm.h emulator/disasm.cpp
    emulator/disasm_pdp11.h emulator/disasm_pdp11.cpp
    emulator/disasm_x86.h emulator/disasm_x86.cpp
    emulator/disasm_i8051.h emulator/disasm_i8051.cpp
    emulator/disasm_buffer.h emulator/disasm_buffer.cpp

    emulator/script/script_types.h
    emulator/script/script_parser.cpp emulator/script/script_parser.h
    emulator/script/script_log.cpp emulator/script/script_log.h
    emulator/script/script_engine.cpp emulator/script/script_engine.h
    emulator/script/script_recorder.cpp emulator/script/script_recorder.h
    emulator/script/platform_launch.cpp emulator/script/platform_launch.h

    emulator/devices/cpu/i8080.cpp emulator/devices/cpu/i8080.h
    emulator/devices/cpu/i8080_context.h
    emulator/devices/cpu/i8080core.h emulator/devices/cpu/i8080core.cpp
    emulator/devices/cpu/6502core.h emulator/devices/cpu/6502core.cpp
    emulator/devices/cpu/6502.h emulator/devices/cpu/6502.cpp
    emulator/devices/cpu/pdp11_context.h emulator/devices/cpu/pdp11core.h emulator/devices/cpu/pdp11core.cpp emulator/devices/cpu/pdp11core_vm3.cpp emulator/devices/cpu/pdp11core_fp.cpp
    emulator/devices/cpu/k1801vm1.h emulator/devices/cpu/k1801vm1.cpp
    emulator/devices/cpu/vm2_bus.cpp
    emulator/devices/cpu/i8051.h emulator/devices/cpu/i8051.cpp
    emulator/devices/cpu/i8086_context.h emulator/devices/cpu/i8086core.h emulator/devices/cpu/i8086core.cpp
    emulator/devices/cpu/i8086.h emulator/devices/cpu/i8086.cpp
    emulator/devices/cpu/vm1_timing.h emulator/devices/cpu/vm1_timing.cpp emulator/devices/cpu/vm1_timing_table.inc
    emulator/devices/cpu/z80.h emulator/devices/cpu/z80.cpp
    emulator/devices/cpu/ie15.h emulator/devices/cpu/ie15.cpp
    emulator/devices/cpu/cpu_utils.h

    emulator/devices/common/i8255.cpp emulator/devices/common/i8255.h
    emulator/devices/common/keyboard.cpp emulator/devices/common/keyboard.h
    emulator/devices/common/msx_mouse.h emulator/devices/common/msx_mouse.cpp
    emulator/devices/common/ms7007.cpp emulator/devices/common/ms7007.h
    emulator/devices/common/scankeyboard.cpp emulator/devices/common/scankeyboard.h
    emulator/devices/common/mapkeyboard.h emulator/devices/common/mapkeyboard.cpp
    emulator/devices/common/speaker.cpp emulator/devices/common/speaker.h
    emulator/devices/common/ay8910.cpp emulator/devices/common/ay8910.h
    emulator/devices/common/covox.cpp emulator/devices/common/covox.h
    emulator/devices/common/via6522.cpp emulator/devices/common/via6522.h
    emulator/devices/common/sound.h emulator/devices/common/sound.cpp
    emulator/devices/common/tape.cpp emulator/devices/common/tape.h
    emulator/devices/common/wd1793.h emulator/devices/common/wd1793.cpp
    emulator/devices/common/gmd70.h emulator/devices/common/gmd70.cpp
    emulator/devices/common/fdd.h emulator/devices/common/fdd.cpp emulator/devices/common/fdd_woz.cpp emulator/devices/common/fdd_apple13.cpp
    emulator/devices/common/wd1010.h emulator/devices/common/wd1010.cpp
    emulator/devices/common/upd765.h emulator/devices/common/upd765.cpp
    emulator/devices/common/joystick.h emulator/devices/common/joystick.cpp
    emulator/devices/common/connector.h emulator/devices/common/connector.cpp
    emulator/devices/common/mouse.h emulator/devices/common/mouse.cpp
    emulator/devices/common/i8257.h emulator/devices/common/i8257.cpp
    emulator/devices/common/i8275.h emulator/devices/common/i8275.cpp
    emulator/devices/common/i8275display.h emulator/devices/common/i8275display.cpp
    emulator/devices/common/i8251.h emulator/devices/common/i8251.cpp
    emulator/devices/common/dl11.h emulator/devices/common/dl11.cpp
    emulator/devices/common/byte_tap.h emulator/devices/common/byte_tap.cpp
    emulator/devices/common/k1801vp1_033.h emulator/devices/common/k1801vp1_033.cpp
    emulator/devices/common/printer.h emulator/devices/common/printer.cpp
    emulator/devices/common/virq_line.h
    emulator/devices/common/serial_line.h emulator/devices/common/serial_line.cpp
    emulator/devices/common/clock_feed.h emulator/devices/common/i8253_clock.cpp
    emulator/devices/common/i8279.h emulator/devices/common/i8279.cpp
    emulator/devices/common/i8253.h emulator/devices/common/i8253.cpp
    emulator/devices/common/i8259.h emulator/devices/common/i8259.cpp
    emulator/devices/common/am9519.h emulator/devices/common/am9519.cpp
    emulator/devices/common/scn2661.h emulator/devices/common/scn2661.cpp
    emulator/devices/common/mc146818.h emulator/devices/common/mc146818.cpp
    emulator/devices/common/register.h emulator/devices/common/register.cpp
    emulator/devices/common/page_mapper.h emulator/devices/common/page_mapper.cpp
    emulator/devices/common/plane_pair.h emulator/devices/common/plane_pair.cpp
    emulator/devices/common/indirect_memory.h emulator/devices/common/indirect_memory.cpp
    emulator/devices/common/wait_map.h emulator/devices/common/wait_map.cpp
    emulator/devices/common/generator.h emulator/devices/common/generator.cpp
    emulator/devices/common/raster_display.h emulator/devices/common/raster_display.cpp
    emulator/devices/common/ram_address.h emulator/devices/common/ram_address.cpp
    emulator/devices/common/mux.h emulator/devices/common/mux.cpp

    emulator/devices/specific/o128display.cpp emulator/devices/specific/o128display.h
    emulator/devices/specific/agat_fdc140.h emulator/devices/specific/agat_fdc140.cpp
    emulator/devices/specific/agat_fdc840.h emulator/devices/specific/agat_fdc840.cpp
    emulator/devices/specific/agat_7_display.h emulator/devices/specific/agat_7_display.cpp
    emulator/devices/specific/agat_9_display.h emulator/devices/specific/agat_9_display.cpp
    emulator/devices/specific/agat_9_mapper.h emulator/devices/specific/agat_9_mapper.cpp
    emulator/devices/specific/apple2_mmu.h emulator/devices/specific/apple2_mmu.cpp
    emulator/devices/specific/apple2_iou.h emulator/devices/specific/apple2_iou.cpp
    emulator/devices/specific/apple2_video.h emulator/devices/specific/apple2_video.cpp
    emulator/devices/specific/pravetz_keyboard.h emulator/devices/specific/pravetz_keyboard.cpp
    emulator/devices/specific/liberty_fdc.h emulator/devices/specific/liberty_fdc.cpp
    emulator/devices/specific/apple2_cards.h emulator/devices/specific/apple2_cards.cpp
    emulator/devices/specific/apple2_disk2.h emulator/devices/specific/apple2_disk2.cpp

    emulator/devices/common/ins8250.h emulator/devices/common/ins8250.cpp
    emulator/devices/specific/agat_yazs.h emulator/devices/specific/agat_yazs.cpp
    emulator/devices/specific/uknc_channels.h emulator/devices/specific/uknc_channels.cpp
    emulator/devices/specific/uknc_display.h emulator/devices/specific/uknc_display.cpp
    emulator/devices/specific/uknc_graphics.h emulator/devices/specific/uknc_graphics.cpp
    emulator/devices/specific/uknc_hdd.h emulator/devices/specific/uknc_hdd.cpp
    emulator/devices/specific/uknc_ram_timing.h emulator/devices/specific/uknc_ram_timing.cpp
    emulator/devices/specific/bk_memory.h
    emulator/devices/specific/smk512.h emulator/devices/specific/smk512.cpp
    emulator/devices/specific/azbk.h emulator/devices/specific/azbk.cpp
    emulator/devices/specific/azbk_vga.h emulator/devices/specific/azbk_vga.cpp
    emulator/devices/specific/azbk_blitter.h emulator/devices/specific/azbk_blitter.cpp
    emulator/devices/specific/ay_board.cpp
    emulator/devices/specific/azbk_display.h emulator/devices/specific/azbk_display.cpp
    emulator/devices/specific/azbk_sound.h emulator/devices/specific/azbk_sound.cpp
    emulator/devices/specific/azbk_disk.h emulator/devices/specific/azbk_disk.cpp
    emulator/devices/specific/azbk_sdcard.h emulator/devices/specific/azbk_sdcard.cpp
    emulator/devices/common/hdd_unit.h emulator/devices/common/hdd_unit.cpp
    emulator/devices/specific/a16m.h emulator/devices/specific/a16m.cpp
    emulator/devices/specific/uknc_timer.h emulator/devices/specific/uknc_timer.cpp
    emulator/devices/specific/uknc_keyboard.h emulator/devices/specific/uknc_keyboard.cpp
    emulator/devices/specific/uknc_mouse.h emulator/devices/specific/uknc_mouse.cpp
    emulator/devices/specific/ms7004.h emulator/devices/specific/ms7004.cpp
    emulator/devices/specific/dvk_ksm_display.h emulator/devices/specific/dvk_ksm_display.cpp
    emulator/devices/specific/dvk_ie15.h emulator/devices/specific/dvk_ie15.cpp
    emulator/devices/specific/dvk_mx.h emulator/devices/specific/dvk_mx.cpp
    emulator/devices/specific/dvk_kgd.h emulator/devices/specific/dvk_kgd.cpp
    emulator/devices/specific/dvk_dx.h emulator/devices/specific/dvk_dx.cpp
    emulator/devices/specific/dvk_lks.h emulator/devices/specific/dvk_lks.cpp
    emulator/devices/specific/e85_sys.h emulator/devices/specific/e85_sys.cpp
    emulator/devices/specific/e85_comm.h emulator/devices/specific/e85_comm.cpp
    emulator/devices/specific/e85_video.h emulator/devices/specific/e85_video.cpp
    emulator/devices/specific/e85_kngmd.h emulator/devices/specific/e85_kngmd.cpp
    emulator/devices/specific/e85_knmd.h emulator/devices/specific/e85_knmd.cpp
    emulator/devices/specific/e85_mc1702.h emulator/devices/specific/e85_mc1702.cpp
    emulator/devices/specific/dvk_panel.h emulator/devices/specific/dvk_panel.cpp
    emulator/devices/specific/dvk_kcgd.h emulator/devices/specific/dvk_kcgd.cpp
    emulator/devices/specific/dvk_kmd.h emulator/devices/specific/dvk_kmd.cpp
    emulator/devices/specific/dvk_dw.h emulator/devices/specific/dvk_dw.cpp
    emulator/devices/common/dw_controller.h emulator/devices/common/dw_controller.cpp
    emulator/devices/common/hdd_image.h emulator/devices/common/hdd_image.cpp
    emulator/devices/specific/uknc_sound.h emulator/devices/specific/uknc_sound.cpp
    emulator/devices/specific/argo_keyboard.h emulator/devices/specific/argo_keyboard.cpp
    emulator/devices/specific/argo_memory.h emulator/devices/specific/argo_memory.cpp
    emulator/devices/specific/pk11_display.h emulator/devices/specific/pk11_display.cpp
    emulator/devices/specific/pk11_ppi.h emulator/devices/specific/pk11_ppi.cpp
    emulator/devices/specific/pk11_storage.h emulator/devices/specific/pk11_storage.cpp
    emulator/devices/specific/pk11_mmu.h emulator/devices/specific/pk11_mmu.cpp
    emulator/devices/specific/zx_keyboard.h emulator/devices/specific/zx_keyboard.cpp
    emulator/devices/specific/oric_ula.h emulator/devices/specific/oric_ula.cpp
    emulator/devices/specific/unior_memory.h emulator/devices/specific/unior_memory.cpp
    emulator/devices/specific/agat_common.h
    emulator/devices/specific/irisha_display.h emulator/devices/specific/irisha_display.cpp
    emulator/devices/specific/bk_display.h emulator/devices/specific/bk_display.cpp
    emulator/devices/specific/poisk.h emulator/devices/specific/poisk.cpp
    emulator/devices/specific/bk_timer.h emulator/devices/specific/bk_timer.cpp
    emulator/devices/specific/bk_fdc.h emulator/devices/specific/bk_fdc.cpp

    emulator/audio/rate_match.h
    platform/audio_driver.h platform/audio_driver.cpp

    libs/crc16.h libs/crc16.cpp
    libs/lodepng/lodepng.cpp libs/lodepng/lodepng.h
    libs/mfm_formats.h
    libs/mfm_tools.h libs/mfm_tools.cpp
    libs/zip_reader.h libs/zip_reader.cpp
    libs/zip_writer.h libs/zip_writer.cpp
    libs/audio_filters.h

    libs/ini_wrapper.h libs/ini_wrapper.cpp
)

if(USE_SDL_AUDIO)
    list(APPEND ECAT_CORE_SOURCES platform/audio_driver_sdl.h platform/audio_driver_sdl.cpp)
else()
    list(APPEND ECAT_CORE_SOURCES
        platform/audio_driver_miniaudio.h platform/audio_driver_miniaudio.cpp
        libs/miniaudio/miniaudio.c
    )
endif()

if(EXTERNAL_Z80)
    list(APPEND ECAT_CORE_SOURCES libs/z80.hpp)
else()
    list(APPEND ECAT_CORE_SOURCES
        emulator/devices/cpu/z80_context.h
        emulator/devices/cpu/z80core.h emulator/devices/cpu/z80core.cpp
    )
endif()

list(TRANSFORM ECAT_CORE_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/")

# miniaudio only plays (ma_device, audio_driver_miniaudio.cpp). Its decoders
# (WAV, FLAC, MP3), encoder, generators, node graph and engine went into every
# build all the same: 0.3 MB of the Windows exe. The driver gets the same
# switches, so that both files read the header alike and a call into the parts
# left out fails to compile
set_property(SOURCE
        ${CMAKE_CURRENT_LIST_DIR}/libs/miniaudio/miniaudio.c
        ${CMAKE_CURRENT_LIST_DIR}/platform/audio_driver_miniaudio.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS
        MA_NO_DECODING MA_NO_ENCODING MA_NO_WAV MA_NO_FLAC MA_NO_MP3
        MA_NO_GENERATION MA_NO_NODE_GRAPH MA_NO_ENGINE MA_NO_RESOURCE_MANAGER
)
