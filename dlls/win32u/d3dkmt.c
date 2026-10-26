/*
 * Copyright 2024 Rémi Bernon for CodeWeavers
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

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <assert.h>
#include <pthread.h>

#include "ntstatus.h"
#include "ntgdi_private.h"
#include "win32u_private.h"
#include "ntuser_private.h"

#include <d3d9types.h>
#include <dxgi.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d12.h>

WINE_DEFAULT_DEBUG_CHANNEL(d3dkmt);

/* D3DKMT runtime descriptors */

struct d3dkmt_dxgi_desc
{
    UINT                        size;
    UINT                        version;
    UINT                        width;
    UINT                        height;
    DXGI_FORMAT                 format;
    UINT                        unknown_0;
    UINT                        unknown_1;
    UINT                        keyed_mutex;
    D3DKMT_HANDLE               mutex_handle;
    D3DKMT_HANDLE               sync_handle;
    UINT                        nt_shared;
    UINT                        unknown_2;
    UINT                        unknown_3;
    UINT                        unknown_4;
};

struct d3dkmt_d3d9_desc
{
    struct d3dkmt_dxgi_desc     dxgi;
    D3DFORMAT                   format;
    D3DRESOURCETYPE             type;
    UINT                        usage;
    union
    {
        struct
        {
            UINT                unknown_0;
            UINT                width;
            UINT                height;
            UINT                levels;
            UINT                depth;
        } texture;
        struct
        {
            UINT                unknown_0;
            UINT                unknown_1;
            UINT                unknown_2;
            UINT                width;
            UINT                height;
        } surface;
        struct
        {
            UINT                unknown_0;
            UINT                width;
            UINT                format;
            UINT                unknown_1;
            UINT                unknown_2;
        } buffer;
    };
};

C_ASSERT( sizeof(struct d3dkmt_d3d9_desc) == 0x58 );

struct d3dkmt_d3d11_desc
{
    struct d3dkmt_dxgi_desc     dxgi;
    D3D11_RESOURCE_DIMENSION    dimension;
    union
    {
        D3D10_BUFFER_DESC       d3d10_buf;
        D3D10_TEXTURE1D_DESC    d3d10_1d;
        D3D10_TEXTURE2D_DESC    d3d10_2d;
        D3D10_TEXTURE3D_DESC    d3d10_3d;
        D3D11_BUFFER_DESC       d3d11_buf;
        D3D11_TEXTURE1D_DESC    d3d11_1d;
        D3D11_TEXTURE2D_DESC    d3d11_2d;
        D3D11_TEXTURE3D_DESC    d3d11_3d;
    };
};

C_ASSERT( sizeof(struct d3dkmt_d3d11_desc) == 0x68 );

struct d3dkmt_d3d12_desc
{
    struct d3dkmt_d3d11_desc    d3d11;
    UINT                        unknown_5[4];
    UINT                        resource_size;
    UINT                        unknown_6[7];
    UINT                        resource_align;
    UINT                        unknown_7[9];
    union
    {
        D3D12_RESOURCE_DESC     desc;
        D3D12_RESOURCE_DESC1    desc1;
    };
    UINT64                      unknown_8[1];
};

C_ASSERT( sizeof(struct d3dkmt_d3d12_desc) == 0x108 );
C_ASSERT( offsetof(struct d3dkmt_d3d12_desc, unknown_5) == sizeof(struct d3dkmt_d3d11_desc) );

union d3dkmt_desc
{
    struct d3dkmt_dxgi_desc     dxgi;
    struct d3dkmt_d3d9_desc     d3d9;
    struct d3dkmt_d3d11_desc    d3d11;
    struct d3dkmt_d3d12_desc    d3d12;
};

struct d3dkmt_object
{
    enum d3dkmt_type    type;           /* object type */
    D3DKMT_HANDLE       local;          /* object local handle */
    D3DKMT_HANDLE       global;         /* object global handle */
    BOOL                shared;         /* object is shared using nt handles */
    HANDLE              handle;         /* internal handle of the server object */
    struct fd_desc      fd_desc;        /* host specific fd metadata */
};

struct d3dkmt_mutex
{
    struct d3dkmt_object obj;
    BOOL owned;
};

struct d3dkmt_sync
{
    struct d3dkmt_object obj;
};

struct d3dkmt_resource
{
    struct d3dkmt_object obj;
    D3DKMT_HANDLE allocation;
};

struct d3dkmt_allocation
{
    struct d3dkmt_object obj;
    struct d3dkmt_resource *resource;
};

struct d3dkmt_adapter
{
    struct d3dkmt_object obj;
    struct vulkan_physical_device *physical_device;
};

struct d3dkmt_device
{
    struct d3dkmt_object obj;
};

struct d3dkmt_vidpn_source
{
    D3DKMT_VIDPNSOURCEOWNER_TYPE type;      /* VidPN source owner type */
    D3DDDI_VIDEO_PRESENT_SOURCE_ID id;      /* VidPN present source id */
    D3DKMT_HANDLE device;                   /* Kernel mode device context */
    struct list entry;                      /* List entry */
};

/* constant swapchain description, in the swapchain objects runtime data */
struct swapchain_desc
{
    D3DKMT_HANDLE resources[3];
    D3DKMT_HANDLE mutex;
    D3DKMT_HANDLE sync;
    HWND toplevel;
    HWND hwnd;
    SIZE size;
};

struct swapchain_state
{
    UINT free_mask;
};

struct d3dkmt_swapchain
{
    struct d3dkmt_object obj;
    struct swapchain_desc desc;
    struct d3dkmt_resource *resources[3];
    struct d3dkmt_mutex *mutex;
    struct d3dkmt_sync *sync;
};

static const struct fd_desc no_fd;
static pthread_mutex_t d3dkmt_lock = PTHREAD_MUTEX_INITIALIZER;
static struct list d3dkmt_vidpn_sources = LIST_INIT( d3dkmt_vidpn_sources );   /* VidPN source information list */

static struct d3dkmt_object **objects, **objects_end, **objects_next;

#define D3DKMT_HANDLE_BIT  0x40000000

static BOOL is_d3dkmt_global( D3DKMT_HANDLE handle )
{
    return (handle & 0xc0000000) && (handle & 0x3f) == 2;
}

static D3DKMT_HANDLE index_to_handle( int index )
{
    return (index << 6) | D3DKMT_HANDLE_BIT;
}

static int handle_to_index( D3DKMT_HANDLE handle )
{
    return (handle & ~0xc0000000) >> 6;
}

static NTSTATUS init_handle_table(void)
{
    if (!(objects = calloc( 1024, sizeof(*objects) ))) return STATUS_NO_MEMORY;
    objects_end = objects + 1024;
    objects_next = objects;
    return STATUS_SUCCESS;
}

static struct d3dkmt_object **grow_handle_table(void)
{
    size_t old_capacity = objects_end - objects, max_capacity = handle_to_index( D3DKMT_HANDLE_BIT - 1 );
    unsigned int new_capacity = old_capacity * 3 / 2;
    struct d3dkmt_object **tmp;

    if (new_capacity > max_capacity) new_capacity = max_capacity;
    if (new_capacity <= old_capacity) return NULL; /* exhausted handle capacity */

    if (!(tmp = realloc( objects, new_capacity * sizeof(*objects) ))) return NULL;
    memset( tmp + old_capacity, 0, (new_capacity - old_capacity) * sizeof(*tmp) );

    objects = tmp;
    objects_end = tmp + new_capacity;
    objects_next = tmp + old_capacity;

    return objects_next;
}

/* allocate a d3dkmt object with a local handle */
static NTSTATUS alloc_object_handle( struct d3dkmt_object *object )
{
    struct d3dkmt_object **entry;

    pthread_mutex_lock( &d3dkmt_lock );
    if (!objects && init_handle_table()) goto done;

    for (entry = objects_next; entry < objects_end; entry++) if (!*entry) break;
    if (entry == objects_end)
    {
        for (entry = objects; entry < objects_next; entry++) if (!*entry) break;
        if (entry == objects_next && !(entry = grow_handle_table())) goto done;
    }

    object->local = index_to_handle( entry - objects );
    objects_next = entry + 1;
    *entry = object;

done:
    pthread_mutex_unlock( &d3dkmt_lock );
    return object->local ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

/* free a d3dkmt local object handle */
static void free_object_handle( struct d3dkmt_object *object )
{
    unsigned int index = handle_to_index( object->local );

    pthread_mutex_lock( &d3dkmt_lock );
    assert( objects + index < objects_end && objects[index] == object );
    objects[index] = NULL;
    object->local = 0;
    pthread_mutex_unlock( &d3dkmt_lock );
}

/* return a pointer to a generic d3dkmt object from its local handle, use type-specific helpers below instead */
static struct d3dkmt_object *get_d3dkmt_object( D3DKMT_HANDLE local, enum d3dkmt_type type )
{
    unsigned int index = handle_to_index( local );
    struct d3dkmt_object *object;

    pthread_mutex_lock( &d3dkmt_lock );
    if (objects + index >= objects_end) object = NULL;
    else object = objects[index];
    pthread_mutex_unlock( &d3dkmt_lock );

    if (!object || object->local != local || (type != -1 && object->type != type)) return NULL;
    return object;
}

/* allocate memory for a generic d3dkmt object, use type-specific helpers below instead */
static NTSTATUS d3dkmt_object_alloc( UINT size, enum d3dkmt_type type, void **obj )
{
    struct d3dkmt_object *object;

    if (!(object = calloc( 1, size ))) return STATUS_NO_MEMORY;
    object->type = type;

    *obj = object;
    return STATUS_SUCCESS;
}

/* create a global generic D3DKMT object, with optional NT sharing, use type-specific helpers below instead */
static NTSTATUS d3dkmt_object_create( struct d3dkmt_object *object, int fd, struct fd_desc fd_desc,
                                      UINT value, BOOL shared, const void *runtime, UINT runtime_size )
{
    NTSTATUS status;

#ifdef __APPLE__
    if (fd_desc.type == FD_MACH_PORT)
    {
        if (!MACH_PORT_VALID(fd)) return STATUS_INVALID_PARAMETER;
        wine_server_send_mach_port( fd );
    }
    else
#endif /* __APPLE__ */
    if (fd_desc.type) wine_server_send_fd( fd );

    SERVER_START_REQ( d3dkmt_object_create )
    {
        req->type = object->type;
        req->fd = fd;
        req->value = value;
        req->fd_desc = fd_desc;
        if (runtime_size) wine_server_add_data( req, runtime, runtime_size );
        status = wine_server_call( req );
        object->handle = wine_server_ptr_handle( reply->handle );
        object->global = reply->global;
        object->shared = shared;
        object->fd_desc = fd_desc;
    }
    SERVER_END_REQ;

    if (!status) status = alloc_object_handle( object );

    if (status) WARN( "Failed to create global object for %p, status %#x\n", object, status );
    else TRACE( "Created global object %#x for %p/%#x\n", object->global, object, object->local );
    return status;
}

static NTSTATUS d3dkmt_object_update( struct d3dkmt_object *object, const void *runtime, UINT runtime_size )
{
    NTSTATUS status;

    SERVER_START_REQ( d3dkmt_object_update )
    {
        req->type = object->type;
        req->global = object->global;
        if (runtime_size) wine_server_add_data( req, runtime, runtime_size );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    if (status) WARN( "Failed to update object %#x/%p global %#x, status %#x\n", object->local, object, object->global, status );
    else TRACE( "Updated object %#x/%p global %#x\n", object->local, object, object->global );
    return status;
}

/* open a global generic D3DKMT object and its handles, use type-specific helpers below instead */
static NTSTATUS d3dkmt_object_open( struct d3dkmt_object *obj, D3DKMT_HANDLE global, HANDLE handle,
                                    void *runtime, UINT *runtime_size )
{
    NTSTATUS status;

    SERVER_START_REQ( d3dkmt_object_open )
    {
        req->type = obj->type;
        req->global = global;
        req->handle = wine_server_obj_handle( handle );
        if (runtime) wine_server_set_reply( req, runtime, *runtime_size );
        status = wine_server_call( req );
        obj->handle = wine_server_ptr_handle( reply->handle );
        obj->global = reply->global;
        obj->shared = !global;
        obj->fd_desc = reply->fd_desc;
        *runtime_size = reply->runtime_size;
    }
    SERVER_END_REQ;
    if (!status) status = alloc_object_handle( obj );

    if (status) WARN( "Failed to open global object %#x/%p, status %#x\n", global, handle, status );
    else TRACE( "Opened global object %#x/%p as %p/%#x\n", global, handle, obj, obj->local );
    return status;
}

static NTSTATUS d3dkmt_object_query( enum d3dkmt_type type, D3DKMT_HANDLE global, HANDLE handle,
                                     UINT *runtime_size )
{
    NTSTATUS status;

    SERVER_START_REQ( d3dkmt_object_query )
    {
        req->type = type;
        req->global = global;
        req->handle = wine_server_obj_handle( handle );
        status = wine_server_call( req );
        *runtime_size = reply->runtime_size;
    }
    SERVER_END_REQ;

    if (status) WARN( "Failed to query global object %#x/%p, status %#x\n", global, handle, status );
    else TRACE( "Found global object %#x/%p with runtime size %#x\n", global, handle, *runtime_size );
    return status;
}

/* free a generic d3dkmt object and its handles, use type-specific helpers below instead */
static void d3dkmt_object_free( struct d3dkmt_object *object )
{
    TRACE( "object %p/%#x, global %#x\n", object, object->local, object->global );
    if (object->local) free_object_handle( object );
    if (object->handle) NtClose( object->handle );
    free( object );
}

static void d3dkmt_adapter_free( struct d3dkmt_adapter *adapter )
{
    if (adapter) d3dkmt_object_free( &adapter->obj );
}

static NTSTATUS d3dkmt_adapter_alloc( struct d3dkmt_adapter **ret )
{
    struct d3dkmt_adapter *adapter;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*adapter), D3DKMT_ADAPTER, (void **)&adapter ))) goto done;
    if ((status = alloc_object_handle( &adapter->obj ))) d3dkmt_adapter_free( adapter );
