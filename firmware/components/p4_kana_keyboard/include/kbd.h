#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SC_KB_TEXT_MAX 128
#define SC_KB_PRE_MAX 16
#define SC_KB_CELLS 16
#define SC_KB_CAND_BYTES 256

typedef enum { SC_DC, SC_DL, SC_DU, SC_DR, SC_DD } sc_dir_t;            // 中央・左・上・右・下（dirIndex の順）
typedef enum { SC_KEY_CHARS, SC_KEY_BS, SC_KEY_SPACE, SC_KEY_ENTER, SC_KEY_MARK, SC_KEY_MODE } sc_key_kind_t;
typedef enum { SC_MKANA, SC_MALPHA, SC_MDIGIT } sc_layer_t;
typedef enum { SC_GROWING, SC_ARMED } sc_hold_phase_t;
typedef enum { SC_PNONE, SC_PKEY, SC_PHOLD } sc_press_kind_t;
typedef struct {
    sc_press_kind_t kind;
    int32_t cell;
    sc_dir_t dir;                  // PKey
    sc_hold_phase_t phase;         // PHold
    int32_t anchor, base;          // PHold
} sc_press_t;
// 打った字は UTF-8 のバイト列で持つ（決めた文字列をそのまま NVS やエージェントに渡せる）。
// 長さ・カーソルは「何字」で数える（仕様の List[str] と同じ）。バイト数は 1 字 4 バイトまでで足りる大きさ
typedef struct {
    sc_layer_t mode;
    char text[SC_KB_TEXT_MAX * 4 + 1]; int32_t text_len, text_bytes, cur;
    char pre[SC_KB_PRE_MAX * 4 + 1]; int32_t pre_len, pre_bytes, okuri; bool conv;
    // 変換中に見えている候補（変換中でなければ空）、その番号（0 から）、候補の数（最後の 1 つは読みのまま）
    char cand[SC_KB_CAND_BYTES]; int32_t sel, cand_n;
    sc_press_t press;
} sc_kb_t;

void sc_kb_start(sc_kb_t *kb, sc_layer_t m);
const char *sc_kb_char_at(sc_layer_t m, int32_t group, sc_dir_t d);   // "" はその向きに字がない
bool sc_kb_reading(const sc_kb_t *kb);
void sc_kb_down(sc_kb_t *kb, int32_t cell);
bool sc_kb_can_move(const sc_kb_t *kb);
void sc_kb_move(sc_kb_t *kb, sc_dir_t d);
bool sc_kb_can_hold(const sc_kb_t *kb);
void sc_kb_hold(sc_kb_t *kb);
bool sc_kb_can_slide(const sc_kb_t *kb);
void sc_kb_slide(sc_kb_t *kb, int32_t n);
void sc_kb_up(sc_kb_t *kb);
bool sc_kb_backspace(sc_kb_t *kb);

int32_t sc_kb_stem(const sc_kb_t *kb);            // 辞書を引く読みが、pre の先頭から何バイトか（うしろは送りがな）
void sc_kb_offer(sc_kb_t *kb, const char *word, int32_t bytes, int32_t n);

// ---------- キーボードの画面に見えるもの（kbd.qnt の shown / inner / litCell / litInner / selection） ----------
const char *sc_kb_shown(const sc_kb_t *kb, int32_t cell);   // マスに書く字（"" は空白）
const char *sc_kb_inner(const sc_kb_t *kb, sc_dir_t d);      // 押したキーの中の、向き d の側に書く字
const char *sc_kb_hint(const sc_kb_t *kb, int32_t cell, sc_dir_t d);   // 押す前のキーに小さく出す行き先の字
int32_t sc_kb_lit_cell(const sc_kb_t *kb);                   // 光っているマス（なければ -1）
int32_t sc_kb_lit_inner(const sc_kb_t *kb);                  // 光っている、押したキーの中の向き（なければ -1）
void sc_kb_selection(const sc_kb_t *kb, int32_t *from, int32_t *to);   // ⌫ の長押しで選んだ範囲
int32_t sc_kb_utf8_len(char lead);                           // UTF-8 の 1 字のバイト数（先頭のバイトから）

void sc_kb_set_text(sc_kb_t *kb, const char *text);
void sc_kb_commit(sc_kb_t *kb);
bool sc_kb_commit_candidate(sc_kb_t *kb, const char *candidate);
