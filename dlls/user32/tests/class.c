/* Unit test suite for window classes.
 *
 * Copyright 2002 Mike McCormack
 * Copyright 2003 Alexandre Julliard
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>

#include "wine/test.h"
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"
#include "winternl.h"
#include "commctrl.h"

#define NUMCLASSWORDS 4

#define IS_WNDPROC_HANDLE(x) (((ULONG_PTR)(x) >> 16) == (~0u >> 16))

#ifdef __i386__
#define ARCH "x86"
#elif defined __aarch64__ || defined __arm64ec__
#define ARCH "arm64"
#elif defined __x86_64__
#define ARCH "amd64"
#elif defined __arm__
#define ARCH "arm"
#else
#define ARCH "none"
#endif

static const BOOL is_win64 = (sizeof(void *) > sizeof(int));

#define run_in_process( a ) run_in_process_( __FILE__, __LINE__, a )
static void run_in_process_( const char *file, int line, const char *args )
{
    char cmdline[MAX_PATH * 2], test[MAX_PATH], *tmp, **argv;
    STARTUPINFOA startup = {.cb = sizeof(STARTUPINFOA)};
    PROCESS_INFORMATION info = {0};
    const char *name;
    DWORD ret;
    int argc;

    name = file;
    if ((tmp = strrchr( name, '\\' ))) name = tmp;
    if ((tmp = strrchr( name, '/' ))) name = tmp;
    strcpy( test, name );
    if ((tmp = strrchr( test, '.' ))) *tmp = 0;

    argc = winetest_get_mainargs( &argv );
    sprintf( cmdline, "%s %s %s", argv[0], argc > 1 ? argv[1] : test, args );
    ret = CreateProcessA( NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &info );
    ok_(file, line)( ret, "CreateProcessA failed, error %lu\n", GetLastError() );
    if (!ret) return;

    wait_child_process( &info );
}

static const char comctl32_manifest[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
"<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">\n"
"  <assemblyIdentity\n"
"      type=\"win32\"\n"
"      name=\"Wine.User32.Tests\"\n"
"      version=\"1.0.0.0\"\n"
"      processorArchitecture=\"" ARCH "\"\n"
"  />\n"
"<description>Wine comctl32 test suite</description>\n"
"<dependency>\n"
"  <dependentAssembly>\n"
"    <assemblyIdentity\n"
"        type=\"win32\"\n"
"        name=\"microsoft.windows.common-controls\"\n"
"        version=\"6.0.0.0\"\n"
"        processorArchitecture=\"" ARCH "\"\n"
"        publicKeyToken=\"6595b64144ccf1df\"\n"
"        language=\"*\"\n"
"    />\n"
"</dependentAssembly>\n"
"</dependency>\n"
"</assembly>\n";

static LRESULT WINAPI ClassTest_WndProc (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE) return 1;
    return DefWindowProcW (hWnd, msg, wParam, lParam);
}

static LRESULT WINAPI ClassTest_WndProc2 (HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE) return 1;
    return DefWindowProcA (hWnd, msg, wParam, lParam);
}

/***********************************************************************
 */
static void ClassTest(HINSTANCE hInstance, BOOL global)
{
    WNDCLASSW cls, wc;
    static const WCHAR className[] = {'T','e','s','t','C','l','a','s','s',0};
    static const WCHAR winName[]   = {'W','i','n','C','l','a','s','s','T','e','s','t',0};
    WNDCLASSW info;
    ATOM test_atom;
    HWND hTestWnd;
    LONG i;
    WCHAR str[20];
    ATOM classatom;
    HINSTANCE hInstance2;
    BOOL ret;

    cls.style         = CS_HREDRAW | CS_VREDRAW | (global?CS_GLOBALCLASS:0);
    cls.lpfnWndProc   = ClassTest_WndProc;
    cls.cbClsExtra    = NUMCLASSWORDS*sizeof(DWORD);
    cls.cbWndExtra    = 12;
    cls.hInstance     = hInstance;
    cls.hIcon         = LoadIconW (0, (LPWSTR)IDI_APPLICATION);
    cls.hCursor       = LoadCursorW (0, (LPWSTR)IDC_ARROW);
    cls.hbrBackground = GetStockObject (WHITE_BRUSH);
    cls.lpszMenuName  = 0;
    cls.lpszClassName = className;

    classatom=RegisterClassW(&cls);
    if (!classatom && GetLastError()==ERROR_CALL_NOT_IMPLEMENTED)
        return;
    ok(classatom, "failed to register class\n");

    ok(GetClipboardFormatNameW(classatom, str, ARRAY_SIZE(str)) != 0, "atom not found\n");

    ok(!RegisterClassW (&cls),
        "RegisterClass of the same class should fail for the second time\n");

    /* Setup windows */
    hInstance2 = (HINSTANCE)(((ULONG_PTR)hInstance & ~0xffff) | 0xdead);

    hTestWnd = CreateWindowW (className, winName,
       WS_OVERLAPPEDWINDOW + WS_HSCROLL + WS_VSCROLL,
       CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, 0,
       0, hInstance2, 0);
    ok(hTestWnd != 0, "Failed to create window for hInstance %p\n", hInstance2);

    ok((HINSTANCE)GetClassLongPtrA(hTestWnd, GCLP_HMODULE) == hInstance,
       "Wrong GCL instance %p != %p\n",
       (HINSTANCE)GetClassLongPtrA(hTestWnd, GCLP_HMODULE), hInstance);
    ok((HINSTANCE)GetWindowLongPtrA(hTestWnd, GWLP_HINSTANCE) == hInstance2,
       "Wrong GWL instance %p != %p\n",
       (HINSTANCE)GetWindowLongPtrA(hTestWnd, GWLP_HINSTANCE), hInstance2);

    DestroyWindow(hTestWnd);

    ret = GetClassInfoW(hInstance2, className, &info);
    ok(ret, "GetClassInfoW failed: %lu\n", GetLastError());

    hTestWnd = CreateWindowW (className, winName,
       WS_OVERLAPPEDWINDOW + WS_HSCROLL + WS_VSCROLL,
       CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, 0,
       0, hInstance, 0);

    ok(hTestWnd!=0, "Failed to create window\n");

    ok((HINSTANCE)GetClassLongPtrA(hTestWnd, GCLP_HMODULE) == hInstance,
                        "Wrong GCL instance %p/%p\n",
        (HINSTANCE)GetClassLongPtrA(hTestWnd, GCLP_HMODULE), hInstance);
    ok((HINSTANCE)GetWindowLongPtrA(hTestWnd, GWLP_HINSTANCE) == hInstance,
       "Wrong GWL instance %p/%p\n",
        (HINSTANCE)GetWindowLongPtrA(hTestWnd, GWLP_HINSTANCE), hInstance);


    /* test initial values of valid classwords */
    for(i=0; i<NUMCLASSWORDS; i++)
    {
        SetLastError(0);
        ok(!GetClassLongW(hTestWnd,i*sizeof (DWORD)),
            "GetClassLongW initial value nonzero!\n");
        ok(!GetLastError(),
            "GetClassLongW failed!\n");
    }

    if (0)
    {
    /*
     *  GetClassLongW(hTestWnd, NUMCLASSWORDS*sizeof(DWORD))
     *  does not fail on Win 98, though MSDN says it should
     */
    SetLastError(0);
    GetClassLongW(hTestWnd, NUMCLASSWORDS*sizeof(DWORD));
    ok(GetLastError(),
        "GetClassLongW() with invalid offset did not fail\n");
    }

    /* set values of valid class words */
    for(i=0; i<NUMCLASSWORDS; i++)
    {
        SetLastError(0);
        ok(!SetClassLongW(hTestWnd,i*sizeof(DWORD),i+1),
            "GetClassLongW(%ld) initial value nonzero!\n",i);
        ok(!GetLastError(),
            "SetClassLongW(%ld) failed!\n",i);
    }

    /* test values of valid classwords that we set */
    for(i=0; i<NUMCLASSWORDS; i++)
    {
        SetLastError(0);
        ok( (i+1) == GetClassLongW(hTestWnd,i*sizeof (DWORD)),
            "GetClassLongW value doesn't match what was set!\n");
        ok(!GetLastError(),
            "GetClassLongW failed!\n");
    }

    /* check GetClassName */
    i = GetClassNameW(hTestWnd, str, ARRAY_SIZE(str));
    ok(i == lstrlenW(className),
        "GetClassName returned incorrect length\n");
    ok(!lstrcmpW(className,str),
        "GetClassName returned incorrect name for this window's class\n");

    /* check GetClassInfo with our hInstance */
    if((test_atom = GetClassInfoW(hInstance, str, &wc)))
    {
        ok(test_atom == classatom,
            "class atom did not match\n");
        ok(wc.cbClsExtra == cls.cbClsExtra,
            "cbClsExtra did not match\n");
        ok(wc.cbWndExtra == cls.cbWndExtra,
            "cbWndExtra did not match\n");
        ok(wc.hbrBackground == cls.hbrBackground,
            "hbrBackground did not match\n");
        ok(wc.hCursor== cls.hCursor,
            "hCursor did not match\n");
        ok(wc.hInstance== cls.hInstance,
            "hInstance did not match\n");
    }
    else
        ok(FALSE,"GetClassInfo (hinstance) failed!\n");

    /* check GetClassInfo with zero hInstance */
    if(global)
    {
        if((test_atom = GetClassInfoW(0, str, &wc)))
        {
            ok(test_atom == classatom,
                "class atom did not match %x != %x\n", test_atom, classatom);
            ok(wc.cbClsExtra == cls.cbClsExtra,
                "cbClsExtra did not match %x!=%x\n",wc.cbClsExtra,cls.cbClsExtra);
            ok(wc.cbWndExtra == cls.cbWndExtra,
                "cbWndExtra did not match %x!=%x\n",wc.cbWndExtra,cls.cbWndExtra);
            ok(wc.hbrBackground == cls.hbrBackground,
                "hbrBackground did not match %p!=%p\n",wc.hbrBackground,cls.hbrBackground);
            ok(wc.hCursor== cls.hCursor,
                "hCursor did not match %p!=%p\n",wc.hCursor,cls.hCursor);
            ok(!wc.hInstance,
                "hInstance not zero for global class %p\n",wc.hInstance);
        }
        else
            ok(FALSE,"GetClassInfo (0) failed for global class!\n");
    }
    else
    {
        ok(!GetClassInfoW(0, str, &wc),
            "GetClassInfo (0) succeeded for local class!\n");
    }

    ok(!UnregisterClassW(className, hInstance),
        "Unregister class succeeded with window existing\n");

    ok(DestroyWindow(hTestWnd),
        "DestroyWindow() failed!\n");

    ok(UnregisterClassW(className, hInstance),
        "UnregisterClass() failed\n");

    ok(GetClipboardFormatNameW(classatom, str, ARRAY_SIZE(str)) == 0,
        "atom still found\n");
    return;
}

static void check_style( const char *name, int must_exist, UINT style, UINT ignore )
{
    WNDCLASSA wc;

    if (GetClassInfoA( 0, name, &wc ))
    {
        ok( !(~wc.style & style & ~ignore), "System class %s is missing bits %x (%08x/%08x)\n",
            name, ~wc.style & style, wc.style, style );
        ok( !(wc.style & ~style), "System class %s has extra bits %x (%08x/%08x)\n",
            name, wc.style & ~style, wc.style, style );
    }
    else
        ok( !must_exist, "System class %s does not exist\n", name );
}

/* test styles of system classes */
static void test_styles(void)
{
    /* check style bits */
    check_style( "Button",     1, CS_PARENTDC | CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0 );
    check_style( "ComboBox",   1, CS_PARENTDC | CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0 );
    check_style( "Edit",       1, CS_PARENTDC | CS_DBLCLKS, 0 );
    check_style( "ListBox",    1, CS_PARENTDC | CS_DBLCLKS, CS_PARENTDC /*FIXME*/ );
    check_style( "MDIClient",  1, 0, 0 );
    check_style( "ScrollBar",  1, CS_PARENTDC | CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, 0 );
    check_style( "Static",     1, CS_PARENTDC | CS_DBLCLKS, 0 );
    check_style( "ComboLBox",  1, CS_SAVEBITS | CS_DBLCLKS, 0 );
    check_style( "DDEMLEvent", 0, 0, 0 );
    check_style( "Message",    0, 0, 0 );
    check_style( "#32768",     1, CS_DROPSHADOW | CS_SAVEBITS | CS_DBLCLKS, CS_DROPSHADOW );  /* menu */
    check_style( "#32769",     1, CS_DBLCLKS, 0 );  /* desktop */
    check_style( "#32770",     1, CS_SAVEBITS | CS_DBLCLKS, 0 );  /* dialog */
    todo_wine { check_style( "#32771",     1, CS_SAVEBITS | CS_HREDRAW | CS_VREDRAW, 0 ); } /* task switch */
    check_style( "#32772",     1, 0, 0 );  /* icon title */
}

static void check_class_(int line, HINSTANCE inst, const char *name, const char *menu_name)
{
    WNDCLASSA wc;
    UINT atom = GetClassInfoA(inst,name,&wc);
    ok_(__FILE__,line)( atom, "Class %s %p not found\n", name, inst );
    if (atom)
    {
        if (wc.lpszMenuName && menu_name)
            ok_(__FILE__,line)( !strcmp( menu_name, wc.lpszMenuName ),
                                "Wrong name %s/%s for class %s %p\n",
                                wc.lpszMenuName, menu_name, name, inst );
        else
            ok_(__FILE__,line)( !menu_name == !wc.lpszMenuName, "Wrong name %p/%p for class %s %p\n",
                                wc.lpszMenuName, menu_name, name, inst );
    }
}
#define check_class(inst,name,menu) check_class_(__LINE__,inst,name,menu)

