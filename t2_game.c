/*
 * Final Project T2 - GAME: NHO KY TU (Memory Symbol Game)
 * Target: ESP32-C3 (ESP-IDF + FreeRTOS)
 *
 * FreeRTOS mechanisms used per T2.xlsx specification:
 *  - Custom LCD symbols library: game_symbols.c/.h + CLCD_I2C.c/.h
 *  - GPIO Hardware Interrupts + Task Notification (0x0001, 0x0010, 0x0100)
 *  - Two Queues: xGameSymbolQueue & xUserInputQueue
 *  - Software Timer: xInputTimer (4s for Lv1-4, 7s for Lv5-7, 10s for Lv8-10)
 *  - Mutex: xGameMutex (protects shared game state)
 *  - Binary Semaphore: xLcdSyncSem (synchronizes LCD_task rendering)
 *  - Counting Semaphore: xSymbolCountSem (limits max 10 symbols per round)
 *  - Tasks & Callbacks: LCD_task, GAME_task, Button_callback_function
 */

#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "freertos/event_groups.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_random.h"

#include "CLCD_I2C.h"
#include "game_symbols.h"

/*==================== HARDWARE CONFIGURATION (ESP32-C3) ====================*/
/* I2C LCD 16x2 on ESP32-C3 */
#define LCD_I2C_PORT            I2C_NUM_0
#define LCD_SDA_GPIO            4
#define LCD_SCL_GPIO            5
#define LCD_ADDR                0x00    /* 0x00 = auto-detect 0x27 or 0x3F */

/* 3 Push Buttons (Active-LOW: connect button between GPIO and GND) */
#define BTN_SQUARE_GPIO         GPIO_NUM_0
#define BTN_TRIANGLE_GPIO       GPIO_NUM_1
#define BTN_X_GPIO              GPIO_NUM_3
#define BUZZER_GPIO             GPIO_NUM_10 /* Active buzzer through NPN transistor */

/* Task Notification bit codes required by T2.xlsx */
#define NOTIFY_BTN_SQUARE       0x0001UL
#define NOTIFY_BTN_TRIANGLE     0x0010UL
#define NOTIFY_BTN_X            0x0100UL
#define NOTIFY_ALL_BUTTONS      (NOTIFY_BTN_SQUARE | NOTIFY_BTN_TRIANGLE | NOTIFY_BTN_X)

/* Software debounce interval in milliseconds */
#define DEBOUNCE_MS             180

/* Event Group wakes the buzzer task; the queue preserves every feedback event. */
#define BUZZER_QUEUE_PENDING    (1U << 0)

/* Game parameters */
#define MAX_SYMBOLS_PER_ROUND   10
#define MAX_LEVEL               10
#define SHOW_SEQ_TIME_MS        4000    /* Tang len 4s de kip nhin va ghi nho chuoi */

/*==================== DATA TYPES ====================*/
typedef enum {
    PHASE_SHOW_SEQ = 0,
    PHASE_INPUT,
    PHASE_ROUND_CLEAR,
    PHASE_GAME_OVER,
    PHASE_WIN_GAME
} GamePhase_t;

typedef enum {
    LOSE_NONE = 0,
    LOSE_WRONG_SYMBOL,
    LOSE_TIMEOUT
} LoseReason_t;

typedef enum {
    MSG_USER_SYMBOL = 0,
    MSG_TIMEOUT,
    MSG_RESTART_GAME
} InputMsgType_t;

typedef struct {
    InputMsgType_t type;
    GameSymbol_t   symbol;
} InputMsg_t;

typedef enum {
    BUZZER_FEEDBACK_CORRECT = 0,
    BUZZER_FEEDBACK_WRONG
} BuzzerFeedback_t;

