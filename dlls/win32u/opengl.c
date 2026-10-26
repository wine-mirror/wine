/*
 * Copyright 2012 Alexandre Julliard
 * Copyright 2025 Rémi Bernon for CodeWeavers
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
#include <dlfcn.h>
#include <unistd.h>

#include "ntstatus.h"
#include "ntgdi_private.h"
#include "win32u_private.h"
#include "ntuser_private.h"

#include "wine/opengl_driver.h"

#include "dibdrv/dibdrv.h"

WINE_DEFAULT_DEBUG_CHANNEL(wgl);

struct opengl_thread_data
{
    struct opengl_context  *core_context;    /* dummy core context when no client context is active */
    struct opengl_context  *compat_context;  /* dummy COMPATIBILITY context when no client context is active */
    struct opengl_context  *noerror_context; /* dummy NO_ERROR context when no client context is active */
    BOOL                    client_current; /* whether the client context is current */
};

static struct opengl_thread_data *get_opengl_thread_data(void)
{
    struct user_thread_info *info = get_user_thread_info();
    struct opengl_thread_data *data;

    if ((data = info->opengl_data)) return data;
    return (info->opengl_data = calloc( 1, sizeof(*data) ));
}

struct pbuffer
{
    struct opengl_drawable *drawable;

    HDC hdc;
    GLenum texture_format;
    GLenum texture_target;
    GLint mipmap_level;
    GLenum cube_face;
};

static struct pbuffer *pbuffer_from_client_pbuffer( HPBUFFERARB client_pbuffer )
{
    struct opengl_client_pbuffer *client = opengl_client_pbuffer_from_client( client_pbuffer );
    return (struct pbuffer *)(UINT_PTR)client->unix_handle;
}

static const struct opengl_context_attrs core_attrs = { .major = -1, .minor = -1, .profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB };
static const struct opengl_driver_funcs nulldrv_funcs, *driver_funcs = &nulldrv_funcs;
static struct list devices_egl = LIST_INIT( devices_egl );
static struct egl_platform display_egl;
static struct opengl_funcs display_funcs;

static pthread_mutex_t root_context_lock = PTHREAD_MUTEX_INITIALIZER;
static struct opengl_context *root_core, *root_noerror, *root_compat;

static BOOLEAN enabled_extensions[GL_EXTENSION_COUNT];
static struct wgl_pixel_format *pixel_formats;
static UINT formats_count, onscreen_count;

static DWORD get_ascii_config_key( HKEY defkey, HKEY appkey, const char *name,
                                   char *buffer, DWORD size )
{
    char buf[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data[4096])];
    KEY_VALUE_PARTIAL_INFORMATION *info = (void *)buf;

    if (appkey && query_reg_ascii_value( appkey, name, info, sizeof(buf) ))
    {
        size = min( info->DataLength, size - sizeof(WCHAR) ) / sizeof(WCHAR);
        unicode_to_ascii( buffer, (WCHAR *)info->Data, size );
        buffer[size] = 0;
        return 0;
    }

    if (defkey && query_reg_ascii_value( defkey, name, info, sizeof(buf) ))
    {
        size = min( info->DataLength, size - sizeof(WCHAR) ) / sizeof(WCHAR);
        unicode_to_ascii( buffer, (WCHAR *)info->Data, size );
        buffer[size] = 0;
        return 0;
    }

    return ERROR_FILE_NOT_FOUND;
}

static char *query_opengl_option( const char *name )
{
    WCHAR bufferW[MAX_PATH + 16], *p, *appname;
    HKEY defkey, appkey = 0;
    char buffer[4096];
    char *str = NULL;
    DWORD len;

    /* @@ Wine registry key: HKCU\Software\Wine\OpenGL */
    defkey = reg_open_hkcu_key( "Software\\Wine\\OpenGL" );

    /* open the app-specific key */
    appname = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
    if ((p = wcsrchr( appname, '/' ))) appname = p + 1;
    if ((p = wcsrchr( appname, '\\' ))) appname = p + 1;
    len = lstrlenW( appname );

    if (len && len < MAX_PATH)
    {
        HKEY tmpkey;
        int i;

        for (i = 0; appname[i]; i++) bufferW[i] = RtlDowncaseUnicodeChar( appname[i] );
        bufferW[i] = 0;
        appname = bufferW;

        /* @@ Wine registry key: HKCU\Software\Wine\AppDefaults\app.exe\OpenGL */
        if ((tmpkey = reg_open_hkcu_key( "Software\\Wine\\AppDefaults" )))
        {
            static const WCHAR openglW[] = {'\\','O','p','e','n','G','L',0};
            memcpy( appname + i, openglW, sizeof(openglW) );
            appkey = reg_open_key( tmpkey, appname, lstrlenW( appname ) * sizeof(WCHAR) );
            NtClose( tmpkey );
        }
    }

    if (!get_ascii_config_key( defkey, appkey, name, buffer, sizeof(buffer) ))
        str = strdup( buffer );

    if (appkey) NtClose( appkey );
    if (defkey) NtClose( defkey );
    return str;
}

struct extension_entry
{
    const char *name;
    size_t len;
};

#define USE_GL_EXT(x) [x] = { .name = #x, .len = sizeof(#x) - 1 },
static const struct extension_entry all_extensions[] = { ALL_EGL_EXTS ALL_GL_EXTS ALL_WGL_EXTS };
#undef USE_GL_EXT

static int extension_entry_cmp( const void *a, const void *b )
{
    const struct extension_entry *entry_a = a, *entry_b = b;
    size_t len = max( entry_a->len, entry_b->len );
    return strncmp( entry_a->name, entry_b->name, len );
}

static enum opengl_extension parse_extension( const char *ext, size_t len )
{
    const struct extension_entry entry = { .name = ext, .len = len }, *found;

    if ((found = bsearch( &entry, all_extensions, ARRAY_SIZE(all_extensions), sizeof(entry), extension_entry_cmp )))
        return found - all_extensions;

    WARN( "Extension %s unknown\n", debugstr_an(ext, len) );
    return GL_EXTENSION_COUNT;
}

static void parse_extensions( const char *name, BOOLEAN extensions[GL_EXTENSION_COUNT], BOOLEAN set )
{
    enum opengl_extension parsed[GL_EXTENSION_COUNT];
    UINT count = 0;

    while (*name)
    {
        const char *end = name + 1;
        while (*end && *end != ' ') end++;
        parsed[count] = parse_extension( name, end - name );
        if (parsed[count] != GL_EXTENSION_COUNT) count++;
        while (*end == ' ') end++;
        name = end;
    }

    for (UINT i = 0; i < count; i++) extensions[parsed[i]] = set;
}

static void init_enabled_extensions(void)
{
    char *enabled, *disabled;

    if ((enabled = query_opengl_option( "EnabledExtensions" )))
        parse_extensions( enabled, enabled_extensions, TRUE );
    else
        memset( enabled_extensions, TRUE, sizeof(enabled_extensions) );

    if ((disabled = query_opengl_option( "DisabledExtensions" )))
        parse_extensions( disabled, enabled_extensions, FALSE );

    free( enabled );
    free( disabled );
}

static const char *parse_version( const char *version, int *major, int *minor )
{
    const char *ptr = version;

    *major = atoi( ptr );
    if (*major <= 0) *major = 1;
    while (isdigit( *ptr )) ++ptr;
    if (*ptr++ != '.') ERR( "Invalid OpenGL version string %s.\n", debugstr_a(version) );
    *minor = atoi( ptr );
    if (*minor < 0) *minor = 0;
    while (isdigit( *ptr )) ++ptr;

    return ptr;
}

static void parse_current_extensions( int major, BOOLEAN extensions[GL_EXTENSION_COUNT] )
{
    const struct opengl_funcs *funcs = &display_funcs;

    if (major >= 3)
    {
        GLint extensions_count;
        funcs->p_glGetIntegerv( GL_NUM_EXTENSIONS, &extensions_count );
        for (GLint i = 0; i < extensions_count; i++)
        {
            const char *name = (const char *)funcs->p_glGetStringi( GL_EXTENSIONS, i );
            enum opengl_extension ext = parse_extension( name, strlen( name ) );
            if (ext != GL_EXTENSION_COUNT) extensions[ext] = TRUE;
        }
    }
    else
    {
        parse_extensions( (const char *)funcs->p_glGetString( GL_EXTENSIONS ), extensions, TRUE );
    }
}

static struct opengl_context *internal_context_create( struct opengl_context_attrs attrs, struct opengl_context *root )
{
    struct opengl_context *context = NULL;

    /* create a context with the requested format or try to use a standard RGB format */
    if (attrs.format) context = driver_funcs->p_context_create( &attrs, root );
    if (!context) for (attrs.format = 1; attrs.format <= formats_count; attrs.format++)
    {
        struct wgl_pixel_format *desc = pixel_formats + attrs.format - 1;
        if (!(desc->pfd.dwFlags & PFD_SUPPORT_OPENGL)) continue;
        if (desc->pfd.iPixelType != PFD_TYPE_RGBA) continue;
        if (desc->pfd.cColorBits < 24) continue;

        if ((context = driver_funcs->p_context_create( &attrs, root ))) break;
    }

    if (!context)
    {
        ERR( "Failed to create internal %s context with attrs %s\n", root ? "thread" : "root", debugstr_opengl_context_attrs( &attrs ) );
        if (!(context = calloc( 1, sizeof(*context) ))) return NULL;
    }
    context->root_context = root ? root : context;
    context->attrs = attrs;

    TRACE( "Created internal %s context %p with attrs %s\n", root ? "thread" : "root", context, debugstr_opengl_context_attrs( &attrs ) );
    return context;
}

static struct opengl_context *get_root_context( struct opengl_context_attrs attrs )
{
    struct opengl_context **root;

    if (attrs.profile & WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB && driver_funcs->broken_sharing) root = &root_compat;
    else if (attrs.no_error) root = &root_noerror;
    else root = &root_core;

    if (!*root)
    {
        pthread_mutex_lock( &root_context_lock );
        *root = internal_context_create( attrs, NULL );
        memcpy( (*root)->extensions, root_core->extensions, sizeof(root_core->extensions) );
        pthread_mutex_unlock( &root_context_lock );
    }

    return *root;
}

static void opengl_context_init( struct opengl_context *context )
{
#define USE_GL_EXT(x) [x] = TRUE,
    static const BOOLEAN exposed_extensions[GL_EXTENSION_COUNT] = { ALL_GL_CLIENT_EXTS ALL_WGL_EXTS };
#undef USE_GL_EXT
    struct opengl_context *root = get_root_context( context->attrs );
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_client_context *client;
    BOOL doublebuffer;
    const char *str;
    size_t len;

    if (!(str = (const char *)funcs->p_glGetString( GL_VERSION ))) str = "1.0";
    parse_version( str, &context->attrs.major, &context->attrs.minor );

    if (context->attrs.major >= 3)
    {
        if (context->attrs.major > 3 || context->attrs.minor > 1)
            funcs->p_glGetIntegerv( GL_CONTEXT_PROFILE_MASK, (GLint *)&context->attrs.profile );
        funcs->p_glGetIntegerv( GL_CONTEXT_FLAGS, (GLint *)&context->attrs.flags );
    }

    TRACE( "context %p attrs %s version %s\n", context, debugstr_opengl_context_attrs( &context->attrs ), str );

    parse_current_extensions( context->attrs.major, context->extensions );

    if ((client = opengl_client_context_from_client( context->client_context )))
    {
        client->attrs = context->attrs;

        if ((len = strlen( str )) >= ARRAY_SIZE(client->version_str)) FIXME( "version_str buffer too small, need %zu\n", len );
        lstrcpynA( client->version_str, str, ARRAY_SIZE(client->version_str) );

        client->extensions[GL_EXT_memory_object_win32] = context->extensions[GL_EXT_memory_object_fd];
        client->extensions[GL_EXT_semaphore_win32] = context->extensions[GL_EXT_semaphore_fd];

        for (UINT i = MIN_GL_EXTENSION; i <= MAX_GL_EXTENSION; i++)
        {
            if (!context->extensions[i]) continue;
            if (!enabled_extensions[i]) TRACE( "-- %s (disabled)\n", all_extensions[i].name );
            else if (!exposed_extensions[i]) TRACE( "-- %s (hidden)\n", all_extensions[i].name );
            client->extensions[i] = enabled_extensions[i] && exposed_extensions[i];
        }
        for (UINT i = MIN_WGL_EXTENSION; i <= MAX_WGL_EXTENSION; i++)
        {
            if (!root->extensions[i]) continue;
            if (!enabled_extensions[i]) TRACE( "-- %s (disabled)\n", all_extensions[i].name );
            else if (!exposed_extensions[i]) TRACE( "-- %s (hidden)\n", all_extensions[i].name );
            client->extensions[i] = enabled_extensions[i] && exposed_extensions[i];
        }
    }

    doublebuffer = !!(pixel_formats[context->attrs.format - 1].pfd.dwFlags & PFD_DOUBLEBUFFER);
    context->draw_buffers[0] = doublebuffer ? GL_BACK : GL_FRONT;
    context->read_buffer = doublebuffer ? GL_BACK : GL_FRONT;

    context->initialized = TRUE;
}

void *opengl_drawable_create( const struct opengl_drawable_funcs *funcs, int format,
                              struct client_surface *client, const SIZE *size )
{
    struct opengl_drawable *drawable;

    if (!(drawable = calloc( 1, funcs->size ))) return NULL;
    drawable->funcs = funcs;
    drawable->ref = 1;

    drawable->format = format;
    drawable->interval = INT_MIN;
    drawable->doublebuffer = !!(pixel_formats[format - 1].pfd.dwFlags & PFD_DOUBLEBUFFER);
    drawable->stereo = !!(pixel_formats[format - 1].pfd.dwFlags & PFD_STEREO);
    drawable->srgb = !!(pixel_formats[format - 1].framebuffer_srgb_capable);

    if (!(drawable->client = client)) drawable->virtual_size = drawable->monitor_size = *size;
    else
    {
        drawable->hwnd = get_client_surface_window( client );
        client_surface_get_size( client, &drawable->virtual_size, &drawable->monitor_size );
        client_surface_add_ref( client );
    }

    opengl_drawable_map_buffer( drawable, GL_FRONT_LEFT, GL_FRONT_LEFT );
    opengl_drawable_map_buffer( drawable, GL_FRONT, GL_FRONT );
    opengl_drawable_map_buffer( drawable, GL_LEFT, GL_LEFT );
    opengl_drawable_map_buffer( drawable, GL_FRONT_AND_BACK, GL_FRONT_AND_BACK );

    if (drawable->doublebuffer)
    {
        opengl_drawable_map_buffer( drawable, GL_BACK_LEFT, GL_BACK_LEFT );
        opengl_drawable_map_buffer( drawable, GL_BACK, GL_BACK );
    }
    if (drawable->stereo)
    {
        opengl_drawable_map_buffer( drawable, GL_FRONT_RIGHT, GL_FRONT_RIGHT );
        opengl_drawable_map_buffer( drawable, GL_RIGHT, GL_RIGHT );
        if (drawable->doublebuffer) opengl_drawable_map_buffer( drawable, GL_BACK_RIGHT, GL_BACK_RIGHT );
    }

    TRACE( "created %s\n", debugstr_opengl_drawable( drawable ) );
    return drawable;
}

void opengl_drawable_add_ref( struct opengl_drawable *drawable )
{
    ULONG ref = InterlockedIncrement( &drawable->ref );
    TRACE( "%s increasing refcount to %u\n", debugstr_opengl_drawable( drawable ), ref );
}

void opengl_drawable_release( struct opengl_drawable *drawable )
{
    ULONG ref = InterlockedDecrement( &drawable->ref );
    TRACE( "%s decreasing refcount to %u\n", debugstr_opengl_drawable( drawable ), ref );

    if (!ref)
    {
        const struct opengl_funcs *funcs = &display_funcs;
        const struct egl_platform *egl = &display_egl;

        drawable->funcs->destroy( drawable );
        if (drawable->surface) funcs->p_eglDestroySurface( egl->display, drawable->surface );
        if (drawable->client)
        {
            use_window_client_surface( drawable->client, FALSE );
            client_surface_release( drawable->client );
        }
        free( drawable );
    }
}

static void opengl_drawable_set_interval( struct opengl_drawable *drawable, int interval )
{
    if (!get_client_surface_window( drawable->client )) return;
    if (interval == drawable->interval) return;
    drawable->pending_flags |= GL_FLUSH_INTERVAL;
    drawable->interval = interval;
}

static void opengl_drawable_resize( struct opengl_drawable *drawable )
{
    if (!get_client_surface_window( drawable->client )) return;
    if (!client_surface_get_size( drawable->client, &drawable->virtual_size, &drawable->monitor_size )) return;
    drawable->pending_flags |= GL_FLUSH_UPDATED;
}

static void opengl_drawable_flush( struct opengl_drawable *drawable, UINT flags )
{
    if (!drawable->funcs->flush) return;
    flags |= drawable->pending_flags;
    drawable->pending_flags = 0;
    if (flags) drawable->funcs->flush( drawable, flags );
}

static BOOL opengl_drawable_swap( struct opengl_drawable *drawable )
{
    if (get_client_surface_window( drawable->client ) == NULL) return FALSE;
    client_surface_update( drawable->client );
    return drawable->funcs->swap( drawable );
}

static struct opengl_context *get_thread_context( struct opengl_context *root, struct opengl_drawable *drawable )
{
    struct opengl_context_attrs attrs = root ? root->attrs : core_attrs;
    struct opengl_thread_data *data = get_opengl_thread_data();
    struct opengl_context **context;

    if (!root && !(root = get_root_context( attrs ))) return NULL;

    if (attrs.profile & WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB && driver_funcs->broken_sharing) context = &data->compat_context;
    else if (attrs.no_error) context = &data->noerror_context;
    else context = &data->core_context;

    /* re-create the context if the drawable we want to activate uses a different format */
    if (drawable && driver_funcs->context_format) attrs.format = drawable->format;
    if (*context && attrs.format && (*context)->attrs.format != attrs.format)
    {
        driver_funcs->p_context_destroy( *context );
        *context = NULL;
    }

    if (!*context) *context = internal_context_create( attrs, root );
    return *context;
}

static void context_exchange_drawables( struct opengl_context *context, struct opengl_drawable **draw, struct opengl_drawable **read )
{
    struct opengl_drawable *old_draw = context->draw, *old_read = context->read;
    context->draw = *draw;
    context->read = *read;
    *draw = old_draw;
    *read = old_read;
}

static BOOL make_internal_context_current( struct opengl_context *context, struct opengl_drawable *drawable )
{
    struct opengl_drawable *old_draw, *old_read;

    if (!driver_funcs->p_context_activate( context, drawable, drawable )) return FALSE;
    if (!context->initialized) opengl_context_init( context );
    NtCurrentTeb()->glReserved2 = context;
    get_opengl_thread_data()->client_current = FALSE;

    /* keep a reference on the drawable while active, as a client context would */
    if ((old_draw = drawable)) opengl_drawable_add_ref( old_draw );
    if ((old_read = drawable)) opengl_drawable_add_ref( old_read );
    context_exchange_drawables( context, &old_draw, &old_read );
    if (old_draw) opengl_drawable_release( old_draw );
    if (old_read) opengl_drawable_release( old_read );

    return TRUE;
}

static BOOL make_thread_context_current( struct opengl_context *root, struct opengl_drawable *drawable )
{
    return make_internal_context_current( get_thread_context( root, drawable ), drawable );
}

struct vertex
{
    struct { float x; float y; } pos;
    struct { float x; float y; } tex;
};

#define GAMMA_RAMP_SIZE 256

