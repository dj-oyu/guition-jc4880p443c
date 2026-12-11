# StackChan-dazo's OFL-licensed jp_sans.ttf also covers Japanese Agent replies.
idf_component_register(SRCS "kbd.c" "p4_kana_keyboard.c" "p4_ascii_keyboard.c" "p4_text_entry.c"
                            "skk/dict.cpp" "skk/skk_dict.c" "skk/skk_kana.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "skk"
                       REQUIRES mu_render
                       PRIV_REQUIRES esp_partition heap
                       EMBED_FILES "assets/jp_sans.ttf")
