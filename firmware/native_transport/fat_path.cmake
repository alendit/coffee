# Only the IDF FAT path joins use this adapter. MicroPython's own filesystem
# and all other callers keep their original formatter.
idf_component_get_property(coffee_fat_lib fatfs COMPONENT_LIB)
idf_component_get_property(coffee_fat_dir fatfs COMPONENT_DIR)
set_property(SOURCE "${coffee_fat_dir}/vfs/vfs_fat.c" TARGET_DIRECTORY ${coffee_fat_lib}
    APPEND PROPERTY COMPILE_OPTIONS "-include" "${CMAKE_CURRENT_LIST_DIR}/fat_path.h")
