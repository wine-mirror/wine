The Wine development release 12.0-rc1 is now available.

This is the first release candidate for the upcoming Wine 12.0. It
marks the beginning of the yearly code freeze period. Please give this
release a good testing and report any issue that you find, to help us
make the final 12.0 as good as possible.

What's new in this release:
  - Cross-process rendering on macOS OpenGL.
  - Performance improvements in GdiPlus.
  - Support for TCP/IP congestion notifications.
  - Various bug fixes.

The source is available at <https://dl.winehq.org/wine/source/12.0/wine-12.0-rc1.tar.xz>

Binary packages for various distributions will be available
from the respective [download sites][1].

You will find documentation [here][2].

Wine is available thanks to the work of many people.
See the file [AUTHORS][3] for the complete list.

[1]: https://gitlab.winehq.org/wine/wine/-/wikis/Download
[2]: https://gitlab.winehq.org/wine/wine/-/wikis/Documentation
[3]: https://gitlab.winehq.org/wine/wine/-/raw/wine-12.0-rc1/AUTHORS

----------------------------------------------------------------

### Bugs fixed in 12.0-rc1 (total 15):

 - #16096  Background music doesn't work in Anno 1503
 - #40446  WinSCP is missing text in the "About" window
 - #45868  Multiple .NET 4.x applications crash due to shell32.SHGetStockIconInfo lacking support for SHGSI_ICON flag (Windower 5 beta/FF XI tool, Affinity Designer 1.x)
 - #52012  MeshroomCL crashes on unimplemented function vcomp140.dll._vcomp_for_dynamic_init_i8
 - #53155  msys2 cannot be installed under wine
 - #57507  XCOM 2: unable to move soldiers with builtin vcomp120 (unsupported scheduling flags 0x62)
 - #60052  World of Warcraft (WoW, retail) launches with an invisible window when using winewayland
 - #60546  Ys Origin: AVI videos are displayed as four horizontally compressed, grayscale copies
 - #60549  Game (2011) Rage/Rage64.exe fails to launch
 - #60723  LAS X Office 1.4.11 exits at startup: unimplemented function fwpuclnt.dll.WSASetSocketSecurity
 - #60866  Wrong behavior of StrCmpLogicalW()
 - #60880  Unigine Heaven 4.0: severe DX11 performance regression with the Vulkan renderer in new WoW64 on NVIDIA
 - #60883  Several Artifex Mundi games launched through Steam render with shifted and clipped output with EmulateModeset=Y
 - #60903  Guild Wars 2 in-game store crashes in dwrite: NULL dereference in init_font_data() for fonts with zero-length subfamily name records
 - #60912  make install fails to build dlls/msvcr70/libmsvcr70.a