static GLuint framebuffer_program_create( BOOL compat, LONG *gamma_serial )
{
    static const char *vertex_shader_compat =
        "#version 120\n"
        "\n"
        "attribute vec2 pos;\n"
        "attribute vec2 tex;\n"
        "varying vec2 uv;\n"
        "\n"
        "void main(void)\n"
        "{\n"
        "    gl_Position.xy = pos;\n"
        "    gl_Position.zw = vec2(0, 1);\n"
        "    uv = tex;\n"
        "}\n"
        "";
    static const char *vertex_shader =
        "#version 330\n"
        "\n"
        "in vec2 pos;\n"
        "in vec2 tex;\n"
        "out vec2 uv;\n"
        "\n"
        "void main(void)\n"
        "{\n"
        "    gl_Position.xy = pos;\n"
        "    gl_Position.zw = vec2(0, 1);\n"
        "    uv = tex;\n"
        "}\n"
        "";
    static const char *fragment_shader_compat =
        "#version 120\n"
        "\n"
        "uniform sampler2D color;\n"
        "uniform vec4 ramp[256];\n"
        "\n"
        "varying vec2 uv;\n"
        "\n"
        "vec3 color_from_index(vec3 index)\n"
        "{\n"
        "    ivec3 i = ivec3(index);\n"
        "    return vec3(ramp[i.r].r, ramp[i.g].g, ramp[i.b].b);\n"
        "}\n"
        "\n"
        "void main(void)\n"
        "{\n"
        "    vec3 sample = texture2D(color, uv).rgb * 255.0;\n"
        "    vec3 prev = floor(sample);\n"
        "    vec3 next = ceil(sample);\n"
        "    gl_FragColor.rgb = mix(color_from_index(prev), color_from_index(next), sample - prev);\n"
        "    gl_FragColor.a = 1.0;\n"
        "}\n"
        "";
    static const char *fragment_shader =
        "#version 330\n"
        "\n"
        "uniform sampler2D color;\n"
        "uniform vec4 ramp[256];\n"
        "\n"
        "in vec2 uv;\n"
        "layout(location = 0) out vec4 frag;\n"
        "\n"
        "vec3 color_from_index(vec3 index)\n"
        "{\n"
        "    ivec3 i = ivec3(index);\n"
        "    return vec3(ramp[i.r].r, ramp[i.g].g, ramp[i.b].b);\n"
        "}\n"
        "\n"
        "void main(void)\n"
        "{\n"
        "    vec3 sample = texture(color, uv).xyz * 255.0;\n"
        "    vec3 prev = floor(sample);\n"
        "    vec3 next = ceil(sample);\n"
        "    frag.xyz = mix(color_from_index(prev), color_from_index(next), sample - prev);\n"
        "    frag.a = 1.0;\n"
        "}\n"
        "";

    const struct opengl_funcs *funcs = &display_funcs;
    float ramp_data[GAMMA_RAMP_SIZE * 4];
    GLuint vs = 0, fs = 0, program = 0;
    char error[512];
    GLint success;

    if (!(vs = funcs->p_glCreateShader( GL_VERTEX_SHADER ))) goto failed;
    funcs->p_glShaderSource( vs, 1, compat ? &vertex_shader_compat : &vertex_shader, NULL );
    funcs->p_glCompileShader( vs );
    funcs->p_glGetShaderiv( vs, GL_COMPILE_STATUS, &success );
    if (!success) goto failed;

    if (!(fs = funcs->p_glCreateShader( GL_FRAGMENT_SHADER ))) goto failed;
    funcs->p_glShaderSource( fs, 1, compat ? &fragment_shader_compat : &fragment_shader, NULL );
    funcs->p_glCompileShader( fs );
    funcs->p_glGetShaderiv( fs, GL_COMPILE_STATUS, &success );
    if (!success) goto failed;

    if (!(program = funcs->p_glCreateProgram())) goto failed;
    funcs->p_glAttachShader( program, vs );
    funcs->p_glAttachShader( program, fs );

    funcs->p_glBindAttribLocation( program, 0, "pos" );
    funcs->p_glBindAttribLocation( program, 1, "tex" );

    funcs->p_glLinkProgram( program );
    funcs->p_glGetProgramiv( program, GL_LINK_STATUS, &success );
    if (!success) goto failed;

    funcs->p_glDeleteShader( fs );
    funcs->p_glDeleteShader( vs );

    funcs->p_glUseProgram( program );

    funcs->p_glUniform1i( funcs->p_glGetUniformLocation( program, "color" ), 0 );

    get_float_gamma_ramp( ramp_data, gamma_serial );
    funcs->p_glUniform4fv( funcs->p_glGetUniformLocation( program, "ramp" ), GAMMA_RAMP_SIZE, ramp_data );

    return program;

failed:
    if (vs)
    {
        funcs->p_glGetShaderInfoLog( vs, sizeof(error), NULL, error );
        ERR( "Vertex shader info log: %s\n", error );
        funcs->p_glDeleteShader( vs );
    }
    if (fs)
    {
        funcs->p_glGetShaderInfoLog( fs, sizeof(error), NULL, error );
        ERR( "Fragment shader info log: %s\n", error );
        funcs->p_glDeleteShader( fs );
    }
    if (program)
    {
        funcs->p_glGetProgramInfoLog( program, sizeof(error), NULL, error );
        ERR( "Program info log: %s\n", error );
        funcs->p_glDeleteProgram( program );
    }
    return 0;
}

struct framebuffer_surface
{
    struct opengl_drawable  base;
    struct opengl_context  *root_context;
    struct opengl_drawable *target;         /* driver drawable to present to */
    LONG                    gamma_serial;   /* serial of the last gamma ramp update */
    GLuint                  program;        /* shader program for gamma or multisampled blits */
    D3DKMT_HANDLE           swapchain;      /* target swapchain for cross-process rendering */
};

static const struct opengl_drawable_funcs framebuffer_surface_funcs;

static struct framebuffer_surface *framebuffer_from_opengl_drawable( struct opengl_drawable *base )
{
    return CONTAINING_RECORD( base, struct framebuffer_surface, base );
}

static struct opengl_drawable *get_target( struct opengl_drawable *drawable, struct opengl_context *context )
{
    if (drawable->funcs == &framebuffer_surface_funcs)
    {
        struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
        return surface->target;
    }
    return drawable;
}

static void make_client_context_current(void)
{
    struct opengl_context *context, *internal = NtCurrentTeb()->glReserved2;
    struct opengl_thread_data *thread_data = get_opengl_thread_data();
    struct opengl_drawable *old_draw = NULL, *old_read = NULL;

    if (!(context = NtCurrentTeb()->glContext) || thread_data->client_current) return;
    if (!driver_funcs->p_context_activate( context, get_target( context->draw, context ), get_target( context->read, context ) ))
    {
        ERR( "Failed to restore client context, expect trouble\n" );
        return;
    }
    NtCurrentTeb()->glReserved2 = context;
    thread_data->client_current = TRUE;

    /* clear the internal context drawables when activating client */
    context_exchange_drawables( internal, &old_draw, &old_read );
    if (old_draw) opengl_drawable_release( old_draw );
    if (old_read) opengl_drawable_release( old_read );
}

static GLenum color_format_from_pfd( const struct wgl_pixel_format *desc, BOOL srgb )
{
    TRACE( "format type %u bits %u/%u/%u/%u\n", desc->pixel_type, desc->pfd.cRedBits,
           desc->pfd.cGreenBits, desc->pfd.cBlueBits, desc->pfd.cAlphaBits );

    if (desc->pixel_type == WGL_TYPE_RGBA_FLOAT_ARB)
    {
        if (desc->pfd.cAlphaBits == 32) return GL_RGBA32F;
        if (desc->pfd.cAlphaBits == 16) return GL_RGBA16F;
        if (desc->pfd.cBlueBits == 32) return GL_RGB32F;
        if (desc->pfd.cBlueBits == 16) return GL_RGB16F;
        if (desc->pfd.cGreenBits == 32) return GL_RG32F;
        if (desc->pfd.cGreenBits == 16) return GL_RG16F;
        if (desc->pfd.cRedBits == 32) return GL_R32F;
        if (desc->pfd.cRedBits == 16) return GL_R16F;
    }
    else
    {
        if (desc->pfd.cBlueBits == 10 && desc->pfd.cGreenBits == 10 &&
            desc->pfd.cRedBits == 10 && desc->pfd.cAlphaBits == 2)
            return GL_RGB10_A2;
        if (desc->pfd.cAlphaBits == 32) return GL_RGBA32UI;
        if (desc->pfd.cAlphaBits == 16) return GL_RGBA16;
        if (desc->pfd.cAlphaBits == 8) return srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8;
        if (desc->pfd.cAlphaBits == 4) return GL_RGBA4;
        if (desc->pfd.cBlueBits == 32) return GL_RGB32UI;
        if (desc->pfd.cBlueBits == 16) return GL_RGB16;
        if (desc->pfd.cBlueBits == 8) return srgb ? GL_SRGB8 : GL_RGB8;
        if (desc->pfd.cBlueBits == 4) return GL_RGB4;
        if (desc->pfd.cGreenBits == 32) return GL_RG32UI;
        if (desc->pfd.cGreenBits == 16) return GL_RG16;
        if (desc->pfd.cGreenBits == 8) return GL_RG8;
        if (desc->pfd.cRedBits == 32) return GL_R32UI;
        if (desc->pfd.cRedBits == 16) return GL_R16;
        if (desc->pfd.cRedBits == 8) return GL_R8;
    }

    FIXME( "Unsupported format type %u bits %u/%u/%u/%u\n", desc->pixel_type, desc->pfd.cRedBits,
           desc->pfd.cGreenBits, desc->pfd.cBlueBits, desc->pfd.cAlphaBits );
    return 0;
}

static GLenum format_from_pfd( const struct wgl_pixel_format *desc )
{
    if (desc->pfd.cAlphaBits) return GL_RGBA;
    if (desc->pfd.cBlueBits) return GL_RGB;
    if (desc->pfd.cGreenBits) return GL_RG;
    if (desc->pfd.cRedBits) return GL_RED;

    FIXME( "Unsupported format type %u bits %u/%u/%u/%u\n", desc->pixel_type, desc->pfd.cRedBits,
           desc->pfd.cGreenBits, desc->pfd.cBlueBits, desc->pfd.cAlphaBits );
    return 0;
}

static GLenum depth_format_from_pfd( const struct wgl_pixel_format *desc )
{
    TRACE( "format bits %u/%u\n", desc->pfd.cStencilBits, desc->pfd.cDepthBits );

    if (desc->pfd.cStencilBits)
    {
        if (desc->pfd.cDepthBits == 32) return GL_DEPTH32F_STENCIL8;
        if (desc->pfd.cDepthBits == 24) return GL_DEPTH24_STENCIL8;
    }
    else
    {
        if (desc->pfd.cDepthBits == 32) return GL_DEPTH_COMPONENT32;
        if (desc->pfd.cDepthBits == 24) return GL_DEPTH_COMPONENT24;
        if (desc->pfd.cDepthBits == 16) return GL_DEPTH_COMPONENT16;
    }

    FIXME( "Unsupported format bits %u/%u\n", desc->pfd.cStencilBits, desc->pfd.cDepthBits );
    return 0;
}

static void init_framebuffer_attachment( struct opengl_drawable *drawable, GLenum fbo, GLenum attachment, GLenum type, GLuint name, SIZE size )
{
    const struct wgl_pixel_format *desc = pixel_formats + drawable->format - 1;
    GLenum internal_format = attachment == GL_DEPTH_ATTACHMENT ? depth_format_from_pfd( desc ) : color_format_from_pfd( desc, drawable->srgb );
    const char *kind = attachment == GL_DEPTH_ATTACHMENT ? "depth" : "color";
    const struct opengl_funcs *funcs = &display_funcs;

    switch (type)
    {
    case GL_RENDERBUFFER:
        if (attachment != GL_DEPTH_ATTACHMENT && fbo == drawable->read_fbo) ERR( "Unexpected GL_RENDERBUFFER for read FBO\n" );
        funcs->p_glBindRenderbuffer( GL_RENDERBUFFER, name );
        if (fbo == drawable->read_fbo) funcs->p_glRenderbufferStorage( GL_RENDERBUFFER, internal_format, size.cx, size.cy );
        else funcs->p_glRenderbufferStorageMultisample( GL_RENDERBUFFER, desc->samples, internal_format, size.cx, size.cy );
        break;
    case GL_TEXTURE:
        if (drawable->read_fbo != drawable->draw_fbo && fbo == drawable->draw_fbo) ERR( "Unexpected GL_TEXTURE for draw FBO\n" );
        funcs->p_glBindTexture( GL_TEXTURE_2D, name );
        funcs->p_glTexImage2D( GL_TEXTURE_2D, 0, internal_format, size.cx, size.cy, 0, format_from_pfd( desc ), GL_BYTE, NULL );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0 );
        break;
    default:
        ERR( "Unexpected type %#x\n", type );
        return;
    }

    TRACE( "drawable %p/%u resized %s buffer %#x/%u to %s\n", drawable, fbo, kind, attachment, name, debugstr_size( &size ) );
}

static void resize_framebuffer_attachment( struct opengl_drawable *drawable, GLenum fbo, GLenum attachment, SIZE size )
{
    const struct opengl_funcs *funcs = &display_funcs;
    GLenum type;
    GLuint name;

    funcs->p_glGetFramebufferAttachmentParameteriv( GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, (GLint *)&name );
    funcs->p_glGetFramebufferAttachmentParameteriv( GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, (GLint *)&type );

    init_framebuffer_attachment( drawable, fbo, attachment, type, name, size );
}

static void destroy_framebuffer_attachment( struct opengl_drawable *drawable, GLenum fbo, GLenum attachment )
{
    const char *kind = attachment == GL_DEPTH_ATTACHMENT ? "depth" : "color";
    const struct opengl_funcs *funcs = &display_funcs;
    GLenum type;
    GLuint name;

    funcs->p_glGetFramebufferAttachmentParameteriv( GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, (GLint *)&name );
    funcs->p_glGetFramebufferAttachmentParameteriv( GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, (GLint *)&type );

    switch (type)
    {
    case GL_RENDERBUFFER: funcs->p_glDeleteRenderbuffers( 1, &name ); break;
    case GL_TEXTURE: funcs->p_glDeleteTextures( 1, &name ); break;
    default: ERR( "Unexpected type %#x\n", type ); return;
    }

    TRACE( "drawable %p/%u destroyed %s buffer %#x/%u\n", drawable, fbo, kind, attachment, name );
}

static UINT framebuffer_image_count( struct opengl_drawable *drawable )
{
    GLuint count = 1;
    if (drawable->doublebuffer) count *= 2;
    if (drawable->stereo) count *= 2;
    return count;
}

static void create_framebuffer( struct opengl_drawable *drawable, GLuint *fbo, SIZE size )
{
    const struct wgl_pixel_format *desc = pixel_formats + drawable->format - 1;
    GLuint count = framebuffer_image_count( drawable ), name;
    const struct opengl_funcs *funcs = &display_funcs;
    GLenum ret;

    funcs->p_glGenFramebuffers( 1, fbo );
    funcs->p_glBindFramebuffer( GL_FRAMEBUFFER, *fbo );

    for (GLuint i = 0; i < count; i++)
    {
        if (fbo == &drawable->draw_fbo)
        {
            funcs->p_glGenRenderbuffers( 1, &name );
            init_framebuffer_attachment( drawable, *fbo, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, name, size );
            funcs->p_glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, name );
        }
        else
        {
            funcs->p_glGenTextures( 1, &name );
            init_framebuffer_attachment( drawable, *fbo, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE, name, size );
            funcs->p_glFramebufferTexture( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, name, 0 );
        }
        TRACE( "drawable %p/%u created color buffer %#x/%u, %s\n", drawable, *fbo, GL_COLOR_ATTACHMENT0 + i, name, debugstr_size( &size ) );
    }

    if (desc->pfd.cDepthBits)
    {
        funcs->p_glGenRenderbuffers( 1, &name );
        init_framebuffer_attachment( drawable, *fbo, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, name, size );
        funcs->p_glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, name );
        if (desc->pfd.cStencilBits) funcs->p_glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, name );
        TRACE( "drawable %p/%u created depth buffer %u, %s\n", drawable, *fbo, name, debugstr_size( &size ) );
    }

    TRACE( "drawable %p created framebuffer %u\n", drawable, *fbo );

    ret = funcs->p_glCheckFramebufferStatus( GL_FRAMEBUFFER );
    if (ret != GL_FRAMEBUFFER_COMPLETE) ERR( "glCheckFramebufferStatus returned %#x\n", ret );
}

static void resize_framebuffer( struct opengl_drawable *drawable, GLuint fbo, BOOL read, SIZE size )
{
    const struct wgl_pixel_format *desc = pixel_formats + drawable->format - 1;
    const struct opengl_funcs *funcs = &display_funcs;
    GLuint count = framebuffer_image_count( drawable );
    GLenum ret;

    funcs->p_glBindFramebuffer( GL_FRAMEBUFFER, fbo );

    for (GLuint i = 0; i < count; i++) resize_framebuffer_attachment( drawable, fbo, GL_COLOR_ATTACHMENT0 + i, size );
    if (desc->pfd.cDepthBits) resize_framebuffer_attachment( drawable, fbo, GL_DEPTH_ATTACHMENT, size );

    ret = funcs->p_glCheckFramebufferStatus( GL_FRAMEBUFFER );
    if (ret != GL_FRAMEBUFFER_COMPLETE) ERR( "glCheckFramebufferStatus returned %#x\n", ret );
    TRACE( "drawable %p/%u resized buffers to %s\n", drawable, fbo, debugstr_size( &size ) );
}

static void destroy_framebuffer( struct opengl_drawable *drawable, GLuint fbo )
{
    const struct wgl_pixel_format *desc = pixel_formats + drawable->format - 1;
    const struct opengl_funcs *funcs = &display_funcs;
    GLuint count = framebuffer_image_count( drawable );

    funcs->p_glBindFramebuffer( GL_FRAMEBUFFER, fbo );

    for (GLuint i = 0; i < count; i++) destroy_framebuffer_attachment( drawable, fbo, GL_COLOR_ATTACHMENT0 + i );
    if (desc->pfd.cDepthBits) destroy_framebuffer_attachment( drawable, fbo, GL_DEPTH_ATTACHMENT );

    funcs->p_glDeleteFramebuffers( 1, &fbo );
    TRACE( "drawable %p destroyed framebuffer %u\n", drawable, fbo );
}

static void framebuffer_surface_reset( struct opengl_drawable *drawable )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );

    TRACE( "%s\n", debugstr_opengl_drawable( drawable ) );

    if (drawable->draw_fbo != drawable->read_fbo)
        destroy_framebuffer( drawable, drawable->draw_fbo );
    destroy_framebuffer( drawable, drawable->read_fbo );
    drawable->draw_fbo = drawable->read_fbo = 0;

    if (surface->program)
    {
        const struct opengl_funcs *funcs = &display_funcs;

        surface->gamma_serial = 0;
        funcs->p_glDeleteProgram( surface->program );
        surface->program = 0;
    }
}

static void framebuffer_surface_destroy( struct opengl_drawable *drawable )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );

    TRACE( "%s\n", debugstr_opengl_drawable( drawable ) );

    if (surface->root_context)
    {
        make_thread_context_current( surface->root_context, NULL );
        framebuffer_surface_reset( drawable );
        make_client_context_current();
    }
    if (surface->swapchain) d3dkmt_swapchain_destroy_remote( surface->swapchain );
    if (surface->target) opengl_drawable_release( surface->target );
}

static NTSTATUS framebuffer_swapchain_acquire_image( struct opengl_drawable *drawable, UINT *index )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
    NTSTATUS status;
    SIZE size;

    if (!drawable->hwnd) return STATUS_NOT_IMPLEMENTED;

    for (;;)
    {
        if (surface->swapchain)
        {
            if (!(status = d3dkmt_swapchain_acquire_image( surface->swapchain, index ))) return status;
            d3dkmt_swapchain_destroy_remote( surface->swapchain );
            surface->swapchain = 0;
            if (status != STATUS_GRAPHICS_ALLOCATION_CONTENT_LOST) return status;
        }

        if ((status = d3dkmt_swapchain_create_remote( drawable->hwnd, &size, &surface->swapchain ))) return status;
        if (memcmp( &size, &drawable->virtual_size, sizeof(size) ))
        {
            drawable->virtual_size = drawable->monitor_size = size;
            opengl_drawable_flush( drawable, GL_FLUSH_UPDATED );
        }
    }
}

static NTSTATUS framebuffer_swapchain_queue_present( struct opengl_drawable *drawable, UINT index )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
    struct client_surface *client;

    if (!(client = drawable->client)) return STATUS_NOT_IMPLEMENTED;
    if (!surface->swapchain) return STATUS_NOT_IMPLEMENTED;

    return d3dkmt_swapchain_queue_present( surface->swapchain, index );
}

