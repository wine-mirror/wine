The Wine development release 12.0-rc3 is now available.

What's new in this release:
  - Bug fixes only, we are in code freeze.

The source is available at <https://dl.winehq.org/wine/source/12.0/wine-12.0-rc3.tar.xz>

Binary packages for various distributions will be available
from the respective [download sites][1].

You will find documentation [here][2].

Wine is available thanks to the work of many people.
See the file [AUTHORS][3] for the complete list.

[1]: https://gitlab.winehq.org/wine/wine/-/wikis/Download
[2]: https://gitlab.winehq.org/wine/wine/-/wikis/Documentation
[3]: https://gitlab.winehq.org/wine/wine/-/raw/wine-12.0-rc3/AUTHORS

----------------------------------------------------------------

### Bugs fixed in 12.0-rc3 (total 50):

 - #10845  Application Menu doesn't work in Propellerhead Reason
 - #15949  MSYS does not integrate with MinGW install correctly
 - #16968  environment variables not passed across to commands that are run with popen
 - #17124  MSYS 1.0 installer doesn't create console window for interactive postinstall batch file
 - #32449  Quantum GIS Lisboa 1.8.x fails to run (broken 'for' loop processing causes .bat files for setting up Python environment not run)
 - #33711  GetModuleFileNameA returns "UNC\server\share\application.exe"
 - #35424  tinycc/tcc fails its libtest/abitest
 - #47454  wrong "appearance" of linux ext4 symlink under wine environment - regression
 - #48967  KDE task bar no longer pops up and dialog ok button cannot be selected due to no window containment
 - #49979  EasyCash&Tax Ribbon menu (VS2008 Feature Pack) no longer reacts to mouse clicks on submenu items
 - #50553  SetEnvironmentVariableW function sets last error on deleting non-existent variable
 - #50999  Adobe Creative Cloud can't be installed
 - #52015  Final Fantasy XIV crashes on game startup on wine-6.21
 - #54975  win32u:win32u exits prematurely, leaves child process behind, interferes with windows.globalization:globalization
 - #57547  All HIDRAW devices stop working after pressing extra button on Logitech G903 mouse
 - #57591  Chessbase 17 title bar top is not drawn
 - #57676  Dn-FamiTracker 0.5.1.1: most of instrument editor is blank
 - #57837  game controller unusable
 - #57927  Sony Vegas 13 no longer starts
 - #58076  app window flickers with wine 10.5
 - #58931  d3dx9_*:surface tests read beyond buffer in copy_pixels (ASan)
 - #59237  EGS game (NSFW) not displaying properly (vertical offset when windowed, blank screen when full screen)
 - #59461  Transformers Fall of Cybertron: Regression in WINE causes multiplayer to never load.
 - #59513  winegstreamer fails to link with gstreamer < 1.18
 - #59521  Ubisoft Connect shows a dark window after launching
 - #59915  Two unwind testcases fail on x86_64, with Wine built in MSVC mode
 - #60001  LMMS 1.2.2 SF2 soundfonts do not work in Wine 11.13
 - #60035  InfoCentral 7 freezes after a few operations - solved
 - #60086  Alt+Tab doesn't work in Guild Wars 1
 - #60418  Euro Truck Simulator 2 and American Truck Simulator fail to initialize their native OpenGL renderer when Wine uses the EGL backend through XWayland
 - #60557  Ubisoft Connect starts with a blank window on X11
 - #60563  Kerberos (Negotiate) login to MS SQL Server fails since out-of-process lsass: second InitializeSecurityContext gets empty input token
 - #60583  Cumulus 1.9.4: opening Graphs causes invalid FP operation in GdipWidenPath (11.20 regression)
 - #60850  Hemekonomi: Crash on start with new wow64
 - #60884  Homeworld Remastered Collection launcher is black or invisible after c9afae1540f7
 - #60886  Mad Max: main menu items are missing
 - #60892  ntdll: a PAGE_GUARD page that begins exactly at the thread's StackBase is handled as stack growth (no STATUS_GUARD_PAGE_VIOLATION, StackLimit changes)
 - #60895  e-Racer: keyboard menu navigation and activation are broken with the Wayland driver
 - #60911  WM_NCHITTEST sent from inside CreateWindowEx() (owner hint lookup in apply_window_pos) breaks WinForms apps, e.g. IDEC WindLDR
 - #60926  Deus Ex: Human Revolution Director’s Cut crashes during video playback with the WineD3D Vulkan renderer
 - #60934  IWICFormatConverter does not support GUID_WICPixelFormat8bppAlpha (The Settlers 4: History Edition with S4HD-Patch)
 - #60937  comctl32_v6: SysLink control hangs at 100% CPU in SYSLINK_Render (regression, likely 1e3979fd3c)
 - #60952  Sinking Island: Mouse cursor doesn't move on the opening screen with the X11 driver
 - #60966  winhttp: WinHttpReceiveResponse times out after 21 s although the receive timeout is infinite
 - #60992  No Wine windows appear in 8-bit Xephyr since Wine 11.17
 - #60999  iphlpapi: GetAdaptersInfo() entries are 648 bytes apart in 32-bit code since Wine 11.19 (640 on Windows)
 - #61012  cmd.exe: current directory not restored after a called batch that pushd's without popd (regression in 11.23)
 - #61025  setProperty("SelectionNamespaces") does not handle VT_BSTR|VT_BYREF
 - #61027  Distorted menu in Lazarus
 - #61031  Steam client briefly displays a black window and starts minimized under XWayland with EmulateModeset disabled (X_CopyArea BadMatch errors present)

