The Wine development release 12.0-rc2 is now available.

What's new in this release:
  - Bug fixes only, we are in code freeze.

The source is available at <https://dl.winehq.org/wine/source/12.0/wine-12.0-rc2.tar.xz>

Binary packages for various distributions will be available
from the respective [download sites][1].

You will find documentation [here][2].

Wine is available thanks to the work of many people.
See the file [AUTHORS][3] for the complete list.

[1]: https://gitlab.winehq.org/wine/wine/-/wikis/Download
[2]: https://gitlab.winehq.org/wine/wine/-/wikis/Documentation
[3]: https://gitlab.winehq.org/wine/wine/-/raw/wine-12.0-rc2/AUTHORS

----------------------------------------------------------------

### Bugs fixed in 12.0-rc2 (total 29):

 - #32496  Street Fighter X Mega Man : no sound
 - #46716  Multiple applications crash or hang with UTF-16 XML > 8 KiB in builtin xmllite (Utherverse client, cdb 10.0.17763)
 - #54511  Cygwin installer hangs during postprocessing step
 - #54938  MSYS2 Setup stops at 50% (at installing component MSYS2)
 - #55138  msys2/bash.exe: is not able to fork/start another process (cygwin/mintty: silently finishes, fails top open window)
 - #58084  Commit d813ffc3 (ntdll: Align virtual memory allocations to the host page size) breaks Wine in a Rosetta emulated Docker environment
 - #58913  Photoshop CC interface is broken on recent wine dev
 - #59385  Need for Speed: Hot Pursuit 2 (2002) does not render
 - #59395  Tex Murphy: Overseer - Texture corruption/artifacts mid-game
 - #60028  SetupCopyOEMInfW hangs on missing driver package file in unresolved source path
 - #60109  Stubbed performance_StopEx leads to sounds not stopping when they should
 - #60111  plants vs zombies fusion minimize and unminimize window freeze but music works
 - #60473  NCryptEncrypt rejects NCRYPT_PAD_OAEP_FLAG (NTE_NOT_SUPPORTED), NCryptDecrypt is a stub
 - #60481  Observer: System Redux: severely distorted, slow-sounding audio during MP4 playback following the Wine 11.12 resampler changes
 - #60491  bcrypt: implement DES and 3DES encryption (ECB/CBC/CFB) with SymCrypt
 - #60504  x86_64: xmm6-xmm15 come back stale from a system call made while all xmm registers are zero
 - #60520  Microsoft Word 2016 opens some DOCX corrupted (xmllite UTF-8 conversion issue)
 - #60630  Wine cannot be built on Fedora 45
 - #60674  Tesla vs. Lovecraft hangs on a white screen with 100% CPU usage when using its OpenGL renderer
 - #60689  While handling TCM_INSERTITEM in tab control TCN_SELCHANGING/TCN_SELCHANGE is sent
 - #60698  With Qt WebEngine Sandboxing some dialog windows are empty (white) (SteuerSparErklärung SJ 2026)
 - #60708  Wine 11.20 regression: Pirates of the Burning Sea Legacy fails with Alchemy out-of-memory error under traditional WoW64
 - #60785  Mount & Blade series: launcher configuration checkboxes no longer display check marks
 - #60790  Inno Setup 6: Installer window cannot be minimized in Xfce
 - #60802  Destruction Derby 2 and Daytona USA Deluxe cannot read CD audio
 - #60943  msxml3: SAXXMLReader fails on a UTF-8 multibyte character at a 4096-byte read boundary (c00ce504)
 - #60964  winemac.drv: ActivateKeyboardLayout selects the first enabled input source instead of the requested layout
 - #60973  ntdll: direct syscall / int 0x2e from PE code fails with STATUS_ACCESS_VIOLATION on macOS (GSBASE not restored, fault at 0x320)
 - #60978  Executable ASLR causes a crash