static void blit_framebuffer_surface( struct opengl_drawable *drawable )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
    SIZE src = drawable->virtual_size, dst = drawable->monitor_size;
    BOOL compat = surface->root_context == root_compat;
    float ramp_data[GAMMA_RAMP_SIZE * 4];
    GLenum ret, draw_buffer = GL_BACK;
    GLuint fbo = 0, tex = 0;
    NTSTATUS status;
    UINT index = -1;

    TRACE( "%s src %s dst %s fbo %u\n", debugstr_opengl_drawable( drawable ), debugstr_size( &src ), debugstr_size( &dst ), drawable->read_fbo );

    if ((status = framebuffer_swapchain_acquire_image( drawable, &index )))
        WARN( "Failed to acquire swapchain image, status %#x\n", status );
    else
    {
        D3DKMT_HANDLE image = d3dkmt_swapchain_get_image( surface->swapchain, index, &src );

        funcs->p_glGenFramebuffers( 1, &fbo );
        funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, fbo );

        funcs->p_glGenTextures( 1, &tex );
        driver_funcs->p_texture_import( tex, image, src );
        funcs->p_glFramebufferTexture( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0 );

        ret = funcs->p_glCheckFramebufferStatus( GL_DRAW_FRAMEBUFFER );
        if (ret != GL_FRAMEBUFFER_COMPLETE) ERR( "glCheckFramebufferStatus returned %#x\n", ret );

        draw_buffer = GL_COLOR_ATTACHMENT0;
    }

    if (drawable->read_fbo != drawable->draw_fbo)
    {
        /* Resolve mutlisampled draw buffer. */
        funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, drawable->draw_fbo );
        funcs->p_glReadBuffer( GL_COLOR_ATTACHMENT0 );
        funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, drawable->read_fbo );
        funcs->p_glDrawBuffer( GL_COLOR_ATTACHMENT0 );
        if (drawable->srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
        funcs->p_glBlitFramebuffer( 0, 0, src.cx, src.cy, 0, 0, src.cx, src.cy, GL_COLOR_BUFFER_BIT, GL_NEAREST );
    }

    funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, drawable->read_fbo );
    funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, fbo );
    funcs->p_glDrawBuffer( draw_buffer );
    if (drawable->srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );

    if (drawable->read_fbo == drawable->draw_fbo && use_default_gamma_ramp())
    {
        funcs->p_glReadBuffer( GL_COLOR_ATTACHMENT0 );
        funcs->p_glBlitFramebuffer( 0, 0, src.cx, src.cy, 0, 0, dst.cx, dst.cy, GL_COLOR_BUFFER_BIT, GL_LINEAR );
    }
    else if (surface->program || (surface->program = framebuffer_program_create( compat, &surface->gamma_serial )))
    {
        struct vertex vertex[] =
        {
            {{-1, -1}, {0, 0}},
            {{+1, -1}, {1, 0}},
            {{-1, +1}, {0, 1}},
            {{+1, +1}, {1, 1}},
        };
        GLuint vao, vbo;
        GLint front;

        funcs->p_glUseProgram( surface->program );

        funcs->p_glActiveTexture( GL_TEXTURE0 );
        funcs->p_glGetFramebufferAttachmentParameteriv( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &front );
        funcs->p_glBindTexture( GL_TEXTURE_2D, front );

        if (get_float_gamma_ramp( ramp_data, &surface->gamma_serial ))
            funcs->p_glUniform4fv( funcs->p_glGetUniformLocation( surface->program, "ramp" ), GAMMA_RAMP_SIZE, ramp_data );

        funcs->p_glViewport( 0, 0, dst.cx, dst.cy );

        funcs->p_glGenBuffers( 1, &vbo );
        funcs->p_glBindBuffer( GL_ARRAY_BUFFER, vbo );
        funcs->p_glBufferData( GL_ARRAY_BUFFER, sizeof(vertex), vertex, GL_STATIC_DRAW );

        funcs->p_glGenVertexArrays( 1, &vao );
        funcs->p_glBindVertexArray( vao );
        funcs->p_glVertexAttribPointer( 0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vertex), (void *)offsetof(struct vertex, pos) );
        funcs->p_glEnableVertexAttribArray( 0 );
        funcs->p_glVertexAttribPointer( 1, 2, GL_FLOAT, GL_FALSE, sizeof(struct vertex), (void *)offsetof(struct vertex, tex) );
        funcs->p_glEnableVertexAttribArray( 1 );

        funcs->p_glDrawArrays( GL_TRIANGLE_STRIP, 0, 4 );

        funcs->p_glDeleteVertexArrays( 1, &vao );
        funcs->p_glDeleteBuffers( 1, &vbo );
    }

    if (tex) funcs->p_glDeleteTextures( 1, &tex );
    if (fbo) funcs->p_glDeleteFramebuffers( 1, &fbo );
    if (drawable->srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );

    if (index != -1)
    {
        funcs->p_glFlush();
        status = framebuffer_swapchain_queue_present( drawable, index );
        if (status) WARN( "Failed to present swapchain image, status %#x\n", status );
    }
}

static void framebuffer_surface_flush( struct opengl_drawable *drawable, UINT flags )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
    struct opengl_context *context = NtCurrentTeb()->glReserved2;

    TRACE( "%s, flags %#x\n", debugstr_opengl_drawable( drawable ), flags );

    /* check for root context changes when we need to re-create the FBO, also used for initialization */
    if (flags & GL_FLUSH_ACTIVATE && surface->root_context != context->root_context)
    {
        const struct wgl_pixel_format *desc = pixel_formats + drawable->format - 1;

        /* destroy the FBO with the previous root context if we have any */
        if (surface->root_context)
        {
            FIXME( "Switching root contexts, discarding framebuffer %p contents\n", debugstr_opengl_drawable( drawable ) );
            make_thread_context_current( surface->root_context, NULL );
            framebuffer_surface_reset( drawable );
        }

        /* create the FBO with the new root context and keep track of it */
        surface->root_context = context->root_context;
        make_thread_context_current( surface->root_context, NULL );

        create_framebuffer( &surface->base, &surface->base.read_fbo, surface->base.virtual_size );
        if (!surface->base.read_fbo) ERR( "Failed to create read framebuffer object\n" );

        if (!desc->sample_buffers) surface->base.draw_fbo = surface->base.read_fbo;
        else create_framebuffer( &surface->base, &surface->base.draw_fbo, surface->base.virtual_size );
        if (!surface->base.draw_fbo) ERR( "Failed to create draw framebuffer object\n" );

        TRACE( "Initialized framebuffer %p with root context %p attrs %s\n", debugstr_opengl_drawable( drawable ),
               surface->root_context, debugstr_opengl_context_attrs( &surface->root_context->attrs ) );
    }
    else if (flags & GL_FLUSH_UPDATED)
    {
        SIZE size = drawable->virtual_size;

        make_thread_context_current( surface->root_context, NULL );

        TRACE( "Resizing drawable %p/%u to %s\n", drawable, drawable->read_fbo, debugstr_size( &size ) );
        resize_framebuffer( drawable, drawable->read_fbo, TRUE, size );

        if (drawable->draw_fbo != drawable->read_fbo)
        {
            TRACE( "Resizing drawable %p/%u to %s\n", drawable, drawable->draw_fbo, debugstr_size( &size ) );
            resize_framebuffer( drawable, drawable->draw_fbo, FALSE, size );
        }
    }

    if (surface->target)
    {
        if (flags & GL_FLUSH_UPDATED)
        {
            surface->target->virtual_size = drawable->virtual_size;
            surface->target->monitor_size = drawable->monitor_size;
        }
        if (flags & GL_FLUSH_PRESENT) drawable->interval = 0;
        opengl_drawable_set_interval( surface->target, drawable->interval );
        opengl_drawable_flush( surface->target, flags & ~GL_FLUSH_PRESENT );

        if (flags & GL_FLUSH_PRESENT)
        {
            make_thread_context_current( surface->root_context, surface->target );
            blit_framebuffer_surface( drawable );
            if (!surface->swapchain) opengl_drawable_swap( surface->target );
        }
    }

    make_client_context_current();
}

static BOOL framebuffer_surface_swap( struct opengl_drawable *drawable )
{
    struct framebuffer_surface *surface = framebuffer_from_opengl_drawable( drawable );
    const struct opengl_funcs *funcs = &display_funcs;

    TRACE( "%s\n", debugstr_opengl_drawable( drawable ) );

    if (drawable->doublebuffer)
    {
        GLint front, back;

        make_thread_context_current( surface->root_context, NULL );

        if (drawable->draw_fbo != drawable->read_fbo)
        {
            funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, drawable->draw_fbo );
            funcs->p_glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, (GLint *)&front );
            funcs->p_glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, (GLint *)&back );
            funcs->p_glFramebufferRenderbuffer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, back );
            funcs->p_glFramebufferRenderbuffer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, front );

            if (drawable->stereo)
            {
                funcs->p_glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &front );
                funcs->p_glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &back );
                funcs->p_glFramebufferTexture( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, back, 0 );
                funcs->p_glFramebufferTexture( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, front, 0 );
            }
        }

        funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, drawable->read_fbo );
        funcs->p_glGetFramebufferAttachmentParameteriv( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &front );
        funcs->p_glGetFramebufferAttachmentParameteriv( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &back );
        funcs->p_glFramebufferTexture( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, back, 0 );
        funcs->p_glFramebufferTexture( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, front, 0 );

        if (drawable->stereo)
        {
            funcs->p_glGetFramebufferAttachmentParameteriv( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &front );
            funcs->p_glGetFramebufferAttachmentParameteriv( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &back );
            funcs->p_glFramebufferTexture( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, back, 0 );
            funcs->p_glFramebufferTexture( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, front, 0 );
        }
    }

    if (surface->target)
    {
        make_thread_context_current( surface->root_context, surface->target );
        blit_framebuffer_surface( drawable );
        if (!surface->swapchain) opengl_drawable_swap( surface->target );
    }

    make_client_context_current();

    return TRUE;
}

static const struct opengl_drawable_funcs framebuffer_surface_funcs =
{
    .size = sizeof(struct framebuffer_surface),
    .destroy = framebuffer_surface_destroy,
    .flush = framebuffer_surface_flush,
    .swap = framebuffer_surface_swap,
};

static struct opengl_drawable *framebuffer_surface_create( int format, struct client_surface *client, const SIZE *size, struct opengl_drawable *target )
{
    struct framebuffer_surface *surface;

    if (!(surface = opengl_drawable_create( &framebuffer_surface_funcs, format, client, size ))) return NULL;
    if ((surface->target = target)) opengl_drawable_add_ref( surface->target );

    opengl_drawable_map_buffer( &surface->base, GL_FRONT_LEFT, GL_COLOR_ATTACHMENT0 );
    opengl_drawable_map_buffer( &surface->base, GL_FRONT, GL_COLOR_ATTACHMENT0 ); /* only front left */
    opengl_drawable_map_buffer( &surface->base, GL_LEFT, GL_COLOR_ATTACHMENT0 ); /* only front left */
    opengl_drawable_map_buffer( &surface->base, GL_FRONT_AND_BACK, GL_COLOR_ATTACHMENT0 ); /* only front left */

    if (surface->base.doublebuffer)
    {
        opengl_drawable_map_buffer( &surface->base, GL_BACK_LEFT, GL_COLOR_ATTACHMENT1 );
        opengl_drawable_map_buffer( &surface->base, GL_BACK, GL_COLOR_ATTACHMENT1 ); /* only back left */
    }
    if (surface->base.stereo)
    {
        GLenum attachment = surface->base.doublebuffer ? GL_COLOR_ATTACHMENT2 : GL_COLOR_ATTACHMENT1;
        opengl_drawable_map_buffer( &surface->base, GL_FRONT_RIGHT, attachment );
        opengl_drawable_map_buffer( &surface->base, GL_RIGHT, attachment ); /* only front right */
        if (surface->base.doublebuffer) opengl_drawable_map_buffer( &surface->base, GL_BACK_RIGHT, GL_COLOR_ATTACHMENT3 );
    }

    return &surface->base;
}

static void win32u_set_root_context( struct opengl_context *root )
{
    struct opengl_context *current = NtCurrentTeb()->glContext;

    if (!root && current) make_client_context_current();
    else make_thread_context_current( root, NULL );
}

/* use NtGdiDdDDIEscape as a reference for third-party libraries and to avoid dead code */
static int get_d3dkmt_unix_fd( D3DKMT_HANDLE local )
{
    D3DKMT_ESCAPE escape = { .Type = D3DKMT_ESCAPE_GET_UNIX_FD_WINE, .hContext = local };
    int fd;

    escape.PrivateDriverDataSize = sizeof(fd);
    escape.pPrivateDriverData = (void *)&fd;
    return NtGdiDdDDIEscape( &escape ) ? -1 : fd;
}

#ifdef SONAME_LIBEGL

static const struct opengl_drawable_funcs egldrv_pbuffer_funcs;
static BOOLEAN libegl_extensions[GL_EXTENSION_COUNT];

static EGLConfig egl_config_for_format( const struct egl_platform *egl, int format )
{
    return egl->configs[(format - 1) % egl->config_count];
}

static void egldrv_init_egl_platform( struct egl_platform *platform )
{
    platform->type = EGL_PLATFORM_SURFACELESS_MESA;
    platform->native_display = 0;
}

static void *egldrv_get_proc_address( const char *name )
{
    return display_funcs.p_eglGetProcAddress( name );
}

/* list of flags with which each EGL config will be combined */
static const struct pixel_format_flags
{
    UINT flags;
    BOOL srgb;
} pixel_format_flags[] =
{
    { .flags = PFD_SUPPORT_GDI, .srgb = FALSE },
    { .flags = PFD_DOUBLEBUFFER, .srgb = FALSE },
    { .flags = PFD_DOUBLEBUFFER, .srgb = TRUE },
    { .flags = 0, /* offscreen */ .srgb = FALSE },
};

static UINT egldrv_init_pixel_formats( UINT *onscreen_count )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct egl_platform *egl = &display_egl;
    EGLConfig *configs;
    EGLint i, j, render, count;

    funcs->p_eglGetConfigs( egl->display, NULL, 0, &count );
    if (!(configs = malloc( count * sizeof(*configs) ))) return 0;
    if (!funcs->p_eglGetConfigs( egl->display, configs, count, &count ) || !count)
    {
        ERR( "Failed to get any configs from eglChooseConfig\n" );
        free( configs );
        return 0;
    }

    for (i = 0, j = 0; i < count; i++)
    {
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_RENDERABLE_TYPE, &render );
        if (render & EGL_OPENGL_BIT) configs[j++] = configs[i];
    }
    count = j;

    if (TRACE_ON(wgl)) for (i = 0; i < count; i++)
    {
        EGLint id, type, visual_id, native, color, r, g, b, a, d, s;
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_NATIVE_VISUAL_ID, &visual_id );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_SURFACE_TYPE, &type );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_RENDERABLE_TYPE, &render );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_CONFIG_ID, &id );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_NATIVE_RENDERABLE, &native );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_COLOR_BUFFER_TYPE, &color );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_RED_SIZE, &r );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_GREEN_SIZE, &g );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_BLUE_SIZE, &b );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_ALPHA_SIZE, &a );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_DEPTH_SIZE, &d );
        funcs->p_eglGetConfigAttrib( egl->display, configs[i], EGL_STENCIL_SIZE, &s );
        TRACE( "%u: config %d id %d type %x visual %d native %d render %x colortype %d rgba %d,%d,%d,%d depth %u stencil %d\n",
               count, i, id, type, visual_id, native, render, color, r, g, b, a, d, s );
    }

    egl->configs = configs;
    egl->config_count = count;

    *onscreen_count = (ARRAY_SIZE(pixel_format_flags) - 1) * count;
    return ARRAY_SIZE(pixel_format_flags) * count;
}

static BOOL describe_egl_config( EGLConfig config, struct wgl_pixel_format *fmt, const struct pixel_format_flags *alias )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct egl_platform *egl = &display_egl;
    EGLint value, surface_type;
    PIXELFORMATDESCRIPTOR *pfd = &fmt->pfd;

    /* If we can't get basic information, there is no point continuing */
    if (!funcs->p_eglGetConfigAttrib( egl->display, config, EGL_SURFACE_TYPE, &surface_type )) return FALSE;
    if (egl->type == EGL_PLATFORM_SURFACELESS_MESA) surface_type |= EGL_WINDOW_BIT | EGL_PBUFFER_BIT;

    memset( fmt, 0, sizeof(*fmt) );
    pfd->nSize = sizeof(*pfd);
    pfd->nVersion = 1;
    pfd->dwFlags = PFD_SUPPORT_OPENGL | PFD_SUPPORT_COMPOSITION | alias->flags;
    if (alias->flags && surface_type & EGL_WINDOW_BIT) pfd->dwFlags |= PFD_DRAW_TO_WINDOW;
    pfd->iPixelType = PFD_TYPE_RGBA;
    pfd->iLayerType = PFD_MAIN_PLANE;

#define SET_ATTRIB( field, attrib )                                                                \
    value = 0;                                                                                     \
    funcs->p_eglGetConfigAttrib( egl->display, config, attrib, &value );                           \
    pfd->field = value;
#define SET_ATTRIB_ARB( field, attrib )                                                            \
    if (!funcs->p_eglGetConfigAttrib( egl->display, config, attrib, &value )) value = -1;          \
    fmt->field = value;

    /* Although the documentation describes cColorBits as excluding alpha, real
     * drivers tend to return the full pixel size, so do the same. */
    SET_ATTRIB( cColorBits, EGL_BUFFER_SIZE );
    SET_ATTRIB( cRedBits, EGL_RED_SIZE );
    SET_ATTRIB( cGreenBits, EGL_GREEN_SIZE );
    SET_ATTRIB( cBlueBits, EGL_BLUE_SIZE );
    SET_ATTRIB( cAlphaBits, EGL_ALPHA_SIZE );
    /* Although we don't get information from EGL about the component shifts
     * or the native format, the 0xARGB order is the most common. */
    pfd->cBlueShift = 0;
    pfd->cGreenShift = pfd->cBlueBits;
    pfd->cRedShift = pfd->cGreenBits + pfd->cBlueBits;
    if (!pfd->cAlphaBits) pfd->cAlphaShift = 0;
    else pfd->cAlphaShift = pfd->cRedBits + pfd->cGreenBits + pfd->cBlueBits;

    SET_ATTRIB( cDepthBits, EGL_DEPTH_SIZE );
    SET_ATTRIB( cStencilBits, EGL_STENCIL_SIZE );

    fmt->swap_method = WGL_SWAP_UNDEFINED_ARB;

    if (funcs->p_eglGetConfigAttrib( egl->display, config, EGL_TRANSPARENT_TYPE, &value ))
    {
        switch (value)
        {
        case EGL_TRANSPARENT_RGB:
            fmt->transparent = GL_TRUE;
            break;
        case EGL_NONE:
            fmt->transparent = GL_FALSE;
            break;
        default:
            ERR( "unexpected transparency type 0x%x\n", value );
            fmt->transparent = -1;
            break;
        }
    }
    else fmt->transparent = -1;

    if (!egl->extensions[EGL_EXT_pixel_format_float]) fmt->pixel_type = WGL_TYPE_RGBA_ARB;
    else if (funcs->p_eglGetConfigAttrib( egl->display, config, EGL_COLOR_COMPONENT_TYPE_EXT, &value ))
    {
        switch (value)
        {
        case EGL_COLOR_COMPONENT_TYPE_FIXED_EXT:
            fmt->pixel_type = WGL_TYPE_RGBA_ARB;
            break;
        case EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT:
            fmt->pixel_type = WGL_TYPE_RGBA_FLOAT_ARB;
            break;
        default:
            ERR( "unexpected color component type 0x%x\n", value );
            fmt->pixel_type = -1;
            break;
        }
    }
    else fmt->pixel_type = -1;

    if (egl->force_pbuffer_formats) fmt->draw_to_pbuffer = TRUE;
    else if (surface_type & EGL_PBUFFER_BIT) fmt->draw_to_pbuffer = TRUE;
    if (fmt->draw_to_pbuffer) pfd->dwFlags |= PFD_DRAW_TO_BITMAP;

    /* Use some arbitrary but reasonable limits (4096 is also Mesa's default) */
    fmt->max_pbuffer_width = 4096;
    fmt->max_pbuffer_height = 4096;
    fmt->max_pbuffer_pixels = fmt->max_pbuffer_width * fmt->max_pbuffer_height;

    if (funcs->p_eglGetConfigAttrib( egl->display, config, EGL_TRANSPARENT_RED_VALUE, &value ))
    {
        fmt->transparent_red_value_valid = GL_TRUE;
        fmt->transparent_red_value = value;
    }
    if (funcs->p_eglGetConfigAttrib( egl->display, config, EGL_TRANSPARENT_GREEN_VALUE, &value ))
    {
        fmt->transparent_green_value_valid = GL_TRUE;
        fmt->transparent_green_value = value;
    }
    if (funcs->p_eglGetConfigAttrib( egl->display, config, EGL_TRANSPARENT_BLUE_VALUE, &value ))
    {
        fmt->transparent_blue_value_valid = GL_TRUE;
        fmt->transparent_blue_value = value;
    }
    fmt->transparent_alpha_value_valid = GL_TRUE;
    fmt->transparent_alpha_value = 0;
    fmt->transparent_index_value_valid = GL_TRUE;
    fmt->transparent_index_value = 0;

    SET_ATTRIB_ARB( sample_buffers, EGL_SAMPLE_BUFFERS );
    SET_ATTRIB_ARB( samples, EGL_SAMPLES );

    fmt->bind_to_texture_rgb = GL_TRUE;
    fmt->bind_to_texture_rgba = GL_TRUE;
    fmt->bind_to_texture_rectangle_rgb = GL_TRUE;
    fmt->bind_to_texture_rectangle_rgba = GL_TRUE;

    fmt->framebuffer_srgb_capable = alias->srgb;

    fmt->float_components = GL_FALSE;

