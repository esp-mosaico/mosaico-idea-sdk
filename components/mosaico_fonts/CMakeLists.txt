# The conversation font's flash-mapped GSP catalog (decision O13). The
# catalog is built with the system scene, so mosaico_core owns the `font`
# partition's image; this component maps it at run time.
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_font_sources.cmake")
idf_component_register(
    SRCS ${MOSAICO_FONT_SOURCE_FILES}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_partition heap espressif__esp-gsp)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(_mosaico_fonts_comps BUILD_COMPONENTS)
    if("espressif__freetype" IN_LIST _mosaico_fonts_comps)
        idf_component_get_property(_mosaico_ft_lib espressif__freetype COMPONENT_LIB)
        target_link_libraries(${COMPONENT_LIB} PRIVATE ${_mosaico_ft_lib})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_OTF_CACHE_HAS_FREETYPE=1)
    elseif(TARGET freetype)
        target_link_libraries(${COMPONENT_LIB} PRIVATE freetype)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_OTF_CACHE_HAS_FREETYPE=1)
    endif()
endif()
