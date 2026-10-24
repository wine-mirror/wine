/*
 * Copyright 2025-2026 Jeff Smith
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

#include "d2d1_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

static inline struct d2d_svg_doc *impl_from_ID2D1SvgDocument(ID2D1SvgDocument *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_svg_doc, ID2D1SvgDocument_iface);
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_QueryInterface(ID2D1SvgDocument *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_ID2D1SvgDocument)
            || IsEqualGUID(iid, &IID_ID2D1Resource)
            || IsEqualGUID(iid, &IID_IUnknown))
    {
        ID2D1SvgDocument_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE d2d_svg_doc_AddRef(ID2D1SvgDocument *iface)
{
    struct d2d_svg_doc *doc = impl_from_ID2D1SvgDocument(iface);
    ULONG refcount = InterlockedIncrement(&doc->refcount);

    TRACE("%p increasing refcount to %lu.\n", iface, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE d2d_svg_doc_Release(ID2D1SvgDocument *iface)
{
    struct d2d_svg_doc *doc = impl_from_ID2D1SvgDocument(iface);
    ULONG refcount = InterlockedDecrement(&doc->refcount);

    TRACE("%p decreasing refcount to %lu.\n", iface, refcount);

    if (!refcount)
    {
        ID2D1Factory_Release(doc->factory);
        free(doc);
    }

    return refcount;
}

static void STDMETHODCALLTYPE d2d_svg_doc_GetFactory(ID2D1SvgDocument *iface, ID2D1Factory **factory)
{
    struct d2d_svg_doc *doc = impl_from_ID2D1SvgDocument(iface);

    TRACE("iface %p, factory %p.\n", iface, factory);

    ID2D1Factory_AddRef(*factory = doc->factory);
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_SetViewportSize(ID2D1SvgDocument *iface, D2D1_SIZE_F size)
{
    struct d2d_svg_doc *doc = impl_from_ID2D1SvgDocument(iface);

    TRACE("iface %p, size {%f, %f}.\n", iface, size.width, size.height);

    if (size.width <= 0.0 || size.height <= 0.0)
        return E_INVALIDARG;

    doc->viewport_size = size;
    return S_OK;
}

static D2D1_SIZE_F * STDMETHODCALLTYPE d2d_svg_doc_GetViewportSize(ID2D1SvgDocument *iface, D2D1_SIZE_F *size)
{
    struct d2d_svg_doc *doc = impl_from_ID2D1SvgDocument(iface);

    TRACE("iface %p, size %p.\n", iface, size);

    *size = doc->viewport_size;
    return size;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_SetRoot(ID2D1SvgDocument *iface, ID2D1SvgElement *root)
{
    FIXME("iface %p, root %p stub!\n", iface, root);

    return E_NOTIMPL;
}

static void STDMETHODCALLTYPE d2d_svg_doc_GetRoot(ID2D1SvgDocument *iface, ID2D1SvgElement **root)
{
    FIXME("iface %p, root %p stub!\n", iface, root);
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_FindElementById(ID2D1SvgDocument *iface, const WCHAR *id,
        ID2D1SvgElement **element)
{
    FIXME("iface %p, id %s, element %p stub!\n", iface, debugstr_w(id), element);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_Serialize(ID2D1SvgDocument *iface, IStream *output_xml_stream,
        ID2D1SvgElement *subtree)
{
    FIXME("iface %p, output_xml_stream %p, subtree %p stub!\n", iface, output_xml_stream, subtree);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_Deserialize(ID2D1SvgDocument *iface, IStream *input_xml_stream,
        ID2D1SvgElement **subtree)
{
    FIXME("iface %p, input_xml_stream %p, subtree %p stub!\n", iface, input_xml_stream, subtree);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_CreatePaint(ID2D1SvgDocument *iface, D2D1_SVG_PAINT_TYPE paint_type,
        const D2D1_COLOR_F *color, const WCHAR *id, ID2D1SvgPaint **paint)
{
    FIXME("iface %p, paint_type %d, color %p, id %s, paint %p stub!\n",
            iface, paint_type, color, debugstr_w(id), paint);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_CreateStrokeDashArray(ID2D1SvgDocument *iface,
        const D2D1_SVG_LENGTH *dashes, UINT32 dashes_count, ID2D1SvgStrokeDashArray **stroke_dash_array)
{
    FIXME("iface %p, dashes %p, dashes_count %u, stroke_dash_array %p stub!\n",
            iface, dashes, dashes_count, stroke_dash_array);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_CreatePointCollection(ID2D1SvgDocument *iface,
        const D2D1_POINT_2F *points, UINT32 points_count, ID2D1SvgPointCollection **point_collection)
{
    FIXME("iface %p, points %p, points_count %u, point_collection %p stub!\n",
            iface, points, points_count, point_collection);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE d2d_svg_doc_CreatePathData(ID2D1SvgDocument *iface, const float *segment_data,
        UINT32 segment_data_count, const D2D1_SVG_PATH_COMMAND *commands, UINT32 commands_count,
        ID2D1SvgPathData **path_data)
{
    FIXME("iface %p, segment_data %p, segment_data_count %u, commands %p, commands_count %u, "
            "path_data %p stub!\n",
            iface, segment_data, segment_data_count, commands, commands_count, path_data);

    return E_NOTIMPL;
}

static const struct ID2D1SvgDocumentVtbl d2d_svg_doc_vtbl =
{
    d2d_svg_doc_QueryInterface,
    d2d_svg_doc_AddRef,
    d2d_svg_doc_Release,
    d2d_svg_doc_GetFactory,
    d2d_svg_doc_SetViewportSize,
    d2d_svg_doc_GetViewportSize,
    d2d_svg_doc_SetRoot,
    d2d_svg_doc_GetRoot,
    d2d_svg_doc_FindElementById,
    d2d_svg_doc_Serialize,
    d2d_svg_doc_Deserialize,
    d2d_svg_doc_CreatePaint,
    d2d_svg_doc_CreateStrokeDashArray,
    d2d_svg_doc_CreatePointCollection,
    d2d_svg_doc_CreatePathData,
};

HRESULT d2d_svg_doc_create(struct d2d_device_context *context, IStream *input_xml_stream,
        D2D1_SIZE_F viewport_size, struct d2d_svg_doc **doc)
{
    if (viewport_size.width <= 0.0 || viewport_size.height <= 0.0)
        return E_INVALIDARG;

    if (!(*doc = calloc(1, sizeof(**doc))))
        return E_OUTOFMEMORY;

    (*doc)->ID2D1SvgDocument_iface.lpVtbl = &d2d_svg_doc_vtbl;
    (*doc)->refcount = 1;
    ID2D1Factory_AddRef((*doc)->factory = context->factory);
    (*doc)->viewport_size = viewport_size;
    TRACE("Created svg document %p.\n", *doc);

    return S_OK;
}
