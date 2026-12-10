// #include <stdio.h>
// #include "esp_err.h"
// #include "adc.h"

// #define NUM_SAMPLES 1000

// // Declare buffers and handle globally or pass via context

// // Update pattern configuration for GPIO 2 (ADC1 Channel 1)
// adc_digi_pattern_config_t adc_pattern[1] = {
//     {
//         .unit = ADC_UNIT_1,
//         .channel = ADC_CHANNEL_1, // GPIO 2 on ESP32-S3
//         .bit_width = ADC_BITWIDTH_12,
//         .atten = ADC_ATTEN_DB_12,
//     }};

// // 2. Combined initialization function
// void init_adc_combined_freerun(void)
// {
//     // Initialize the continuous driver handle
//     adc_continuous_handle_cfg_t adc_config = {
//         .max_store_buf_size = 4096,
//         .conv_frame_size = NUM_SAMPLES,
//     };
//     ESP_ERROR_CHECK(adc_continuous_new_handle(&adc_config, &adc_handle));

//     // Configure the digital controller with the pattern table
//     adc_continuous_config_t dig_cfg = {
//         .pattern_num = 1,
//         .adc_pattern = adc_pattern,
//         .sample_freq_hz = 20000,
//         .conv_mode = ADC_CONV_SINGLE_UNIT_1,
//         .format = ADC_DIGI_OUTPUT_FORMAT_TYPE1,
//     };

//     ESP_ERROR_CHECK(adc_continuous_config(adc_handle, &dig_cfg));
//     ESP_ERROR_CHECK(adc_continuous_start(adc_handle));
// }

// // 3. Read function utilizing the global handle
// void read_adc_dma(void)
// {
//     esp_err_t ret = adc_continuous_read(adc_handle, master_buffer, NUM_SAMPLES, &ret_num, 1000);
//     if (ret == ESP_OK)
//     {
//         // Parse your raw buffer here using adc_digi_output_data_t
//         for (int i = 0; i < ret_num; i += SOC_ADC_DIGI_RESULT_BYTES)
//         {
//             adc_digi_output_data_t *p = (void *)&master_buffer[i];
//             raw_data = p->type2.data;
//             // printf("Raw ADC Value: %lu\n", raw_data);
//             // Use raw_data for your current calculations
//         }
//     }
// }


// Compost controller
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_adc/adc_continuous.h"

#define TAG "ADC_DMA_PINGPONG"

// Configuration constants matching your parameters
#define NUM_SAMPLES 1000
#define MASTER_BUFFER_SIZE (NUM_SAMPLES * 2) // 2000 elements total (uint16_t)
#define ADC_SAMPLE_FREQ_HZ 50000             // 50 ksps sampling rate
#define ADC_ATTEN ADC_ATTEN_DB_12            // Full-scale voltage range (~0-3.3V)

// Telemetry GPIO mappings for ESP32-S3 (adjust to your hardware pins)
#define TELEMETRY_INPUT_GENERAL 1  // e.g., GPIO 1 -> ADC1_CHANNEL_0
#define TELEMETRY_INPUT_SPECIFIC 4 // e.g., GPIO 4 -> ADC1_CHANNEL_3

// Global buffers and tracking variables (matching your structure)
extern uint16_t master_buffer1[MASTER_BUFFER_SIZE];
extern uint16_t master_buffer2[MASTER_BUFFER_SIZE];
extern int current_buffer;
extern volatile bool master_buffer_ready;
extern volatile uint16_t *completed_raw_buffer;

static adc_continuous_handle_t adc_handle = NULL;
static TaskHandle_t adc_task_handle = NULL;

/**
 * @brief FreeRTOS task or callback handler equivalent to master_dma_handler
 */
static bool s_adc_conv_done_cb(adc_continuous_handle_t handle, const adc_continuous_evt_data_t *edata, void *user_data)
{
    BaseType_t high_task_wakeup = pdFALSE;

    // Notify the processing task that a conversion frame chunk is ready
    vTaskNotifyGiveFromISR(adc_task_handle, &high_task_wakeup);

    return high_task_wakeup == pdTRUE;
}

