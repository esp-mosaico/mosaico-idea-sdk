# lv_qrcode's module map and displayed pixels in plain C, for the GSP port's
# runtime QR images, and the lossless QOI
# encoder that hands them to GSP. sim/test_qr.c holds the pixels to digests
# recorded when they were proven identical to LVGL's; sim/test_qr_qoi.c
# decodes what the encoder writes.
include("${CMAKE_CURRENT_LIST_DIR}/mosaico_qr_sources.cmake")

idf_component_register(
    SRCS ${MOSAICO_QR_SOURCE_FILES}
    INCLUDE_DIRS "include")
