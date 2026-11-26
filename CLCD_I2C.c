/******************************************************************************************************************
 * @File:       CLCD I2C Chip PCF8574 (ESP32-C3 ESP-IDF v5.5 i2c_master driver)
 * @Original:   Khue Nguyen (khuenguyencreator.com)
 * @Note:       Uses new ESP-IDF driver/i2c_master.h to avoid legacy/ng I2C driver conflicts.
 ******************************************************************************************************************/
#include <stdio.h>
#include "CLCD_I2C.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

static const char *TAG = "CLCD";

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static uint32_t s_i2c_clk_hz = 100000;

/*-------------------------- Low Level Functions --------------------------*/
static void CLCD_DelayMs(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static esp_err_t CLCD_WriteRawByte(CLCD_I2C_Name* LCD, uint8_t val)
{
    if (LCD->I2C_DEV == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit(LCD->I2C_DEV, &val, 1, 100);
}

static void CLCD_PulseEnable(CLCD_I2C_Name* LCD, uint8_t val)
{
    CLCD_WriteRawByte(LCD, val | LCD_EN);
    esp_rom_delay_us(600);
    CLCD_WriteRawByte(LCD, val & ~LCD_EN);
    esp_rom_delay_us(600);
}

static void CLCD_WriteNibble(CLCD_I2C_Name* LCD, uint8_t nibble, uint8_t mode_bits)
{
    uint8_t val = ((nibble & 0x0F) << 4) | mode_bits | LCD->BACKLIGHT;
    CLCD_PulseEnable(LCD, val);
}

static void CLCD_WriteI2C(CLCD_I2C_Name* LCD, uint8_t Data, uint8_t Mode)
{
    uint8_t mode_bits = (Mode == CLCD_DATA) ? LCD_RS : 0x00;
    CLCD_WriteNibble(LCD, (Data >> 4) & 0x0F, mode_bits);
    CLCD_WriteNibble(LCD, Data & 0x0F, mode_bits);
    esp_rom_delay_us(80);
}

/*-------------------------- High Level Functions --------------------------*/
esp_err_t CLCD_I2C_MasterInit(i2c_port_num_t i2c_port, int sda_gpio, int scl_gpio, uint32_t clk_hz)
{
    s_i2c_clk_hz = clk_hz;
    i2c_master_bus_config_t bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = i2c_port,
        .sda_io_num = sda_gpio,
        .scl_io_num = scl_gpio,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    ESP_LOGI(TAG, "I2C master bus init: %s (SDA=%d, SCL=%d, freq=%luHz)",
             esp_err_to_name(ret), sda_gpio, scl_gpio, (unsigned long)clk_hz);
    return ret;
}

void CLCD_I2C_Init(CLCD_I2C_Name* LCD, i2c_port_num_t i2c_port, uint8_t Address, uint8_t Colums, uint8_t Rows)
{
    LCD->I2C_PORT = i2c_port;
    LCD->I2C_BUS  = s_i2c_bus;
    LCD->I2C_DEV  = NULL;
    LCD->COLUMS   = Colums;
    LCD->ROWS     = Rows;

    if (Address == 0x00)
    {
        /* Auto-detect PCF8574 address */
        esp_err_t probe27 = i2c_master_probe(s_i2c_bus, 0x27, 100);
        esp_err_t probe3F = i2c_master_probe(s_i2c_bus, 0x3F, 100);
        ESP_LOGI(TAG, "Probe 0x27: %s | Probe 0x3F: %s",
                 esp_err_to_name(probe27), esp_err_to_name(probe3F));

        if (probe27 == ESP_OK)
        {
            LCD->ADDRESS = 0x27;
        }
        else if (probe3F == ESP_OK)
        {
            LCD->ADDRESS = 0x3F;
        }
        else
        {
            /* Full scan 0x20..0x3F */
            uint8_t found = 0;
            for (uint8_t addr = 0x20; addr <= 0x3F; addr++)
            {
                if (i2c_master_probe(s_i2c_bus, addr, 50) == ESP_OK)
                {
                    found = addr;
                    ESP_LOGI(TAG, "Found I2C device at 0x%02X", addr);
                    break;
                }
            }
            LCD->ADDRESS = (found != 0) ? found : 0x27;
            if (found == 0)
            {
                ESP_LOGW(TAG, "NO LCD ACK! Check SDA/SCL wiring and VCC=5V.");
            }
        }
    }
    else if (Address > 0x7F)
    {
        LCD->ADDRESS = Address >> 1;
    }
    else
    {
        LCD->ADDRESS = Address;
    }

    ESP_LOGI(TAG, "Using LCD address: 0x%02X", LCD->ADDRESS);

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = LCD->ADDRESS,
        .scl_speed_hz    = s_i2c_clk_hz,
    };
    esp_err_t add_ret = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &LCD->I2C_DEV);
    ESP_LOGI(TAG, "Add device: %s (handle=%p)", esp_err_to_name(add_ret), LCD->I2C_DEV);
    if (add_ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to add I2C device! Aborting LCD init.");
        return;
    }

    LCD->FUNCTIONSET = LCD_FUNCTIONSET | LCD_4BITMODE | LCD_2LINE | LCD_5x8DOTS;
    LCD->ENTRYMODE   = LCD_ENTRYMODESET | LCD_ENTRYLEFT | LCD_ENTRYSHIFTDECREMENT;
    LCD->DISPLAYCTRL = LCD_DISPLAYCONTROL | LCD_DISPLAYON | LCD_CURSOROFF | LCD_BLINKOFF;
    LCD->CURSORSHIFT = LCD_CURSORSHIFT | LCD_CURSORMOVE | LCD_MOVERIGHT;
    LCD->BACKLIGHT   = LCD_BACKLIGHT;

    /*=========== HD44780 4-bit initialization (per datasheet) ===========*/
    CLCD_DelayMs(100);
    CLCD_WriteRawByte(LCD, LCD->BACKLIGHT);
    CLCD_DelayMs(50);

    CLCD_WriteNibble(LCD, 0x03, 0);
    CLCD_DelayMs(5);

    CLCD_WriteNibble(LCD, 0x03, 0);
    CLCD_DelayMs(2);

    CLCD_WriteNibble(LCD, 0x03, 0);
    CLCD_DelayMs(2);

    CLCD_WriteNibble(LCD, 0x02, 0);
    CLCD_DelayMs(2);

    CLCD_WriteI2C(LCD, LCD->FUNCTIONSET, CLCD_COMMAND);
    CLCD_DelayMs(2);
    CLCD_WriteI2C(LCD, LCD_DISPLAYCONTROL | LCD_DISPLAYOFF, CLCD_COMMAND);
    CLCD_DelayMs(2);
    CLCD_WriteI2C(LCD, LCD_CLEARDISPLAY, CLCD_COMMAND);
    CLCD_DelayMs(5);
    CLCD_WriteI2C(LCD, LCD->ENTRYMODE, CLCD_COMMAND);
    CLCD_DelayMs(2);
    CLCD_WriteI2C(LCD, LCD->DISPLAYCTRL, CLCD_COMMAND);
    CLCD_DelayMs(2);

    ESP_LOGI(TAG, "LCD init complete! (addr=0x%02X, %ux%u)", LCD->ADDRESS, Colums, Rows);
}

