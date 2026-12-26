idf_component_register(SRCS "renderer.c" "renderer_pie.c" "renderer_fx.c" "ir_framing.c" "svg_anim.c" INCLUDE_DIRS "include")
# The app builds with -Og; filling 800x480 pixels needs more.
target_compile_options(${COMPONENT_LIB} PRIVATE -O3)
# The same amounts of motion per scene as the sender (StackChan) and the signage pack use.
target_compile_definitions(${COMPONENT_LIB} PUBLIC SVG_ANIM_MAX_NODES=64u SVG_ANIM_MAX_TRACKS=96u SVG_RENDER_MAX_PATH_NODES=64u
    # Colour tables of gradients that stay ready, 3 KB each per core.
    SVG_RENDER_GRAD_LUTS=16u
    # Room for a mask or a see-through group of one piece of the screen (p4_svg_draw.c), so that it is drawn in one go.
    SVG_RENDER_POOL_BYTES=196608u)
# tools/idf.ps1 -Emulator: blur and group opacity in C, for an emulator that lacks two of their instructions.
if(SIGNAGE_EMULATOR)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SVG_FX_PLAIN)
endif()
