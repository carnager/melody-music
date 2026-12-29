# SPDX-License-Identifier: GPL-3.0-only

qt_add_library(
    trackknife_bench_ui ${MELODY_LIBRARY_TYPE}
    tagger_launcher.cpp
    tagger_launcher.hpp
    about_dialog.cpp
    about_dialog.hpp
    apply_actions_popover.cpp
    apply_actions_popover.hpp
    dialog_helpers.cpp
    dialog_helpers.hpp
    bench_main_window.cpp
    bench_main_window.hpp
    bench_list_tabs.cpp
    bench_media_ingest.cpp
    bench_remote.cpp
    bench_playlists.cpp
    bench_plugins.cpp
    bench_plugin_status.cpp
    bench_together.cpp
    bench_favorites.cpp
    panel_image_cache.cpp
    panel_image_cache.hpp
    plugin_list_window.cpp
    plugin_panel_view.cpp
    plugin_settings_dialog.cpp
    plugin_status_button.cpp
    plugin_panel_window.cpp
    plugin_list_window.hpp
    plugin_panel_view.hpp
    plugin_settings_dialog.hpp
    plugin_status_button.hpp
    plugin_panel_window.hpp
    playlist_transfer_bar.cpp
    replaygain_dialog.cpp
    themed_icon.cpp
    themed_icon.hpp
    trackknife_style.cpp
    trackknife_style.hpp
    widget_color_scheme.cpp
    widget_color_scheme.hpp
    search_dialog.cpp
    playlist_transfer_bar.hpp
    bench_metadata_operations.cpp
    bench_dynamic_playlists.cpp
    dynamic_playlist_dialog.cpp
    bench_track_views.cpp
    bench_lastfm.cpp
    bench_scrobbling.cpp
    bench_up_next.cpp
    bench_lyrics.cpp
    lyrics_look.cpp
    lyrics_look.hpp
    lyrics_look_dialog.cpp
    lyrics_look_dialog.hpp
    lyrics_panel.cpp
    lyrics_panel.hpp
    panel_loading_bar.hpp
    up_next_panel.cpp
    up_next_panel.hpp
    up_next_delegate.cpp
    quick_pick_popup.cpp
    quick_pick_popup.hpp
    up_next_delegate.hpp
    bench_transport.cpp
    bench_workspace_layout.cpp
    playback_tab_widget.hpp
    file_scope_view.hpp
    convert_dialog.cpp
    convert_dialog.hpp
    lists_panel.cpp
    bench_lists_panel.cpp
    local_list_edit_bar.cpp
    local_list_edit_bar.hpp
    track_list_find_bar.cpp
    track_list_find_bar.hpp
    library_views_dialog.cpp
    list_view_apply.hpp
    list_layouts_dialog.cpp
    list_layouts_dialog.hpp
    list_view_editor.cpp
    list_view_editor.hpp
    library_views_dialog.hpp
    local_library_panel.cpp
    local_library_panel.hpp
    cover_thumbnail.cpp
    cover_thumbnail.hpp
    cover_review.cpp
    metadata_artwork_section.cpp
    metadata_artwork_section.hpp
    metadata_exact_value_dialog.cpp
    metadata_exact_value_dialog.hpp
    metadata_text_section.cpp
    metadata_text_section.hpp
    metadata_field_review_bar.cpp
    metadata_field_review_bar.hpp
    metadata_properties_dialog.cpp
    metadata_properties_dialog.hpp
    metadata_rule_script_import_dialog.cpp
    metadata_rule_script_import_dialog.hpp
    metadata_scalar_delegate.cpp
    metadata_scalar_delegate.hpp
    engine_folder_dialog.cpp
    output_profiles_widget.cpp
    output_profiles_widget.hpp
    single_instance.cpp
    single_instance.hpp
    undo_location_widget.cpp
    output_icons.cpp
    output_names_widget.cpp
    playlist_folder_widget.cpp
    undo_location_widget.hpp
    output_icons.hpp
    output_names_widget.hpp
    playlist_folder_widget.hpp
    shortcut_settings.cpp
    shortcut_settings.hpp
    settings_dialog.cpp
    settings_dialog.hpp
    setup_dialog.cpp
    setup_dialog.hpp
    two_line_delegate.cpp
    two_line_delegate.hpp
    metadata_transformation_dialog.cpp
    metadata_transformation_dialog.hpp
    musicbrainz_identify_dialog.cpp
    musicbrainz_identify_dialog.hpp
    musicbrainz_track_match_widget.cpp
    musicbrainz_track_match_widget.hpp
    preparation_feedback_dialog.cpp
    preparation_feedback_dialog.hpp
)
add_library(Trackknife::BenchUi ALIAS trackknife_bench_ui)