#undef SET_ATTRIB
#undef SET_ATTRIB_ARB
    return TRUE;
}

static BOOL egldrv_describe_pixel_format( int format, struct wgl_pixel_format *desc )
{
    struct egl_platform *egl = &display_egl;
    int count = egl->config_count;

    if (--format < 0 || format >= ARRAY_SIZE(pixel_format_flags) * count) return FALSE;
    return describe_egl_config( egl->configs[format % count], desc, pixel_format_flags + format / count );
}

static void egldrv_init_extensions( struct opengl_funcs *funcs, BOOLEAN extensions[GL_EXTENSION_COUNT] )
{
}

static BOOL egldrv_surface_create( struct client_surface *client, int format, struct opengl_drawable **drawable )
{
    *drawable = framebuffer_surface_create( format, client, NULL, NULL );
    return !!*drawable;
}

static BOOL egldrv_pbuffer_create( HDC hdc, int format, SIZE size, BOOL largest, GLenum texture_format, GLenum texture_target,
                                   GLint max_level, struct opengl_drawable **drawable )
{
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;
    EGLint attribs[13], *attrib = attribs;
    struct opengl_drawable *gl;
    EGLSurface pbuffer;

    TRACE( "hdc %p, format %d, size %s, largest %u, texture_format %#x, texture_target %#x, max_level %#x, drawable %p\n",
           hdc, format, debugstr_size( &size ), largest, texture_format, texture_target, max_level, drawable );

    *attrib++ = EGL_WIDTH;
    *attrib++ = size.cx;
    *attrib++ = EGL_HEIGHT;
    *attrib++ = size.cy;
    if (largest)
    {
        *attrib++ = EGL_LARGEST_PBUFFER;
        *attrib++ = 1;
    }
    switch (texture_format)
    {
    case 0: break;
    case GL_RGB:
        *attrib++ = EGL_TEXTURE_FORMAT;
        *attrib++ = EGL_TEXTURE_RGB;
        break;
    case GL_RGBA:
        *attrib++ = EGL_TEXTURE_FORMAT;
        *attrib++ = EGL_TEXTURE_RGBA;
        break;
    default:
        FIXME( "Unsupported format %#x\n", texture_format );
        *attrib++ = EGL_TEXTURE_FORMAT;
        *attrib++ = EGL_TEXTURE_RGBA;
        break;
    }
    switch (texture_target)
    {
    case 0: break;
    case GL_TEXTURE_2D:
        *attrib++ = EGL_TEXTURE_TARGET;
        *attrib++ = EGL_TEXTURE_2D;
        break;
    default:
        FIXME( "Unsupported target %#x\n", texture_target );
        *attrib++ = EGL_TEXTURE_TARGET;
        *attrib++ = EGL_TEXTURE_2D;
        break;
    }
    if (max_level)
    {
        *attrib++ = EGL_MIPMAP_TEXTURE;
        *attrib++ = GL_TRUE;
    }
    *attrib++ = EGL_NONE;

    if (!(pbuffer = funcs->p_eglCreatePbufferSurface( egl->display, egl_config_for_format( egl, format ), attribs ))) return FALSE;
    funcs->p_eglQuerySurface( egl->display, pbuffer, EGL_WIDTH, &size.cx );
    funcs->p_eglQuerySurface( egl->display, pbuffer, EGL_HEIGHT, &size.cy );

    if (!(gl = opengl_drawable_create( &egldrv_pbuffer_funcs, format, NULL, &size )))
    {
        funcs->p_eglDestroySurface( egl->display, pbuffer );
        return FALSE;
    }
    gl->surface = pbuffer;

    *drawable = gl;
    return TRUE;
}

static struct opengl_context *egldrv_context_create( const struct opengl_context_attrs *attrs, struct opengl_context *share )
{
    EGLContext host_share = share ? share->host_context : NULL;
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;
    EGLint err, attribs[16], *attr = attribs;
    struct opengl_context *context;

    TRACE( "attrs %s, share %p\n", debugstr_opengl_context_attrs( attrs ), share );

    if (attrs->major != -1)
    {
        *attr++ = EGL_CONTEXT_MAJOR_VERSION_KHR;
        *attr++ = attrs->major;
    }
    if (attrs->minor != -1)
    {
        *attr++ = EGL_CONTEXT_MINOR_VERSION_KHR;
        *attr++ = attrs->minor;
    }
    if (attrs->flags)
    {
        *attr++ = EGL_CONTEXT_FLAGS_KHR;
        *attr++ = attrs->flags;
    }
    if (attrs->profile)
    {
        *attr++ = EGL_CONTEXT_OPENGL_PROFILE_MASK;
        *attr++ = attrs->profile;
    }
    if (attrs->no_error)
    {
        *attr++ = EGL_CONTEXT_OPENGL_NO_ERROR_KHR;
        *attr++ = EGL_TRUE;
    }
    *attr++ = EGL_NONE;

    if (!(context = calloc( 1, sizeof(*context) ))) return NULL;

    /* For now only OpenGL is supported. It's enough to set the API only for
     * context creation, since:
     * 1. the default API is EGL_OPENGL_ES_API
     * 2. the EGL specification says in section 3.7:
     *    > EGL_OPENGL_API and EGL_OPENGL_ES_API are interchangeable for all
     *    > purposes except eglCreateContext.
     */
    funcs->p_eglBindAPI( EGL_OPENGL_API );
    context->host_context = funcs->p_eglCreateContext( egl->display, EGL_NO_CONFIG_KHR, host_share, attribs );

    if ((err = funcs->p_eglGetError()) != EGL_SUCCESS || !context->host_context)
    {
        WARN( "Context creation failed (error %#x).\n", err );
        free( context );
        return NULL;
    }

    TRACE( "Created context %p\n", context );
    return context;
}

static BOOL egldrv_context_destroy( struct opengl_context *context )
{
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;

    TRACE( "context %p\n", context );
    funcs->p_eglDestroyContext( egl->display, context->host_context );
    free( context );

    return TRUE;
}

static BOOL egldrv_context_activate( struct opengl_context *context, struct opengl_drawable *draw, struct opengl_drawable *read )
{
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;

    TRACE( "context %p, draw %s, read %s\n", context, debugstr_opengl_drawable( draw ), debugstr_opengl_drawable( read ) );

    return funcs->p_eglMakeCurrent( egl->display, draw ? draw->surface : EGL_NO_SURFACE, read ? read->surface : EGL_NO_SURFACE, context->host_context );
}

static void egldrv_pbuffer_destroy( struct opengl_drawable *drawable )
{
    TRACE( "%s\n", debugstr_opengl_drawable( drawable ) );
}

static D3DKMT_HANDLE egldrv_texture_export( GLuint texture, D3DKMT_HANDLE *global )
{
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;
    struct opengl_context *context = NtCurrentTeb()->glReserved2;
    struct fd_desc desc = { .type = FD_DMA_BUF };
    D3DKMT_HANDLE local = 0;
    int fd = -1, planes = 0;
    EGLImage *image;

    TRACE( "texture %u, global %p\n", texture, global );

    if (!egl->extensions[EGL_KHR_gl_texture_2D_image] || !egl->extensions[EGL_MESA_image_dma_buf_export])
    {
        static UINT once;
        if (!once++) FIXME( "Missing EGL_KHR_gl_texture_2D_image or EGL_MESA_image_dma_buf_export extensions\n" );
        return 0;
    }

    if (!(image = funcs->p_eglCreateImage( egl->display, context->host_context, EGL_GL_TEXTURE_2D, (EGLClientBuffer)(uintptr_t)texture, NULL ))) goto failed;
    if (!funcs->p_eglExportDMABUFImageQueryMESA( egl->display, image, &desc.format, &planes, &desc.dma_buf.modifier ) || planes != 1) goto failed;
    if (!funcs->p_eglExportDMABUFImageMESA( egl->display, image, &fd, &desc.dma_buf.stride, &desc.dma_buf.offset )) goto failed;
    TRACE( "Exported texture %u as image %p fd %d stride %d offset %d fourcc %s modifier %#jx\n", texture, image, fd,
           desc.dma_buf.stride, desc.dma_buf.offset, debugstr_fourcc(desc.format), (intmax_t)desc.dma_buf.modifier );

    local = d3dkmt_create_resource( fd, desc, global );
    funcs->p_eglDestroyImage( egl->display, image );
    close( fd );

    TRACE( "Exported texture %u into d3dkmt local/global %#x/%#x\n", texture, local, *global );
    return local;

failed:
    if (planes > 1) FIXME( "Unsupported plane count %u\n", planes );
    WARN( "Failed to export texture %u\n", texture );
    if (image) funcs->p_eglDestroyImage( egl->display, image );
    close( fd );
    return 0;
}

/* use NtGdiDdDDIEscape as a reference for third-party libraries and to avoid dead code */
static struct fd_desc get_d3dkmt_fd_desc( D3DKMT_HANDLE local )
{
    D3DKMT_ESCAPE escape = { .Type = D3DKMT_ESCAPE_GET_FD_DESC_WINE, .hContext = local };
    D3DKMT_FD_DESC_WINE desc;

    escape.PrivateDriverDataSize = sizeof(desc);
    escape.pPrivateDriverData = (void *)&desc;
    NtGdiDdDDIEscape( &escape );
    return wine_server_fd_desc_from_d3dkmt( desc );
}

static BOOL egldrv_texture_import( GLuint texture, D3DKMT_HANDLE local, SIZE size )
{
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;
    struct opengl_context *context = NtCurrentTeb()->glReserved2;
    struct fd_desc desc = get_d3dkmt_fd_desc( local );
    int fd = -1;

    TRACE( "texture %u local %#x size %s\n", texture, local, debugstr_size(&size) );

    switch (desc.type)
    {
    case FD_DMA_BUF:
    {
        EGLAttrib attribs[] =
        {
            EGL_DMA_BUF_PLANE0_FD_EXT, fd,
            EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, desc.dma_buf.modifier >> 32,
            EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (UINT32)desc.dma_buf.modifier,
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, desc.dma_buf.offset,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, desc.dma_buf.stride,
            EGL_LINUX_DRM_FOURCC_EXT, desc.format,
            EGL_WIDTH, size.cx,
            EGL_HEIGHT, size.cy,
            EGL_NONE,
        };
        EGLImage *image;

        if ((fd = attribs[1] = get_d3dkmt_unix_fd( local )) == -1) break;

        if (!egl->extensions[EGL_EXT_image_dma_buf_import] || !egl->extensions[EGL_EXT_image_dma_buf_import_modifiers] ||
            !context->extensions[GL_EXT_EGL_image_storage])
        {
            static UINT once;
            if (!once++) FIXME( "Missing EGL_EXT_image_dma_buf_import, EGL_EXT_image_dma_buf_import_modifiers, or GL_EXT_EGL_image_storage extensions\n" );
            break;
        }

        if (!(image = funcs->p_eglCreateImage( egl->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attribs ))) break;
        funcs->p_glBindTexture( GL_TEXTURE_2D, texture );
        funcs->p_glEGLImageTargetTexStorageEXT( GL_TEXTURE_2D, image, NULL );

        TRACE( "Imported texture %u from image %p fd %d size %s stride %d offset %d fourcc %s modifier %#jx\n", texture, image, fd,
               debugstr_size(&size), desc.dma_buf.stride, desc.dma_buf.offset, debugstr_fourcc(desc.format), (intmax_t)desc.dma_buf.modifier );
        funcs->p_eglDestroyImage( egl->display, image );
        close( fd );

        return TRUE;
    }
    default: FIXME( "Unsupported fd type %#x\n", desc.type ); break;
    }

    WARN( "Failed to imported texture %u from fd %d\n", texture, fd );
    close( fd );
    return FALSE;
}

static const struct opengl_drawable_funcs egldrv_pbuffer_funcs =
{
    .size = sizeof(struct opengl_drawable),
    .destroy = egldrv_pbuffer_destroy,
};

static const struct opengl_driver_funcs egldrv_funcs =
{
    .p_init_egl_platform = egldrv_init_egl_platform,
    .p_get_proc_address = egldrv_get_proc_address,
    .p_init_pixel_formats = egldrv_init_pixel_formats,
    .p_describe_pixel_format = egldrv_describe_pixel_format,
    .p_init_extensions = egldrv_init_extensions,
    .p_surface_create = egldrv_surface_create,
    .p_pbuffer_create = egldrv_pbuffer_create,
    .p_context_create = egldrv_context_create,
    .p_context_destroy = egldrv_context_destroy,
    .p_context_activate = egldrv_context_activate,
    .p_texture_export = egldrv_texture_export,
    .p_texture_import = egldrv_texture_import,
};

#define USE_GL_EXT(x) [x] = #x,
static const char *extension_names[] = { ALL_EGL_EXTS ALL_GL_EXTS ALL_WGL_EXTS };
#undef USE_GL_EXT

static void dump_extensions( const BOOLEAN extensions[GL_EXTENSION_COUNT] )
{
    for (UINT i = 0; i < GL_EXTENSION_COUNT; i++) if (extensions[i]) TRACE( "- %s\n", extension_names[i] );
}

