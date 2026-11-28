cmake_minimum_required(VERSION 3.5)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please set the VITASDK environment variable (https://vitasdk.org)")
  endif()
endif()

project(KickVita C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "KickVita")
set(VITA_TITLEID  "KIKV00001")
set(VITA_VERSION  "01.40")
set(APP_VERSION   "v1.4.0")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O2 -std=gnu99 -Wno-format-truncation -Wno-unused-function")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--defsym=__sce_headroom=0x4000")

set(VI ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vitaiptv)
file(GLOB MBEDTLS_SRC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/library/*.c)

add_executable(${PROJECT_NAME}.elf
  src/main.c
  src/data.c
  src/views.c
  src/watch.c
  src/gfx.c
  src/images.c
  src/kick.c
  src/chat.c
  src/account.c
  src/setup_server.c
  third_party/qrcodegen/qrcodegen.c
  third_party/cjson/cJSON.c
  # player, HLS, demuxers and TLS client from Vita IPTV (MIT)
  ${VI}/tsplayer.c ${VI}/tsdemux.c ${VI}/mkvdemux.c ${VI}/flvdemux.c ${VI}/hls.c ${VI}/spsfix.c
  ${VI}/curlio.c ${VI}/vod.c ${VI}/srt.c ${VI}/httpio.c ${VI}/player.c ${VI}/mpadec.c ${VI}/a52dec.c
  ${VI}/aac51.c ${VI}/audiofx.c ${VI}/vsurr.c ${VI}/ui.c ${VI}/sharptext.c ${VI}/lang.c
  ${MBEDTLS_SRC}
)
target_include_directories(${PROJECT_NAME}.elf PRIVATE
  src ${VI} third_party/cjson third_party/stb third_party/qrcodegen
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_compile_definitions(${PROJECT_NAME}.elf PRIVATE HAVE_TLS "MBEDTLS_USER_CONFIG_FILE=\"mbedtls_user_config.h\""
  "APP_VERSION=\"${APP_VERSION}\"")
# the third-party code is kept as it is: no warnings from it
set_source_files_properties(${MBEDTLS_SRC} PROPERTIES COMPILE_FLAGS "-w")
file(GLOB VI_SRC ${VI}/*.c)
set_source_files_properties(${VI_SRC} PROPERTIES COMPILE_FLAGS "-w")

target_link_libraries(${PROJECT_NAME}.elf
  vita2d
  webp webpdemux sharpyuv
  freetype png jpeg z m pthread
  SceRtc_stub
  SceAvPlayer_stub SceAudio_stub SceVideodec_stub SceCodecEngine_stub SceAudiodec_stub
  SceNet_stub SceNetCtl_stub SceHttp_stub SceSsl_stub
  SceCtrl_stub SceSysmodule_stub SceDisplay_stub SceGxm_stub SceCommonDialog_stub
  ScePgf_stub ScePvf_stub SceAppUtil_stub ScePower_stub SceAVConfig_stub SceRegistryMgr_stub
  SceAppMgr_stub SceIme_stub SceKernelModulemgr_stub SceTouch_stub
)

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME}.elf)
vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE assets/logo.png assets/logo.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  FILE LICENSE LICENSE.txt
  FILE third_party/vitaiptv/LICENSE licenses/vitaiptv-LICENSE.txt
  FILE third_party/mbedtls/LICENSE licenses/mbedtls-LICENSE.txt
  FILE third_party/cjson/LICENSE licenses/cjson-LICENSE.txt
  FILE third_party/vitaiptv/minimp3.LICENSE licenses/minimp3-LICENSE.txt
  FILE third_party/LICENSE-libwebp.txt licenses/libwebp-LICENSE.txt
  FILE third_party/stb/LICENSE licenses/stb-LICENSE.txt
  FILE third_party/qrcodegen/LICENSE.txt licenses/qrcodegen-LICENSE.txt
  FILE third_party/LICENSE-libjpeg-turbo.md licenses/libjpeg-turbo-LICENSE.md
)
