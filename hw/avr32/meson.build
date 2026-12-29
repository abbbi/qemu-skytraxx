avr32_ss = ss.source_set()
avr32_ss.add(when: 'CONFIG_AT32UC3A_SOC', if_true: files(
  'at32uc3_intc.c',
  'uc3a.c',
  'uc3a_adc.c',
  'uc3a_flashc.c',
  'uc3a_gpio.c',
  'uc3a_pm.c',
  'uc3a_regstub.c',
  'uc3a_spi.c',
  'uc3a_tc.c',
  'uc3a_usart.c',
))
avr32_ss.add(when: 'CONFIG_SKYTRAXX2', if_true: [files('skytraxx2.c', 'ra8806.c', 'skytraxx_baro.c'), zlib, pixman])

hw_arch += {'avr32': avr32_ss}