done:
    *ret = status ? NULL : adapter;
    return status;
}

static struct d3dkmt_adapter *get_d3dkmt_adapter( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_ADAPTER ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_adapter, obj );
}

static void d3dkmt_allocation_free( struct d3dkmt_allocation *allocation )
{
    if (allocation) d3dkmt_object_free( &allocation->obj );
}

static NTSTATUS d3dkmt_allocation_alloc( struct d3dkmt_allocation **ret )
{
    struct d3dkmt_allocation *allocation;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*allocation), D3DKMT_ALLOCATION, (void **)&allocation ))) goto done;
    if ((status = alloc_object_handle( &allocation->obj ))) d3dkmt_allocation_free( allocation );
done:
    *ret = status ? NULL : allocation;
    return status;
}

static struct d3dkmt_allocation *get_d3dkmt_allocation( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_ALLOCATION ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_allocation, obj );
}

static void d3dkmt_device_free( struct d3dkmt_device *device )
{
    if (device) d3dkmt_object_free( &device->obj );
}

static NTSTATUS d3dkmt_device_alloc( struct d3dkmt_device **ret )
{
    struct d3dkmt_device *device;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*device), D3DKMT_DEVICE, (void **)&device ))) goto done;
    if ((status = alloc_object_handle( &device->obj ))) d3dkmt_device_free( device );
done:
    *ret = status ? NULL : device;
    return status;
}

static struct d3dkmt_device *get_d3dkmt_device( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_DEVICE ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_device, obj );
}

static void d3dkmt_mutex_free( struct d3dkmt_mutex *mutex )
{
    if (mutex) d3dkmt_object_free( &mutex->obj );
}

static NTSTATUS d3dkmt_mutex_create( UINT value, BOOL shared, const void *runtime, UINT runtime_size, struct d3dkmt_mutex **ret )
{
    struct d3dkmt_mutex *mutex;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*mutex), D3DKMT_MUTEX, (void **)&mutex ))) goto done;
    if ((status = d3dkmt_object_create( &mutex->obj, -1, no_fd, value, shared, runtime, runtime_size ))) d3dkmt_mutex_free( mutex );
done:
    *ret = status ? NULL : mutex;
    return status;
}

static NTSTATUS d3dkmt_mutex_open( D3DKMT_HANDLE global, HANDLE handle, void *runtime, UINT *runtime_size, struct d3dkmt_mutex **ret )
{
    struct d3dkmt_mutex *mutex;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*mutex), D3DKMT_MUTEX, (void **)&mutex ))) goto done;
    if ((status = d3dkmt_object_open( &mutex->obj, global, handle, runtime, runtime_size ))) d3dkmt_mutex_free( mutex );
done:
    *ret = status ? NULL : mutex;
    return status;
}

static struct d3dkmt_mutex *get_d3dkmt_mutex( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_MUTEX ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_mutex, obj );
}

static void d3dkmt_resource_free( struct d3dkmt_resource *resource )
{
    if (resource) d3dkmt_object_free( &resource->obj );
}

static NTSTATUS d3dkmt_resource_alloc( struct d3dkmt_resource **ret )
{
    struct d3dkmt_resource *resource;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*resource), D3DKMT_RESOURCE, (void **)&resource ))) goto done;
    if ((status = alloc_object_handle( &resource->obj ))) d3dkmt_resource_free( resource );
done:
    *ret = status ? NULL : resource;
    return status;
}

static NTSTATUS d3dkmt_resource_create( int fd, struct fd_desc fd_desc, BOOL shared, const void *runtime,
                                        UINT runtime_size, struct d3dkmt_resource **ret )
{
    struct d3dkmt_resource *resource;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*resource), D3DKMT_RESOURCE, (void **)&resource ))) goto done;
    if ((status = d3dkmt_object_create( &resource->obj, fd, fd_desc, 0, shared, runtime, runtime_size ))) d3dkmt_resource_free( resource );
done:
    *ret = status ? NULL : resource;
    return status;
}

static NTSTATUS d3dkmt_resource_open( D3DKMT_HANDLE global, HANDLE handle, void *runtime, UINT *runtime_size, struct d3dkmt_resource **ret )
{
    struct d3dkmt_resource *resource;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*resource), D3DKMT_RESOURCE, (void **)&resource ))) goto done;
    if ((status = d3dkmt_object_open( &resource->obj, global, handle, runtime, runtime_size ))) d3dkmt_resource_free( resource );
done:
    *ret = status ? NULL : resource;
    return status;
}

static struct d3dkmt_resource *get_d3dkmt_resource( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_RESOURCE ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_resource, obj );
}

static void d3dkmt_sync_free( struct d3dkmt_sync *sync )
{
    if (sync) d3dkmt_object_free( &sync->obj );
}

static NTSTATUS d3dkmt_sync_alloc( struct d3dkmt_sync **ret )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*sync), D3DKMT_SYNC, (void **)&sync ))) goto done;
    if ((status = alloc_object_handle( &sync->obj ))) d3dkmt_sync_free( sync );
done:
    *ret = status ? NULL : sync;
    return status;
}

static NTSTATUS d3dkmt_sync_create( int fd, struct fd_desc fd_desc, BOOL shared, struct d3dkmt_sync **ret )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*sync), D3DKMT_SYNC, (void **)&sync ))) goto done;
    if ((status = d3dkmt_object_create( &sync->obj, fd, fd_desc, 0, shared, NULL, 0 ))) d3dkmt_sync_free( sync );
done:
    *ret = status ? NULL : sync;
    return status;
}

static NTSTATUS d3dkmt_sync_open( D3DKMT_HANDLE global, HANDLE handle, struct d3dkmt_sync **ret )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;
    UINT dummy = 0;

    if ((status = d3dkmt_object_alloc( sizeof(*sync), D3DKMT_SYNC, (void **)&sync ))) goto done;
    if ((status = d3dkmt_object_open( &sync->obj, global, handle, NULL, &dummy ))) d3dkmt_sync_free( sync );
done:
    *ret = status ? NULL : sync;
    return status;
}

static struct d3dkmt_sync *get_d3dkmt_sync( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_SYNC ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_sync, obj );
}

static struct vulkan_instance *d3dkmt_vulkan_instance; /* Vulkan instance for D3DKMT functions */

static void d3dkmt_init_vulkan(void)
{
    static const struct vulkan_instance_extensions extensions =
    {
        .has_VK_KHR_get_physical_device_properties2 = 1,
        .has_VK_KHR_external_fence_capabilities = 1,
    };

    d3dkmt_vulkan_instance = vulkan_instance_create( &extensions );
    if (!d3dkmt_vulkan_instance) WARN( "Failed to create the vulkan instance\n" );
}

static struct vulkan_instance *get_d3dkmt_vulkan_instance(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once( &once, d3dkmt_init_vulkan );
    return d3dkmt_vulkan_instance;
}