static void check_instance_( int line, const char *name, HINSTANCE inst,
                             HINSTANCE info_inst, HINSTANCE gcl_inst )
{
    WNDCLASSA wc;
    HWND hwnd;

    ok_(__FILE__,line)( GetClassInfoA( inst, name, &wc ), "Couldn't find class %s inst %p\n", name, inst );
    ok_(__FILE__,line)( wc.hInstance == info_inst, "Wrong info instance %p/%p for class %s\n",
                        wc.hInstance, info_inst, name );
    hwnd = CreateWindowExA( 0, name, "test_window", 0, 0, 0, 0, 0, 0, 0, inst, 0 );
    ok_(__FILE__,line)( hwnd != NULL, "Couldn't create window for class %s inst %p\n", name, inst );
    ok_(__FILE__,line)( (HINSTANCE)GetClassLongPtrA( hwnd, GCLP_HMODULE ) == gcl_inst,
                        "Wrong GCL instance %p/%p for class %s\n",
        (HINSTANCE)GetClassLongPtrA( hwnd, GCLP_HMODULE ), gcl_inst, name );
    ok_(__FILE__,line)( (HINSTANCE)GetWindowLongPtrA( hwnd, GWLP_HINSTANCE ) == inst,
                        "Wrong GWL instance %p/%p for window %s\n",
        (HINSTANCE)GetWindowLongPtrA( hwnd, GWLP_HINSTANCE ), inst, name );
    ok_(__FILE__,line)(!UnregisterClassA(name, inst),
                       "UnregisterClassA should fail while exists a class window\n");
    ok_(__FILE__,line)(GetLastError() == ERROR_CLASS_HAS_WINDOWS,
                       "GetLastError() should be set to ERROR_CLASS_HAS_WINDOWS not %ld\n", GetLastError());
    DestroyWindow(hwnd);
}
#define check_instance(name,inst,info_inst,gcl_inst) check_instance_(__LINE__,name,inst,info_inst,gcl_inst)

struct class_info
{
    const char *name;
    HINSTANCE inst, info_inst, gcl_inst;
};

static DWORD WINAPI thread_proc(void *param)
{
    struct class_info *class_info = param;

    check_instance(class_info->name, class_info->inst, class_info->info_inst, class_info->gcl_inst);

    return 0;
}

static void check_thread_instance( const char *name, HINSTANCE inst, HINSTANCE info_inst, HINSTANCE gcl_inst )
{
    HANDLE hThread;
    DWORD tid;
    struct class_info class_info;

    class_info.name = name;
    class_info.inst = inst;
    class_info.info_inst = info_inst;
    class_info.gcl_inst = gcl_inst;

    hThread = CreateThread(NULL, 0, thread_proc, &class_info, 0, &tid);
    ok(hThread != NULL, "CreateThread failed, error %ld\n", GetLastError());
    ok(WaitForSingleObject(hThread, INFINITE) == WAIT_OBJECT_0, "WaitForSingleObject failed\n");
    CloseHandle(hThread);
}