typedef struct {
    GamePhase_t  phase;
    LoseReason_t lose_reason;
    uint8_t      level;
    uint8_t      seq_len;
    uint8_t      user_count;
    uint8_t      time_left;
    GameSymbol_t active_btn;
    GameSymbol_t wrong_got;
    GameSymbol_t wrong_expected;
    GameSymbol_t target_seq[MAX_SYMBOLS_PER_ROUND];
    GameSymbol_t user_seq[MAX_SYMBOLS_PER_ROUND];
} GameState_t;

/*==================== GLOBAL RTOS HANDLES & STATE ====================*/
static CLCD_I2C_Name     g_lcd;
static GameState_t       g_game;

static TaskHandle_t      xLcdTaskHandle    = NULL;
static TaskHandle_t      xGameTaskHandle   = NULL;
static TaskHandle_t      xButtonTaskHandle = NULL;

static QueueHandle_t     xGameSymbolQueue  = NULL;
static QueueHandle_t     xUserInputQueue   = NULL;
static QueueHandle_t     xBuzzerQueue      = NULL;
static EventGroupHandle_t xBuzzerEventGroup = NULL;

static TimerHandle_t     xInputTimer       = NULL;

static SemaphoreHandle_t xGameMutex        = NULL;
static SemaphoreHandle_t xLcdSyncSem       = NULL;
static SemaphoreHandle_t xSymbolCountSem   = NULL;

/*==================== FORWARD DECLARATIONS ====================*/
static void LCD_task(void *pvParameters);
static void GAME_task(void *pvParameters);
static void Button_callback_function(void *pvParameters);
static void BUZZER_task(void *pvParameters);
static void InputTimer_Callback(TimerHandle_t xTimer);
static void button_isr_handler(void *arg);
static void Buzzer_Post(BuzzerFeedback_t feedback);

/*==================== HELPER FUNCTIONS ====================*/
static uint8_t GetTimeLimitForLevel(uint8_t level)
{
    if (level <= 4)
    {
        return 8;   /* Level 1-4: 8s (truoc la 4s, tang len cho de bam suy nghi) */
    }
    else if (level <= 7)
    {
        return 12;  /* Level 5-7: 12s (truoc la 7s) */
    }
    else
    {
        return 16;  /* Level 8-10: 16s (truoc la 10s) */
    }
}

static uint8_t GetSequenceLengthForLevel(uint8_t level)
{
    /* Lv1=2, Lv2=3, ..., Lv9=10, Lv10=10 (capped by Counting Semaphore = 10) */
    uint8_t len = level + 1;
    if (len > MAX_SYMBOLS_PER_ROUND)
    {
        len = MAX_SYMBOLS_PER_ROUND;
    }
    return len;
}

static void ResetSymbolCountingSemaphore(void)
{
    /* Drain any leftover tokens, then fill back to exactly 10 tokens */
    while (xSemaphoreTake(xSymbolCountSem, 0) == pdTRUE)
    {
    }
    for (int i = 0; i < MAX_SYMBOLS_PER_ROUND; i++)
    {
        xSemaphoreGive(xSymbolCountSem);
    }
}

static void TriggerLcdUpdate(void)
{
    xSemaphoreGive(xLcdSyncSem);
}

static void Buzzer_Post(BuzzerFeedback_t feedback)
{
    /* Queue stores each result; Event Group only signals that queue work exists. */
    if (xQueueSend(xBuzzerQueue, &feedback, 0) == pdPASS)
    {
        xEventGroupSetBits(xBuzzerEventGroup, BUZZER_QUEUE_PENDING);
    }
}