/**
 * @brief Initialize the ADC in continuous DMA mode
 */
void init_adc_combined_freerun(void)
{
    // 1. Initialize continuous ADC handle configuration
    // conv_frame_size is specified in bytes. Each sample is 2 bytes (uint16_t).
    adc_continuous_handle_cfg_t adc_config = {
        .max_store_buf_size = MASTER_BUFFER_SIZE * sizeof(uint16_t) * 2,
        .conv_frame_size = MASTER_BUFFER_SIZE * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&adc_config, &adc_handle));

    // 2. Configure scanning mode and pattern (Equivalent to Pico round-robin)
    adc_continuous_config_t dig_cfg = {
        .sample_freq_hz = ADC_SAMPLE_FREQ_HZ,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,    // Using ADC1
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE1, // Standard 12-bit output format
    };

    // Map your telemetry inputs to specific ADC1 channels
    adc_digi_pattern_config_t adc_pattern[2] = {
        {
            .unit = ADC_UNIT_1,
            .channel = ADC_CHANNEL_0, // Corresponds to TELEMETRY_INPUT_GENERAL (GPIO 1)
            .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
            .atten = ADC_ATTEN,
        },
        {
            .unit = ADC_UNIT_1,
            .channel = ADC_CHANNEL_3, // Corresponds to TELEMETRY_INPUT_SPECIFIC (GPIO 4)
            .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
            .atten = ADC_ATTEN,
        }};

    dig_cfg.pattern_num = 2;
    dig_cfg.adc_pattern = adc_pattern;

    ESP_ERROR_CHECK(adc_continuous_config(adc_handle, &dig_cfg));
    ESP_LOGI(TAG, "ESP32-S3 Continuous ADC configured successfully.");
}

/**
 * @brief Background worker task to handle ping-pong buffer filling (replaces direct DMA IRQ handler)
 */
static void adc_reading_task(void *pvParameters)
{
    uint32_t ret_num = 0;
    // Temporary buffer to read from the ESP-IDF driver ring buffer
    size_t target_bytes = MASTER_BUFFER_SIZE * sizeof(uint16_t);
    uint8_t *active_dest = (uint8_t *)master_buffer1;

    while (1)
    {
        // Wait for notification from the ADC conversion complete callback
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // Read data from the underlying GDMA continuous buffer into our ping-pong buffers
        esp_err_t err = adc_continuous_read(adc_handle, active_dest, target_bytes, &ret_num, 0);

        if (err == ESP_OK)
        {
            // Implement Ping-Pong buffer switching logic
            if (current_buffer == 1)
            {
                completed_raw_buffer = master_buffer1;
                active_dest = (uint8_t *)master_buffer2;
                current_buffer = 2;
            }
            else
            {
                completed_raw_buffer = master_buffer2;
                active_dest = (uint8_t *)master_buffer1;
                current_buffer = 1;
            }

            master_buffer_ready = true;

            // TODO: Trigger your telemetry processing or logging pipeline here
        }
    }
}

/**
 * @brief Start synchronized ADC sampling and register events
 */
void start_synchronized_adc_dma(void)
{
    // Reset tracking variables
    current_buffer = 1;
    completed_raw_buffer = NULL;
    master_buffer_ready = false;

    // 1. Create the worker task that mimics the DMA handler flow
    xTaskCreate(adc_reading_task, "adc_reading_task", 4096, NULL, 5, &adc_task_handle);

    // 2. Register event callbacks for the continuous ADC driver
    adc_continuous_evt_cbs_t cbs = {
        .on_conv_done = s_adc_conv_done_cb,
        .on_pool_ovf = NULL, // Handle overflow if needed
    };
    ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(adc_handle, &cbs, NULL));

    // 3. Start the continuous ADC driver (activates underlying GDMA)
    ESP_ERROR_CHECK(adc_continuous_start(adc_handle));
    ESP_LOGI(TAG, "Synchronized ESP32-S3 ADC DMA started.");
}