static unsigned int validate_open_object_attributes( const OBJECT_ATTRIBUTES *attr )
{
    if (!attr || attr->Length != sizeof(*attr)) return STATUS_INVALID_PARAMETER;

    if (attr->ObjectName)
    {
        if ((ULONG_PTR)attr->ObjectName->Buffer & (sizeof(WCHAR) - 1)) return STATUS_DATATYPE_MISALIGNMENT;
        if (attr->ObjectName->Length & (sizeof(WCHAR) - 1)) return STATUS_OBJECT_NAME_INVALID;
    }
    else if (attr->RootDirectory) return STATUS_OBJECT_NAME_INVALID;

    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIOpenAdapterFromHdc    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenAdapterFromHdc( D3DKMT_OPENADAPTERFROMHDC *desc )
{
    FIXME( "(%p): stub\n", desc );
    return STATUS_NO_MEMORY;
}

static struct d3dkmt_object *get_allocation_resource_object( struct d3dkmt_object *object )
{
    struct d3dkmt_allocation *allocation = CONTAINING_RECORD( object, struct d3dkmt_allocation, obj );
    return allocation->resource ? &allocation->resource->obj : object;
}

static D3DKMT_FD_DESC_WINE wine_server_get_d3dkmt_fd_desc( struct fd_desc desc )
{
    D3DKMT_FD_DESC_WINE d3dkmt = {0};

    switch (desc.type)
    {
    case FD_NONE: d3dkmt.Type = D3DKMT_FD_NONE_WINE; return d3dkmt;
    case FD_OPAQUE: d3dkmt.Type = D3DKMT_FD_OPAQUE_WINE; return d3dkmt;
    case FD_DMA_BUF:
        d3dkmt.Type = D3DKMT_FD_DMA_BUF_WINE;
        d3dkmt.FourCC = desc.format;
        d3dkmt.Modifier = desc.dma_buf.modifier;
        d3dkmt.Offset = desc.dma_buf.offset;
        d3dkmt.Stride = desc.dma_buf.stride;
        return d3dkmt;
    case FD_MACH_PORT:
        d3dkmt.Type = D3DKMT_MACH_PORT_WINE;
        d3dkmt.Format = desc.format;
        d3dkmt.Plane = desc.mach_port.plane;
        d3dkmt.Width = desc.mach_port.width;
        d3dkmt.Height = desc.mach_port.height;
        d3dkmt.Levels = desc.mach_port.levels;
        return d3dkmt;
    }

    FIXME( "Unsupported fd_desc type %#x\n", desc.type );
    return d3dkmt;
}

struct fd_desc wine_server_fd_desc_from_d3dkmt( D3DKMT_FD_DESC_WINE d3dkmt )
{
    struct fd_desc desc = {0};

    switch (d3dkmt.Type)
    {
    case D3DKMT_FD_NONE_WINE: desc.type = FD_NONE; return desc;
    case D3DKMT_FD_OPAQUE_WINE: desc.type = FD_OPAQUE; return desc;
    case D3DKMT_FD_DMA_BUF_WINE:
        desc.type = FD_DMA_BUF;
        desc.format = d3dkmt.FourCC;
        desc.dma_buf.modifier = d3dkmt.Modifier;
        desc.dma_buf.offset = d3dkmt.Offset;
        desc.dma_buf.stride = d3dkmt.Stride;
        return desc;
    case D3DKMT_MACH_PORT_WINE:
        desc.type = FD_MACH_PORT;
        desc.format = d3dkmt.Format;
        desc.mach_port.plane = d3dkmt.Plane;
        desc.mach_port.width = d3dkmt.Width;
        desc.mach_port.height = d3dkmt.Height;
        desc.mach_port.levels = d3dkmt.Levels;
        return desc;
    }

    FIXME( "Unsupported D3DKMT_FD_TYPE_WINE %#x\n", d3dkmt.Type );
    return desc;
}

/******************************************************************************
 *           NtGdiDdDDIEscape    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIEscape( const D3DKMT_ESCAPE *desc )
{
    switch (desc->Type)
    {
    case D3DKMT_ESCAPE_UPDATE_RESOURCE_WINE:
    {
        struct d3dkmt_resource *resource;

        TRACE( "D3DKMT_ESCAPE_UPDATE_RESOURCE_WINE hContext %#x, pPrivateDriverData %p, PrivateDriverDataSize %#x\n",
               desc->hContext, desc->pPrivateDriverData, desc->PrivateDriverDataSize );

        if (!(resource = get_d3dkmt_resource( desc->hContext ))) return STATUS_INVALID_PARAMETER;
        return d3dkmt_object_update( &resource->obj, desc->pPrivateDriverData, desc->PrivateDriverDataSize );
    }

    case D3DKMT_ESCAPE_SET_PRESENT_RECT_WINE:
    {
        HWND hwnd = UlongToHandle( desc->hContext );
        RECT *rect = desc->pPrivateDriverData;
        UINT dpi = get_dpi_for_window( hwnd );
        WND *win;

        if (desc->PrivateDriverDataSize != sizeof(*rect)) return STATUS_INVALID_PARAMETER;

        TRACE( "hwnd %p, rect %s\n", hwnd, wine_dbgstr_rect( rect ) );
        if (!(win = get_win_ptr( hwnd ))) return STATUS_INVALID_PARAMETER;
        win->present_rect = map_dpi_rect( *rect, get_thread_dpi(), dpi );
        release_win_ptr( win );

        return STATUS_SUCCESS;
    }

    case D3DKMT_ESCAPE_GET_FD_DESC_WINE:
    {
        D3DKMT_FD_DESC_WINE d3dkmt_desc, *ret = desc->pPrivateDriverData;
        struct d3dkmt_object *object;

        TRACE( "D3DKMT_ESCAPE_GET_FD_DESC_WINE hContext %#x, pPrivateDriverData %p, PrivateDriverDataSize %#x\n",
               desc->hContext, desc->pPrivateDriverData, desc->PrivateDriverDataSize );

        if (!(object = get_d3dkmt_object( desc->hContext, -1 ))) return STATUS_INVALID_PARAMETER;
        /* We currently attach the fds to the resources directly, use the resource if an allocation handle is queried */
        if (object->type == D3DKMT_ALLOCATION) object = get_allocation_resource_object( object );
        d3dkmt_desc = wine_server_get_d3dkmt_fd_desc( object->fd_desc );
        memcpy( ret, &d3dkmt_desc, min( desc->PrivateDriverDataSize, sizeof(d3dkmt_desc) ) );
        return STATUS_SUCCESS;
    }

    case D3DKMT_ESCAPE_GET_UNIX_FD_WINE:
    {
        struct d3dkmt_object *object;
        NTSTATUS status;
        int fd;

        TRACE( "D3DKMT_ESCAPE_GET_UNIX_FD_WINE hContext %#x, pPrivateDriverData %p, PrivateDriverDataSize %#x\n",
               desc->hContext, desc->pPrivateDriverData, desc->PrivateDriverDataSize );

        if (desc->PrivateDriverDataSize != sizeof(fd)) return STATUS_INVALID_PARAMETER;
        if (!(object = get_d3dkmt_object( desc->hContext, -1 ))) return STATUS_INVALID_PARAMETER;
        /* We currently attach the fds to the resources directly, use the resource if an allocation handle is queried */
        if (object->type == D3DKMT_ALLOCATION) object = get_allocation_resource_object( object );
        if (object->fd_desc.type == FD_NONE) return STATUS_INVALID_PARAMETER;
        if (object->fd_desc.type == FD_MACH_PORT) return STATUS_INVALID_PARAMETER;

        if ((status = wine_server_handle_to_fd( object->handle, GENERIC_ALL, &fd, NULL )))
        {
            WARN( "Failed to receive object %p/%#x fd, status %#x\n", object, desc->hContext, status );
            return status;
        }

        *(int *)desc->pPrivateDriverData = fd;
        return STATUS_SUCCESS;
    }

    case D3DKMT_ESCAPE_GET_MACH_PORT_WINE:
#ifdef __APPLE__
    {
        struct d3dkmt_object *object;
        mach_port_t port;
        NTSTATUS status;

        TRACE( "D3DKMT_ESCAPE_GET_MACH_PORT_WINE hContext %#x, pPrivateDriverData %p, PrivateDriverDataSize %#x\n",
               desc->hContext, desc->pPrivateDriverData, desc->PrivateDriverDataSize );

        if (desc->PrivateDriverDataSize != sizeof(port)) return STATUS_INVALID_PARAMETER;
        if (!(object = get_d3dkmt_object( desc->hContext, -1 ))) return STATUS_INVALID_PARAMETER;
        /* We currently attach the fds to the resources directly, use the resource if an allocation handle is queried */
        if (object->type == D3DKMT_ALLOCATION) object = get_allocation_resource_object( object );
        if (object->fd_desc.type != FD_MACH_PORT) return STATUS_INVALID_PARAMETER;

        if ((status = wine_server_handle_to_mach_port( object->handle, GENERIC_ALL, &port )))
        {
            WARN( "Failed to receive object %p/%#x fd, status %#x\n", object, desc->hContext, status );
            return status;
        }

        *(mach_port_t *)desc->pPrivateDriverData = port;
        return STATUS_SUCCESS;
    }
#else
        ERR( "D3DKMT_ESCAPE_GET_MACH_PORT_WINE not supported\n" );
        return STATUS_NOT_SUPPORTED;
#endif /* __APPLE__ */

    default:
        FIXME( "(%p): stub\n", desc );
        return STATUS_NO_MEMORY;
    }
}

