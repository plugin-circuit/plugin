cmake_minimum_required(VERSION 3.28)

set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "")
project(plugincircuit VERSION 0.1.0 LANGUAGES C CXX)
if (APPLE)
	enable_language(OBJC OBJCXX) # the editor, tanh-net's NSURLSession client, the GUI tests
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# RtAudio's option of this name defaults to ON and stays in the cache: configuring a second time linked the plugins to a
# library of the bridge's that only exists in the build folder
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Everything goes into the plugins themselves" FORCE)
# Windows: the static MSVC runtime everywhere, as clap-wrapper uses for its own targets (one runtime per binary, and the
# plugin needs no Visual C++ redistributable on the user's machine)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if (NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(FetchContent)
option(PLUGINCIRCUIT_BUILD_PLUGIN "Build the Plugin Circuit host plugin" ON)

# --- the store's address -------------------------------------------------------------
# What a user's plugin talks to; the environment variable PLUGINCIRCUIT_API still wins. Development builds go without
# (the website's server on this machine), a release can't: it would find no store on anyone else's computer.
set(PLUGINCIRCUIT_STORE_URL "" CACHE STRING "The store's https address, e.g. https://store.example (a release needs it)")
string(REGEX REPLACE "/+$" "" PLUGINCIRCUIT_STORE "${PLUGINCIRCUIT_STORE_URL}")
if (PLUGINCIRCUIT_STORE AND NOT PLUGINCIRCUIT_STORE MATCHES "^https://[A-Za-z0-9.-]+(:[0-9]+)?$")
	message(FATAL_ERROR "PLUGINCIRCUIT_STORE_URL has to be an https address without a path, not \"${PLUGINCIRCUIT_STORE_URL}\"")
endif()
get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if (PLUGINCIRCUIT_BUILD_PLUGIN AND NOT PLUGINCIRCUIT_STORE AND NOT multi_config AND CMAKE_BUILD_TYPE MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee]|[Mm][Ii][Nn][Ss][Ii][Zz][Ee][Rr][Ee][Ll])$")
	message(FATAL_ERROR "A release needs the store's address: -DPLUGINCIRCUIT_STORE_URL=https://... (or build RelWithDebInfo)")
endif()
if (NOT PLUGINCIRCUIT_STORE)
	set(PLUGINCIRCUIT_STORE "http://127.0.0.1:7790")
	set(no_store $<$<CONFIG:Release,MinSizeRel>:PLUGINCIRCUIT_NO_STORE>) # Visual Studio, Xcode: known when compiling
endif()
set_source_files_properties(src/core/Paths.cpp src/plugin/Factory.cpp src/plugin/PluginCircuitPlugin.cpp
	PROPERTIES COMPILE_DEFINITIONS "PLUGINCIRCUIT_STORE=\"${PLUGINCIRCUIT_STORE}\";${no_store}")
# for a tester's report: what was built (as of the last configure)
execute_process(COMMAND git describe --always --dirty --abbrev=10 --exclude=* WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
	OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if (NOT commit)
	set(commit unknown)
endif()
set_source_files_properties(src/core/Support.cpp PROPERTIES COMPILE_DEFINITIONS "PLUGINCIRCUIT_COMMIT=\"${commit}\"")

# --- clap-wrapper (VST3 / AUv2 / Standalone around our CLAP) -------------------------
if (PLUGINCIRCUIT_BUILD_PLUGIN)
	set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES TRUE)
	set(CLAP_WRAPPER_DONT_ADD_TARGETS TRUE)
	FetchContent_Declare(clap-wrapper
		GIT_REPOSITORY https://github.com/free-audio/clap-wrapper
		GIT_TAG v0.12.1
		GIT_SHALLOW ON)
	FetchContent_MakeAvailable(clap-wrapper)
	# A DAW may give the VST3 its state or its offline mode before a component handler: a plugin that has loaded by then
	# tells the DAW of its parameters and tail, and clap-wrapper followed the missing handler. Applied once.
	set(CLAP_WRAPPER_PATCH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/clap-wrapper-no-component-handler.patch)
	execute_process(COMMAND git apply --reverse --check ${CLAP_WRAPPER_PATCH} WORKING_DIRECTORY ${clap-wrapper_SOURCE_DIR}
		RESULT_VARIABLE clap_wrapper_patched OUTPUT_QUIET ERROR_QUIET)
	if (NOT clap_wrapper_patched EQUAL 0)
		execute_process(COMMAND git apply ${CLAP_WRAPPER_PATCH} WORKING_DIRECTORY ${clap-wrapper_SOURCE_DIR} RESULT_VARIABLE rc)
		if (NOT rc EQUAL 0)
			message(FATAL_ERROR "Couldn't apply ${CLAP_WRAPPER_PATCH}")
		endif()
	endif()
endif()

# --- optional: a locally built Wasmtime C API (iOS has no official release) ------------
# PLUGINCIRCUIT_WASMTIME_LIB=<libwasmtime.a>, PLUGINCIRCUIT_WASMTIME_INCLUDE=<include dir>
set(PLUGINCIRCUIT_WASMTIME_LIB "" CACHE FILEPATH "Use this libwasmtime.a instead of the fetched release")
set(PLUGINCIRCUIT_WASMTIME_INCLUDE "" CACHE PATH "Wasmtime C API headers for PLUGINCIRCUIT_WASMTIME_LIB")
if (PLUGINCIRCUIT_WASMTIME_LIB)
	add_library(wasmtime INTERFACE)
	target_include_directories(wasmtime INTERFACE ${PLUGINCIRCUIT_WASMTIME_INCLUDE})
	target_link_libraries(wasmtime INTERFACE ${PLUGINCIRCUIT_WASMTIME_LIB})
endif()

# --- wclap-bridge (Wasmtime-based WCLAP -> native CLAP) -------------------------------
set(WCLAP_BRIDGE_TAG bdcf57df4f3a1b5d1b89b54554d2ce0ec2d1f5a5)
FetchContent_Declare(wclap-bridge
	# Our fork: upstream WebCLAP/wclap-bridge plus our fixes, one commit each, on the own-webview branch.
	# See docs/UPSTREAM.md.
	GIT_REPOSITORY https://github.com/plugin-circuit/wclap-bridge
	GIT_TAG ${WCLAP_BRIDGE_TAG}
	GIT_SUBMODULES_RECURSE ON
	UPDATE_DISCONNECTED ON
	SOURCE_SUBDIR do-not-add) # added manually below, after clap-wrapper
