// かな漢字変換の辞書を引く。ESP-IDF に依存しないので、PC で試せる（test/host/dict_test.cpp）。
// 辞書は skk_core の形で、Flash をそのまま読む。動的メモリは使わない
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DictWord {
    const char *text;   // sel 番目の候補。終わりの 0 はない。sel >= n なら nullptr
    int bytes, n;       // n は候補の数
} DictWord;

// base は 8 バイトに揃える。壊れている・別の形・まだ書いていない辞書なら false（そのあと dict_find は候補なし）
bool dict_open(const uint8_t *base, size_t len);
// A missing, corrupt or smaller image leaves the current dictionary in use.
bool dict_open_larger(const uint8_t *base, size_t len);
// pre の先頭から stem バイトが引く読みで、うしろは送りがな（なければ stem == 全体の長さ）。
// drawable が false を返す候補（画面の字にないもの）は飛ばす
DictWord dict_find(const char *pre, int stem, int sel, bool (*drawable)(const char *s, int bytes));
int dict_find_page(const char *pre, int stem, int start, DictWord *entries, int capacity, const char *exclude,
                   bool (*drawable)(const char *s, int bytes));

#ifdef __cplusplus
}
#endif