static BOOL egl_init( const struct opengl_driver_funcs **driver_funcs )
{
#define USE_GL_FUNC(func) { .name = #func, .ptr = (void *)&display_funcs.p_ ## func },
    static const struct { const char *name; void **ptr; } procs[] = { ALL_EGL_FUNCS ALL_EGL_EXT_FUNCS };
#undef USE_GL_FUNC
    struct opengl_funcs *funcs = &display_funcs;
    const char *str;

    if (!(funcs->egl_handle = dlopen( SONAME_LIBEGL, RTLD_NOW | RTLD_GLOBAL )))
    {
        ERR( "Failed to load %s: %s\n", SONAME_LIBEGL, dlerror() );
        return FALSE;
    }

#define LOAD_FUNCPTR( name )                                    \
    if (!(funcs->p_##name = dlsym( funcs->egl_handle, #name ))) \
    {                                                           \
        ERR( "Failed to find EGL function %s\n", #name );       \
        goto failed;                                            \
    }
    LOAD_FUNCPTR( eglGetProcAddress );
    LOAD_FUNCPTR( eglQueryString );
#undef LOAD_FUNCPTR

    if (!(str = funcs->p_eglQueryString( EGL_NO_DISPLAY, EGL_EXTENSIONS )))
    {
        ERR( "Failed to find client extensions\n" );
        goto failed;
    }
    parse_extensions( str, libegl_extensions, TRUE );
    TRACE( "EGL client extensions:\n" );
    dump_extensions( libegl_extensions );

#define CHECK_EXTENSION( ext )                                  \
    if (!libegl_extensions[ext])                                \
    {                                                           \
        ERR( "Failed to find required extension %s\n", #ext );  \
        goto failed;                                            \
    }
    CHECK_EXTENSION( EGL_KHR_client_get_all_proc_addresses );
    CHECK_EXTENSION( EGL_EXT_platform_base );
#undef CHECK_EXTENSION

    for (int i = 0; i < ARRAY_SIZE(procs); i++)
    {
        if (!*procs[i].ptr) *procs[i].ptr = funcs->p_eglGetProcAddress( procs[i].name );
        if (!*procs[i].ptr) WARN( "%s not found.\n", procs[i].name );
    }

    *driver_funcs = &egldrv_funcs;
    return TRUE;

failed:
    dlclose( funcs->egl_handle );
    funcs->egl_handle = NULL;
    return FALSE;
}

static BOOL init_egl_platform( struct egl_platform *egl, const struct opengl_funcs *funcs )
{
    EGLint major, minor;
    const char *str;

    if (!egl->display) egl->display = funcs->p_eglGetPlatformDisplay( egl->type, egl->native_display, NULL );
    if (!egl->display)
    {
        WARN( "Failed to open EGL display for type %#x, native display %p\n", egl->type, egl->native_display );
        return FALSE;
    }

    if (!funcs->p_eglInitialize( egl->display, &major, &minor )) return FALSE;
    TRACE( "Initialized EGL display %p, version %d.%d\n", egl->display, major, minor );

    if (!(str = funcs->p_eglQueryString( egl->display, EGL_EXTENSIONS ))) return FALSE;
    parse_extensions( str, egl->extensions, TRUE );
    TRACE( "EGL display extensions:\n" );
    dump_extensions( egl->extensions );

#define CHECK_EXTENSION( ext )                                    \
    if (!egl->extensions[ext])                                    \
    {                                                             \
        WARN( "Failed to find required extension %s\n", #ext );   \
        return FALSE;                                             \
    }
    CHECK_EXTENSION( EGL_KHR_create_context );
    CHECK_EXTENSION( EGL_KHR_create_context_no_error );
    CHECK_EXTENSION( EGL_KHR_no_config_context );
#undef CHECK_EXTENSION

    return TRUE;
}

static void init_egl_devices( struct opengl_funcs *funcs )
{
    EGLDeviceEXT *devices = NULL;
    struct egl_platform *egl;
    const char *str;
    EGLint count;

    if (!libegl_extensions[EGL_EXT_device_base] || !libegl_extensions[EGL_EXT_platform_device] ) return;

#define LOAD_FUNCPTR( func )                                                                    \
    if (!funcs->p_##func && !(funcs->p_##func = (void *)funcs->p_eglGetProcAddress( #func ))) return
    LOAD_FUNCPTR( eglQueryDevicesEXT );
    LOAD_FUNCPTR( eglQueryDeviceStringEXT );
    LOAD_FUNCPTR( eglQueryDisplayAttribEXT );
#undef LOAD_FUNCPTR

#define LOAD_FUNCPTR( func )                                                                    \
    if (!(funcs->p_##func = (void *)funcs->p_eglGetProcAddress( #func ))) WARN( #func " not found\n" );
    LOAD_FUNCPTR( eglQueryDeviceBinaryEXT );
#undef LOAD_FUNCPTR

    if (!funcs->p_eglQueryDisplayAttribEXT( display_egl.display, EGL_DEVICE_EXT, (EGLAttrib *)&display_egl.device ))
    {
        WARN( "Failed to query EGL display device (error %#x).\n", funcs->p_eglGetError() );
        return;
    }
    TRACE( "Found display platform device %p\n", display_egl.device );
    list_add_tail( &devices_egl, &display_egl.entry );

    funcs->p_eglQueryDevicesEXT( 0, NULL, &count );
    if (!count || !(devices = calloc( count, sizeof(EGLDeviceEXT *) ))) goto done;
    funcs->p_eglQueryDevicesEXT( count, devices, &count );

    for (int i = 0; i < count; i++)
    {
        BOOLEAN extensions[GL_EXTENSION_COUNT] = {0};
        EGLAttrib device_type = EGL_DEVICE_TYPE_OTHER_EXT;

        if (!(str = funcs->p_eglQueryDeviceStringEXT( devices[i], EGL_EXTENSIONS ))) continue;
        parse_extensions( str, extensions, TRUE );
        TRACE( "EGL device %#x extensions:\n", i );
        dump_extensions( extensions );

        if (extensions[EGL_EXT_device_type])
            funcs->p_eglQueryDeviceAttribEXT( devices[i], EGL_DEVICE_TYPE_EXT, &device_type );

        if (devices[i] == display_egl.device)
        {
            display_egl.device_type = device_type;

            TRACE( "EGL display device extensions:\n" );
            for (UINT i = 0; i < GL_EXTENSION_COUNT; i++)
            {
                if (display_egl.extensions[i] || !extensions[i]) continue;
                TRACE( "- %s\n", extension_names[i] );
                display_egl.extensions[i] = TRUE;
            }
            continue;
        }

        if (device_type == EGL_DEVICE_TYPE_CPU_EXT || extensions[EGL_MESA_device_software]) continue;

        if (!(egl = calloc( 1, sizeof(*egl) ))) break;

        TRACE( "Initializing EGL device %p\n", devices[i] );
        egl->type = EGL_PLATFORM_DEVICE_EXT;
        egl->native_display = devices[i];
        egl->device = devices[i];
        egl->device_type = device_type;
        egl->index = list_count( &devices_egl );
        memcpy( egl->extensions, extensions, sizeof(extensions) );

        if (!init_egl_platform( egl, funcs )) free( egl );
        else list_add_tail( &devices_egl, &egl->entry );
    }

done:
    TRACE( "Initialized %u EGL devices\n", list_count( &devices_egl ) );
    free( devices );
}

static void init_egl_platforms( struct opengl_funcs *funcs, const struct opengl_driver_funcs *driver_funcs )
{
    if (!funcs->egl_handle || !driver_funcs->p_init_egl_platform) return;

    driver_funcs->p_init_egl_platform( &display_egl );
    if (!display_egl.type) display_egl.display = funcs->p_eglGetDisplay( EGL_DEFAULT_DISPLAY );

    init_egl_platform( &display_egl, funcs );
    init_egl_devices( funcs );
}

#else /* SONAME_LIBEGL */

static BOOL egl_init( const struct opengl_driver_funcs **driver_funcs )
{
    WARN( "EGL support not compiled in!\n" );
    return FALSE;
}

static void init_egl_platforms( struct opengl_funcs *funcs, const struct opengl_driver_funcs *driver_funcs )
{
}

#endif /* SONAME_LIBEGL */

static UINT read_drm_device_prop( const char *name, const char *prop )
{
    UINT value = -1;
    char *path;
    FILE *file;

    if (asprintf( &path, "/sys/class/drm%s/device/%s", name, prop ) == -1) return value;
    if ((file = fopen( path, "r" )))
    {
        fscanf( file, "%x", &value );
        fclose( file );
    }

    free( path );
    return value;
}

static const char *opengl_vendor_to_name( UINT16 vendor, const char *default_name )
{
    switch (vendor)
    {
    case 0x8086: return "Intel";
    case 0x1002: return "ATI Technologies Inc.";
    case 0x10de: return "NVIDIA Corporation";
    default:     return default_name;
    }
}

static void init_device_info( struct egl_platform *egl, const struct opengl_funcs *funcs )
{
    static const UINT versions[] = {46, 45, 44, 43, 42, 41, 40, 33, 32, 31, 30, 21, 20, 15, 14, 13, 12, 11, 10, 0};
    EGLContext core_context = EGL_NO_CONTEXT, compat_context = EGL_NO_CONTEXT, context = EGL_NO_CONTEXT;
    int i, count, values[3] = {0};
    EGLConfig config;
    const char *str;

    TRACE( "Initializing device %u (%p)\n", egl->index, egl->device);

    egl->accelerated = (egl->device_type != EGL_DEVICE_TYPE_CPU_EXT) && !egl->extensions[EGL_MESA_device_software];

    TRACE( "  - device_type: %#x\n", egl->device_type );
    TRACE( "  - accelerated: %u\n", egl->accelerated );

    /* EGL does not provide a convenient way to get device / vendor ID, so we have to do it
     * manually through DRM. Otherwise fallback to value as for SoC devices in GLX */
    if (!egl->extensions[EGL_EXT_device_drm]) egl->vendor_id = egl->device_id = 0xffffffff;
    else if ((str = funcs->p_eglQueryDeviceStringEXT( egl->device, EGL_DRM_DEVICE_FILE_EXT )) && (str = strrchr( str, '/' )))
    {
        egl->vendor_id = read_drm_device_prop( str, "vendor" );
        egl->device_id = read_drm_device_prop( str, "device" );
    }
    TRACE( "  - device_id: %#x\n", egl->device_id );
    TRACE( "  - vendor_id: %#x\n", egl->vendor_id );

    if (egl->extensions[EGL_EXT_device_persistent_id])
    {
        funcs->p_eglQueryDeviceBinaryEXT( egl->device, EGL_DEVICE_UUID_EXT, sizeof(egl->device_uuid), &egl->device_uuid, &count );
        funcs->p_eglQueryDeviceBinaryEXT( egl->device, EGL_DRIVER_UUID_EXT, sizeof(egl->driver_uuid), &egl->driver_uuid, &count );
    }

    funcs->p_eglBindAPI( EGL_OPENGL_API );
    funcs->p_eglGetConfigs( egl->display, &config, 1, &count );
    if (!count) config = EGL_NO_CONFIG_KHR;

    if (!(context = funcs->p_eglCreateContext( egl->display, config, EGL_NO_CONTEXT, NULL )))
    {
        WARN( "Unable to create a context, ignoring device\n" );
        funcs->p_eglTerminate( egl->display );
        list_remove( &egl->entry );
        free( egl );
        return;
    }
    funcs->p_eglDestroyContext( egl->display, context );
    context = EGL_NO_CONTEXT;

    for (i = 0; i < ARRAY_SIZE(versions) && (!egl->core_version || !egl->compat_version); i++)
    {
        int context_attribs[] =
        {
           EGL_CONTEXT_MAJOR_VERSION, versions[i] / 10,
           EGL_CONTEXT_MINOR_VERSION, versions[i] % 10,
           EGL_CONTEXT_OPENGL_PROFILE_MASK, 0,
           EGL_NONE,
        };

        if (!egl->compat_version && versions[i] >= 30)
        {
            context_attribs[5] = EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT;
            compat_context = funcs->p_eglCreateContext( egl->display, config, EGL_NO_CONTEXT, context_attribs );
            if (compat_context) egl->compat_version = versions[i];
            if (!context) context = compat_context;
        }
        if (!egl->core_version)
        {
            context_attribs[5] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
            core_context = funcs->p_eglCreateContext( egl->display, config, EGL_NO_CONTEXT, context_attribs );
            if (core_context) egl->core_version = versions[i];
            if (!context) context = core_context;
        }
    }
    TRACE( "  - core_version: %u\n", egl->core_version );
    TRACE( "  - compat_version: %u\n", egl->compat_version );

    if (context)
    {
        BOOLEAN extensions[GL_EXTENSION_COUNT] = {0};
        char *renderer, *vendor;

        funcs->p_eglMakeCurrent( egl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, context );

        renderer = strdup( (const char *)funcs->p_glGetString( GL_RENDERER ) );
        egl->device_name = gpu_device_name( egl->vendor_id, egl->device_id, renderer );
        if (egl->device_name != renderer) free( renderer );

        vendor = strdup( (const char *)funcs->p_glGetString( GL_VENDOR ) );
        egl->vendor_name = opengl_vendor_to_name( egl->vendor_id, vendor );
        if (egl->vendor_name != vendor) free( vendor );

        TRACE( "  - device_name: %s\n", debugstr_a( egl->device_name ) );
        TRACE( "  - vendor_name: %s\n", debugstr_a( egl->vendor_name ) );

        if ((str = (const char *)funcs->p_glGetString( GL_VERSION )) && (str = strrchr( str, ' ' )) &&
            (count = sscanf( str, "%u.%u.%u", &values[0], &values[1], &values[2] )) >= 2)
            memcpy( egl->version, values, sizeof(egl->version) );
        TRACE( "  - version: %u.%u.%u\n", egl->version[0], egl->version[1], egl->version[2] );

        parse_current_extensions( (context == core_context ? egl->core_version : egl->compat_version) / 10, extensions );

        if (extensions[GL_NVX_gpu_memory_info])
        {
            funcs->p_glGetIntegerv( GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX, values );
            egl->video_memory = values[0] / 1024;
        }
        TRACE( "  - video_memory: %u MiB\n", egl->video_memory );

        if (!egl->extensions[EGL_EXT_device_persistent_id] && (extensions[GL_EXT_memory_object] || extensions[GL_EXT_semaphore]))
        {
            funcs->p_glGetUnsignedBytevEXT( GL_DRIVER_UUID_EXT, (GLubyte *)&egl->driver_uuid );
            funcs->p_glGetUnsignedBytei_vEXT( GL_DEVICE_UUID_EXT, 0, (GLubyte *)&egl->device_uuid );
        }

        funcs->p_eglMakeCurrent( egl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    }

    TRACE( "  - device_uuid: %s\n", debugstr_guid(&egl->device_uuid) );
    TRACE( "  - driver_uuid: %s\n", debugstr_guid(&egl->driver_uuid) );

    if (compat_context) funcs->p_eglDestroyContext( egl->display, compat_context );
    if (core_context) funcs->p_eglDestroyContext( egl->display, core_context );

    if (egl != &display_egl) funcs->p_eglTerminate( egl->display );
}

static const struct
{
    BYTE color_bits;
    BYTE red_bits, red_shift;
    BYTE green_bits, green_shift;
    BYTE blue_bits, blue_shift;
    BYTE alpha_bits, alpha_shift;
    BYTE accum_bits;
    BYTE depth_bits;
    BYTE stencil_bits;
} nulldrv_pixel_formats[] =
{
    { 32,  8, 16, 8, 8,  8, 0,  8, 24,  16, 32, 8 },
    { 32,  8, 16, 8, 8,  8, 0,  8, 24,  16, 16, 8 },
    { 32,  8, 0,  8, 8,  8, 16, 8, 24,  16, 32, 8 },
    { 32,  8, 0,  8, 8,  8, 16, 8, 24,  16, 16, 8 },
    { 32,  8, 8,  8, 16, 8, 24, 8, 0,   16, 32, 8 },
    { 32,  8, 8,  8, 16, 8, 24, 8, 0,   16, 16, 8 },
    { 24,  8, 0,  8, 8,  8, 16, 0, 0,   16, 32, 8 },
    { 24,  8, 0,  8, 8,  8, 16, 0, 0,   16, 16, 8 },
    { 24,  8, 16, 8, 8,  8, 0,  0, 0,   16, 32, 8 },
    { 24,  8, 16, 8, 8,  8, 0,  0, 0,   16, 16, 8 },
    { 16,  5, 0,  6, 5,  5, 11, 0, 0,   16, 32, 8 },
    { 16,  5, 0,  6, 5,  5, 11, 0, 0,   16, 16, 8 },
};

static void *nulldrv_get_proc_address( const char *name )
{
    return NULL;
}

static UINT nulldrv_init_pixel_formats( UINT *onscreen_count )
{
    *onscreen_count = ARRAY_SIZE(nulldrv_pixel_formats);
    return ARRAY_SIZE(nulldrv_pixel_formats);
}

static BOOL nulldrv_describe_pixel_format( int format, struct wgl_pixel_format *descr )
{
    if (format <= 0 || format > ARRAY_SIZE(nulldrv_pixel_formats)) return FALSE;

    memset( descr, 0, sizeof(*descr) );
    descr->pfd.nSize            = sizeof(*descr);
    descr->pfd.nVersion         = 1;
    descr->pfd.dwFlags          = PFD_SUPPORT_GDI | PFD_SUPPORT_OPENGL | PFD_DRAW_TO_BITMAP | PFD_GENERIC_FORMAT;
    descr->pfd.iPixelType       = PFD_TYPE_RGBA;
    descr->pfd.cColorBits       = nulldrv_pixel_formats[format - 1].color_bits;
    descr->pfd.cRedBits         = nulldrv_pixel_formats[format - 1].red_bits;
    descr->pfd.cRedShift        = nulldrv_pixel_formats[format - 1].red_shift;
    descr->pfd.cGreenBits       = nulldrv_pixel_formats[format - 1].green_bits;
    descr->pfd.cGreenShift      = nulldrv_pixel_formats[format - 1].green_shift;
    descr->pfd.cBlueBits        = nulldrv_pixel_formats[format - 1].blue_bits;
    descr->pfd.cBlueShift       = nulldrv_pixel_formats[format - 1].blue_shift;
    descr->pfd.cAlphaBits       = nulldrv_pixel_formats[format - 1].alpha_bits;
    descr->pfd.cAlphaShift      = nulldrv_pixel_formats[format - 1].alpha_shift;
    descr->pfd.cAccumBits       = nulldrv_pixel_formats[format - 1].accum_bits;
    descr->pfd.cAccumRedBits    = nulldrv_pixel_formats[format - 1].accum_bits / 4;
    descr->pfd.cAccumGreenBits  = nulldrv_pixel_formats[format - 1].accum_bits / 4;
    descr->pfd.cAccumBlueBits   = nulldrv_pixel_formats[format - 1].accum_bits / 4;
    descr->pfd.cAccumAlphaBits  = nulldrv_pixel_formats[format - 1].accum_bits / 4;
    descr->pfd.cDepthBits       = nulldrv_pixel_formats[format - 1].depth_bits;
    descr->pfd.cStencilBits     = nulldrv_pixel_formats[format - 1].stencil_bits;
    descr->pfd.cAuxBuffers      = 0;
    descr->pfd.iLayerType       = PFD_MAIN_PLANE;

    return TRUE;
}

static void nulldrv_init_extensions( struct opengl_funcs *funcs, BOOLEAN extensions[GL_EXTENSION_COUNT] )
{
}

static BOOL nulldrv_surface_create( struct client_surface *client, int format, struct opengl_drawable **drawable )
{
    return TRUE;
}

static BOOL nulldrv_pbuffer_create( HDC hdc, int format, SIZE size, BOOL largest, GLenum texture_format, GLenum texture_target,
                                    GLint max_level, struct opengl_drawable **drawable )
{
    return FALSE;
}

static struct opengl_context *nulldrv_context_create( const struct opengl_context_attrs *attrs, struct opengl_context *share )
{
    return NULL;
}

static BOOL nulldrv_context_destroy( struct opengl_context *private )
{
    return FALSE;
}

static BOOL nulldrv_context_activate( struct opengl_context *context, struct opengl_drawable *draw_base, struct opengl_drawable *read_base )
{
    return FALSE;
}

static D3DKMT_HANDLE nulldrv_texture_export( GLuint texture, D3DKMT_HANDLE *global )
{
    return 0;
}

static BOOL nulldrv_texture_import( GLuint texture, D3DKMT_HANDLE local, SIZE size )
{
    return FALSE;
}

static const struct opengl_driver_funcs nulldrv_funcs =
{
    .p_get_proc_address = nulldrv_get_proc_address,
    .p_init_pixel_formats = nulldrv_init_pixel_formats,
    .p_describe_pixel_format = nulldrv_describe_pixel_format,
    .p_init_extensions = nulldrv_init_extensions,
    .p_surface_create = nulldrv_surface_create,
    .p_pbuffer_create = nulldrv_pbuffer_create,
    .p_context_create = nulldrv_context_create,
    .p_context_destroy = nulldrv_context_destroy,
    .p_context_activate = nulldrv_context_activate,
    .p_texture_export = nulldrv_texture_export,
    .p_texture_import = nulldrv_texture_import,
};

static int win32u_wglGetPixelFormat( HDC hdc )
{
    BOOL is_display = is_dc_display( hdc );
    int format;
    HWND hwnd;

    if ((hwnd = NtUserWindowFromDC( hdc )) && is_current_process_window( hwnd ))
        format = get_window_pixel_format( hwnd );
    else if ((format = get_dc_pixel_format( hdc )) < 0)
    {
        WARN( "Invalid DC handle %p\n", hdc );
        RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return -1;
    }

    /* Offscreen formats can't be used with traditional WGL calls. As has been
     * verified on Windows GetPixelFormat doesn't fail but returns 1.
     */
    if (is_display && format > onscreen_count) format = 1;

    TRACE( "%p/%p -> %d\n", hdc, hwnd, format );
    return format > 0 ? format : 0;
}

void set_window_opengl_drawable( HWND hwnd, struct opengl_drawable *new_drawable, BOOL current )
{
    struct opengl_drawable *old_drawable = NULL;
    WND *win;

    if (hwnd && (win = get_win_ptr( hwnd )) && win != WND_DESKTOP && win != WND_OTHER_PROCESS)
    {
        struct opengl_drawable **ptr = current ? &win->current_drawable : &win->unused_drawable;
        old_drawable = *ptr;
        if ((*ptr = new_drawable)) opengl_drawable_add_ref( new_drawable );
        release_win_ptr( win );
    }

    if (old_drawable) opengl_drawable_release( old_drawable );
}

static struct opengl_drawable *get_window_current_drawable( HWND hwnd )
{
    struct opengl_drawable *drawable = NULL;
    WND *win;

    if ((win = get_win_ptr( hwnd )) && win != WND_DESKTOP && win != WND_OTHER_PROCESS)
    {
        if ((drawable = win->current_drawable)) opengl_drawable_add_ref( drawable );
        release_win_ptr( win );
    }

    TRACE( "hwnd %p, drawable %s\n", hwnd, debugstr_opengl_drawable( drawable ) );
    return drawable;
}

static struct opengl_drawable *get_window_unused_drawable( HWND hwnd, int format, BOOL raw )
{
    struct opengl_drawable *drawable = NULL;
    WND *win;

    if ((win = get_win_ptr( hwnd )) && win != WND_DESKTOP && win != WND_OTHER_PROCESS)
    {
        drawable = win->unused_drawable;
        win->unused_drawable = NULL;
        release_win_ptr( win );
    }

    if (drawable && drawable->format != format)
    {
        opengl_drawable_release( drawable );
        drawable = NULL;
    }

    /* No compatible window drawable found, try creating a new one. This is not what native
     * is doing, it allows multiple contexts to be current on separate threads on the same
     * window, each drawing to the same back/front buffers. We cannot do that because host
     * OpenGL usually doesn't allow multiple contexts to use the same surface at the same time.
     */
    if (!drawable)
    {
        struct client_surface *client;

        if (!(client = get_unused_client_surface( hwnd, format, raw || emulate_modeset )))
            WARN( "Failed to create a surface for window %p, format %d\n", hwnd, format );
        else
        {
            if (!(driver_funcs->p_surface_create( client, format, &drawable )))
                WARN( "Failed to create a drawable for window %p, format %d\n", hwnd, format );
            else if (!raw && emulate_modeset && drawable->funcs != &framebuffer_surface_funcs)
            {
                struct opengl_drawable *framebuffer = framebuffer_surface_create( format, client, NULL, drawable );
                opengl_drawable_release( drawable );
                drawable = framebuffer;
                ERR( "Using experimental framebuffer OpenGL surface\n" );
            }

            use_window_client_surface( client, !!drawable );
            client_surface_release( client );
        }
    }

    TRACE( "hwnd %p, drawable %s\n", hwnd, debugstr_opengl_drawable( drawable ) );
    return drawable;
}

static void set_dc_opengl_drawable( HDC hdc, struct opengl_drawable *new_drawable )
{
    struct opengl_drawable *old_drawable = NULL;
    DC *dc;

    TRACE( "hdc %p, new_drawable %s\n", hdc, debugstr_opengl_drawable( new_drawable ) );

    if ((dc = get_dc_ptr( hdc )))
    {
        old_drawable = dc->opengl_drawable;
        if ((dc->opengl_drawable = new_drawable))
        {
            new_drawable->owner_hdc = hdc;
            opengl_drawable_add_ref( new_drawable );
        }
        if (old_drawable) old_drawable->owner_hdc = 0;
        release_dc_ptr( dc );
    }

    if (old_drawable) opengl_drawable_release( old_drawable );
}

static struct opengl_drawable *get_dc_opengl_drawable( HDC hdc )
{
    void *drawable = NULL;
    DC *dc;

    if ((dc = get_dc_ptr( hdc )))
    {
        if ((drawable = dc->opengl_drawable)) opengl_drawable_add_ref( drawable );
        release_dc_ptr( dc );
    }

    TRACE( "hdc %p, drawable %s\n", hdc, debugstr_opengl_drawable( drawable ) );
    return drawable;
}

static void pbuffer_destroy( struct pbuffer *pbuffer )
{
    opengl_drawable_release( pbuffer->drawable );
    NtGdiDeleteObjectApp( pbuffer->hdc );
    free( pbuffer );
}

static struct pbuffer *pbuffer_create( int format, SIZE size, const int *attribs )
{
    struct pbuffer *pbuffer;
    BOOL largest = FALSE;
    UINT max_level = 0;

    if (!(pbuffer = calloc( 1, sizeof(*pbuffer) )) || !(pbuffer->hdc = NtGdiOpenDCW( NULL, NULL, NULL, 0, TRUE, NULL, NULL, NULL )))
    {
        RtlSetLastWin32Error( ERROR_NO_SYSTEM_RESOURCES );
        free( pbuffer );
        return 0;
    }
    NtGdiSetPixelFormat( pbuffer->hdc, format );
    pbuffer->mipmap_level = -1;

    for (; attribs && attribs[0]; attribs += 2)
    {
        switch (attribs[0])
        {
        case WGL_PBUFFER_LARGEST_ARB:
            TRACE( "WGL_PBUFFER_LARGEST_ARB %#x\n", attribs[1] );
            largest = !!attribs[1];
            break;

        case WGL_TEXTURE_FORMAT_ARB:
            TRACE( "WGL_TEXTURE_FORMAT_ARB %#x\n", attribs[1] );
            switch (attribs[1])
            {
            case WGL_NO_TEXTURE_ARB:
                pbuffer->texture_format = 0;
                break;
            case WGL_TEXTURE_RGB_ARB:
                pbuffer->texture_format = GL_RGB;
                break;
            case WGL_TEXTURE_RGBA_ARB:
                pbuffer->texture_format = GL_RGBA;
                break;
            /* WGL_FLOAT_COMPONENTS_NV */
            case WGL_TEXTURE_FLOAT_R_NV:
                pbuffer->texture_format = GL_FLOAT_R_NV;
                break;
            case WGL_TEXTURE_FLOAT_RG_NV:
                pbuffer->texture_format = GL_FLOAT_RG_NV;
                break;
            case WGL_TEXTURE_FLOAT_RGB_NV:
                pbuffer->texture_format = GL_FLOAT_RGB_NV;
                break;
            case WGL_TEXTURE_FLOAT_RGBA_NV:
                pbuffer->texture_format = GL_FLOAT_RGBA_NV;
                break;
            default:
                FIXME( "Unknown texture format: %x\n", attribs[1] );
                goto failed;
            }
            break;

        case WGL_TEXTURE_TARGET_ARB:
            TRACE( "WGL_TEXTURE_TARGET_ARB %#x\n", attribs[1] );
            switch (attribs[1])
            {
            case WGL_NO_TEXTURE_ARB:
                pbuffer->texture_target = 0;
                break;
            case WGL_TEXTURE_CUBE_MAP_ARB:
                if (size.cx != size.cy) goto failed;
                pbuffer->texture_target = GL_TEXTURE_CUBE_MAP;
                break;
            case WGL_TEXTURE_1D_ARB:
                if (size.cy != 1) goto failed;
                pbuffer->texture_target = GL_TEXTURE_1D;
                break;
            case WGL_TEXTURE_2D_ARB:
                pbuffer->texture_target = GL_TEXTURE_2D;
                break;
            case WGL_TEXTURE_RECTANGLE_NV:
                pbuffer->texture_target = GL_TEXTURE_RECTANGLE_NV;
                break;
            default:
                FIXME( "Unknown texture target: %x\n", attribs[1] );
                goto failed;
            }
            break;

        case WGL_MIPMAP_TEXTURE_ARB:
            TRACE( "WGL_MIPMAP_TEXTURE_ARB %#x\n", attribs[1] );
            if (attribs[1])
            {
                pbuffer->mipmap_level = max_level = 0;
                for (UINT n = min( size.cx, size.cy ) / 2; n; n /= 2) max_level++;
            }
            break;

        default:
            WARN( "attribute %#x %#x not handled\n", attribs[0], attribs[1] );
            break;
        }
    }

    if (!driver_funcs->p_pbuffer_create( pbuffer->hdc, format, size, largest, pbuffer->texture_format,
                                         pbuffer->texture_target, max_level, &pbuffer->drawable ))
        pbuffer->drawable = framebuffer_surface_create( format, NULL, &size, NULL );

    if (pbuffer->drawable)
    {
        set_dc_opengl_drawable( pbuffer->hdc, pbuffer->drawable );
        return pbuffer;
    }

failed:
    RtlSetLastWin32Error( ERROR_INVALID_DATA );
    NtGdiDeleteObjectApp( pbuffer->hdc );
    free( pbuffer );
    return NULL;
}

static GLenum drawable_buffer_from_buffer( struct opengl_drawable *drawable, GLenum buffer )
{
    if (buffer == GL_NONE) return GL_NONE;
    if (buffer < GL_FRONT_LEFT || buffer > GL_AUX3) return GL_NONE;
    return drawable->buffer_map[buffer - GL_FRONT_LEFT];
}

static BOOL flush_memory_dc( struct opengl_context *context, HDC hdc, BOOL write, void (*flush)(void) )
{
    const struct opengl_funcs *funcs = &display_funcs;
    BOOL ret = TRUE;
    BITMAPOBJ *bmp;
    DC *dc;

    if (!(dc = get_dc_ptr( hdc ))) return FALSE;
    if (get_gdi_object_type( hdc ) != NTGDI_OBJ_MEMDC) ret = FALSE;
    else if (context && (bmp = GDI_GetObjPtr( dc->hBitmap, NTGDI_OBJ_BITMAP )))
    {
        char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
        BITMAPINFO *info = (BITMAPINFO *)buffer;
        struct bitblt_coords src = {0};
        struct gdi_image_bits bits;

        if (flush) flush();

        if (!get_image_from_bitmap( bmp, info, &bits, &src ))
        {
            int width = info->bmiHeader.biWidth, height = info->bmiHeader.biSizeImage / 4 / width;
            struct opengl_drawable *drawable = dc->opengl_drawable;

            make_thread_context_current( context->root_context, drawable );
            opengl_drawable_flush( drawable, GL_FLUSH_ACTIVATE );

            if (write && drawable->draw_fbo)
            {
                GLint prev, front;

                funcs->p_glGetIntegerv( GL_TEXTURE_BINDING_2D, &prev );
                funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, drawable->draw_fbo );
                funcs->p_glGetFramebufferAttachmentParameteriv( GL_DRAW_FRAMEBUFFER, drawable_buffer_from_buffer( drawable, GL_FRONT_LEFT ),
                                                                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &front );
                funcs->p_glBindTexture( GL_TEXTURE_2D, front );
                funcs->p_glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, bits.ptr );
                funcs->p_glBindTexture( GL_TEXTURE_2D, prev );
            }
            else if (write)
            {
                funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, drawable->draw_fbo );
                funcs->p_glDrawBuffer( drawable_buffer_from_buffer( drawable, GL_FRONT_LEFT ) );
                funcs->p_glDrawPixels( width, height, GL_BGRA, GL_UNSIGNED_BYTE, bits.ptr );
            }
            else
            {
                funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, drawable->read_fbo );
                funcs->p_glReadBuffer( drawable_buffer_from_buffer( drawable, GL_FRONT_LEFT ) );
                funcs->p_glReadPixels( 0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, bits.ptr );
            }

            make_client_context_current();
        }
        GDI_ReleaseObj( dc->hBitmap );
    }
    release_dc_ptr( dc );

    return ret;
}

static BOOL create_memory_pbuffer( struct opengl_context *context, HDC hdc, void (*flush)(void) )
{
    dib_info dib = {.rect = {0, 0, 1, 1}};
    BOOL ret = TRUE;
    BITMAPOBJ *bmp;
    int format = 0;
    DC *dc;

    if (!(dc = get_dc_ptr( hdc ))) return FALSE;
    else if (dc->opengl_drawable) ret = FALSE;
    else if (get_gdi_object_type( hdc ) != NTGDI_OBJ_MEMDC) ret = FALSE;
    else if ((bmp = GDI_GetObjPtr( dc->hBitmap, NTGDI_OBJ_BITMAP )))
    {
        if (!(format = dc->pixel_format)) ret = FALSE;
        init_dib_info_from_bitmapobj( &dib, bmp );
        GDI_ReleaseObj( dc->hBitmap );
    }
    release_dc_ptr( dc );

    if (ret)
    {
        SIZE size = { .cx = dib.rect.right - dib.rect.left, .cy = dib.rect.bottom - dib.rect.top };
        struct pbuffer *pbuffer;

        if (!(pbuffer = pbuffer_create( format, size, NULL )))
            WARN( "Failed to create pbuffer for memory DC %p\n", hdc );
        else
        {
            TRACE( "Created pbuffer %p for memory DC %p\n", pbuffer, hdc );
            set_dc_opengl_drawable( hdc, pbuffer->drawable );
            flush_memory_dc( context, hdc, TRUE, flush );
            pbuffer_destroy( pbuffer );
        }
    }

    return ret;
}

static BOOL win32u_wglSetPixelFormat( HDC hdc, int new_format, const PIXELFORMATDESCRIPTOR *pfd )
{
    const struct opengl_funcs *funcs = &display_funcs;
    UINT total, onscreen;
    HWND hwnd;

    funcs->p_get_pixel_formats( NULL, 0, &total, &onscreen );
    if (new_format <= 0 || new_format > total) return FALSE;

    if ((hwnd = NtUserWindowFromDC( hdc )) && is_current_process_window( hwnd ))
    {
        struct opengl_drawable *drawable;
        int old_format;

        if (new_format > onscreen)
        {
            WARN( "Invalid format %d for %p/%p\n", new_format, hdc, hwnd );
            return FALSE;
        }

        TRACE( "%p/%p format %d\n", hdc, hwnd, new_format );

        if ((old_format = get_window_pixel_format( hwnd ))) return old_format == new_format;

        if (!(drawable = get_window_unused_drawable( hwnd, new_format, FALSE ))) return FALSE;
        set_window_opengl_drawable( hwnd, drawable, TRUE );
        set_window_opengl_drawable( hwnd, drawable, FALSE );
        opengl_drawable_release( drawable );

        return set_window_pixel_format( hwnd, new_format, FALSE );
    }

    TRACE( "%p/%p format %d\n", hdc, hwnd, new_format );
    return NtGdiSetPixelFormat( hdc, new_format );
}

BOOL set_dc_pixel_format_internal( HDC hdc, int format, struct list *drawables )
{
    DC *dc;

    if (!(dc = get_dc_ptr( hdc ))) return FALSE;
    dc->pixel_format = format;
    if (dc->opengl_drawable) list_add_tail( drawables, &dc->opengl_drawable->entry );
    dc->opengl_drawable = NULL;
    release_dc_ptr( dc );

    return TRUE;
}

void release_opengl_drawables( struct list *drawables )
{
    struct opengl_drawable *drawable, *next;

    LIST_FOR_EACH_ENTRY_SAFE( drawable, next, drawables, struct opengl_drawable, entry )
    {
        list_remove( &drawable->entry );
        opengl_drawable_release( drawable );
    }
}

static BOOL win32u_wglSetPixelFormatWINE( HDC hdc, int format )
{
    struct list *ptr, drawables = LIST_INIT( drawables );
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_drawable *drawable;
    UINT total, onscreen;
    HWND hwnd;

    if (!(hwnd = NtUserWindowFromDC( hdc )) || !is_cache_dc( hdc )) return FALSE;
    if (format && is_current_process_window( hwnd ) && get_window_pixel_format( hwnd ) == format) return TRUE;

    TRACE( "%p/%p format %d\n", hdc, hwnd, format );

    funcs->p_get_pixel_formats( NULL, 0, &total, &onscreen );
    if (format < 0 || format > total) return FALSE;
    if (format > onscreen) return FALSE;

    if (!set_dc_pixel_format_internal( hdc, format, &drawables )) return FALSE;
    if (!(ptr = list_head( &drawables ))) drawable = NULL;
    else drawable = LIST_ENTRY( ptr, struct opengl_drawable, entry );

    if (drawable && drawable->format != format)
    {
        opengl_drawable_release( drawable );
        drawable = NULL;
    }
    if (format && (drawable || (drawable = get_window_unused_drawable( hwnd, format, FALSE ))))
    {
        set_window_opengl_drawable( hwnd, drawable, TRUE );
        set_dc_opengl_drawable( hdc, drawable );
        opengl_drawable_release( drawable );

        set_window_pixel_format( hwnd, format, TRUE );
    }

    return TRUE;
}

static PROC win32u_wglGetProcAddress( const char *name )
{
    PROC ret;
    if (!strncmp( name, "wgl", 3 )) return NULL;
    ret = driver_funcs->p_get_proc_address( name );
    TRACE( "%s -> %p\n", debugstr_a(name), ret );
    return ret;
}

static void win32u_get_pixel_formats( struct wgl_pixel_format *formats, UINT max_formats,
                                      UINT *num_formats, UINT *num_onscreen_formats )
{
    memcpy( formats, pixel_formats, min( max_formats, formats_count ) * sizeof(*pixel_formats) );
    *num_formats = formats_count;
    *num_onscreen_formats = onscreen_count;
}

/* return an updated drawable, recreating one if the window drawables have been invalidated (mostly wineandroid) */
static struct opengl_drawable *get_updated_drawable( HDC hdc, int format, struct opengl_drawable *drawable )
{
    HWND hwnd = NULL;

    /* return the memory DCs drawables directly */
    if (hdc && !(hwnd = NtUserWindowFromDC( hdc ))) return get_dc_opengl_drawable( hdc );
    if (!hdc && drawable) hwnd = drawable->hwnd;
    if (!hwnd) return NULL;

    /* if the drawable we were using is for the same window, keep using it */
    if (drawable && get_client_surface_window( drawable->client ) == hwnd)
    {
        opengl_drawable_add_ref( drawable );
        return drawable;
    }

    /* retrieve D3D internal drawables from the DCs if they have any */
    if (!hdc && drawable) hdc = drawable->owner_hdc;
    if (hdc && (drawable = get_dc_opengl_drawable( hdc ))) return drawable;

    /* get an updated drawable with the desired format */
    return get_window_unused_drawable( hwnd, format, FALSE );
}

static BOOL context_sync_drawables( struct opengl_context *context, HDC draw_hdc, HDC read_hdc )
{
    struct opengl_drawable *new_draw, *new_read, *old_draw = NULL, *old_read = NULL;
    struct opengl_context *previous = NtCurrentTeb()->glReserved2;
    BOOL ret;

    if (!(new_draw = get_updated_drawable( draw_hdc, context->attrs.format, context->draw ))) return FALSE;
    if (!draw_hdc && context->draw == context->read) opengl_drawable_add_ref( (new_read = new_draw) );
    else if (draw_hdc && draw_hdc == read_hdc) opengl_drawable_add_ref( (new_read = new_draw) );
    else new_read = get_updated_drawable( read_hdc, context->attrs.format, context->read );

    TRACE( "context %p, new_draw %s, new_read %s\n", context, debugstr_opengl_drawable( new_draw ), debugstr_opengl_drawable( new_read ) );

    if (!new_draw || !new_read)
    {
        WARN( "One of the drawable has been lost, ignoring\n" );
        return FALSE;
    }

    if ((ret = previous == context && new_draw == context->draw && new_read == context->read)) goto done;

    if (previous) context_exchange_drawables( previous, &old_draw, &old_read ); /* take ownership of the previous context drawables */
    if ((ret = driver_funcs->p_context_activate( context, get_target( new_draw, context ), get_target( new_read, context ) )))
    {
        NtCurrentTeb()->glReserved2 = NtCurrentTeb()->glContext = context;
        /* set the new context drawables before doing anything else, something might expect to find them there */
        context_exchange_drawables( context, &new_draw, &new_read );
        get_opengl_thread_data()->client_current = TRUE;

        if (old_draw && old_draw != context->draw && old_draw != context->read)
            set_window_opengl_drawable( old_draw->hwnd, old_draw, FALSE );
        if (old_read && old_read != context->draw && old_read != context->read)
            set_window_opengl_drawable( old_read->hwnd, old_read, FALSE );

        opengl_drawable_resize( context->read );
        opengl_drawable_flush( context->read, GL_FLUSH_ACTIVATE );
        opengl_drawable_resize( context->draw );
        opengl_drawable_flush( context->draw, GL_FLUSH_ACTIVATE );
    }
    else if (previous)
    {
        context_exchange_drawables( previous, &old_draw, &old_read ); /* give back ownership of the previous drawables */
        assert( !old_draw && !old_read );
    }

    if (old_draw) opengl_drawable_release( old_draw );
    if (old_read) opengl_drawable_release( old_read );

done:
    if (new_draw) opengl_drawable_release( new_draw );
    if (new_read) opengl_drawable_release( new_read );

    /* update the current window drawable to the last used draw surface */
    if (ret) set_window_opengl_drawable( context->draw->hwnd, context->draw, TRUE );
    return ret;
}

static BOOL win32u_make_current( HDC draw_hdc, HDC read_hdc, struct opengl_context *context )
{
    struct opengl_context *prev_context = NtCurrentTeb()->glContext;
    int format;

    TRACE( "draw_hdc %p, read_hdc %p, context %p\n", draw_hdc, read_hdc, context );

    if (!context)
    {
        struct opengl_drawable *draw = NULL, *read = NULL;

        if (!make_thread_context_current( NULL, NULL )) return FALSE;
        if (!(context = prev_context)) return TRUE;
        NtCurrentTeb()->glContext = NULL;

        context_exchange_drawables( context, &draw, &read );
        set_window_opengl_drawable( draw->hwnd, draw, FALSE );
        opengl_drawable_release( draw );
        set_window_opengl_drawable( read->hwnd, read, FALSE );
        opengl_drawable_release( read );

        return TRUE;
    }

    if ((format = get_dc_pixel_format( draw_hdc )) <= 0 &&
        (format = get_window_pixel_format( NtUserWindowFromDC( draw_hdc ) )) <= 0)
    {
        WARN( "Invalid draw_hdc %p format %u\n", draw_hdc, format );
        if (!format) RtlSetLastWin32Error( ERROR_INVALID_PIXEL_FORMAT );
        else RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return FALSE;
    }

    create_memory_pbuffer( context, draw_hdc, NULL );
    if (!context_sync_drawables( context, draw_hdc, read_hdc )) return FALSE;
    NtCurrentTeb()->glContext = context;

    if (!context->initialized) opengl_context_init( context );
    return TRUE;
}

static void opengl_client_pbuffer_init( HPBUFFERARB client_pbuffer, struct pbuffer *pbuffer, const struct opengl_funcs *funcs )
{
    struct opengl_client_pbuffer *client = opengl_client_pbuffer_from_client( client_pbuffer );
    client->unix_handle = (UINT_PTR)pbuffer;
    client->unix_funcs = (UINT_PTR)funcs;
}

static BOOL win32u_pbuffer_create( HDC hdc, int format, SIZE size, const int *attribs,
                                   HPBUFFERARB client_pbuffer )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct pbuffer *pbuffer;
    UINT total, onscreen;

    TRACE( "(%p, %d, %s, %p)\n", hdc, format, debugstr_size( &size ), attribs );

    funcs->p_get_pixel_formats( NULL, 0, &total, &onscreen );
    if (format <= 0 || format > total)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PIXEL_FORMAT );
        return FALSE;
    }
    if (size.cx <= 0 || size.cy <= 0)
    {
        RtlSetLastWin32Error( ERROR_INVALID_DATA );
        return FALSE;
    }

    if (!(pbuffer = pbuffer_create( format, size, attribs ))) return FALSE;
    opengl_client_pbuffer_init( client_pbuffer, pbuffer, funcs );
    return TRUE;
}

static BOOL win32u_wglDestroyPbufferARB( HPBUFFERARB client_pbuffer )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );
    TRACE( "pbuffer %p\n", pbuffer );
    pbuffer_destroy( pbuffer );
    return GL_TRUE;
}