/* test various instance parameters */
static void test_instances(void)
{
    WNDCLASSA cls, wc;
    WNDCLASSEXA wcexA;
    HWND hwnd, hwnd2;
    const char *name = "__test__";
    HINSTANCE kernel32 = GetModuleHandleA("kernel32");
    HINSTANCE user32 = GetModuleHandleA("user32");
    HINSTANCE main_module = GetModuleHandleA(NULL);
    HINSTANCE zero_instance = 0;
    DWORD r;
    char buffer[0x10];

    memset( &cls, 0, sizeof(cls) );
    cls.style         = CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc   = ClassTest_WndProc;
    cls.cbClsExtra    = 0;
    cls.cbWndExtra    = 0;
    cls.lpszClassName = name;

    cls.lpszMenuName  = "main_module";
    cls.hInstance = main_module;

    ok( RegisterClassA( &cls ), "Failed to register local class for main module\n" );
    check_class( main_module, name, "main_module" );
    check_instance( name, main_module, main_module, main_module );
    check_thread_instance( name, main_module, main_module, main_module );

    cls.lpszMenuName  = "kernel32";
    cls.hInstance = kernel32;
    ok( RegisterClassA( &cls ), "Failed to register local class for kernel32\n" );
    check_class( kernel32, name, "kernel32" );
    check_class( main_module, name, "main_module" );
    check_instance( name, kernel32, kernel32, kernel32 );
    check_thread_instance( name, kernel32, kernel32, kernel32 );
    ok( UnregisterClassA( name, kernel32 ), "Unregister failed for kernel32\n" );

    ZeroMemory(&wcexA, sizeof(wcexA));
    wcexA.lpfnWndProc = DefWindowProcA;
    wcexA.lpszClassName = "__classex_test__";
    SetLastError(0xdeadbeef);
    wcexA.cbSize = sizeof(wcexA) - 1;
    ok( ((RegisterClassExA( &wcexA ) == 0) && (GetLastError() == ERROR_INVALID_PARAMETER)),
          "Succeeded with invalid number of cbSize bytes\n");
    SetLastError(0xdeadbeef);
    wcexA.cbSize = sizeof(wcexA) + 1;
    ok( ((RegisterClassExA( &wcexA ) == 0) && (GetLastError() == ERROR_INVALID_PARAMETER)),
          "Succeeded with invalid number of cbSize bytes\n");
    SetLastError(0xdeadbeef);
    wcexA.cbSize = sizeof(wcexA);
    ok( RegisterClassExA( &wcexA ), "Failed with valid number of cbSize bytes\n");
    wcexA.cbSize = 0xdeadbeef;
    ok( GetClassInfoExA(main_module, wcexA.lpszClassName, &wcexA), "GetClassInfoEx failed\n");
    ok( wcexA.cbSize == 0xdeadbeef, "GetClassInfoEx returned wrong cbSize value %d\n", wcexA.cbSize);
    UnregisterClassA(wcexA.lpszClassName, main_module);

    /* Bug 2631 - Supplying an invalid number of bytes fails */
    cls.cbClsExtra    = 0;
    cls.cbWndExtra    = -1;
    SetLastError(0xdeadbeef);
    ok( ((RegisterClassA( &cls ) == 0) && (GetLastError() == ERROR_INVALID_PARAMETER)),
          "Failed with invalid number of WndExtra bytes\n");

    cls.cbClsExtra    = -1;
    cls.cbWndExtra    = 0;
    SetLastError(0xdeadbeef);
    ok( ((RegisterClassA( &cls ) == 0) && (GetLastError() == ERROR_INVALID_PARAMETER)),
          "Failed with invalid number of ClsExtra bytes\n");

    cls.cbClsExtra    = -1;
    cls.cbWndExtra    = -1;
    SetLastError(0xdeadbeef);
    ok( ((RegisterClassA( &cls ) == 0) && (GetLastError() == ERROR_INVALID_PARAMETER)),
          "Failed with invalid number of ClsExtra and cbWndExtra bytes\n");

    cls.cbClsExtra    = 0;
    cls.cbWndExtra    = 0;
    SetLastError(0xdeadbeef);

    /* setting global flag doesn't change status of class */
    hwnd = CreateWindowExA( 0, name, "test", 0, 0, 0, 0, 0, 0, 0, main_module, 0 );
    ok( hwnd != 0, "CreateWindow failed error %lu\n", GetLastError());
    SetClassLongA( hwnd, GCL_STYLE, CS_GLOBALCLASS );
    cls.lpszMenuName  = "kernel32";
    cls.hInstance = kernel32;
    ok( RegisterClassA( &cls ), "Failed to register local class for kernel32\n" );
    check_class( kernel32, name, "kernel32" );
    check_class( main_module, name, "main_module" );
    check_instance( name, kernel32, kernel32, kernel32 );
    check_instance( name, main_module, main_module, main_module );
    check_thread_instance( name, kernel32, kernel32, kernel32 );
    check_thread_instance( name, main_module, main_module, main_module );
    ok( UnregisterClassA( name, kernel32 ), "Unregister failed for kernel32\n" );

    /* changing the instance doesn't make it global */
    SetClassLongPtrA( hwnd, GCLP_HMODULE, 0 );
    ok( RegisterClassA( &cls ), "Failed to register local class for kernel32\n" );
    check_class( kernel32, name, "kernel32" );
    check_instance( name, kernel32, kernel32, kernel32 );
    check_thread_instance( name, kernel32, kernel32, kernel32 );
    ok( !GetClassInfoA( 0, name, &wc ), "Class found with null instance\n" );
    ok( UnregisterClassA( name, kernel32 ), "Unregister failed for kernel32\n" );

    /* GetClassInfo with instance 0 finds user32 instance */
    SetClassLongPtrA( hwnd, GCLP_HMODULE, (LONG_PTR)user32 );
    ok( RegisterClassA( &cls ), "Failed to register local class for kernel32\n" );
    if (!GetClassInfoA( 0, name, &wc )) zero_instance = user32; /* instance 0 not supported on wow64 */
    else
    {
        check_instance( name, 0, 0, kernel32 );
        check_thread_instance( name, 0, 0, kernel32 );
    }
    check_class( kernel32, name, "kernel32" );
    check_class( user32, name, "main_module" );
    check_class( zero_instance, name, "main_module" );
    check_instance( name, kernel32, kernel32, kernel32 );
    check_instance( name, user32, zero_instance, user32 );
    check_thread_instance( name, kernel32, kernel32, kernel32 );
    check_thread_instance( name, user32, zero_instance, user32 );
    ok( UnregisterClassA( name, kernel32 ), "Unregister failed for kernel32\n" );

    SetClassLongPtrA( hwnd, GCLP_HMODULE, 0x12345678 );
    ok( RegisterClassA( &cls ), "Failed to register local class for kernel32\n" );
    check_class( kernel32, name, "kernel32" );
    check_class( (HINSTANCE)0x12345678, name, "main_module" );
    check_instance( name, kernel32, kernel32, kernel32 );
    check_instance( name, (HINSTANCE)0x12345678, (HINSTANCE)0x12345678, (HINSTANCE)0x12345678 );
    check_thread_instance( name, kernel32, kernel32, kernel32 );
    check_thread_instance( name, (HINSTANCE)0x12345678, (HINSTANCE)0x12345678, (HINSTANCE)0x12345678 );
    ok( !GetClassInfoA( 0, name, &wc ), "Class found with null instance\n" );

    /* creating a window with instance 0 uses the first class found */
    cls.hInstance = (HINSTANCE)0xdeadbeef;
    cls.lpszMenuName = "deadbeef";
    cls.style = 3;
    ok( RegisterClassA( &cls ), "Failed to register local class for deadbeef\n" );
    hwnd2 = CreateWindowExA( 0, name, "test_window", 0, 0, 0, 0, 0, 0, 0, NULL, 0 );
    ok( GetClassLongPtrA( hwnd2, GCLP_HMODULE ) == 0xdeadbeef,
        "Didn't get deadbeef class for null instance\n" );
    DestroyWindow( hwnd2 );
    ok( UnregisterClassA( name, (HINSTANCE)0xdeadbeef ), "Unregister failed for deadbeef\n" );

    hwnd2 = CreateWindowExA( 0, name, "test_window", 0, 0, 0, 0, 0, 0, 0, NULL, 0 );
    ok( (HINSTANCE)GetClassLongPtrA( hwnd2, GCLP_HMODULE ) == kernel32,
        "Didn't get kernel32 class for null instance\n" );
    DestroyWindow( hwnd2 );

    r = GetClassNameA( hwnd, buffer, 4 );
    ok( r == 3, "expected 3, got %ld\n", r );
    ok( !strcmp( buffer, "__t"), "name wrong: %s\n", buffer );

    ok( UnregisterClassA( name, kernel32 ), "Unregister failed for kernel32\n" );

    hwnd2 = CreateWindowExA( 0, name, "test_window", 0, 0, 0, 0, 0, 0, 0, NULL, 0 );
    ok( GetClassLongPtrA( hwnd2, GCLP_HMODULE ) == 0x12345678,
        "Didn't get 12345678 class for null instance\n" );
    DestroyWindow( hwnd2 );

    SetClassLongPtrA( hwnd, GCLP_HMODULE, (LONG_PTR)main_module );
    DestroyWindow( hwnd );

    /* null handle means the same thing as main module */
    cls.lpszMenuName  = "null";
    cls.hInstance = 0;
    ok( !RegisterClassA( &cls ), "Succeeded registering local class for null instance\n" );
    ok( GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "Wrong error code %ld\n", GetLastError() );
    ok( UnregisterClassA( name, main_module ), "Unregister failed for main module\n" );

    ok( RegisterClassA( &cls ), "Failed to register local class for null instance\n" );
    /* must be found with main module handle */
    check_class( main_module, name, "null" );
    check_instance( name, main_module, main_module, main_module );
    check_thread_instance( name, main_module, main_module, main_module );
    ok( !GetClassInfoA( 0, name, &wc ), "Class found with null instance\n" );
    ok( GetLastError() == ERROR_CLASS_DOES_NOT_EXIST, "Wrong error code %ld\n", GetLastError() );
    ok( UnregisterClassA( name, 0 ), "Unregister failed for null instance\n" );

    /* registering for user32 always fails */
    cls.lpszMenuName = "user32";
    cls.hInstance = user32;
    ok( !RegisterClassA( &cls ), "Succeeded registering local class for user32\n" );
    ok( GetLastError() == ERROR_INVALID_PARAMETER, "Wrong error code %ld\n", GetLastError() );
    cls.style |= CS_GLOBALCLASS;
    ok( !RegisterClassA( &cls ), "Succeeded registering global class for user32\n" );
    ok( GetLastError() == ERROR_INVALID_PARAMETER, "Wrong error code %ld\n", GetLastError() );

    /* unregister is OK though */
    cls.hInstance = main_module;
    ok( RegisterClassA( &cls ), "Failed to register global class for main module\n" );
    ok( UnregisterClassA( name, user32 ), "Unregister failed for user32\n" );

    /* instance doesn't matter for global class */
    cls.style |= CS_GLOBALCLASS;
    cls.lpszMenuName  = "main_module";
    cls.hInstance = main_module;
    ok( RegisterClassA( &cls ), "Failed to register global class for main module\n" );
    cls.lpszMenuName  = "kernel32";
    cls.hInstance = kernel32;
    ok( !RegisterClassA( &cls ), "Succeeded registering local class for kernel32\n" );
    ok( GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "Wrong error code %ld\n", GetLastError() );
    /* even if global flag is cleared */
    hwnd = CreateWindowExA( 0, name, "test", 0, 0, 0, 0, 0, 0, 0, main_module, 0 );
    SetClassLongA( hwnd, GCL_STYLE, 0 );
    ok( !RegisterClassA( &cls ), "Succeeded registering local class for kernel32\n" );
    ok( GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "Wrong error code %ld\n", GetLastError() );

    check_class( main_module, name, "main_module" );
    check_class( kernel32, name, "main_module" );
    check_class( 0, name, "main_module" );
    check_class( (HINSTANCE)0x12345678, name, "main_module" );
    check_instance( name, main_module, main_module, main_module );
    check_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, main_module );
    check_thread_instance( name, main_module, main_module, main_module );
    check_thread_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, main_module );

    /* changing the instance for global class doesn't make much difference */
    SetClassLongPtrA( hwnd, GCLP_HMODULE, 0xdeadbeef );
    check_instance( name, main_module, main_module, (HINSTANCE)0xdeadbeef );
    check_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef );
    check_thread_instance( name, main_module, main_module, (HINSTANCE)0xdeadbeef );
    check_thread_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef );

    DestroyWindow( hwnd );
    ok( UnregisterClassA( name, (HINSTANCE)0x87654321 ), "Unregister failed for main module global\n" );
    ok( !UnregisterClassA( name, (HINSTANCE)0x87654321 ), "Unregister succeeded the second time\n" );
    ok( GetLastError() == ERROR_CLASS_DOES_NOT_EXIST, "Wrong error code %ld\n", GetLastError() );

    cls.hInstance = (HINSTANCE)0x12345678;
    ok( RegisterClassA( &cls ), "Failed to register global class for dummy instance\n" );
    check_instance( name, main_module, main_module, (HINSTANCE)0x12345678 );
    check_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, (HINSTANCE)0x12345678 );
    check_thread_instance( name, main_module, main_module, (HINSTANCE)0x12345678 );
    check_thread_instance( name, (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, (HINSTANCE)0x12345678 );
    ok( UnregisterClassA( name, (HINSTANCE)0x87654321 ), "Unregister failed for main module global\n" );

    /* check system classes */

    /* we cannot register a global class with the name of a system class */
    cls.style |= CS_GLOBALCLASS;
    cls.lpszMenuName  = "button_main_module";
    cls.lpszClassName = "BUTTON";
    cls.hInstance = main_module;
    ok( !RegisterClassA( &cls ), "Succeeded registering global button class for main module\n" );
    ok( GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "Wrong error code %ld\n", GetLastError() );
    cls.hInstance = kernel32;
    ok( !RegisterClassA( &cls ), "Succeeded registering global button class for kernel32\n" );
    ok( GetLastError() == ERROR_CLASS_ALREADY_EXISTS, "Wrong error code %ld\n", GetLastError() );

    /* local class is OK however */
    cls.style &= ~CS_GLOBALCLASS;
    cls.lpszMenuName  = "button_main_module";
    cls.hInstance = main_module;
    ok( RegisterClassA( &cls ), "Failed to register local button class for main module\n" );
    check_class( main_module, "BUTTON", "button_main_module" );
    cls.lpszMenuName  = "button_kernel32";
    cls.hInstance = kernel32;
    ok( RegisterClassA( &cls ), "Failed to register local button class for kernel32\n" );
    check_class( kernel32, "BUTTON", "button_kernel32" );
    check_class( main_module, "BUTTON", "button_main_module" );
    ok( UnregisterClassA( "BUTTON", kernel32 ), "Unregister failed for kernel32 button\n" );
    ok( UnregisterClassA( "BUTTON", main_module ), "Unregister failed for main module button\n" );
    /* GetClassInfo sets instance to passed value for global classes */
    check_instance( "BUTTON", 0, 0, user32 );
    check_instance( "BUTTON", (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, user32 );
    check_instance( "BUTTON", user32, zero_instance, user32 );
    check_thread_instance( "BUTTON", 0, 0, user32 );
    check_thread_instance( "BUTTON", (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, user32 );
    check_thread_instance( "BUTTON", user32, zero_instance, user32 );

    /* we can unregister system classes */
    ok( GetClassInfoA( 0, "BUTTON", &wc ), "Button class not found with null instance\n" );
    ok( GetClassInfoA( kernel32, "BUTTON", &wc ), "Button class not found with kernel32\n" );
    ok( UnregisterClassA( "BUTTON", (HINSTANCE)0x12345678 ), "Failed to unregister button\n" );
    ok( !UnregisterClassA( "BUTTON", (HINSTANCE)0x87654321 ), "Unregistered button a second time\n" );
    ok( GetLastError() == ERROR_CLASS_DOES_NOT_EXIST, "Wrong error code %ld\n", GetLastError() );
    ok( !GetClassInfoA( 0, "BUTTON", &wc ), "Button still exists\n" );
    /* last error not set reliably */

    /* we can change the instance of a system class */
    check_instance( "EDIT", (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, user32 );
    check_thread_instance( "EDIT", (HINSTANCE)0xdeadbeef, (HINSTANCE)0xdeadbeef, user32 );
    hwnd = CreateWindowExA( 0, "EDIT", "test", 0, 0, 0, 0, 0, 0, 0, main_module, 0 );
    SetClassLongPtrA( hwnd, GCLP_HMODULE, 0xdeadbeef );
    check_instance( "EDIT", (HINSTANCE)0x12345678, (HINSTANCE)0x12345678, (HINSTANCE)0xdeadbeef );
    check_thread_instance( "EDIT", (HINSTANCE)0x12345678, (HINSTANCE)0x12345678, (HINSTANCE)0xdeadbeef );
    DestroyWindow(hwnd);
}

static void test_builtinproc(void)
{
    /* Edit behaves differently */
    static const CHAR NORMAL_CLASSES[][10] = {
        "Button",
        "Static",
        "ComboBox",
        "ComboLBox",
        "ListBox",
        "ScrollBar",
        "#32770",  /* dialog */
    };
    static const char classA[] = "deftest";
    static const WCHAR classW[] = {'d','e','f','t','e','s','t',0};
    WCHAR unistring[] = {0x142, 0x40e, 0x3b4, 0};  /* a string that would be destroyed by a W->A->W conversion */
    WNDPROC pDefWindowProcA, pDefWindowProcW;
    WNDPROC oldproc;
    WNDCLASSEXA cls;  /* the memory layout of WNDCLASSEXA and WNDCLASSEXW is the same */
    WCHAR buf[128];
    ATOM atom;
    HWND hwnd;
    unsigned int i;

    pDefWindowProcA = (void *)GetProcAddress(GetModuleHandleA("user32.dll"), "DefWindowProcA");
    pDefWindowProcW = (void *)GetProcAddress(GetModuleHandleA("user32.dll"), "DefWindowProcW");

    /* built-in winproc - window A/W type automatically detected */
    ZeroMemory(&cls, sizeof(cls));
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleA(NULL);
    cls.hbrBackground = GetStockObject (WHITE_BRUSH);
    cls.lpszClassName = classA;
    cls.lpfnWndProc = pDefWindowProcW;
    atom = RegisterClassExA(&cls);

    hwnd = CreateWindowExW(0, classW, unistring, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 680, 260, NULL, NULL, GetModuleHandleW(NULL), 0);
    ok(IsWindowUnicode(hwnd) ||
       broken(!IsWindowUnicode(hwnd)) /* Windows 8 and 10 */,
       "Windows should be Unicode\n");
    SendMessageW(hwnd, WM_GETTEXT, ARRAY_SIZE(buf), (LPARAM)buf);
    if (IsWindowUnicode(hwnd))
        ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");
    else
        ok(memcmp(buf, unistring, sizeof(unistring)) != 0, "WM_GETTEXT invalid return\n");
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)pDefWindowProcA);
    ok(IsWindowUnicode(hwnd), "Windows should have remained Unicode\n");
    if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == (LONG_PTR)pDefWindowProcA)
    {
        /* DefWindowProc isn't magic on wow64 */
        ok(IS_WNDPROC_HANDLE(GetWindowLongPtrA(hwnd, GWLP_WNDPROC)), "Ansi winproc is not a handle\n");
    }
    else
    {
        ok(GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == (LONG_PTR)pDefWindowProcW, "Invalid Unicode winproc\n");
        ok(GetWindowLongPtrA(hwnd, GWLP_WNDPROC) == (LONG_PTR)pDefWindowProcA, "Invalid Ansi winproc\n");
    }
    SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc);
    ok(IsWindowUnicode(hwnd) == FALSE, "SetWindowLongPtrA should have switched window to ANSI\n");

    DestroyWindow(hwnd);
    UnregisterClassA((LPSTR)(DWORD_PTR)atom, GetModuleHandleA(NULL));

    /* custom winproc - the same function can be used as both A and W*/
    ZeroMemory(&cls, sizeof(cls));
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleA(NULL);
    cls.hbrBackground = GetStockObject (WHITE_BRUSH);
    cls.lpszClassName = classA;
    cls.lpfnWndProc = ClassTest_WndProc2;
    atom = RegisterClassExA(&cls);

    hwnd = CreateWindowExW(0, classW, NULL, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 680, 260, NULL, NULL, GetModuleHandleA(NULL), 0);
    ok(IsWindowUnicode(hwnd) == FALSE, "Window should be ANSI\n");
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc);
    ok(IsWindowUnicode(hwnd), "SetWindowLongPtrW should have changed window to Unicode\n");
    SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc);
    ok(IsWindowUnicode(hwnd) == FALSE, "SetWindowLongPtrA should have changed window to ANSI\n");

    DestroyWindow(hwnd);
    UnregisterClassA((LPSTR)(DWORD_PTR)atom, GetModuleHandleA(NULL));

    /* For most of the builtin controls both GetWindowLongPtrA and W returns a pointer that is executed directly
     * by CallWindowProcA/W */
    for (i = 0; i < ARRAY_SIZE(NORMAL_CLASSES); i++)
    {
        WNDPROC procA, procW;
        hwnd = CreateWindowExA(0, NORMAL_CLASSES[i], classA, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 680, 260,
            NULL, NULL, NULL, 0);
        ok(hwnd != NULL, "Couldn't create window of class %s\n", NORMAL_CLASSES[i]);
        SetWindowTextA(hwnd, classA);  /* ComboBox needs this */
        procA = (WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC);
        procW = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        ok(!IS_WNDPROC_HANDLE(procA), "procA should not be a handle for %s (%p)\n", NORMAL_CLASSES[i], procA);
        ok(!IS_WNDPROC_HANDLE(procW), "procW should not be a handle for %s (%p)\n", NORMAL_CLASSES[i], procW);
        CallWindowProcA(procA, hwnd, WM_GETTEXT, 120, (LPARAM)buf);
        ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT A/A invalid return for class %s\n", NORMAL_CLASSES[i]);
        CallWindowProcA(procW, hwnd, WM_GETTEXT, 120, (LPARAM)buf);
        ok(memcmp(buf, classW, sizeof(classW)) == 0, "WM_GETTEXT A/W invalid return for class %s\n", NORMAL_CLASSES[i]);
        CallWindowProcW(procA, hwnd, WM_GETTEXT, 120, (LPARAM)buf);
        ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT W/A invalid return for class %s\n", NORMAL_CLASSES[i]);
        CallWindowProcW(procW, hwnd, WM_GETTEXT, 120, (LPARAM)buf);
        ok(memcmp(buf, classW, sizeof(classW)) == 0, "WM_GETTEXT W/W invalid return for class %s\n", NORMAL_CLASSES[i]);

        oldproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc);
        ok(IS_WNDPROC_HANDLE(oldproc) == FALSE, "Class %s shouldn't return a handle\n", NORMAL_CLASSES[i]);
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)oldproc);
        DestroyWindow(hwnd);
    }

    /* Edit controls are special - they return a wndproc handle when GetWindowLongPtr is called with a different A/W.
     * On the other hand there is no W->A->W conversion so this control is treated specially. */
    hwnd = CreateWindowW(WC_EDITW, unistring, WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 680, 260, NULL, NULL, NULL, 0);
    /* GetClassLongPtr returns that both the Unicode and ANSI wndproc */
    ok(IS_WNDPROC_HANDLE(GetClassLongPtrA(hwnd, GCLP_WNDPROC)) == FALSE, "Edit control class should have a Unicode wndproc\n");
    ok(IS_WNDPROC_HANDLE(GetClassLongPtrW(hwnd, GCLP_WNDPROC)) == FALSE, "Edit control class should have a ANSI wndproc\n");
    /* But GetWindowLongPtr returns only a handle for the ANSI one */
    ok(IS_WNDPROC_HANDLE(GetWindowLongPtrA(hwnd, GWLP_WNDPROC)), "Edit control should return a wndproc handle\n");
    ok(!IS_WNDPROC_HANDLE(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)), "Edit control shouldn't return a W wndproc handle\n");
    CallWindowProcW((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcA((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcW((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");

    SetWindowTextW(hwnd, classW);
    CallWindowProcA((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");

    oldproc = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc2);
    /* SetWindowLongPtr returns a wndproc handle - like GetWindowLongPtr */
    ok(IS_WNDPROC_HANDLE(oldproc), "Edit control should return a wndproc handle\n");
    ok(IsWindowUnicode(hwnd) == FALSE, "SetWindowLongPtrA should have changed window to ANSI\n");
    SetWindowTextA(hwnd, classA);  /* Windows resets the title to WideStringToMultiByte(unistring) */
    memset(buf, 0, sizeof(buf));
    CallWindowProcA((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcA((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcW((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");

    CallWindowProcW((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classW, sizeof(classW)) == 0, "WM_GETTEXT invalid return\n");

    SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)oldproc);

    DestroyWindow(hwnd);

    hwnd = CreateWindowA(WC_EDITA, classA, WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, 680, 260, NULL, NULL, NULL, 0);

    /* GetClassLongPtr returns that both the Unicode and ANSI wndproc */
    ok(!IS_WNDPROC_HANDLE(GetClassLongPtrA(hwnd, GCLP_WNDPROC)), "Edit control class should have a Unicode wndproc\n");
    ok(!IS_WNDPROC_HANDLE(GetClassLongPtrW(hwnd, GCLP_WNDPROC)), "Edit control class should have a ANSI wndproc\n");
    /* But GetWindowLongPtr returns only a handle for the Unicode one */
    ok(!IS_WNDPROC_HANDLE(GetWindowLongPtrA(hwnd, GWLP_WNDPROC)), "Edit control shouldn't return an A wndproc handle\n");
    ok(IS_WNDPROC_HANDLE(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)), "Edit control should return a wndproc handle\n");
    CallWindowProcA((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcA((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcW((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");

    CallWindowProcW((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classW, sizeof(classW)) == 0, "WM_GETTEXT invalid return\n");

    oldproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)ClassTest_WndProc);
    SetWindowTextW(hwnd, unistring);
    CallWindowProcW((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcA((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");
    CallWindowProcW((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, unistring, sizeof(unistring)) == 0, "WM_GETTEXT invalid return\n");

    SetWindowTextW(hwnd, classW);
    CallWindowProcA((WNDPROC)GetWindowLongPtrA(hwnd, GWLP_WNDPROC), hwnd, WM_GETTEXT, 120, (LPARAM)buf);
    ok(memcmp(buf, classA, sizeof(classA)) == 0, "WM_GETTEXT invalid return\n");

    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)oldproc);

    DestroyWindow(hwnd);
}


static void test_ntdll_wndprocs(void)
{
    static const char *classes[] =
    {
        "ScrollBar",
        "Message",
        "#32768",        /* menu */
        "#32769",        /* desktop */
        "DefWindowProc", /* not a real class */
        "#32772",        /* icon title */
        "??",            /* ?? */
        "Button",
        "ComboBox",
        "ComboLBox",
        "#32770",        /* dialog */
        "Edit",
        "ListBox",
        "MDIClient",
        "Static",
        "IME",
        "Ghost",
    };
    unsigned int i;
    void *procsA[ARRAY_SIZE(classes)] = { NULL };
    void *procsW[ARRAY_SIZE(classes)] = { NULL };
    const UINT64 *ptr_A, *ptr_W, *ptr_workers;
    NTSTATUS (WINAPI *pRtlRetrieveNtUserPfn)(const UINT64**,const UINT64**,const UINT64 **);

    pRtlRetrieveNtUserPfn = (void *)GetProcAddress( GetModuleHandleA("ntdll.dll"), "RtlRetrieveNtUserPfn" );
    if (!pRtlRetrieveNtUserPfn || pRtlRetrieveNtUserPfn( &ptr_A, &ptr_W, &ptr_workers ))
    {
        win_skip( "RtlRetrieveNtUserPfn not supported\n" );
        return;
    }

    for (i = 0; i < ARRAY_SIZE(classes); i++)
    {
        WNDCLASSA wcA;
        WNDCLASSW wcW;
        WCHAR buffer[20];

        MultiByteToWideChar( CP_ACP, 0, classes[i], -1, buffer, ARRAY_SIZE(buffer) );
        if (GetClassInfoA( 0, classes[i], &wcA )) procsA[i] = wcA.lpfnWndProc;
        if (GetClassInfoW( 0, buffer, &wcW )) procsW[i] = wcW.lpfnWndProc;
    }
    procsA[4] = (void *)GetProcAddress(GetModuleHandleA("user32.dll"), "DefWindowProcA");
    procsW[4] = (void *)GetProcAddress(GetModuleHandleA("user32.dll"), "DefWindowProcW");

    if (!is_win64 && ptr_A[0] >> 32)  /* some older versions use 32-bit pointers */
    {
        const void **ptr_A32 = (const void **)ptr_A, **ptr_W32 = (const void **)ptr_W;
        for (i = 0; i < ARRAY_SIZE(procsA); i++)
        {
            ok( !procsA[i] || procsA[i] == ptr_A32[i],
                "wrong ptr A %u %s: %p / %p\n", i, classes[i], procsA[i], ptr_A32[i] );
            ok( !procsW[i] || procsW[i] == ptr_W32[i] ||
                broken(i == 4),  /* DefWindowProcW can be different on wow64 */
                "wrong ptr W %u %s: %p / %p\n", i, classes[i], procsW[i], ptr_W32[i] );
        }
    }
    else
    {
        for (i = 0; i < ARRAY_SIZE(procsA); i++)
        {
            ok( !procsA[i] || (ULONG_PTR)procsA[i] == ptr_A[i],
                "wrong ptr A %u %s: %p / %I64x\n", i, classes[i], procsA[i], ptr_A[i] );
            ok( !procsW[i] || (ULONG_PTR)procsW[i] == ptr_W[i] ||
                broken( !is_win64 && i == 4 ),  /* DefWindowProcW can be different on wow64 */
                "wrong ptr W %u %s: %p / %I64x\n", i, classes[i], procsW[i], ptr_W[i] );
        }
    }
}

static void test_wndproc_forwards(void)
{
    WCHAR path[MAX_PATH];
    HMODULE user32 = GetModuleHandleA( "user32.dll" );
    HANDLE map, file;
    char *base;
    ULONG i, size, *names, *functions;
    WORD *ordinals;
    IMAGE_EXPORT_DIRECTORY *exp;

    /* file on disk contains forwards */

    GetModuleFileNameW( user32, path, ARRAY_SIZE(path) );
    file = CreateFileW( path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, 0 );
    ok( file != INVALID_HANDLE_VALUE, "cannot open %s err %lu\n", debugstr_w(path), GetLastError() );
    map = CreateFileMappingW( file, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, 0 );
    ok( map != NULL, "failed to create mapping %lu\n", GetLastError() );
    base = MapViewOfFile( map, FILE_MAP_READ, 0, 0, 0 );
    ok( base != NULL, "failed to map file %lu\n", GetLastError() );
    exp = RtlImageDirectoryEntryToData( (HMODULE)base, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &size );
    ok( exp != NULL, "no exports\n" );
    functions = (ULONG *)(base + exp->AddressOfFunctions);
    names = (ULONG *)(base + exp->AddressOfNames);
    ordinals = (WORD *)(base + exp->AddressOfNameOrdinals);
    for (i = 0; i < exp->NumberOfNames; i++)
    {
        const char *name = base + names[i];
        const char *forward = base + functions[ordinals[i]];
        if (strcmp( name, "DefDlgProcA" ) &&
            strcmp( name, "DefDlgProcW" ) &&
            strcmp( name, "DefWindowProcA" ) &&
            strcmp( name, "DefWindowProcW" )) continue;

        if (!strcmp( name, "DefDlgProcA" ) && !(forward >= (char *)exp && forward < (char *)exp + size))
        {
            win_skip( "Windows version too old, not using forwards\n" );
            UnmapViewOfFile( base );
            CloseHandle( file );
            CloseHandle( map );
            return;
        }
        ok( forward >= (char *)exp && forward < (char *)exp + size,
            "not a forward %s %lx\n", name, functions[ordinals[i]] );
        ok( !strncmp( forward, "NTDLL.Ntdll", 11 ), "wrong forward %s -> %s\n", name, forward );
    }
    UnmapViewOfFile( base );
    CloseHandle( file );
    CloseHandle( map );

    /* loaded dll is patched to avoid forwards (on 32-bit) */

    base = (char *)user32;
    exp = RtlImageDirectoryEntryToData( (HMODULE)base, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &size );
    ok( exp != NULL, "no exports\n" );
    functions = (ULONG *)(base + exp->AddressOfFunctions);
    names = (ULONG *)(base + exp->AddressOfNames);
    ordinals = (WORD *)(base + exp->AddressOfNameOrdinals);
    for (i = 0; i < exp->NumberOfNames; i++)
    {
        const char *name = base + names[i];
        const char *forward = base + functions[ordinals[i]];
        if (strcmp( name, "DefDlgProcA" ) &&
            strcmp( name, "DefDlgProcW" ) &&
            strcmp( name, "DefWindowProcA" ) &&
            strcmp( name, "DefWindowProcW" )) continue;
        if (is_win64)
        {
            ok( forward >= (char *)exp && forward < (char *)exp + size,
                "not a forward %s %lx\n", name, functions[ordinals[i]] );
            ok( !strncmp( forward, "NTDLL.Ntdll", 11 ), "wrong forward %s -> %s\n", name, forward );
        }
        else
        {
            void *expect = GetProcAddress( user32, name );
            ok( !(forward >= (char *)exp && forward < (char *)exp + size),
                "%s %lx is a forward\n", name, functions[ordinals[i]] );
            ok( forward == expect ||
                broken( !strcmp( name, "DefWindowProcW" )), /* DefWindowProcW can be hooked on first run */
                "wrong function %s %p / %p\n", name, forward, expect );
        }
    }
}


static LRESULT WINAPI TestDlgProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    return DefDlgProcA(hWnd, uMsg, wParam, lParam);
}

static BOOL RegisterTestDialog(HINSTANCE hInstance)
{
    WNDCLASSEXA wcx;
    ATOM atom = 0;

    ZeroMemory(&wcx, sizeof(WNDCLASSEXA));
    wcx.cbSize = sizeof(wcx);
    wcx.lpfnWndProc = TestDlgProc;
    wcx.cbClsExtra = 0;
    wcx.cbWndExtra = DLGWINDOWEXTRA;
    wcx.hInstance = hInstance;
    wcx.hIcon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
    wcx.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wcx.hbrBackground = GetStockObject(WHITE_BRUSH);
    wcx.lpszClassName = "TestDialog";
    wcx.lpszMenuName =  "TestDialog";
    wcx.hIconSm = LoadImageA(hInstance, (LPCSTR)MAKEINTRESOURCE(5), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR);

    atom = RegisterClassExA(&wcx);
    ok(atom != 0, "RegisterClassEx returned 0\n");

    return atom;
}

/* test registering a dialog box created by using the CLASS directive in a
   resource file, then test creating the dialog using CreateDialogParam. */
static void CreateDialogParamTest(HINSTANCE hInstance)
{
    HWND hWndMain;

    if (RegisterTestDialog(hInstance))
    {
        hWndMain = CreateDialogParamA(hInstance, "CLASS_TEST_DIALOG", NULL, 0, 0);
        ok(hWndMain != NULL, "CreateDialogParam returned NULL\n");
        ShowWindow(hWndMain, SW_SHOW);
        DestroyWindow(hWndMain);
    }
}

static const struct
{
    const char name[9];
    int value;
    int value64; /* 64-bit Windows use 64-bit size also for 32-bit applications */
} extra_values[] =
{
    {"#32770",30,30}, /* Dialog */
    {"Edit",6,8},
};

static void test_extra_values(void)
{
    int i;
    for(i = 0; i < ARRAY_SIZE(extra_values); i++)
    {
        WNDCLASSEXA wcx;
        BOOL ret = GetClassInfoExA(NULL,extra_values[i].name,&wcx);

        ok( ret, "GetClassInfo (0) failed for global class %s\n", extra_values[i].name);
        if (!ret) continue;
        ok(extra_values[i].value == wcx.cbWndExtra || extra_values[i].value64 == wcx.cbWndExtra,
           "expected %d, got %d\n", extra_values[i].value, wcx.cbWndExtra);
    }
}

static void test_GetClassInfo(void)
{
    static const WCHAR staticW[] = {'s','t','a','t','i','c',0};
    WNDCLASSA wc;
    WNDCLASSEXA wcx;
    BOOL ret;

    SetLastError(0xdeadbeef);
    ret = GetClassInfoA(0, "static", &wc);
    ok(ret, "GetClassInfoA() error %ld\n", GetLastError());

if (0) { /* crashes under XP */
    SetLastError(0xdeadbeef);
    ret = GetClassInfoA(0, "static", NULL);
    ok(ret, "GetClassInfoA() error %ld\n", GetLastError());

    SetLastError(0xdeadbeef);
    ret = GetClassInfoW(0, staticW, NULL);
    ok(ret, "GetClassInfoW() error %ld\n", GetLastError());
}

    wcx.cbSize = sizeof(wcx);
    SetLastError(0xdeadbeef);
    ret = GetClassInfoExA(0, "static", &wcx);
    ok(ret, "GetClassInfoExA() error %ld\n", GetLastError());

    SetLastError(0xdeadbeef);
    ret = GetClassInfoExA(0, "static", NULL);
    ok(!ret, "GetClassInfoExA() should fail\n");
    ok(GetLastError() == ERROR_NOACCESS ||
       broken(GetLastError() == 0xdeadbeef), /* win9x */
       "expected ERROR_NOACCESS, got %ld\n", GetLastError());

    SetLastError(0xdeadbeef);
    ret = GetClassInfoExW(0, staticW, NULL);
    ok(!ret, "GetClassInfoExW() should fail\n");
    ok(GetLastError() == ERROR_NOACCESS ||
       broken(GetLastError() == 0xdeadbeef) /* NT4 */ ||
       broken(GetLastError() == ERROR_CALL_NOT_IMPLEMENTED), /* win9x */
       "expected ERROR_NOACCESS, got %ld\n", GetLastError());

    wcx.cbSize = 0;
    wcx.lpfnWndProc = NULL;
    SetLastError(0xdeadbeef);
    ret = GetClassInfoExA(0, "static", &wcx);
    ok(ret, "GetClassInfoExA() error %ld\n", GetLastError());
    ok(GetLastError() == 0xdeadbeef, "Unexpected error code %ld\n", GetLastError());
    ok(wcx.cbSize == 0, "expected 0, got %u\n", wcx.cbSize);
    ok(wcx.lpfnWndProc != NULL, "got null proc\n");

    wcx.cbSize = sizeof(wcx) - 1;
    wcx.lpfnWndProc = NULL;
    SetLastError(0xdeadbeef);
    ret = GetClassInfoExA(0, "static", &wcx);
    ok(ret, "GetClassInfoExA() error %ld\n", GetLastError());
    ok(wcx.cbSize == sizeof(wcx) - 1, "expected sizeof(wcx)-1, got %u\n", wcx.cbSize);
    ok(wcx.lpfnWndProc != NULL, "got null proc\n");

    wcx.cbSize = sizeof(wcx) + 1;
    wcx.lpfnWndProc = NULL;
    SetLastError(0xdeadbeef);
    ret = GetClassInfoExA(0, "static", &wcx);
    ok(ret, "GetClassInfoExA() error %ld\n", GetLastError());
    ok(wcx.cbSize == sizeof(wcx) + 1, "expected sizeof(wcx)+1, got %u\n", wcx.cbSize);
    ok(wcx.lpfnWndProc != NULL, "got null proc\n");

    wcx.cbSize = sizeof(wcx);
    ret = GetClassInfoExA(0, "stati", &wcx);
    ok(!ret && GetLastError() == ERROR_CLASS_DOES_NOT_EXIST,
       "GetClassInfoExA() returned %x %ld\n", ret, GetLastError());
}

static void test_icons(void)
{
    WNDCLASSEXW wcex, ret_wcex;
    WCHAR cls_name[] = {'I','c','o','n','T','e','s','t','C','l','a','s','s',0};
    HWND hwnd;
    HINSTANCE hinst = GetModuleHandleW(0);
    HICON hsmicon, hsmallnew;
    ICONINFO icinf;

    memset(&wcex, 0, sizeof wcex);
    wcex.cbSize        = sizeof wcex;
    wcex.lpfnWndProc   = ClassTest_WndProc;
    wcex.hIcon         = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
    wcex.hInstance     = hinst;
    wcex.lpszClassName = cls_name;
    ok(RegisterClassExW(&wcex), "RegisterClassExW returned 0\n");
    hwnd = CreateWindowExW(0, cls_name, NULL, WS_OVERLAPPEDWINDOW,
                        0, 0, 0, 0, NULL, NULL, hinst, 0);
    ok(hwnd != NULL, "Window was not created\n");

    ok(GetClassInfoExW(hinst, cls_name, &ret_wcex), "Class info was not retrieved\n");
    ok(wcex.hIcon == ret_wcex.hIcon, "Icons don't match\n");
    ok(ret_wcex.hIconSm != NULL, "hIconSm should be non-zero handle\n");

    hsmicon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM);
    ok(hsmicon != NULL, "GetClassLong should return non-zero handle\n");

    ok(SendMessageA(hwnd, WM_GETICON, ICON_BIG, 0) == 0,
                    "WM_GETICON with ICON_BIG should not return the class icon\n");
    ok(SendMessageA(hwnd, WM_GETICON, ICON_SMALL, 0) == 0,
                    "WM_GETICON with ICON_SMALL should not return the class icon\n");
    ok(SendMessageA(hwnd, WM_GETICON, ICON_SMALL2, 0) == 0,
                    "WM_GETICON with ICON_SMALL2 should not return the class icon\n");

    hsmallnew = CopyImage(wcex.hIcon, IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                                GetSystemMetrics(SM_CYSMICON), 0);
    ok(!SetClassLongPtrW(hwnd, GCLP_HICONSM, (LONG_PTR)hsmallnew),
                    "Previous hIconSm should be zero\n");
    ok(hsmallnew == (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM),
                    "Should return explicitly assigned small icon\n");
    ok(!GetIconInfo(hsmicon, &icinf), "Previous small icon should be destroyed\n");

    SetClassLongPtrW(hwnd, GCLP_HICONSM, 0);
    hsmicon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM);
    ok( hsmicon != NULL, "GetClassLong should return non-zero handle\n");

    SetClassLongPtrW(hwnd, GCLP_HICON, 0);
    ok(!GetClassLongPtrW(hwnd, GCLP_HICONSM), "GetClassLong should return zero handle\n");

    SetClassLongPtrW(hwnd, GCLP_HICON, (LONG_PTR)LoadIconW(NULL, (LPCWSTR)IDI_QUESTION));
    hsmicon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM);
    ok(hsmicon != NULL, "GetClassLong should return non-zero handle\n");
    UnregisterClassW(cls_name, hinst);
    ok(GetIconInfo(hsmicon, &icinf), "Icon should NOT be destroyed\n");

    DestroyIcon(hsmallnew);
    DestroyWindow(hwnd);
}

static void create_manifest_file(const char *filename, const char *manifest)
{
    WCHAR path[MAX_PATH];
    HANDLE file;
    DWORD size;

    MultiByteToWideChar( CP_ACP, 0, filename, -1, path, MAX_PATH );
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    ok(file != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    WriteFile(file, manifest, strlen(manifest), &size, NULL);
    CloseHandle(file);
}

static HANDLE create_test_actctx(const char *file)
{
    WCHAR path[MAX_PATH];
    ACTCTXW actctx;
    HANDLE handle;

    MultiByteToWideChar(CP_ACP, 0, file, -1, path, MAX_PATH);
    memset(&actctx, 0, sizeof(ACTCTXW));
    actctx.cbSize = sizeof(ACTCTXW);
    actctx.lpSource = path;

    handle = CreateActCtxW(&actctx);
    ok(handle != INVALID_HANDLE_VALUE, "failed to create context, error %lu\n", GetLastError());

    ok(actctx.cbSize == sizeof(actctx), "cbSize=%ld\n", actctx.cbSize);
    ok(actctx.dwFlags == 0, "dwFlags=%ld\n", actctx.dwFlags);
    ok(actctx.lpSource == path, "lpSource=%p\n", actctx.lpSource);
    ok(actctx.wProcessorArchitecture == 0, "wProcessorArchitecture=%d\n", actctx.wProcessorArchitecture);
    ok(actctx.wLangId == 0, "wLangId=%d\n", actctx.wLangId);
    ok(actctx.lpAssemblyDirectory == NULL, "lpAssemblyDirectory=%p\n", actctx.lpAssemblyDirectory);
    ok(actctx.lpResourceName == NULL, "lpResourceName=%p\n", actctx.lpResourceName);
    ok(actctx.lpApplicationName == NULL, "lpApplicationName=%p\n", actctx.lpApplicationName);
    ok(actctx.hModule == NULL, "hModule=%p\n", actctx.hModule);

    return handle;
}
static void test_comctl32_class( const char *name )
{
    WNDCLASSA wcA;
    WNDCLASSW wcW;
    BOOL ret;
    HMODULE module;
    WCHAR nameW[20];
    HWND hwnd;

    if (name[0] == '!')
    {
        char path[MAX_PATH];
        ULONG_PTR cookie;
        HANDLE context;

        name++;

        GetTempPathA(ARRAY_SIZE(path), path);
        strcat(path, "comctl32_class.manifest");

        create_manifest_file(path, comctl32_manifest);
        context = create_test_actctx(path);
        ret = DeleteFileA(path);
        ok(ret, "Failed to delete manifest file, error %ld.\n", GetLastError());

        module = GetModuleHandleA( "comctl32" );
        ok( !module, "comctl32 already loaded\n" );

        ret = ActivateActCtx(context, &cookie);
        ok(ret, "Failed to activate context.\n");

        /* Some systems load modules during context activation. In this case skip the rest of the test. */
        module = GetModuleHandleA( "comctl32" );
        ok( !module, "comctl32 already loaded\n" );
        if (module)
        {
            win_skip("Module loaded during context activation. Skipping tests.\n");
            goto skiptest;
        }

        ret = GetClassInfoA( 0, name, &wcA );
        ok( ret, "GetClassInfoA failed for %s\n", name );
        if (!ret)
            goto skiptest;

        MultiByteToWideChar( CP_ACP, 0, name, -1, nameW, ARRAY_SIZE(nameW));
        ret = GetClassInfoW( 0, nameW, &wcW );
        ok( ret, "GetClassInfoW failed for %s\n", name );
        module = GetModuleHandleA( "comctl32" );
        ok( module != 0, "comctl32 not loaded\n" );
        FreeLibrary( module );
        module = GetModuleHandleA( "comctl32" );
        ok( !module, "comctl32 still loaded\n" );
        hwnd = CreateWindowA( name, "test", WS_OVERLAPPEDWINDOW, 0, 0, 10, 10, NULL, NULL, NULL, 0 );
        ok( hwnd != 0, "failed to create window for %s\n", name );
        module = GetModuleHandleA( "comctl32" );
        ok( module != 0, "comctl32 not loaded\n" );
        DestroyWindow( hwnd );

    skiptest:
        ret = DeactivateActCtx(0, cookie);
        ok(ret, "Failed to deactivate context.\n");
        ReleaseActCtx(context);
    }
    else
    {
        module = GetModuleHandleA( "comctl32" );
        ok( !module, "comctl32 already loaded\n" );
        ret = GetClassInfoA( 0, name, &wcA );
        ok( ret, "GetClassInfoA failed for %s\n", name );
        if (!ret) return;
        MultiByteToWideChar( CP_ACP, 0, name, -1, nameW, ARRAY_SIZE(nameW));
        ret = GetClassInfoW( 0, nameW, &wcW );
        ok( ret, "GetClassInfoW failed for %s\n", name );
        module = GetModuleHandleA( "comctl32" );
        ok( module != 0, "comctl32 not loaded\n" );
        FreeLibrary( module );
        module = GetModuleHandleA( "comctl32" );
        ok( !module, "comctl32 still loaded\n" );
        hwnd = CreateWindowA( name, "test", WS_OVERLAPPEDWINDOW, 0, 0, 10, 10, NULL, NULL, NULL, 0 );
        ok( hwnd != 0, "failed to create window for %s\n", name );
        module = GetModuleHandleA( "comctl32" );
        ok( module != 0, "comctl32 not loaded\n" );
        DestroyWindow( hwnd );
    }
}

/* verify that comctl32 classes are automatically loaded by user32 */
static void test_comctl32_classes(void)
{
    char path_name[MAX_PATH];
    PROCESS_INFORMATION info;
    STARTUPINFOA startup;
    char **argv;
    int i;

    static const char *classes[] =
    {
        ANIMATE_CLASSA,
        WC_COMBOBOXEXA,
        DATETIMEPICK_CLASSA,
        WC_HEADERA,
        HOTKEY_CLASSA,
        WC_IPADDRESSA,
        WC_LISTVIEWA,
        MONTHCAL_CLASSA,
        WC_NATIVEFONTCTLA,
        WC_PAGESCROLLERA,
        PROGRESS_CLASSA,
        REBARCLASSNAMEA,
        STATUSCLASSNAMEA,
        WC_TABCONTROLA,
        TOOLBARCLASSNAMEA,
        TOOLTIPS_CLASSA,
        TRACKBAR_CLASSA,
        WC_TREEVIEWA,
        UPDOWN_CLASSA,
        "!Button",
        "!Edit",
        "!Static",
        "!Listbox",
        "!ComboBox",
        "!ComboLBox",
    };

    winetest_get_mainargs( &argv );
    for (i = 0; i < ARRAY_SIZE(classes); i++)
    {
        memset( &startup, 0, sizeof(startup) );
        startup.cb = sizeof( startup );
        sprintf( path_name, "%s class %s", argv[0], classes[i] );
        ok( CreateProcessA( NULL, path_name, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &info ),
            "CreateProcess failed.\n" );
        wait_child_process( &info );
    }
}

static void test_IME(void)
{
    static const WCHAR ime_classW[] = {'I','M','E',0};

    char module_name[MAX_PATH], *ptr;
    MEMORY_BASIC_INFORMATION mbi;
    WNDCLASSW wnd_classw;
    WNDCLASSA wnd_class;
    SIZE_T size;
    BOOL ret;

    if (!GetProcAddress(GetModuleHandleA("user32.dll"), "BroadcastSystemMessageExA"))
    {
        win_skip("BroadcastSystemMessageExA not available, skipping IME class test\n");
        return;
    }

    ok(GetModuleHandleA("imm32") != 0, "imm32.dll is not loaded\n");

    ret = GetClassInfoA(NULL, "IME", &wnd_class);
    ok(ret, "GetClassInfo failed: %ld\n", GetLastError());

    size = VirtualQuery(wnd_class.lpfnWndProc, &mbi, sizeof(mbi));
    ok(size == sizeof(mbi), "VirtualQuery returned %Id\n", size);
    if (size == sizeof(mbi)) {
        size = GetModuleFileNameA(mbi.AllocationBase, module_name, sizeof(module_name));
        ok(size, "GetModuleFileName failed\n");
        for (ptr = module_name+size-1; ptr > module_name; ptr--)
            if (*ptr == '\\' || *ptr == '/') break;
        if (*ptr == '\\' || *ptr=='/') ptr++;
        ok(!lstrcmpiA(ptr, "user32.dll") || !lstrcmpiA(ptr, "ntdll.dll"), "IME window proc implemented in %s\n", ptr);
    }

    ret = GetClassInfoW(NULL, ime_classW, &wnd_classw);
    ok(ret, "GetClassInfo failed: %ld\n", GetLastError());

    size = VirtualQuery(wnd_classw.lpfnWndProc, &mbi, sizeof(mbi));
    ok(size == sizeof(mbi), "VirtualQuery returned %Id\n", size);
    size = GetModuleFileNameA(mbi.AllocationBase, module_name, sizeof(module_name));
    ok(size, "GetModuleFileName failed\n");
    for (ptr = module_name+size-1; ptr > module_name; ptr--)
        if (*ptr == '\\' || *ptr == '/') break;
    if (*ptr == '\\' || *ptr=='/') ptr++;
    ok(!lstrcmpiA(ptr, "user32.dll") || !lstrcmpiA(ptr, "ntdll.dll"), "IME window proc implemented in %s\n", ptr);
}

#define IS_INTRESOURCE(x)   (((ULONG_PTR)(x) >> 16) == 0)

#define check_class_info_a( inst, name, expect ) check_class_info_a_( __FILE__, __LINE__, inst, name, expect, FALSE )
static ATOM check_class_info_a_( const char *file, int line, HINSTANCE instance, const char *name, const WNDCLASSA *expect, BOOL todo )
{
    WNDCLASSA wc = {0};
    UINT atom;

    atom = GetClassInfoA( instance, name, &wc );
    if (!expect) ok_(file, line)( !atom, "GetClassInfoA succeeded\n" );
    else ok_(file, line)( atom, "GetClassInfoA failed, error %lu\n", GetLastError() );
    if (!expect || !atom) return atom;

    ok_(file, line)( expect->style == wc.style, "got style %#x\n", wc.style );
    todo_wine_if( todo ) ok_(file, line)( expect->lpfnWndProc == wc.lpfnWndProc, "got lpfnWndProc %p\n", wc.lpfnWndProc );
    ok_(file, line)( expect->cbClsExtra == wc.cbClsExtra, "got cbClsExtra %#x\n", wc.cbClsExtra );
    ok_(file, line)( expect->cbWndExtra == wc.cbWndExtra, "got cbWndExtra %#x\n", wc.cbWndExtra );
    ok_(file, line)( expect->hInstance == wc.hInstance, "got hInstance %p\n", wc.hInstance );
    ok_(file, line)( expect->hIcon == wc.hIcon, "got hIcon %p\n", wc.hIcon );
    ok_(file, line)( expect->hCursor == wc.hCursor, "got hCursor %p\n", wc.hCursor );
    ok_(file, line)( expect->hbrBackground == wc.hbrBackground, "got hbrBackground %p\n", wc.hbrBackground );

    if (IS_INTRESOURCE(expect->lpszMenuName)) ok_(file, line)( expect->lpszMenuName == wc.lpszMenuName, "got lpszMenuName %s\n", debugstr_a( wc.lpszMenuName ) );
    else ok_(file, line)( !strcmp( expect->lpszMenuName, wc.lpszMenuName ), "got lpszMenuName %s\n", debugstr_a( wc.lpszMenuName ) );

    if (IS_INTRESOURCE(name)) ok_(file, line)( name == wc.lpszClassName, "got lpszClassName %s\n", debugstr_a( wc.lpszClassName ) );
    else ok_(file, line)( !strcmp( name, wc.lpszClassName ), "got lpszClassName %s\n", debugstr_a( wc.lpszClassName ) );

    return atom;
}

#define check_atom_name_a( atom, expect ) check_atom_name_a_( __FILE__, __LINE__, atom, expect )
static void check_atom_name_a_( const char *file, int line, ATOM atom, const char *expect )
{
    char buffer[256] = {0};
    UINT ret;

    ret = GetClipboardFormatNameA( atom, buffer, sizeof(buffer) );
    if (!expect) ok_(file, line)( !ret, "GetClipboardFormatNameA succeeded\n" );
    else
    {
        ok_(file, line)( ret == strlen( expect ), "GetClipboardFormatNameA returned %u, error %lu\n", ret, GetLastError() );
        ok_(file, line)( !strcmp( expect, buffer ), "got name %s\n", debugstr_a( buffer ) );
    }
}

#define check_class_name_a( hwnd, expect ) check_class_name_a_( __FILE__, __LINE__, hwnd, expect )
static void check_class_name_a_( const char *file, int line, HWND hwnd, const char *expect )
{
    char buffer[256] = {0};
    UINT ret;

    ret = GetClassNameA( hwnd, buffer, sizeof(buffer) );
    if (!expect) ok_(file, line)( !ret, "GetClassNameA succeeded\n" );
    else
    {
        ok_(file, line)( ret == strlen( expect ), "GetClassNameA returned %u, error %lu\n", ret, GetLastError() );
        ok_(file, line)( !strcmp( expect, buffer ), "got name %s\n", debugstr_a( buffer ) );
    }
}

static LRESULT WINAPI test_class_wndproc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_NCCREATE)
    {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lparam;
        if (IS_INTRESOURCE(cs->lpszClass)) check_atom_name_a( (UINT_PTR)cs->lpszClass, "WineTestClass" );
        else ok( !strcmp( cs->lpszClass, "WineTestClass" ), "got %s\n", debugstr_a(cs->lpszClass) );
        return 1;
    }

    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

static LRESULT WINAPI test_class_versioned_wndproc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_NCCREATE)
    {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lparam;
        if (IS_INTRESOURCE(cs->lpszClass)) check_atom_name_a( (UINT_PTR)cs->lpszClass, "4.3.2.1!WineTestClass" );
        else ok( !strcmp( cs->lpszClass, "4.3.2.1!WineTestClass" ), "got %s\n", debugstr_a(cs->lpszClass) );
        return 1;
    }

    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

static LRESULT WINAPI test_class_integral_wndproc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_NCCREATE)
    {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lparam;
        if (IS_INTRESOURCE(cs->lpszClass)) ok( (UINT_PTR)cs->lpszClass == 1234, "got %p\n", cs->lpszClass );
        else ok( !strcmp( cs->lpszClass, "#1234" ), "got %s\n", debugstr_a(cs->lpszClass) );
        return 1;
    }

    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

static LRESULT WINAPI test_class_integral_versioned_wndproc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_NCCREATE)
    {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lparam;
        if (IS_INTRESOURCE(cs->lpszClass)) check_atom_name_a( (UINT_PTR)cs->lpszClass, "4.3.2.1!#1234" );
        else ok( !strcmp( cs->lpszClass, "4.3.2.1!#1234" ), "got %s\n", debugstr_a(cs->lpszClass) );
        return 1;
    }

    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

static void test_actctx_classes(void)
{
    static const char main_manifest[] =
        "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">"
          "<assemblyIdentity version=\"4.3.2.1\" name=\"Wine.WndClass.Test\" type=\"win32\" />"
          "<file name=\"file.exe\">"
            "<windowClass>WineTestClass</windowClass>"
            "<windowClass>WineLeakClass</windowClass>"
            "<windowClass>4.3.2.1!ClassVersion</windowClass>"
            "<windowClass>#1234</windowClass>"
          "</file>"
        "</assembly>";
    const HINSTANCE hinst = GetModuleHandleW( 0 );
    const WNDCLASSA wc =
    {
        .lpszClassName = "WineTestClass",
        .lpfnWndProc = test_class_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_versioned =
    {
        .lpszClassName = "4.3.2.1!WineTestClass",
        .lpfnWndProc = test_class_versioned_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_leak =
    {
        .lpszClassName = "WineLeakClass",
        .lpfnWndProc = test_class_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_leak_versioned =
    {
        .lpszClassName = "4.3.2.1!WineLeakClass",
        .lpfnWndProc = test_class_versioned_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_double_version =
    {
        .lpszClassName = "4.3.2.1!ClassVersion",
        .lpfnWndProc = test_class_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_integral_int =
    {
        .lpszClassName = MAKEINTRESOURCEA(1234),
        .lpfnWndProc = test_class_integral_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_integral =
    {
        .lpszClassName = "#1234",
        .lpfnWndProc = test_class_integral_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    const WNDCLASSA wc_integral_versioned =
    {
        .lpszClassName = "4.3.2.1!#1234",
        .lpfnWndProc = test_class_integral_versioned_wndproc,
        .hIcon = LoadIconW( 0, (LPCWSTR)IDI_APPLICATION ),
        .hInstance = hinst,
    };
    ATOM class, class_versioned, tmp_class;
    HWND hwnd, tmp_hwnd;
    char path[MAX_PATH];
    ULONG_PTR cookie;
    HANDLE context;
    UINT ret;

    GetTempPathA( ARRAY_SIZE(path), path );
    strcat( path, "actctx_classes.manifest" );

    create_manifest_file( path, main_manifest );
    context = create_test_actctx( path );
    ret = DeleteFileA( path );
    ok( ret, "DeleteFileA failed, error %ld.\n", GetLastError() );


    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );


    /* double versioned name is possible */

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    class = RegisterClassA( &wc_double_version );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_double_version.lpszClassName );
    tmp_class = check_class_info_a( hinst, "4.3.2.1!4.3.2.1!ClassVersion", &wc_double_version );
    check_atom_name_a( tmp_class, "4.3.2.1!ClassVersion" );
    ret = UnregisterClassA( "4.3.2.1!4.3.2.1!ClassVersion", hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );


    /* class is still registered after context is deactivated */

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );


    /* when context is active, UnregisterClassA is possible by atom, versioned, base names */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    /* when context isn't active, UnregisterClassA is possible by versioned name only */
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );


    /* registering versioned class while context isn't active */
    class = RegisterClassA( &wc_versioned );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_versioned.lpszClassName );

    /* GetClassInfoA now works with base name */
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );

    /* prevents the class to be registered when context is active */
    tmp_class = RegisterClassA( &wc_versioned );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );
    tmp_class = RegisterClassA( &wc );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );

    /* versioned class can be unregistered with its base name */
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    check_class_info_a( hinst, wc_versioned.lpszClassName, NULL );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );


    /* registering both unversioned and versioned class before context is activated */
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    class_versioned = RegisterClassA( &wc_versioned );
    ok( class_versioned != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class_versioned, wc_versioned.lpszClassName );

    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class_versioned ), &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );

    /* unversioned class redirects to the versioned class now */
    check_atom_name_a( class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    check_atom_name_a( class_versioned, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class_versioned ), &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc_versioned );
    check_atom_name_a( tmp_class, wc_versioned.lpszClassName );

    /* prevents the class to be registered when context is active */
    tmp_class = RegisterClassA( &wc_versioned );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );
    tmp_class = RegisterClassA( &wc );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );

    /* versioned class can be unregistered with its versioned (or base) name */
    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    check_atom_name_a( class_versioned, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class_versioned ), NULL );
    check_class_info_a( hinst, wc_versioned.lpszClassName, NULL );

    /* unversioned class cannot be unregistered */
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );

    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );

    /* unversioned class can be unregistered after context is deactivated */
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( wc.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    check_atom_name_a( class_versioned, NULL );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class_versioned ), NULL );
    check_class_info_a( hinst, wc_versioned.lpszClassName, NULL );


    /* registering unversioned class before context is activated */
    class = RegisterClassA( &wc_leak );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_leak.lpszClassName, &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );

    /* unversioned class is innaccessible now */
    check_atom_name_a( class, wc_leak.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_leak.lpszClassName, NULL );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );

    /* versioned class can be registered when context is active, returns same atom as unversioned */
    tmp_class = RegisterClassA( &wc_leak );
    ok( tmp_class == class, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_leak.lpszClassName, &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_leak_versioned.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );

    /* versioned class can be unregistered with its base name */
    ret = UnregisterClassA( wc_leak.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_leak.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_leak.lpszClassName, NULL );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );

    /* unversioned class cannot be unregistered */
    ret = UnregisterClassA( wc_leak.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    check_atom_name_a( class, wc_leak.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_leak.lpszClassName, NULL );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );

    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_leak.lpszClassName, &wc_leak );
    check_atom_name_a( tmp_class, wc_leak.lpszClassName );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );

    /* unversioned class can be unregistered now */
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( !ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    /* base atom name is leaked */
    todo_wine check_atom_name_a( class, wc_leak.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_leak.lpszClassName, NULL );
    check_class_info_a( hinst, wc_leak_versioned.lpszClassName, NULL );


    /* when context is active, class info is available by atom, versioned, base names */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );

    /* when context isn't active, class info is available by versioned name only */
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc.lpszClassName, NULL );
    tmp_class = check_class_info_a( hinst, wc_versioned.lpszClassName, &wc );
    check_atom_name_a( tmp_class, wc.lpszClassName );


    /* when context is active, CreateWindow is allowed by atom, versioned, base names */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc.lpszClassName );
    DestroyWindow( hwnd );

    /* when context isn't active, CreateWindow is allowed by versioned name only */
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc.lpszClassName );
    DestroyWindow( hwnd );


    /* register versioned class before activating the context */
    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );

    class = RegisterClassA( &wc_versioned );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_versioned.lpszClassName );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_versioned.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_versioned.lpszClassName );
    DestroyWindow( hwnd );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_versioned.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_versioned.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_versioned.lpszClassName );
    DestroyWindow( hwnd );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );


    /* FindWindow is allowed only by atom and base names */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc.lpszClassName );

    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA(NULL, NULL, wc_versioned.lpszClassName, NULL);
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );

    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA(NULL, NULL, wc_versioned.lpszClassName, NULL);
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    DestroyWindow( hwnd );

    hwnd = CreateWindowExA( 0, wc_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc_versioned.lpszClassName, NULL );
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    DestroyWindow( hwnd );

    ret = UnregisterClassA( wc_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );


    /* integral atom class can be registered by atom or string */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    check_class_info_a( hinst, MAKEINTRESOURCEA(1234), NULL );
    check_class_info_a( hinst, wc_integral.lpszClassName, NULL );
    class = RegisterClassA( &wc_integral_int );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA(1234), &wc_integral_int );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral_int );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA(1234), &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );


    /* UnregisterClassA is possible by atom, versioned, base names when context is active */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( MAKEINTRESOURCEA(1234), hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( wc_integral.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = UnregisterClassA( wc_integral_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    /* UnregisterClassA is possible by versioned name only when context isn't active */
    ret = UnregisterClassA( MAKEINTRESOURCEA(1234), hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( wc_integral.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( wc_integral_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );


    /* registering versioned class while context isn't active */
    class = RegisterClassA( &wc_integral_versioned );
    ok( class != 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );
    check_class_info_a( hinst, wc_integral.lpszClassName, NULL );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );

    /* GetClassInfoA now works with base name */
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );

    /* prevents the class to be registered when context is active */
    tmp_class = RegisterClassA( &wc_integral_versioned );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );
    tmp_class = RegisterClassA( &wc_integral );
    ok( !tmp_class, "RegisterClassA succeeded, error %lu\n", GetLastError() );

    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral_versioned );
    check_atom_name_a( tmp_class, wc_integral_versioned.lpszClassName );

    /* versioned class can be unregistered with its base name */
    ret = UnregisterClassA( wc_integral.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );


    /* registering unversioned class before context is activated */
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    check_class_info_a( hinst, wc_integral_versioned.lpszClassName, NULL );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );

    /* unversioned class is innaccessible now */
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_integral.lpszClassName, NULL );
    check_class_info_a( hinst, wc_integral_versioned.lpszClassName, NULL );

    /* versioned class can be registered when context is active, returns same atom as unversioned */
    tmp_class = RegisterClassA( &wc_integral );
    ok( tmp_class == class, "RegisterClassA failed, error %lu\n", GetLastError() );

    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );

    /* versioned class can be unregistered with its base name */
    ret = UnregisterClassA( wc_integral.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    /* unversioned class cannot be unregistered */
    ret = UnregisterClassA( wc_integral.lpszClassName, hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( !ret, "UnregisterClassA succeeded\n" );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    /* unversioned class can be unregistered now */
    ret = UnregisterClassA( MAKEINTRESOURCEA( class ), hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );


    /* class info is available by atom, versioned, base names when context is active */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, MAKEINTRESOURCEA( class ), &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );

    /* class info is available by versioned name only, if context isn't active. */
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    check_class_info_a( hinst, MAKEINTRESOURCEA( class ), NULL );
    check_class_info_a( hinst, wc_integral.lpszClassName, NULL );
    tmp_class = check_class_info_a( hinst, wc_integral_versioned.lpszClassName, &wc_integral );
    ok( tmp_class == 1234, "GetClassInfoA failed, error %lu\n", GetLastError() );


    /* CreateWindow is allowed by atom, versioned, base names when context is active */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc_integral.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral.lpszClassName );
    DestroyWindow( hwnd );

    /* CreateWindow is allowed by versioned name only when context isn't active */
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_integral.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral.lpszClassName );
    DestroyWindow( hwnd );


    /* register versioned class before activating the context */
    ret = UnregisterClassA( wc_integral_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );

    class = RegisterClassA( &wc_integral_versioned );
    ok( class != 0, "RegisterClassA failed, error %lu\n", GetLastError() );
    ok( class != 1234, "RegisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, wc_integral_versioned.lpszClassName );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral_versioned.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral_versioned.lpszClassName );
    DestroyWindow( hwnd );

    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    hwnd = CreateWindowExA( 0, MAKEINTRESOURCEA( class ), NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral_versioned.lpszClassName );
    DestroyWindow( hwnd );
    hwnd = CreateWindowExA( 0, wc.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( !hwnd, "CreateWindowExA succeeded\n" );
    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    check_class_name_a( hwnd, wc_integral_versioned.lpszClassName );
    DestroyWindow( hwnd );
    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    ret = UnregisterClassA( wc_integral_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );
    check_atom_name_a( class, NULL );


    /* FindWindow is allowed only by atom and base names */
    ret = ActivateActCtx( context, &cookie );
    ok( ret, "ActivateActCtx failed, error %lu\n", GetLastError() );
    class = RegisterClassA( &wc_integral );
    ok( class == 1234, "RegisterClassA failed, error %lu\n", GetLastError() );

    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc_integral.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA(NULL, NULL, wc_integral_versioned.lpszClassName, NULL);
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );

    ret = DeactivateActCtx( 0, cookie );
    ok( ret, "DeactivateActCtx failed, error %lu\n", GetLastError() );

    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc_integral.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA(NULL, NULL, wc_integral_versioned.lpszClassName, NULL);
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    DestroyWindow( hwnd );

    hwnd = CreateWindowExA( 0, wc_integral_versioned.lpszClassName, NULL, 0, 0, 0, 0, 0, 0, 0, hinst, 0 );
    ok( hwnd != NULL, "CreateWindowExA failed, error %lu\n", GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, MAKEINTRESOURCEA( class ), NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc_integral.lpszClassName, NULL );
    ok( tmp_hwnd == hwnd, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    tmp_hwnd = FindWindowExA( NULL, NULL, wc_integral_versioned.lpszClassName, NULL );
    ok( tmp_hwnd == NULL, "FindWindowExA returned %p, error %lu\n", tmp_hwnd, GetLastError() );
    DestroyWindow( hwnd );

    ret = UnregisterClassA( wc_integral_versioned.lpszClassName, hinst );
    ok( ret, "UnregisterClassA failed, error %lu\n", GetLastError() );


    ReleaseActCtx( context );
}

static void test_uxtheme(void)
{
    static const CHAR *class_name = "test_uxtheme_class";
    BOOL (WINAPI * pIsThemeActive)(void);
    BOOL dll_loaded, is_theme_active;
    WNDCLASSEXA class;
    HMODULE uxtheme;
    ATOM atom;
    HWND hwnd;

    memset(&class, 0, sizeof(class));
    class.cbSize = sizeof(class);
    class.lpfnWndProc = DefWindowProcA;
    class.hInstance = GetModuleHandleA(NULL);
    class.lpszClassName = class_name;
    atom = RegisterClassExA(&class);
    ok(atom, "RegisterClassExA failed, error %lu.\n", GetLastError());

    dll_loaded = !!GetModuleHandleA("comctl32.dll");
    ok(!dll_loaded, "Expected comctl32.dll not loaded.\n");
    dll_loaded = !!GetModuleHandleA("uxtheme.dll");
    todo_wine_if(dll_loaded)
    ok(!dll_loaded, "Expected uxtheme.dll not loaded.\n");

    /* Creating a window triggers uxtheme load when theming is active */
    hwnd = CreateWindowA(class_name, "Test", WS_POPUP, 0, 0, 1, 1, NULL, NULL,
                         GetModuleHandleA(NULL), NULL);
    ok(!!hwnd, "Failed to create a test window, error %lu.\n", GetLastError());

    dll_loaded = !!GetModuleHandleA("comctl32.dll");
    ok(!dll_loaded, "Expected comctl32.dll not loaded.\n");

    /* Uxtheme is loaded when theming is active */
    dll_loaded = !!GetModuleHandleA("uxtheme.dll");

    uxtheme = LoadLibraryA("uxtheme.dll");
    ok(!!uxtheme, "Failed to load uxtheme.dll, error %lu.\n", GetLastError());
    pIsThemeActive = (void *)GetProcAddress(uxtheme, "IsThemeActive");
    ok(!!pIsThemeActive, "Failed to load IsThemeActive, error %lu.\n", GetLastError());
    is_theme_active = pIsThemeActive();
    FreeLibrary(uxtheme);

    ok(dll_loaded == is_theme_active, "Expected uxtheme %s when theming is %s.\n",
       is_theme_active ? "loaded" : "not loaded", is_theme_active ? "active" : "inactive");

    DestroyWindow(hwnd);
    UnregisterClassA(class_name, GetModuleHandleA(NULL));
}

static void test_class_name(void)
{
    WCHAR class_name[] = L"ClassNameTest";
    HINSTANCE hinst = GetModuleHandleW(0);
    WNDCLASSEXW wcex;
    const WCHAR *nameW;
    const char *nameA;
    UINT_PTR res;
    HWND hwnd;

    memset(&wcex, 0, sizeof wcex);
    wcex.cbSize        = sizeof wcex;
    wcex.lpfnWndProc   = ClassTest_WndProc;
    wcex.hIcon         = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
    wcex.hInstance     = hinst;
    wcex.lpszClassName = class_name;
    wcex.lpszMenuName  = L"menu name";
    ok(RegisterClassExW(&wcex), "RegisterClassExW returned 0\n");
    hwnd = CreateWindowExW(0, class_name, NULL, WS_OVERLAPPEDWINDOW,
                           0, 0, 0, 0, NULL, NULL, hinst, 0);
    ok(hwnd != NULL, "Window was not created\n");

    nameA = (const char *)GetClassLongPtrA(hwnd, GCLP_MENUNAME);
    ok(!strcmp(nameA, "menu name"), "unexpected class name %s\n", debugstr_a(nameA));
    nameW = (const WCHAR *)GetClassLongPtrW(hwnd, GCLP_MENUNAME);
    ok(!wcscmp(nameW, L"menu name"), "unexpected class name %s\n", debugstr_w(nameW));

    res = SetClassLongPtrA(hwnd, GCLP_MENUNAME, (LONG_PTR)"nameA");
    ok(res, "SetClassLongPtrA returned 0\n");
    nameA = (const char *)GetClassLongPtrA(hwnd, GCLP_MENUNAME);
    ok(!strcmp(nameA, "nameA"), "unexpected class name %s\n", debugstr_a(nameA));
    nameW = (const WCHAR *)GetClassLongPtrW(hwnd, GCLP_MENUNAME);
    ok(!wcscmp(nameW, L"nameA"), "unexpected class name %s\n", debugstr_w(nameW));

    res = SetClassLongPtrW(hwnd, GCLP_MENUNAME, (LONG_PTR)L"nameW");
    ok(res, "SetClassLongPtrW returned 0\n");
    nameA = (const char *)GetClassLongPtrA(hwnd, GCLP_MENUNAME);
    ok(!strcmp(nameA, "nameW"), "unexpected class name %s\n", debugstr_a(nameA));
    nameW = (const WCHAR *)GetClassLongPtrW(hwnd, GCLP_MENUNAME);
    ok(!wcscmp(nameW, L"nameW"), "unexpected class name %s\n", debugstr_w(nameW));

    res = GetClassLongPtrA(hwnd, GCW_ATOM);
    ok(res != 0, "unexpected class atom %#Ix\n", res);
    SetLastError(0xdeadbeef);
    res = SetClassWord(hwnd, GCW_ATOM, 2);
    ok(res == 0, "SetClassWord returned %#Ix\n", res);
    ok(GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    res = SetClassLongPtrA(hwnd, GCW_ATOM, 2);
    ok(res == 0, "SetClassLongPtrA returned %#Ix\n", res);
    todo_wine ok(GetLastError() == ERROR_INVALID_PARAMETER, "got error %lu\n", GetLastError());
    SetLastError(0xdeadbeef);

    DestroyWindow(hwnd);
    UnregisterClassW(class_name, hinst);

    wcex.lpszClassName = MAKEINTRESOURCEW(1);
    wcex.lpszMenuName  = MAKEINTRESOURCEW(2);
    ok(RegisterClassExW(&wcex), "RegisterClassExW returned 0\n");
    hwnd = CreateWindowExW(0, L"#1", NULL, WS_OVERLAPPEDWINDOW,
                           0, 0, 0, 0, NULL, NULL, hinst, 0);
    ok(hwnd != NULL, "Window was not created\n");

    res = GetClassLongPtrA(hwnd, GCW_ATOM);
    ok(res == 1, "unexpected class atom %#Ix\n", res);
    SetLastError(0xdeadbeef);
    res = SetClassWord(hwnd, GCW_ATOM, 2);
    ok(res == 0, "SetClassWord returned %#Ix\n", res);
    ok(GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    res = SetClassWord(hwnd, GCW_ATOM, 1);
    ok(res == 0, "SetClassWord returned %#Ix\n", res);
    ok(GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError());
    SetLastError(0xdeadbeef);
    res = SetClassLongPtrA(hwnd, GCW_ATOM, 2);
    ok(res == 0, "SetClassLongPtrA returned %#Ix\n", res);
    todo_wine ok(GetLastError() == ERROR_INVALID_PARAMETER, "got error %lu\n", GetLastError());

    nameA = (const char *)GetClassLongPtrA(hwnd, GCLP_MENUNAME);
    todo_wine ok(!nameA || broken(nameA == (LPCSTR)MAKEINTATOM(2)) /* <= Win10 1709 */, "unexpected class name %s\n", debugstr_a(nameA));
    nameW = (const WCHAR *)GetClassLongPtrW(hwnd, GCLP_MENUNAME);
    todo_wine ok(!nameW || broken(nameW == (LPCWSTR)MAKEINTATOM(2)) /* <= Win10 1709 */, "unexpected class name %s\n", debugstr_w(nameW));

    DestroyWindow(hwnd);
    UnregisterClassW(wcex.lpszClassName, hinst);
}

struct class_register_info
{
    const WCHAR *class_name;
    int total_test_count;
};

static DWORD WINAPI thread_register_class_proc(void *param)
{
    struct class_register_info *info = param;
    for (int i = 0; i < info->total_test_count; i++)
    {
        WNDCLASSEXW wcex = {0};
        wcex.cbSize        = sizeof wcex;
        wcex.lpfnWndProc   = ClassTest_WndProc;
        wcex.hIcon         = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
        wcex.lpszClassName = info->class_name;
        RegisterClassExW(&wcex);
    }

    return 0;
}

static DWORD WINAPI thread_unregister_class_proc(void *param)
{
    struct class_register_info *info = param;
    for (int i = 0; i < info->total_test_count; i++)
    {
        UnregisterClassW(info->class_name, 0);
    }

    return 0;
}

void test_class_multithread(void)
{
    struct class_register_info info_register = {L"test_class_multithread", 100};
    struct class_register_info info_unregister = {L"test_class_multithread", 100};

    HANDLE thread_register = CreateThread(NULL, 0, thread_register_class_proc, &info_register, 0, NULL);
    HANDLE thread_unregister = CreateThread(NULL, 0, thread_unregister_class_proc, &info_unregister, 0, NULL);

    ok(thread_register != NULL, "CreateThread failed, error %ld\n", GetLastError());
    ok(WaitForSingleObject(thread_register, INFINITE) == WAIT_OBJECT_0, "WaitForSingleObject failed\n");
    CloseHandle(thread_register);
    ok(thread_unregister != NULL, "CreateThread failed, error %ld\n", GetLastError());
    ok(WaitForSingleObject(thread_unregister, INFINITE) == WAIT_OBJECT_0, "WaitForSingleObject failed\n");
    CloseHandle(thread_unregister);
}

struct real_class_test
{
    const char *class_name;
    const char *real_class_name;
    BOOL set_by_wm_null;
    BOOL set_by_wm_create;
    BOOL set_by_wm_nccreate;
    BOOL test_cross_process;
    BOOL wine_todo;
};

static const struct real_class_test class_tests[] =
{
    { "Button",            "Button",           FALSE, FALSE, TRUE,  TRUE,  FALSE },
    { "ComboBox",          "ComboBox",         FALSE, TRUE,  TRUE,  TRUE,  FALSE },
    { "Edit",              "Edit",             FALSE, FALSE, TRUE,  TRUE,  FALSE },
    { "ListBox",           "ListBox",          FALSE, TRUE,  TRUE,  TRUE,  FALSE },
    { "ScrollBar",         "ScrollBar",        FALSE, TRUE,  FALSE, TRUE,  FALSE },
    { "Static",            "Static",           TRUE,  TRUE,  TRUE,  TRUE,  FALSE },
    { "ComboLBox",         "ListBox",          FALSE, TRUE,  TRUE,  TRUE,  FALSE },
    { "MDIClient",         "MDIClient",        TRUE,  TRUE,  TRUE,  TRUE,  FALSE },
    { "#32768",            "#32768",           FALSE, FALSE, TRUE,  TRUE,  FALSE },
    { "#32770",            "#32770",           TRUE,  TRUE,  TRUE,  TRUE,  FALSE },
    /* Not all built-in classes set real window class. */
    { "Message",           NULL,               FALSE, FALSE, FALSE, FALSE, FALSE },
};

static WNDPROC real_class_wndproc;
static UINT real_class_message;
static WNDCLASSA test_class;

static LRESULT WINAPI test_real_class_wndproc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == real_class_message) CallWindowProcA( real_class_wndproc, hwnd, msg, wparam, lparam );
    if (msg == WM_NCCREATE) return 1;
    return 0;
}

#define check_real_class_name( a, b, c ) check_real_class_name_( __LINE__, a, b, c )
static void check_real_class_name_( int line, HWND hwnd, const char *expect, BOOL todo )
{
    WCHAR expectW[256], nameW[256];
    char nameA[256];
    ULONG len;

    len = RealGetWindowClassA( hwnd, nameA, ARRAY_SIZE(nameA) );
    todo_wine_if( todo ) ok_(__FILE__, line)( !strcmp( nameA, expect ), "got %s\n", nameA );
    todo_wine_if( todo ) ok_(__FILE__, line)( len == strlen( expect ), "got %ld\n", len );

    MultiByteToWideChar( CP_ACP, 0, expect, -1, expectW, ARRAY_SIZE(expectW));
    len = RealGetWindowClassW( hwnd, nameW, ARRAY_SIZE(nameW));
    todo_wine_if( todo ) ok_(__FILE__, line)( !wcscmp( nameW, expectW ), "got %s\n", debugstr_w(nameW));
    todo_wine_if( todo ) ok_(__FILE__, line)( len == wcslen( expectW ), "got %ld\n", len );
}

static void test_real_class_name_msg( UINT msg, const char *expect, BOOL cross_process, BOOL todo )
{
    const CLIENTCREATESTRUCT client_cs = {NULL, 1}; /* Needed for MDIClient. */
    HWND hwnd;

    real_class_message = msg;
    hwnd = CreateWindowA( test_class.lpszClassName, "test", WS_OVERLAPPED, 0, 0, 50, 50, 0, 0, 0, (void *)&client_cs );
    ok( !!hwnd, "got %p\n", hwnd );
    if (msg == WM_NULL) SendMessageA( hwnd, WM_NULL, 0, 0 );

    check_real_class_name( hwnd, expect ? expect : test_class.lpszClassName, expect ? todo : FALSE );
    if (expect && cross_process)
    {
        char cmdline[MAX_PATH];
        sprintf( cmdline, "test_RealGetWindowClass %p %s %d", hwnd, expect, todo );
        run_in_process( cmdline );
    }

    DestroyWindow( hwnd );
}

static void test_RealGetWindowClass( void )
{
    WCHAR class_name_w[256];
    char class_name[20];
    HWND hwnd;
    UINT ret;
    int i;

    hwnd = CreateWindowA( "Button", "test", BS_CHECKBOX | WS_POPUP, 0, 0, 50, 14, 0, 0, 0, NULL );
    ok( !!hwnd, "hwnd == NULL\n" );

    /* Basic tests. */
    memset( class_name, 0, sizeof(class_name) );
    ret = RealGetWindowClassA( hwnd, class_name, ARRAY_SIZE(class_name));
    ok( !strcmp( class_name, "Button" ), "got %s\n", class_name );
    ok( ret == strlen( class_name ), "got %d, %s\n", ret, class_name );

    memset( class_name_w, 0, sizeof(class_name_w) );
    ret = RealGetWindowClassW( hwnd, class_name_w, ARRAY_SIZE(class_name_w));
    ok( !lstrcmpW( class_name_w, L"Button" ), "got %s\n", debugstr_w(class_name_w));
    ok( ret == lstrlenW( class_name_w ), "got %d, %s\n", ret, debugstr_w(class_name_w));

    /* Shortened buffer tests. */
    memset( class_name, 0, sizeof(class_name) );
    ret = RealGetWindowClassA( hwnd, class_name, 2 );
    ok( !strcmp( class_name, "B" ), "got %s\n", class_name );
    ok( ret == strlen( class_name ), "got %d\n", ret );

    memset( class_name_w, 0, sizeof(class_name_w) );
    ret = RealGetWindowClassW( hwnd, class_name_w, 2 );
    ok( !lstrcmpW( class_name_w, L"B" ), "got %s\n", debugstr_w(class_name_w));
    ok( ret == lstrlenW( class_name_w ), "got %d, %s\n", ret, debugstr_w(class_name_w));

    /* A NULL buffer with a non-zero length will result in an access violation. */
    if (0)
    {
        RealGetWindowClassA( hwnd, NULL, ARRAY_SIZE(class_name));
    }

    /* Invalid length. */
    memset( class_name, 0, sizeof(class_name) );
    SetLastError( 0xdeadbeef );
    ret = RealGetWindowClassA( hwnd, class_name, 0 );
    ok( !ret, "got %d\n", ret );
    todo_wine
    ok( (GetLastError() == ERROR_INSUFFICIENT_BUFFER), "Unexpected last error %ld\n", GetLastError() );

    memset( class_name_w, 0, sizeof(class_name_w) );
    SetLastError( 0xdeadbeef );
    ret = RealGetWindowClassW( hwnd, class_name_w, 0 );
    ok( !ret, "got %d\n", ret );
    ok( (GetLastError() == ERROR_INSUFFICIENT_BUFFER), "Unexpected last error %ld\n", GetLastError() );

    DestroyWindow( hwnd );

    /* Custom class, RealGetWindowClass behaves the same as GetClassName. */
    memset( &test_class, 0, sizeof(test_class) );
    test_class.lpfnWndProc = ClassTest_WndProc2;
    test_class.hInstance = GetModuleHandleA( NULL );
    test_class.lpszClassName = "WineTest Class";
    RegisterClassA( &test_class );

    hwnd = CreateWindowA( test_class.lpszClassName, "test", WS_OVERLAPPED, 0, 0, 50, 50, 0, 0, 0, NULL );
    ok( !!hwnd, "hwnd == NULL\n" );

    check_real_class_name( hwnd, test_class.lpszClassName, FALSE );

    DestroyWindow( hwnd );
    UnregisterClassA( test_class.lpszClassName, GetModuleHandleA( NULL ) );

    for (i = 0; i < ARRAY_SIZE(class_tests); i++)
    {
        const struct real_class_test *class_test = &class_tests[i];
        BOOL test_cross_process = class_test->test_cross_process;

        memset( &test_class, 0, sizeof(test_class) );
        ret = GetClassInfoA( NULL, class_test->class_name, &test_class );
        ok( ret, "GetClassInfoA failed: %lu\n", GetLastError() );
        real_class_wndproc = test_class.lpfnWndProc;
        test_class.lpfnWndProc = test_real_class_wndproc;
        test_class.hInstance = GetModuleHandleA( NULL );
        test_class.lpszClassName = "WineTest Class";
        RegisterClassA( &test_class );

        test_real_class_name_msg( WM_NULL, class_test->set_by_wm_null ? class_test->real_class_name : NULL,
                                  test_cross_process, class_test->wine_todo );
        if (class_test->set_by_wm_null) test_cross_process = FALSE;

        test_real_class_name_msg( WM_NCCREATE, class_test->set_by_wm_nccreate ? class_test->real_class_name : NULL,
                                  test_cross_process, class_test->wine_todo );
        if (class_test->set_by_wm_nccreate) test_cross_process = FALSE;

        /*
         * If we pass WM_CREATE without WM_NCCREATE first to the Edit window
         * procedure, it will trigger a divide by zero exception. Just skip this test.
         */
        if (!strcmp( class_test->class_name, "Edit" )) skip( "Skipping edit class\n");
        else test_real_class_name_msg( WM_CREATE, class_test->set_by_wm_create ? class_test->real_class_name : NULL,
                                       test_cross_process, class_test->wine_todo );
        UnregisterClassA( test_class.lpszClassName, GetModuleHandleA( NULL ) );
    }

    real_class_wndproc = NULL;
}

static void test_RealGetWindowClass_process( HWND hwnd, const char *expect, BOOL todo )
{
    check_real_class_name( hwnd, expect, todo );
}

static void test_builtin_classes(void)
{
    static const struct test
    {
        const WCHAR *name;
        BOOL todo_error;
    } tests[] =
    {
        { .name = L"ScrollBar" },
        { .name = L"#32768" },
        { .name = L"#32769", .todo_error = TRUE },
        { .name = L"#32772", .todo_error = TRUE },
        { .name = L"ComboBox" },
        { .name = L"ComboLBox" },
        { .name = L"ListBox" },
        { .name = L"Static" },
    };
    HWND parent, hwnd;
    WNDCLASSW wc;
    UINT ret;

    parent = CreateWindowW( L"static", NULL, WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, 0, 0 );
    ok( !!parent, "got %p\n", parent );

    for (UINT i = 0; i < ARRAY_SIZE(tests); i++)
    {
        const struct test *test = tests + i;
        winetest_push_context( "%s", debugstr_w( test->name ) );

        hwnd = CreateWindowW( test->name, L"test", WS_CHILD, 0, 0, 50, 50, parent, 0, 0, NULL );
        ok( !!hwnd, "got %p\n", hwnd );

        SetLastError( 0xdeadbeef );
        ret = GetWindowWord( hwnd, 0 );
        ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        ok( ret == 0, "got %#x\n", ret );
        SetLastError( 0xdeadbeef );
        ret = SetWindowWord( hwnd, 0, 0xdead );
        todo_wine_if(test->todo_error) ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        todo_wine_if(test->todo_error) ok( ret == 0, "got %#x\n", ret );
        SetLastError( 0xdeadbeef );
        ret = GetWindowWord( hwnd, 0 );
        ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        ok( ret == 0, "got %#x\n", ret );
        SetLastError( 0xdeadbeef );
        ret = GetWindowLongA( hwnd, 0 );
        ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        ok( ret == 0, "got %#x\n", ret );
        SetLastError( 0xdeadbeef );
        ret = SetWindowLongA( hwnd, 0, 0xdeadbeef );
        todo_wine_if(test->todo_error) ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        todo_wine_if(test->todo_error) ok( ret == 0, "got %#x\n", ret );
        SetLastError( 0xdeadbeef );
        ret = GetWindowLongA( hwnd, 0 );
        ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
        ok( ret == 0, "got %#x\n", ret );

        DestroyWindow( hwnd );

        winetest_pop_context();
    }

    /* special cases wrt. (Get|Set)Window(Long|Word) */

    GetClassInfoW( 0, L"Button", &wc );
    ok( wc.cbClsExtra == 0, "got cbClsExtra %#x\n", wc.cbClsExtra );
    todo_wine ok( wc.cbWndExtra == 8, "got cbWndExtra %#x\n", wc.cbWndExtra );

    hwnd = CreateWindowW( L"Button", L"test", WS_CHILD | BS_CHECKBOX, 0, 0, 50, 50, parent, 0, 0, NULL );
    ok( !!hwnd, "got %p\n", hwnd );

    SetLastError( 0xdeadbeef );
    ret = GetClassLongA( hwnd, GCL_CBWNDEXTRA );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 8, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowWord( hwnd, 0, 0xdead );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 0xdead, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowLongA( hwnd, 0, 0xdeadbeef );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );

    /* (Set|Get)WindowWord may be used to change the button internal state */
    ret = SendMessageW( hwnd, BM_GETCHECK, 0, 0 );
    todo_wine ok( ret == 1, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 0xdead, "got %#x\n", ret );
    ret = SendMessageW( hwnd, BM_SETCHECK, BST_CHECKED, 0 );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 0xdead, "got %#x\n", ret );
    ret = SendMessageW( hwnd, BM_SETCHECK, BST_UNCHECKED, 0 );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 0xdeac, "got %#x\n", ret );

    DestroyWindow( hwnd );


    GetClassInfoW( 0, L"#32770", &wc );
    ok( wc.cbClsExtra == 0, "got cbClsExtra %#x\n", wc.cbClsExtra );
    ok( wc.cbWndExtra == 30, "got cbWndExtra %#x\n", wc.cbWndExtra );

    hwnd = CreateWindowW( L"#32770", L"test", WS_CHILD, 0, 0, 50, 50, parent, 0, 0, NULL );
    ok( !!hwnd, "got %p\n", hwnd );

    SetLastError( 0xdeadbeef );
    ret = GetClassLongA( hwnd, GCL_CBWNDEXTRA );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 30, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowWord( hwnd, 0, 0xdead );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    todo_wine ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    todo_wine ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0xdead, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowLongA( hwnd, 0, 0xdeadbeef );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0xdead, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    ok( ret == 0xdeadbeef, "got %#x\n", ret );

    DestroyWindow( hwnd );


    hwnd = CreateWindowW( L"Edit", L"test", WS_CHILD, 0, 0, 50, 50, parent, 0, 0, NULL );
    ok( !!hwnd, "got %p\n", hwnd );

    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowWord( hwnd, 0, 0xdead );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowWord( hwnd, 0 );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret != 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = SetWindowLongA( hwnd, 0, 0xdeadbeef );
    ok( GetLastError() == ERROR_INVALID_INDEX, "got error %lu\n", GetLastError() );
    ok( ret == 0, "got %#x\n", ret );
    SetLastError( 0xdeadbeef );
    ret = GetWindowLongA( hwnd, 0 );
    todo_wine ok( GetLastError() == 0xdeadbeef, "got error %lu\n", GetLastError() );
    todo_wine ok( ret != 0, "got %#x\n", ret );

    DestroyWindow( hwnd );


    DestroyWindow( parent );
}