# an existing build folder moving to another bridge: git needs the commit, and refuses while our patch (below) is in
# the submodule
set(old_bridge ${FETCHCONTENT_BASE_DIR}/wclap-bridge-src)
if (EXISTS ${old_bridge}/modules/wclap-cpp/.git)
	execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY ${old_bridge} OUTPUT_VARIABLE old_bridge_tag
		OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
	if (NOT old_bridge_tag STREQUAL WCLAP_BRIDGE_TAG)
		execute_process(COMMAND git fetch --quiet origin WORKING_DIRECTORY ${old_bridge}) # UPDATE_DISCONNECTED won't
		execute_process(COMMAND git apply --reverse ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/wclap-cpp-msvc-scoped.patch
			WORKING_DIRECTORY ${old_bridge}/modules/wclap-cpp OUTPUT_QUIET ERROR_QUIET)
	endif()
endif()
FetchContent_MakeAvailable(wclap-bridge)
# wclap-cpp (a bridge submodule, upstream WebCLAP) fix for MSVC, applied once: see cmake/patches/
set(WCLAP_CPP_DIR ${wclap-bridge_SOURCE_DIR}/modules/wclap-cpp)
set(WCLAP_CPP_PATCH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/wclap-cpp-msvc-scoped.patch)
execute_process(COMMAND git apply --reverse --check ${WCLAP_CPP_PATCH} WORKING_DIRECTORY ${WCLAP_CPP_DIR}
	RESULT_VARIABLE wclap_cpp_patched OUTPUT_QUIET ERROR_QUIET)
if (NOT wclap_cpp_patched EQUAL 0)
	execute_process(COMMAND git apply ${WCLAP_CPP_PATCH} WORKING_DIRECTORY ${WCLAP_CPP_DIR} RESULT_VARIABLE rc)
	if (NOT rc EQUAL 0)
		message(FATAL_ERROR "Couldn't apply ${WCLAP_CPP_PATCH}")
	endif()
endif()
add_subdirectory(${wclap-bridge_SOURCE_DIR} wclap-bridge-build EXCLUDE_FROM_ALL)
set(CHOC_DIR ${wclap-bridge_SOURCE_DIR}/modules/choc)

