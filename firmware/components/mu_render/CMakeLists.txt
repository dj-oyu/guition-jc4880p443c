idf_component_register(SRCS "src/mu_draw.c" "src/mu_text.c" "src/mu_pie.S" "src/mu_ttf.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES heap log soc
                       EMBED_FILES "assets/hud_sans.ttf" "assets/rss_regular.ttf" "assets/rss_bold.ttf"
                                   "assets/agent_mono.ttf")