START_TEST(class)
{
    char **argv;
    HANDLE hInstance = GetModuleHandleA( NULL );
    int argc = winetest_get_mainargs( &argv );

    if (argc >= 3 && !strcmp( argv[2], "test_RealGetWindowClass" ))
        return test_RealGetWindowClass_process( UlongToHandle( strtol( argv[3], NULL, 16 ) ), argv[4], strtol( argv[5], NULL, 0 ) );
    if (argc >= 3)
    {
        test_comctl32_class( argv[2] );
        return;
    }

    test_uxtheme();
    test_IME();
    test_GetClassInfo();
    test_extra_values();

    if (!GetModuleHandleW(0))
    {
        trace("Class test is incompatible with Win9x implementation, skipping\n");
        return;
    }

    ClassTest(hInstance,FALSE);
    ClassTest(hInstance,TRUE);
    ClassTest((HANDLE)((ULONG_PTR)hInstance | 0x1234), FALSE);
    ClassTest((HANDLE)((ULONG_PTR)hInstance | 0x1234), TRUE);
    CreateDialogParamTest(hInstance);
    test_styles();
    test_builtinproc();
    test_ntdll_wndprocs();
    test_wndproc_forwards();
    test_icons();
    test_comctl32_classes();
    test_actctx_classes();
    test_class_name();
    test_class_multithread();
    test_RealGetWindowClass();
    test_builtin_classes();

    /* this test unregisters the Button class so it should be executed at the end */
    test_instances();
}