/******************************************************************************
 *           NtGdiDdDDICloseAdapter    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICloseAdapter( const D3DKMT_CLOSEADAPTER *desc )
{
    struct d3dkmt_adapter *adapter;

    TRACE( "(%p)\n", desc );

    if (!desc || !desc->hAdapter) return STATUS_INVALID_PARAMETER;
    if (!(adapter = get_d3dkmt_adapter( desc->hAdapter ))) return STATUS_INVALID_PARAMETER;

    d3dkmt_adapter_free( adapter );
    return STATUS_SUCCESS;
}

static struct vulkan_physical_device *get_vulkan_physical_device( struct vulkan_instance *instance, const LUID *luid )
{
    GUID uuid;

    if (!get_gpu_uuid_from_luid( luid, &uuid ))
    {
        WARN( "Failed to find Vulkan device with LUID %08x:%08x.\n", luid->HighPart, luid->LowPart );
        return NULL;
    }

    for (UINT i = 0; i < instance->physical_device_count; ++i)
    {
        VkPhysicalDeviceIDProperties id = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 properties2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
        struct vulkan_physical_device *physical_device = instance->physical_devices + i;

        instance->p_vkGetPhysicalDeviceProperties2KHR( physical_device->host.physical_device, &properties2 );
        if (IsEqualGUID( &uuid, id.deviceUUID )) return physical_device;
    }

    return NULL;
}

/******************************************************************************
 *           NtGdiDdDDIOpenAdapterFromLuid    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenAdapterFromLuid( D3DKMT_OPENADAPTERFROMLUID *desc )
{
    struct vulkan_instance *instance;
    struct d3dkmt_adapter *adapter;
    NTSTATUS status;

    if ((status = d3dkmt_adapter_alloc( &adapter ))) return status;

    if (!(instance = get_d3dkmt_vulkan_instance())) WARN( "Vulkan is unavailable.\n" );
    else adapter->physical_device = get_vulkan_physical_device( instance, &desc->AdapterLuid );
    if (!adapter->physical_device) WARN( "Failed to find Vulkan physical device\n" );

    desc->hAdapter = adapter->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDICreateDevice    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateDevice( D3DKMT_CREATEDEVICE *desc )
{
    struct d3dkmt_adapter *adapter;
    struct d3dkmt_device *device;
    NTSTATUS status;

    TRACE( "(%p)\n", desc );

    if (!desc) return STATUS_INVALID_PARAMETER;
    if (desc->Flags.LegacyMode || desc->Flags.RequestVSync || desc->Flags.DisableGpuTimeout) FIXME( "Flags unsupported.\n" );

    if (!(adapter = get_d3dkmt_adapter( desc->hAdapter ))) return STATUS_INVALID_PARAMETER;
    if ((status = d3dkmt_device_alloc( &device ))) return status;

    desc->hDevice = device->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIDestroyDevice    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIDestroyDevice( const D3DKMT_DESTROYDEVICE *desc )
{
    D3DKMT_SETVIDPNSOURCEOWNER set_owner_desc = {0};
    struct d3dkmt_device *device;

    TRACE( "(%p)\n", desc );

    if (!desc || !desc->hDevice) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( desc->hDevice ))) return STATUS_INVALID_PARAMETER;

    set_owner_desc.hDevice = desc->hDevice;
    NtGdiDdDDISetVidPnSourceOwner( &set_owner_desc );

    d3dkmt_device_free( device );
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIQueryAdapterInfo    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIQueryAdapterInfo( D3DKMT_QUERYADAPTERINFO *desc )
{
    TRACE( "(%p).\n", desc );

    if (!desc || !desc->hAdapter || !desc->pPrivateDriverData)
        return STATUS_INVALID_PARAMETER;

    switch (desc->Type)
    {
    case KMTQAITYPE_CHECKDRIVERUPDATESTATUS:
    {
        BOOL *value = desc->pPrivateDriverData;

        if (desc->PrivateDriverDataSize < sizeof(*value))
            return STATUS_INVALID_PARAMETER;

        *value = FALSE;
        return STATUS_SUCCESS;
    }
    case KMTQAITYPE_DRIVERVERSION:
    {
        D3DKMT_DRIVERVERSION *value = desc->pPrivateDriverData;

        if (desc->PrivateDriverDataSize < sizeof(*value))
            return STATUS_INVALID_PARAMETER;

        *value = KMT_DRIVERVERSION_WDDM_3_1;
        return STATUS_SUCCESS;
    }
    default:
    {
        FIXME( "type %d not handled.\n", desc->Type );
        return STATUS_NOT_IMPLEMENTED;
    }
    }
}

/******************************************************************************
 *           NtGdiDdDDIQueryStatistics    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIQueryStatistics( D3DKMT_QUERYSTATISTICS *stats )
{
    FIXME( "(%p): stub\n", stats );
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIQueryVideoMemoryInfo    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIQueryVideoMemoryInfo( D3DKMT_QUERYVIDEOMEMORYINFO *desc )
{
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
    struct vulkan_physical_device *physical_device;
    VkPhysicalDeviceMemoryProperties2 properties2;
    struct d3dkmt_adapter *adapter;
    OBJECT_BASIC_INFORMATION info;
    NTSTATUS status;
    unsigned int i;

    TRACE( "(%p)\n", desc );

    if (!desc || !desc->hAdapter ||
        (desc->MemorySegmentGroup != D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL &&
         desc->MemorySegmentGroup != D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL))
        return STATUS_INVALID_PARAMETER;

    /* FIXME: Wine currently doesn't support linked adapters */
    if (desc->PhysicalAdapterIndex > 0) return STATUS_INVALID_PARAMETER;

    status = NtQueryObject( desc->hProcess ? desc->hProcess : GetCurrentProcess(),
                            ObjectBasicInformation, &info, sizeof(info), NULL );
    if (status != STATUS_SUCCESS) return status;
    if (!(info.GrantedAccess & PROCESS_QUERY_INFORMATION)) return STATUS_ACCESS_DENIED;

    if (!(adapter = get_d3dkmt_adapter( desc->hAdapter ))) return STATUS_INVALID_PARAMETER;

    desc->Budget = 0;
    desc->CurrentUsage = 0;
    desc->CurrentReservation = 0;
    desc->AvailableForReservation = 0;

    if ((physical_device = adapter->physical_device))
    {
        struct vulkan_instance *instance = physical_device->instance;

        memset( &budget, 0, sizeof(budget) );
        budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        properties2.pNext = &budget;

        instance->p_vkGetPhysicalDeviceMemoryProperties2KHR( physical_device->host.physical_device, &properties2 );
        for (i = 0; i < properties2.memoryProperties.memoryHeapCount; ++i)
        {
            if ((desc->MemorySegmentGroup == D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL &&
                 properties2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ||
                (desc->MemorySegmentGroup == D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL &&
                 !(properties2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)))
            {
                desc->Budget += budget.heapBudget[i];
                desc->CurrentUsage += min( budget.heapBudget[i], budget.heapUsage[i] );
            }
        }

        desc->AvailableForReservation = desc->Budget / 2;
        return STATUS_SUCCESS;
    }

    WARN( "Failed to find Vulkan physical device\n" );
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDISetQueuedLimit    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDISetQueuedLimit( D3DKMT_SETQUEUEDLIMIT *desc )
{
    FIXME( "(%p): stub\n", desc );
    return STATUS_NOT_IMPLEMENTED;
}

/******************************************************************************
 *           NtGdiDdDDISetVidPnSourceOwner    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDISetVidPnSourceOwner( const D3DKMT_SETVIDPNSOURCEOWNER *desc )
{
    struct d3dkmt_vidpn_source *source, *source2;
    BOOL found;
    UINT i;

    TRACE( "(%p)\n", desc );

    if (!desc || !desc->hDevice || (desc->VidPnSourceCount && (!desc->pType || !desc->pVidPnSourceId)))
        return STATUS_INVALID_PARAMETER;

    pthread_mutex_lock( &d3dkmt_lock );

    /* Check parameters */
    for (i = 0; i < desc->VidPnSourceCount; ++i)
    {
        LIST_FOR_EACH_ENTRY( source, &d3dkmt_vidpn_sources, struct d3dkmt_vidpn_source, entry )
        {
            if (source->id == desc->pVidPnSourceId[i])
            {
                /* Same device */
                if (source->device == desc->hDevice)
                {
                    if ((source->type == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE &&
                         (desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_SHARED ||
                          desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_EMULATED)) ||
                        (source->type == D3DKMT_VIDPNSOURCEOWNER_EMULATED &&
                         desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE))
                    {
                        pthread_mutex_unlock( &d3dkmt_lock );
                        return STATUS_INVALID_PARAMETER;
                    }
                }
                /* Different devices */
                else
                {
                    if ((source->type == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE || source->type == D3DKMT_VIDPNSOURCEOWNER_EMULATED) &&
                        (desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE ||
                         desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_EMULATED))
                    {
                        pthread_mutex_unlock( &d3dkmt_lock );
                        return STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE;
                    }
                }
            }
        }

        /* On Windows, it seems that all video present sources are owned by DMM clients, so any attempt to set
         * D3DKMT_VIDPNSOURCEOWNER_SHARED come back STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE */
        if (desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_SHARED)
        {
            pthread_mutex_unlock( &d3dkmt_lock );
            return STATUS_GRAPHICS_VIDPN_SOURCE_IN_USE;
        }

        /* FIXME: D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVEGDI unsupported */
        if (desc->pType[i] == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVEGDI || desc->pType[i] > D3DKMT_VIDPNSOURCEOWNER_EMULATED)
        {
            pthread_mutex_unlock( &d3dkmt_lock );
            return STATUS_INVALID_PARAMETER;
        }
    }

    /* Remove owner */
    if (!desc->VidPnSourceCount && !desc->pType && !desc->pVidPnSourceId)
    {
        LIST_FOR_EACH_ENTRY_SAFE( source, source2, &d3dkmt_vidpn_sources, struct d3dkmt_vidpn_source, entry )
        {
            if (source->device == desc->hDevice)
            {
                list_remove( &source->entry );
                free( source );
            }
        }

        pthread_mutex_unlock( &d3dkmt_lock );
        return STATUS_SUCCESS;
    }

    /* Add owner */
    for (i = 0; i < desc->VidPnSourceCount; ++i)
    {
        found = FALSE;
        LIST_FOR_EACH_ENTRY( source, &d3dkmt_vidpn_sources, struct d3dkmt_vidpn_source, entry )
        {
            if (source->device == desc->hDevice && source->id == desc->pVidPnSourceId[i])
            {
                found = TRUE;
                break;
            }
        }

        if (found) source->type = desc->pType[i];
        else
        {
            source = malloc( sizeof(*source) );
            if (!source)
            {
                pthread_mutex_unlock( &d3dkmt_lock );
                return STATUS_NO_MEMORY;
            }

            source->id = desc->pVidPnSourceId[i];
            source->type = desc->pType[i];
            source->device = desc->hDevice;
            list_add_tail( &d3dkmt_vidpn_sources, &source->entry );
        }
    }

    pthread_mutex_unlock( &d3dkmt_lock );
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDICheckOcclusion( const D3DKMT_CHECKOCCLUSION *desc )
{
    FIXME( "desc %p stub!\n", desc );
    return STATUS_PROCEDURE_NOT_FOUND;
}

/******************************************************************************
 *           NtGdiDdDDICheckVidPnExclusiveOwnership    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICheckVidPnExclusiveOwnership( const D3DKMT_CHECKVIDPNEXCLUSIVEOWNERSHIP *desc )
{
    struct d3dkmt_vidpn_source *source;

    TRACE( "(%p)\n", desc );

    if (!desc || !desc->hAdapter) return STATUS_INVALID_PARAMETER;

    pthread_mutex_lock( &d3dkmt_lock );

    LIST_FOR_EACH_ENTRY( source, &d3dkmt_vidpn_sources, struct d3dkmt_vidpn_source, entry )
    {
        if (source->id == desc->VidPnSourceId && source->type == D3DKMT_VIDPNSOURCEOWNER_EXCLUSIVE)
        {
            pthread_mutex_unlock( &d3dkmt_lock );
            return STATUS_GRAPHICS_PRESENT_OCCLUDED;
        }
    }

    pthread_mutex_unlock( &d3dkmt_lock );
    return STATUS_SUCCESS;
}

struct vk_physdev_info
{
    VkPhysicalDeviceProperties2 properties2;
    VkPhysicalDeviceIDProperties id;
    VkPhysicalDeviceMemoryProperties mem_properties;
};

static int compare_vulkan_physical_devices( const void *v1, const void *v2 )
{
    static const int device_type_rank[6] = { 100, 1, 0, 2, 3, 200 };
    const struct vk_physdev_info *d1 = v1, *d2 = v2;
    int rank1, rank2;

    rank1 = device_type_rank[ min( d1->properties2.properties.deviceType, ARRAY_SIZE(device_type_rank) - 1) ];
    rank2 = device_type_rank[ min( d2->properties2.properties.deviceType, ARRAY_SIZE(device_type_rank) - 1) ];
    if (rank1 != rank2) return rank1 - rank2;

    return memcmp( &d1->id.deviceUUID, &d2->id.deviceUUID, sizeof(d1->id.deviceUUID) );
}

BOOL get_vulkan_gpus( struct list *gpus )
{
    struct vulkan_instance *instance;
    struct vk_physdev_info *devinfo;
    UINT i, j;

    if (!(instance = get_d3dkmt_vulkan_instance())) return FALSE;
    if (!(devinfo = calloc( instance->physical_device_count, sizeof(*devinfo) ))) return FALSE;

    for (i = 0; i < instance->physical_device_count; ++i)
    {
        struct vulkan_physical_device *physical_device = instance->physical_devices + i;

        devinfo[i].id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        devinfo[i].properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        devinfo[i].properties2.pNext = &devinfo[i].id;

        instance->p_vkGetPhysicalDeviceProperties2KHR( physical_device->host.physical_device, &devinfo[i].properties2 );
        instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &devinfo[i].mem_properties );
    }
    qsort( devinfo, instance->physical_device_count, sizeof(*devinfo), compare_vulkan_physical_devices );

    for (i = 0; i < instance->physical_device_count; ++i)
    {
        struct gpu_info *gpu;

        if (!(gpu = calloc( 1, sizeof(*gpu) ))) break;
        memcpy( &gpu->uuid, devinfo[i].id.deviceUUID, sizeof(gpu->uuid) );
        gpu->name = strdup( devinfo[i].properties2.properties.deviceName );
        gpu->pci_id.vendor = devinfo[i].properties2.properties.vendorID;
        gpu->pci_id.device = devinfo[i].properties2.properties.deviceID;

        for (j = 0; j < devinfo[i].mem_properties.memoryHeapCount; j++)
        {
            if (devinfo[i].mem_properties.memoryHeaps[j].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                gpu->memory += devinfo[i].mem_properties.memoryHeaps[j].size;
        }

        list_add_tail( gpus, &gpu->entry );
    }

    free( devinfo );
    return TRUE;
}

/******************************************************************************
 *           NtGdiDdDDIShareObjects    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIShareObjects( UINT count, const D3DKMT_HANDLE *handles, OBJECT_ATTRIBUTES *attr,
                                        UINT access, HANDLE *handle )
{
    struct d3dkmt_object *object, *resource = NULL, *sync = NULL, *mutex = NULL;
    struct object_attributes *objattr;
    data_size_t len;
    NTSTATUS status;

    TRACE( "count %u, handles %p, attr %p, access %#x, handle %p\n", count, handles, attr, access, handle );

    if (count == 1)
    {
        if (!(object = get_d3dkmt_object( handles[0], -1 )) || !object->shared) goto failed;
        if (object->type == D3DKMT_RESOURCE) resource = object;
        else if (object->type == D3DKMT_SYNC) sync = object;
        else goto failed;
    }
    else if (count == 3)
    {
        if (!(object = get_d3dkmt_object( handles[0], -1 )) || !object->shared) goto failed;
        if (object->type != D3DKMT_RESOURCE) goto failed;
        resource = object;

        if (!(object = get_d3dkmt_object( handles[1], -1 )) || !object->shared) goto failed;
        if (object->type != D3DKMT_MUTEX) goto failed;
        mutex = object;

        if (!(object = get_d3dkmt_object( handles[2], -1 )) || !object->shared) goto failed;
        if (object->type != D3DKMT_SYNC) goto failed;
        sync = object;
    }
    else goto failed;

    if ((status = wine_server_alloc_object_attributes( attr, &objattr, &len ))) return status;

    SERVER_START_REQ( d3dkmt_share_objects )
    {
        req->access = access | STANDARD_RIGHTS_ALL;
        if (resource) req->resource = resource->global;
        if (mutex) req->mutex = mutex->global;
        if (sync) req->sync = sync->global;
        wine_server_add_data( req, objattr, len );
        status = wine_server_call( req );
        *handle = wine_server_ptr_handle( reply->handle );
    }
    SERVER_END_REQ;

    free( objattr );

    if (status) WARN( "Failed to share objects, status %#x\n", status );
    else TRACE( "Shared objects with handle %p\n", *handle );
    return status;

failed:
    WARN( "Unsupported object count / types / handles\n" );
    return STATUS_INVALID_PARAMETER;
}

/******************************************************************************
 *           NtGdiDdDDICreateAllocation2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateAllocation2( D3DKMT_CREATEALLOCATION *params )
{
    D3DKMT_CREATESTANDARDALLOCATION *standard;
    struct d3dkmt_resource *resource = NULL;
    D3DDDI_ALLOCATIONINFO *alloc_info;
    struct d3dkmt_allocation *allocation;
    struct d3dkmt_device *device;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;

    if (!params->Flags.StandardAllocation) return STATUS_INVALID_PARAMETER;
    if (params->PrivateDriverDataSize) return STATUS_INVALID_PARAMETER;

    if (params->NumAllocations != 1) return STATUS_INVALID_PARAMETER;
    if (!(alloc_info = params->pAllocationInfo)) return STATUS_INVALID_PARAMETER;

    if (!(standard = params->pStandardAllocation)) return STATUS_INVALID_PARAMETER;
    if (standard->Type != D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP) return STATUS_INVALID_PARAMETER;
    if (standard->ExistingHeapData.Size & 0xfff) return STATUS_INVALID_PARAMETER;
    if (!params->Flags.ExistingSysMem) return STATUS_INVALID_PARAMETER;
    if (!alloc_info->pSystemMem) return STATUS_INVALID_PARAMETER;

    if (params->Flags.CreateResource)
    {
        if (params->hResource && !(resource = get_d3dkmt_resource( params->hResource )))
            return STATUS_INVALID_HANDLE;

        if (!params->Flags.CreateShared) status = d3dkmt_resource_alloc( &resource );
        else status = d3dkmt_resource_create( -1, no_fd, params->Flags.NtSecuritySharing, params->pPrivateRuntimeData,
                                              params->PrivateRuntimeDataSize, &resource );
        if (status) return status;

        params->hGlobalShare = resource->obj.shared ? 0 : resource->obj.global;
        params->hResource = resource->obj.local;
    }
    else
    {
        if (params->Flags.CreateShared) return STATUS_INVALID_PARAMETER;
        if (params->hResource)
        {
            resource = get_d3dkmt_resource( params->hResource );
            return resource ? STATUS_INVALID_PARAMETER : STATUS_INVALID_HANDLE;
        }
        params->hGlobalShare = 0;
    }

    if ((status = d3dkmt_allocation_alloc( &allocation ))) goto failed;
    if ((allocation->resource = resource)) resource->allocation = allocation->obj.local;
    alloc_info->hAllocation = allocation->obj.local;
    return STATUS_SUCCESS;

failed:
    d3dkmt_resource_free( resource );
    return status;
}

/******************************************************************************
 *           NtGdiDdDDICreateAllocation    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateAllocation( D3DKMT_CREATEALLOCATION *params )
{
    return NtGdiDdDDICreateAllocation2( params );
}

/******************************************************************************
 *           NtGdiDdDDIDestroyAllocation2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIDestroyAllocation2( const D3DKMT_DESTROYALLOCATION2 *params )
{
    struct d3dkmt_allocation *allocation;
    D3DKMT_HANDLE alloc_handle = 0;
    struct d3dkmt_device *device;
    UINT i;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;

    if (params->AllocationCount && !params->phAllocationList) return STATUS_INVALID_PARAMETER;

    if (params->hResource)
    {
        struct d3dkmt_resource *resource;
        if (!(resource = get_d3dkmt_resource( params->hResource )))
            return STATUS_INVALID_PARAMETER;
        alloc_handle = resource->allocation;
        d3dkmt_resource_free( resource );
    }

    for (i = 0; i < params->AllocationCount; i++)
    {
        if (!(allocation = get_d3dkmt_allocation( params->phAllocationList[i] )))
            return STATUS_INVALID_PARAMETER;
        d3dkmt_allocation_free( allocation );
    }

    if (alloc_handle && (allocation = get_d3dkmt_allocation( alloc_handle )))
        d3dkmt_allocation_free( allocation );

    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIDestroyAllocation    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIDestroyAllocation( const D3DKMT_DESTROYALLOCATION *params )
{
    D3DKMT_DESTROYALLOCATION2 params2 = {0};

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    params2.hDevice = params->hDevice;
    params2.hResource = params->hResource;
    params2.phAllocationList = params->phAllocationList;
    params2.AllocationCount = params->AllocationCount;
    return NtGdiDdDDIDestroyAllocation2( &params2 );
}

/******************************************************************************
 *           NtGdiDdDDIOpenResource    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenResource( D3DKMT_OPENRESOURCE *params )
{
    D3DDDI_OPENALLOCATIONINFO *alloc_info;
    struct d3dkmt_allocation *allocation;
    struct d3dkmt_resource *resource;
    struct d3dkmt_device *device;
    UINT runtime_size;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;
    if (!is_d3dkmt_global( params->hGlobalShare )) return STATUS_INVALID_PARAMETER;
    if (params->ResourcePrivateDriverDataSize) return STATUS_INVALID_PARAMETER;

    if (!params->NumAllocations) return STATUS_INVALID_PARAMETER;
    if (!(alloc_info = params->pOpenAllocationInfo)) return STATUS_INVALID_PARAMETER;

    runtime_size = params->PrivateRuntimeDataSize;
    if ((status = d3dkmt_resource_open( params->hGlobalShare, NULL, params->pPrivateRuntimeData, &runtime_size, &resource ))) return status;

    if ((status = d3dkmt_allocation_alloc( &allocation ))) goto failed;
    allocation->resource = resource;
    resource->allocation = allocation->obj.local;
    alloc_info->hAllocation = allocation->obj.local;
    alloc_info->PrivateDriverDataSize = 0;

    params->hResource = resource->obj.local;
    params->PrivateRuntimeDataSize = runtime_size;
    params->TotalPrivateDriverDataBufferSize = 0;
    params->ResourcePrivateDriverDataSize = 0;
    return STATUS_SUCCESS;

failed:
    d3dkmt_resource_free( resource );
    return status;
}

/******************************************************************************
 *           NtGdiDdDDIOpenResource2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenResource2( D3DKMT_OPENRESOURCE *params )
{
    D3DDDI_OPENALLOCATIONINFO2 *alloc_info;
    struct d3dkmt_resource *resource;
    struct d3dkmt_allocation *allocation;
    struct d3dkmt_device *device;
    UINT runtime_size;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;
    if (!is_d3dkmt_global( params->hGlobalShare )) return STATUS_INVALID_PARAMETER;
    if (params->ResourcePrivateDriverDataSize) return STATUS_INVALID_PARAMETER;

    if (!params->NumAllocations) return STATUS_INVALID_PARAMETER;
    if (!(alloc_info = params->pOpenAllocationInfo2)) return STATUS_INVALID_PARAMETER;

    runtime_size = params->PrivateRuntimeDataSize;
    if ((status = d3dkmt_resource_open( params->hGlobalShare, NULL, params->pPrivateRuntimeData, &runtime_size, &resource ))) return status;

    if ((status = d3dkmt_allocation_alloc( &allocation ))) goto failed;
    allocation->resource = resource;
    resource->allocation = allocation->obj.local;
    alloc_info->hAllocation = allocation->obj.local;
    alloc_info->PrivateDriverDataSize = 0;

    params->hResource = resource->obj.local;
    params->PrivateRuntimeDataSize = runtime_size;
    params->TotalPrivateDriverDataBufferSize = 0;
    params->ResourcePrivateDriverDataSize = 0;
    return STATUS_SUCCESS;

failed:
    d3dkmt_resource_free( resource );
    return status;
}

/******************************************************************************
 *           NtGdiDdDDIOpenResourceFromNtHandle    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenResourceFromNtHandle( D3DKMT_OPENRESOURCEFROMNTHANDLE *params )
{
    struct d3dkmt_resource *resource;
    struct d3dkmt_mutex *mutex;
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!params->pPrivateRuntimeData) return STATUS_INVALID_PARAMETER;
    if (!params->pTotalPrivateDriverDataBuffer) return STATUS_INVALID_PARAMETER;
    if (!params->pOpenAllocationInfo2) return STATUS_INVALID_PARAMETER;
    if (!params->NumAllocations) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_resource_open( 0, params->hNtHandle, params->pPrivateRuntimeData, &params->PrivateRuntimeDataSize, &resource ))) return status;
    d3dkmt_mutex_open( 0, params->hNtHandle, params->pKeyedMutexPrivateRuntimeData, &params->KeyedMutexPrivateRuntimeDataSize, &mutex );
    d3dkmt_sync_open( 0, params->hNtHandle, &sync );

    params->hResource = resource->obj.local;
    params->hKeyedMutex = mutex ? mutex->obj.local : 0;
    params->hSyncObject = sync ? sync->obj.local : 0;
    params->TotalPrivateDriverDataBufferSize = 0;
    params->ResourcePrivateDriverDataSize = 0;
    return STATUS_SUCCESS;
}


/******************************************************************************
 *           NtGdiDdDDIOpenNtHandleFromName    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenNtHandleFromName( D3DKMT_OPENNTHANDLEFROMNAME *params )
{
    OBJECT_ATTRIBUTES *attr = params->pObjAttrib;
    DWORD access = params->dwDesiredAccess;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    params->hNtHandle = 0;
    if ((status = validate_open_object_attributes( attr ))) return status;

    SERVER_START_REQ( d3dkmt_object_open_name )
    {
        req->type       = D3DKMT_RESOURCE;
        req->access     = access;
        req->attributes = attr->Attributes;
        req->rootdir    = wine_server_obj_handle( attr->RootDirectory );
        if (attr->ObjectName) wine_server_add_data( req, attr->ObjectName->Buffer, attr->ObjectName->Length );
        status = wine_server_call( req );
        params->hNtHandle = wine_server_ptr_handle( reply->handle );
    }
    SERVER_END_REQ;

    return status;
}


/******************************************************************************
 *           NtGdiDdDDIQueryResourceInfo    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIQueryResourceInfo( D3DKMT_QUERYRESOURCEINFO *params )
{
    struct d3dkmt_device *device;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;
    if (!is_d3dkmt_global( params->hGlobalShare )) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_object_query( D3DKMT_RESOURCE, params->hGlobalShare, NULL,
                                       &params->PrivateRuntimeDataSize )))
        return status;

    params->TotalPrivateDriverDataSize = 0;
    params->ResourcePrivateDriverDataSize = 0;
    params->NumAllocations = 1;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIQueryResourceInfoFromNtHandle    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIQueryResourceInfoFromNtHandle( D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *params )
{
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if ((status = d3dkmt_object_query( D3DKMT_RESOURCE, 0, params->hNtHandle,
                                       &params->PrivateRuntimeDataSize )))
        return status;

    params->TotalPrivateDriverDataSize = 0;
    params->ResourcePrivateDriverDataSize = 0;
    params->NumAllocations = 1;
    return STATUS_SUCCESS;
}


/******************************************************************************
 *           NtGdiDdDDICreateKeyedMutex2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateKeyedMutex2( D3DKMT_CREATEKEYEDMUTEX2 *params )
{
    struct d3dkmt_mutex *mutex;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_mutex_create( params->InitialValue, params->Flags.NtSecuritySharing, params->pPrivateRuntimeData,
                                       params->PrivateRuntimeDataSize, &mutex )))
        return status;

    params->hSharedHandle = mutex->obj.shared ? 0 : mutex->obj.global;
    params->hKeyedMutex = mutex->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDICreateKeyedMutex    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateKeyedMutex( D3DKMT_CREATEKEYEDMUTEX *params )
{
    D3DKMT_CREATEKEYEDMUTEX2 params2 = {0};
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    params2.InitialValue = params->InitialValue;
    status = NtGdiDdDDICreateKeyedMutex2( &params2 );
    params->hSharedHandle = params2.hSharedHandle;
    params->hKeyedMutex = params2.hKeyedMutex;
    return status;
}

NTSTATUS d3dkmt_destroy_mutex( D3DKMT_HANDLE local )
{
    struct d3dkmt_mutex *mutex;
    BOOL owned;

    TRACE( "local %#x\n", local );

    if (!(mutex = get_d3dkmt_mutex( local ))) return STATUS_INVALID_PARAMETER;

    pthread_mutex_lock( &d3dkmt_lock );
    owned = mutex->owned;
    pthread_mutex_unlock( &d3dkmt_lock );

    if (owned)
    {
        SERVER_START_REQ( d3dkmt_mutex_release )
        {
            req->mutex = mutex->obj.global;
            req->abandon = 1;
            wine_server_call( req );
        }
        SERVER_END_REQ;
    }

    d3dkmt_mutex_free( mutex );
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIDestroyKeyedMutex    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIDestroyKeyedMutex( const D3DKMT_DESTROYKEYEDMUTEX *params )
{
    TRACE( "params %p\n", params );

    return d3dkmt_destroy_mutex( params->hKeyedMutex );
}

/******************************************************************************
 *           NtGdiDdDDIOpenKeyedMutex2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenKeyedMutex2( D3DKMT_OPENKEYEDMUTEX2 *params )
{
    struct d3dkmt_mutex *mutex;
    UINT runtime_size;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!is_d3dkmt_global( params->hSharedHandle )) return STATUS_INVALID_PARAMETER;
    if (params->PrivateRuntimeDataSize && !params->pPrivateRuntimeData) return STATUS_INVALID_PARAMETER;

    runtime_size = params->PrivateRuntimeDataSize;
    if ((status = d3dkmt_mutex_open( params->hSharedHandle, NULL, params->pPrivateRuntimeData, &runtime_size, &mutex ))) return status;

    params->hKeyedMutex = mutex->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIOpenKeyedMutex    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenKeyedMutex( D3DKMT_OPENKEYEDMUTEX *params )
{
    D3DKMT_OPENKEYEDMUTEX2 params2 = {0};
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    params2.hSharedHandle = params->hSharedHandle;
    status = NtGdiDdDDIOpenKeyedMutex2( &params2 );
    params->hKeyedMutex = params2.hKeyedMutex;
    return status;
}

/******************************************************************************
 *           NtGdiDdDDIOpenKeyedMutexFromNtHandle    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenKeyedMutexFromNtHandle( D3DKMT_OPENKEYEDMUTEXFROMNTHANDLE *params )
{
    struct d3dkmt_mutex *mutex;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if ((status = d3dkmt_mutex_open( 0, params->hNtHandle, params->pPrivateRuntimeData, &params->PrivateRuntimeDataSize, &mutex ))) return status;
    params->hKeyedMutex = mutex->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIAcquireKeyedMutex2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIAcquireKeyedMutex2( D3DKMT_ACQUIREKEYEDMUTEX2 *params )
{
    UINT runtime_size = params->PrivateRuntimeDataSize;
    void *runtime = params->pPrivateRuntimeData;
    NTSTATUS status = STATUS_SUCCESS;
    LARGE_INTEGER now, *timeout;
    struct d3dkmt_mutex *mutex;
    HANDLE wait_handle = NULL;

    TRACE( "params %p\n", params );

    if ((timeout = params->pTimeout) && timeout->QuadPart < 0)
    {
        NtQuerySystemTime( &now );
        now.QuadPart -= timeout->QuadPart;
        timeout = &now;
    }

    if (!(mutex = get_d3dkmt_mutex( params->hKeyedMutex ))) return STATUS_INVALID_PARAMETER;

    do
    {
        if (wait_handle) status = NtWaitForSingleObject( wait_handle, FALSE, timeout );
        SERVER_START_REQ( d3dkmt_mutex_acquire )
        {
            req->mutex = mutex->obj.global;
            req->key_value = params->Key;
            req->wait_handle = wine_server_obj_handle( wait_handle );
            req->wait_status = status;
            if (runtime) wine_server_set_reply( req, runtime, runtime_size );

            status = wine_server_call( req );
            params->FenceValue = reply->fence_value;
            /* server never creates a new handle if one is provided, and always returns a handle if pending */
            if (reply->wait_handle) wait_handle = wine_server_ptr_handle( reply->wait_handle );
            else if (wait_handle) NtClose( wait_handle );
            params->PrivateRuntimeDataSize = reply->runtime_size;
        }
        SERVER_END_REQ;
    } while (status == STATUS_PENDING);

    if (!status)
    {
        pthread_mutex_lock( &d3dkmt_lock );
        mutex->owned = TRUE;
        pthread_mutex_unlock( &d3dkmt_lock );
    }
    return status;
}

