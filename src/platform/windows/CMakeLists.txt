# The program's icon, version and manifest; the libretro core is a DLL the
# frontend loads, with none of them
if (NOT OPT_LIBRETRO)
  configure_file(winres.rc.in winres.rc @ONLY)

  target_sources(dosbox PRIVATE
      ${CMAKE_CURRENT_BINARY_DIR}/winres.rc
      dosbox.manifest
  )
endif()

if (OPT_TESTS)
    target_sources(dosbox_tests PRIVATE dosbox.manifest)
endif()