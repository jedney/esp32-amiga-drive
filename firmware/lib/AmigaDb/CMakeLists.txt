idf_component_register(SRCS "src/AmigaDb.cpp" INCLUDE_DIRS "src" REQUIRES AdfFormat)
# The title search scans ~740 KB of keys per query: optimised even in a debug (-Og) build.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
