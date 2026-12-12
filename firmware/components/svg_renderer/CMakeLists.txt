idf_component_register(SRCS "renderer.c" "renderer_pie.c" "ir_framing.c" INCLUDE_DIRS "include")
# The app builds with -Og; filling 800x480 pixels needs more.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
