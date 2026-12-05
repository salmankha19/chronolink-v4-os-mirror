# components/display_faces/CMakeLists.txt
#
# Layer 6 (application), but the one application component with no application
# dependencies. A face is a pure function of (geometry, style, data) -> dm_frame_t,
# so this component imports nothing but the command vocabulary
# (display_manager.h) and the RGB565 colour type (hal_gfx.h). No HAL driver, no
# FreeRTOS, no NVS, no services -- that is what lets the whole layout be tested
# on the host (display_faces_host_tests/) and re-used on a second panel.
#
# face_assets.c is GENERATED (scripts/gen_face_assets.py): the lattice band
# bitmaps for the two panel widths. It is compiled in here rather than
# registered from here, because registering needs display_manager and this
# component deliberately does not link it -- the caller registers the icons and
# the face only emits DM_CMD_BLIT_ICON.
#
# REQUIRES carries display_manager and chronolink_hal for their INCLUDE_DIRS
# only (the dm_cmd_* builders and HAL_GFX_ColorFromRGB are `static inline` in
# the headers), which is why nothing here needs to be linked to call them. The
# dependency order stays Flash -> PDL -> HAL -> ... -> App: this sits at the top.
idf_component_register(
    SRCS
        "src/display_faces.c"
        "src/face0_masjidal_parchment.c"
        "src/face_assets.c"
    INCLUDE_DIRS "include"
    REQUIRES
        display_manager
        chronolink_hal
)
