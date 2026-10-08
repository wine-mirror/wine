/*
 * Tests for Windows.Data.Xml
 *
 * Copyright 2026 Vibhav Pant for CodeWeavers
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

#define COBJMACROS

#include <windows.h>
#include <ole2.h>

#include <initguid.h>
#include <roapi.h>
#include <winstring.h>

#define WIDL_using_Windows_Data_Xml_Dom
#include <windows.data.xml.dom.h>

#include <wine/test.h>

#define check_interface(a, b, c) check_interface_(__LINE__, a, b, c)
static void check_interface_(unsigned int line, void *iface_ptr, REFIID iid, BOOL supported)
{
    IUnknown *iface = iface_ptr;
    HRESULT hr, expected_hr;
    IUnknown *unk;

    expected_hr = supported ? S_OK : E_NOINTERFACE;

    hr = IUnknown_QueryInterface(iface, iid, (void **)&unk);
    ok_(__FILE__, line)(hr == expected_hr, "Got hr %#lx, expected %#lx.\n", hr, expected_hr);
    if (SUCCEEDED(hr))
        IUnknown_Release(unk);
}

static void test_IXmlDocumentStatics(void)
{
    static const WCHAR *doc_class_name = RuntimeClass_Windows_Data_Xml_Dom_XmlDocument;

    IActivationFactory *factory;
    HSTRING_HEADER hdr;
    IInspectable *doc;
    HSTRING str;
    HRESULT hr;

    WindowsCreateStringReference(doc_class_name, wcslen(doc_class_name), &hdr, &str);
    hr = RoGetActivationFactory(str, &IID_IActivationFactory, (void **)&factory);
    todo_wine ok(hr == S_OK || broken(hr == REGDB_E_CLASSNOTREG), "got hr %#lx\n", hr);
    if (hr == REGDB_E_CLASSNOTREG)
    {
        todo_wine win_skip("%s runtimeclass not registered, skipping.\n", debugstr_w(doc_class_name));
        return;
    }

    check_interface(factory, &IID_IUnknown, TRUE);
    check_interface(factory, &IID_IInspectable, TRUE);
    check_interface(factory, &IID_IAgileObject, TRUE);
    check_interface(factory, &IID_IXmlDocumentStatics, TRUE);

    hr = IActivationFactory_ActivateInstance(factory, &doc);
    ok(hr == S_OK, "Unexpected hr %#lx.\n", hr);

    check_interface(doc, &IID_IUnknown, TRUE);
    check_interface(doc, &IID_IAgileObject, TRUE);
    check_interface(doc, &IID_IXmlDocument, TRUE);
    check_interface(doc, &IID_IXmlNode, TRUE);
    check_interface(doc, &IID_IXmlNodeSelector, TRUE);
    check_interface(doc, &IID_IXmlNodeSerializer, TRUE);

    IInspectable_Release(doc);
    IActivationFactory_Release(factory);
}

static void test_CreateAttributeNS(void)
{
    static const WCHAR *doc_class_name = RuntimeClass_Windows_Data_Xml_Dom_XmlDocument;
    IInspectable *object;
    IXmlAttribute *attr;
    HSTRING_HEADER hdr;
    IXmlDocument *doc;
    HSTRING str;
    HRESULT hr;

    WindowsCreateStringReference(doc_class_name, wcslen(doc_class_name), &hdr, &str);
    hr = RoActivateInstance(str, (IInspectable **)&object);
    todo_wine ok(hr == S_OK || broken(hr == REGDB_E_CLASSNOTREG), "got hr %#lx\n", hr);
    if (hr == REGDB_E_CLASSNOTREG)
    {
        todo_wine win_skip("%s runtimeclass not registered, skipping.\n", debugstr_w(doc_class_name));
        return;
    }

    hr = IInspectable_QueryInterface(object, &IID_IXmlDocument, (void **)&doc);
    ok(hr == S_OK, "Unexpected hr %#lx.\n", hr);
    IInspectable_Release(object);

    attr = (void *)0x1;
    hr = IXmlDocument_CreateAttributeNS(doc, NULL, NULL, &attr);
    ok(hr == E_INVALIDARG, "Unexpected hr %#lx.\n", hr);
    ok(!attr, "Unexpected value %p.\n", attr);

    WindowsCreateStringReference(L"foo", wcslen(L"foo"), &hdr, &str);
    hr = IXmlDocument_CreateAttributeNS(doc, NULL, str, &attr);
    ok(hr == S_OK, "Unexpected hr %#lx.\n", hr);
    check_interface(attr, &IID_IUnknown, TRUE);
    check_interface(attr, &IID_IInspectable, TRUE);
    check_interface(attr, &IID_IAgileObject, TRUE);
    check_interface(attr, &IID_IXmlNode, TRUE);
    check_interface(attr, &IID_IXmlNodeSelector, TRUE);
    check_interface(attr, &IID_IXmlNodeSerializer, TRUE);
    IXmlAttribute_Release(attr);

    IXmlDocument_Release(doc);
}

START_TEST(winrt)
{
    HRESULT hr;

    hr = RoInitialize(RO_INIT_MULTITHREADED);
    ok(hr == S_OK, "RoInitialize() failed: %#lx.\n", hr);

    test_IXmlDocumentStatics();
    test_CreateAttributeNS();

    RoUninitialize();
}