static HDC win32u_wglGetPbufferDCARB( HPBUFFERARB client_pbuffer )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );
    TRACE( "pbuffer %p\n", pbuffer );
    return pbuffer->hdc;
}

static int win32u_wglReleasePbufferDCARB( HPBUFFERARB client_pbuffer, HDC hdc )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );

    TRACE( "pbuffer %p, hdc %p\n", pbuffer, hdc );

    if (hdc != pbuffer->hdc)
    {
        RtlSetLastWin32Error( ERROR_DC_NOT_FOUND );
        return FALSE;
    }

    return TRUE;
}

static BOOL win32u_wglQueryPbufferARB( HPBUFFERARB client_pbuffer, int attrib, int *value )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );

    TRACE( "pbuffer %p, attrib %#x, value %p\n", pbuffer, attrib, value );

    switch (attrib)
    {
    case WGL_PBUFFER_WIDTH_ARB:
        *value = pbuffer->drawable->virtual_size.cx;
        break;
    case WGL_PBUFFER_HEIGHT_ARB:
        *value = pbuffer->drawable->virtual_size.cy;
        break;
    case WGL_PBUFFER_LOST_ARB:
        *value = GL_FALSE;
        break;

    case WGL_TEXTURE_FORMAT_ARB:
        switch (pbuffer->texture_format)
        {
        case 0: *value = WGL_NO_TEXTURE_ARB; break;
        case GL_RGB: *value = WGL_TEXTURE_RGB_ARB; break;
        case GL_RGBA: *value = WGL_TEXTURE_RGBA_ARB; break;
        /* WGL_FLOAT_COMPONENTS_NV */
        case GL_FLOAT_R_NV: *value = WGL_TEXTURE_FLOAT_R_NV; break;
        case GL_FLOAT_RG_NV: *value = WGL_TEXTURE_FLOAT_RG_NV; break;
        case GL_FLOAT_RGB_NV: *value = WGL_TEXTURE_FLOAT_RGB_NV; break;
        case GL_FLOAT_RGBA_NV: *value = WGL_TEXTURE_FLOAT_RGBA_NV; break;
        default: ERR( "Unknown texture format: %x\n", pbuffer->texture_format );
        }
        break;

    case WGL_TEXTURE_TARGET_ARB:
        switch (pbuffer->texture_target)
        {
        case 0: *value = WGL_NO_TEXTURE_ARB; break;
        case GL_TEXTURE_1D: *value = WGL_TEXTURE_1D_ARB; break;
        case GL_TEXTURE_2D: *value = WGL_TEXTURE_2D_ARB; break;
        case GL_TEXTURE_CUBE_MAP: *value = WGL_TEXTURE_CUBE_MAP_ARB; break;
        case GL_TEXTURE_RECTANGLE_NV: *value = WGL_TEXTURE_RECTANGLE_NV; break;
        }
        break;

    case WGL_MIPMAP_TEXTURE_ARB:
        *value = pbuffer->mipmap_level >= 0;
        break;
    case WGL_MIPMAP_LEVEL_ARB:
        *value = max( pbuffer->mipmap_level, 0 );
        break;
    case WGL_CUBE_MAP_FACE_ARB:
        switch (pbuffer->cube_face)
        {
        case GL_TEXTURE_CUBE_MAP_POSITIVE_X:
        default:
            *value = WGL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB;
            break;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_X:
            *value = WGL_TEXTURE_CUBE_MAP_NEGATIVE_X_ARB;
            break;
        case GL_TEXTURE_CUBE_MAP_POSITIVE_Y:
            *value = WGL_TEXTURE_CUBE_MAP_POSITIVE_Y_ARB;
            break;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_Y:
            *value = WGL_TEXTURE_CUBE_MAP_NEGATIVE_Y_ARB;
            break;
        case GL_TEXTURE_CUBE_MAP_POSITIVE_Z:
            *value = WGL_TEXTURE_CUBE_MAP_POSITIVE_Z_ARB;
            break;
        case GL_TEXTURE_CUBE_MAP_NEGATIVE_Z:
            *value = WGL_TEXTURE_CUBE_MAP_NEGATIVE_Z_ARB;
            break;
        }
        break;

    default:
        FIXME( "unexpected attribute %x\n", attrib );
        break;
    }

    return GL_TRUE;
}