target_link_libraries(
    trackknife_bench_ui
    PUBLIC Trackknife::Workspace Trackknife::Lists Qt6::Widgets Trackknife::Core Trackknife::UiCommon Trackknife::Engine Trackknife::Discovery Trackknife::Persistence
           Trackknife::Convert Trackknife::Formats Trackknife::Loudness Trackknife::Metadata Trackknife::MusicBrainz
           Trackknife::Operations Trackknife::Audio
           trackknife_project_options
    PRIVATE Qt6::Concurrent Qt6::DBus Qt6::Network Qt6::Svg
            trackknife_project_warnings
)
target_include_directories(trackknife_bench_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_features(trackknife_bench_ui PUBLIC cxx_std_23)

# The vinyl bird and the mascot, for the window and About Melody.
qt_add_resources(
    trackknife_bench_ui "melody_icons"
    PREFIX "/melody"
    BASE "${PROJECT_SOURCE_DIR}/packaging/icons"
    FILES "${PROJECT_SOURCE_DIR}/packaging/icons/melody.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/melody-mascot.svg"
          # The icons an output can be given.
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/speaker.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/headphones.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/tv.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/computer.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/laptop.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/phone.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/car.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/radio.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/living-room.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/kitchen.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/bath.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/bedroom.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/office.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/garden.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/outputs/music.svg"
          # The side panels', transport bar's, library's, and engines' icons.
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/chevron-down.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/folder.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/image-down.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/list-music.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/lyrics.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/panel-right.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/pencil.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/sliders.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/refresh.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/server.svg"
          "${PROJECT_SOURCE_DIR}/packaging/icons/panels/x.svg"
)
# The release and the commit it was built from, for About Melody.
execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE melody_commit
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
)
# On the one file that says it: on the library, each commit compiled all of it.
set_source_files_properties(about_dialog.cpp PROPERTIES COMPILE_DEFINITIONS
    "MELODY_RELEASE=\"${PROJECT_VERSION}\";MELODY_COMMIT=\"${melody_commit}\"")

qt_add_executable(trackknife main.cpp)
target_link_libraries(
    trackknife
    PRIVATE Trackknife::BenchUi Qt6::Widgets trackknife_project_options
            trackknife_project_warnings
)
set_target_properties(trackknife PROPERTIES OUTPUT_NAME melody)

qt_add_executable(melody_tagger tagger_main.cpp)
target_link_libraries(melody_tagger PRIVATE Trackknife::BenchUi Qt6::Widgets
                      trackknife_project_options trackknife_project_warnings)
set_target_properties(melody_tagger PROPERTIES OUTPUT_NAME melody-tagger)
install(TARGETS melody_tagger RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tagger)
install(FILES ${PROJECT_SOURCE_DIR}/packaging/arch/melody-tagger.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT tagger)
install(FILES ${PROJECT_SOURCE_DIR}/packaging/icons/melody.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
        RENAME melody-tagger.svg COMPONENT tagger)

# melody-pick, Quick album and Quick track on their own -- the
# window's picker over any engine melody-cli would use.
qt_add_executable(melody_pick pick_main.cpp)
target_link_libraries(
    melody_pick
    PRIVATE Trackknife::BenchUi melody_cli_engine Qt6::Concurrent Qt6::Widgets
            trackknife_project_options trackknife_project_warnings
)
set_target_properties(melody_pick PROPERTIES OUTPUT_NAME melody-pick)
install(TARGETS melody_pick RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT app)

# Packaged as "app": the window, its desktop entry, and the documents.
install(TARGETS trackknife RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT app)
# And melody:// links -- an invite to listen together -- apart,
# so opening files is as it was.
install(FILES ${PROJECT_SOURCE_DIR}/packaging/arch/melody-link.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT app)
install(FILES ${PROJECT_SOURCE_DIR}/packaging/arch/melody.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT app)
# The official plugins, found under the system's data folder and
# off until enabled.
install(DIRECTORY ${PROJECT_SOURCE_DIR}/plugins/web-search
                  ${PROJECT_SOURCE_DIR}/plugins/about
                  ${PROJECT_SOURCE_DIR}/plugins/lrclib
                  ${PROJECT_SOURCE_DIR}/plugins/scripts
                  ${PROJECT_SOURCE_DIR}/plugins/together
                  ${PROJECT_SOURCE_DIR}/plugins/dropwatch
                  ${PROJECT_SOURCE_DIR}/plugins/karma
                  ${PROJECT_SOURCE_DIR}/plugins/audiodump
                  ${PROJECT_SOURCE_DIR}/plugins/musicdiary
        DESTINATION ${CMAKE_INSTALL_DATADIR}/melody/plugins COMPONENT app
        USE_SOURCE_PERMISSIONS PATTERN "__pycache__" EXCLUDE)
# The shipped themes, found under the system's data folder; user themes of the
# same id in ~/.local/share/melody/themes win.
install(FILES ${PROJECT_SOURCE_DIR}/themes/dark.json
              ${PROJECT_SOURCE_DIR}/themes/light.json
        DESTINATION ${CMAKE_INSTALL_DATADIR}/melody/themes COMPONENT app)
# The vinyl bird, for the desktop entry and the window.
install(FILES ${PROJECT_SOURCE_DIR}/packaging/icons/melody.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps COMPONENT app)

melody_precompile_ui_headers(trackknife_bench_ui)
