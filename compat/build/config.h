/* SPDX-License-Identifier: GPL-2.0-only */
/* The kernel configuration of the one board built so far: Hauppauge WinTV-soloHD, 2040:8268. */

#define CONFIG_I2C 1
#define CONFIG_I2C_MUX 1
#define CONFIG_DVB_CORE 1
#define CONFIG_DVB_SI2168 1
#define CONFIG_MEDIA_TUNER_SI2157 1
#define CONFIG_VIDEO_EM28XX 1
#define CONFIG_VIDEO_EM28XX_DVB 1
#define CONFIG_DVB_MAX_ADAPTERS 8

/* webcamd's IS_ENABLED() reads this spelling. */
#define CONFIG_I2C_IS_ENABLED 1
#define CONFIG_I2C_MUX_IS_ENABLED 1
#define CONFIG_DVB_CORE_IS_ENABLED 1
#define CONFIG_DVB_SI2168_IS_ENABLED 1
#define CONFIG_MEDIA_TUNER_SI2157_IS_ENABLED 1
#define CONFIG_VIDEO_EM28XX_IS_ENABLED 1
#define CONFIG_VIDEO_EM28XX_DVB_IS_ENABLED 1
