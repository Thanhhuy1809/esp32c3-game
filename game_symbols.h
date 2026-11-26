#ifndef GAME_SYMBOLS_H
#define GAME_SYMBOLS_H

#include <stdint.h>
#include "CLCD_I2C.h"

/* Custom CGRAM character slots (0..7) on HD44780 LCD */
typedef enum {
    SYM_SQUARE   = 0, /* Vuong */
    SYM_TRIANGLE = 1, /* Tam giac */
    SYM_X        = 2, /* Ky tu X */
    SYM_BLACK    = 3, /* O boi den che ky tu */
    SYM_ARROW    = 4, /* Mui ten chon (►) */
    SYM_COUNT    = 3  /* 3 playable symbols: Square, Triangle, X */
} GameSymbol_t;

/* 5x8 bitmaps matching the pixel layout in T2.xlsx */
extern const uint8_t CHAR_SQUARE[8];
extern const uint8_t CHAR_TRIANGLE[8];
extern const uint8_t CHAR_X[8];
extern const uint8_t CHAR_BLACK[8];
extern const uint8_t CHAR_ARROW[8];

/**
 * @brief Load all custom game symbols into LCD CGRAM (slots 0..4).
 */
void GameSymbols_Init(CLCD_I2C_Name *lcd);

/**
 * @brief Draw a game symbol at (col, row) on the LCD.
 */
void GameSymbols_Draw(CLCD_I2C_Name *lcd, uint8_t col, uint8_t row, GameSymbol_t sym);

/**
 * @brief Return human-readable symbol name for serial debug output.
 */
const char* GameSymbols_GetName(GameSymbol_t sym);

#endif /* GAME_SYMBOLS_H */
