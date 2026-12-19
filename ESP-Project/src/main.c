#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_rom_sys.h"
#include "esp_heap_caps.h"
#include "esp_camera.h"
#include "usb_device_uvc.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#define CAM_PIN_PWDN    -1
#define CAM_PIN_RESET   -1
#define CAM_PIN_XCLK    15
#define CAM_PIN_SIOD    4
#define CAM_PIN_SIOC    5

#define CAM_PIN_D7      16
#define CAM_PIN_D6      17
#define CAM_PIN_D5      18
#define CAM_PIN_D4      12
#define CAM_PIN_D3      10
#define CAM_PIN_D2      8
#define CAM_PIN_D1      9
#define CAM_PIN_D0      11
#define CAM_PIN_VSYNC   6
#define CAM_PIN_HREF    7
#define CAM_PIN_PCLK    13

#define UVC_BUFFER_SIZE (2U * 1024U * 1024U)
#define DHT11_PIN       14
#define ANALOG_CHANNEL  ADC_CHANNEL_0
#define ANALOG_THRESHOLD 2000
#define SERIAL_UART UART_NUM_0

static const uint8_t CENTER_MAC[] = {0x30, 0xED, 0xA0, 0x18, 0x99, 0xB0};
static const uint8_t LEFT_MAC[] = {0x30, 0xED, 0xA0, 0x1A, 0x62, 0x74};
static const uint8_t RIGHT_MAC[] = {0xE0, 0x98, 0x06, 0x86, 0xA5, 0xB9};


typedef struct {
    camera_fb_t *camera_fb;
    uvc_fb_t uvc_fb;
    size_t width;
    size_t height;
} camera_uvc_context_t;

static camera_uvc_context_t s_camera_uvc_context;
static rmt_channel_handle_t s_dht11_rmt_channel;
static rmt_symbol_word_t s_dht11_rmt_symbols[48];
static volatile size_t s_dht11_rmt_symbol_count;
static TaskHandle_t s_dht11_waiting_task;

static framesize_t get_camera_framesize(int width, int height)
{
    if (width == 1280 && height == 1024) {
        return FRAMESIZE_SXGA;
    }
    if (width == 1280 && height == 720) {
        return FRAMESIZE_HD;
    }
    if (width == 640 && height == 480) {
        return FRAMESIZE_VGA;
    }
    if (width == 480 && height == 320) {
        return FRAMESIZE_HVGA;
    }
    if (width == 320 && height == 240) {
        return FRAMESIZE_QVGA;
    }
    return FRAMESIZE_INVALID;
}

static esp_err_t uvc_start_cb(uvc_format_t format, int width, int height, int rate, void *cb_ctx)
{
    (void)rate;

    if (format != UVC_FORMAT_JPEG) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    framesize_t frame_size = get_camera_framesize(width, height);
    sensor_t *sensor = esp_camera_sensor_get();
    if (frame_size == FRAMESIZE_INVALID || sensor == NULL || sensor->set_framesize == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (sensor->set_framesize(sensor, frame_size) != 0) {
        return ESP_FAIL;
    }

    camera_uvc_context_t *context = cb_ctx;
    context->width = width;
    context->height = height;
    return ESP_OK;
}

static uvc_fb_t *uvc_fb_get_cb(void *cb_ctx)
{
    camera_uvc_context_t *context = cb_ctx;
    if (context->camera_fb != NULL) {
        return NULL;
    }

    context->camera_fb = esp_camera_fb_get();
    if (context->camera_fb == NULL) {
        return NULL;
    }

    context->uvc_fb.buf = context->camera_fb->buf;
    context->uvc_fb.len = context->camera_fb->len;
    context->uvc_fb.width = context->width;
    context->uvc_fb.height = context->height;
    context->uvc_fb.format = UVC_FORMAT_JPEG;
    context->uvc_fb.timestamp = context->camera_fb->timestamp;

    return &context->uvc_fb;
}

static void uvc_fb_return_cb(uvc_fb_t *fb, void *cb_ctx)
{
    camera_uvc_context_t *context = cb_ctx;
    if (fb != &context->uvc_fb || context->camera_fb == NULL) {
        return;
    }

    esp_camera_fb_return(context->camera_fb);
    context->camera_fb = NULL;
}

static void uvc_stop_cb(void *cb_ctx)
{
    camera_uvc_context_t *context = cb_ctx;
    if (context->camera_fb != NULL) {
        esp_camera_fb_return(context->camera_fb);
        context->camera_fb = NULL;
    }
}

static esp_err_t init_camera(void)
{
    camera_config_t config = {
        .pin_pwdn = CAM_PIN_PWDN,
        .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_sccb_scl = CAM_PIN_SIOC,

        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,

        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,

        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_SXGA,
        .jpeg_quality = 12,           // Daha yuksek goruntu kalitesi
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        return err;
    }

    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor == NULL ||
        sensor->set_vflip == NULL ||
        sensor->set_hmirror == NULL ||
        sensor->set_vflip(sensor, 1) != 0 ||
        sensor->set_hmirror(sensor, 1) != 0) {
        esp_camera_deinit();
        return ESP_FAIL;
    }

    return ESP_OK;
}

