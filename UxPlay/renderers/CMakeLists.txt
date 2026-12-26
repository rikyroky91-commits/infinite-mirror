
if (APPLE )
  set( ENV{PKG_CONFIG_PATH} "/Library/FrameWorks/GStreamer.framework/Libraries/pkgconfig" ) # GStreamer.framework, preferred
  set( ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:/usr/local/lib/pkgconfig" ) # Brew or self-installed gstreamer
  set( ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:/opt/homebrew/lib/pkgconfig" ) # Brew, M1/M2 macs  
  set( ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:$ENV{HOMEBREW_PREFIX}/lib/pkgconfig" ) # Brew, using prefix
  set( ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:/opt/local/lib/pkgconfig/" ) # MacPorts
  message( "PKG_CONFIG_PATH (Apple, renderers) = " $ENV{PKG_CONFIG_PATH} )
  find_program( PKG_CONFIG_EXECUTABLE  pkg-config  PATHS /Library/FrameWorks/GStreamer.framework/Commands )
  set(PKG_CONFIG_EXECUTABLE ${PKG_CONFIG_EXECUTABLE} --define-prefix )
else()
  if ( DEFINED ENV{GSTREAMER_ROOT_DIR} )
     if ( EXISTS "$ENV{GSTREAMER_ROOT_DIR}/pkgconfig" )
       message ( STATUS "*** Using GSTREAMER_ROOT_DIR = " $ENV{GSTREAMER_ROOT_DIR} )
       set( ENV{PKG_CONFIG_PATH} "$ENV{GSTREAMER_ROOT_DIR}/pkgconfig:$ENV{PKG_CONFIG_PATH}" )
     endif()
  endif()
  set( ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:/usr/local/lib/pkgconfig" ) # standard location for self-installed gstreamer
endif()

find_package( PkgConfig REQUIRED )
if ( X11_FOUND )
  message (STATUS "Will use X_DISPLAY_FIX" )
  add_definitions( -DX_DISPLAY_FIX )
  pkg_check_modules (GST120 gstreamer-1.0>=1.20)
  if ( GST120_FOUND )
    message( "--   ZOOMFIX will NOT be applied as Gstreamer version is >= 1.20" )
  else()
    message( "--   Failure to find Gstreamer >= 1.20 is NOT an error!" )
    message( "--   ZOOMFIX will be applied as Gstreamer version is < 1.20" )
    add_definitions( -DZOOM_WINDOW_NAME_FIX )
  endif()
endif()


pkg_check_modules(GLIB2 REQUIRED glib-2.0)
if (${GLIB2_VERSION} VERSION_LESS "2.68")
   message(STATUS "GLib2 < 2.68: Need a replacement for g_string_replace")
   add_definitions( -DNEED_G_STRING_REPLACE )   
endif()

pkg_check_modules(GST REQUIRED    gstreamer-1.0>=1.4 
                                  gstreamer-sdp-1.0>=1.4
                                  gstreamer-video-1.0>=1.4
                                  gstreamer-app-1.0>=1.4
)

add_library( renderers
             STATIC
             audio_renderer.c
             video_renderer.c
             mux_renderer.c
             h264_sps.c
             unscale_math.c
             hid_report.c
             im_input.c
             im_live.c
             im_net.c
             nx_source.c )

# Android source: scrcpy's server through adb.exe. Nintendo Switch on a USB cable: WinUSB
if ( WIN32 )
  target_sources( renderers PRIVATE adb_client.c scrcpy_proto.c android_source.c nx_usb.c )
  target_link_libraries( renderers PUBLIC winusb setupapi cfgmgr32 ole32 )
endif()

target_link_libraries ( renderers PUBLIC airplay )

# Infinite Mirror: own Direct3D 12 presenter (imd3d12sink) with DLSS 5, FSR 1 upscaling and FSR 3 frame generation
if ( WIN32 )
  pkg_check_modules( GSTD3D12 gstreamer-d3d12-1.0>=1.26 )
  if ( GSTD3D12_FOUND )
    target_sources( renderers PRIVATE im_sink.cpp im_present.cpp im_window.cpp im_d3d12.cpp im_fsr1.cpp im_framegen.cpp im_motion.cpp
                    im_rtxvsr.cpp im_sharpen.cpp im_unscale.cpp im_hdr.cpp im_dlssnr.cpp im_nrtest.cpp )
    # AMD FSR 1 (MIT): the shader sources are compiled at run time, so embed them as strings
    set( IM_FSR1_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/fsr1 )
    set_property( DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${IM_FSR1_DIR}/ffx_a.h ${IM_FSR1_DIR}/ffx_fsr1.h )
    file( READ ${IM_FSR1_DIR}/ffx_a.h IM_FFX_A )
    file( READ ${IM_FSR1_DIR}/ffx_fsr1.h IM_FFX_FSR1 )
    file( WRITE ${CMAKE_CURRENT_BINARY_DIR}/im_fsr1_src.h
          "static const char kFfxA[] = R\"FFXSRC(${IM_FFX_A})FFXSRC\";\nstatic const char kFfxFsr1[] = R\"FFXSRC(${IM_FFX_FSR1})FFXSRC\";\n" )
    target_include_directories( renderers PRIVATE ${GSTD3D12_INCLUDE_DIRS} ${IM_FSR1_DIR} ${CMAKE_CURRENT_BINARY_DIR}
                                ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/fidelityfx/include )
    target_link_libraries( renderers PUBLIC ${GSTD3D12_LINK_LIBRARIES} d3d12 d3d11 dxgi d3dcompiler winmm )
    target_compile_definitions( renderers PUBLIC HAVE_IM_PRESENTER )
    set_target_properties( renderers PROPERTIES CXX_STANDARD 17 )
  endif()
endif()

# hacks to fix cmake confusion due to links in path with macOS FrameWorks

if( GST_INCLUDE_DIRS MATCHES "/Library/FrameWorks/GStreamer.framework/include" )
  set( GST_INCLUDE_DIRS "/Library/FrameWorks/GStreamer.framework/Headers")
  message( STATUS  "GST_INCLUDE_DIRS" ${GST_INCLUDE_DIRS} )
# fix to use -DGST_MACOS for "Official" GStreamer >= 1.22 packages
  pkg_check_modules ( GST122 gstreamer-1.0>=1.22 )
  if ( GST122_FOUND )
    set( GST_MACOS "1" CACHE STRING "define GST_MACOS in uxplay.cpp" )
  endif()
endif()

# set GST_MACOS for all Apple when GStreamer >= 1.24
if ( APPLE AND NOT GST_MACOS )
  pkg_check_modules ( GST124 gstreamer-1.0>=1.24 )
  if ( GST124_FOUND )
     set( GST_MACOS "1" CACHE STRING "define GST_MACOS in uxplay.cpp" )
   endif()
endif()

target_include_directories ( renderers PUBLIC ${GST_INCLUDE_DIRS} )

if( GST_LIBRARY_DIRS MATCHES "/Library/FrameWorks/GStreamer.framework/lib" )
  set( GST_LIBRARY_DIRS "/Library/FrameWorks/GStreamer.framework/Libraries")
  message( STATUS  "GST_LIBRARY_DIRS" ${GST_LIBRARY_DIRS} )
  target_link_libraries( renderers PUBLIC ${GST_LIBRARIES} )
  if( CMAKE_VERSION VERSION_LESS "3.13" )
    message( FATAL_ERROR "This macOS build needs cmake >= 3.13" )
  endif()
  target_link_directories ( renderers  PUBLIC ${GST_LIBRARY_DIRS} )  
elseif( CMAKE_VERSION VERSION_LESS "3.12" )
  target_link_libraries ( renderers  PUBLIC ${GST_LIBRARIES} )  
else()		  
  target_link_libraries( renderers PUBLIC ${GST_LINK_LIBRARIES} )
endif()