/******************************************************************************
 *           NtGdiDdDDIAcquireKeyedMutex    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIAcquireKeyedMutex( D3DKMT_ACQUIREKEYEDMUTEX *params )
{
    D3DKMT_ACQUIREKEYEDMUTEX2 params2 = {0};
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    params2.hKeyedMutex = params->hKeyedMutex;
    params2.pTimeout = params->pTimeout;
    params2.Key = params->Key;
    params2.FenceValue = params->FenceValue;
    status = NtGdiDdDDIAcquireKeyedMutex2( &params2 );
    params->FenceValue = params2.FenceValue;

    return status;
}

/******************************************************************************
 *           NtGdiDdDDIReleaseKeyedMutex2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIReleaseKeyedMutex2( D3DKMT_RELEASEKEYEDMUTEX2 *params )
{
    void *runtime = params->pPrivateRuntimeData;
    struct d3dkmt_mutex *mutex;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!(mutex = get_d3dkmt_mutex( params->hKeyedMutex ))) return STATUS_INVALID_PARAMETER;

    SERVER_START_REQ( d3dkmt_mutex_release )
    {
        req->mutex = mutex->obj.global;
        req->key_value = params->Key;
        req->fence_value = params->FenceValue;
        if (runtime) wine_server_add_data( req, runtime, params->PrivateRuntimeDataSize );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    if (!status)
    {
        pthread_mutex_lock( &d3dkmt_lock );
        mutex->owned = FALSE;
        pthread_mutex_unlock( &d3dkmt_lock );
    }

    return status;
}

/******************************************************************************
 *           NtGdiDdDDIReleaseKeyedMutex    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIReleaseKeyedMutex( D3DKMT_RELEASEKEYEDMUTEX *params )
{
    D3DKMT_RELEASEKEYEDMUTEX2 params2 = {0};

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    params2.hKeyedMutex = params->hKeyedMutex;
    params2.Key = params->Key;
    params2.FenceValue = params->FenceValue;
    return NtGdiDdDDIReleaseKeyedMutex2( &params2 );
}


/******************************************************************************
 *           NtGdiDdDDICreateSynchronizationObject2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateSynchronizationObject2( D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *params )
{
    struct d3dkmt_device *device;
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;

    if (params->Info.Type < D3DDDI_SYNCHRONIZATION_MUTEX || params->Info.Type > D3DDDI_MONITORED_FENCE)
        return STATUS_INVALID_PARAMETER;

    if (params->Info.Type == D3DDDI_CPU_NOTIFICATION && !params->Info.CPUNotification.Event) return STATUS_INVALID_HANDLE;
    if (params->Info.Flags.NtSecuritySharing && !params->Info.Flags.Shared) return STATUS_INVALID_PARAMETER;

    if (!params->Info.Flags.Shared) status = d3dkmt_sync_alloc( &sync );
    else status = d3dkmt_sync_create( -1, no_fd, params->Info.Flags.NtSecuritySharing, &sync );
    if (status) return status;

    if (params->Info.Flags.Shared) params->Info.SharedHandle = sync->obj.shared ? 0 : sync->obj.global;
    params->hSyncObject = sync->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDICreateSynchronizationObject    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDICreateSynchronizationObject( D3DKMT_CREATESYNCHRONIZATIONOBJECT *params )
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 params2 = {0};
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    if (params->Info.Type != D3DDDI_SYNCHRONIZATION_MUTEX && params->Info.Type != D3DDDI_SEMAPHORE)
        return STATUS_INVALID_PARAMETER;

    params2.hDevice = params->hDevice;
    params2.Info.Type = params->Info.Type;
    params2.Info.Flags.Shared = 1;
    memcpy( &params2.Info.Reserved, &params->Info.Reserved, sizeof(params->Info.Reserved) );
    status = NtGdiDdDDICreateSynchronizationObject2( &params2 );
    params->hSyncObject = params2.hSyncObject;
    return status;
}

/******************************************************************************
 *           NtGdiDdDDIOpenSyncObjectFromNtHandle2    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenSyncObjectFromNtHandle2( D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 *params )
{
    struct d3dkmt_device *device;
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!(device = get_d3dkmt_device( params->hDevice ))) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_sync_open( 0, params->hNtHandle, &sync ))) return status;

    params->hSyncObject = sync->obj.local;
    params->MonitoredFence.FenceValueCPUVirtualAddress = 0;
    params->MonitoredFence.FenceValueGPUVirtualAddress = 0;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIOpenSyncObjectFromNtHandle    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenSyncObjectFromNtHandle( D3DKMT_OPENSYNCOBJECTFROMNTHANDLE *params )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    FIXME( "params %p semi-stub!\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_sync_open( 0, params->hNtHandle, &sync ))) return status;
    params->hSyncObject = sync->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIOpenSyncObjectNtHandleFromName    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenSyncObjectNtHandleFromName( D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME *params )
{
    OBJECT_ATTRIBUTES *attr = params->pObjAttrib;
    DWORD access = params->dwDesiredAccess;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    params->hNtHandle = 0;
    if ((status = validate_open_object_attributes( attr ))) return status;

    SERVER_START_REQ( d3dkmt_object_open_name )
    {
        req->type       = D3DKMT_SYNC;
        req->access     = access;
        req->attributes = attr->Attributes;
        req->rootdir    = wine_server_obj_handle( attr->RootDirectory );
        if (attr->ObjectName) wine_server_add_data( req, attr->ObjectName->Buffer, attr->ObjectName->Length );
        status = wine_server_call( req );
        params->hNtHandle = wine_server_ptr_handle( reply->handle );
    }
    SERVER_END_REQ;

    return status;
}

/******************************************************************************
 *           NtGdiDdDDIOpenSynchronizationObject    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIOpenSynchronizationObject( D3DKMT_OPENSYNCHRONIZATIONOBJECT *params )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    TRACE( "params %p\n", params );

    if (!params) return STATUS_INVALID_PARAMETER;
    if (!is_d3dkmt_global( params->hSharedHandle )) return STATUS_INVALID_PARAMETER;

    if ((status = d3dkmt_sync_open( params->hSharedHandle, NULL, &sync ))) return status;
    params->hSyncObject = sync->obj.local;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *           NtGdiDdDDIDestroySynchronizationObject    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIDestroySynchronizationObject( const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *params )
{
    TRACE( "params %p\n", params );

    return d3dkmt_destroy_sync( params->hSyncObject );
}

/******************************************************************************
 *           NtGdiDdDDISignalSynchronizationObjectFromCpu    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDISignalSynchronizationObjectFromCpu( const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *params )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    if (params->ObjectCount != 1) FIXME( "Not implemented\n" );

    if (!(sync = get_d3dkmt_sync( params->ObjectHandleArray[0] ))) return STATUS_INVALID_PARAMETER;

    SERVER_START_REQ( d3dkmt_sync_signal )
    {
        req->sync = sync->obj.global;
        req->fence_value = params->FenceValueArray[0];
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    return status;
}

/******************************************************************************
 *           NtGdiDdDDIWaitForSynchronizationObjectFromCpu    (win32u.@)
 */
