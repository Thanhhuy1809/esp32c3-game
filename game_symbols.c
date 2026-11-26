#include "game_symbols.h"

/* 5x8 custom char bitmaps matching T2.xlsx mockup */
const uint8_t CHAR_SQUARE[8] = {
    0x00, /* ..... */
    0x1F, /* ##### */
    0x11, /* #...# */
    0x11, /* #...# */
    0x11, /* #...# */
    0x1F, /* ##### */
    0x00, /* ..... */
    0x00  /* ..... */
};

const uint8_t CHAR_TRIANGLE[8] = {
    0x00, /* ..... */
    0x01, /* ....# */
    0x03, /* ...## */
    0x07, /* ..### */
    0x0F, /* .#### */
    0x1F, /* ##### */
    0x00, /* ..... */
    0x00  /* ..... */
};

const uint8_t CHAR_X[8] = {
    0x00, /* ..... */
    0x11, /* #...# */
    0x0A, /* .#.#. */
    0x04, /* ..#.. */
    0x0A, /* .#.#. */
    0x11, /* #...# */
    0x00, /* ..... */
    0x00  /* ..... */
};

const uint8_t CHAR_BLACK[8] = {
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F, /* ##### */
    0x1F  /* ##### */
};

const uint8_t CHAR_ARROW[8] = {
    0x08, /* .#... */
    0x0C, /* .##.. */
    0x0E, /* .###. */
    0x0F, /* .#### */
    0x0E, /* .###. */
    0x0C, /* .##.. */
    0x08, /* .#... */
    0x00  /* ..... */
};

void GameSymbols_Init(CLCD_I2C_Name *lcd)
{
    CLCD_I2C_CreateChar(lcd, SYM_SQUARE, CHAR_SQUARE);
    CLCD_I2C_CreateChar(lcd, SYM_TRIANGLE, CHAR_TRIANGLE);
    CLCD_I2C_CreateChar(lcd, SYM_X, CHAR_X);
    CLCD_I2C_CreateChar(lcd, SYM_BLACK, CHAR_BLACK);
    CLCD_I2C_CreateChar(lcd, SYM_ARROW, CHAR_ARROW);
}

void GameSymbols_Draw(CLCD_I2C_Name *lcd, uint8_t col, uint8_t row, GameSymbol_t sym)
{
    CLCD_I2C_SetCursor(lcd, col, row);
    CLCD_I2C_WriteChar(lcd, (char)sym);
}

const char* GameSymbols_GetName(GameSymbol_t sym)
{
    switch (sym)
    {
        case SYM_SQUARE:   return "VUONG";
        case SYM_TRIANGLE: return "TAM GIAC";
        case SYM_X:        return "X";
        case SYM_BLACK:    return "BLACK";
        case SYM_ARROW:    return "ARROW";
        default:           return "UNKNOWN";
    }
}