static bool dht11_rmt_receive_done(rmt_channel_handle_t channel,
                                   const rmt_rx_done_event_data_t *event_data,
                                   void *user_data)
{
    (void)channel;
    (void)user_data;
    s_dht11_rmt_symbol_count = event_data->num_symbols;
    BaseType_t higher_priority_task_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_dht11_waiting_task, &higher_priority_task_woken);
    return higher_priority_task_woken == pdTRUE;
}

static esp_err_t init_dht11_rmt(void)
{
    rmt_rx_channel_config_t channel_config = {
        .gpio_num = DHT11_PIN,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,
        .mem_block_symbols = 48,
        .flags.with_dma = false,
    };
    esp_err_t err = rmt_new_rx_channel(&channel_config, &s_dht11_rmt_channel);
    if (err != ESP_OK) {
        return err;
    }

    rmt_rx_event_callbacks_t callbacks = {
        .on_recv_done = dht11_rmt_receive_done,
    };
    err = rmt_rx_register_event_callbacks(s_dht11_rmt_channel, &callbacks, NULL);
    if (err != ESP_OK) {
        return err;
    }
    return rmt_enable(s_dht11_rmt_channel);
}

static esp_err_t dht11_read_temperature(int *temperature)
{
    uint8_t data[5] = {0};
    uint32_t durations[96];
    uint8_t levels[96];
    size_t phase_count = 0;
    rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 1000,
        .signal_range_max_ns = 120000,
    };

    gpio_set_level(DHT11_PIN, 0);
    esp_rom_delay_us(18000);

    ulTaskNotifyTake(pdTRUE, 0);
    s_dht11_rmt_symbol_count = 0;
    s_dht11_waiting_task = xTaskGetCurrentTaskHandle();
    esp_err_t err = rmt_receive(s_dht11_rmt_channel, s_dht11_rmt_symbols,
                                sizeof(s_dht11_rmt_symbols), &receive_config);
    if (err != ESP_OK) {
        return err;
    }

    gpio_set_level(DHT11_PIN, 1);
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(40)) == 0) {
        return ESP_ERR_TIMEOUT;
    }

    for (size_t i = 0; i < s_dht11_rmt_symbol_count && phase_count + 1 < 96; i++) {
        const rmt_symbol_word_t symbol = s_dht11_rmt_symbols[i];
        if (symbol.duration0 != 0) {
            durations[phase_count] = symbol.duration0;
            levels[phase_count++] = symbol.level0;
        }
        if (symbol.duration1 != 0 && phase_count < 96) {
            durations[phase_count] = symbol.duration1;
            levels[phase_count++] = symbol.level1;
        }
    }

    for (size_t start = 0; start + 81 < phase_count; start++) {
        if (levels[start] != 0 || durations[start] < 60 || durations[start] > 110 ||
            levels[start + 1] != 1 || durations[start + 1] < 60 || durations[start + 1] > 110) {
            continue;
        }

        size_t bit_phase = start + 2;
        bool valid_frame = true;
        for (int bit_index = 0; bit_index < 40; bit_index++) {
            size_t low_phase = bit_phase + (size_t)bit_index * 2;
            size_t high_phase = low_phase + 1;
            if (levels[low_phase] != 0 || durations[low_phase] < 35 || durations[low_phase] > 75 ||
                levels[high_phase] != 1 || durations[high_phase] < 10 || durations[high_phase] > 100) {
                valid_frame = false;
                break;
            }
            data[bit_index / 8] <<= 1;
            if (durations[high_phase] > 45) {
                data[bit_index / 8] |= 1;
            }
        }

        if (valid_frame &&
            (uint8_t)(data[0] + data[1] + data[2] + data[3]) == data[4]) {
            *temperature = data[2];
            return ESP_OK;
        }
        memset(data, 0, sizeof(data));
    }

    return ESP_FAIL;
}

static esp_err_t espnow_add_peer(const uint8_t *mac)
{
    esp_now_peer_info_t peer = {
        .channel = 0,
        .ifidx = WIFI_IF_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);

    if (esp_now_is_peer_exist(mac)) {
        return ESP_OK;
    }
    return esp_now_add_peer(&peer);
}

static esp_err_t espnow_send(const uint8_t *mac, const char *command)
{
    esp_err_t err = espnow_add_peer(mac);
    if (err != ESP_OK) {
        return err;
    }
    return esp_now_send(mac, (const uint8_t *)command, strlen(command));
}