void CLCD_I2C_SetCursor(CLCD_I2C_Name* LCD, uint8_t Xpos, uint8_t Ypos)
{
    uint8_t DRAM_ADDRESS = 0x00;

    if (Xpos >= LCD->COLUMS)
    {
        Xpos = LCD->COLUMS - 1;
    }
    if (Ypos >= LCD->ROWS)
    {
        Ypos = LCD->ROWS - 1;
    }

    if (Ypos == 0)
    {
        DRAM_ADDRESS = 0x00 + Xpos;
    }
    else if (Ypos == 1)
    {
        DRAM_ADDRESS = 0x40 + Xpos;
    }
    else if (Ypos == 2)
    {
        DRAM_ADDRESS = 0x14 + Xpos;
    }
    else if (Ypos == 3)
    {
        DRAM_ADDRESS = 0x54 + Xpos;
    }

    CLCD_WriteI2C(LCD, LCD_SETDDRAMADDR | DRAM_ADDRESS, CLCD_COMMAND);
}

void CLCD_I2C_WriteChar(CLCD_I2C_Name* LCD, char character)
{
    CLCD_WriteI2C(LCD, (uint8_t)character, CLCD_DATA);
}

void CLCD_I2C_WriteString(CLCD_I2C_Name* LCD, const char *String)
{
    while (*String)
    {
        CLCD_I2C_WriteChar(LCD, *String++);
    }
}

void CLCD_I2C_Clear(CLCD_I2C_Name* LCD)
{
    CLCD_WriteI2C(LCD, LCD_CLEARDISPLAY, CLCD_COMMAND);
    CLCD_DelayMs(5);
}

void CLCD_I2C_ReturnHome(CLCD_I2C_Name* LCD)
{
    CLCD_WriteI2C(LCD, LCD_RETURNHOME, CLCD_COMMAND);
    CLCD_DelayMs(5);
}

void CLCD_I2C_CursorOn(CLCD_I2C_Name* LCD)
{
    LCD->DISPLAYCTRL |= LCD_CURSORON;
    CLCD_WriteI2C(LCD, LCD->DISPLAYCTRL, CLCD_COMMAND);
}

void CLCD_I2C_CursorOff(CLCD_I2C_Name* LCD)
{
    LCD->DISPLAYCTRL &= ~LCD_CURSORON;
    CLCD_WriteI2C(LCD, LCD->DISPLAYCTRL, CLCD_COMMAND);
}

void CLCD_I2C_BlinkOn(CLCD_I2C_Name* LCD)
{
    LCD->DISPLAYCTRL |= LCD_BLINKON;
    CLCD_WriteI2C(LCD, LCD->DISPLAYCTRL, CLCD_COMMAND);
}

void CLCD_I2C_BlinkOff(CLCD_I2C_Name* LCD)
{
    LCD->DISPLAYCTRL &= ~LCD_BLINKON;
    CLCD_WriteI2C(LCD, LCD->DISPLAYCTRL, CLCD_COMMAND);
}

void CLCD_I2C_CreateChar(CLCD_I2C_Name* LCD, uint8_t location, const uint8_t charmap[])
{
    location &= 0x07; /* CGRAM slots 0-7 */
    CLCD_WriteI2C(LCD, LCD_SETCGRAMADDR | (location << 3), CLCD_COMMAND);
    for (int i = 0; i < 8; i++)
    {
        CLCD_WriteI2C(LCD, charmap[i], CLCD_DATA);
    }
    CLCD_WriteI2C(LCD, LCD_SETDDRAMADDR, CLCD_COMMAND);
}