### Changes since 12.0-rc1:
```
Alex Henrie (1):
      readme: Don't say that Wine runs DOS programs.

Alexandre Julliard (6):
      win32u: Don't require all possible rights for desktop handle.
      server: Don't check desktop access rights to create a window.
      ntoskrnl/tests: Fix subtest dll name.
      ntdll: Add missing leave_handler calls on signal return.
      ntdll: Save the SSE register state if xsavec didn't.
      server: Check for valid relocation directory to relocate a binary.

Alistair Leslie-Hughes (1):
      actxprxy: Fix IEnumObjects_Next_* strace.

Anton Baskanov (1):
      dmime/tests: Wait for the segment end instead of stopping it in test_wave_pmsg.

Brendan Shanks (1):
      winegstreamer: Replace sprintf with snprintf to avoid deprecation warnings on macOS.

Claire Tam (1):
      server: Don't deallocate uninitialized mach ports when creating a thread.

Elizabeth Figura (6):
      wined3d: Check both texture ckey flags in texture_binding_might_invalidate_fs_settings().
      ntoskrnl: Fill the desired access for IRP_MJ_CREATE.
      server: Map access before passing it to IRP_MJ_CREATE.
      mountmgr: Use write access when appropriate in cdrom_open().
      mountmgr: Zero-initialize the cdrom struct.
      ntoskrnl/tests: Fix access flag tests to not conflict with each other.

Eric Pouech (1):
      winedbg: Fix partial read detection in gdb proxy mode.

Farzam Fallahy (2):
      include: Add socket state notification definitions.
      ws2_32/tests: Add tests for ProcessSocketNotifications().

Hans Leidekker (1):
      winhttp: Restore default infinite response timeout.

Jeff Smith (6):
      d2d1/tests: Test SVG document QI and GetFactory.
      d2d1/tests: Test SVG document root.
      d2d1/tests: Test SVG element tag names.
      d2d1/tests: Test creating and removing child SVG elements.
      gdiplus/tests: Provide enough image data for all PNG color formats.
      gdiplus: Return correct pixel format for 48-bit PNG.

Marc-Aurel Zent (1):
      winemac: Fix layout selection in macdrv_ActivateKeyboardLayout.

Nikolay Sivov (7):
      comctl32/tab: Block notifications during TCM_INSERTITEM.
      msxml3/sax: Fix multibyte UTF-8 sequences handling.
      propsys/tests: Fix a test failure on Windows.
      wpnapps/tests: Try to skip some tests on Windows.
      xmllite/reader: Fix multibyte UTF-8 sequences handling.
      xmllite/reader: Fix encoded buffer shrinking.
      xmllite/reader: Shrink raw buffer for all encodings.

Paul Gofman (1):
      opengl32: Get WOW64 teb in wow64_thread_detach().

Ryan Houdek (1):
      ntdll: Fix CPU core count limitation.

Rémi Bernon (18):
      user32/tests: Add some builtin classes (Get|Set)Window(Long|Word) tests.
      win32u: Allow (Get|Set)WindowWord on internal state for buttons.
      opengl32: Use the manual wrapper for glGetHandleARB.
      opengl32: Fix and use the manual wrapper for glGetAttachedObjectsARB.
      opengl32: Fix and use the manual wrapper for glGetAttachedShaders.
      mfreadwrite/reader: Split processor transform creation into a separate helper.
      mfreadwrite/reader: Avoid leaking transform input media type.
      mf/topology_loader: Avoid propagating dependent audio media type attributes.
      mfreadwrite/reader: Avoid propagating dependent audio media type attributes.
      win32u: Make another window foreground before sending SC_MINIMIZE.
      win32u: Avoid activating owned windows when host WM minimizes a window.
      win32u: Add some traces to NtUserUpdateLayeredWindow.
      win32u: Ignore pixel format on ULW layered windows for client clipping.
      win32u: Keep track of toplevel window layered nature in client surfaces.
      winex11: Keep layered window client surfaces entirely offscreen.
      win32u: Move opengl_funcs helper variable to the global scope.
      win32u: Return early from opengl_funcs_init on initialization failure.
      win32u/tests: Add security descriptors tests for D3DKMT resources.

Stefan Dösinger (2):
      wined3d: Avoid double free of vk_views.
      wined3d: Take current swapchain rotation into account when creating views.

Sveinar Søpler (2):
      server: Release FD object on d3dkmt_sync_destroy.
      server: Skip access checks when creating new named D3DKMT objects.

Tobias Gruetzmacher (3):
      winhttp: Allow setting autologon policy on session.
      winhttp: Allow querying autologon policy.
      winhttp/tests: Add test for autologon policy inheritance.

Vitaly Lipatov (1):
      cmd: Write a line and the buffered text before it with one write.

Yuxuan Shui (3):
      d3dx9_36/tests: Fix some CTAB sizes.
      wined3d: Fix format info of R8G8_B8G8 and G8R8_G8B8.
      d3dx9_36: Fix wrong bpp for R8G8_B8G8 and G8R8_G8B8.
```
