# PS1Recomp Tests
# Structure: tests/<component>/test_<module>.cpp

# ------------------------------------------
# Analyzer Tests
# ------------------------------------------
add_executable(ps1Analyzer_tests
    analyzer/test_elf_parser.cpp
)

target_link_libraries(ps1Analyzer_tests
    PRIVATE
        GTest::gtest_main
        ps1Analyzer_lib
)

gtest_discover_tests(ps1Analyzer_tests)

# ------------------------------------------
# Runtime Tests
# ------------------------------------------
add_executable(ps1Runtime_tests
    runtime/test_cpu_context.cpp
    runtime/test_emuptr.cpp
    runtime/test_memory.cpp
    runtime/test_runtime_macros.cpp
    runtime/test_gte.cpp
    runtime/test_cue_parser.cpp
    runtime/test_bin_reader.cpp
    runtime/test_iso9660.cpp
    runtime/test_exe_extractor.cpp
    runtime/test_virtual_fs.cpp
    runtime/test_disc_image.cpp
    runtime/test_libcrypt.cpp
    runtime/test_jp_disc_font.cpp
    runtime/test_heap.cpp
    runtime/test_event_system.cpp
    runtime/test_file_io.cpp
    runtime/test_bios.cpp
    runtime/test_bios_table_a.cpp
    runtime/test_bios_table_b.cpp
    runtime/test_bios_table_c.cpp
    runtime/test_bios_integration.cpp
    runtime/test_bios_custom_exception.cpp
    runtime/test_gpu_commands.cpp
    runtime/test_gpu_dma.cpp
    runtime/test_gpu_lines_rects.cpp
    runtime/test_gpu_rasterizer.cpp
    runtime/test_gpu_textures.cpp
    runtime/test_gpu_mask_effects.cpp
    runtime/test_gpu_internal_res.cpp
    runtime/test_gpu_widescreen.cpp
    runtime/test_gpu_pgxp.cpp
    runtime/test_gpu_texfilter.cpp
    runtime/test_gpu_shadow_thread.cpp
    runtime/test_gpu_texture_window.cpp
    runtime/test_gpu_blend.cpp
    runtime/test_gpu_display.cpp
    runtime/test_gpu_vram.cpp
    runtime/test_gpu_true_color.cpp
    runtime/test_spu.cpp
    runtime/test_cdrom_controller.cpp
    runtime/test_xa_adpcm.cpp
    runtime/test_dma.cpp
    runtime/test_input.cpp
    runtime/test_host_bindings.cpp
    runtime/test_active_device.cpp
    runtime/test_input_script.cpp
    runtime/test_menu_hold.cpp
    runtime/test_late_poll.cpp
    runtime/test_rumble.cpp
    runtime/test_bindings.cpp
    runtime/test_controls_menu.cpp
    runtime/test_texture_packs_menu.cpp
    runtime/test_state_chord.cpp
    runtime/test_load_confirm.cpp
    runtime/test_screen_filter.cpp
    runtime/test_display_layout.cpp
    runtime/test_frame_pacing.cpp
    runtime/test_icon_swap.cpp
    runtime/test_texture_replace.cpp
    runtime/test_model_replace.cpp
    runtime/test_cheats.cpp
    runtime/test_vs_rooms.cpp
    runtime/test_vs_items.cpp
    runtime/test_vs_text_codec.cpp
    runtime/test_vs_text_wrap.cpp
    runtime/test_vs_text_hooks.cpp
    runtime/test_vs_title.cpp
    runtime/test_vs_menubar.cpp
    runtime/test_osd.cpp
    runtime/test_bug_report.cpp
    runtime/test_log_ring.cpp
    runtime/test_report_rings.cpp
    runtime/test_log_level.cpp
    runtime/test_mdec.cpp
    runtime/test_timers.cpp
    runtime/test_save_state.cpp
    runtime/test_state_gpu.cpp
    runtime/test_state_audio_cd.cpp
    runtime/test_state_system.cpp
    runtime/test_config.cpp
    runtime/test_settings.cpp
    runtime/test_menu.cpp
    runtime/test_second_screen.cpp
    runtime/test_bestiary.cpp
    runtime/test_game_font.cpp
    runtime/test_strings.cpp
    runtime/test_game_files.cpp
    runtime/test_gpu_screenshot.cpp
    runtime/test_game_validation.cpp
    runtime/test_overlay_manager.cpp
    runtime/test_psyq_hle.cpp
    runtime/test_psyq_registry.cpp
    runtime/test_release.cpp
    runtime/test_psyq_libapi.cpp
    runtime/test_psyq_gpu.cpp
    runtime/test_psyq_hle_contracts.cpp
    runtime/test_psyq_cd.cpp
    runtime/test_psyq_gte.cpp
    runtime/test_psyq_font.cpp
    runtime/test_psyq_pad.cpp
    runtime/test_psyq_libc.cpp
    runtime/test_psyq_state.cpp
    runtime/test_metrics.cpp
    runtime/test_profile.cpp
    runtime/test_golden_frame.cpp
    runtime/test_gte_ops.cpp
    runtime/test_gpu_primitives.cpp
    runtime/test_bios_syscalls.cpp
    runtime/test_cdrom_commands.cpp
    runtime/test_step_control.cpp
    runtime/test_interpreter.cpp
)

if(PS1RECOMP_GOOL)
    target_sources(ps1Runtime_tests PRIVATE
        runtime/test_gool.cpp
        runtime/test_gool_interp.cpp)
endif()

target_include_directories(ps1Runtime_tests
    PRIVATE
        ${CMAKE_SOURCE_DIR}/ps1Runtime/include
        ${CMAKE_SOURCE_DIR}/ps1Runtime/src
)

target_link_libraries(ps1Runtime_tests
    PRIVATE
        ps1Runtime_lib
        GTest::gtest_main
        fmt::fmt
)

target_compile_definitions(ps1Runtime_tests PRIVATE
    GTE_CONSOLE_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/runtime/data/gte_console_vectors.txt")

# Several tests keep a ps1::Memory (2 MB of RAM and more) on the stack; Windows'
# default 1 MB main-thread stack overflows on them.
if(WIN32)
    target_link_options(ps1Runtime_tests PRIVATE -Wl,--stack,33554432)
endif()

gtest_discover_tests(ps1Runtime_tests)
