# Header-only: the primitives are static inline so both the target build and
# the host property tests compile the same code, with no library to link.
idf_component_register(INCLUDE_DIRS "include")