NTSTATUS WINAPI NtGdiDdDDIWaitForSynchronizationObjectFromCpu( const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *params )
{
    NTSTATUS status = STATUS_SUCCESS;
    HANDLE wait_handle = NULL;
    struct d3dkmt_sync *sync;

    TRACE( "params %p\n", params );

    if (params->ObjectCount != 1) FIXME( "Not implemented\n" );

    if (!(sync = get_d3dkmt_sync( params->ObjectHandleArray[0] ))) return STATUS_INVALID_PARAMETER;

    do
    {
        if (wait_handle) status = NtWaitForSingleObject( wait_handle, FALSE, NULL );
        SERVER_START_REQ( d3dkmt_sync_wait )
        {
            req->sync = sync->obj.global;
            req->fence_value = params->FenceValueArray[0];
            req->wait_handle = wine_server_obj_handle( wait_handle );
            req->wait_status = status;

            status = wine_server_call( req );
            /* server never creates a new handle if one is provided, and always returns a handle if pending */
            if (reply->wait_handle) wait_handle = wine_server_ptr_handle( reply->wait_handle );
            else if (wait_handle) NtClose( wait_handle );
        }
        SERVER_END_REQ;
    } while (status == STATUS_PENDING);

    return status;
}

static void get_resource_global_keyed_mutex( struct d3dkmt_dxgi_desc *desc, D3DKMT_HANDLE *mutex_global, D3DKMT_HANDLE *sync_global )
{
    if ((desc->size != sizeof(struct d3dkmt_d3d9_desc) && desc->size != sizeof(struct d3dkmt_d3d11_desc)) ||
        (desc->version != 0 && desc->version != 1 && desc->version != 4))
        WARN( "Unsupported runtime data size %#x version %#x\n", desc->size, desc->version );
    else if (desc->keyed_mutex && !desc->nt_shared)
    {
        *mutex_global = desc->mutex_handle;
        *sync_global = desc->sync_handle;
    }
}