### Changes since 11.23:
```
Adam Bużko (2):
      vcomp: Implement _vcomp_for_dynamic_{init,next}_i8.
      vcomp: Support dynamic scheduling in _vcomp_for_dynamic_init.

Adam Markowski (1):
      po: Update Polish translation.

Aida Jonikienė (1):
      ntdll: Fix wrong loop bound size in version_heuristics().

Akihiro Sagawa (3):
      winegstreamer: Return S_OK from IAMStreamSelect::Enable().
      comctl32/tests: Test size grip visibility in different status bar styles.
      comctl32: Show the size grip when no CCS positions are set for the status bar.

Alex Henrie (6):
      wined3d: Add device information for the RTX PRO 4500 Server Edition.
      include: Remove duplicate ComboBox_LimitText definition.
      include: Remove duplicate IDirectPlay8Peer_EnumHosts definitions.
      mlang: Call ConvertJISJapaneseToUnicode instead of reimplementing it.
      msacm32.drv: Introduce a helper for wodGetPosition and widGetPosition.
      winemac: Print the TRACE only once in macdrv_create_win_data.

Alexandre Julliard (6):
      server: Add a helper function to complete a console ioctl.
      server: Add an ioctl to signal read completion from conhost.
      server: Add an ioctl to retrieve the next console request from conhost.
      server: Use a pseudo-device to open a handle to the device manager.
      conhost: Use the correct size in the read console ioctl.
      makedep: Disable native modules if the native PE arch is disabled.

Alistair Leslie-Hughes (2):
      include: Add WSASetSocketSecurity prototype.
      fwpuclnt: Add WSASetSocketSecurity stub.

Andrey Gusev (1):
      d3drm: Remove redundant NULL check in d3drm_animation2_GetKeys().

Anton Baskanov (5):
      dmime/tests: Add tests for IDirectMusicPerformance::IsPlaying.
      dmime: Implement IDirectMusicPerformance::IsPlaying.
      dmime: Partially implement IDirectMusicPerformance::StopEx.
      dmime: Stop the buffers in wave_track_EndPlay.
      dmime: Reset wave buffer current position before playing it.

Arkadiusz Hiler (2):
      msvcp140_2: Bump the version number to 14.51.
      vcruntime140_1: Bump the version number to 14.51.

Aurimas Fišeras (1):
      po: Update Lithuanian translation.

Brendan McGrath (5):
      quartz/tests: Test source media types when vfw driver returns RGB24.
      quartz: Fix returned media type when vfw driver returns BI_RGB.
      quartz: Use FFmpeg allocated buffers and blit to/from them when needed.
      quartz/tests: Fix copy and paste error.
      quartz: Log a warning rather than error when a buffer is copied.

Brendan Shanks (7):
      winemac: Prefix MetalViewSwapChain and CAContextSwapChain with "Wine".
      winemac: Have macdrv_start_cocoa_app() return a bool.
      winemac: Use a dispatch_semaphore_t rather than NSConditionLock in macdrv_start_cocoa_app().
      winemac: Use a block instead of a runloop source to call run_cocoa_app().
      winemac: Remove traces from CreateDC/CreateCompatibleDC/DeleteDC().
      winemac: Add log traces in WineApplicationController.
      winemac: Add log traces in WineContentView and WineWindow.

Dmitry Timoshkov (6):
      include/msvcrt: Use the legacy null termination behavior in vswprintf() and swprintf() family functions.
      include: Add some compatibility macros.
      include: Add some compatibility macros.
      include: Avoid dependency on __TEXT() macro.
      include: Add __TEXT() macro.
      include: Remove winnt.h dependency on winnt.rh.

Elizabeth Figura (7):
      wined3d: Fix checking for a partial update in wined3d_texture_update_sub_resource().
      wined3d: Read queue->head from the CS with acquire semantics.
      wined3d: Read queue->tail from outside the CS with acquire semantics.
      Revert "ddraw: Only perform the screen resolution changing tests in interactive mode.".
      d3d11/tests: Add many more tests for shared resources.
      d3d10core/tests: Test shared resources.
      d3d9/tests: Add preliminary tests for shared resources.

Elvin Hayatov (1):
      winemac.drv: Add GCMouse raw input support.

Farzam Fallahy (1):
      setupapi: Don't retry missing source files forever in SetupCopyOEMInf().

Georg Lehmann (1):
      winevulkan: Update to VK spec version 1.4.370.

Géza Búza (2):
      shell32/tests: Test the attributes of drives in My Computer.
      shell32: Report SFGAO_CANRENAME for drives.

Hans Leidekker (3):
      kernelbase: Add a message string for WSAEWOULDBLOCK.
      comdlg32: Clear filename field before sending CDN_FOLDERCHANGE notification.
      winhttp: Also remove Content-Length from raw headers when starting a compressed stream.

Henri Verbeet (2):
      d3d10/tests: Allow create_device() to fail in test_stateblock().
      d3d11/tests: Skip test_video_support() when no device can be created.

Ivan Ivlev (3):
      user32/tests: Test invalid bitmap handles in SetMenuItemBitmaps.
      user32/tests: Test invalid checkmark handles in SetMenuItemInfo.
      win32u: Validate checkmark bitmap handles in NtUserSetMenuItemInfo.

Jacek Caban (1):
      ntdll: Factor out set_frame_pc.

Jeff Smith (2):
      include: Add d2d1svg.idl (Document and Element).
      d2d1: Add basic CreateSvgDocument implementation.

Johann Frei (2):
      d2d1/tests: Add test for unit mode on DIPS and PIXELS.
      d2d1: Check unit mode for brush type image and bitmap.

Marc-Aurel Zent (7):
      win32u: Don't iterate over devices_egl if EGL is not supported.
      winemac: Copy monitor EDID only in macdrv_UpdateDisplayDevices.
      start: Delay import of shell32 and user32.
      plugplay: Delay import of user32.
      hidclass.sys: Do not call GetProcessWindowStation().
      win32u: Load fonts via CTFontManagerCopyAvailableFontURLs() on macOS.
      win32u: Map font data only once for all unix faces.

Matteo Bruni (4):
      winex11: Print the error code in the synchronous error trace.
      win32u: Get rid of redundant hkl variable.
      winex11: Fix entry order in the layout_ids[] table.
      winex11: Assign an entry to XK_Sys_Req in init_default_keyc2scan.

Michele Dionisio (3):
      ntdll: Accept interface indices in multicast socket options.
      ntdll: Allow querying IPV6_V6ONLY on IPv4 sockets.
      ws2_32: Implement SIO_TCP_INITIAL_RTO.

Nikolay Sivov (10):
      d3d11: Fix array size normalization for 1D arrays.
      d3d11: Fix a typo in a message format.
      d3d11: Return correct device pointer from ID3D11VideoDecoder::GetDevice().
      dwrite/shape: Make sure script and language indices are always initialized.
      dwrite/opentype: Do not attempt to access null-length name records.
      dwrite: Use name ID 1 in case of missing subfamily names.
      dwrite: Simplify stretch value names array initialization.
      dwrite: Simplify GetRenderingMode().
      d2d1: Render with original geometry in DrawGeometryRealization().
      winhttp/tests: Fix raw headers check.

Paul Gofman (7):
      server: Use TCP_USER_TIMEOUT instead of TCP_SYNCNT.
      ws2_32/tests: Test UDP_SEND_MSG_SIZE socket option and control message.
      ws2_32: Implement UDP_SEND_MSG_SIZE socket option.
      ws2_32: Pass control message data from WSASendMsg().
      ntdll: Support UDP_SEND_MSG_SIZE control message in sock_ioctl_send().
      ntdll: Implement IP_ECN control message.
      ntdll: Implement IPV6_ECN control message.

Piotr Caban (1):
      server: Avoid mmap() failures when mapping files with PROT_EXEC on macOS.

Rémi Bernon (29):
      server: Restore missing get_fd op for d3dkmt_sync objects.
      win32u: Keep a pointer to the D3DKMT allocations resource.
      win32u: Add a D3DKMTEscape call to get an object fd and its metadata.
      winemac.drv: Send mouse input directly.
      ntdll: Keep clients wineserver mach port alive.
      ntdll: Split init_wineserver_port into send_mach_port helper.
      server: Print some debug traces when receiving a mach port.
      server: Wait for the process initial mach port to arrive.
      ntdll: Send port object handle and tid with wineserver port.
      server: Support receiving mach ports from the clients.
      server: Rename process trace_data to correctly typed process_port.
      win32u: Split update of drawable swap interval into a separate helper.
      win32u: Split drawable size update into a separate helper.
      win32u: Resize framebuffer surface and its target at the same time.
      winewayland: Fix some Chinese Xkb layout / LANGID mapping.
      winex11: Fix some Chinese Xkb layout / LANGID mapping.
      winex11: Remove duplicate entries from init_default_keyc2scan keysym_map.
      winex11: Use an indexed keysym array in init_default_keyc2scan.
      winex11: Allow extra scancodes to be mapped in init_default_keyc2scan.
      opengl32/tests: Avoid crashing if glGetFramebufferParameteriv is missing.
      win32u: Add a driver entry to create a D3DKMT resource.
      winemac: Implement CreateD3DKMTResource by allocating an IOSurface.
      ntdll: Send an extra port to wineserver for sending ports back.
      server: Add a request to query mach port associated with an handle.
      ntdll: Support receiving a mach port from an object handle.
      winemac: Support importing OpenGL texture from IOSurface mach port.
      server: Return 1 from is_window_visible for visible desktop windows.
      server: Pass window pointer to is_window_visible and is_window_transparent.
      server: Restore calls to is_window_visible instead of is_visible.

Shaun Ren (2):
      crypt32/tests: Test cert engine creation with hExclusiveRoot using CERT_CHAIN_ENGINE_CONFIG_NO_EXCLUSIVE_FLAGS.
      crypt32: Use hExclusiveRoot in CERT_CHAIN_ENGINE_CONFIG without dwExclusiveFlags.

Stefan Dösinger (3):
      d3d11/tests: Essentially disable the swapchain readback test.
      d3d10core/tests: Port test_srgb_copy from d3d11.
      d3d10core/tests: Update test_swapchain_formats() from d3d11.

Vibhav Pant (4):
      msxml6/tests: Add tests for IXmlDocumentStatics.
      msxml6/tests: Add a minimal test for CreateAttributeNS().
      gdiplus: Perform final alpha calculation and premultiplication in one pass in SOFTWARE_GdipFillPathAntialiased.
      gdiplus: Add fast path for drawing to HDC-backed graphics context in SOFTWARE_GdipFillPathAntialiased.

Vitaly Lipatov (3):
      gdiplus: Implement GdipSetPenUnit.
      gdiplus: Add a stub for GdipGetEncoderParameterList.
      gdiplus: Implement GdipGetCustomLineCapStrokeCaps.

Yaroslav Osipov (6):
      msi: Remove excess string buffer space in MsiConfigureProductExW().
      d2d1: Add Atlas effect stub.
      d2d1: Add Tile effect stub.
      msi/tests: Add tests for patch transform version validation.
      msi: Fix patch version validation in check_transform_applicable().
      msi/tests: Add a test for applying a cumulative patch.

Zhiyi Zhang (1):
      dwrite: Add more fallback fonts for CJK ranges.
```
