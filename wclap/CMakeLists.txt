# Stochas as a WCLAP, see circuit-forge/cmake/circuit-forge.cmake for the two configurations. It needs no submodules.
cmake_minimum_required(VERSION 3.25)
project(stochas-wclap VERSION 1.4.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../circuit-forge" CACHE PATH "circuit-forge checkout")

set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="Stochas" JucePlugin_Desc="Stochas Randomization Enabled Step Sequencer" JucePlugin_Manufacturer="Surge Synth Team"
    JucePlugin_VersionString="${PROJECT_VERSION}" JucePlugin_IsSynth=1 JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=1 JucePlugin_IsMidiEffect=1 JucePlugin_EditorRequiresKeyboardFocus=0
    JUCE_WEBCLAP_CLAP_JUCE_EXTENSIONS_IDS=1) # the parameters have no ids, stochas.clap makes them this way
include("${CIRCUIT_FORGE}/cmake/circuit-forge-juce.cmake")

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(SRC "${ROOT}/src")
set(BUNDLE "${CMAKE_BINARY_DIR}/stochas.wclap")
circuit_forge_binary_data(IMAGES SeqImageX "${CMAKE_CURRENT_LIST_DIR}/image/cog.png" "${CMAKE_CURRENT_LIST_DIR}/image/exclamation-64.png" "${ROOT}/image/play.png"
    "${ROOT}/image/logo_no_bg.png" "${CMAKE_CURRENT_LIST_DIR}/image/x-mark-4-64.png" "${ROOT}/text/infobox.txt")

# The processor holds the editor's settings
add_library(stochas_processor OBJECT "${SRC}/EditorState.cpp" "${SRC}/pcg_basic.c" "${SRC}/Persist.cpp" "${SRC}/PluginProcessor.cpp"
    "${SRC}/Scale.cpp" "${SRC}/SeqRandom.cpp" "${SRC}/SequenceData.cpp" "${SRC}/StochaEngine.cpp" standalone_settings.cpp ${IMAGES})
target_include_directories(stochas_processor PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/shim"
    "${CMAKE_CURRENT_BINARY_DIR}/generated" "${SRC}")
target_compile_definitions(stochas_processor PUBLIC PROJECT_VERSION="${PROJECT_VERSION}" STOCHAS_WEBCLAP=1
    $<$<NOT:$<STREQUAL:${CIRCUIT_FORGE_VARIANT},editor>>:STOCHAS_HEADLESS=1>)
target_compile_options(stochas_processor PRIVATE -w)
target_link_libraries(stochas_processor PUBLIC circuit_forge_juce)

if(CIRCUIT_FORGE_VARIANT STREQUAL "editor")
    set(FONTS "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans.ttf" "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans-Bold.ttf")
    circuit_forge_binary_data(WEB_FONTS WebFonts ${FONTS})
    set(UI_SOURCES ChainDialog CommonComponents EditDialog FileDialog HelpBanner InfoDialog MidiDialog NotePanel OptionsPanel PlayPanel
        PluginEditor SettingsTab StepPanel TransportDialog)
    list(TRANSFORM UI_SOURCES PREPEND "${SRC}/")
    list(TRANSFORM UI_SOURCES APPEND ".cpp")
    add_executable(stochas_editor editor.cpp version.cpp ${UI_SOURCES} ${WEB_FONTS})
    target_compile_options(stochas_editor PRIVATE -w)
    target_link_libraries(stochas_editor PRIVATE stochas_processor)
    circuit_forge_editor(stochas_editor BUNDLE "${BUNDLE}" PAGE "${CMAKE_CURRENT_LIST_DIR}/index.html")
else()
    add_executable(stochas_module module.cpp "${CIRCUIT_FORGE}/modules/wclap_juce/plugin.cpp")
    target_link_libraries(stochas_module PRIVATE stochas_processor)
    circuit_forge_module(stochas_module BUNDLE "${BUNDLE}")
    add_custom_command(TARGET stochas_module POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy "${ROOT}/COPYING" "${BUNDLE}/LICENSE" VERBATIM)
endif()
