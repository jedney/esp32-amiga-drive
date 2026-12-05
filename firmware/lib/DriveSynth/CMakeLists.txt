idf_component_register(SRCS "src/DriveSynth.cpp" INCLUDE_DIRS "src")
# Runs for every sample while a sound plays: optimised even in a debug (-Og) build.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
