// Pins and fixed parts of the Guition JC1070P470C (ESP32-P4, 7" 1024x600 touch panel, ESP32-C6 Wi-Fi co-processor).
#pragma once

#define BOARD_SCREEN_W 1024
#define BOARD_SCREEN_H 600

// One I2C bus for touch (GT911, 0x5d) and the audio codec (ES8311, 0x18).
#define BOARD_I2C_SDA 7
#define BOARD_I2C_SCL 8

#define BOARD_BACKLIGHT_GPIO 23

// ES8311 codec on I2S1: microphone in (left slot), speaker out through an amplifier.
#define BOARD_I2S_MCLK 13
#define BOARD_I2S_BCLK 12
#define BOARD_I2S_WS   10
#define BOARD_I2S_DOUT 9     // to the codec (speaker)
#define BOARD_I2S_DIN  48    // from the codec (microphone)
#define BOARD_AMP_GPIO 11    // speaker amplifier enable, active high
#define BOARD_CODEC_ADDR 0x18

// Built-in Ethernet: the P4's EMAC in RMII mode with an IP101 PHY.
#define BOARD_ETH_PHY_ADDR 1
#define BOARD_ETH_PHY_RST  51
#define BOARD_ETH_MDC      31
#define BOARD_ETH_MDIO     52
#define BOARD_ETH_REF_CLK  50
#define BOARD_ETH_TX_EN    49
#define BOARD_ETH_TXD0     34
#define BOARD_ETH_TXD1     35
#define BOARD_ETH_CRS_DV   28
#define BOARD_ETH_RXD0     29
#define BOARD_ETH_RXD1     30