/* create a D3DKMT global or shared resource from a host-specific fd */
D3DKMT_HANDLE d3dkmt_create_resource( int fd, struct fd_desc fd_desc, D3DKMT_HANDLE *global )
{
    struct d3dkmt_resource *resource;
    struct d3dkmt_allocation *allocation;
    NTSTATUS status;

    TRACE( "fd %d, global %p\n", fd, global );

    if ((status = d3dkmt_resource_create( fd, fd_desc, !global, NULL, 0, &resource ))) return status;
    if ((status = d3dkmt_allocation_alloc( &allocation ))) goto failed;
    allocation->resource = resource;
    resource->allocation = allocation->obj.local;

    if (global) *global = resource->obj.global;
    return resource->obj.local;

failed:
    WARN( "Failed to create resource, status %#x\n", status );
    d3dkmt_resource_free( resource );
    return 0;
}

/* open a D3DKMT global or shared resource */
D3DKMT_HANDLE d3dkmt_open_resource( D3DKMT_HANDLE global, HANDLE shared, struct fd_desc *desc,
                                    D3DKMT_HANDLE *mutex_local, D3DKMT_HANDLE *sync_local )
{
    UINT runtime_size, mutex_size = 0;
    D3DKMT_HANDLE mutex_global = 0, sync_global = 0;
    struct d3dkmt_resource *resource = NULL;
    struct d3dkmt_allocation *allocation = NULL;
    struct d3dkmt_mutex *mutex = NULL;
    struct d3dkmt_sync *sync = NULL;
    void *runtime_data = NULL;
    NTSTATUS status;

    TRACE( "global %#x, shared %p\n", global, shared );

    if ((status = d3dkmt_object_query( D3DKMT_RESOURCE, global, shared, &runtime_size ))) return status;
    if (runtime_size && !(runtime_data = malloc( runtime_size ))) goto failed;

    if ((status = d3dkmt_resource_open( global, shared, runtime_data, &runtime_size, &resource ))) goto failed;
    if ((status = d3dkmt_allocation_alloc( &allocation ))) goto failed;
    allocation->resource = resource;
    resource->allocation = allocation->obj.local;

    if (!runtime_data || runtime_size <= sizeof(struct d3dkmt_dxgi_desc)) WARN( "Unsupported runtime data size %#x\n", runtime_size );
    else get_resource_global_keyed_mutex( runtime_data, &mutex_global, &sync_global );

    if (!d3dkmt_mutex_open( mutex_global, shared, NULL, &mutex_size, &mutex ) &&
        !d3dkmt_sync_open( sync_global, shared, &sync ))
    {
        *mutex_local = mutex->obj.local;
        *sync_local = sync->obj.local;
    }
    else
    {
        d3dkmt_mutex_free( mutex );
        d3dkmt_sync_free( sync );
        if (mutex_local) *mutex_local = 0;
        if (sync_local) *sync_local = 0;
    }

    free( runtime_data );
    *desc = resource->obj.fd_desc;
    return resource->obj.local;

failed:
    WARN( "Failed to open resource, status %#x\n", status );
    d3dkmt_allocation_free( allocation );
    d3dkmt_resource_free( resource );
    d3dkmt_mutex_free( mutex );
    d3dkmt_sync_free( sync );
    free( runtime_data );
    return 0;
}

/* destroy a locally opened D3DKMT resource */
NTSTATUS d3dkmt_destroy_resource( D3DKMT_HANDLE local )
{
    struct d3dkmt_resource *resource;

    TRACE( "local %#x\n", local );

    if (!(resource = get_d3dkmt_resource( local ))) return STATUS_INVALID_PARAMETER;
    d3dkmt_allocation_free( get_d3dkmt_allocation( resource->allocation ) );
    d3dkmt_resource_free( resource );

    return STATUS_SUCCESS;
}

/* create a D3DKMT global or shared sync */
D3DKMT_HANDLE d3dkmt_create_sync( int fd, struct fd_desc fd_desc, D3DKMT_HANDLE *global )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    TRACE( "global %p\n", global );

    if ((status = d3dkmt_sync_create( fd, fd_desc, !global, &sync ))) return status;
    if (global) *global = sync->obj.global;
    return sync->obj.local;
}

/* open a D3DKMT global or shared sync */
D3DKMT_HANDLE d3dkmt_open_sync( D3DKMT_HANDLE global, HANDLE shared, struct fd_desc *desc )
{
    struct d3dkmt_sync *sync;
    NTSTATUS status;

    TRACE( "global %#x, shared %p\n", global, shared );

    if ((status = d3dkmt_sync_open( global, shared, &sync ))) return status;
    *desc = sync->obj.fd_desc;
    return sync->obj.local;
}

/* destroy a locally opened D3DKMT sync */
NTSTATUS d3dkmt_destroy_sync( D3DKMT_HANDLE local )
{
    struct d3dkmt_sync *sync;

    TRACE( "local %#x\n", local );

    if (!(sync = get_d3dkmt_sync( local ))) return STATUS_INVALID_PARAMETER;
    d3dkmt_sync_free( sync );

    return STATUS_SUCCESS;
}

static void d3dkmt_swapchain_free( struct d3dkmt_swapchain *swapchain )
{
    if (!swapchain) return;

    for (UINT i = 0; i < ARRAY_SIZE(swapchain->resources); i++)
        d3dkmt_resource_free( swapchain->resources[i] );
    d3dkmt_mutex_free( swapchain->mutex );
    d3dkmt_sync_free( swapchain->sync );
    d3dkmt_object_free( &swapchain->obj );
}

