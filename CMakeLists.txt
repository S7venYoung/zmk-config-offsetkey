# SPDX-License-Identifier: MIT

if(CONFIG_EYELASH_DEBOUNCE_ADJUST)
  target_sources(app PRIVATE
    src/debounce/eyelash_debounce.c
    src/behaviors/behavior_debounce_adjust.c
  )
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  # Intercept every kscan driver's debounce update and substitute the runtime
  # value instead of the compile-time one, without patching ZMK itself.
  target_link_options(app PRIVATE "-Wl,--wrap=zmk_debounce_update")
endif()

if(CONFIG_ZMK_KEY_STATS OR CONFIG_ZMK_CUSTOM_SETTINGS OR CONFIG_OFFSETKEY_LINK)
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
endif()

if(CONFIG_ZMK_KEY_STATS)
  target_sources(app PRIVATE src/key_stats.c)
endif()

if(CONFIG_ZMK_CUSTOM_SETTINGS)
  target_sources(app PRIVATE src/display_settings.c)
endif()

if(CONFIG_OFFSETKEY_LINK)
  target_sources(app PRIVATE
    src/link/theme_store.c
    src/link/usage.c
    src/link/phone.c
    src/link/behavior_link.c
  )
endif()
