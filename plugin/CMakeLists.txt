cmake_minimum_required(VERSION 3.22)

# The binaries are made for other people's machines, so they must not need what only the build machine has:
# without this, a macOS build only starts on the macOS version it was built on.
# Both have to be set before project(). Apple Silicon and Intel in one binary: -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"
set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Oldest macOS the binaries run on")

project(FW4 VERSION 0.5.4 LANGUAGES C CXX)

# Windows: the C++ runtime goes into the binaries, so no Visual C++ Redistributable has to be installed
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# FW4: runs the original firmware of DL4 / MM4 / FM4 EPROM images that the user supplies.
# JUCE 8 (AGPLv3 option) for the WebView editor + dsp56300 (GPLv3): the combination is distributed under AGPLv3.
# No firmware is part of this project.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

set(THIRD_PARTY ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)
set(SIM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../sim)

add_subdirectory(${THIRD_PARTY}/JUCE8 JUCE EXCLUDE_FROM_ALL)
add_subdirectory(${THIRD_PARTY}/dsp56300 dsp56300 EXCLUDE_FROM_ALL)

# the pedal: 8051 core + board glue + DSP emulator
add_library(fw4core STATIC ${SIM_DIR}/machine.cpp ${SIM_DIR}/machine.h ${SIM_DIR}/mcs51.cpp ${SIM_DIR}/mcs51.h ${SIM_DIR}/sha256.h)
target_include_directories(fw4core PUBLIC ${SIM_DIR} ${THIRD_PARTY}/dsp56300/source)
target_link_libraries(fw4core PUBLIC dsp56kEmu)

# The pedal and the emulator end up inside the plugin's shared object, and nothing outside it calls them. With the
# default visibility every call between two of their functions went through the PLT there, and none could be inlined,
# since another library may replace an exported function
set_target_properties(fw4core dsp56kEmu dsp56kBase asmjit PROPERTIES
	C_VISIBILITY_PRESET hidden
	CXX_VISIBILITY_PRESET hidden
	VISIBILITY_INLINES_HIDDEN ON)