static struct d3dkmt_swapchain *get_d3dkmt_swapchain( D3DKMT_HANDLE handle )
{
    struct d3dkmt_object *obj;
    if (!(obj = get_d3dkmt_object( handle, D3DKMT_SWAPCHAIN ))) return NULL;
    return CONTAINING_RECORD( obj, struct d3dkmt_swapchain, obj );
}

static NTSTATUS d3dkmt_swapchain_open( D3DKMT_HANDLE global, SIZE *size, D3DKMT_HANDLE *local )
{
    struct d3dkmt_swapchain *swapchain = NULL;
    struct swapchain_state state;
    UINT desc_size = sizeof(swapchain->desc), state_size = sizeof(state), dummy = 0;
    NTSTATUS status;

    if ((status = d3dkmt_object_alloc( sizeof(*swapchain), D3DKMT_SWAPCHAIN, (void **)&swapchain ))) return status;
    if ((status = d3dkmt_object_open( &swapchain->obj, global, NULL, &swapchain->desc, &desc_size ))) goto failed;

    for (UINT i = 0; i < ARRAY_SIZE(swapchain->resources) && swapchain->desc.resources[i]; i++)
    {
        status = d3dkmt_resource_open( swapchain->desc.resources[i], NULL, NULL, &dummy, &swapchain->resources[i] );
        if (status) goto failed;
    }
    if ((status = d3dkmt_mutex_open( swapchain->desc.mutex, NULL, &state, &state_size, &swapchain->mutex ))) goto failed;
    if ((status = d3dkmt_sync_open( swapchain->desc.sync, NULL, &swapchain->sync ))) goto failed;

    *size = swapchain->desc.size;
    *local = swapchain->obj.local;

    TRACE( "Opened global %#x swapchain %p/%#x size %s\n", global, swapchain, *local, debugstr_size(size) );
    return STATUS_SUCCESS;

failed:
    WARN( "Failed to open swapchain, status %#x\n", status );
    d3dkmt_swapchain_free( swapchain );
    return status;
}

NTSTATUS d3dkmt_swapchain_create_remote( HWND hwnd, SIZE *size, D3DKMT_HANDLE *local )
{
    D3DKMT_HANDLE global;
    HWND toplevel;
    RECT rect;

    TRACE( "hwnd %p size %p local %p\n", hwnd, size, local );

    if (!(toplevel = NtUserGetAncestor( hwnd, GA_ROOT ))) return STATUS_GRAPHICS_PRESENT_INVALID_WINDOW;
    if (is_current_process_window( hwnd ) && is_current_process_window( toplevel )) return STATUS_NOT_IMPLEMENTED;
    if (!get_client_rect( hwnd, &rect, get_dpi_for_window( hwnd ) )) return STATUS_GRAPHICS_PRESENT_INVALID_WINDOW;

    /* FIXME: Sending a message isn't ideal as some window may not be actively processing messages. Use a timeout to workaround
     * this issue and retry creating the swapchain next time, if it fails. This will require another kind of IPC to create the
     * swapchain in the remote process which we currently don't have.
     */
    if (!(global = send_message_timeout( toplevel, WM_WINE_SWAPCHAIN_CREATE, (WPARAM)hwnd, 0, SMTO_ABORTIFHUNG, 100, FALSE )))
        return STATUS_GRAPHICS_PRESENT_INVALID_WINDOW;

    return d3dkmt_swapchain_open( global, size, local );
}

NTSTATUS d3dkmt_swapchain_destroy_remote( D3DKMT_HANDLE local )
{
    struct d3dkmt_swapchain *swapchain;

    TRACE( "local %#x\n", local );

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return STATUS_INVALID_PARAMETER;
    NtUserPostMessage( swapchain->desc.toplevel, WM_WINE_SWAPCHAIN_DESTROY, swapchain->obj.global, 0 );
    d3dkmt_swapchain_free( swapchain );

    return STATUS_SUCCESS;
}

NTSTATUS d3dkmt_swapchain_acquire_image( D3DKMT_HANDLE local, UINT *index )
{
    struct d3dkmt_swapchain *swapchain;
    NTSTATUS status;
    HWND toplevel;
    SIZE size;

    TRACE( "local %#x index %p\n", local, index );

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return STATUS_INVALID_PARAMETER;

    if (!(toplevel = NtUserGetAncestor( swapchain->desc.hwnd, GA_ROOT ))) return STATUS_GRAPHICS_PRESENT_INVALID_WINDOW;
    if (toplevel != swapchain->desc.toplevel) return STATUS_GRAPHICS_ALLOCATION_CONTENT_LOST;

    size = get_client_swapchain_size( swapchain->desc.toplevel, swapchain->desc.hwnd );
    if (memcmp( &size, &swapchain->desc.size, sizeof(size) )) return STATUS_GRAPHICS_ALLOCATION_CONTENT_LOST;

    for (;;)
    {
        D3DKMT_HANDLE mutex = swapchain->mutex->obj.local, sync = swapchain->sync->obj.local;
        struct swapchain_state state;
        UINT64 value = 0;

        D3DKMT_ACQUIREKEYEDMUTEX2 acquire = { .hKeyedMutex = mutex, .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
        D3DKMT_RELEASEKEYEDMUTEX2 release = { .hKeyedMutex = mutex, .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = { .ObjectCount = 1, .ObjectHandleArray = &sync, .FenceValueArray = &value };

        status = STATUS_SUCCESS;

        NtGdiDdDDIAcquireKeyedMutex2( &acquire );
        release.FenceValue = acquire.FenceValue;
        if (state.free_mask == -1) status = STATUS_GRAPHICS_ALLOCATION_CONTENT_LOST;
        else if (BitScanForward( index, state.free_mask )) state.free_mask &= ~(1 << *index);
        else value = acquire.FenceValue + 1;
        NtGdiDdDDIReleaseKeyedMutex2( &release );
        if (!value) break;

        NtGdiDdDDIWaitForSynchronizationObjectFromCpu( &wait );
    }

    TRACE( "returning %#x index %d\n", status, *index );
    return status;
}

NTSTATUS d3dkmt_swapchain_queue_present( D3DKMT_HANDLE local, UINT index )
{
    struct d3dkmt_swapchain *swapchain;

    TRACE( "local %#x index %#x\n", local, index );

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return STATUS_INVALID_PARAMETER;
    NtUserPostMessage( swapchain->desc.toplevel, WM_WINE_SWAPCHAIN_PRESENT, swapchain->obj.global, index );
    return STATUS_SUCCESS;
}

NTSTATUS d3dkmt_swapchain_release_image( D3DKMT_HANDLE local, UINT index )
{
    struct d3dkmt_swapchain *swapchain;
    struct swapchain_state state;
    UINT64 value = 0;

    D3DKMT_ACQUIREKEYEDMUTEX2 acquire = { .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
    D3DKMT_RELEASEKEYEDMUTEX2 release = { .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal = { .ObjectCount = 1, .FenceValueArray = &value };

    TRACE( "local %#x index %#x\n", local, index );

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return STATUS_INVALID_PARAMETER;
    acquire.hKeyedMutex = release.hKeyedMutex = swapchain->mutex->obj.local;
    signal.ObjectHandleArray = &swapchain->sync->obj.local;

    NtGdiDdDDIAcquireKeyedMutex2( &acquire );
    value = release.FenceValue = acquire.FenceValue + 1;
    if (state.free_mask != -1) state.free_mask |= (1 << index);
    NtGdiDdDDISignalSynchronizationObjectFromCpu( &signal );
    NtGdiDdDDIReleaseKeyedMutex2( &release );

    return STATUS_SUCCESS;
}

NTSTATUS d3dkmt_swapchain_create( HWND toplevel, HWND hwnd, SIZE size, D3DKMT_HANDLE resources[3],
                                  D3DKMT_HANDLE *local, D3DKMT_HANDLE *global )
{
    struct d3dkmt_swapchain *swapchain = NULL;
    struct swapchain_state state = { 0 };
    NTSTATUS status;

    TRACE( "toplevel %p hwnd %p size %s resources %p local %p global %p\n", toplevel, hwnd,
           debugstr_size(&size), resources, local, global );

    if ((status = d3dkmt_object_alloc( sizeof(*swapchain), D3DKMT_SWAPCHAIN, (void **)&swapchain ))) return status;

    for (UINT i = 0; i < ARRAY_SIZE(swapchain->resources); i++)
    {
        if (!(swapchain->resources[i] = get_d3dkmt_resource( resources[i] ))) break;
        swapchain->desc.resources[i] = swapchain->resources[i]->obj.global;
        state.free_mask |= 1 << i;
    }
    if ((status = d3dkmt_mutex_create( 0, FALSE, &state, sizeof(state), &swapchain->mutex ))) goto failed;
    swapchain->desc.mutex = swapchain->mutex->obj.global;
    if ((status = d3dkmt_sync_create( -1, no_fd, FALSE, &swapchain->sync ))) goto failed;
    swapchain->desc.sync = swapchain->sync->obj.global;
    swapchain->desc.toplevel = toplevel;
    swapchain->desc.hwnd = hwnd;
    swapchain->desc.size = size;

    if ((status = d3dkmt_object_create( &swapchain->obj, -1, no_fd, 0, FALSE, &swapchain->desc, sizeof(swapchain->desc) ))) goto failed;
    *local = swapchain->obj.local;
    *global = swapchain->obj.global;

    TRACE( "Created swapchain %p/%#x global %#x\n", swapchain, *local, *global );
    return status;

failed:
    WARN( "Failed to create swapchain, status %#x\n", status );
    d3dkmt_swapchain_free( swapchain );
    return status;
}

NTSTATUS d3dkmt_swapchain_destroy( D3DKMT_HANDLE local )
{
    struct swapchain_state state = { 0 };
    UINT64 value;

    D3DKMT_ACQUIREKEYEDMUTEX2 acquire = { .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
    D3DKMT_RELEASEKEYEDMUTEX2 release = { .pPrivateRuntimeData = &state, .PrivateRuntimeDataSize = sizeof(state) };
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal = { .ObjectCount = 1, .FenceValueArray = &value };
    struct d3dkmt_swapchain *swapchain;

    TRACE( "local %#x\n", local );

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return STATUS_INVALID_PARAMETER;
    release.hKeyedMutex = acquire.hKeyedMutex = swapchain->mutex->obj.local;
    signal.ObjectHandleArray = &swapchain->sync->obj.local;

    /* invalidate the swapchain and signal any acquire_image waiter */
    NtGdiDdDDIAcquireKeyedMutex2( &acquire );
    value = release.FenceValue = acquire.FenceValue + 1;
    state.free_mask = -1;
    NtGdiDdDDISignalSynchronizationObjectFromCpu( &signal );
    NtGdiDdDDIReleaseKeyedMutex2( &release );

    d3dkmt_swapchain_free( swapchain );
    return STATUS_SUCCESS;
}

D3DKMT_HANDLE d3dkmt_swapchain_get_image( D3DKMT_HANDLE local, UINT index, SIZE *size )
{
    struct d3dkmt_swapchain *swapchain;

    if (!(swapchain = get_d3dkmt_swapchain( local ))) return 0;
    *size = swapchain->desc.size;
    return swapchain->resources[index]->obj.local;
}