static GLenum binding_from_target( GLenum target )
{
    switch (target)
    {
    case GL_TEXTURE_CUBE_MAP: return GL_TEXTURE_BINDING_CUBE_MAP;
    case GL_TEXTURE_1D: return GL_TEXTURE_BINDING_1D;
    case GL_TEXTURE_2D: return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_RECTANGLE_NV: return GL_TEXTURE_BINDING_RECTANGLE_NV;
    }
    FIXME( "Unsupported target %#x\n", target );
    return 0;
}

static BOOL win32u_wglBindTexImageARB( HPBUFFERARB client_pbuffer, int buffer )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );
    int prev_texture = 0, format = win32u_wglGetPixelFormat( pbuffer->hdc );
    struct opengl_context *current = NtCurrentTeb()->glContext;
    SIZE size = pbuffer->drawable->virtual_size;
    struct wgl_pixel_format desc;
    GLenum source;

    TRACE( "pbuffer %p, buffer %d\n", pbuffer, buffer );

    if (!pbuffer->texture_format)
    {
        RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return GL_FALSE;
    }

    if (!driver_funcs->p_describe_pixel_format( format, &desc ))
    {
        RtlSetLastWin32Error( ERROR_INVALID_PIXEL_FORMAT );
        return FALSE;
    }

    switch (buffer)
    {
    case WGL_FRONT_LEFT_ARB:  source = GL_FRONT_LEFT; break;
    case WGL_FRONT_RIGHT_ARB: source = GL_FRONT_RIGHT; break;
    case WGL_BACK_LEFT_ARB:   source = GL_BACK_LEFT; break;
    case WGL_BACK_RIGHT_ARB:  source = GL_BACK_RIGHT; break;

    case WGL_AUX0_ARB: source = GL_AUX0; break;
    case WGL_AUX1_ARB: source = GL_AUX1; break;
    case WGL_AUX2_ARB: source = GL_AUX2; break;
    case WGL_AUX3_ARB: source = GL_AUX3; break;

    case WGL_AUX4_ARB:
    case WGL_AUX5_ARB:
    case WGL_AUX6_ARB:
    case WGL_AUX7_ARB:
    case WGL_AUX8_ARB:
    case WGL_AUX9_ARB:
        FIXME( "Unsupported source buffer %#x\n", buffer );
        RtlSetLastWin32Error( ERROR_INVALID_DATA );
        return GL_FALSE;

    default:
        WARN( "Unknown source buffer %#x\n", buffer );
        RtlSetLastWin32Error( ERROR_INVALID_DATA );
        return GL_FALSE;
    }

    funcs->p_glGetIntegerv( binding_from_target( pbuffer->texture_target ), &prev_texture );

    make_thread_context_current( current->root_context, pbuffer->drawable );
    opengl_drawable_flush( pbuffer->drawable, GL_FLUSH_ACTIVATE );

    /* Make sure that the prev_texture is set as the current texture state isn't shared
     * between contexts. After that copy the pbuffer texture data. */
    funcs->p_glBindTexture( pbuffer->texture_target, prev_texture );
    funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, pbuffer->drawable->read_fbo );
    funcs->p_glReadBuffer( drawable_buffer_from_buffer( pbuffer->drawable, source ) );
    funcs->p_glCopyTexImage2D( pbuffer->texture_target, 0, pbuffer->texture_format, 0, 0, size.cx, size.cy, 0 );

    make_client_context_current();
    return GL_TRUE;
}

static BOOL win32u_wglReleaseTexImageARB( HPBUFFERARB client_pbuffer, int buffer )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );

    TRACE( "pbuffer %p, buffer %d\n", pbuffer, buffer );

    if (!pbuffer->texture_format)
    {
        RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return GL_FALSE;
    }

    return TRUE;
}

static BOOL win32u_wglSetPbufferAttribARB( HPBUFFERARB client_pbuffer, const int *attribs )
{
    struct pbuffer *pbuffer = pbuffer_from_client_pbuffer( client_pbuffer );

    TRACE( "pbuffer %p, attribs %p\n", pbuffer, attribs );

    if (!pbuffer->texture_format)
    {
        RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return GL_FALSE;
    }

    for (; attribs && attribs[0]; attribs += 2)
    {
        switch (attribs[0])
        {
        case WGL_MIPMAP_LEVEL_ARB:
            TRACE( "WGL_MIPMAP_LEVEL_ARB %#x\n", attribs[1] );
            pbuffer->mipmap_level = attribs[1];
            break;

        case WGL_CUBE_MAP_FACE_ARB:
            TRACE( "WGL_CUBE_MAP_FACE_ARB %#x\n", attribs[1] );
            switch (attribs[1])
            {
            case WGL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_POSITIVE_X;
                break;
            case WGL_TEXTURE_CUBE_MAP_NEGATIVE_X_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_NEGATIVE_X;
                break;
            case WGL_TEXTURE_CUBE_MAP_POSITIVE_Y_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_POSITIVE_Y;
                break;
            case WGL_TEXTURE_CUBE_MAP_NEGATIVE_Y_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_NEGATIVE_Y;
                break;
            case WGL_TEXTURE_CUBE_MAP_POSITIVE_Z_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_POSITIVE_Z;
                break;
            case WGL_TEXTURE_CUBE_MAP_NEGATIVE_Z_ARB:
                pbuffer->cube_face = GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
                break;
            default:
                FIXME( "Unknown texture face: %x\n", attribs[1] );
                RtlSetLastWin32Error( ERROR_INVALID_DATA );
                return GL_FALSE;
            }
            break;

        default:
            FIXME( "Invalid attribute 0x%x\n", attribs[0] );
            RtlSetLastWin32Error( ERROR_INVALID_DATA );
            return GL_FALSE;
        }
    }

    return TRUE;
}

static int get_window_swap_interval( HWND hwnd )
{
    int interval;
    WND *win;

    if (!hwnd || !(win = get_win_ptr( hwnd )) || win == WND_DESKTOP || win == WND_OTHER_PROCESS) return 0;
    interval = win->swap_interval;
    release_win_ptr( win );

    return interval;
}

static struct opengl_context *win32u_context_create( HDC hdc, struct opengl_context *share, const int *attribs )
{
    struct opengl_context_attrs attrs = { .major = -1, .minor = -1 };
    struct opengl_context *context, *root;

    TRACE( "hdc %p, attribs %p\n", hdc, attribs );

    if ((attrs.format = get_dc_pixel_format( hdc )) <= 0 &&
        (attrs.format = get_window_pixel_format( NtUserWindowFromDC( hdc ) )) <= 0)
    {
        if (!attrs.format) RtlSetLastWin32Error( ERROR_INVALID_PIXEL_FORMAT );
        else RtlSetLastWin32Error( ERROR_INVALID_HANDLE );
        return NULL;
    }

    for (const int *attrib = attribs; attrib && *attrib; attrib += 2)
    {
        TRACE( "- %#x %#x\n", attribs[0], attribs[1] );
        switch (attrib[0])
        {
        case WGL_CONTEXT_MAJOR_VERSION_ARB:     attrs.major    = attrib[1]; break;
        case WGL_CONTEXT_MINOR_VERSION_ARB:     attrs.minor    = attrib[1]; break;
        case WGL_CONTEXT_FLAGS_ARB:             attrs.flags    = attrib[1]; break;
        case WGL_CONTEXT_PROFILE_MASK_ARB:      attrs.profile  = attrib[1]; break;
        case WGL_CONTEXT_OPENGL_NO_ERROR_ARB:   attrs.no_error = attrib[1]; break;
        default:
            FIXME( "Unhandled attributes: %#x %#x\n", attribs[0], attribs[1] );
            break;
        }
    }

    if (attrs.profile & WGL_CONTEXT_ES2_PROFILE_BIT_EXT)
    {
        FIXME( "OpenGL ES contexts are not supported\n" );
        RtlSetLastWin32Error( ERROR_INVALID_PROFILE_ARB );
        return FALSE;
    }
    if (attrs.profile & ~(WGL_CONTEXT_CORE_PROFILE_BIT_ARB | WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB))
    {
        WARN( "Invalid WGL_CONTEXT_PROFILE_MASK_ARB %#x\n", attrs.profile );
        RtlSetLastWin32Error( ERROR_INVALID_PROFILE_ARB );
        return FALSE;
    }
    if (attrs.flags & ~(WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB | WGL_CONTEXT_DEBUG_BIT_ARB))
    {
        FIXME( "Unknown WGL_CONTEXT_FLAGS_ARB %#x\n", attrs.flags & ~(WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB | WGL_CONTEXT_DEBUG_BIT_ARB) );
        attrs.flags &= (WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB | WGL_CONTEXT_DEBUG_BIT_ARB);
    }

    if ((attrs.major >= 0 && attrs.major < 3) || (attrs.major == 3 && attrs.minor <= 1 && !(attrs.flags & WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB)))
    {
        WARN( "Ignoring legacy OpenGL version %d.%d\n", attrs.major, attrs.minor == -1 ? 0 : attrs.minor );
        attrs.profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;
        attrs.major = attrs.minor = -1;
        attrs.flags &= ~WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB;
    }
    else if ((attrs.major > 3 || attrs.minor >= 2) && !attrs.profile)
    {
        WARN( "Using default core profile for context version %d.%d\n", attrs.major, attrs.minor );
        attrs.profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
    }
    else if (!attrs.profile)
    {
        attrs.profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;
    }

    if (!(root = get_root_context( attrs )) || (share && share->root_context != root))
    {
        ERR( "Failed to share attrs %s with context %p attrs %s\n", debugstr_opengl_context_attrs( &attrs ),
             share, share ? debugstr_opengl_context_attrs( &share->attrs ) : "(none)" );
        RtlSetLastWin32Error( ERROR_INCOMPATIBLE_DEVICE_CONTEXTS_ARB );
        return FALSE;
    }
    if (!(context = driver_funcs->p_context_create( &attrs, root )))
    {
        WARN( "Failed to create driver context for context %p\n", context );
        return NULL;
    }
    context->root_context = root;
    context->attrs = attrs;

    TRACE( "created context %p with attrs %s\n", context, debugstr_opengl_context_attrs( &attrs ) );
    return context;
}

static BOOL win32u_context_destroy( struct opengl_context *context )
{
    TRACE( "context %p\n", context );
    return driver_funcs->p_context_destroy( context );
}

static BOOL flush_memory_pbuffer( void (*flush)(void) )
{
    HDC draw_hdc = NtCurrentTeb()->glReserved1[0], read_hdc = NtCurrentTeb()->glReserved1[1];
    struct opengl_context *context = NtCurrentTeb()->glContext;

    TRACE( "context %p, draw_hdc %p, read_hdc %p, flush %p\n", context, draw_hdc, read_hdc, flush );

    create_memory_pbuffer( context, draw_hdc, flush );
    if (context) context_sync_drawables( context, draw_hdc, read_hdc );
    return flush_memory_dc( context, draw_hdc, FALSE, flush );
}

static BOOL win32u_context_flush( struct opengl_context *context, void (*flush)(void), UINT flags )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_drawable *draw = context->draw;
    int interval;

    if (!draw->client) return flush_memory_pbuffer( flush );
    interval = get_window_swap_interval( draw->hwnd );
    if (flags & GL_FLUSH_FORCE_SWAP) interval = 0;

    TRACE( "context %p, hwnd %p, interval %d, flush %p, flags %#x\n", context, draw->hwnd, interval, flush, flags );

    context_sync_drawables( context, 0, 0 );
    if (!(draw = context->draw)) return FALSE; /* should never happen */

    if (flush) flush();
    if (flush == funcs->p_glFinish) flags |= GL_FLUSH_FINISHED;
    opengl_drawable_set_interval( draw, interval );
    opengl_drawable_resize( draw );
    opengl_drawable_flush( draw, flags );
    if (flags & GL_FLUSH_FORCE_SWAP) opengl_drawable_swap( draw );

    return TRUE;
}

static BOOL win32u_wglSwapBuffers( HDC hdc )
{
    struct opengl_context *context = NtCurrentTeb()->glContext;
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_drawable *draw;
    int interval;
    HWND hwnd;
    BOOL ret;

    if (!(hwnd = NtUserWindowFromDC( hdc ))) return flush_memory_pbuffer( funcs->p_glFlush );

    interval = get_window_swap_interval( hwnd );

    TRACE( "context %p, hwnd %p, hdc %p, interval %d\n", context, hwnd, hdc, interval );

    if (context) context_sync_drawables( context, 0, 0 );

    if (context) opengl_drawable_add_ref( (draw = context->draw) );
    else if (!(draw = get_window_current_drawable( hwnd ))) return FALSE;

    opengl_drawable_set_interval( draw, interval );
    opengl_drawable_resize( draw );
    opengl_drawable_flush( draw, 0 );
    ret = opengl_drawable_swap( draw );
    opengl_drawable_release( draw );

    return ret;
}

static BOOL win32u_wglSwapIntervalEXT( int interval )
{
    HDC hdc = NtCurrentTeb()->glReserved1[0];
    HWND hwnd;
    WND *win;

    if (!(hwnd = NtUserWindowFromDC( hdc )) || !(win = get_win_ptr( hwnd )))
    {
        RtlSetLastWin32Error( ERROR_DC_NOT_FOUND );
        return FALSE;
    }
    if (win == WND_DESKTOP || win == WND_OTHER_PROCESS)
    {
        WARN( "setting swap interval on win %p not supported\n", hwnd );
        return TRUE;
    }

    TRACE( "setting window %p swap interval %d\n", hwnd, interval );
    win->swap_interval = interval;
    release_win_ptr( win );
    return TRUE;
}

static int win32u_wglGetSwapIntervalEXT(void)
{
    HDC hdc = NtCurrentTeb()->glReserved1[0];
    int interval;
    HWND hwnd;
    WND *win;

    if (!(hwnd = NtUserWindowFromDC( hdc )) || !(win = get_win_ptr( hwnd )))
    {
        RtlSetLastWin32Error( ERROR_DC_NOT_FOUND );
        return 0;
    }
    if (win == WND_DESKTOP || win == WND_OTHER_PROCESS)
    {
        WARN( "setting swap interval on win %p not supported\n", hwnd );
        return TRUE;
    }
    interval = win->swap_interval;
    release_win_ptr( win );

    return interval;
}

static void set_gl_error( GLenum error )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_client_context *client;
    struct opengl_context *ctx;

    if (!(ctx = NtCurrentTeb()->glContext)) return;
    if (!(client = opengl_client_context_from_client( ctx->client_context ))) return;
    if (!client->last_error && !(client->last_error = funcs->p_glGetError())) client->last_error = error;
}

static struct egl_platform *egl_platform_from_index( GLint index )
{
    struct egl_platform *egl;

    LIST_FOR_EACH_ENTRY( egl, &devices_egl, struct egl_platform, entry )
        if (egl->index == index) return egl;

    WARN( "Cannot find renderer at index %d\n", index );
    return NULL;
}

static BOOL win32u_query_renderer( UINT attribute, void *value )
{
    struct egl_platform *egl = &display_egl;
    LUID luid;
    UINT mask;

    TRACE( "attribute %#x, value %p\n", attribute, value );

    switch (attribute)
    {
    case GL_DEVICE_LUID_EXT:
        return get_gpu_info_from_uuid( &egl->device_uuid, (LUID *)value, &mask, NULL );
    case GL_DEVICE_NODE_MASK_EXT:
        return get_gpu_info_from_uuid( &egl->device_uuid, &luid, value, NULL );
    default:
        FIXME( "Unsupported attribute %#x\n", attribute );
        set_gl_error( GL_INVALID_ENUM );
        return FALSE;
    }
}

static BOOL query_renderer_integer( struct egl_platform *egl, GLenum attribute, GLuint *value )
{
    switch (attribute)
    {
    case WGL_RENDERER_ACCELERATED_WINE: *value = egl->accelerated; return TRUE;
    case WGL_RENDERER_DEVICE_ID_WINE: *value = egl->device_id; return TRUE;
    case WGL_RENDERER_VENDOR_ID_WINE: *value = egl->vendor_id; return TRUE;
    case WGL_RENDERER_UNIFIED_MEMORY_ARCHITECTURE_WINE: *value = (egl->device_type == EGL_DEVICE_TYPE_INTEGRATED_GPU_EXT); return TRUE;
    case WGL_RENDERER_VERSION_WINE: memcpy( value, egl->version, sizeof(egl->version) ); return TRUE;
    case WGL_RENDERER_OPENGL_COMPATIBILITY_PROFILE_VERSION_WINE:
        value[0] = egl->compat_version / 10;
        value[1] = egl->compat_version % 10;
        return TRUE;
    case WGL_RENDERER_OPENGL_CORE_PROFILE_VERSION_WINE:
        value[0] = egl->core_version / 10;
        value[1] = egl->core_version % 10;
        return TRUE;
    case WGL_RENDERER_PREFERRED_PROFILE_WINE:
        *value = egl->core_version ? WGL_CONTEXT_CORE_PROFILE_BIT_ARB : WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;
        return TRUE;
    case WGL_RENDERER_VIDEO_MEMORY_WINE: *value = egl->video_memory; return TRUE;
    default:
        FIXME( "Unsupported attribute %#x\n", attribute );
        set_gl_error( GL_INVALID_ENUM );
        return FALSE;
    }
}

static BOOL win32u_wglQueryRendererIntegerWINE( HDC hdc, GLint renderer, GLenum attribute, GLuint *value )
{
    struct egl_platform *egl;

    TRACE( "hdc %p, renderer %u, attribute %#x, value %p\n", hdc, renderer, attribute, value );

    if (!(egl = egl_platform_from_index( renderer )))
    {
        set_gl_error( GL_INVALID_INDEX );
        return FALSE;
    }
    return query_renderer_integer( egl, attribute, value );
}

static const char *query_renderer_string( struct egl_platform *egl, GLenum attribute )
{
    switch (attribute)
    {
    case WGL_RENDERER_DEVICE_ID_WINE: return egl->device_name;
    case WGL_RENDERER_VENDOR_ID_WINE: return egl->vendor_name;
    default:
        FIXME( "Unsupported attribute %#x\n", attribute );
        set_gl_error( GL_INVALID_ENUM );
        return NULL;
    }
}

static const char *win32u_wglQueryRendererStringWINE( HDC hdc, GLint renderer, GLenum attribute )
{
    struct egl_platform *egl;

    TRACE( "hdc %p, renderer %u, attribute %#x\n", hdc, renderer, attribute );

    if (!(egl = egl_platform_from_index( renderer )))
    {
        set_gl_error( GL_INVALID_INDEX );
        return NULL;
    }
    return query_renderer_string( egl, attribute );
}

static BOOL win32u_wglQueryCurrentRendererIntegerWINE( GLenum attribute, GLuint *value )
{
    struct list *ptr;

    TRACE( "attribute %#x, value %p\n", attribute, value );

    if (!(ptr = list_head( &devices_egl )))
    {
        set_gl_error( GL_INVALID_OPERATION );
        return FALSE;
    }
    return query_renderer_integer( LIST_ENTRY( ptr, struct egl_platform, entry ), attribute, value );
}

static const char *win32u_wglQueryCurrentRendererStringWINE( GLenum attribute )
{
    struct list *ptr;

    TRACE( "attribute %#x\n", attribute );

    if (!(ptr = list_head( &devices_egl )))
    {
        set_gl_error( GL_INVALID_OPERATION );
        return NULL;
    }
    return query_renderer_string( LIST_ENTRY( ptr, struct egl_platform, entry ), attribute );
}