if (PLUGINCIRCUIT_BUILD_PLUGIN)
# --- embedded host UI ----------------------------------------------------------------
include(cmake/embed_resources.cmake)
file(GLOB_RECURSE HOST_UI_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/host-ui/*)
list(FILTER HOST_UI_FILES EXCLUDE REGEX "/(node_modules|\\.DS_Store)")
plugincircuit_embed_resources(
	OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/HostUiResources.cpp
	ROOT ${CMAKE_CURRENT_SOURCE_DIR}/host-ui
	FILES ${HOST_UI_FILES})
endif()

# --- the Build view's page and the Faust compiler: the breadboard repo's ui/ -------------------------------------------
if (PLUGINCIRCUIT_BUILD_PLUGIN)
	set(PLUGINCIRCUIT_BREADBOARD_DIR "" CACHE PATH "Use this checkout of the breadboard repo instead of the pinned one")
	if (PLUGINCIRCUIT_BREADBOARD_DIR)
		set(BREADBOARD_DIR ${PLUGINCIRCUIT_BREADBOARD_DIR})
	else()
		FetchContent_Declare(breadboard
			GIT_REPOSITORY https://github.com/plugin-circuit/breadboard
			GIT_TAG ad3f35a942818b8fea715ab92cc33db7880a4e11
			SOURCE_SUBDIR do-not-add) # it builds on this repo: only its files are used
		FetchContent_MakeAvailable(breadboard)
		set(BREADBOARD_DIR ${breadboard_SOURCE_DIR})
	endif()
	find_program(BUN_EXECUTABLE bun REQUIRED)
	set(BUILDER_UI ${CMAKE_CURRENT_BINARY_DIR}/builder-ui)
	file(GLOB_RECURSE BUILDER_UI_SOURCES CONFIGURE_DEPENDS ${BREADBOARD_DIR}/ui/src/* ${BREADBOARD_DIR}/ui/examples/*)
	add_custom_command(OUTPUT ${BUILDER_UI}/index.html
		COMMAND ${BUN_EXECUTABLE} install --frozen-lockfile
		COMMAND ${BUN_EXECUTABLE} build.ts ${BUILDER_UI}
		WORKING_DIRECTORY ${BREADBOARD_DIR}/ui
		DEPENDS ${BUILDER_UI_SOURCES} ${BREADBOARD_DIR}/ui/build.ts ${BREADBOARD_DIR}/ui/package.json ${BREADBOARD_DIR}/ui/bun.lock
		COMMENT "Building the Build view's page"
		VERBATIM)
	add_custom_target(builder-ui DEPENDS ${BUILDER_UI}/index.html)
endif()

# --- tanh-net (vendored from tanh-lib): platform-native HTTPS + SHA-256 ---------------
# A bearer token, POST and cancelling a silent request on Windows aren't in tanh-lib yet: patched in a copy (docs/UPSTREAM.md)
set(TANH_NET_DIR ${CMAKE_CURRENT_BINARY_DIR}/tanh-net)
set(TANH_NET_PATCHES ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/tanh-net-bearer-post.patch
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/tanh-net-windows-cancel.patch) # in this order
file(GLOB_RECURSE TANH_NET_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net CONFIGURE_DEPENDS
	${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net/*.h ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net/*.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net/*.mm)
file(REMOVE_RECURSE ${TANH_NET_DIR}-patched)
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net/ DESTINATION ${TANH_NET_DIR}-patched)
execute_process(COMMAND ${CMAKE_COMMAND} -E env GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR} git apply ${TANH_NET_PATCHES}
	WORKING_DIRECTORY ${TANH_NET_DIR}-patched RESULT_VARIABLE rc) # the ceiling: git would look for the files in our own repo
file(READ ${TANH_NET_DIR}-patched/include/tanh/net/HttpClient.h patched)
file(READ ${TANH_NET_DIR}-patched/src/HttpClient_windows.cpp patched_windows)
if (NOT rc EQUAL 0 OR NOT patched MATCHES "m_bearer_token" OR NOT patched_windows MATCHES "class AsyncRequest")
	message(FATAL_ERROR "Couldn't apply ${TANH_NET_PATCHES}")
endif()
foreach(file ${TANH_NET_FILES}) # unchanged ones aren't built again
	configure_file(${TANH_NET_DIR}-patched/${file} ${TANH_NET_DIR}/${file} COPYONLY)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tanh-net/${file})
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TANH_NET_PATCHES})
add_library(tanh-net STATIC ${TANH_NET_DIR}/src/HttpClient.cpp ${TANH_NET_DIR}/src/Sha256.cpp)
target_include_directories(tanh-net PUBLIC ${TANH_NET_DIR}/include PRIVATE ${TANH_NET_DIR}/src)
if (APPLE)
	target_sources(tanh-net PRIVATE ${TANH_NET_DIR}/src/HttpClient_apple.mm)
	set_source_files_properties(${TANH_NET_DIR}/src/HttpClient_apple.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_link_libraries(tanh-net PRIVATE "-framework Foundation" "-lobjc")
elseif (WIN32)
	target_sources(tanh-net PRIVATE ${TANH_NET_DIR}/src/HttpClient_windows.cpp)
	target_compile_definitions(tanh-net PRIVATE THL_PLATFORM_WINDOWS # what tanh-lab's build defines; the backend is gated on it
		NOMINMAX) # our patch uses std::max
	target_link_libraries(tanh-net PRIVATE winhttp)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
	find_package(CURL REQUIRED)
	target_sources(tanh-net PRIVATE ${TANH_NET_DIR}/src/HttpClient_curl.cpp)
	target_link_libraries(tanh-net PRIVATE CURL::libcurl)
else()
	target_sources(tanh-net PRIVATE ${TANH_NET_DIR}/src/HttpClient_unsupported.cpp)
endif()

# --- core (no GUI): catalog client, bundle cache, inner CLAP host ----------------------
add_library(plugincircuit-core STATIC
	src/core/Sha256.cpp
	src/core/Archive.cpp
	src/core/Http.cpp
	src/core/Invite.cpp
	src/core/Support.cpp
	src/core/Catalog.cpp
	src/core/PackageCache.cpp
	src/core/Settings.cpp
	src/core/CatalogHealth.cpp
	src/core/BridgeLog.cpp
	src/api/Api.cpp
	src/api/SettingsSchema.cpp
	src/core/Paths.cpp
	src/core/WclapLibrary.cpp
	src/core/InnerHost.cpp)
target_include_directories(plugincircuit-core PUBLIC src ${CHOC_DIR} ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
target_link_libraries(plugincircuit-core PUBLIC wclap-bridge tanh-net)
if (APPLE)
	target_link_libraries(plugincircuit-core PUBLIC "-framework Foundation" "-lobjc")
endif()
if (MSVC)
	target_compile_options(plugincircuit-core PRIVATE /W3 /utf-8)
else()
	target_compile_options(plugincircuit-core PRIVATE -Wall -Wno-unused-parameter)
endif()
target_compile_definitions(plugincircuit-core PRIVATE PLUGINCIRCUIT_CORE_VERSION="${PROJECT_VERSION}")

if (PLUGINCIRCUIT_BUILD_PLUGIN)

# --- the CLAP plugin implementation (static, wrapped by clap-wrapper) -----------------
add_library(plugincircuit-impl STATIC
	src/plugin/Factory.cpp
	src/plugin/PluginCircuitPlugin.cpp
	src/plugin/PluginApi.cpp
	src/plugin/PluginBuild.cpp
	src/plugin/Macros.cpp
	src/plugin/StateCodec.cpp
	src/gui/BuilderFiles.cpp
	src/gui/EditorCore.cpp
	${BREADBOARD_DIR}/src/AgentServer.cpp
	${BREADBOARD_DIR}/src/Listen.cpp
	${BREADBOARD_DIR}/src/Platform.cpp
	${BREADBOARD_DIR}/src/Workbench.cpp
	${CMAKE_CURRENT_BINARY_DIR}/generated/HostUiResources.cpp)
if (APPLE)
	target_sources(plugincircuit-impl PRIVATE src/gui/Editor_mac.mm ${BREADBOARD_DIR}/src/PageWindow_mac.mm ${BREADBOARD_DIR}/src/Upload_mac.mm)
	set_source_files_properties(${BREADBOARD_DIR}/src/PageWindow_mac.mm ${BREADBOARD_DIR}/src/Upload_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif (WIN32)
	target_sources(plugincircuit-impl PRIVATE src/gui/Editor_win.cpp ${BREADBOARD_DIR}/src/PageWindow_win.cpp ${BREADBOARD_DIR}/src/Upload_threaded.cpp)
	target_link_libraries(plugincircuit-impl PRIVATE comctl32 winhttp ws2_32 gdiplus comdlg32 shell32 ole32 user32 gdi32)
else()
	find_package(PkgConfig REQUIRED)
	pkg_check_modules(PLUGINCIRCUIT_GTK REQUIRED IMPORTED_TARGET gtk+-3.0 webkit2gtk-4.1 x11)
	target_sources(plugincircuit-impl PRIVATE src/gui/Editor_linux.cpp ${BREADBOARD_DIR}/src/PageWindow_linux.cpp ${BREADBOARD_DIR}/src/Upload_threaded.cpp)
	target_link_libraries(plugincircuit-impl PRIVATE CURL::libcurl)
	target_link_libraries(plugincircuit-impl PUBLIC PkgConfig::PLUGINCIRCUIT_GTK)
endif()
target_link_libraries(plugincircuit-impl PUBLIC plugincircuit-core clap)
target_include_directories(plugincircuit-impl PRIVATE ${clap-wrapper_SOURCE_DIR}/include)
target_include_directories(plugincircuit-impl PRIVATE ${BREADBOARD_DIR}/src) # Workbench.h, PageWindow.h, Platform.h
target_compile_definitions(plugincircuit-impl PRIVATE BREADBOARD_RESOURCES="PluginCircuit.resources")
target_link_libraries(plugincircuit-impl PUBLIC ${CMAKE_DL_LIBS})
target_compile_definitions(plugincircuit-impl PUBLIC PLUGINCIRCUIT_VERSION="${PROJECT_VERSION}")
if (APPLE)
	target_link_libraries(plugincircuit-impl PUBLIC "-framework Cocoa" "-framework WebKit" "-framework QuartzCore")
	set_source_files_properties(src/gui/Editor_mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
endif()

# clap-wrapper v0.12.1 reads a misspelled C1ST_BUNDLE_IDENTIFER for the VST3 and AUv2 bundle ids (make_clapfirst.cmake),
# so they'd be ".vst3" / ".auv2". Set it until that's fixed upstream (docs/UPSTREAM.md).
set(C1ST_BUNDLE_IDENTIFER "studio.plugincircuit.host")
make_clapfirst_plugins(
	TARGET_NAME PluginCircuit
	IMPL_TARGET plugincircuit-impl
	OUTPUT_NAME "PluginCircuit"
	ENTRY_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/Entry.cpp
	BUNDLE_IDENTIFIER "studio.plugincircuit.host"
	BUNDLE_VERSION "${PROJECT_VERSION}"
	PLUGIN_FORMATS CLAP VST3 AUV2 # clap-wrapper builds the AUv2 on macOS only
	COPY_AFTER_BUILD FALSE
	ASSET_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins
	# two apps: the instrument and the effect (tools/app-icon.ts builds the icon from the website's app icon)
	STANDALONE_MACOS_ICON ${CMAKE_CURRENT_SOURCE_DIR}/resources/PluginCircuit.icns
	STANDALONE_CONFIGURATIONS
		standalone "PluginCircuit" "studio.plugincircuit.host.synth"
		standalone_fx "PluginCircuit FX" "studio.plugincircuit.host.fx")
if (WIN32) # clap-wrapper's Windows standalone uses C++/WinRT: RoGetActivationFactory and friends
	foreach(sa PluginCircuit_standalone PluginCircuit_standalone_fx)
		target_link_libraries(${sa} PRIVATE runtimeobject)
	endforeach()
endif()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux") # each app its own ID and process
	foreach(sa standalone standalone_fx)
		target_compile_definitions(PluginCircuit_${sa}-clap-wrapper-standalone-lib PRIVATE STANDALONE_APP_ID="studio.plugincircuit.host.${sa}")
		target_compile_options(PluginCircuit_${sa}-clap-wrapper-standalone-lib PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/cmake/standalone_app_id.h")
	endforeach()
endif()
# clap-wrapper copies the icon to Resources/Icon.icns but its Info.plist template leaves CFBundleIconFile empty, makes an
# identifier with a space from the name and has a fixed version
if (APPLE)
	set(standalone_name_standalone "Plugin Circuit")
	set(standalone_name_standalone_fx "Plugin Circuit FX")
	foreach(sa standalone standalone_fx)
		string(REPLACE _ - id ${sa})
		set(standalone_info_${sa})
		foreach(entry "CFBundleIconFile Icon" "CFBundleIdentifier studio.plugincircuit.host.${id}" "CFBundleName ${standalone_name_${sa}}"
				"CFBundleShortVersionString ${PROJECT_VERSION}" "CFBundleVersion ${PROJECT_VERSION}"
				"NSMicrophoneUsageDescription ${standalone_name_${sa}} plays its audio input through the plugin.")
			list(APPEND standalone_info_${sa} COMMAND /usr/libexec/PlistBuddy -c "Set :${entry}" "$<TARGET_FILE_DIR:PluginCircuit_${sa}>/../Info.plist")
		endforeach()
		add_custom_command(TARGET PluginCircuit_${sa} POST_BUILD ${standalone_info_${sa}} VERBATIM)
	endforeach()
endif()

# clap-wrapper lists the plugins for the AUv2 once, when this helper is built: again when the list changes
if (APPLE)
	set_property(TARGET PluginCircuit_auv2-build-helper APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/Factory.cpp)
endif()

# what an AI agent runs to reach the Build view (the breadboard repo's mcp/)
add_executable(breadboard-mcp ${BREADBOARD_DIR}/mcp/main.cpp ${BREADBOARD_DIR}/src/Platform.cpp src/core/Paths.cpp)
target_include_directories(breadboard-mcp PRIVATE ${BREADBOARD_DIR}/src ${CHOC_DIR} src)
target_compile_definitions(breadboard-mcp PRIVATE BREADBOARD_VERSION="${PROJECT_VERSION}" BREADBOARD_RESOURCES="PluginCircuit.resources")
if (MSVC)
	target_compile_options(breadboard-mcp PRIVATE /utf-8 /bigobj)
	target_link_libraries(breadboard-mcp PRIVATE ws2_32 shell32)
elseif (NOT APPLE)
	target_link_libraries(breadboard-mcp PRIVATE ${CMAKE_DL_LIBS})
endif()

foreach(format clap vst3 auv2 standalone standalone_fx)
	set(target PluginCircuit_${format})
	if (NOT TARGET ${target})
		continue()
	endif()
	add_dependencies(${target} builder-ui breadboard-mcp)
	if (NOT APPLE) # one after the other: they copy the page into the same folder
		if (copied_before)
			add_dependencies(${target} ${copied_before})
		endif()
		set(copied_before ${target})
	endif()
	if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT format MATCHES "^standalone") # its own functions, not those of a program that has the same ones
		target_link_options(${target} PRIVATE -Wl,-Bsymbolic-functions)
	endif()
	if (APPLE)
		set(resources $<TARGET_FILE_DIR:${target}>/../Resources/breadboard) # Platform.cpp's names
		set(helper $<TARGET_FILE_DIR:${target}>)
	else()
		set(resources $<TARGET_FILE_DIR:${target}>/PluginCircuit.resources)
		set(helper ${resources})
	endif()
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory ${BUILDER_UI} ${resources}
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:breadboard-mcp> ${helper}/$<TARGET_FILE_NAME:breadboard-mcp>
		VERBATIM)
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${BUILDER_UI}/index.html $<TARGET_FILE:breadboard-mcp>)
	if (APPLE) # the linker's signature doesn't cover what was added: DAWs may refuse the bundle
		add_custom_command(TARGET ${target} POST_BUILD
			COMMAND codesign --force --sign - ${helper}/$<TARGET_FILE_NAME:breadboard-mcp>
			COMMAND codesign --force --sign - $<TARGET_FILE_DIR:${target}>/../.. VERBATIM)
		# configuring again writes CMake's own Info.plist without linking: put ours back and sign that, too
		set(info $<TARGET_FILE_DIR:${target}>/../Info.plist)
		set(restore)
		if (format STREQUAL "auv2") # names the plugins: without it no DAW finds them
			set(restore COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/${target}-build-helper-output/auv2_Info.plist ${info})
		elseif (format MATCHES "^standalone")
			set(restore ${standalone_info_${format}})
		endif()
		add_custom_target(sign-${target} ALL VERBATIM
			${restore}
			COMMAND sh -c "codesign --verify --deep --strict \"$1\" 2>/dev/null || codesign --force --sign - \"$1\"" sign $<TARGET_FILE_DIR:${target}>/../..)
		add_dependencies(sign-${target} ${target})
	endif()
endforeach()

endif()

# --- tools ---------------------------------------------------------------------------
add_executable(plugincircuit-smoke tools/smoke.cpp)
target_link_libraries(plugincircuit-smoke PRIVATE plugincircuit-core)
if (PLUGINCIRCUIT_BUILD_PLUGIN)
	add_executable(plugincircuit-state-test tools/state_roundtrip.cpp)
	target_include_directories(plugincircuit-state-test PRIVATE ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
	add_executable(plugincircuit-latency-test tools/latency_test.cpp)
	target_include_directories(plugincircuit-latency-test PRIVATE ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
endif()

# --- tests (ctest) -------------------------------------------------------------------------------
enable_testing()
add_executable(plugincircuit-editor-layout-test tests/editor_layout_test.cpp)
target_include_directories(plugincircuit-editor-layout-test PRIVATE src)
add_test(NAME editor-layout COMMAND plugincircuit-editor-layout-test)
# Test WCLAPs (tests/wclaps): freestanding C, built with LLVM's clang (wasm32 target) and wasm-ld when available.
# Apple's clang has no wasm32 target, so on macOS only Homebrew's LLVM counts; Windows runners ship LLVM.
if (APPLE)
	find_program(WASM_CLANG_EXECUTABLE clang PATHS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin NO_DEFAULT_PATH)
elseif (WIN32)
	# the standalone LLVM first: Visual Studio's bundled clang (first on PATH in a VS shell) has no wasm32 target
	find_program(WASM_CLANG_EXECUTABLE clang PATHS "$ENV{ProgramFiles}/LLVM/bin" NO_DEFAULT_PATH)
	find_program(WASM_LD_EXECUTABLE wasm-ld PATHS "$ENV{ProgramFiles}/LLVM/bin" NO_DEFAULT_PATH)
else()
	find_program(WASM_CLANG_EXECUTABLE clang)
endif()
find_program(WASM_LD_EXECUTABLE wasm-ld PATHS /opt/homebrew/opt/lld/bin /opt/homebrew/opt/llvm/bin)
if (WASM_CLANG_EXECUTABLE AND WASM_LD_EXECUTABLE)
	set(TEST_WCLAPS_DIR ${CMAKE_BINARY_DIR}/test-wclaps)
	file(GLOB TEST_WCLAPS_UI CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/wclaps/ui/*/*)
	add_custom_command(OUTPUT ${TEST_WCLAPS_DIR}/dist/test-param-events.wclap.tar.gz
		COMMAND ${CMAKE_COMMAND} -DCLANG=${WASM_CLANG_EXECUTABLE} -DWASM_LD=${WASM_LD_EXECUTABLE}
			-DCLAP_INCLUDE=${wclap-bridge_SOURCE_DIR}/modules/clap/include -DOUT=${TEST_WCLAPS_DIR}
			-P ${CMAKE_CURRENT_SOURCE_DIR}/tests/wclaps/build.cmake
		DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/wclaps/src/plugin.c ${CMAKE_CURRENT_SOURCE_DIR}/tests/wclaps/src/rt.c
			${CMAKE_CURRENT_SOURCE_DIR}/tests/wclaps/build.cmake ${TEST_WCLAPS_UI}
		COMMENT "Building the test WCLAPs")
	add_custom_target(test-wclaps ALL DEPENDS ${TEST_WCLAPS_DIR}/dist/test-param-events.wclap.tar.gz)
	if (PLUGINCIRCUIT_BUILD_PLUGIN)
		# the hosted plugin changes its own parameter: the DAW and the parameter table must follow (PLAN.md 1b.2)
		add_executable(plugincircuit-plugin-param-events-test tests/plugin_param_events_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
		target_include_directories(plugincircuit-plugin-param-events-test PRIVATE src)
		target_link_libraries(plugincircuit-plugin-param-events-test PRIVATE plugincircuit-core)
		add_dependencies(plugincircuit-plugin-param-events-test test-wclaps PluginCircuit_clap)
		if (WIN32)
			set(PLUGINCIRCUIT_CLAP_UNDER_TEST $<TARGET_FILE:PluginCircuit_clap>) # a .clap is a DLL on Windows
		else()
			set(PLUGINCIRCUIT_CLAP_UNDER_TEST ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap) # a bundle
		endif()
		add_test(NAME plugin-param-events COMMAND plugincircuit-plugin-param-events-test
			${PLUGINCIRCUIT_CLAP_UNDER_TEST} ${TEST_WCLAPS_DIR}/dist/test-param-events.wclap.tar.gz)
		# a bounce right after opening a session contains the plugin
		add_executable(plugincircuit-offline-render-test tests/offline_render_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
		target_include_directories(plugincircuit-offline-render-test PRIVATE src)
		target_link_libraries(plugincircuit-offline-render-test PRIVATE plugincircuit-core)
		add_dependencies(plugincircuit-offline-render-test test-wclaps PluginCircuit_clap)
		add_test(NAME offline-render COMMAND plugincircuit-offline-render-test ${PLUGINCIRCUIT_CLAP_UNDER_TEST} ${TEST_WCLAPS_DIR}/dist)
		set_tests_properties(offline-render PROPERTIES TIMEOUT 240)
		# a session saved while its plugin loads, or couldn't load, keeps it
		add_executable(plugincircuit-session-save-test tests/session_save_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
		target_include_directories(plugincircuit-session-save-test PRIVATE src)
		target_link_libraries(plugincircuit-session-save-test PRIVATE plugincircuit-core)
		add_dependencies(plugincircuit-session-save-test test-wclaps PluginCircuit_clap)
		add_test(NAME session-save COMMAND plugincircuit-session-save-test ${PLUGINCIRCUIT_CLAP_UNDER_TEST} ${TEST_WCLAPS_DIR}/dist)
		set_tests_properties(session-save PROPERTIES TIMEOUT 120)
		# Retry, the start with default settings and what the session keeps meanwhile
		add_executable(plugincircuit-stopped-plugin-test tests/stopped_plugin_test.cpp)
		target_include_directories(plugincircuit-stopped-plugin-test PRIVATE src ${BREADBOARD_DIR}/src)
		target_link_libraries(plugincircuit-stopped-plugin-test PRIVATE plugincircuit-impl)
		add_dependencies(plugincircuit-stopped-plugin-test test-wclaps)
		add_test(NAME stopped-plugin COMMAND plugincircuit-stopped-plugin-test ${TEST_WCLAPS_DIR}/dist)
		set_tests_properties(stopped-plugin PROPERTIES TIMEOUT 60)
		# the closed beta's invite: where it is sent and where it isn't, what works without one
		add_executable(plugincircuit-invite-test tests/invite_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
		target_include_directories(plugincircuit-invite-test PRIVATE src)
		target_link_libraries(plugincircuit-invite-test PRIVATE plugincircuit-core)
		add_dependencies(plugincircuit-invite-test test-wclaps PluginCircuit_clap)
		add_test(NAME invite COMMAND plugincircuit-invite-test ${PLUGINCIRCUIT_CLAP_UNDER_TEST} ${TEST_WCLAPS_DIR}/dist)
		set_tests_properties(invite PROPERTIES TIMEOUT 60)
		if (APPLE) # what clap-wrapper makes of it
			foreach(format vst3 au)
				set(name plugincircuit-offline-render-${format}-test)
				add_executable(${name} tests/offline_render_${format}_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
				target_include_directories(${name} PRIVATE src)
				target_link_libraries(${name} PRIVATE plugincircuit-core "-framework AudioToolbox" "-framework CoreFoundation")
				add_dependencies(${name} test-wclaps)
			endforeach()
			target_link_libraries(plugincircuit-offline-render-vst3-test PRIVATE base-sdk-vst3)
			add_dependencies(plugincircuit-offline-render-vst3-test sign-PluginCircuit_vst3)
			add_dependencies(plugincircuit-offline-render-au-test sign-PluginCircuit_auv2)
			add_test(NAME offline-render-vst3 COMMAND plugincircuit-offline-render-vst3-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.vst3 ${TEST_WCLAPS_DIR}/dist)
			add_test(NAME offline-render-au COMMAND plugincircuit-offline-render-au-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.component ${TEST_WCLAPS_DIR}/dist)
			set_tests_properties(offline-render-vst3 offline-render-au PROPERTIES TIMEOUT 60)
		endif()
	endif()
	# load, process, parameters and state through Wasmtime, on every platform (smoke installs into its own home)
	foreach(name test-gain test-sine test-lookahead)
		add_test(NAME smoke-${name} COMMAND plugincircuit-smoke ${TEST_WCLAPS_DIR}/dist/${name}.wclap.tar.gz --json --params --blocks 50)
		set_tests_properties(smoke-${name} PROPERTIES ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/smoke-home")
	endforeach()
	# the bridge's diagnostics and a trapping WCLAP (PLAN.md 5.2)
	add_executable(plugincircuit-plugin-errors-test tests/plugin_errors_test.cpp)
	target_link_libraries(plugincircuit-plugin-errors-test PRIVATE plugincircuit-core)
	add_dependencies(plugincircuit-plugin-errors-test test-wclaps)
	add_test(NAME plugin-errors COMMAND plugincircuit-plugin-errors-test ${TEST_WCLAPS_DIR}/dist/test-param-events.wclap.tar.gz)
endif()
add_executable(plugincircuit-param-table-test tests/param_table_test.cpp)
target_include_directories(plugincircuit-param-table-test PRIVATE src ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
add_test(NAME param-table COMMAND plugincircuit-param-table-test)
# the gesture / ownership state machine: one case per cell of docs/MESSAGING.md's table
add_executable(plugincircuit-gestures-test tests/gestures_test.cpp src/plugin/Macros.cpp)
target_include_directories(plugincircuit-gestures-test PRIVATE src ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
add_test(NAME gestures COMMAND plugincircuit-gestures-test)
# the API registry (stores, commands, streams) without a webview
add_executable(plugincircuit-api-test tests/api_test.cpp src/api/Api.cpp)
target_include_directories(plugincircuit-api-test PRIVATE src ${CHOC_DIR})
add_test(NAME api COMMAND plugincircuit-api-test)
# settings (PLAN.md phase 4): schema validation, instance settings in our state, machine settings across processes
add_executable(plugincircuit-settings-test tests/settings_test.cpp src/plugin/StateCodec.cpp src/plugin/Macros.cpp)
target_include_directories(plugincircuit-settings-test PRIVATE src)
target_link_libraries(plugincircuit-settings-test PRIVATE plugincircuit-core)
add_test(NAME settings COMMAND plugincircuit-settings-test)
add_executable(plugincircuit-support-test tests/support_test.cpp)
target_link_libraries(plugincircuit-support-test PRIVATE plugincircuit-core)
add_test(NAME support COMMAND plugincircuit-support-test)
if (APPLE) # the installer's scripts around the package
	add_test(NAME installer-scripts COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/installer/test.sh ${CMAKE_BINARY_DIR})
endif()
# the package in-use lock (flock / LockFileEx): no WCLAP needed, so it runs on every platform
add_executable(plugincircuit-package-cache-test tests/package_cache_test.cpp)
target_include_directories(plugincircuit-package-cache-test PRIVATE src)
target_link_libraries(plugincircuit-package-cache-test PRIVATE plugincircuit-core)
add_test(NAME package-cache COMMAND plugincircuit-package-cache-test)
# the catalog check behind the app store (PLAN.md 5.1), against a local stand-in server
add_executable(plugincircuit-catalog-health-test tests/catalog_health_test.cpp)
target_include_directories(plugincircuit-catalog-health-test PRIVATE src)
target_link_libraries(plugincircuit-catalog-health-test PRIVATE plugincircuit-core)
add_test(NAME catalog-health COMMAND plugincircuit-catalog-health-test)
# host UI: only the catalog's picker iframe may load plugins (headless Chromium, via the website's Playwright)
find_program(BUN_EXECUTABLE bun)
if (BUN_EXECUTABLE AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../website/node_modules/@playwright/test)
	add_test(NAME host-ui-picker-messages COMMAND ${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/host-ui/picker_messages.ts)
	# the views render from the API's stores and follow their patches (PLAN.md phase 3)
	add_test(NAME host-ui-stores COMMAND ${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/host-ui/stores.ts)
	add_test(NAME host-ui-invite COMMAND ${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/host-ui/invite.ts)
endif()
# The WCLAP's tail is read and reported (a bundle dir of a delay or reverb, e.g. OpenRB Delay)
set(PLUGINCIRCUIT_TEST_TAIL_WCLAP "" CACHE PATH "Bundle dir of a WCLAP with a tail (delay/reverb) for the tail test")
if (PLUGINCIRCUIT_TEST_TAIL_WCLAP)
	add_test(NAME inner-tail COMMAND plugincircuit-smoke ${PLUGINCIRCUIT_TEST_TAIL_WCLAP} --json --blocks 50)
	set_tests_properties(inner-tail PROPERTIES PASS_REGULAR_EXPRESSION "\"tail\": *[1-9]")
endif()
add_executable(plugincircuit-dropout-concealer-test tests/dropout_concealer_test.cpp)
target_include_directories(plugincircuit-dropout-concealer-test PRIVATE ${wclap-bridge_SOURCE_DIR}/source)
add_test(NAME dropout-concealer COMMAND plugincircuit-dropout-concealer-test)
add_executable(plugincircuit-main-thread-block-test tests/main_thread_block_test.cpp)
target_link_libraries(plugincircuit-main-thread-block-test PRIVATE plugincircuit-core)
# A single-threaded WCLAP whose webview message does long work (Spiral303's Export WAV renders offline): the audio
# thread must not wait for it. Set to "<bundle-dir>;<pluginId>" to run it.
set(PLUGINCIRCUIT_TEST_BLOCKING_WCLAP "" CACHE STRING "Bundle dir;plugin id;webview message for the main-thread block test")
if (PLUGINCIRCUIT_TEST_BLOCKING_WCLAP)
	add_test(NAME main-thread-block COMMAND plugincircuit-main-thread-block-test ${PLUGINCIRCUIT_TEST_BLOCKING_WCLAP} export --count 3)
endif()
if (PLUGINCIRCUIT_BUILD_PLUGIN AND NOT APPLE)
	# our window in a plain one of the system, with a hosted GUI
	add_executable(plugincircuit-editor-window-test tests/editor_window_test.cpp)
	target_include_directories(plugincircuit-editor-window-test PRIVATE ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
	set(window_test_display "")
	if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
		target_link_libraries(plugincircuit-editor-window-test PRIVATE PkgConfig::PLUGINCIRCUIT_GTK ${CMAKE_DL_LIBS})
		find_program(XVFB_RUN xvfb-run) # a display of its own: needs no session and shows nothing
		if (XVFB_RUN)
			set(window_test_display ${XVFB_RUN} -a -s "-screen 0 1280x1024x24")
		endif()
	else()
		target_link_libraries(plugincircuit-editor-window-test PRIVATE user32 gdi32 ole32)
	endif()
	add_dependencies(plugincircuit-editor-window-test PluginCircuit_clap)
	if (TARGET test-wclaps)
		add_dependencies(plugincircuit-editor-window-test test-wclaps)
		# the two ways a WCLAP names its page: a path in the bundle, a file: address
		foreach(name gain param-events)
			add_test(NAME editor-window-${name} COMMAND ${window_test_display} $<TARGET_FILE:plugincircuit-editor-window-test> $<TARGET_FILE:PluginCircuit_clap>
				${TEST_WCLAPS_DIR}/dist/test-${name}.wclap.tar.gz studio.plugincircuit.test.${name} ${CMAKE_BINARY_DIR}/editor-window-${name})
			set_tests_properties(editor-window-${name} PROPERTIES TIMEOUT 150 RESOURCE_LOCK display ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/window-home-${name} Jörg 日本") # as tests/ScratchHome.h
		endforeach()
		if (WIN32) # the bridge can't print the other home's name: here it says which file a page asked for in vain
			add_test(NAME editor-window-gain-ascii COMMAND $<TARGET_FILE:plugincircuit-editor-window-test> $<TARGET_FILE:PluginCircuit_clap>
				${TEST_WCLAPS_DIR}/dist/test-gain.wclap.tar.gz studio.plugincircuit.test.gain ${CMAKE_BINARY_DIR}/editor-window-gain-ascii)
			set_tests_properties(editor-window-gain-ascii PROPERTIES TIMEOUT 150 RESOURCE_LOCK display ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/window-home-ascii")
		endif()
	endif()
endif()
if (PLUGINCIRCUIT_BUILD_PLUGIN AND APPLE)
	# opens real windows: needs a logged-in GUI session (label "gui")
	add_executable(plugincircuit-editor-resize-test tests/editor_resize_test.mm)
	target_include_directories(plugincircuit-editor-resize-test PRIVATE ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
	target_link_libraries(plugincircuit-editor-resize-test PRIVATE "-framework Cocoa" "-framework WebKit")
	set_source_files_properties(tests/editor_resize_test.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
	add_dependencies(plugincircuit-editor-resize-test PluginCircuit_clap)
	# a catalog WCLAP with a GUI to exercise the hosted GUI too (needs it cached or the API running)
	set(PLUGINCIRCUIT_TEST_INNER_PLUGIN "" CACHE STRING "Plugin id for the editor resize test's hosted GUI")
	foreach (mode wrapper vst3 async refuse)
		add_test(NAME editor-resize-${mode}
			COMMAND plugincircuit-editor-resize-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap ${mode} "${PLUGINCIRCUIT_TEST_INNER_PLUGIN}")
		set_tests_properties(editor-resize-${mode} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60)
	endforeach()
	# a drag in the Macros view reaches the DAW as gesture begin, values, gesture end, in order (PLAN.md phase 2)
	add_test(NAME ui-gesture COMMAND plugincircuit-editor-resize-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap refuse "" 9) # the script runs ~5 s in
	set_tests_properties(ui-gesture PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 30
		# the core acknowledges the end in the params store (PLAN 2.4); logged, and printed before the DAW's events
		ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/ui-test-home;PLUGINCIRCUIT_UI_JS=const receive = api.receive, acked = (m) => m.kind === 'patch' && m.topic === 'params' && (m.data.ended || []).some((e) => e.target === 'macro' && e.id === 0), x = (api.receive = (m) => (acked(m) && api.command('app.log', { text: 'acked m0' }), receive(m))), y = setTimeout(() => (edit('macro', 0, 0.2, 'begin'), edit('macro', 0, 0.5, 'update'), edit('macro', 0, 0.6, 'end')), 500)"
		PASS_REGULAR_EXPRESSION "acked m0.*daw events: \\[B0 D0=0.2 D0=0.5 D0=0.6 E0\\]")
	# the DAW's notes on the on-screen keyboard (PLAN.md 5.4): the keyboard opens, the DAW plays key 60 at 9.5 s. The
	# page shows the keyboard only for a plugin with note input: one stands in (no catalog here); the core path is real.
	add_test(NAME ui-daw-notes COMMAND plugincircuit-editor-resize-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap wrapper "" 11)
	set_tests_properties(ui-daw-notes PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 30
		ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/ui-test-home;PLUGINCIRCUIT_TEST_DAW_NOTE_AT=9.5;PLUGINCIRCUIT_UI_JS=state.snap.plugin = { id: 'stand.in', name: 'Stand-in', noteInput: true }, showKeyboard(true), setTimeout(() => api.command('app.log', { text: 'daw keys [' + [...document.querySelectorAll('#keys .key.daw')].map((e) => e.dataset.key).join(' ') + ']' }), 2500)"
		PASS_REGULAR_EXPRESSION "daw keys \\[60\\]")
	# what a plugin page can do in our webview (docs/WCLAP_FEATURES.md): the web-features test WCLAP, loaded from its
	# archive (no catalog), its buttons clicked; file panels are cancelled, alerts accepted (PLUGINCIRCUIT_TEST_ACCEPT)
	if (TARGET test-wclaps)
		# the user's clicks in a plugin's own window, against what the plugin changes by itself
		add_executable(plugincircuit-plugin-click-test tests/plugin_click_test.mm ${BREADBOARD_DIR}/tests/TestWindow_mac.mm)
		target_include_directories(plugincircuit-plugin-click-test PRIVATE src ${BREADBOARD_DIR}/src ${BREADBOARD_DIR}/tests)
		target_link_libraries(plugincircuit-plugin-click-test PRIVATE plugincircuit-impl)
		set_source_files_properties(tests/plugin_click_test.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
		add_dependencies(plugincircuit-plugin-click-test test-wclaps)
		add_test(NAME plugin-click COMMAND plugincircuit-plugin-click-test ${TEST_WCLAPS_DIR}/dist)
		set_tests_properties(plugin-click PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60)
		add_test(NAME webview-features COMMAND plugincircuit-editor-resize-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap refuse
			studio.plugincircuit.test.web-features 16)
		set_tests_properties(webview-features PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60
			ENVIRONMENT "PLUGINCIRCUIT_HOME=${CMAKE_BINARY_DIR}/webview-features-home;PLUGINCIRCUIT_API=http://127.0.0.1:9;PLUGINCIRCUIT_AUTOLOAD=studio.plugincircuit.test.web-features;PLUGINCIRCUIT_AUTOLOAD_ARCHIVE=${TEST_WCLAPS_DIR}/dist/test-web-features.wclap.tar.gz;PLUGINCIRCUIT_SNAPSHOT=${CMAKE_BINARY_DIR}/webview-features.png;PLUGINCIRCUIT_TEST_ACCEPT=1;PLUGINCIRCUIT_TEST_CLICKS=copy,download,filepick,file,dialogs"
			PASS_REGULAR_EXPRESSION "modal NSSavePanel \"Save web-features-test.txt\".*modal NSOpenPanel.*copy=ok.*alert=shown. confirm=true. prompt=\"default\"")
	endif()
endif()

# --- libplugincircuit: the C SDK for third-party hosts (MVP step 3) -----------------------------
add_library(plugincircuit STATIC src/sdk/PluginCircuitC.cpp)
target_include_directories(plugincircuit PUBLIC include ${wclap-bridge_SOURCE_DIR}/modules/clap/include)
target_link_libraries(plugincircuit PRIVATE plugincircuit-core)
if (WIN32) # plugincircuit.lib would clash with the CLAP's import library PluginCircuit.lib (file names ignore case)
	set_target_properties(plugincircuit PROPERTIES OUTPUT_NAME libplugincircuit)
endif()
add_executable(plugincircuit-render examples/render.c)
target_link_libraries(plugincircuit-render PRIVATE plugincircuit plugincircuit-core)

if (PLUGINCIRCUIT_BUILD_PLUGIN)
	# the Build view in our window, with the breadboard repo's test host: never shown, no audio device
	add_executable(plugincircuit-build-view-test tests/build_view_test.cpp)
	# not ${BREADBOARD_DIR}/tests: Windows would take its Process.h for the system's <process.h>
	target_include_directories(plugincircuit-build-view-test PRIVATE src ${CHOC_DIR})
	target_link_libraries(plugincircuit-build-view-test PRIVATE clap)
	target_compile_definitions(plugincircuit-build-view-test PRIVATE TEST_BINARY="PluginCircuit" TEST_PLUGIN_ID="studio.plugincircuit.host."
		TEST_HOST="${BREADBOARD_DIR}/tests/TestHost.h" TEST_PROCESS="${BREADBOARD_DIR}/tests/Process.h" TEST_WINDOW="${BREADBOARD_DIR}/tests/TestWindow.h")
	if (APPLE)
		target_sources(plugincircuit-build-view-test PRIVATE ${BREADBOARD_DIR}/tests/TestWindow_mac.mm)
		set_source_files_properties(${BREADBOARD_DIR}/tests/TestWindow_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
		target_link_libraries(plugincircuit-build-view-test PRIVATE "-framework Cocoa" "-framework WebKit")
		set(clap_under_test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.clap)
	elseif (WIN32)
		target_sources(plugincircuit-build-view-test PRIVATE ${BREADBOARD_DIR}/tests/TestWindow_win.cpp)
		set(clap_under_test $<TARGET_FILE:PluginCircuit_clap>)
	else()
		target_sources(plugincircuit-build-view-test PRIVATE ${BREADBOARD_DIR}/tests/TestWindow_linux.cpp)
		target_link_libraries(plugincircuit-build-view-test PRIVATE PkgConfig::PLUGINCIRCUIT_GTK ${CMAKE_DL_LIBS})
		set(clap_under_test $<TARGET_FILE:PluginCircuit_clap>)
	endif()
	add_dependencies(plugincircuit-build-view-test PluginCircuit_clap)
	foreach(kind synth fx midi agent)
		add_test(NAME build-view-${kind} COMMAND ${window_test_display} $<TARGET_FILE:plugincircuit-build-view-test>
			${clap_under_test} ${kind} ${BREADBOARD_DIR}/tests ${CMAKE_BINARY_DIR}/build-view-${kind}.png ${BUN_EXECUTABLE})
		set_tests_properties(build-view-${kind} PROPERTIES TIMEOUT 90 ENVIRONMENT
			"BREADBOARD_TEST_BUN=${BUN_EXECUTABLE};BREADBOARD_TEST_DEVTOOLS=${BREADBOARD_DIR}/tests/devtools.ts")
	endforeach()
endif()

if (APPLE AND PLUGINCIRCUIT_BUILD_PLUGIN)
	add_executable(plugincircuit-au-test ${BREADBOARD_DIR}/tests/au_test.cpp)
	target_link_libraries(plugincircuit-au-test PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
	add_dependencies(plugincircuit-au-test sign-PluginCircuit_auv2)
	add_test(NAME au COMMAND plugincircuit-au-test ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.component PluginCircuit 1 0 2)
	set_tests_properties(au PROPERTIES TIMEOUT 60)
	foreach(suffix clap vst3 component app)
		add_test(NAME signature-${suffix} COMMAND codesign --verify --deep --strict ${CMAKE_BINARY_DIR}/plugins/PluginCircuit.${suffix})
	endforeach()
endif()
