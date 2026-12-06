#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name.
 *
 * Shape, not behaviour: the field names and the anonymous tx_buffer/tx_data
 * union are the ones the ST7796S driver initialises, so the driver source
 * compiles unmodified against this header. test_gfx.cpp implements the four
 * functions below and records what crossed the "bus".
 */
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct spi_device_s *spi_device_handle_t;
typedef int spi_host_device_t;

#define SPI1_HOST       0
#define SPI2_HOST       1
#define SPI3_HOST       2

#define SPI_DMA_DISABLED 0
#define SPI_DMA_CH_AUTO  3

#define SPI_TRANS_USE_TXDATA  (1 << 0)
#define SPI_TRANS_USE_RXDATA  (1 << 1)

typedef struct {
    int      mosi_io_num;
    int      miso_io_num;
    int      sclk_io_num;
    int      quadwp_io_num;
    int      quadhd_io_num;
    int      data4_io_num;
    int      data5_io_num;
    int      data6_io_num;
    int      data7_io_num;
    int      max_transfer_sz;
    uint32_t flags;
    int      intr_flags;
} spi_bus_config_t;

struct spi_transaction_t;

typedef void (*transaction_cb_t)(struct spi_transaction_t *trans);

typedef struct {
    int                 command_bits;
    int                 address_bits;
    int                 dummy_bits;
    int                 mode;
    int                 duty_cycle_pos;
    int                 cs_ena_pretrans;
    int                 cs_ena_posttrans;
    int                 clock_speed_hz;
    int                 input_delay_ns;
    int                 spics_io_num;
    uint32_t            flags;
    int                 queue_size;
    transaction_cb_t    pre_cb;
    transaction_cb_t    post_cb;
} spi_device_interface_config_t;

typedef struct spi_transaction_t {
    uint32_t    flags;
    uint16_t    cmd;
    uint64_t    addr;
    size_t      length;    /* bits */
    size_t      rxlength;  /* bits */
    void       *user;
    union {
        const void *tx_buffer;
        uint8_t     tx_data[4];
    };
    union {
        void    *rx_buffer;
        uint8_t  rx_data[4];
    };
} spi_transaction_t;

esp_err_t spi_bus_initialize(spi_host_device_t host_id,
                             const spi_bus_config_t *bus_config,
                             int dma_chan);
esp_err_t spi_bus_add_device(spi_host_device_t host_id,
                             const spi_device_interface_config_t *dev_config,
                             spi_device_handle_t *handle);
esp_err_t spi_bus_remove_device(spi_device_handle_t handle);
esp_err_t spi_device_polling_transmit(spi_device_handle_t handle,
                                      spi_transaction_t *trans_desc);

#ifdef __cplusplus
}
#endif