# The plugin's own code is optimised at link time (juce_recommended_lto_flags below), these libraries were not: nothing
# of the emulator could be inlined into the pedal's loop around it, or the other way round
include(CheckIPOSupported)
check_ipo_supported(RESULT FW4_IPO OUTPUT FW4_IPO_OUTPUT)
if(FW4_IPO)
	set_target_properties(fw4core dsp56kEmu dsp56kBase asmjit PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

juce_add_plugin(FW4
	COMPANY_NAME "60 Cycle"
	PLUGIN_MANUFACTURER_CODE Fw4x
	PLUGIN_CODE Fw4p
	PRODUCT_NAME "Box4"
	BUNDLE_ID io.github.60cycle.box4
	FORMATS VST3 AU Standalone	# AU exists on macOS only; JUCE leaves it out elsewhere
	IS_SYNTH FALSE
	NEEDS_MIDI_INPUT TRUE	# a MIDI pedal works the footswitches, the expression pedal and the knobs
	# An AU that takes MIDI would be a music effect (aumf), which Logic takes for another plugin than the effect (aufx)
	# that projects made with earlier versions have: the AU stays an effect, and gets no MIDI
	AU_MAIN_TYPE kAudioUnitType_Effect
	NEEDS_MIDI_OUTPUT FALSE
	EDITOR_WANTS_KEYBOARD_FOCUS FALSE
	COPY_PLUGIN_AFTER_BUILD FALSE
	NEEDS_WEB_BROWSER TRUE
	NEEDS_WEBVIEW2 TRUE
	NEEDS_CURL TRUE    # the update check on Linux; loaded only when used, see below
	# without NSMicrophoneUsageDescription in the app's Info.plist, macOS gives the standalone app silence on every
	# input, audio interfaces included, and never asks the user (#3). The AU and VST3 get their input from the host
	MICROPHONE_PERMISSION_ENABLED TRUE
	MICROPHONE_PERMISSION_TEXT "Box4 uses your audio interface's input to play your guitar through the effect."
	VST3_CATEGORIES Fx Delay)

target_sources(FW4 PRIVATE
	Source/PluginProcessor.cpp Source/PluginProcessor.h
	Source/PluginEditor.cpp Source/PluginEditor.h
	Source/WebEditor.cpp Source/WebEditor.h
	Source/RomLibrary.cpp Source/RomLibrary.h
	Source/MidiMap.cpp Source/MidiMap.h
	Source/UpdateCheck.h Source/FamilyLinks.h Source/SupportNote.h
	Source/Resampler.h)

# the editor page (ui/index.html) is compiled in
juce_add_binary_data(FW4Ui SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../ui/index.html)

target_compile_definitions(FW4 PUBLIC
	JUCE_WEB_BROWSER=1
	JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
	JUCE_LOAD_CURL_SYMBOLS_LAZILY=1
	JUCE_VST3_CAN_REPLACE_VST2=0
	JUCE_DISPLAY_SPLASH_SCREEN=0)

# libcurl is opened when the update check runs: with --as-needed the binaries don't need it to load, and a system
# without it only has no update check (build.yml checks this)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	target_link_options(FW4 PUBLIC LINKER:--as-needed)
endif()

target_link_libraries(FW4 PRIVATE
	fw4core
	FW4Ui
	juce::juce_gui_extra
	juce::juce_audio_utils
	juce::juce_audio_processors
	PUBLIC
	juce::juce_recommended_config_flags
	juce::juce_recommended_lto_flags)

# JUCE's drawing and its widgets are half of the code in the binaries, and none of it runs on the audio thread (the
# editor is a web view): they are built for size. Linux only, where it was measured
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	file(GLOB FW4_GUI_SOURCES
		${THIRD_PARTY}/JUCE8/modules/juce_graphics/juce_graphics*.cpp
		${THIRD_PARTY}/JUCE8/modules/juce_graphics/juce_graphics*.c
		${THIRD_PARTY}/JUCE8/modules/juce_gui_basics/juce_gui_basics*.cpp
		${THIRD_PARTY}/JUCE8/modules/juce_gui_extra/juce_gui_extra*.cpp)
	set_source_files_properties(${FW4_GUI_SOURCES} PROPERTIES COMPILE_OPTIONS "-Os")
endif()

# The table of local symbols is a fifth of each binary and is read by debuggers and profilers only: nothing loads
# it when the plugin runs. The plugin's own exported symbols stay. Linux only: a Windows binary has its symbols in
# a file of their own, and macOS is left to the tools that sign the bundle
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	foreach(format VST3 Standalone)
		target_link_options(FW4_${format} PRIVATE $<$<CONFIG:Release>:LINKER:--strip-all>)
	endforeach()
endif()

# offline test of the processor (not part of the plugin)
add_executable(fw4test EXCLUDE_FROM_ALL test/main.cpp)
target_link_libraries(fw4test PRIVATE FW4 juce::juce_recommended_config_flags)
target_include_directories(fw4test PRIVATE $<TARGET_PROPERTY:FW4,INCLUDE_DIRECTORIES>)
target_compile_definitions(fw4test PRIVATE $<TARGET_PROPERTY:FW4,COMPILE_DEFINITIONS>)

# the benchmark and the fixed renders, see tools/bench.py (not part of the plugin). The code under test sits in a
# shared object, as it does in the VST3, so that calls between its parts cost what they cost there. Linux only
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_library(fw4benchlib SHARED EXCLUDE_FROM_ALL test/bench.cpp)
	target_link_libraries(fw4benchlib PRIVATE FW4 juce::juce_recommended_config_flags)
	target_include_directories(fw4benchlib PRIVATE $<TARGET_PROPERTY:FW4,INCLUDE_DIRECTORIES>)
	target_compile_definitions(fw4benchlib PRIVATE $<TARGET_PROPERTY:FW4,COMPILE_DEFINITIONS>)
	target_compile_options(fw4benchlib PRIVATE -fno-builtin-malloc -fno-builtin-free -fno-builtin-calloc -fno-builtin-realloc)
	add_executable(fw4bench EXCLUDE_FROM_ALL test/bench_main.cpp)
	target_link_libraries(fw4bench PRIVATE fw4benchlib)
	set_target_properties(fw4benchlib fw4bench PROPERTIES
		OUTPUT_NAME fw4bench
		LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bench
		RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bench
		BUILD_RPATH "\$ORIGIN")
endif()

# loads the built VST3 like a JUCE host does (not part of the plugin)
juce_add_console_app(fw4host PRODUCT_NAME "fw4host")
set_target_properties(fw4host PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_sources(fw4host PRIVATE test/host.cpp)
target_compile_definitions(fw4host PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(fw4host PRIVATE juce::juce_audio_processors juce::juce_gui_basics juce::juce_recommended_config_flags)
