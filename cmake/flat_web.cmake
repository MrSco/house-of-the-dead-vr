# The flat app in a browser (docs/web.md): hotdvr.js and hotdvr.wasm, WebAssembly with threads (SharedArrayBuffer:
# the page is served cross-origin isolated) drawing through WebGL 2, beside the page that loads it
# (src/flat/web/shell: index.html, app.js, the AudioWorklet). Built with Emscripten by scripts/build_web.py, which
# fetches the voice libraries into third_party/quest as the other builds do.
# The game (arcade_core) with the shared C (src/core), the flat shell (src/flat) with the browser's front end, online
# play (src/net, its datagrams over WebSockets to a UDP bridge: net_sock_web.c), voice chat and its libraries, the
# browser platform (src/platform/web, posix.c).
set(M2_TP ${CMAKE_SOURCE_DIR}/third_party/quest)
set(M2_OPUS ${M2_TP}/opus-1.5.2)
set(M2_SPEEX ${M2_TP}/speexdsp-1.2.1)
set(M2_RNN ${M2_TP}/rnnoise-0.2)
if(NOT (EXISTS ${M2_OPUS}/CMakeLists.txt AND EXISTS ${M2_SPEEX}/include/speex/speexdsp_config_types.h AND EXISTS ${M2_RNN}/src/denoise.c))
    message(STATUS "hotdvr (web): no voice libraries in third_party/quest (python scripts/build_web.py fetches them)")
    return()
endif()

set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(${M2_OPUS} ${CMAKE_BINARY_DIR}/opus EXCLUDE_FROM_ALL)
target_compile_options(opus PRIVATE -w)
add_library(m2_speexdsp STATIC ${M2_SPEEX}/libspeexdsp/mdf.c ${M2_SPEEX}/libspeexdsp/fftwrap.c ${M2_SPEEX}/libspeexdsp/smallft.c)
target_compile_definitions(m2_speexdsp PRIVATE FLOATING_POINT USE_SMALLFT EXPORT=)
target_include_directories(m2_speexdsp PUBLIC ${M2_SPEEX}/include)
target_compile_options(m2_speexdsp PRIVATE -w)
add_library(m2_rnnoise STATIC ${M2_RNN}/src/denoise.c ${M2_RNN}/src/rnn.c ${M2_RNN}/src/pitch.c ${M2_RNN}/src/kiss_fft.c
            ${M2_RNN}/src/celt_lpc.c ${M2_RNN}/src/nnet.c ${M2_RNN}/src/nnet_default.c
            ${M2_RNN}/src/parse_lpcnet_weights.c ${M2_RNN}/src/rnnoise_data.c ${M2_RNN}/src/rnnoise_tables.c)
target_include_directories(m2_rnnoise PUBLIC ${M2_RNN}/include PRIVATE ${M2_RNN}/src ${M2_OPUS}/celt ${M2_OPUS}/include)
target_compile_options(m2_rnnoise PRIVATE -w)

set(M2_WEB_C
    src/flat/web/main_web.c src/flat/flat.c src/flat/flat_app.c src/flat/flat_menu.c src/flat/flat_touch.c
    src/core/host_sdl.c src/core/voice.c src/core/voice_dsp.c src/core/m2_gl.c
    src/core/quest_menu.c src/core/quest_canvas.c src/core/quest_options.c
    src/platform/posix.c src/platform/web/platform_web.c src/net/net_sock_web.c)
add_executable(hotdvr_web ${M2_WEB_C} ${M2_NET_C})
set_target_properties(hotdvr_web PROPERTIES OUTPUT_NAME hotdvr SUFFIX ".js" C_STANDARD 11)
target_include_directories(hotdvr_web PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/src/core ${M2_NET_SRC} ${M2_QUEST_SDL2})
target_compile_definitions(hotdvr_web PRIVATE HOTD_ARCADE HOTD_VOICE)   # (the build's version: the page's build.js)
target_compile_options(hotdvr_web PRIVATE -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers)
set(M2_WEB_EXPORTS _main _malloc _free _web_udp_deliver _web_udp_failed _web_restart _web_visibility _web_page_leaving
    _web_fullscreen_changed _web_join_code _web_room_code)
list(JOIN M2_WEB_EXPORTS "," M2_WEB_EXPORTS)
target_link_libraries(hotdvr_web PRIVATE arcade_core runtime opus m2_speexdsp m2_rnnoise)
target_link_options(hotdvr_web PRIVATE
    # the module: a factory (createHotd) the page calls once the browser passes its checks; main() waits for the ROM set
    -sMODULARIZE=1 -sEXPORT_NAME=createHotd -sINVOKE_RUN=0 -sENVIRONMENT=web,worker -sEXIT_RUNTIME=0
    "-sEXPORTED_FUNCTIONS=${M2_WEB_EXPORTS}"
    -sEXPORTED_RUNTIME_METHODS=FS,IDBFS,ENV,callMain,wasmMemory,addRunDependency,removeRunDependency
    # memory: the game's RAM, its images and the ROM set's files (in memory too), growing as needed
    -sINITIAL_MEMORY=256MB -sMAXIMUM_MEMORY=2GB -sALLOW_MEMORY_GROWTH=1
    # threads: the game, sound out, the microphone, online play (ready before main: the main thread can't wait for one)
    -sPTHREAD_POOL_SIZE=8 -sSTACK_SIZE=2MB -sDEFAULT_PTHREAD_STACK_SIZE=2MB
    # WebGL 2 (OpenGL ES 3.0) and the files folder kept in IndexedDB
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sFULL_ES3=1 -lidbfs.js
    # function names in the stack a crash report carries (the page's crash handler: hotdvr.wasm+0x... (name))
    --profiling-funcs --pre-js ${CMAKE_SOURCE_DIR}/src/flat/web/pre.js)
set_property(TARGET hotdvr_web APPEND PROPERTY LINK_DEPENDS ${CMAKE_SOURCE_DIR}/src/flat/web/pre.js)
# the page beside the module
set(M2_WEB_SHELL ${CMAKE_SOURCE_DIR}/src/flat/web/shell)
add_custom_command(TARGET hotdvr_web POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${M2_WEB_SHELL}/index.html ${M2_WEB_SHELL}/app.js ${M2_WEB_SHELL}/style.css
            ${M2_WEB_SHELL}/audio-worklet.js $<TARGET_FILE_DIR:hotdvr_web>
    VERBATIM)