### Changes since 12.0-rc2:
```
Alexandre Julliard (6):
      include: Avoid time_t type in IP_ADAPTER_INFO.
      ntdll: Fix boundary conditions in is_inside_thread_stack().
      wow64: Set 32-bit segment registers before calling 32-bit callbacks.
      ntdll: Allow setting DS and ES in the wow64 context.
      wow64cpu: Set DS and ES when potentially returning to 16-bit code.
      configure: Check for gst_video_format_info_component for GStreamer.

Alistair Leslie-Hughes (1):
      localspl: Use correct pointer for JOB_INFO data.

Conor McCarthy (5):
      winegstreamer/wm_reader: Free the format block in output_props_Release().
      winegstreamer/wg_parser: Free the desired caps in free_stream().
      winegstreamer/wg_parser: Free the desired caps before replacing them.
      winegstreamer/wg_parser: Free the current caps before replacing them.
      winegstreamer/wg_parser: Free the result caps in autoplug_query_cb().

Daniel Lehman (1):
      cryptbase: Dynamically allocate random buffer using number of CPUs.

Dmitry Timoshkov (10):
      msv1_0: Use correct token buffer index in SpAcceptLsaModeContext().
      lsass: Transfer complete array of SecBuffers in an RPC call.
      secur32/tests: Use more than 1 security buffer in the tests.
      windowscodecs: Add support for converting 32bppRGB to 32bppBGRA.
      windowscodecs: Add support for WICPixelFormat8bppAlpha.
      secur32/tests: Print correct information in traces.
      secur32/tests: Use more than 1 security buffer in Negotiate tests.
      secur32/tests: Add some NTLM tests for InitializeSecurityContext() with missing or empty input token buffer.
      secur32/tests: Add some Negotiate tests for InitializeSecurityContext() with missing or empty input token buffer.
      msv1_0: Ignore input if the token buffer is missing or empty.

Elizabeth Figura (2):
      ntoskrnl: Free the IO_SECURITY_CONTEXT structure.
      ntdll: Free the IOCTL_SCSI_PASS_THROUGH_DIRECT buffer.

Eric Pouech (4):
      cmd/tests: Add tests about current directory environment variables.
      cmd: Let %=c:% be correctly expanded.
      cmd: Always set =c: env variables when changing directory.
      dbghelp/dwarf: Fail against base address selection in debug_loc.

Hans Leidekker (1):
      advapi32/tests: Fix a test failure on Windows.

Jacek Caban (12):
      ntdll/tests: Add a test for JumpTarget handling in __C_specific_handler.
      ntdll/tests: Port __C_specific_handler to ARM64.
      ntdll: Stop at the target __except record when unwinding in __C_specific_handler.
      msvcrt: Stop at the target __except record when unwinding in __C_specific_handler.
      ntdll/tests: Allow xtajit64se.dll and xtajitse.dll for XTA module names.
      ntdll/tests: Use a separate process for process termination notification test.
      ntdll/tests: Open version.dll with FILE_SHARE_READ.
      ntdll/tests: Mark selector tests failing on ARM64 Wine as todo.
      ntdll/tests: Remove todo_wine from a succeeding test.
      ntdll/tests: Mark tests failing with FEX as todo_wine.
      ntdll/tests: Port test_set_live_context to ARM64.
      ntdll: Don't zero high FP registers when the server context doesn't include them.

Joel Holdsworth (1):
      winex11: Check XInput2 availability before clearing clipping events.

Marc-Aurel Zent (3):
      imm32: Return FALSE in ImeProcessKey for closed IME contexts.
      server: Don't return an error when thread_get_inflight_mach_port() succeeds.
      server: Verify the sender of incoming Mach messages with audit tokens.

Nikolay Sivov (9):
      msxml3/tests: Add more setProperty() tests.
      msxml3: Properly convert to VT_BSTR in setProperty(SelectionNamespaces).
      msxml3/tests: Add some tests for srcText property.
      msxml3/saxreader: Only capture error state on failure.
      msxml3/saxreader: Add internal interface to return parsing error source text.
      msxml3/parseerror: Duplicate error strings at the callee.
      msxml3: Add a helper to parse and attach resulting tree.
      msxml3: Propagate error source text to the DOM.
      msxml3: Use error source text in parse error instances.

Paul Gofman (1):
      wininet: Always set last error in InternetGetConnectedStateExW().

Piotr Caban (2):
      server: Avoid overflow in timeout_to_abstime.
      nls: Fix az-Arab sortlocale.

Rémi Bernon (8):
      winex11: Use offscreen rendering for other process windows.
      win32u: Use the FBO surface when format doesn't match default visual depth.
      win32u: Use the toplevel window as owner hint for child windows.
      winex11: Take the X11 input focus if the window is already foreground.
      Revert "win32u: Use NtUserDrawMenuBarTemp to recompute menu bar height."
      win32u: Actually use the framebuffer surface on visual mismatch.
      winex11: Avoid a crash if keyboard layout variant is NULL.
      server: Only wait for other thread with non-internal messages.

Vitaly Lipatov (7):
      po: Fix Latin and Cyrillic letter mix-ups in the Russian translation.
      po: Restore keyboard accelerators in the Russian translation.
      wine.desktop: Update Russian translation.
      po: Translate missing strings in the Russian translation.
      po: Fix mistranslated strings in the Russian translation.
      po: Unify terminology in the Russian translation.
      po: Fix grammar and typos in the Russian translation.

Yuxuan Shui (2):
      windows.devices.bluetooth/tests: Prevent double deletion of str.
      mf/tests: Fix use-after-free of sampler grabber callback.

Zhiyi Zhang (1):
      comctl32_v6/syslink: Skip the rest of unfitted characters for a DOC_ITEM in SYSLINK_Render().
```