static void process_serial_command(char *line)
{
    while (*line == ' ' || *line == '\r' || *line == '\n') {
        line++;
    }

    char *end = line + strlen(line);
    while (end > line && (end[-1] == ' ' || end[-1] == '\r' || end[-1] == '\n')) {
        *--end = '\0';
    }

    const uint8_t *target_mac = NULL;
    const char *command = NULL;

    if (strcmp(line, "LEFT,1") == 0) {
        target_mac = LEFT_MAC;
        command = "PUMP";
    } else if (strcmp(line, "LEFT,0") == 0) {
        target_mac = LEFT_MAC;
        command = "STOP";
    } else if (strcmp(line, "CENTER,1") == 0) {
        target_mac = CENTER_MAC;
        command = "PUMP";
    } else if (strcmp(line, "CENTER,0") == 0) {
        target_mac = CENTER_MAC;
        command = "STOP";
    } else if (strcmp(line, "RIGHT,1") == 0) {
        target_mac = RIGHT_MAC;
        command = "PUMP";
    } else if (strcmp(line, "RIGHT,0") == 0) {
        target_mac = RIGHT_MAC;
        command = "STOP";
    }

    if (target_mac != NULL) {
        espnow_send(target_mac, command);
    }
}

static void serial_command_task(void *arg)
{
    (void)arg;
    uint8_t buffer[128];
    char line[64];
    size_t line_length = 0;

    while (true) {
        int length = uart_read_bytes(SERIAL_UART, buffer, sizeof(buffer), pdMS_TO_TICKS(100));
        for (int i = 0; i < length; i++) {
            char c = (char)buffer[i];
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                line[line_length] = '\0';
                if (line_length > 0) {
                    process_serial_command(line);
                }
                line_length = 0;
            } else if (line_length < sizeof(line) - 1) {
                line[line_length++] = c;
            } else {
                line_length = 0;
            }
        }
    }
}

static esp_err_t init_espnow(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wifi_config);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }
    err = esp_now_init();
    if (err != ESP_OK) {
        return err;
    }

    err = espnow_add_peer(CENTER_MAC);
    if (err != ESP_OK) {
        return err;
    }
    err = espnow_add_peer(LEFT_MAC);
    if (err != ESP_OK) {
        return err;
    }
    return espnow_add_peer(RIGHT_MAC);
}

static esp_err_t init_serial_uart(void)
{
    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_driver_install(SERIAL_UART, 1024, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_param_config(SERIAL_UART, &uart_config);
    if (err != ESP_OK) {
        return err;
    }
    return uart_set_pin(SERIAL_UART, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE,
                        UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
}

void app_main(void)
{
    if (init_espnow() != ESP_OK) {
        return;
    }
    if (init_serial_uart() != ESP_OK) {
        return;
    }

    xTaskCreate(serial_command_task, "serial_command", 4096, NULL, 5, NULL);

    gpio_reset_pin(DHT11_PIN);
    gpio_set_direction(DHT11_PIN, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_pull_mode(DHT11_PIN, GPIO_PULLUP_ONLY);
    gpio_set_level(DHT11_PIN, 1);
    if (init_dht11_rmt() != ESP_OK) {
        return;
    }

    adc_oneshot_unit_handle_t adc_handle = NULL;
    adc_oneshot_unit_init_cfg_t adc_init_config = {
        .unit_id = ADC_UNIT_1,
        .clk_src = 0,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    if (adc_oneshot_new_unit(&adc_init_config, &adc_handle) != ESP_OK) {
        return;
    }

    adc_oneshot_chan_cfg_t adc_channel_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_oneshot_config_channel(adc_handle, ANALOG_CHANNEL, &adc_channel_config) != ESP_OK) {
        return;
    }

    uint8_t *uvc_buffer = heap_caps_malloc(UVC_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (uvc_buffer == NULL) {
        return;
    }

    if (init_camera() != ESP_OK) {
        heap_caps_free(uvc_buffer);
        return;
    }

    uvc_device_config_t uvc_cfg = {
        .uvc_buffer = uvc_buffer,
        .uvc_buffer_size = UVC_BUFFER_SIZE,
        .start_cb = uvc_start_cb,
        .fb_get_cb = uvc_fb_get_cb,
        .fb_return_cb = uvc_fb_return_cb,
        .stop_cb = uvc_stop_cb,
        .cb_ctx = &s_camera_uvc_context,
    };

    ESP_ERROR_CHECK(uvc_device_config(0, &uvc_cfg));
    ESP_ERROR_CHECK(uvc_device_init());
    vTaskDelay(pdMS_TO_TICKS(1500));

    while (true) {
        int temperature = -1;
        dht11_read_temperature(&temperature);

        int analog_value = 0;
        adc_oneshot_read(adc_handle, ANALOG_CHANNEL, &analog_value);
        int analog_state = analog_value > ANALOG_THRESHOLD ? 1 : 0;

        printf("%d,%d\n", temperature, analog_state);
        fflush(stdout);

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}