/*==================== HARDWARE GPIO ISR ====================*/
static void IRAM_ATTR button_isr_handler(void *arg)
{
    uint32_t notify_code = (uint32_t)(uintptr_t)arg;
    static TickType_t last_tick[3] = {0, 0, 0};
    TickType_t now = xTaskGetTickCountFromISR();

    int idx = 0;
    if (notify_code == NOTIFY_BTN_SQUARE)        idx = 0;
    else if (notify_code == NOTIFY_BTN_TRIANGLE) idx = 1;
    else if (notify_code == NOTIFY_BTN_X)        idx = 2;

    if ((now - last_tick[idx]) >= pdMS_TO_TICKS(DEBOUNCE_MS))
    {
        last_tick[idx] = now;

        BaseType_t xHigherPriorityTaskWoken = pdFALSE;
        xTaskNotifyFromISR(xButtonTaskHandle, notify_code, eSetBits, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

/*==================== SOFTWARE TIMER CALLBACK ====================*/
static void InputTimer_Callback(TimerHandle_t xTimer)
{
    (void)xTimer;
    bool timed_out = false;

    if (xSemaphoreTake(xGameMutex, pdMS_TO_TICKS(50)) == pdTRUE)
    {
        if (g_game.phase == PHASE_INPUT)
        {
            if (g_game.time_left > 0)
            {
                g_game.time_left--;
            }

            if (g_game.time_left == 0)
            {
                g_game.phase = PHASE_GAME_OVER;
                g_game.lose_reason = LOSE_TIMEOUT;
                timed_out = true;
            }
        }
        xSemaphoreGive(xGameMutex);
    }

    TriggerLcdUpdate();

    if (timed_out)
    {
        InputMsg_t msg = { .type = MSG_TIMEOUT, .symbol = SYM_SQUARE };
        xQueueSend(xUserInputQueue, &msg, 0);
        Buzzer_Post(BUZZER_FEEDBACK_WRONG);
    }
}

/* Active buzzer: one short pulse for a correct symbol, two for a mistake/timeout. */
static void BUZZER_task(void *pvParameters)
{
    (void)pvParameters;
    BuzzerFeedback_t feedback;

    for (;;)
    {
        (void)xEventGroupWaitBits(xBuzzerEventGroup, BUZZER_QUEUE_PENDING,
                                  pdTRUE, pdFALSE, portMAX_DELAY);

        while (xQueueReceive(xBuzzerQueue, &feedback, 0) == pdPASS)
        {
            unsigned pulses = (feedback == BUZZER_FEEDBACK_CORRECT) ? 1U : 2U;
            for (unsigned i = 0; i < pulses; ++i)
            {
                gpio_set_level(BUZZER_GPIO, 1);
                vTaskDelay(pdMS_TO_TICKS(100));
                gpio_set_level(BUZZER_GPIO, 0);
                if (i + 1U < pulses) vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
    }
}

/*==================== BUTTON CALLBACK TASK ====================*/
static void Button_callback_function(void *pvParameters)
{
    (void)pvParameters;
    uint32_t ulNotifiedValue = 0;

    for (;;)
    {
        /* Wait for hardware ISR notification bits: 0x0001, 0x0010, 0x0100 */
        if (xTaskNotifyWait(0x00000000, ULONG_MAX, &ulNotifiedValue, portMAX_DELAY) == pdTRUE)
        {
            GameSymbol_t pressed_sym;

            if (ulNotifiedValue & NOTIFY_BTN_SQUARE)
            {
                pressed_sym = SYM_SQUARE;
            }
            else if (ulNotifiedValue & NOTIFY_BTN_TRIANGLE)
            {
                pressed_sym = SYM_TRIANGLE;
            }
            else if (ulNotifiedValue & NOTIFY_BTN_X)
            {
                pressed_sym = SYM_X;
            }
            else
            {
                continue;
            }

            printf("[BTN] Pressed %s (notify=0x%04lX)\n",
                   GameSymbols_GetName(pressed_sym), (unsigned long)ulNotifiedValue);

            GamePhase_t current_phase = PHASE_SHOW_SEQ;
            if (xSemaphoreTake(xGameMutex, pdMS_TO_TICKS(50)) == pdTRUE)
            {
                current_phase = g_game.phase;
                if (current_phase == PHASE_INPUT)
                {
                    g_game.active_btn = pressed_sym;
                }
                xSemaphoreGive(xGameMutex);
            }

            if (current_phase == PHASE_INPUT)
            {
                InputMsg_t msg = { .type = MSG_USER_SYMBOL, .symbol = pressed_sym };
                xQueueSend(xUserInputQueue, &msg, 0);
                TriggerLcdUpdate();
            }
            else if (current_phase == PHASE_GAME_OVER || current_phase == PHASE_WIN_GAME)
            {
                printf("[BTN] Restart requested (notify=0x%04lX)\n",
                       (unsigned long)ulNotifiedValue);

                InputMsg_t msg = { .type = MSG_RESTART_GAME, .symbol = pressed_sym };
                xQueueSend(xUserInputQueue, &msg, 0);
            }
        }
    }
}

/*==================== LCD DISPLAY TASK ====================*/
static void LCD_task(void *pvParameters)
{
    (void)pvParameters;
    GameState_t snap;
    char buf[32];

    for (;;)
    {
        /* Synchronized by Binary Semaphore */
        xSemaphoreTake(xLcdSyncSem, portMAX_DELAY);

        /* Copy shared game state safely under Mutex */
        xSemaphoreTake(xGameMutex, portMAX_DELAY);
        memcpy(&snap, &g_game, sizeof(GameState_t));
        xSemaphoreGive(xGameMutex);

        if (snap.phase == PHASE_SHOW_SEQ || snap.phase == PHASE_INPUT)
        {
            /* --- ROW 0: Sequence (0..9) + spaces (10..11) + LVxx (12..15) --- */
            for (uint8_t col = 0; col < 10; col++)
            {
                if (col < snap.seq_len)
                {
                    if (snap.phase == PHASE_SHOW_SEQ)
                    {
                        GameSymbols_Draw(&g_lcd, col, 0, snap.target_seq[col]);
                    }
                    else
                    {
                        /* PHASE_INPUT: reveal correctly entered chars, black-out remaining */
                        if (col < snap.user_count)
                        {
                            GameSymbols_Draw(&g_lcd, col, 0, snap.user_seq[col]);
                        }
                        else
                        {
                            GameSymbols_Draw(&g_lcd, col, 0, SYM_BLACK);
                        }
                    }
                }
                else
                {
                    CLCD_I2C_SetCursor(&g_lcd, col, 0);
                    CLCD_I2C_WriteChar(&g_lcd, ' ');
                }
            }

            snprintf(buf, sizeof(buf), "  LV%02u", snap.level);
            CLCD_I2C_SetCursor(&g_lcd, 10, 0);
            CLCD_I2C_WriteString(&g_lcd, buf);

            /* --- ROW 1: Selector bar ►[□]  [△]  [X]     [Time] --- */
            CLCD_I2C_SetCursor(&g_lcd, 0, 1);
            CLCD_I2C_WriteString(&g_lcd, "                ");

            uint8_t arrow_col = 0;
            if (snap.active_btn == SYM_SQUARE)        arrow_col = 0;
            else if (snap.active_btn == SYM_TRIANGLE) arrow_col = 3;
            else if (snap.active_btn == SYM_X)        arrow_col = 6;

            GameSymbols_Draw(&g_lcd, arrow_col, 1, SYM_ARROW);
            GameSymbols_Draw(&g_lcd, 1, 1, SYM_SQUARE);
            GameSymbols_Draw(&g_lcd, 4, 1, SYM_TRIANGLE);
            GameSymbols_Draw(&g_lcd, 7, 1, SYM_X);

            if (snap.phase == PHASE_SHOW_SEQ)
            {
                snprintf(buf, sizeof(buf), "--");
            }
            else
            {
                snprintf(buf, sizeof(buf), "%02u", snap.time_left);
            }
            CLCD_I2C_SetCursor(&g_lcd, 14, 1);
            CLCD_I2C_WriteString(&g_lcd, buf);
        }
        else if (snap.phase == PHASE_ROUND_CLEAR)
        {
            CLCD_I2C_SetCursor(&g_lcd, 0, 0);
            CLCD_I2C_WriteString(&g_lcd, "CHUAN ROI!      ");
            snprintf(buf, sizeof(buf), "Len LV%02u...     ", snap.level + 1);
            CLCD_I2C_SetCursor(&g_lcd, 0, 1);
            CLCD_I2C_WriteString(&g_lcd, buf);
        }
        else if (snap.phase == PHASE_GAME_OVER)
        {
            CLCD_I2C_SetCursor(&g_lcd, 0, 0);
            if (snap.lose_reason == LOSE_TIMEOUT)
            {
                CLCD_I2C_WriteString(&g_lcd, "HET GIO! THUA!  ");
            }
            else
            {
                /* Show "SAI! Bam:<got> Can:<exp>" so player sees exact pressed button */
                CLCD_I2C_WriteString(&g_lcd, "SAI! Bam:");
                CLCD_I2C_WriteChar(&g_lcd, (char)snap.wrong_got);
                CLCD_I2C_WriteString(&g_lcd, " Can:");
                CLCD_I2C_WriteChar(&g_lcd, (char)snap.wrong_expected);
            }
            CLCD_I2C_SetCursor(&g_lcd, 0, 1);
            CLCD_I2C_WriteString(&g_lcd, "Bam nut bat ky..");
        }
        else if (snap.phase == PHASE_WIN_GAME)
        {
            CLCD_I2C_SetCursor(&g_lcd, 0, 0);
            CLCD_I2C_WriteString(&g_lcd, "CHIEN THANG!    ");
            CLCD_I2C_SetCursor(&g_lcd, 0, 1);
            CLCD_I2C_WriteString(&g_lcd, "Bam nut choi lai");
        }
    }
}

/*==================== GAME LOGIC TASK ====================*/
static void GAME_task(void *pvParameters)
{
    (void)pvParameters;
    uint8_t current_level = 1;

    for (;;)
    {
        /* 1. Prepare a new round */
        xQueueReset(xGameSymbolQueue);
        xQueueReset(xUserInputQueue);
        ResetSymbolCountingSemaphore();

        uint8_t target_len = GetSequenceLengthForLevel(current_level);
        uint8_t actual_len = 0;

        /* Generate symbols using Counting Semaphore (max 10 per round) */
        xSemaphoreTake(xGameMutex, portMAX_DELAY);
        g_game.phase       = PHASE_SHOW_SEQ;
        g_game.lose_reason = LOSE_NONE;
        g_game.level       = current_level;
        g_game.user_count  = 0;
        g_game.time_left   = GetTimeLimitForLevel(current_level);
        g_game.active_btn  = SYM_SQUARE;

        for (uint8_t i = 0; i < target_len; i++)
        {
            if (xSemaphoreTake(xSymbolCountSem, 0) == pdTRUE)
            {
                GameSymbol_t sym = (GameSymbol_t)(esp_random() % SYM_COUNT);
                g_game.target_seq[actual_len] = sym;
                xQueueSend(xGameSymbolQueue, &sym, 0);
                actual_len++;
            }
            else
            {
                break; /* Counting semaphore limit (10) reached */
            }
        }
        g_game.seq_len = actual_len;
        xSemaphoreGive(xGameMutex);

        printf("\n=== LEVEL %u (Length=%u, Time=%us) ===\nSequence: ",
               current_level, actual_len, GetTimeLimitForLevel(current_level));
        for (uint8_t i = 0; i < actual_len; i++)
        {
            printf("[%s] ", GameSymbols_GetName(g_game.target_seq[i]));
        }
        printf("\n");

        /* 2. Display sequence on LCD for memorization */
        TriggerLcdUpdate();
        vTaskDelay(pdMS_TO_TICKS(SHOW_SEQ_TIME_MS));

        /* 3. Black-out symbols and start countdown timer */
        xQueueReset(xUserInputQueue); /* Discard stray presses during SHOW_SEQ */

        xSemaphoreTake(xGameMutex, portMAX_DELAY);
        g_game.phase = PHASE_INPUT;
        xSemaphoreGive(xGameMutex);

        TriggerLcdUpdate();
        xTimerStart(xInputTimer, 0);

        /* 4. Wait for player inputs via xUserInputQueue and validate against xGameSymbolQueue */
        bool round_passed = true;
        InputMsg_t in_msg;

        for (uint8_t step = 0; step < actual_len; step++)
        {
            if (xQueueReceive(xUserInputQueue, &in_msg, portMAX_DELAY) == pdTRUE)
            {
                if (in_msg.type == MSG_TIMEOUT)
                {
                    round_passed = false;
                    printf("[GAME] TIME OUT!\n");
                    break;
                }
                else if (in_msg.type == MSG_USER_SYMBOL)
                {
                    GameSymbol_t expected_sym;
                    xQueueReceive(xGameSymbolQueue, &expected_sym, 0);

                    if (in_msg.symbol == expected_sym)
                    {
                        Buzzer_Post(BUZZER_FEEDBACK_CORRECT);
                        xSemaphoreTake(xGameMutex, portMAX_DELAY);
                        g_game.user_seq[g_game.user_count] = in_msg.symbol;
                        g_game.user_count++;
                        xSemaphoreGive(xGameMutex);

                        TriggerLcdUpdate();
                        printf("[GAME] Step %u/%u OK (%s)\n",
                               step + 1, actual_len, GameSymbols_GetName(in_msg.symbol));
                    }
                    else
                    {
                        Buzzer_Post(BUZZER_FEEDBACK_WRONG);
                        round_passed = false;
                        xTimerStop(xInputTimer, 0);

                        xSemaphoreTake(xGameMutex, portMAX_DELAY);
                        g_game.phase          = PHASE_GAME_OVER;
                        g_game.lose_reason    = LOSE_WRONG_SYMBOL;
                        g_game.wrong_got      = in_msg.symbol;
                        g_game.wrong_expected = expected_sym;
                        xSemaphoreGive(xGameMutex);

                        TriggerLcdUpdate();
                        printf("[GAME] WRONG! Expected %s, got %s\n",
                               GameSymbols_GetName(expected_sym),
                               GameSymbols_GetName(in_msg.symbol));
                        break;
                    }
                }
            }
        }

        xTimerStop(xInputTimer, 0);

        /* 5. Handle Round Win / Lose */
        if (round_passed)
        {
            if (current_level < MAX_LEVEL)
            {
                xSemaphoreTake(xGameMutex, portMAX_DELAY);
                g_game.phase = PHASE_ROUND_CLEAR;
                xSemaphoreGive(xGameMutex);

                TriggerLcdUpdate();
                printf("[GAME] LEVEL %u PASSED!\n", current_level);
                current_level++;
                vTaskDelay(pdMS_TO_TICKS(1500));
            }
            else
            {
                xSemaphoreTake(xGameMutex, portMAX_DELAY);
                g_game.phase = PHASE_WIN_GAME;
                xSemaphoreGive(xGameMutex);

                TriggerLcdUpdate();
                printf("[GAME] ALL 10 LEVELS CLEARED! Press any button to play again.\n");

                /* Wait for any button press to restart */
                xQueueReset(xUserInputQueue);
                do
                {
                    xQueueReceive(xUserInputQueue, &in_msg, portMAX_DELAY);
                } while (in_msg.type != MSG_RESTART_GAME);

                current_level = 1;
            }
        }
        else
        {
            /* Wait for any button press to restart at Level 1 */
            printf("[GAME] GAME OVER! Press any button to restart...\n");
            vTaskDelay(pdMS_TO_TICKS(200)); /* Let final key bounce settle */
            xQueueReset(xUserInputQueue);
            do
            {
                xQueueReceive(xUserInputQueue, &in_msg, portMAX_DELAY);
            } while (in_msg.type != MSG_RESTART_GAME);

            current_level = 1;
        }
    }
}

/*==================== APPLICATION ENTRY POINT ====================*/
void app_main(void)
{
    printf("=== GAME T2: NHO KY TU (ESP32-C3 + FreeRTOS) ===\n");

    /* 1. Initialize I2C & CLCD 16x2 + Custom Symbols */
    ESP_ERROR_CHECK(CLCD_I2C_MasterInit(LCD_I2C_PORT, LCD_SDA_GPIO, LCD_SCL_GPIO, 100000));
    CLCD_I2C_Init(&g_lcd, LCD_I2C_PORT, LCD_ADDR, 16, 2);
    GameSymbols_Init(&g_lcd);
    CLCD_I2C_Clear(&g_lcd);
    printf("[INIT] CLCD ready at I2C addr 0x%02X (SDA=%d, SCL=%d)\n",
           g_lcd.ADDRESS, LCD_SDA_GPIO, LCD_SCL_GPIO);

    /* 2. Create Mutex, Semaphores, Queues, Software Timer */
    xGameMutex       = xSemaphoreCreateMutex();
    xLcdSyncSem      = xSemaphoreCreateBinary();
    xSymbolCountSem  = xSemaphoreCreateCounting(MAX_SYMBOLS_PER_ROUND, MAX_SYMBOLS_PER_ROUND);

    xBuzzerQueue     = xQueueCreate(20, sizeof(BuzzerFeedback_t));
    xBuzzerEventGroup = xEventGroupCreate();

    xGameSymbolQueue = xQueueCreate(MAX_SYMBOLS_PER_ROUND, sizeof(GameSymbol_t));
    xUserInputQueue  = xQueueCreate(MAX_SYMBOLS_PER_ROUND, sizeof(InputMsg_t));

    xInputTimer      = xTimerCreate("InputTimer", pdMS_TO_TICKS(1000), pdTRUE, NULL, InputTimer_Callback);

    if (xBuzzerQueue == NULL || xBuzzerEventGroup == NULL)
    {
        printf("[ERR] Failed to create buzzer FreeRTOS objects\n");
        return;
    }

    gpio_config_t buzzer_conf = {
        .pin_bit_mask = (1ULL << BUZZER_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE
    };
    ESP_ERROR_CHECK(gpio_config(&buzzer_conf));
    gpio_set_level(BUZZER_GPIO, 0);

    /* 3. Create FreeRTOS Tasks */
    xTaskCreate(LCD_task, "LCD_task", 3072, NULL, 2, &xLcdTaskHandle);
    xTaskCreate(Button_callback_function, "Button_cb", 2048, NULL, 3, &xButtonTaskHandle);
    xTaskCreate(GAME_task, "GAME_task", 3072, NULL, 1, &xGameTaskHandle);
    xTaskCreate(BUZZER_task, "BUZZER_task", 2048, NULL, 2, NULL);

    /* 4. Configure 3 Button GPIOs with Falling-Edge Interrupts */
    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << BTN_SQUARE_GPIO) | (1ULL << BTN_TRIANGLE_GPIO) | (1ULL << BTN_X_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE
    };
    gpio_config(&btn_conf);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(BTN_SQUARE_GPIO,   button_isr_handler, (void *)(uintptr_t)NOTIFY_BTN_SQUARE);
    gpio_isr_handler_add(BTN_TRIANGLE_GPIO, button_isr_handler, (void *)(uintptr_t)NOTIFY_BTN_TRIANGLE);
    gpio_isr_handler_add(BTN_X_GPIO,        button_isr_handler, (void *)(uintptr_t)NOTIFY_BTN_X);

    printf("[INIT] Buttons ready: SQUARE=GPIO%d (0x0001), TRIANGLE=GPIO%d (0x0010), X=GPIO%d (0x0100)\n",
           BTN_SQUARE_GPIO, BTN_TRIANGLE_GPIO, BTN_X_GPIO);
    printf("[INIT] Active buzzer ready on GPIO%d\n", BUZZER_GPIO);
}