static GLenum import_memory( GLuint memory, GLuint64 size, GLenum type, void *handle )
{
    const struct opengl_funcs *funcs = &display_funcs;
    D3DKMT_HANDLE local, mutex, sync;
    struct fd_desc desc;
    GLenum err;

    switch (type)
    {
    case GL_HANDLE_TYPE_OPAQUE_WIN32_EXT:
        local = d3dkmt_open_resource( 0, handle, &desc, &mutex, &sync );
        break;
    case GL_HANDLE_TYPE_OPAQUE_WIN32_KMT_EXT:
        local = d3dkmt_open_resource( PtrToUlong( handle ), &desc, NULL, &mutex, &sync );
        break;
    default:
        return GL_INVALID_ENUM;
    }
    if (mutex) d3dkmt_destroy_mutex( mutex );
    if (sync) d3dkmt_destroy_sync( sync );

    switch (desc.type)
    {
    case FD_OPAQUE:
    {
        int fd = get_d3dkmt_unix_fd( local );
        d3dkmt_destroy_resource( local );
        if (fd < 0) return GL_INVALID_VALUE;

        set_gl_error( funcs->p_glGetError() ); /* save the error in the wrapper so we can check for success */
        funcs->p_glImportMemoryFdEXT( memory, size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd );
        if ((err = funcs->p_glGetError())) close( fd );
        return err;
    }
    default:
        FIXME( "Unsupported memory fd type %#x\n", desc.type );
        return GL_INVALID_VALUE;
    }
}

static void win32u_glImportMemoryWin32HandleEXT( GLuint memory, GLuint64 size, GLenum type, void *handle )
{
    TRACE( "memory %u size %s type %#x handle %p\n", memory, wine_dbgstr_longlong( size ), type, handle );

    if (handle) set_gl_error( import_memory( memory, size, type, handle ) );
    else set_gl_error( GL_INVALID_VALUE );
}

static void win32u_glImportMemoryWin32NameEXT( GLuint memory, GLuint64 size, GLenum type, const void *name )
{
    HANDLE handle;

    TRACE( "memory %u size %s type %#x name %s\n", memory, wine_dbgstr_longlong( size ), type, debugstr_w( name ) );

    if (type != GL_HANDLE_TYPE_OPAQUE_WIN32_EXT) set_gl_error( GL_INVALID_ENUM );
    else if (!(handle = open_shared_resource_from_name( name ))) set_gl_error( GL_INVALID_VALUE );
    else
    {
        set_gl_error( import_memory( memory, size, type, handle ) );
        NtClose( handle );
    }
}

static GLenum import_semaphore( GLuint semaphore, GLenum type, void *handle )
{
    const struct opengl_funcs *funcs = &display_funcs;
    D3DKMT_HANDLE local;
    struct fd_desc desc;
    GLenum err;

    switch (type)
    {
    case GL_HANDLE_TYPE_OPAQUE_WIN32_EXT:
        local = d3dkmt_open_sync( 0, handle, &desc );
        break;
    case GL_HANDLE_TYPE_OPAQUE_WIN32_KMT_EXT:
        local = d3dkmt_open_sync( PtrToUlong( handle ), NULL, &desc );
        break;
    default:
        return GL_INVALID_ENUM;
    }

    switch (desc.type)
    {
    case FD_OPAQUE:
    {
        int fd = get_d3dkmt_unix_fd( local );
        d3dkmt_destroy_sync( local );
        if (fd < 0) return GL_INVALID_VALUE;

        set_gl_error( funcs->p_glGetError() ); /* save the error in the wrapper so we can check for success */
        funcs->p_glImportSemaphoreFdEXT( semaphore, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd );
        if ((err = funcs->p_glGetError())) close( fd );
        return err;
    }
    default:
        FIXME( "Unsupported semaphore fd type %#x\n", desc.type );
        return GL_INVALID_VALUE;
    }
}

void win32u_glImportSemaphoreWin32HandleEXT( GLuint semaphore, GLenum type, void *handle )
{
    TRACE( "semaphore %u type %#x handle %p\n", semaphore, type, handle );

    if (handle) set_gl_error( import_semaphore( semaphore, type, handle ) );
    else set_gl_error( GL_INVALID_VALUE );
}

void win32u_glImportSemaphoreWin32NameEXT( GLuint semaphore, GLenum type, const void *name )
{
    HANDLE handle;

    TRACE( "semaphore %u type %#x name %s\n", semaphore, type, debugstr_w( name ) );

    if (type != GL_HANDLE_TYPE_OPAQUE_WIN32_EXT) set_gl_error( GL_INVALID_ENUM );
    else if (!(handle = open_shared_semaphore_from_name( name ))) set_gl_error( GL_INVALID_VALUE );
    else
    {
        set_gl_error( import_semaphore( semaphore, type, handle ) );
        NtClose( handle );
    }
}

static void display_funcs_init(void)
{
#define USE_GL_FUNC(func) { .name = #func, .ptr = (void *)&display_funcs.p_ ## func },
    static const struct { const char *name; void **ptr; } procs[] = { ALL_GL_FUNCS ALL_GL_EXT_FUNCS };
#undef USE_GL_FUNC
    struct egl_platform *egl, *next;
    struct opengl_context *root;
    UINT status;

    init_enabled_extensions();

    if (!use_egl) WARN( "EGL is disabled, skipping initialization\n" );
    else if (egl_init( &driver_funcs )) TRACE( "Initialized EGL library\n" );

    if ((status = user_driver->pOpenGLInit( WINE_OPENGL_DRIVER_VERSION, &display_funcs, &driver_funcs )))
        WARN( "Failed to initialize the driver OpenGL functions, status %#x\n", status );
    init_egl_platforms( &display_funcs, driver_funcs );

    formats_count = driver_funcs->p_init_pixel_formats( &onscreen_count );
    if (!(pixel_formats = malloc( formats_count * sizeof(*pixel_formats) ))) ERR( "Failed to allocate memory for pixel formats\n" );
    else for (int i = 0; i < formats_count; i++) driver_funcs->p_describe_pixel_format( i + 1, pixel_formats + i );

    for (int i = 0; i < ARRAY_SIZE(procs); i++)
    {
        *procs[i].ptr = driver_funcs->p_get_proc_address( procs[i].name );
        if (!*procs[i].ptr) WARN( "%s not found.\n", procs[i].name );
    }

    display_funcs.p_set_root_context = win32u_set_root_context;

    display_funcs.p_wglGetProcAddress = win32u_wglGetProcAddress;
    display_funcs.p_get_pixel_formats = win32u_get_pixel_formats;

    display_funcs.p_wglGetPixelFormat = win32u_wglGetPixelFormat;
    display_funcs.p_wglSetPixelFormat = win32u_wglSetPixelFormat;

    display_funcs.p_wglSwapBuffers = win32u_wglSwapBuffers;
    display_funcs.p_context_flush = win32u_context_flush;
    display_funcs.p_context_create = win32u_context_create;
    display_funcs.p_context_destroy = win32u_context_destroy;

    root = get_root_context( core_attrs );
    make_internal_context_current( root, NULL );
    driver_funcs->p_init_extensions( &display_funcs, root->extensions );
    make_client_context_current();

    root->extensions[WGL_ARB_multisample] = 1;
    root->extensions[WGL_ARB_pixel_format] = 1;

    if (display_egl.extensions[EGL_EXT_pixel_format_float] || root->extensions[GL_ARB_color_buffer_float])
    {
        root->extensions[WGL_ARB_pixel_format_float] = 1;
        root->extensions[WGL_ATI_pixel_format_float] = 1;
    }

    if (root->extensions[GL_ARB_framebuffer_sRGB]) root->extensions[WGL_ARB_framebuffer_sRGB] = 1;
    if (root->extensions[GL_EXT_framebuffer_sRGB]) root->extensions[WGL_EXT_framebuffer_sRGB] = 1;
    if (root->extensions[GL_EXT_packed_float]) root->extensions[WGL_EXT_pixel_format_packed_float] = 1;
    if (root->extensions[GL_ARB_texture_rectangle] || root->extensions[GL_EXT_texture_rectangle])
    {
        if (root->extensions[GL_APPLE_pixel_buffer]) root->extensions[WGL_NV_render_texture_rectangle] = 1;
    }

    root->extensions[WGL_ARB_extensions_string] = 1;
    root->extensions[WGL_EXT_extensions_string] = 1;

    /* In WineD3D we need the ability to set the pixel format more than once (e.g. after a device reset).
     * The default wglSetPixelFormat doesn't allow this, so add our own which allows it.
     */
    root->extensions[WGL_WINE_pixel_format_passthrough] = 1;
    display_funcs.p_wglSetPixelFormatWINE = win32u_wglSetPixelFormatWINE;

    root->extensions[WGL_ARB_create_context] = 1;
    root->extensions[WGL_ARB_create_context_no_error] = 1;
    root->extensions[WGL_ARB_create_context_profile] = 1;

    root->extensions[WGL_ARB_make_current_read] = 1;
    display_funcs.p_make_current = win32u_make_current;

    root->extensions[WGL_ARB_pbuffer] = 1;
    display_funcs.p_pbuffer_create         = win32u_pbuffer_create;
    display_funcs.p_wglDestroyPbufferARB   = win32u_wglDestroyPbufferARB;
    display_funcs.p_wglGetPbufferDCARB     = win32u_wglGetPbufferDCARB;
    display_funcs.p_wglReleasePbufferDCARB = win32u_wglReleasePbufferDCARB;
    display_funcs.p_wglQueryPbufferARB     = win32u_wglQueryPbufferARB;

    root->extensions[WGL_ARB_render_texture] = 1;
    display_funcs.p_wglBindTexImageARB     = win32u_wglBindTexImageARB;
    display_funcs.p_wglReleaseTexImageARB  = win32u_wglReleaseTexImageARB;
    display_funcs.p_wglSetPbufferAttribARB = win32u_wglSetPbufferAttribARB;

    root->extensions[WGL_EXT_swap_control] = 1;
    root->extensions[WGL_EXT_swap_control_tear] = 1;
    display_funcs.p_wglSwapIntervalEXT = win32u_wglSwapIntervalEXT;
    display_funcs.p_wglGetSwapIntervalEXT = win32u_wglGetSwapIntervalEXT;

    if (display_funcs.p_glImportMemoryFdEXT)
    {
        display_funcs.p_glImportMemoryWin32HandleEXT = win32u_glImportMemoryWin32HandleEXT;
        display_funcs.p_glImportMemoryWin32NameEXT = win32u_glImportMemoryWin32NameEXT;
    }
    if (display_funcs.p_glImportSemaphoreFdEXT)
    {
        display_funcs.p_glImportSemaphoreWin32HandleEXT = win32u_glImportSemaphoreWin32HandleEXT;
        display_funcs.p_glImportSemaphoreWin32NameEXT = win32u_glImportSemaphoreWin32NameEXT;
    }

    if (!list_empty( &devices_egl ))
    {
        root->extensions[WGL_WINE_query_renderer] = 1;
        display_funcs.p_query_renderer = win32u_query_renderer;
        display_funcs.p_wglQueryCurrentRendererIntegerWINE = win32u_wglQueryCurrentRendererIntegerWINE;
        display_funcs.p_wglQueryCurrentRendererStringWINE = win32u_wglQueryCurrentRendererStringWINE;
        display_funcs.p_wglQueryRendererIntegerWINE = win32u_wglQueryRendererIntegerWINE;
        display_funcs.p_wglQueryRendererStringWINE = win32u_wglQueryRendererStringWINE;
        LIST_FOR_EACH_ENTRY_SAFE( egl, next, &devices_egl, struct egl_platform, entry )
            init_device_info( egl, &display_funcs );
    }
}

/***********************************************************************
 *      __wine_get_wgl_driver  (win32u.@)
 */
const struct opengl_funcs *__wine_get_opengl_driver( UINT version )
{
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;

    if (version != WINE_OPENGL_DRIVER_VERSION)
    {
        ERR( "version mismatch, opengl32 wants %u but dibdrv has %u\n",
             version, WINE_OPENGL_DRIVER_VERSION );
        return NULL;
    }

    pthread_once( &init_once, display_funcs_init );
    return &display_funcs;
}

BOOL get_opengl_gpus( struct list *gpus )
{
#ifdef SONAME_LIBEGL
    struct egl_platform *egl;

    if (!__wine_get_opengl_driver( WINE_OPENGL_DRIVER_VERSION )) return FALSE;

    LIST_FOR_EACH_ENTRY( egl, &devices_egl, struct egl_platform, entry )
    {
        struct gpu_info *gpu;

        if (!(gpu = calloc( 1, sizeof(*gpu) ))) break;
        memcpy( &gpu->uuid, &egl->device_uuid, sizeof(egl->device_uuid) );
        gpu->name = strdup( egl->device_name );
        gpu->pci_id.vendor = egl->vendor_id;
        gpu->pci_id.device = egl->device_id;
        gpu->memory = egl->video_memory;
        list_add_tail( gpus, &gpu->entry );
    }
#endif

    return TRUE;
}

void cleanup_opengl_thread(void)
{
    struct opengl_context *context = NtCurrentTeb()->glContext;
    struct user_thread_info *info = get_user_thread_info();
    const struct opengl_funcs *funcs = &display_funcs;
    const struct egl_platform *egl = &display_egl;
    struct opengl_thread_data *data;
    BOOL ret = TRUE;

    /* unset current context, this is sometimes missing from host drivers and leaks memory */
    if (driver_funcs->p_cleanup_thread) ret = driver_funcs->p_cleanup_thread();
    else if (egl->display) ret = funcs->p_eglMakeCurrent( egl->display, NULL, NULL, NULL );

    if (ret && context)
    {
        struct opengl_drawable *draw = NULL, *read = NULL;

        context_exchange_drawables( context, &draw, &read );
        set_window_opengl_drawable( draw->hwnd, draw, FALSE );
        opengl_drawable_release( draw );
        set_window_opengl_drawable( read->hwnd, read, FALSE );
        opengl_drawable_release( read );
    }

    if (!(data = info->opengl_data)) return;
    if (data->core_context) win32u_context_destroy( data->core_context );
    if (data->compat_context) win32u_context_destroy( data->compat_context );
    if (data->noerror_context) win32u_context_destroy( data->noerror_context );
    free( data );
}

struct opengl_swapchain
{
    struct list entry;
    struct opengl_drawable *drawable;
    D3DKMT_HANDLE global;
    D3DKMT_HANDLE local;
};

static struct opengl_swapchain *get_opengl_swapchain( HWND toplevel, D3DKMT_HANDLE global, BOOL remove )
{
    struct opengl_swapchain *swapchain;
    WND *win;

    if (!(win = get_win_ptr( toplevel )) || win == WND_DESKTOP || win == WND_OTHER_PROCESS) return NULL;
    LIST_FOR_EACH_ENTRY( swapchain, &win->opengl_swapchains, struct opengl_swapchain, entry )
        if (swapchain->global == global) break;
    if (&swapchain->entry == &win->opengl_swapchains) swapchain = NULL;
    else if (remove) list_remove( &swapchain->entry );
    release_win_ptr( win );

    return swapchain;
}

static void free_opengl_swapchain( struct opengl_swapchain *swapchain )
{
    TRACE( "swapchain %p/%#x local %#x\n", swapchain, swapchain->global, swapchain->local );

    if (swapchain->local) d3dkmt_swapchain_destroy( swapchain->local );
    if (swapchain->drawable) opengl_drawable_release( swapchain->drawable );
    free( swapchain );
}

D3DKMT_HANDLE create_opengl_swapchain( HWND toplevel, HWND hwnd )
{
    struct opengl_swapchain *swapchain;
    D3DKMT_HANDLE resources[3], global;
    const struct opengl_funcs *funcs;
    GLuint texture;
    int format;
    SIZE size;
    WND *win;

    TRACE( "toplevel %p hwnd %p\n", toplevel, hwnd );

    if (!(funcs = __wine_get_opengl_driver( WINE_OPENGL_DRIVER_VERSION ))) return 0;

    for (format = 1; format <= formats_count; format++)
    {
        struct wgl_pixel_format *desc = pixel_formats + format - 1;
        if (!(desc->pfd.dwFlags & PFD_SUPPORT_OPENGL)) continue;
        if (desc->pfd.iPixelType != PFD_TYPE_RGBA) continue;
        if (desc->pfd.cColorBits == 24) break;
    }

    if (!(swapchain = calloc( 1, sizeof(*swapchain) ))) return 0;
    if (!(swapchain->drawable = get_window_unused_drawable( hwnd, format, TRUE ))) goto failed;
    size = swapchain->drawable->virtual_size;

    make_thread_context_current( NULL, swapchain->drawable );

    funcs->p_glGenTextures( 1, &texture );
    funcs->p_glBindTexture( GL_TEXTURE_2D, texture );

    for (UINT i = 0; i < ARRAY_SIZE(resources); i++)
    {
        if ((resources[i] = user_driver->pCreateD3DKMTResource( D3DDDIFMT_X8R8G8B8, size, &global )) == -1)
        {
            funcs->p_glTexStorage2D( GL_TEXTURE_2D, 1, GL_RGBA8, size.cx, size.cy );
            resources[i] = driver_funcs->p_texture_export( texture, &global );
        }
        if (!resources[i]) goto failed;
    }

    funcs->p_glDeleteTextures( 1, &texture );

    make_client_context_current();

    if (d3dkmt_swapchain_create( toplevel, hwnd, size, resources, &swapchain->local, &swapchain->global )) goto failed;

    if (!(win = get_win_ptr( toplevel )) || win == WND_DESKTOP || win == WND_OTHER_PROCESS) goto failed;
    list_add_tail( &win->opengl_swapchains, &swapchain->entry );
    release_win_ptr( win );

    TRACE( "Created external swapchain %p/%#x\n", swapchain, swapchain->global );
    return swapchain->global;

failed:
    WARN( "Failed to create external swapchain\n" );
    free_opengl_swapchain( swapchain );
    return 0;
}

BOOL destroy_opengl_swapchain( HWND toplevel, D3DKMT_HANDLE global )
{
    struct opengl_swapchain *swapchain;

    TRACE( "toplevel %p global %#x\n", toplevel, global );

    if (!(swapchain = get_opengl_swapchain( toplevel, global, TRUE ))) return FALSE;
    free_opengl_swapchain( swapchain );
    return TRUE;
}

BOOL present_opengl_swapchain( HWND toplevel, D3DKMT_HANDLE global, UINT index )
{
    const struct opengl_funcs *funcs = &display_funcs;
    struct opengl_swapchain *swapchain;
    D3DKMT_HANDLE image;
    GLuint fbo, tex;
    SIZE src, dst;

    TRACE( "toplevel %p global %#x index %#x\n", toplevel, global, index );

    if (!(swapchain = get_opengl_swapchain( toplevel, global, FALSE ))) return FALSE;

    image = d3dkmt_swapchain_get_image( swapchain->local, index, &src );
    dst = swapchain->drawable->monitor_size;

    make_thread_context_current( NULL, swapchain->drawable );
    opengl_drawable_set_interval( swapchain->drawable, 0 );
    opengl_drawable_resize( swapchain->drawable );
    opengl_drawable_flush( swapchain->drawable, GL_FLUSH_ACTIVATE );

    funcs->p_glGenFramebuffers( 1, &fbo );
    funcs->p_glGenTextures( 1, &tex );

    driver_funcs->p_texture_import( tex, image, src );

    funcs->p_glBindFramebuffer( GL_READ_FRAMEBUFFER, fbo );
    funcs->p_glFramebufferTexture( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0 );
    funcs->p_glReadBuffer( GL_COLOR_ATTACHMENT0 );

    funcs->p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
    funcs->p_glDrawBuffer( GL_BACK );
    funcs->p_glBlitFramebuffer( 0, 0, src.cx, src.cy, 0, 0, dst.cx, dst.cy, GL_COLOR_BUFFER_BIT, GL_LINEAR );

    funcs->p_glDeleteFramebuffers( 1, &fbo );
    funcs->p_glDeleteTextures( 1, &tex );

    opengl_drawable_swap( swapchain->drawable );

    make_client_context_current();

    d3dkmt_swapchain_release_image( swapchain->local, index );
    return TRUE;
}

void free_opengl_swapchains( struct list *swapchains )
{
    struct list *ptr;

    while ((ptr = list_head( swapchains )))
    {
        struct opengl_swapchain *swapchain = LIST_ENTRY( ptr, struct opengl_swapchain, entry );
        list_remove( &swapchain->entry );
        free_opengl_swapchain( swapchain );
    }
}

BOOL invalidate_opengl_swapchains( HWND toplevel, HWND hwnd )
{
    struct list swapchains = LIST_INIT(swapchains);
    struct opengl_swapchain *swapchain, *next;
    WND *win;

    if (!(win = get_win_ptr( toplevel )) || win == WND_DESKTOP || win == WND_OTHER_PROCESS)
    {
        if (win == WND_OTHER_PROCESS) NtUserPostMessage( toplevel, WM_WINE_SWAPCHAIN_INVALIDATE, (WPARAM)hwnd, 0 );
        return TRUE;
    }

    LIST_FOR_EACH_ENTRY_SAFE( swapchain, next, &win->opengl_swapchains, struct opengl_swapchain, entry )
    {
        struct opengl_drawable *drawable = swapchain->drawable;
        if (hwnd != drawable->hwnd && !is_child( hwnd, drawable->hwnd )) continue;
        list_remove( &swapchain->entry );
        list_add_tail( &swapchains, &swapchain->entry );
    }
    release_win_ptr( win );

    free_opengl_swapchains( &swapchains );
    return TRUE;
}
