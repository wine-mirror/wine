/*
 * CMD - Wine-compatible command line interface.
 *
 * Copyright (C) 1999 - 2001 D A Pickles
 * Copyright (C) 2007 J Edmeades
 * Copyright (C) 2025 Joe Souza (tab-completion support)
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

/*
 * FIXME:
 * - Cannot handle parameters in quotes
 * - Lots of functionality missing from builtins
 */

#include <time.h>
#include "wcmd.h"
#include "shellapi.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(cmd);

/* Delimiters for tab-completion support */
#define COMPLETION_BASE_DELIMS             L",=;~!^&()+{}[]"
#define COMPLETION_PATH_SEPARATION_DELIMS  L" " COMPLETION_BASE_DELIMS
#define COMPLETION_INTRA_PATH_DELIMS       L"\\:" COMPLETION_BASE_DELIMS

typedef struct _SEARCH_CONTEXT
{
    WIN32_FIND_DATAW *fd;
    BOOL have_quotes;
    BOOL user_specified_quotes;
    BOOL is_dir_search;
    int search_pos;
    int insert_pos;
    int entry_count;
    int current_entry;
    WCHAR searchstr[MAXSTRING];
} SEARCH_CONTEXT;

extern const WCHAR inbuilt[][10];
extern struct env_stack *pushd_directories;

struct batch_context *context = NULL;
int errorlevel;
WCHAR quals[MAXSTRING], param1[MAXSTRING], param2[MAXSTRING];
FOR_CONTEXT *forloopcontext; /* The 'for' loop context */
BOOL delayedsubst = FALSE; /* The current delayed substitution setting */

WCHAR anykey[100], version_string[100];

static BOOL unicodeOutput = FALSE;

/* input handling */
static HANDLE console_input;
BOOL echo_mode = TRUE;

/* Output handling */
static DWORD orig_console_mode;
static DWORD internal_console_mode = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT
                                     | ENABLE_VIRTUAL_TERMINAL_PROCESSING;

/* Variables pertaining to paging */
static BOOL paged_mode;
static const WCHAR *pagedMessage = NULL;
static int line_count;
static int max_height;

static HANDLE control_c_event;

#define MAX_WRITECONSOLE_SIZE 65535

static BOOL is_directory_operation(WCHAR *inputBuffer)
{
    WCHAR *param = NULL, *first_param;
    BOOL ret = FALSE;

    first_param = WCMD_parameter(inputBuffer, 0, &param, TRUE);

    if (!wcsicmp(first_param, L"cd") ||
        !wcsicmp(first_param, L"rd") ||
        !wcsicmp(first_param, L"md") ||
        !wcsicmp(first_param, L"chdir") ||
        !wcsicmp(first_param, L"rmdir") ||
        !wcsicmp(first_param, L"mkdir")) {

        ret = TRUE;
    }

    return ret;
}

static void clear_console_characters(const HANDLE hOutput, SHORT cCount, const SHORT width)
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    DWORD written;
    SHORT chars;

    GetConsoleScreenBufferInfo(hOutput, &csbi);

    /* Need to handle clearing multiple lines, in case user resized console window. */
    while (cCount) {
        chars = min(width - csbi.dwCursorPosition.X, cCount);
        FillConsoleOutputCharacterW(hOutput, L' ', chars, csbi.dwCursorPosition, &written);
        csbi.dwCursorPosition.Y++;      /* Bump to next row. */
        csbi.dwCursorPosition.X = 0;    /* First column in the row. */
        cCount -= chars;
    }
}

static void set_cursor_visible(const HANDLE hOutput, const BOOL visible)
{
    CONSOLE_CURSOR_INFO cursorInfo;

    if (GetConsoleCursorInfo(hOutput, &cursorInfo)) {
        cursorInfo.bVisible = visible;
        SetConsoleCursorInfo(hOutput, &cursorInfo);
    }
}

static void build_search_string(WCHAR *inputBuffer, int len, SEARCH_CONTEXT *sc)
{
    int cc = 0, nn = 0;
    WCHAR *param = NULL, *last_param, *stripped_copy = NULL;
    WCHAR last_stripped_copy[MAXSTRING] = L"\0";
    BOOL need_wildcard = TRUE;

    sc->searchstr[0] = L'\0';

    /* Parse the buffer to find the last parameter in the buffer, where tab was pressed. */
    do {
        last_param = param;
        if (stripped_copy) {
            wcsncpy_s(last_stripped_copy, ARRAY_SIZE(last_stripped_copy), stripped_copy, _TRUNCATE);
        }
        stripped_copy = WCMD_parameter_with_delims(inputBuffer, nn++, &param, FALSE, COMPLETION_PATH_SEPARATION_DELIMS);
    } while (param);

    if (last_param) {
        cc = last_param - inputBuffer;
    }

    if (inputBuffer[cc] == L'\"') {
        sc->user_specified_quotes = TRUE;
        sc->have_quotes = TRUE;
        cc++;
    }

    if (last_stripped_copy[0]) {
        /* We used the stripped version of the path for the search string, and also use
         * it to replace the user's text in case and only if we find a match.
         * It's legal to have quotes in strange places in the path, and WCMD_parameter
         * removes them for us.
         */
        wcsncpy_s(sc->searchstr, ARRAY_SIZE(sc->searchstr), last_stripped_copy, _TRUNCATE);
        if (wcschr(sc->searchstr, L'?') || wcschr(sc->searchstr, L'*')) {
            need_wildcard = FALSE;
        }
    }

    /* If the user specified quotes then we treat delimiters in the path as literals and ignore them.
     * Otherwise if inputBuffer ends in one of our delimiters then override the parsing above and use
     * that as the search pos (i.e. a wildcard search).
     * We do this after the parsing because the parsing is needed to determine if the user specified
     * quotes on the current path that is subject to tab completion.
     */
    if (!sc->user_specified_quotes && len && wcschr(COMPLETION_PATH_SEPARATION_DELIMS, inputBuffer[len-1])) {
        cc = len;
        sc->searchstr[0] = L'\0';
        need_wildcard = TRUE;
    }

    sc->search_pos = cc;
    if (need_wildcard) {
        wcsncat_s(sc->searchstr, ARRAY_SIZE(sc->searchstr), L"*", _TRUNCATE);
    }
}

static void find_insert_pos(const WCHAR *inputBuffer, int len, SEARCH_CONTEXT *sc)
{
    int cc = len - 1;

    /* Handle paths here.  Find last '\\' or other delimiter.
     * If not found then insert pos is the same as search pos.
     */
    if (sc->user_specified_quotes) {
        /* If the user specified quotes then treat the usual delimiters as literals
         * and ignore them.
         */
        while (cc > sc->search_pos && inputBuffer[cc] != L'\\') {
            cc--;
        }

        if (inputBuffer[cc] == L'\"' || inputBuffer[cc] == L'\\') {
            cc++;
        }
    } else {
        while (cc > sc->search_pos && !wcschr(COMPLETION_INTRA_PATH_DELIMS, inputBuffer[cc])) {
            cc--;
        }

        if (inputBuffer[cc] == L'\"' || wcschr(COMPLETION_INTRA_PATH_DELIMS, inputBuffer[cc])) {
            cc++;
        }
    }

    sc->insert_pos = cc;
}

/* Based on code in WCMD_list_directory.
 * Could have used a linked-list, but array is more efficient for
 * build once / read mostly.
 */
static void build_directory_entry_list(SEARCH_CONTEXT *sc)
{
    HANDLE hff;

    sc->entry_count = 0;
    sc->current_entry = -1;

    sc->fd = xalloc(sizeof(WIN32_FIND_DATAW));

    WINE_TRACE("Looking for matches to '%s'\n", wine_dbgstr_w(sc->searchstr));
    hff = FindFirstFileW(sc->searchstr, &sc->fd[sc->entry_count]);
    if (hff != INVALID_HANDLE_VALUE) {
        do {
            /* Always skip "." and ".." entries. */
            if (wcscmp(sc->fd[sc->entry_count].cFileName, L".") && wcscmp(sc->fd[sc->entry_count].cFileName, L"..")) {
                if (!sc->is_dir_search || sc->fd[sc->entry_count].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    sc->entry_count++;
                    sc->fd = xrealloc(sc->fd, (sc->entry_count + 1) * sizeof(WIN32_FIND_DATAW));
                }
            }
        } while (FindNextFileW(hff, &sc->fd[sc->entry_count]));

        FindClose(hff);
    }
}

static void free_directory_entry_list(SEARCH_CONTEXT *sc)
{
    free(sc->fd);
    sc->fd = NULL;
    sc->entry_count = 0;
    sc->current_entry = 0;
}

static void get_next_matching_directory_entry(SEARCH_CONTEXT *sc, BOOL reverse)
{
    if (reverse) {
        sc->current_entry--;
        if (sc->current_entry < 0) {
            sc->current_entry = sc->entry_count - 1;
        }
    } else {
        sc->current_entry++;
        if (sc->current_entry >= sc->entry_count) {
            sc->current_entry = 0;
        }
    }
}

static void update_input_buffer(WCHAR *inputBuffer, const DWORD inputBufferLength, SEARCH_CONTEXT *sc)
{
    BOOL needQuotes = FALSE;
    BOOL removeQuotes = FALSE;
    int len;

    /* We have found the insert position for the results.  Terminate the string here. */
    inputBuffer[sc->insert_pos] = L'\0';

    /* If there are no spaces or delimiters in the path then we can remove quotes when appending
     * the search result, unless the search result itself requires them.
     */
    if (sc->have_quotes && !sc->user_specified_quotes && !wcspbrk(&inputBuffer[sc->search_pos], COMPLETION_PATH_SEPARATION_DELIMS)) {
        TRACE("removeQuotes = TRUE\n");
        removeQuotes = TRUE;
    }

    /* Online documentation states that paths or filenames should be quoted if they are long
     * file names or contain spaces.  In practice, modern Windows seems to quote paths/files
     * only if they contain spaces or delimiters.
     */
    needQuotes = !!wcspbrk(sc->fd[sc->current_entry].cFileName, COMPLETION_PATH_SEPARATION_DELIMS);
    len = lstrlenW(inputBuffer);
    /* Remove starting quotes, if able. */
    if (removeQuotes && !needQuotes) {
        /* Quotes are at search_pos-1 if they were already present at the start of this search.
         * Otherwise quotes are at search_pos if we added them.
         */
        if (inputBuffer[sc->search_pos] == L'"') {
            memmove(&inputBuffer[sc->search_pos], &inputBuffer[sc->search_pos+1], (len - sc->search_pos) * sizeof(WCHAR));
            sc->have_quotes = FALSE;
            sc->insert_pos--;
        }
    } else
    /* Add starting quotes if needed. */
    if (needQuotes && !sc->have_quotes) {
        if (len < inputBufferLength - 1) {
            if (sc->search_pos <= len) {
                memmove(&inputBuffer[sc->search_pos+1], &inputBuffer[sc->search_pos], (len - sc->search_pos + 1) * sizeof(WCHAR));
                inputBuffer[sc->search_pos] = L'\"';
                sc->have_quotes = TRUE;
                sc->insert_pos++;
            }
        }
    }
    wcsncat_s(inputBuffer, inputBufferLength, sc->fd[sc->current_entry].cFileName, _TRUNCATE);
    /* Add closing quotes if needed. */
    if (needQuotes || (sc->have_quotes && !removeQuotes)) {
        len = lstrlenW(inputBuffer);
        if (len < inputBufferLength - 1) {
            inputBuffer[len] = L'\"';
            inputBuffer[len+1] = L'\0';
        }
    }
}

/* Intended as a mostly drop-in replacement for ReadConsole, but with tab-completion support.
 */
BOOL WCMD_read_console(const HANDLE hInput, WCHAR *inputBuffer, const DWORD inputBufferLength, LPDWORD numRead)
{
    HANDLE hOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    SEARCH_CONTEXT sc = {0};
    WCHAR *lastResult = NULL;
    CONSOLE_SCREEN_BUFFER_INFO startConsoleInfo, lastConsoleInfo;
    DWORD numWritten;
    UINT oldCurPos, curPos;
    BOOL done = FALSE;
    BOOL ret = FALSE;
    int maxLen = 0;  /* Track maximum length in case user fetches a long string from a previous iteration in history. */

    if (!VerifyConsoleIoHandle(hInput) || !inputBuffer || !inputBufferLength) {
        return FALSE;
    }

    /* Get starting cursor position and size */
    if (!GetConsoleScreenBufferInfo(hOutput, &startConsoleInfo)) {
        return FALSE;
    }
    lastConsoleInfo = startConsoleInfo;

    *inputBuffer = L'\0';
    curPos = 0;

    while (!done) {
        CONSOLE_READCONSOLE_CONTROL inputControl;
        int len;

        len = lstrlenW(inputBuffer);

        /* Update current input display in console */
        set_cursor_visible(hOutput, FALSE);
        SetConsoleCursorPosition(hOutput, startConsoleInfo.dwCursorPosition);

        WriteConsoleW(hOutput, inputBuffer, len, &numWritten, NULL);
        if (maxLen > len) {
            clear_console_characters(hOutput, maxLen - len, lastConsoleInfo.dwSize.X); /* width at time of last console update */
        }
        maxLen = len;
        set_cursor_visible(hOutput, TRUE);

        /* Remember current dimensions in case user resizes console window. */
        GetConsoleScreenBufferInfo(hOutput, &lastConsoleInfo);

        inputControl.nLength = sizeof(inputControl);
        inputControl.nInitialChars = len;
        inputControl.dwCtrlWakeupMask = (1 << '\t');
        inputControl.dwControlKeyState = 0;

        /* Allow room for NULL terminator. inputBufferLength is at least 1 due to check above. */
        ret = ReadConsoleW(hInput, inputBuffer, inputBufferLength - 1, numRead, &inputControl);
        if (!ret) {
            break;
        }

        inputBuffer[*numRead] = L'\0';
        TRACE("ReadConsole: [%lu][%s]\n", *numRead, wine_dbgstr_w(inputBuffer));
        len = *numRead;
        if (len > maxLen) {
            maxLen = len;
        }
        oldCurPos = curPos;
        curPos = 0;
        while (curPos < len && inputBuffer[curPos] != L'\t') {
            curPos++;
        }
        /* curPos is often numRead - 1, but not always, as in the case where history is retrieved
         * and then user backspaces to somewhere mid-string and then hits Tab.
         */
        TRACE("numRead: %lu, curPos: %u\n", *numRead, curPos);

        switch (inputBuffer[curPos]) {
        case L'\t':
            TRACE("TAB: [%s]\n", wine_dbgstr_w(inputBuffer));
            inputBuffer[curPos] = L'\0';

            /* See if we need to conduct a new search. */
            if (curPos != oldCurPos || (!lastResult || wcscmp(inputBuffer, lastResult))) {
                /* New search */

                sc.have_quotes = FALSE;
                sc.user_specified_quotes = FALSE;
                sc.search_pos = 0;
                sc.insert_pos = 0;

                build_search_string(inputBuffer, curPos, &sc);
                TRACE("***** New search: [%s]\n", wine_dbgstr_w(sc.searchstr));

                sc.is_dir_search = is_directory_operation(inputBuffer);

                free_directory_entry_list(&sc);
                build_directory_entry_list(&sc);
            }

            if (sc.entry_count) {
                get_next_matching_directory_entry(&sc, (inputControl.dwControlKeyState & SHIFT_PRESSED) ? TRUE : FALSE);

                /* If this is our first time through here for this search, we need to find the insert position
                 * for the results.  Note that this is very likely not the same location as the search position.
                 */
                if (!sc.insert_pos) {
                    /* Replace the user's path with the stripped version (i.e. the search string), in case the user
                     * had quotes in unexpected places.
                     */
                    wcsncpy_s(&inputBuffer[sc.search_pos], inputBufferLength - sc.search_pos, sc.searchstr, _TRUNCATE);
                    curPos = lstrlenW(inputBuffer);

                    find_insert_pos(inputBuffer, curPos, &sc);
                }

                /* Copy search results to input buffer. */
                update_input_buffer(inputBuffer, inputBufferLength, &sc);

                /* Save last result in case user edits existing portion of the string before hitting tab again. */
                free(lastResult);
                lastResult = xstrdupW(inputBuffer);

                /* Update cursor position to end of buffer. */
                curPos = lstrlenW(inputBuffer);
                if (curPos > maxLen) {
                    maxLen = curPos;
                }
            }
            break;

        default:
            TRACE("RETURN: [%s]\n", wine_dbgstr_w(inputBuffer));
            done = TRUE;
            break;
        }
    }

    /* Cleanup any existing search results and related data before exiting. */
    free_directory_entry_list(&sc);
    free(lastResult);

    return ret;
}

/*
 * Returns a buffer for reading from/writing to file
 * Never freed
 */
static char *get_file_buffer(void)
{
    static char *output_bufA = NULL;
    if (!output_bufA)
        output_bufA = xalloc(MAX_WRITECONSOLE_SIZE);
    return output_bufA;
}

/*******************************************************************
 * WCMD_output_unbuffered - send output to a given handle
 *
 */
static void WCMD_output_unbuffered(const WCHAR *message, DWORD len, HANDLE handle)
{
    BOOL usedDefaultChar = FALSE;
    DWORD convertedChars;
    char *buffer;
    DWORD nOut;

    /* If nothing to write, return (MORE does this sometimes) */
    if ((int)len == -1) len = wcslen(message);
    if (!len) return;

    /* Try to write as unicode assuming it is to a console */
    if (WriteConsoleW(handle, message, len, &nOut, NULL)) return;
    if (!unicodeOutput)
    {
        if (!(buffer = get_file_buffer()))
            return;

        /* Convert to OEM, then output */
        convertedChars = WideCharToMultiByte(GetOEMCP(), 0, message,
                                             len, buffer, MAX_WRITECONSOLE_SIZE,
                                             "?", &usedDefaultChar);
        WriteFile(handle, buffer, convertedChars, &nOut, FALSE);
    }
    else
        WriteFile(handle, message, len * sizeof(WCHAR), &nOut, FALSE);
}

/*******************************************************************
 * WCMD_output_stderr - send output to current standard error device.
 *
 */

void WINAPIV WCMD_output_stderr(const WCHAR *format, ...)
{
    va_list ap;
    WCHAR* string;
    DWORD len;

    va_start(ap,format);
    string = NULL;
    len = FormatMessageW(FORMAT_MESSAGE_FROM_STRING|FORMAT_MESSAGE_ALLOCATE_BUFFER,
                         format, 0, 0, (LPWSTR)&string, 0, &ap);
    va_end(ap);
    if (len == 0 && GetLastError() != ERROR_NO_WORK_DONE)
        WINE_FIXME("Could not format string: le=%lu, fmt=%s\n", GetLastError(), wine_dbgstr_w(format));
    else
    {
        WCMD_output_unbuffered(string, len, GetStdHandle(STD_ERROR_HANDLE));
        LocalFree(string);
    }
}

/*******************************************************************
 * WCMD_format_string - allocate a buffer and format a string
 *
 */

WCHAR* WINAPIV WCMD_format_string (const WCHAR *format, ...)
{
  va_list ap;
  WCHAR* string;
  DWORD len;

  va_start(ap,format);
  len = FormatMessageW(FORMAT_MESSAGE_FROM_STRING|FORMAT_MESSAGE_ALLOCATE_BUFFER,
                       format, 0, 0, (LPWSTR)&string, 0, &ap);
  va_end(ap);
  if (len == 0 && GetLastError() != ERROR_NO_WORK_DONE) {
    WINE_FIXME("Could not format string: le=%lu, fmt=%s\n", GetLastError(), wine_dbgstr_w(format));
    string = (WCHAR*)LocalAlloc(LMEM_FIXED, 2);
    *string = 0;
  }
  return string;
}

void WCMD_enter_paged_mode(const WCHAR *msg)
{
    CONSOLE_SCREEN_BUFFER_INFO consoleInfo;

    /* Use console window dimensions, not screen buffer dimensions. */
    max_height = GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &consoleInfo) ?
        consoleInfo.srWindow.Bottom - consoleInfo.srWindow.Top + 1 : 65535;
    paged_mode = TRUE;
    line_count = 0;
    pagedMessage = msg ? msg : anykey;
}

void WCMD_leave_paged_mode(void)
{
  paged_mode = FALSE;
  pagedMessage = NULL;
}

static BOOL has_pending_char_events(HANDLE h)
{
    INPUT_RECORD ir;
    DWORD count;
    BOOL ret = FALSE;

    while (!ret && GetNumberOfConsoleInputEvents(h, &count) && count)
    {
        /* FIXME could be racy if another thread/process gets the input record */
        if (ReadConsoleInputA(h, &ir, 1, &count) && count)
            ret = ir.EventType == KEY_EVENT &&
                ir.Event.KeyEvent.bKeyDown &&
                ir.Event.KeyEvent.uChar.AsciiChar;
    }
    return ret;
}

/***************************************************************************
 * WCMD_wait_for_input
 *
 * Wait for input from a console/file.
 * Used by commands like PAUSE and DIR /P that need to wait for user
 * input before continuing.
 */
RETURN_CODE WCMD_wait_for_input(HANDLE hIn)
{
    HANDLE h[2] = {hIn, control_c_event};
    RETURN_CODE return_code;
    DWORD oldmode;
    DWORD count;
    char key;

    return_code = ERROR_SIGNAL_PENDING; /* some never returned value */
    if (GetConsoleMode(hIn, &oldmode))
    {
        SetConsoleMode(hIn, oldmode & ~ENABLE_LINE_INPUT);
        FlushConsoleInputBuffer(hIn);
        while (return_code == ERROR_SIGNAL_PENDING)
        {
            switch (WaitForMultipleObjects(2, h, FALSE, INFINITE))
            {
            case WAIT_OBJECT_0:
                if (has_pending_char_events(hIn))
                    return_code = NO_ERROR;
                /* will make both hIn no longer signaled, and also process the pending input record */
                FlushConsoleInputBuffer(hIn);
                break;
            case WAIT_OBJECT_0 + 1:
                return_code = STATUS_CONTROL_C_EXIT;
                break;
            default: break;
            }
        }
        SetConsoleMode(hIn, oldmode);
    }
    else
    {
        while (return_code == ERROR_SIGNAL_PENDING)
        {
            switch (WaitForMultipleObjects(2, h, FALSE, INFINITE))
            {
            case WAIT_OBJECT_0:
                if (ReadFile(hIn, &key, 1, &count, NULL) && count)
                    return_code = NO_ERROR;
                else
                    return_code = ERROR_INVALID_FUNCTION;
                break;
            case WAIT_OBJECT_0 + 1:
                return_code = STATUS_CONTROL_C_EXIT;
                break;
            default: break;
            }
        }
    }

    return return_code;
}

RETURN_CODE WCMD_wait_for_console_input(void)
{
    return WCMD_wait_for_input(console_input);
}

/*******************************************************************
 * WCMD_output_asis
 *
 * Send output to OUTPUT, buffering the content.
 */
RETURN_CODE WCMD_output_asis(const WCHAR *message)
{
    static WCHAR out_buffer[MAXSTRING];
    RETURN_CODE return_code = NO_ERROR;
    const WCHAR* ptr;
    HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dummy;
    BOOL is_output_console = GetConsoleMode(handle, &dummy);

    if (!message) /* Hack for flushing */
    {
        WCMD_output_unbuffered(out_buffer, -1, handle);
        out_buffer[0] = L'\0';
    }
    for (ptr = message; ptr && return_code == NO_ERROR; )
    {
        WCHAR *next = wcschr(ptr, L'\n');
        if (next)
        {
            size_t fblen = wcslen(out_buffer);

            next++;
            if (fblen + (next - ptr) <= ARRAY_SIZE(out_buffer))
            {
                memcpy(out_buffer + fblen, ptr, (next - ptr) * sizeof(WCHAR));
                WCMD_output_unbuffered(out_buffer, fblen + (next - ptr), handle);
            }
            else
            {
                WCMD_output_unbuffered(out_buffer, -1, handle);
                WCMD_output_unbuffered(ptr, next - ptr, handle);
            }
            out_buffer[0] = L'\0';
            if (paged_mode && ++line_count >= max_height - 1)
            {
                line_count = 0;
                if (is_output_console)
                    WCMD_output_unbuffered(pagedMessage, -1, handle);
                return_code = WCMD_wait_for_input(console_input);
                if (is_output_console)
                    WCMD_output_unbuffered(L"\r", 1, handle);
            }
        }
        else
        {
            size_t fblen = wcslen(out_buffer), len = wcslen(ptr);
            if (len && (fblen + len + 1) < ARRAY_SIZE(out_buffer))
                memcpy(out_buffer + fblen, ptr, (len + 1) * sizeof(WCHAR));
        }
        ptr = next;
    }

    return return_code;
}

RETURN_CODE WCMD_output_flush(void)
{
    return WCMD_output_asis(NULL);
}

/*******************************************************************
 * WCMD_output_asis_stderr
 *
 * Send output to current standard error device, without formatting
 * e.g. when message contains '%'
 */
RETURN_CODE WCMD_output_asis_stderr(const WCHAR *message)
{
    WCMD_output_unbuffered(message, -1, GetStdHandle(STD_ERROR_HANDLE));
    return NO_ERROR;
}

/*******************************************************************
 * WCMD_output - send formated output to current standard output device.
 *
 */
void WINAPIV WCMD_output(const WCHAR *format, ...)
{
    va_list ap;
    WCHAR* string;
    DWORD len;

    va_start(ap,format);
    string = NULL;
    len = FormatMessageW(FORMAT_MESSAGE_FROM_STRING|FORMAT_MESSAGE_ALLOCATE_BUFFER,
                         format, 0, 0, (LPWSTR)&string, 0, &ap);
    va_end(ap);
    if (len == 0 && GetLastError() != ERROR_NO_WORK_DONE)
        WINE_FIXME("Could not format string: le=%lu, fmt=%s\n", GetLastError(), wine_dbgstr_w(format));
    else
    {
        WCMD_output_asis(string);
        LocalFree(string);
    }
}

/****************************************************************************
 * WCMD_print_error
 *
 * Print the message for GetLastError
 */
void WCMD_print_error(void)
{
    LPVOID lpMsgBuf;
    DWORD error_code;
    int status;

    error_code = GetLastError();
    status = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM,
                            NULL, error_code, 0, (LPWSTR) &lpMsgBuf, 0, NULL);
    if (!status)
    {
        WINE_FIXME("Cannot display message for error %ld, status %ld\n",
                   error_code, GetLastError());
        return;
    }

    WCMD_output_unbuffered(lpMsgBuf, -1, GetStdHandle(STD_ERROR_HANDLE));
    LocalFree(lpMsgBuf);
    WCMD_output_unbuffered(L"\r\n", 2, GetStdHandle(STD_ERROR_HANDLE));
}

/******************************************************************************
 * WCMD_show_prompt
 *
 *	Display the prompt on STDout
 *
 */

static void WCMD_show_prompt(void)
{
  int status;
  WCHAR out_string[MAX_PATH], curdir[MAX_PATH], prompt_string[MAX_PATH];
  WCHAR *p, *q;
  DWORD len;

  len = GetEnvironmentVariableW(L"PROMPT", prompt_string, ARRAY_SIZE(prompt_string));
  if ((len == 0) || (len >= ARRAY_SIZE(prompt_string))) {
    lstrcpyW(prompt_string, L"$P$G");
  }
  p = prompt_string;
  q = out_string;
  *q = '\0';
  while (*p != '\0') {
    if (*p != '$') {
      *q++ = *p++;
      *q = '\0';
    }
    else {
      p++;
      switch (towupper(*p)) {
        case '$':
	  *q++ = '$';
	  break;
	case 'A':
	  *q++ = '&';
	  break;
	case 'B':
	  *q++ = '|';
	  break;
	case 'C':
	  *q++ = '(';
	  break;
	case 'D':
	  GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, NULL, NULL, q, MAX_PATH - (q - out_string));
	  while (*q) q++;
	  break;
	case 'E':
	  *q++ = '\x1b';
	  break;
	case 'F':
	  *q++ = ')';
	  break;
	case 'G':
	  *q++ = '>';
	  break;
	case 'H':
	  *q++ = '\b';
	  *q++ = ' ';
	  *q++ = '\b';
	  break;
	case 'L':
	  *q++ = '<';
	  break;
	case 'N':
          status = GetCurrentDirectoryW(ARRAY_SIZE(curdir), curdir);
	  if (status) {
	    *q++ = curdir[0];
	  }
	  break;
	case 'P':
          status = GetCurrentDirectoryW(ARRAY_SIZE(curdir), curdir);
	  if (status) {
	    lstrcatW (q, curdir);
	    while (*q) q++;
	  }
	  break;
	case 'Q':
	  *q++ = '=';
	  break;
	case 'S':
	  *q++ = ' ';
	  break;
	case 'T':
	  GetTimeFormatW(LOCALE_USER_DEFAULT, 0, NULL, NULL, q, MAX_PATH);
	  while (*q) q++;
	  break;
        case 'V':
	  lstrcatW (q, version_string);
	  while (*q) q++;
          break;
	case '_':
	  *q++ = '\n';
	  break;
	case '+':
	  {
              struct env_stack *s;
              for (s = pushd_directories; s; s = s->next)
                  *q++ = '+';
	  }
	  break;
      }
      p++;
      *q = '\0';
    }
  }
  WCMD_output_asis (out_string);
  WCMD_output_flush();
}

void *xrealloc(void *ptr, size_t size)
{
    void *ret;

    if (!(ret = realloc(ptr, size)))
    {
        ERR("Out of memory\n");
        ExitProcess(1);
    }

    return ret;
}

/*************************************************************************
 * WCMD_strsubstW
 *    Replaces a portion of a Unicode string with the specified string.
 *    It's up to the caller to ensure there is enough space in the
 *    destination buffer.
 */
WCHAR *WCMD_strsubstW(WCHAR *start, const WCHAR *next, const WCHAR *insert, int len) {

   if (len < 0)
      len=insert ? lstrlenW(insert) : 0;
   if (start+len != next)
       memmove(start+len, next, (lstrlenW(next) + 1) * sizeof(*next));
   if (insert)
       memcpy(start, insert, len * sizeof(*insert));
   return start + len;
}

BOOL WCMD_get_fullpath(const WCHAR* in, SIZE_T outsize, WCHAR* out, WCHAR** start)
{
    DWORD ret = GetFullPathNameW(in, outsize, out, start);
    if (!ret) return FALSE;
    if (ret > outsize)
    {
        WCMD_output_asis_stderr(WCMD_LoadMessage(WCMD_FILENAMETOOLONG));
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 * WCMD_skip_leading_spaces
 *
 *  Return a pointer to the first non-whitespace character of string.
 *  Does not modify the input string.
 */
WCHAR *WCMD_skip_leading_spaces(WCHAR *string)
{
    while (*string == L' ' || *string == L'\t') string++;
    return string;
}

/***************************************************************************
 * WCMD_keyword_ws_found
 *
 *  Checks if the string located at ptr matches a keyword (of length len)
 *  followed by a whitespace character (space or tab)
 */
BOOL WCMD_keyword_ws_found(const WCHAR *keyword, const WCHAR *ptr) {
    const int len = lstrlenW(keyword);
    return (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT,
                           ptr, len, keyword, len) == CSTR_EQUAL)
            && ((*(ptr + len) == ' ') || (*(ptr + len) == '\t'));
}

/*************************************************************************
 * WCMD_strip_quotes
 *
 *  Remove first and last quote characters, preserving all other text
 *  Returns the location of the final quote
 */
WCHAR *WCMD_strip_quotes(WCHAR *cmd) {
  WCHAR *src = cmd + 1, *dest = cmd, *lastq = NULL, *lastquote;
  while((*dest=*src) != '\0') {
      if (*src=='\"')
          lastq=dest;
      dest++; src++;
  }
  lastquote = lastq;
  if (lastq) {
      dest=lastq++;
      while ((*dest++=*lastq++) != 0)
          ;
  }
  return lastquote;
}

static inline int read_int_in_range(const WCHAR *from, WCHAR **after, int low, int high)
{
    int val = wcstol(from, after, 10);
    val += (val < 0) ? high : low;
    return val <= low ? low : (val >= high ? high : val);
}

/*************************************************************************
 * WCMD_expand_envvar
 *
 *	Expands environment variables, allowing for character substitution
 */
static WCHAR *WCMD_expand_envvar(WCHAR *start)
{
    WCHAR *endOfVar = NULL, *s;
    WCHAR *colonpos = NULL;
    WCHAR thisVar[MAXSTRING];
    WCHAR thisVarContents[MAXSTRING];
    int len;

    WINE_TRACE("Expanding: %s\n", wine_dbgstr_w(start));

    endOfVar = wcschr(start + 1, *start);
    if (!endOfVar)
        /* no corresponding closing char... either skip startchar in batch, or leave untouched otherwise */
        return WCMD_is_in_context(NULL) ? WCMD_strsubstW(start, start + 1, NULL, 0) : start + 1;

    memcpy(thisVar, start + 1, (endOfVar - start - 1) * sizeof(WCHAR));
    thisVar[endOfVar - start - 1] = L'\0';
    colonpos = wcschr(thisVar, L':');
    if (colonpos && !colonpos[1]) colonpos = NULL;

    /* If there's complex substitution, just need %var% for now
     * to get the expanded data to play with
     */
    if (colonpos) colonpos[0] = L'\0';

    TRACE("Retrieving contents of %s\n", wine_dbgstr_w(thisVar));

    /* env variables (when set) have priority over magic env variables */
    len = GetEnvironmentVariableW(thisVar, thisVarContents, ARRAY_SIZE(thisVarContents));
    if (!len)
    {
        if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT, thisVar, -1, L"ERRORLEVEL", -1) == CSTR_EQUAL)
            len = wsprintfW(thisVarContents, L"%d", errorlevel);
        else if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT, thisVar, -1, L"DATE", -1) == CSTR_EQUAL)
            len = GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, NULL,
                                 NULL, thisVarContents, ARRAY_SIZE(thisVarContents));
        else if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT, thisVar, -1, L"TIME", -1) == CSTR_EQUAL)
            len = GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, NULL,
                                 NULL, thisVarContents, ARRAY_SIZE(thisVarContents));
        else if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT, thisVar, -1, L"CD", -1) == CSTR_EQUAL)
            len = GetCurrentDirectoryW(ARRAY_SIZE(thisVarContents), thisVarContents);
        else if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT, thisVar, -1, L"RANDOM", -1) == CSTR_EQUAL)
            len = wsprintfW(thisVarContents, L"%d", rand() % 32768);
    }
    /* Restore complex bit */
    if (colonpos) colonpos[0] = L':';

    /* In a batch program, unknown env vars are replaced with nothing,
     * note syntax %garbage:1,3% results in anything after the ':'
     * except the %
     * From the command line, you just get back what you entered
     */
    if (!len)
    {
        /* Command line - just ignore this */
        if (!WCMD_is_in_context(NULL)) return endOfVar + 1;

        /* Batch - replace unknown env var with nothing */
        if (colonpos == NULL)
            return WCMD_strsubstW(start, endOfVar + 1, NULL, 0);
        if (colonpos == thisVar)
            return WCMD_strsubstW(start, endOfVar + 1, colonpos, -1);
        return WCMD_strsubstW(start, endOfVar + 1, colonpos + 1, -1);
    }

    /* See if we need to do complex substitution (any ':'s) */
    if (colonpos == NULL)
      return WCMD_strsubstW(start, endOfVar + 1, thisVarContents, -1);

    /*
        Handle complex substitutions:
           xxx=yyy    (replace xxx with yyy)
           *xxx=yyy   (replace up to and including xxx with yyy)
           ~x         (from x WCHARs in)
           ~-x        (from x WCHARs from the end)
           ~x,y       (from x WCHARs in for y WCHARacters)
           ~x,-y      (from x WCHARs in until y WCHARacters from the end)
     */

    /* ~ is substring manipulation */
    if (colonpos[1] == L'~')
    {
        int   substr_beg, substr_end;
        WCHAR *ptr;

        substr_beg = read_int_in_range(colonpos + 2, &ptr, 0, len);
        if (*ptr == L',')
            substr_end = read_int_in_range(ptr + 1, &ptr, substr_beg, len);
        else
            substr_end = len;
        if (*ptr == L'\0')
            return WCMD_strsubstW(start, endOfVar + 1, &thisVarContents[substr_beg], substr_end - substr_beg);
        /* error, remove enclosing % pair (in place) */
        memmove(start, start + 1, (endOfVar - start - 1) * sizeof(WCHAR));
        return WCMD_strsubstW(endOfVar - 1, endOfVar + 1, NULL, 0);
    /* search and replace manipulation */
    } else {
      WCHAR *equalspos = wcschr(colonpos, L'=');
      WCHAR *replacewith = equalspos+1;
      WCHAR *found       = NULL;
      WCHAR *searchIn;
      WCHAR *searchFor;
      WCHAR *ret;

      if (equalspos == NULL) return start+1;
      s = xstrdupW(endOfVar + 1);

      *equalspos = 0x00;

      /* Since we need to be case insensitive, copy the 2 buffers */
      searchIn  = xstrdupW(thisVarContents);
      CharUpperBuffW(searchIn, lstrlenW(thisVarContents));
      searchFor = xstrdupW(colonpos + 1);
      CharUpperBuffW(searchFor, lstrlenW(colonpos+1));

      /* Handle wildcard case */
      if (*(colonpos+1) == '*') {
        /* Search for string to replace */
        found = wcsstr(searchIn, searchFor+1);

        if (found) {
          /* Do replacement */
          lstrcpyW(start, replacewith);
          lstrcatW(start, thisVarContents + (found-searchIn) + lstrlenW(searchFor+1));
          ret = start + wcslen(start);
          lstrcatW(start, s);
        } else {
          /* Copy as is */
          lstrcpyW(start, thisVarContents);
          ret = start + wcslen(start);
          lstrcatW(start, s);
        }
      } else {
        /* Loop replacing all instances */
        WCHAR *lastFound = searchIn;
        WCHAR *outputposn = start;

        *start = 0x00;
        while ((found = wcsstr(lastFound, searchFor))) {
            lstrcpynW(outputposn,
                    thisVarContents + (lastFound-searchIn),
                    (found - lastFound)+1);
            outputposn  = outputposn + (found - lastFound);
            lstrcatW(outputposn, replacewith);
            outputposn = outputposn + lstrlenW(replacewith);
            lastFound = found + lstrlenW(searchFor);
        }
        lstrcatW(outputposn,
                thisVarContents + (lastFound-searchIn));
        ret = outputposn + wcslen(outputposn);
        lstrcatW(outputposn, s);
      }
      free(s);
      free(searchIn);
      free(searchFor);
      return ret;
    }
}

/*****************************************************************************
 * Expand the command. Native expands lines from batch programs as they are
 * read in and not again, except for 'for' variable substitution.
 * eg. As evidence, "echo %1 && shift && echo %1" or "echo %%path%%"
 * atExecute is TRUE when the expansion is occurring as the command is executed
 * rather than at parse time, i.e. delayed expansion and for loops need to be
 * processed
 */
void handleExpansion(WCHAR *cmd, BOOL atExecute)
{
    /* For commands in a context (batch program):
     *   Expand environment variables in a batch file %{0-9} first
     *   including support for any ~ modifiers
     * Additionally:
     *   Expand the DATE, TIME, CD, RANDOM and ERRORLEVEL special
     *   names allowing environment variable overrides
     * NOTE: To support the %PATH:xxx% syntax, also perform
     *   manual expansion of environment variables here
     */

    WCHAR *p = cmd;
    int   i;
    BOOL delayed = atExecute ? delayedsubst : FALSE;
    WCHAR *delayedp = NULL;
    WCHAR  startchar = '%';
    WCHAR *normalp;

    /* Display the FOR variables in effect */
    for (i = 0; i < ARRAY_SIZE(forloopcontext->variable); i++)
    {
        if (forloopcontext->variable[i])
        {
            TRACE("FOR variable context: %s = '%s'\n",
                  debugstr_for_var((WCHAR)i), wine_dbgstr_w(forloopcontext->variable[i]));
        }
    }

    for (;;)
    {
        /* Find the next environment variable delimiter */
        normalp = wcschr(p, '%');
        if (delayed) delayedp = wcschr(p, '!');
        if (!normalp) p = delayedp;
        else if (!delayedp) p = normalp;
        else p = min(p,delayedp);
        if (!p) break;
        startchar = *p;

        WINE_TRACE("Translate command:%s %d (at: %s)\n",
                   wine_dbgstr_w(cmd), atExecute, wine_dbgstr_w(p));

        /* handle consecutive % or ! */
        if ((!atExecute || startchar == L'!') && p[1] == startchar)
        {
            if (WCMD_is_in_context(NULL)) WCMD_strsubstW(p, p + 1, NULL, 0);
            if (!WCMD_is_in_context(NULL) || startchar == L'%') p++;
            /* Replace %~ modifications if in batch program */
        }
        else if (p[1] == L'~' && p[2] && !iswspace(p[2]))
        {
            WCMD_HandleTildeModifiers(&p, atExecute);
            p++;

        }
        /* Handle ref to current context command */
        else if (!atExecute && WCMD_is_in_context(NULL) && startchar == L'%' && ((p[1] >= L'0' && p[1] <= L'9') || p[1] == L'*'))
        {
            const WCHAR *start;
            if (!WCMD_split_command_get_positional_argument(&context->split_command, p[1], &start)) start = NULL;
            p = WCMD_strsubstW(p, p + 2, start, -1);
        }
        else
        {
            if (startchar == L'%' && for_var_is_valid(p[1]) && forloopcontext->variable[p[1]])
            {
                /* Replace the 2 characters, % and for variable character */
                p = WCMD_strsubstW(p, p + 2, forloopcontext->variable[p[1]], -1);
            }
            else if (!atExecute || startchar == L'!')
            {
                BOOL first = p == cmd;
                /* env var delimited by % have been expanded at parse time, but there could still be
                 * loop variables nested inside env var delimited by !
                 */
                if (startchar == L'!')
                {
                    WCHAR *ptr;
                    for (ptr = p + 1; *ptr && *ptr != startchar; ptr++)
                        if (*ptr == L'%' && for_var_is_valid(ptr[1]) && forloopcontext->variable[ptr[1]]) {
                            /* Replace the 2 characters, % and for variable character */
                            ptr = WCMD_strsubstW(ptr, ptr + 2, forloopcontext->variable[ptr[1]], -1);
                        }
                }
                p = WCMD_expand_envvar(p);
                /* FIXME: maybe this more likely calls for a specific handling of first arg? */
                if (WCMD_is_in_context(NULL) && startchar == L'!' && first)
                {
                    WCHAR *last;
                    for (last = p; *last == startchar; last++) {}
                    p = WCMD_strsubstW(p, last, NULL, 0);
                }
                /* In a FOR loop, see if this is the variable to replace */
            }
            else
            { /* Ignore %'s on second pass of batch program */
                p++;
            }
        }
    }
}

/*******************************************************************
 * WCMD_parse - parse a command into parameters and qualifiers.
 *
 *	On exit, all qualifiers are concatenated into q, the first string
 *	not beginning with "/" is in p1 and the
 *	second in p2. Any subsequent non-qualifier strings are lost.
 *	Parameters in quotes are handled.
 */
static void WCMD_parse (const WCHAR *s, WCHAR *q, WCHAR *p1, WCHAR *p2)
{
  int p = 0;

  *q = *p1 = *p2 = '\0';
  while (TRUE) {
    switch (*s) {
      case '/':
        *q++ = *s++;
	while ((*s != '\0') && (*s != ' ') && *s != '/') {
	  *q++ = towupper (*s++);
	}
        *q = '\0';
	break;
      case ' ':
      case '\t':
	s++;
	break;
      case '"':
	s++;
	while ((*s != '\0') && (*s != '"')) {
	  if (p == 0) *p1++ = *s++;
	  else if (p == 1) *p2++ = *s++;
	  else s++;
	}
        if (p == 0) *p1 = '\0';
        if (p == 1) *p2 = '\0';
        p++;
	if (*s == '"') s++;
	break;
      case '\0':
        return;
      default:
	while ((*s != '\0') && (*s != ' ') && (*s != '\t')
               && (*s != '=')  && (*s != ',') ) {
	  if (p == 0) *p1++ = *s++;
	  else if (p == 1) *p2++ = *s++;
	  else s++;
	}
        /* Skip concurrent parms */
	while ((*s == ' ') || (*s == '\t') || (*s == '=')  || (*s == ',') ) s++;

        if (p == 0) *p1 = '\0';
        if (p == 1) *p2 = '\0';
	p++;
    }
  }
}

void WCMD_expand(const WCHAR *src, WCHAR *dst)
{
    wcscpy(dst, src);
    handleExpansion(dst, FALSE);
    WCMD_parse(dst, quals, param1, param2);
}

/* ============================== */
/*  Data structures for commands  */
/* ============================== */

static void redirection_dispose_list(CMD_REDIRECTION *redir)
{
    while (redir)
    {
        CMD_REDIRECTION *next = redir->next;
        free(redir);
        redir = next;
    }
}

static CMD_REDIRECTION *redirection_create_file(enum CMD_REDIRECTION_KIND kind, unsigned fd, const WCHAR *file)
{
    size_t len = (file ? wcslen(file) : 0) + 1;
    CMD_REDIRECTION *redir = xalloc(offsetof(CMD_REDIRECTION, file[len]));

    redir->kind = kind;
    redir->fd = fd;
    if (file)
        memcpy(redir->file, file, len * sizeof(WCHAR));
    else
        redir->file[0] = L'\0';
    redir->next = NULL;

    return redir;
}

static CMD_REDIRECTION *redirection_create_clone(unsigned fd, unsigned fd_clone)
{
    CMD_REDIRECTION *redir = xalloc(sizeof(*redir));

    redir->kind = REDIR_WRITE_CLONE;
    redir->fd = fd;
    redir->clone = fd_clone;
    redir->next = NULL;

    return redir;
}

static const char *debugstr_redirection(const CMD_REDIRECTION *redir)
{
    switch (redir->kind)
    {
    case REDIR_READ_FROM:
        return wine_dbg_sprintf("%u< (%ls)", redir->fd, redir->file);
    case REDIR_WRITE_TO:
        return wine_dbg_sprintf("%u> (%ls)", redir->fd, redir->file);
    case REDIR_WRITE_APPEND:
       return wine_dbg_sprintf("%u>> (%ls)", redir->fd, redir->file);
    case REDIR_WRITE_CLONE:
        return wine_dbg_sprintf("%u>&%u", redir->fd, redir->clone);
    default:
        return "-^-";
    }
}

static WCHAR *command_create(const WCHAR *ptr, size_t len)
{
    WCHAR *command = xalloc((len + 1) * sizeof(WCHAR));
    memcpy(command, ptr, len * sizeof(WCHAR));
    command[len] = L'\0';
    return command;
}

static void for_control_dispose(CMD_FOR_CONTROL *for_ctrl)
{
    free((void*)for_ctrl->set);
    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILE_SET:
        free((void*)for_ctrl->delims);
        free((void*)for_ctrl->tokens);
        break;
    case CMD_FOR_FILETREE:
        free((void*)for_ctrl->root_dir);
        break;
    default:
        break;
    }
}

const char *debugstr_for_control(const CMD_FOR_CONTROL *for_ctrl)
{
    static const char* for_ctrl_strings[] = {"tree", "file", "numbers"};
    const char *flags, *options;

    if (for_ctrl->operator >= ARRAY_SIZE(for_ctrl_strings))
    {
        FIXME("Unexpected operator\n");
        return wine_dbg_sprintf("<<%u>>", for_ctrl->operator);
    }

    if (for_ctrl->flags)
        flags = wine_dbg_sprintf("flags=%s%s%s ",
                                 (for_ctrl->flags & CMD_FOR_FLAG_TREE_RECURSE) ? "~recurse" : "",
                                 (for_ctrl->flags & CMD_FOR_FLAG_TREE_INCLUDE_FILES) ? "~+files" : "",
                                 (for_ctrl->flags & CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES) ? "~+dirs" : "");
    else
        flags = "";
    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILETREE:
        options = wine_dbg_sprintf("root=(%ls) ", for_ctrl->root_dir);
        break;
    case CMD_FOR_FILE_SET:
        {
            WCHAR eol_buf[4] = {L'\'', for_ctrl->eol, L'\'', L'\0'};
            const WCHAR *eol = for_ctrl->eol ? eol_buf : L"<nul>";
            options = wine_dbg_sprintf("eol=%ls skip=%d use_backq=%c delims=%s tokens=%s ",
                                       eol, for_ctrl->num_lines_to_skip, for_ctrl->use_backq ? 'Y' : 'N',
                                       wine_dbgstr_w(for_ctrl->delims), wine_dbgstr_w(for_ctrl->tokens));
        }
        break;
    default:
        options = "";
        break;
    }
    return wine_dbg_sprintf("[FOR] %s %s%s%s (%ls)",
                            for_ctrl_strings[for_ctrl->operator], flags, options,
                            debugstr_for_var(for_ctrl->variable_index), for_ctrl->set);
}

static void for_control_create(enum for_control_operator for_op, unsigned flags, const WCHAR *options, unsigned varidx, CMD_FOR_CONTROL *for_ctrl)
{
    for_ctrl->operator = for_op;
    for_ctrl->flags = flags;
    for_ctrl->variable_index = varidx;
    for_ctrl->set = NULL;
    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILETREE:
        for_ctrl->root_dir = options && *options ? WCMD_dup_unquoted(options, wcslen(options)) : NULL;
        break;
    default:
        break;
    }
}

static void for_control_create_fileset(unsigned flags, unsigned varidx, WCHAR eol, int num_lines_to_skip, BOOL use_backq,
                                       const WCHAR *delims, const WCHAR *tokens,
                                       CMD_FOR_CONTROL *for_ctrl)
{
    for_ctrl->operator = CMD_FOR_FILE_SET;
    for_ctrl->flags = flags;
    for_ctrl->variable_index = varidx;
    for_ctrl->set = NULL;

    for_ctrl->eol = eol;
    for_ctrl->use_backq = use_backq;
    for_ctrl->num_lines_to_skip = num_lines_to_skip;
    for_ctrl->delims = delims;
    for_ctrl->tokens = tokens;
}

static void for_control_append_set(CMD_FOR_CONTROL *for_ctrl, const WCHAR *set)
{
    if (for_ctrl->set)
    {
        for_ctrl->set = xrealloc((void*)for_ctrl->set,
                                 (wcslen(for_ctrl->set) + 1 + wcslen(set) + 1) * sizeof(WCHAR));
        wcscat((WCHAR*)for_ctrl->set, L" ");
        wcscat((WCHAR*)for_ctrl->set, set);
    }
    else
        for_ctrl->set = xstrdupW(set);
}

void if_condition_dispose(CMD_IF_CONDITION *cond)
{
    switch (cond->op)
    {
    case CMD_IF_ERRORLEVEL:
    case CMD_IF_EXIST:
    case CMD_IF_DEFINED:
        free((void*)cond->operand);
        break;
    case CMD_IF_BINOP_EQUAL:
    case CMD_IF_BINOP_LSS:
    case CMD_IF_BINOP_LEQ:
    case CMD_IF_BINOP_EQU:
    case CMD_IF_BINOP_NEQ:
    case CMD_IF_BINOP_GEQ:
    case CMD_IF_BINOP_GTR:
        free((void*)cond->left);
        free((void*)cond->right);
        break;
    }
}

static BOOL if_condition_parse(WCHAR *start, WCHAR **end, CMD_IF_CONDITION *cond)
{
    struct word_iterator iterator;

    if (cond) memset(cond, 0, sizeof(*cond));
    if (!WCMD_word_iterator_advance(WCMD_word_iterator_init(&iterator, start, STANDARD_DELIMS, WORD_WITH_OPT)))
        return FALSE;
    /* /I is the only option supported */
    if (!wcsicmp(iterator.raw_argument, L"/I"))
    {
        if (cond) cond->case_insensitive = 1;
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
    }
    if (!wcsicmp(iterator.raw_argument, L"NOT"))
    {
        if (cond) cond->negated = 1;
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
    }
    if (!wcsicmp(iterator.raw_argument, L"errorlevel"))
    {
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
        if (cond) cond->op = CMD_IF_ERRORLEVEL;
        if (cond) cond->operand = xstrdupW(iterator.raw_argument);
    }
    else if (!wcsicmp(iterator.raw_argument, L"exist"))
    {
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
        if (cond) cond->op = CMD_IF_EXIST;
        if (cond) cond->operand = xstrdupW(iterator.unquoted_argument);
    }
    else if (!wcsicmp(iterator.raw_argument, L"defined"))
    {
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
        if (cond) cond->op = CMD_IF_DEFINED;
        if (cond) cond->operand = xstrdupW(iterator.raw_argument);
    }
    else /* comparison operation */
    {
        if (cond) cond->left = xstrdupW(iterator.raw_argument);

        /* Note: '==' can't be returned by WCMD_word_iterator since '=' is a separator, so do it by hand */
        start = WCMD_skip_leading_spaces((WCHAR*)&iterator.from[iterator.position + iterator.length]);
        if (start[0] == L'=' && start[1] == L'=')
        {
            iterator.position = start - iterator.from;
            iterator.length = 2; /* == */
            if (cond) cond->op = CMD_IF_BINOP_EQUAL;
        }
        else
        {
            static struct
            {
                const WCHAR *name;
                enum cond_operator binop;
            }
            allowed_operators[] = {{L"lss", CMD_IF_BINOP_LSS},
                                   {L"leq", CMD_IF_BINOP_LEQ},
                                   {L"equ", CMD_IF_BINOP_EQU},
                                   {L"neq", CMD_IF_BINOP_NEQ},
                                   {L"geq", CMD_IF_BINOP_GEQ},
                                   {L"gtr", CMD_IF_BINOP_GTR},
            };
            int i;

            if (WCMD_word_iterator_advance(&iterator))
            {
                for (i = 0; i < ARRAY_SIZE(allowed_operators); i++)
                    if (!wcsicmp(iterator.raw_argument, allowed_operators[i].name)) break;
            }
            else
                i = ARRAY_SIZE(allowed_operators);
            if (i == ARRAY_SIZE(allowed_operators))
            {
                if (cond) free((void*)cond->left);
                goto failure;
            }
            if (cond) cond->op = allowed_operators[i].binop;
        }

        if (!WCMD_word_iterator_advance(&iterator))
        {
            if (cond) free((void*)cond->left);
            goto failure;
        }
        if (cond) cond->right = xstrdupW(iterator.raw_argument);
    }
    /* check all remaning args are present, and compute pointer to end of condition */
    if (end)
    {
        if (!WCMD_word_iterator_advance(&iterator)) goto failure;
        *end = (WCHAR*)&iterator.from[iterator.position];
    }
    return TRUE;
failure:
    WCMD_word_iterator_dispose(&iterator);
    return FALSE;
}

static const char *debugstr_if_condition(const CMD_IF_CONDITION *cond)
{
    const char *header = wine_dbg_sprintf("{{%s%s", cond->negated ? "not " : "", cond->case_insensitive ? "nocase " : "");

    switch (cond->op)
    {
    case CMD_IF_ERRORLEVEL:   return wine_dbg_sprintf("%serrorlevel %ls}}", header, cond->operand);
    case CMD_IF_EXIST:        return wine_dbg_sprintf("%sexist %ls}}", header, cond->operand);
    case CMD_IF_DEFINED:      return wine_dbg_sprintf("%sdefined %ls}}", header, cond->operand);
    case CMD_IF_BINOP_EQUAL:  return wine_dbg_sprintf("%s%ls == %ls}}", header, cond->left, cond->right);

    case CMD_IF_BINOP_LSS:    return wine_dbg_sprintf("%s%ls LSS %ls}}", header, cond->left, cond->right);
    case CMD_IF_BINOP_LEQ:    return wine_dbg_sprintf("%s%ls LEQ %ls}}", header, cond->left, cond->right);
    case CMD_IF_BINOP_EQU:    return wine_dbg_sprintf("%s%ls EQU %ls}}", header, cond->left, cond->right);
    case CMD_IF_BINOP_NEQ:    return wine_dbg_sprintf("%s%ls NEQ %ls}}", header, cond->left, cond->right);
    case CMD_IF_BINOP_GEQ:    return wine_dbg_sprintf("%s%ls GEQ %ls}}", header, cond->left, cond->right);
    case CMD_IF_BINOP_GTR:    return wine_dbg_sprintf("%s%ls GTR %ls}}", header, cond->left, cond->right);
    default:
        FIXME("Unexpected condition operator %u\n", cond->op);
        return "{{}}";
    }
}

/***************************************************************************
 * node_dispose_tree
 *
 * Frees the storage held for a parsed command line
 * - This is not done in the process_commands, as eventually the current
 *   pointer will be modified within the commands, and hence a single free
 *   routine is simpler
 */
void node_dispose_tree(CMD_NODE *node)
{
    /* Loop through the commands, freeing them one by one */
    if (!node) return;
    switch (node->op)
    {
    case CMD_SINGLE:
        free(node->command);
        break;
    case CMD_CONCAT:
    case CMD_PIPE:
    case CMD_ONFAILURE:
    case CMD_ONSUCCESS:
        node_dispose_tree(node->left);
        node_dispose_tree(node->right);
        break;
    case CMD_IF:
        if_condition_dispose(&node->condition);
        node_dispose_tree(node->then_block);
        node_dispose_tree(node->else_block);
        break;
    case CMD_FOR:
        for_control_dispose(&node->for_ctrl);
        node_dispose_tree(node->do_block);
        break;
    case CMD_BLOCK:
        node_dispose_tree(node->block);
        break;
    }
    redirection_dispose_list(node->redirects);
    free(node);
}

static CMD_NODE *node_create_single(WCHAR *c, BOOL do_echo)
{
    CMD_NODE *new = xalloc(sizeof(CMD_NODE));

    new->op = CMD_SINGLE;
    new->command = c;
    new->redirects = NULL;
    new->do_echo = do_echo;

    return new;
}

static CMD_NODE *node_create_binary(CMD_OPERATOR op, CMD_NODE *l, CMD_NODE *r)
{
    CMD_NODE *new = xalloc(sizeof(CMD_NODE));

    new->op = op;
    new->left = l;
    new->right = r;
    new->redirects = NULL;
    new->do_echo = TRUE; /* always TRUE */

    return new;
}

static CMD_NODE *node_create_if(CMD_IF_CONDITION *cond, CMD_NODE *then_block, CMD_NODE *else_block, BOOL do_echo)
{
    CMD_NODE *new = xalloc(sizeof(CMD_NODE));

    new->op = CMD_IF;
    new->condition = *cond;
    new->then_block = then_block;
    new->else_block = else_block;
    new->redirects = NULL;
    new->do_echo = do_echo;

    return new;
}

static CMD_NODE *node_create_for(CMD_FOR_CONTROL *for_ctrl, CMD_NODE *do_block, BOOL do_echo)
{
    CMD_NODE *new = xalloc(sizeof(CMD_NODE));

    new->op = CMD_FOR;
    new->for_ctrl = *for_ctrl;
    new->do_block = do_block;
    new->redirects = NULL;
    new->do_echo = do_echo;

    return new;
}

static CMD_NODE *node_create_block(CMD_NODE *block, BOOL do_echo)
{
    CMD_NODE *new = xalloc(sizeof(CMD_NODE));

    new->op = CMD_BLOCK;
    new->block = block;
    new->redirects = NULL;
    new->do_echo = do_echo;

    return new;
}

static void init_msvcrt_io_block(STARTUPINFOW* st)
{
    STARTUPINFOW st_p;
    /* fetch the parent MSVCRT info block if any, so that the child can use the
     * same handles as its grand-father
     */
    st_p.cb = sizeof(STARTUPINFOW);
    GetStartupInfoW(&st_p);
    st->cbReserved2 = st_p.cbReserved2;
    st->lpReserved2 = st_p.lpReserved2;
    if (st_p.cbReserved2 && st_p.lpReserved2)
    {
        unsigned num = *(unsigned*)st_p.lpReserved2;
        char* flags;
        HANDLE* handles;
        BYTE *ptr;
        size_t sz;

        /* Override the entries for fd 0,1,2 if we happened
         * to change those std handles (this depends on the way cmd sets
         * its new input & output handles)
         */
        sz = max(sizeof(unsigned) + (sizeof(char) + sizeof(HANDLE)) * 3, st_p.cbReserved2);
        ptr = xalloc(sz);
        flags = (char*)(ptr + sizeof(unsigned));
        handles = (HANDLE*)(flags + num * sizeof(char));

        memcpy(ptr, st_p.lpReserved2, st_p.cbReserved2);
        st->cbReserved2 = sz;
        st->lpReserved2 = ptr;

#define WX_OPEN 0x01    /* see dlls/msvcrt/file.c */
        if (num <= 0 || (flags[0] & WX_OPEN))
        {
            handles[0] = GetStdHandle(STD_INPUT_HANDLE);
            flags[0] |= WX_OPEN;
        }
        if (num <= 1 || (flags[1] & WX_OPEN))
        {
            handles[1] = GetStdHandle(STD_OUTPUT_HANDLE);
            flags[1] |= WX_OPEN;
        }
        if (num <= 2 || (flags[2] & WX_OPEN))
        {
            handles[2] = GetStdHandle(STD_ERROR_HANDLE);
            flags[2] |= WX_OPEN;
        }
#undef WX_OPEN
    }
}

/* Attempt to open a file at a known path. */
static RETURN_CODE spawn_external_full_path(const WCHAR *file, WCHAR *full_cmdline, HANDLE *handle, BOOL *cui_subsystem)
{
    STARTUPINFOW si = {.cb = sizeof(si)};
    DWORD console;
    WCHAR exe_path[MAX_PATH];
    PROCESS_INFORMATION pi;
    SHFILEINFOW psfi;
    BOOL ret;

    TRACE("%s\n", debugstr_w(file));

    if ((INT_PTR)FindExecutableW(file, NULL, exe_path) < 32)
        console = 0;
    else
        console = SHGetFileInfoW(exe_path, 0, &psfi, sizeof(psfi), SHGFI_EXETYPE);

    init_msvcrt_io_block(&si);
    if (console && !HIWORD(console))
        SetConsoleMode( GetStdHandle(STD_OUTPUT_HANDLE), orig_console_mode );
    ret = CreateProcessW(file, full_cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    free(si.lpReserved2);

    if (ret)
    {
        CloseHandle(pi.hThread);
        *handle = pi.hProcess;
    }
    else
    {
        SHELLEXECUTEINFOW sei = {.cbSize = sizeof(sei)};
        WCHAR *start;
        size_t length;

        /* file contains full path to file to execute, while full_cmdline can contain a relative path
         * extract all arguments after filename in full_cmdline
         */
        if (!WCMD_next_word(full_cmdline, EXECUTABLE_DELIMS, &start, &length, FALSE) ||
            !WCMD_next_word(start, STANDARD_DELIMS, &start, &length, FALSE))
            return ERROR_INVALID_FUNCTION;

        /* FIXME: when the file extension is not registered,
         * native cmd does popup a dialog box to register an app for this extension.
         * Also, ShellExecuteW returns before the dialog box is closed.
         * Moreover, on Wine, displaying a dialog box without a message loop
         * (in cmd.exe) blocks the dialog.
         * So, until the above bits are solved, don't display any dialog box.
         */
        sei.fMask = SEE_MASK_NO_CONSOLE | SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
        sei.lpFile = file;
        sei.lpParameters = start + length;
        sei.nShow = SW_SHOWNORMAL;

        ret = ShellExecuteExW(&sei);

        if (ret && (INT_PTR)sei.hInstApp >= 32)
        {
            *handle = sei.hProcess;
        }
        else
        {
            errorlevel = GetLastError();
            return ERROR_INVALID_FUNCTION;
        }
    }

    if (cui_subsystem) *cui_subsystem = console && !HIWORD(console);
    return NO_ERROR;
}

RETURN_CODE WCMD_run_external_full_path(const WCHAR *file, WCHAR *full_cmdline)
{
    HANDLE handle;
    BOOL waitable;
    DWORD exit_code;

    if (spawn_external_full_path(file, full_cmdline, &handle, &waitable) == NO_ERROR)
    {
        if (context || waitable)
            WaitForSingleObject(handle, INFINITE);
        GetExitCodeProcess(handle, &exit_code);
        errorlevel = (exit_code == STILL_ACTIVE) ? NO_ERROR : exit_code;

        CloseHandle(handle);
    }
    return errorlevel;
}

static RETURN_CODE run_command_file(const WCHAR *file, WCHAR *full_cmdline)
{
    RETURN_CODE return_code;
    BOOL prev_echo_mode = echo_mode;

    return_code = WCMD_call_batch(file, full_cmdline);

    if (!context)
        echo_mode = prev_echo_mode;
    return return_code;
}

struct search_command
{
    WCHAR path[MAX_PATH];
    BOOL has_path; /* if input has path part (ie cannot be a builtin command) */
    BOOL has_extension; /* if extension was given to input */
    BOOL is_command_file; /* when has_path is set, tells whether its a command file, or an external executable */
    int cmd_index; /* potential index to builtin command */
    size_t end_command; /* offset in passed command string where command ends (followed by optional separator and then arguments) */
};

static BOOL search_in_pathext(WCHAR *path)
{
    static struct
    {
        unsigned short offset; /* into cached_data */
        unsigned short length;
    } *cached_pathext;
    static WCHAR *cached_data;
    static unsigned cached_count;
    WCHAR pathext[MAX_PATH];
    WIN32_FIND_DATAW find;
    WCHAR *pos;
    HANDLE h;
    unsigned efound;
    DWORD len;

    len = GetEnvironmentVariableW(L"PATHEXT", pathext, ARRAY_SIZE(pathext));
    if (len == 0 || len >= ARRAY_SIZE(pathext))
        wcscpy(pathext, L".bat;.com;.cmd;.exe");
    /* erase cache if PATHEXT has changed */
    if (cached_data && wcscmp(cached_data, pathext))
    {
        free(cached_pathext);
        cached_pathext = NULL;
        free(cached_data);
        cached_data = NULL;
        cached_count = 0;
    }
    /* (re)create cache if needed */
    if (!cached_pathext)
    {
        size_t c;
        WCHAR *p, *n;

        cached_data = xstrdupW(pathext);
        for (p = cached_data, c = 1; (p = wcschr(p, L';')) != NULL; c++, p++) {}
        cached_pathext = xalloc(sizeof(cached_pathext[0]) * c);
        cached_count = c;
        for (c = 0, p = cached_data; (n = wcschr(p, L';')) != NULL; c++, p = n + 1)
        {
            cached_pathext[c].offset = p - cached_data;
            cached_pathext[c].length = n - p;
        }
        cached_pathext[c].offset = p - cached_data;
        cached_pathext[c].length = wcslen(p);
    }

    pos = &path[wcslen(path)]; /* Pos = end of name */
    wcscpy(pos, L".*");
    efound = cached_count;
    if ((h = FindFirstFileW(path, &find)) != INVALID_HANDLE_VALUE)
    {
        do
        {
            WCHAR *last;
            size_t basefound_len;
            unsigned i;

            if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (!(last = wcsrchr(find.cFileName, L'.'))) continue;
            basefound_len = last - find.cFileName;
            /* skip foo.bar.exe when looking for foo.exe */
            if (pos < path + basefound_len || wcsnicmp(pos - basefound_len, find.cFileName, basefound_len))
                continue;
            for (i = 0; i < efound; i++)
                if (!wcsnicmp(last, cached_data + cached_pathext[i].offset, cached_pathext[i].length) &&
                    !last[cached_pathext[i].length])
                    efound = i;
        } while (FindNextFileW(h, &find));
        FindClose(h);
    }
    if (efound == cached_count) return FALSE;

    memcpy(pos, cached_data + cached_pathext[efound].offset, cached_pathext[efound].length * sizeof(WCHAR));
    pos[cached_pathext[efound].length] = L'\0';
    return TRUE;
}

static RETURN_CODE search_command(const WCHAR *command, struct search_command *sc, BOOL fast)
{
    WCHAR  temp[MAX_PATH];
    WCHAR  pathtosearch[MAXSTRING];
    WCHAR *pathposn;
    WCHAR  stemofsearch[MAX_PATH];    /* maximum allowed executable name is
                                         MAX_PATH, including null character */
    WCHAR *lastSlash;
    WCHAR *firstParam;
    WCHAR *end_command;
    size_t length;
    DWORD  len;
    const WCHAR *p;

    sc->has_path = sc->has_extension = sc->is_command_file = FALSE;
    sc->cmd_index = WCMD_EXIT + 1;
    sc->end_command = 0;

    if (!command[0])
    {
        sc->path[0] = L'\0';
        return NO_ERROR;
    }
    for (p = command; *p && IsCharAlphaW(*p); p++) {}
    if (p > command && (!*p || wcschr(L" \t+./(;=:", *p)))
    {
        for (sc->cmd_index = 0; sc->cmd_index <= WCMD_EXIT; sc->cmd_index++)
            if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT,
                               command, p - command, inbuilt[sc->cmd_index], -1) == CSTR_EQUAL)
                break;
    }
    if (command[1] == L':' && (!command[2] || iswspace(command[2])))
    {
        sc->cmd_index = WCMD_CHGDRIVE;
        fast = TRUE;
    }

    if (fast && sc->cmd_index <= WCMD_EXIT && command[wcslen(inbuilt[sc->cmd_index])] != L'.')
    {
        sc->path[0] = L'\0';
        sc->end_command = p - command;
        return RETURN_CODE_CANT_LAUNCH;
    }
    if (!WCMD_next_word(command, EXECUTABLE_DELIMS, &end_command, &length, FALSE))
        return ERROR_INVALID_FUNCTION;
    firstParam = WCMD_dup_unquoted(end_command, length);
    end_command += length;

    /* Calculate the search path and stem to search for */
    if (wcspbrk(firstParam, L"/\\:") == NULL)
    {
        /* No explicit path given, search path */
        wcscpy(pathtosearch, L".;");
        len = GetEnvironmentVariableW(L"PATH", &pathtosearch[2], ARRAY_SIZE(pathtosearch)-2);
        if (len == 0 || len >= ARRAY_SIZE(pathtosearch) - 2)
            wcscpy(pathtosearch, L".");
        sc->has_extension = wcschr(firstParam, L'.') != NULL;
        if (wcslen(firstParam) >= MAX_PATH)
        {
            WCMD_output_asis_stderr(WCMD_LoadMessage(WCMD_LINETOOLONG));
            return ERROR_INVALID_FUNCTION;
        }

        wcscpy(stemofsearch, firstParam);
        sc->has_path = FALSE;
    }
    else
    {
        /* Convert eg. ..\fred to include a directory by removing file part */
        if (!WCMD_get_fullpath(firstParam, ARRAY_SIZE(pathtosearch), pathtosearch, NULL))
        {
            free(firstParam);
            return ERROR_INVALID_FUNCTION;
        }
        lastSlash = wcsrchr(pathtosearch, L'\\');
        sc->has_extension = wcschr(lastSlash ? lastSlash + 1 : firstParam, L'.') != NULL;
        /* A quoted command line can be longer than any path */
        if (wcslen(lastSlash ? lastSlash + 1 : firstParam) >= ARRAY_SIZE(stemofsearch))
            return ERROR_FILENAME_EXCED_RANGE;
        wcscpy(stemofsearch, lastSlash ? lastSlash + 1 : firstParam);

        /* Reduce pathtosearch to a path with trailing '\' to support c:\a.bat and
           c:\windows\a.bat syntax                                                 */
        if (lastSlash) *(lastSlash + 1) = L'\0';
        if (wcslen(pathtosearch) >= ARRAY_SIZE(sc->path))
            return ERROR_FILENAME_EXCED_RANGE;
        sc->has_path = TRUE;
    }

    free(firstParam);
    /* Loop through the search path, dir by dir */
    pathposn = pathtosearch;
    WINE_TRACE("Searching in '%s' for '%s'\n", wine_dbgstr_w(pathtosearch),
               wine_dbgstr_w(stemofsearch));
    while (pathposn)
    {
        int    length            = 0;
        WCHAR *pos               = NULL;
        BOOL   found             = FALSE;
        BOOL   inside_quotes     = FALSE;

        sc->path[0] = L'\0';

        if (sc->has_path)
        {
            wcscpy(sc->path, pathposn);
            pathposn = NULL;
        }
        else
        {
            /* Work on the next directory on the search path */
            pos = pathposn;
            while ((inside_quotes || *pos != ';') && *pos != 0)
            {
                if (*pos == '"')
                    inside_quotes = !inside_quotes;
                pos++;
            }

            if (*pos)  /* Reached semicolon */
            {
                if (pos - pathposn >= ARRAY_SIZE(sc->path))
                {
                    /* An element of PATH longer than a path can be: skip it */
                    pathposn = pos+1;
                    continue;
                }
                memcpy(sc->path, pathposn, (pos-pathposn) * sizeof(WCHAR));
                sc->path[(pos-pathposn)] = 0x00;
                pathposn = pos+1;
            }
            else       /* Reached string end */
            {
                if (wcslen(pathposn) >= ARRAY_SIZE(sc->path)) break;
                wcscpy(sc->path, pathposn);
                pathposn = NULL;
            }

            /* Remove quotes */
            length = wcslen(sc->path);
            if (length && sc->path[length - 1] == L'"')
                sc->path[length - 1] = 0;

            if (*sc->path != L'"')
                wcscpy(temp, sc->path);
            else
                wcscpy(temp, sc->path + 1);

            /* When temp is an empty string, skip over it. This needs
               to be done before the expansion, because WCMD_get_fullpath
               fails when given an empty string                         */
            if (*temp == L'\0')
                continue;

            /* Since you can have eg. ..\.. on the path, need to expand
               to full information                                      */
            if (!WCMD_get_fullpath(temp, ARRAY_SIZE(sc->path), sc->path, NULL))
                return ERROR_INVALID_FUNCTION;
        }

        if (wcslen(sc->path) + 1 + wcslen(stemofsearch) >= ARRAY_SIZE(sc->path))
            return ERROR_INVALID_FUNCTION;

        /* 1. If extension supplied, see if that file exists */
        wcscat(sc->path, L"\\");
        wcscat(sc->path, stemofsearch);

        if (sc->has_extension)
        {
            DWORD attribs = GetFileAttributesW(sc->path);
            found = attribs != INVALID_FILE_ATTRIBUTES && !(attribs & FILE_ATTRIBUTE_DIRECTORY);
        }
        /* if foo.bat was given but not found, try to match foo.bat.bat (or any valid ext) */
        if (!found) found = search_in_pathext(sc->path);
        if (found)
        {
            const WCHAR *ext = wcsrchr(sc->path, '.');
            sc->is_command_file = ext && (!wcsicmp(ext, L".bat") || !wcsicmp(ext, L".cmd"));
            sc->end_command = end_command - command;
            return NO_ERROR;
        }
    }
    return RETURN_CODE_CANT_LAUNCH;
}

BOOL WCMD_split_command_build(const WCHAR *from, struct split_command *split_command)
{
    struct search_command sc;
    WCHAR *st;
    size_t command_len, length;
    int i;

    split_command->num_arguments = 1;
    split_command->command = from;
    split_command->arguments = xalloc(sizeof(split_command->arguments[0]));
    for (; *from && wcschr(STANDARD_DELIMS, *from) != NULL; from++) {}
    split_command->arguments[0].start_pos = from - split_command->command;

    if (*from == L':')
    {
        command_len = 0;
        while (from[command_len] && !wcschr(STANDARD_DELIMS, from[command_len])) command_len++;
        /* FIXME: not sure we shall report the label name for %0 in that case */
    }
    else if (search_command(from, &sc, TRUE) == RETURN_CODE_CANT_LAUNCH && sc.cmd_index > WCMD_EXIT)
    {
        if (!WCMD_next_word(from, STANDARD_DELIMS, &st, &length, FALSE) || st != from)
            return FALSE;
        command_len = st + length - from;
    }
    else
        command_len = sc.end_command;

    split_command->arguments[0].length = command_len;
    for (from += command_len; WCMD_next_word(from, STANDARD_DELIMS, &st, &length, FALSE); from = st + length)
    {
        split_command->arguments = xrealloc(split_command->arguments, (split_command->num_arguments + 1) * sizeof(split_command->arguments[0]));
        split_command->arguments[split_command->num_arguments].start_pos = st - split_command->command;
        split_command->arguments[split_command->num_arguments].length = length;
        split_command->num_arguments++;
    }
    for (i = 0; i < split_command->num_arguments; i++)
    {
        split_command->arguments[i].raw_string = WCMD_dup(split_command->command + split_command->arguments[i].start_pos,
                                                           split_command->arguments[i].length);
        split_command->arguments[i].unquoted_string = WCMD_dup_unquoted(split_command->command + split_command->arguments[i].start_pos,
                                                                         split_command->arguments[i].length);
    }
    return TRUE;
}

void WCMD_split_command_dispose(struct split_command *split_command)
{
    int i;
    for (i = 0; i < split_command->num_arguments; i++)
    {
        free((WCHAR*)split_command->arguments[i].raw_string);
        free((WCHAR*)split_command->arguments[i].unquoted_string);
    }
    free(split_command->arguments);
}

BOOL WCMD_split_command_get_positional_argument(struct split_command *split_command, WCHAR arg_char, const WCHAR **start)
{
    if (arg_char == L'*')
    {
        *start = split_command->command + split_command->arguments[0].start_pos + split_command->arguments[0].length;
        /* only trailing white spaces are removed, other delims are kept
         * FIXME maybe the trailing white-spaces are better stored in arguments[0] ?
         */
        while (iswspace(**start)) (*start)++;
    }
    else
    {
        unsigned idx = arg_char - L'0';
        idx += context->shift_count[idx];
        if (idx >= split_command->num_arguments) return FALSE;
        *start = split_command->arguments[idx].raw_string;
    }
    return TRUE;
}

static DWORD std_index[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};

static void pop_std_redirections(HANDLE saved[3])
{
    unsigned int i;

    /* Restore old handles */
    for (i = 0; i < 3; i++)
    {
        if (saved[i] != GetStdHandle(std_index[i]))
        {
            if (std_index[i] == STD_OUTPUT_HANDLE)
                WCMD_output_flush();
            CloseHandle(GetStdHandle(std_index[i]));
            SetStdHandle(std_index[i], saved[i]);
        }
    }
}

static BOOL push_std_redirections(CMD_REDIRECTION *redir, HANDLE saved[3])
{
    static SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .lpSecurityDescriptor = NULL, .bInheritHandle = TRUE};
    WCHAR expanded_filename[MAXSTRING];
    HANDLE h;
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(std_index); i++)
        saved[i] = GetStdHandle(std_index[i]);
    for (; redir; redir = redir->next)
    {
        CMD_REDIRECTION *next;

        /* if we have several elements changing same std stream, only use last one */
        for (next = redir->next; next; next = next->next)
            if (redir->fd == next->fd) break;
        if (next) continue;
        switch (redir->kind)
        {
        case REDIR_READ_FROM:
            wcscpy(expanded_filename, redir->file);
            handleExpansion(expanded_filename, TRUE);
            h = CreateFileW(expanded_filename, GENERIC_READ, FILE_SHARE_READ,
                            &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE)
            {
                WARN("Failed to open (%s)\n", wine_dbgstr_w(expanded_filename));
                return FALSE;
            }
            TRACE("Open (%s) => %p\n", wine_dbgstr_w(expanded_filename), h);
            break;
        case REDIR_WRITE_TO:
        case REDIR_WRITE_APPEND:
            {
                DWORD disposition = redir->kind == REDIR_WRITE_TO ? CREATE_ALWAYS : OPEN_ALWAYS;
                wcscpy(expanded_filename, redir->file);
                handleExpansion(expanded_filename, TRUE);
                h = CreateFileW(expanded_filename, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                &sa, disposition, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h == INVALID_HANDLE_VALUE)
                {
                    WARN("Failed to open (%s)\n", wine_dbgstr_w(expanded_filename));
                    return FALSE;
                }
                TRACE("Open %u (%s) => %p\n", redir->fd, wine_dbgstr_w(expanded_filename), h);
                if (SetFilePointer(h, 0, NULL, FILE_END) == INVALID_SET_FILE_POINTER)
                    WCMD_print_error();
            }
            break;
        case REDIR_WRITE_CLONE:
            if (redir->clone > 2 || redir->clone == redir->fd)
            {
                WARN("Can't duplicate %d from %d\n", redir->fd, redir->clone);
                return FALSE;
            }
            if (!DuplicateHandle(GetCurrentProcess(),
                                 GetStdHandle(std_index[redir->clone]),
                                 GetCurrentProcess(),
                                 &h,
                                 0, TRUE, DUPLICATE_SAME_ACCESS))
            {
                WARN("Duplicating handle failed with gle %ld\n", GetLastError());
                return FALSE;
            }
            break;
        }
        if (redir->fd > 2)
            CloseHandle(h);
        else
        {
            if (std_index[redir->fd] == STD_OUTPUT_HANDLE) WCMD_output_flush();
            SetStdHandle(std_index[redir->fd], h);
        }
    }
    return TRUE;
}

RETURN_CODE WCMD_run_builtin_command(int cmd_index, WCHAR *cmd)
{
    size_t count = wcslen(inbuilt[cmd_index]);
    WCHAR *parms_start = WCMD_skip_leading_spaces(&cmd[count]);
    struct word_iterator iterator;
    RETURN_CODE return_code;

    WCMD_parse(parms_start, quals, param1, param2);
    TRACE("param1: %s, param2: %s\n", wine_dbgstr_w(param1), wine_dbgstr_w(param2));

    WCMD_word_iterator_init(&iterator, parms_start, STANDARD_DELIMS, WORD_WITH_OPT);
    while (WCMD_word_iterator_advance(&iterator))
    {
        if (iterator.is_an_option && !wcscmp(iterator.raw_argument, L"/?"))
        {
            /* this is a help request for a builtin (or external) program */
            WCMD_word_iterator_dispose(&iterator);
            WCMD_word_iterator_init(&iterator, inbuilt[cmd_index], STANDARD_DELIMS, WORD_WITH_OPT);
            cmd_index = WCMD_HELP;
            break;
        }
    }
    WCMD_word_iterator_reset(&iterator);

    switch (cmd_index)
    {
    case WCMD_CALL:
        return_code = WCMD_call(&cmd[count]);
        break;
    case WCMD_CD:
    case WCMD_CHDIR:
        return_code = WCMD_setshow_directory(&iterator);
        break;
    case WCMD_CLS:
        return_code = WCMD_clear_screen(&iterator);
        break;
    case WCMD_COPY:
        return_code = WCMD_copy(&iterator);
        break;
    case WCMD_DATE:
        return_code = WCMD_setshow_date();
	break;
    case WCMD_DEL:
    case WCMD_ERASE:
        return_code = WCMD_delete(&iterator);
        break;
    case WCMD_DIR:
        return_code = WCMD_directory(&iterator);
        break;
    case WCMD_ECHO:
        return_code = WCMD_echo(&cmd[count]);
        break;
    case WCMD_GOTO:
        return_code = WCMD_goto(&iterator);
        break;
    case WCMD_HELP:
        return_code = WCMD_give_help(&iterator);
        break;
    case WCMD_LABEL:
        return_code = WCMD_label();
        break;
    case WCMD_MD:
    case WCMD_MKDIR:
        return_code = WCMD_create_dir(&iterator);
        break;
    case WCMD_MOVE:
        return_code = WCMD_move();
        break;
    case WCMD_PATH:
        return_code = WCMD_setshow_path(parms_start);
        break;
    case WCMD_PAUSE:
        return_code = WCMD_pause();
        break;
    case WCMD_PROMPT:
        return_code = WCMD_setshow_prompt();
        break;
    case WCMD_REM:
        return_code = NO_ERROR;
        break;
    case WCMD_REN:
    case WCMD_RENAME:
        return_code = WCMD_rename();
	break;
    case WCMD_RD:
    case WCMD_RMDIR:
        return_code = WCMD_remove_dir(&iterator);
        break;
    case WCMD_SETLOCAL:
        return_code = WCMD_setlocal(&iterator);
        break;
    case WCMD_ENDLOCAL:
        return_code = WCMD_endlocal();
        break;
    case WCMD_SET:
        return_code = WCMD_setshow_env(parms_start);
        break;
    case WCMD_SHIFT:
        return_code = WCMD_shift(parms_start);
        break;
    case WCMD_START:
        return_code = WCMD_start(parms_start);
        break;
    case WCMD_TIME:
        return_code = WCMD_setshow_time();
        break;
    case WCMD_TITLE:
        return_code = WCMD_title(parms_start);
        break;
    case WCMD_TYPE:
        return_code = WCMD_type(&iterator);
        break;
    case WCMD_VER:
        return_code = WCMD_version();
        break;
    case WCMD_VERIFY:
        return_code = WCMD_verify();
        break;
    case WCMD_VOL:
        return_code = WCMD_volume();
        break;
    case WCMD_PUSHD:
        return_code = WCMD_pushd(&iterator);
        break;
    case WCMD_POPD:
        return_code = WCMD_popd(&iterator);
        break;
    case WCMD_ASSOC:
        return_code = WCMD_assoc(parms_start, TRUE);
        break;
    case WCMD_COLOR:
        return_code = WCMD_color();
        break;
    case WCMD_FTYPE:
        return_code = WCMD_assoc(parms_start, FALSE);
        break;
    case WCMD_MORE:
        return_code = WCMD_more(&iterator);
        break;
    case WCMD_CHOICE:
        return_code = WCMD_choice(&iterator);
        break;
    case WCMD_MKLINK:
        return_code = WCMD_mklink(&iterator);
        break;
    case WCMD_CHGDRIVE:
        return_code = WCMD_change_drive(cmd[0]);
        break;
    case WCMD_EXIT:
        return_code = WCMD_exit();
        break;
    default:
        FIXME("Shouldn't happen %d\n", cmd_index);
    case WCMD_FOR: /* can happen in 'call for...' and should fail */
    case WCMD_IF:
        return_code = RETURN_CODE_CANT_LAUNCH;
        break;
    }
    WCMD_word_iterator_dispose(&iterator);
    return return_code;
}

/*****************************************************************************
 * Process one command. If the command is EXIT this routine does not return.
 * We will recurse through here executing batch files.
 * Note: If call is used to a non-existing program, we reparse the line and
 *       try to run it as an internal command. 'retrycall' represents whether
 *       we are attempting this retry.
 */
static RETURN_CODE execute_single_command(const WCHAR *command)
{
    struct search_command sc;
    RETURN_CODE return_code;
    WCHAR *cmd;

    TRACE("command on entry:%s\n", wine_dbgstr_w(command));

    /* Move copy of the command onto the heap so it can be expanded */
    cmd = xalloc(MAXSTRING * sizeof(WCHAR));
    lstrcpyW(cmd, command);
    handleExpansion(cmd, TRUE);

    TRACE("Command: '%s'\n", wine_dbgstr_w(cmd));

    return_code = search_command(cmd, &sc, TRUE);
    if (return_code != NO_ERROR && sc.cmd_index == WCMD_EXIT + 1)
    {
        /* Not found anywhere - give up */
        WCMD_output_stderr(WCMD_LoadMessage(WCMD_NO_COMMAND_FOUND), cmd);

        /* If a command fails to launch, it sets errorlevel 9009 - which
         * does not seem to have any associated constant definition
         */
        errorlevel = RETURN_CODE_CANT_LAUNCH;
        return_code = ERROR_INVALID_FUNCTION;
    }
    else if (sc.cmd_index <= WCMD_EXIT && (return_code != NO_ERROR || (!sc.has_path && !sc.has_extension)))
        return_code = WCMD_run_builtin_command(sc.cmd_index, cmd);
    else
    {
        if (*sc.path)
        {
            if (sc.is_command_file)
            {
                return_code = run_command_file(sc.path, cmd);
                if (context)
                {
                    TRACE("Batch completed, but was not 'called' so skipping outer batch too\n");
                    context->file_position.QuadPart = WCMD_FILE_POSITION_EOF;
                    if (return_code == RETURN_CODE_ABORTED)
                        return_code = RETURN_CODE_EXITED;
                }
                else
                {
                    if (return_code == RETURN_CODE_ABORTED || return_code == RETURN_CODE_EXITED)
                        return_code = errorlevel;
                    else if (return_code == RETURN_CODE_GOTO)
                        return_code = NO_ERROR;
                    else if (return_code != NO_ERROR)
                        errorlevel = return_code;
                }
            }
            else
                return_code = WCMD_run_external_full_path(sc.path, cmd);
        }

    }
    free(cmd);
    return return_code;
}

RETURN_CODE WCMD_call_command(WCHAR *command)
{
  struct search_command sc;
  RETURN_CODE return_code;

  return_code = search_command(command, &sc, FALSE);
  if (return_code == NO_ERROR)
  {
      if (!*sc.path) return NO_ERROR;
      if (sc.is_command_file)
      {
          return_code = run_command_file(sc.path, command);
          if (WCMD_is_break(return_code))
              return_code = errorlevel;
          else if (return_code != NO_ERROR)
              errorlevel = return_code;
      }
      else
          return_code = WCMD_run_external_full_path(sc.path, command);
      return return_code;
  }

  if (sc.cmd_index <= WCMD_EXIT)
      return errorlevel = WCMD_run_builtin_command(sc.cmd_index, command);

  /* Not found anywhere - give up */
  WCMD_output_stderr(WCMD_LoadMessage(WCMD_NO_COMMAND_FOUND), command);

  /* If a command fails to launch, it sets errorlevel 9009 - which
   * does not seem to have any associated constant definition
   */
  errorlevel = RETURN_CODE_CANT_LAUNCH;
  return ERROR_INVALID_FUNCTION;
}

/*************************************************************************
 * WCMD_LoadMessage
 *    Load a string from the resource file, handling any error
 *    Returns string retrieved from resource file
 */
WCHAR *WCMD_LoadMessage(UINT id) {
    static WCHAR msg[2048];

    if (!LoadStringW(GetModuleHandleW(NULL), id, msg, ARRAY_SIZE(msg))) {
       WINE_FIXME("LoadString failed with %ld\n", GetLastError());
       lstrcpyW(msg, L"Failed!");
    }
    return msg;
}

static WCHAR *find_chr(WCHAR *in, WCHAR *last, const WCHAR *delims)
{
    for (; in < last; in++)
        if (wcschr(delims, *in)) return in;
    return NULL;
}

static WCHAR *for_fileset_option_split(WCHAR *from, const WCHAR* key)
{
    size_t len = wcslen(key);

    if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE | SORT_STRINGSORT,
                       from, len, key, len) != CSTR_EQUAL)
        return NULL;
    from += len;
    if (len && key[len - 1] == L'=')
        while (*from && *from != L' ' && *from != L'\t') from++;
    return from;
}

static CMD_FOR_CONTROL *for_control_parse(WCHAR *opts_var)
{
    CMD_FOR_CONTROL *for_ctrl;
    enum for_control_operator for_op;
    WCHAR mode = L' ', option;
    WCHAR *arg, *last;
    unsigned flags = 0;
    unsigned varidx;

    /* native allows two options only in the /D /R case, a repetition of the option
     * and prints an error otherwise
     */
    for (arg = opts_var; *arg != L'\0'; arg++)
    {
        arg = WCMD_skip_leading_spaces(arg);
        if (*arg != L'/') break;
        option = towupper(*++arg);
        if (mode != L' ' && (mode != L'D' || option != 'R') && mode != option)
            break;
        switch (option)
        {
        case L'R':
            if (mode == L'D')
            {
                mode = L'X';
                break;
            }
            /* fall thru */
        case L'D':
        case L'L':
        case L'F':
            mode = option;
            break;
        default:
            /* error unexpected 'arg' at this time */
            WARN("for qualifier '%c' unhandled\n", *arg);
            goto syntax_error;
        }
    }
    switch (mode)
    {
    case L' ':
        for_op = CMD_FOR_FILETREE;
        flags = CMD_FOR_FLAG_TREE_INCLUDE_FILES;
        break;
    case L'D':
        for_op = CMD_FOR_FILETREE;
        flags = CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES;
        break;
    case L'X':
        for_op = CMD_FOR_FILETREE;
        flags = CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES | CMD_FOR_FLAG_TREE_RECURSE;
        break;
    case L'R':
        for_op = CMD_FOR_FILETREE;
        flags = CMD_FOR_FLAG_TREE_INCLUDE_FILES | /*CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES | */CMD_FOR_FLAG_TREE_RECURSE;
        break;
    case L'L':
        for_op = CMD_FOR_NUMBERS;
        break;
    case L'F':
        for_op = CMD_FOR_FILE_SET;
        break;
    default:
        FIXME("Unexpected situation\n");
        return NULL;
    }
    arg = WCMD_skip_leading_spaces(arg);
    last = arg + wcslen(arg);
    while (arg < last && iswspace(last[-1])) last--;
    /* grab variable at end of string */
    if (arg + 2 > last || !for_var_is_valid(last[-1]) || last[-2] != L'%' || (last >= arg + 3 && !iswspace(last[-3])))
        return NULL;
    varidx = last[-1];
    /* NOTE: we need to handle commands like:
     * > FOR /F delim=^  %%i IN...
     * so we have to be careful about the handling of "^ " (which will be already translated into " " here)
     * and to discriminate between the delimiter before %<var> and potential trailing spaces before
     * FIXME: perhaps a better alternative would be to construct the array of words in command
     * at translation time and not afterwards like here.
     */
    last -= min(last - arg, 3);
    /* skip surrounding double-quotes */
    if (*arg == L'"')
    {
        while (arg < last && iswspace(last[-1])) last--;
        if (last > arg + 1 && last[-1] == L'"')
        {
            arg++;
            last--;
        }
    }
    *last = L'\0';
    if (mode != 'R' && mode != 'F' && last > arg) return NULL;
    TRACE("var %c\n", varidx);

    for_ctrl = xalloc(sizeof(*for_ctrl));
    if (for_op == CMD_FOR_FILE_SET)
    {
        WCHAR *p, *end;
        WCHAR eol = L'\0';
        int num_lines_to_skip = 0;
        BOOL use_backq = FALSE;
        WCHAR *delims = NULL, *tokens = NULL;

        for (p = arg; *(p = WCMD_skip_leading_spaces(p)); p = end)
        {
            /* Save End of line character (Ignore line if first token (based on delims) starts with it) */
            if ((end = for_fileset_option_split(p, L"eol=")))
            {
                /* assuming one char for eol marker */
                if (end != p + 5) goto syntax_error;
                eol = p[4];
            }
            /* Save number of lines to skip (Can be in base 10, hex (0x...) or octal (0xx) */
            else if ((end = for_fileset_option_split(p, L"skip=")))
            {
                WCHAR *nextchar;
                num_lines_to_skip = wcstoul(p + 5, &nextchar, 0);
                if (end != nextchar) goto syntax_error;
            }
            /* Save if usebackq semantics are in effect */
            else if ((end = for_fileset_option_split(p, L"usebackq")))
                use_backq = TRUE;
            /* Save the supplied delims */
            else if ((end = for_fileset_option_split(p, L"delims=")))
            {
                size_t copy_len;

                /* interpret space when last character of whole options string as part of delims= */
                if (end[0] && !end[1]) end++;
                copy_len = end - (p + 7) /* delims= */;
                delims = xalloc((copy_len + 1) * sizeof(WCHAR));
                memcpy(delims, p + 7, copy_len * sizeof(WCHAR));
                delims[copy_len] = L'\0';
            }
            /* Save the tokens being requested */
            else if ((end = for_fileset_option_split(p, L"tokens=")))
            {
                size_t copy_len;

                copy_len = end - (p + 7) /* tokens= */;
                tokens = xalloc((copy_len + 1) * sizeof(WCHAR));
                memcpy(tokens, p + 7, copy_len * sizeof(WCHAR));
                tokens[copy_len] = L'\0';
            }
            else
            {
                WARN("FOR option not found %ls\n", p);
                goto syntax_error;
            }
        }
        for_control_create_fileset(flags, varidx, eol, num_lines_to_skip, use_backq,
                                   delims ? delims : xstrdupW(L" \t"),
                                   tokens ? tokens : xstrdupW(L"1"), for_ctrl);
    }
    else
        for_control_create(for_op, flags, arg, varidx, for_ctrl);
    return for_ctrl;
syntax_error:
    WCMD_output_stderr(WCMD_LoadMessage(WCMD_SYNTAXERR));
    return NULL;
}

/* used to store additional information dedicated a given token */
union token_parameter
{
    WCHAR *command;
    CMD_REDIRECTION *redirection;
    void *none;
};

struct node_builder
{
    unsigned num;
    unsigned allocated;
    struct token
    {
        enum builder_token
        {
            TKN_EOF, TKN_EOL, TKN_REDIRECTION, TKN_NOECHO, TKN_FOR, TKN_IN, TKN_DO, TKN_IF, TKN_ELSE,
            TKN_OPENPAR, TKN_CLOSEPAR, TKN_AMP, TKN_BARBAR, TKN_AMPAMP, TKN_BAR, TKN_COMMAND,
        } token;
        union token_parameter parameter;
    } *stack;
    unsigned pos;
    unsigned opened_parenthesis;
};

static const char* debugstr_token(enum builder_token tkn, union token_parameter tkn_pmt)
{
    static const char *tokens[] = {"EOF", "EOL", "REDIR", "NOECHO", "FOR", "IN", "DO", "IF", "ELSE",
                                   "(", ")", "&", "||", "&&", "|", "CMD"};

    if (tkn >= ARRAY_SIZE(tokens)) return "<<<>>>";
    switch (tkn)
    {
    case TKN_COMMAND:     return wine_dbg_sprintf("%s {{%s}}", tokens[tkn], debugstr_w(tkn_pmt.command));
    case TKN_REDIRECTION: return wine_dbg_sprintf("%s {{%s}}", tokens[tkn], debugstr_redirection(tkn_pmt.redirection));
    default:              return wine_dbg_sprintf("%s", tokens[tkn]);
    }
}

static unsigned token_get_precedence(enum builder_token tkn)
{
    switch (tkn)
    {
    case TKN_EOL: return 5;
    case TKN_BAR: return 4;
    case TKN_AMPAMP: return 3;
    case TKN_BARBAR: return 2;
    case TKN_AMP: return 1;
    default: return 0;
    }
}

static void node_builder_init(struct node_builder *builder)
{
    memset(builder, 0, sizeof(*builder));
}

static void node_builder_dispose(struct node_builder *builder)
{
    free(builder->stack);
}

static void node_builder_push_token_parameter(struct node_builder *builder, enum builder_token tkn, union token_parameter pmt)
{
    if (builder->allocated <= builder->num)
    {
        unsigned sz = builder->allocated ? 2 * builder->allocated : 64;
        builder->stack = xrealloc(builder->stack, sz * sizeof(builder->stack[0]));
        builder->allocated = sz;
    }
    builder->stack[builder->num].token = tkn;
    builder->stack[builder->num].parameter = pmt;

    if (tkn == TKN_OPENPAR)
        builder->opened_parenthesis++;
    if (tkn == TKN_CLOSEPAR)
        builder->opened_parenthesis--;
    builder->num++;
}

static void node_builder_push_token(struct node_builder *builder, enum builder_token tkn)
{
    union token_parameter pmt = {.none = NULL};
    node_builder_push_token_parameter(builder, tkn, pmt);
}

static enum builder_token node_builder_peek_next_token(struct node_builder *builder, union token_parameter *pmt)
{
    enum builder_token tkn;

    if (builder->pos >= builder->num)
    {
        tkn = TKN_EOF;
        if (pmt) pmt->none = NULL;
    }
    else
    {
        tkn = builder->stack[builder->pos].token;
        if (pmt)
            *pmt = builder->stack[builder->pos].parameter;
    }
    return tkn;
}

static void node_builder_consume(struct node_builder *builder)
{
    builder->stack[builder->pos].parameter.none = NULL;
    builder->pos++;
}

static BOOL node_builder_expect_token(struct node_builder *builder, enum builder_token tkn)
{
    if (builder->pos >= builder->num || builder->stack[builder->pos].token != tkn)
        return FALSE;
    node_builder_consume(builder);
    return TRUE;
}

static enum builder_token node_builder_top(const struct node_builder *builder, unsigned d)
{
    return builder->num > d ? builder->stack[builder->num - (d + 1)].token : TKN_EOF;
}

static void redirection_list_append(CMD_REDIRECTION **redir, CMD_REDIRECTION *last)
{
    if (last)
    {
        for ( ; *redir; redir = &(*redir)->next) {}
        *redir = last;
    }
}

static BOOL node_builder_parse(struct node_builder *builder, unsigned precedence, CMD_NODE **result)
{
    CMD_REDIRECTION *redir = NULL;
    unsigned bogus_line;
    CMD_NODE *left = NULL, *right;
    CMD_FOR_CONTROL *for_ctrl = NULL;
    union token_parameter pmt;
    enum builder_token tkn;
    BOOL done = FALSE, do_echo = TRUE;

#define ERROR_IF(x) if (x) {bogus_line = __LINE__; goto error_handling;}
    do
    {
        tkn = node_builder_peek_next_token(builder, &pmt);
        TRACE("\t%u/%u) %s\n", builder->pos, builder->num, debugstr_token(tkn, pmt));

        switch (tkn)
        {
        case TKN_EOF:    /* always an error to read past end of tokens */
            ERROR_IF(TRUE);
            break;
        case TKN_EOL:
            done = TRUE;
            break;
        case TKN_NOECHO: /* should have already been handled */
            ERROR_IF(left);
            node_builder_consume(builder);
            do_echo = FALSE;
            break;
        case TKN_OPENPAR:
            ERROR_IF(left);
            node_builder_consume(builder);
            /* empty lines are allowed here */
            while ((tkn = node_builder_peek_next_token(builder, &pmt)) == TKN_EOL)
                node_builder_consume(builder);
            ERROR_IF(!node_builder_parse(builder, 0, &left));
            /* temp before using precedence in chaining */
            while ((tkn = node_builder_peek_next_token(builder, &pmt)) != TKN_CLOSEPAR)
            {
                ERROR_IF(tkn != TKN_EOL);
                node_builder_consume(builder);
                ERROR_IF(!node_builder_parse(builder, 0, &right));
                if (right)
                    left = node_create_binary(CMD_CONCAT, left, right);
            }
            node_builder_consume(builder);
            left = node_create_block(left, do_echo);
            /* if we had redirection before '(', add them up front */
            if (redir)
            {
                redirection_list_append(&redir, left->redirects);
                left->redirects = redir;
                redir = NULL;
            }
            /* just in case we're handling: "(if ...) > a"... to not trigger errors in TKN_REDIRECTION */
            while (node_builder_peek_next_token(builder, &pmt) == TKN_REDIRECTION)
            {
                redirection_list_append(&left->redirects, pmt.redirection);
                node_builder_consume(builder);
            }
            break;
            /* shouldn't appear here... error handling ? */
        case TKN_IN:
            /* following tokens act as a delimiter for inner context; return to upper */
        case TKN_CLOSEPAR:
        case TKN_ELSE:
        case TKN_DO:
            done = TRUE;
            break;
        case TKN_AMP:
            ERROR_IF(!left);
            if (!(done = token_get_precedence(tkn) <= precedence))
            {
                node_builder_consume(builder);
                if (node_builder_peek_next_token(builder, &pmt) == TKN_CLOSEPAR)
                {
                    done = TRUE;
                    break;
                }
                ERROR_IF(!node_builder_parse(builder, token_get_precedence(tkn), &right));
                if (right)
                    left = node_create_binary(CMD_CONCAT, left, right);
            }
            break;
        case TKN_AMPAMP:
            ERROR_IF(!left);
            if (!(done = token_get_precedence(tkn) <= precedence))
            {
                node_builder_consume(builder);
                ERROR_IF(!node_builder_parse(builder, token_get_precedence(tkn), &right));
                left = node_create_binary(CMD_ONSUCCESS, left, right);
            }
            break;
        case TKN_BAR:
            ERROR_IF(!left);
            if (!(done = token_get_precedence(tkn) <= precedence))
            {
                node_builder_consume(builder);
                ERROR_IF(!node_builder_parse(builder, token_get_precedence(tkn), &right));
                left = node_create_binary(CMD_PIPE, left, right);
            }
            break;
        case TKN_BARBAR:
            ERROR_IF(!left);
            if (!(done = token_get_precedence(tkn) <= precedence))
            {
                node_builder_consume(builder);
                ERROR_IF(!node_builder_parse(builder, token_get_precedence(tkn), &right));
                left = node_create_binary(CMD_ONFAILURE, left, right);
            }
            break;
        case TKN_COMMAND:
            ERROR_IF(left);
            left = node_create_single(pmt.command, do_echo);
            node_builder_consume(builder);
            left->redirects = redir;
            redir = NULL;
            do_echo = TRUE;
            break;
        case TKN_IF:
            ERROR_IF(left);
            ERROR_IF(redir);
            {
                CMD_IF_CONDITION cond;
                CMD_NODE *then_block;
                CMD_NODE *else_block;

                node_builder_consume(builder);
                tkn = node_builder_peek_next_token(builder, &pmt);
                ERROR_IF(tkn != TKN_COMMAND);
                if (!wcscmp(pmt.command, L"/?"))
                {
                    node_builder_consume(builder);
                    free(pmt.command);
                    left = node_create_single(command_create(L"help if", 7), do_echo);
                    break;
                }
                ERROR_IF(!if_condition_parse(pmt.command, NULL, &cond));
                free(pmt.command);
                node_builder_consume(builder);
                if (!node_builder_parse(builder, 0, &then_block))
                {
                    if_condition_dispose(&cond);
                    ERROR_IF(TRUE);
                }
                tkn = node_builder_peek_next_token(builder, NULL);
                if (tkn == TKN_ELSE)
                {
                    node_builder_consume(builder);
                    if (!node_builder_parse(builder, 0, &else_block))
                    {
                        if_condition_dispose(&cond);
                        node_dispose_tree(then_block);
                        ERROR_IF(TRUE);
                    }
                }
                else
                    else_block = NULL;
                left = node_create_if(&cond, then_block, else_block, do_echo);
            }
            break;
        case TKN_FOR:
            ERROR_IF(left);
            ERROR_IF(redir);
            {
                CMD_NODE *do_block;

                node_builder_consume(builder);
                tkn = node_builder_peek_next_token(builder, &pmt);
                ERROR_IF(tkn != TKN_COMMAND);
                if (!wcscmp(pmt.command, L"/?"))
                {
                    node_builder_consume(builder);
                    free(pmt.command);
                    left = node_create_single(command_create(L"help for", 8), do_echo);
                    break;
                }
                node_builder_consume(builder);
                for_ctrl = for_control_parse(pmt.command);
                free(pmt.command);
                ERROR_IF(for_ctrl == NULL);
                ERROR_IF(!node_builder_expect_token(builder, TKN_IN));
                ERROR_IF(!node_builder_expect_token(builder, TKN_OPENPAR));
                do
                {
                    tkn = node_builder_peek_next_token(builder, &pmt);
                    switch (tkn)
                    {
                    case TKN_COMMAND:
                        for_control_append_set(for_ctrl, pmt.command);
                        free(pmt.command);
                        break;
                    case TKN_EOL:
                    case TKN_CLOSEPAR:
                        break;
                    default:
                        ERROR_IF(TRUE);
                    }
                    node_builder_consume(builder);
                } while (tkn != TKN_CLOSEPAR);
                ERROR_IF(!node_builder_expect_token(builder, TKN_DO));
                ERROR_IF(!node_builder_parse(builder, 0, &do_block));
                if (!for_ctrl->set) for_control_append_set(for_ctrl, L"");
                left = node_create_for(for_ctrl, do_block, do_echo);
                for_ctrl = NULL;
            }
            break;
        case TKN_REDIRECTION:
            ERROR_IF(left && (left->op == CMD_IF || left->op == CMD_FOR));
            redirection_list_append(left ? &left->redirects : &redir, pmt.redirection);
            node_builder_consume(builder);
            break;
        }
    } while (!done);
#undef ERROR_IF
    *result = left;
    return TRUE;
error_handling:
    TRACE("Parser failed at line %u:token %s\n", bogus_line, debugstr_token(tkn, pmt));
    node_dispose_tree(left);
    redirection_dispose_list(redir);
    if (for_ctrl) for_control_dispose(for_ctrl);

    return FALSE;
}

static BOOL node_builder_generate(struct node_builder *builder, CMD_NODE **node)
{
    union token_parameter tkn_pmt;
    enum builder_token tkn;

    if (builder->opened_parenthesis)
    {
        TRACE("Brackets do not match, error out without executing.\n");
        WCMD_output_stderr(WCMD_LoadMessage(WCMD_BADPAREN));
    }
    else
    {
        if (!builder->num) /* line without tokens */
        {
            *node = NULL;
            return TRUE;
        }
        if (node_builder_parse(builder, 0, node) &&
            builder->pos + 1 >= builder->num) /* consumed all tokens? */
            return TRUE;
        /* print error on first unused token */
        if (builder->pos < builder->num)
        {
            WCHAR buffer[MAXSTRING];
            const WCHAR *tknstr;

            tkn = node_builder_peek_next_token(builder, &tkn_pmt);
            switch (tkn)
            {
            case TKN_COMMAND:
                tknstr = tkn_pmt.command;
                break;
            case TKN_EOF:
                tknstr = WCMD_LoadMessage(WCMD_ENDOFFILE);
                break;
            case TKN_EOL:
                tknstr = WCMD_LoadMessage(WCMD_ENDOFLINE);
                break;
            case TKN_REDIRECTION:
                MultiByteToWideChar(CP_ACP, 0, debugstr_redirection(tkn_pmt.redirection), -1, buffer, ARRAY_SIZE(buffer));
                tknstr = buffer;
                break;
            case TKN_AMP:
            case TKN_AMPAMP:
            case TKN_BAR:
            case TKN_BARBAR:
            case TKN_FOR:
            case TKN_IN:
            case TKN_DO:
            case TKN_IF:
            case TKN_ELSE:
            case TKN_OPENPAR:
            case TKN_CLOSEPAR:
                MultiByteToWideChar(CP_ACP, 0, debugstr_token(tkn, tkn_pmt), -1, buffer, ARRAY_SIZE(buffer));
                tknstr = buffer;
                break;
            default:
                FIXME("Unexpected situation\n");
                tknstr = L"";
                break;
            }
            WCMD_output_stderr(WCMD_LoadMessage(WCMD_BADTOKEN), tknstr);
        }
    }
    /* free remaining tokens */
    for (;;)
    {
        tkn = node_builder_peek_next_token(builder, &tkn_pmt);
        if (tkn == TKN_EOF) break;
        if (tkn == TKN_COMMAND) free(tkn_pmt.command);
        if (tkn == TKN_REDIRECTION) redirection_dispose_list(tkn_pmt.redirection);
        node_builder_consume(builder);
    }

    *node = NULL;
    return FALSE;
}

static void lexer_push_command(struct node_builder *builder,
                               WCHAR *command, int *commandLen,
                               WCHAR *redirs,  int *redirLen,
                               WCHAR **copyTo, int **copyToLen)
{
    union token_parameter tkn_pmt;

    /* push first all redirections */
    if (*redirLen)
    {
        WCHAR *pos;
        WCHAR *last = redirs + *redirLen;

        redirs[*redirLen] = 0;

        /* Create redirects, keeping order (eg "2>foo 1>&2") */
        for (pos = redirs; pos; )
        {
            WCHAR *p = find_chr(pos, last, L"<>");
            size_t filename_length;
            WCHAR *filename;

            if (!p) break;

            if (*p == L'<')
            {
                unsigned fd = 0;

                if (p > redirs && p[-1] >= L'0' && p[-1] <= L'9') fd = p[-1] - L'0';
                p++;
                if (*p == L'&' && (p[1] >= L'0' && p[1] <= L'9'))
                {
                    tkn_pmt.redirection = redirection_create_clone(fd, p[1] - L'0');
                    p++;
                }
                else
                {
                    filename = WCMD_next_word(p, STANDARD_DELIMS, &filename, &filename_length, FALSE) ?
                        WCMD_dup_unquoted(filename, filename_length) : NULL;
                    tkn_pmt.redirection = redirection_create_file(REDIR_READ_FROM, 0, filename);
                    free(filename);
                }
            }
            else
            {
                unsigned fd = 1;
                unsigned op = REDIR_WRITE_TO;

                if (p > redirs && p[-1] >= L'2' && p[-1] <= L'9') fd = p[-1] - L'0';
                if (*++p == L'>') {p++; op = REDIR_WRITE_APPEND;}
                if (*p == L'&' && (p[1] >= L'0' && p[1] <= L'9'))
                {
                    tkn_pmt.redirection = redirection_create_clone(fd, p[1] - '0');
                    p++;
                }
                else
                {
                    filename = WCMD_next_word(p, STANDARD_DELIMS, &filename, &filename_length, FALSE) ?
                        WCMD_dup_unquoted(filename, filename_length) : NULL;
                    tkn_pmt.redirection = redirection_create_file(op, fd, filename);
                    free(filename);
                }
            }
            pos = p + 1;
            node_builder_push_token_parameter(builder, TKN_REDIRECTION, tkn_pmt);
        }
    }
    if (*commandLen)
    {
        tkn_pmt.command = command_create(command, *commandLen);
        node_builder_push_token_parameter(builder, TKN_COMMAND, tkn_pmt);
    }
    /* Reset the lengths */
    *commandLen   = 0;
    *redirLen     = 0;
    *copyToLen    = commandLen;
    *copyTo       = command;
}

static WCHAR *fetch_next_line(BOOL first_line, WCHAR* buffer)
{
    BOOL ret;

    if (!context) /* interactive mode */
    {
        /* native does is this way... not symmetrical wrt. echo_mode */
        if (!first_line)
            WCMD_output_asis(WCMD_LoadMessage(WCMD_MOREPROMPT));
        else if (echo_mode)
            WCMD_show_prompt();
        ret = !!WCMD_fgets(buffer, MAXSTRING, GetStdHandle(STD_INPUT_HANDLE));
    }
    else if (context->batch_file) /* command file */
    {
        LARGE_INTEGER zeroli = {.QuadPart = 0};
        HANDLE h = CreateFileW(context->batch_file->path_name, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE)
        {
            SetLastError(ERROR_FILE_NOT_FOUND);
            WCMD_print_error();
            ret = FALSE;
        }
        else
        {
            ret = SetFilePointerEx(h, context->file_position, NULL, FILE_BEGIN) &&
                !!WCMD_fgets(buffer, MAXSTRING, h) &&
                SetFilePointerEx(h, zeroli, &context->file_position, FILE_CURRENT);
            CloseHandle(h);
        }
    }
    else  /* /c or /k string from command line */
    {
        if ((ret = (context->file_position.QuadPart == 0)))
        {
            wcscpy(buffer, context->split_command.command);
            context->file_position.QuadPart += wcslen(context->split_command.command) + 1;
        }
    }

    if (!ret)
    {
        buffer[0] = L'\0';
        return NULL;
    }

    /* Handle truncated input - issue warning */
    if (wcslen(buffer) == MAXSTRING - 1)
    {
        WCMD_output_asis_stderr(WCMD_LoadMessage(WCMD_TRUNCATEDLINE));
        WCMD_output_asis_stderr(buffer);
        WCMD_output_asis_stderr(L"\r\n");
    }
    /* Replace env vars if in a batch context */
    handleExpansion(buffer, FALSE);

    buffer = WCMD_skip_leading_spaces(buffer);
    return buffer;
}

struct command_rebuild
{
    WCHAR *buffer;
    size_t buffer_size;
    size_t pos;
};

struct rebuild_flags
{
    unsigned in_echo : 1,
             depth;
};

static BOOL rebuild_append(struct command_rebuild *rb, const WCHAR *toappend)
{
    size_t len = wcslen(toappend);
    if (rb->pos + len >= rb->buffer_size) return FALSE;
    wcscpy(rb->buffer + rb->pos, toappend);
    rb->pos += len;
    return TRUE;
}

static BOOL rebuild_expand_and_append(struct command_rebuild *rb, const WCHAR *toappend, BOOL expand, BOOL quotes)
{
    WCHAR output[MAXSTRING];
    if (expand)
    {
        if (wcslen(toappend) >= ARRAY_SIZE(output)) return FALSE;
        /* it would be better to expand in place in rb, but handleExpansion doesn't take a string size */
        wcscpy(output, toappend);
        handleExpansion(output, TRUE);
        toappend = output;
    }
    return (quotes ? rebuild_append(rb, L"\"") : TRUE) &&
        rebuild_append(rb, toappend) &&
        (quotes ? rebuild_append(rb, L"\"") : TRUE);
}

static BOOL rebuild_sprintf(struct command_rebuild *rb, const WCHAR *format, ...)
{
   int ret;
   va_list args;

   va_start( args, format );
   ret = vswprintf(rb->buffer + rb->pos, rb->buffer_size - rb->pos, format, args);
   va_end( args );
   if (ret < 0 || rb->pos + ret > rb->buffer_size) return FALSE;
   rb->pos += ret;
   return TRUE;
}

static BOOL rebuild_insert(struct command_rebuild *rb, unsigned pos, const WCHAR *toinsert)
{
    size_t len = wcslen(toinsert);
    if (rb->pos + len >= rb->buffer_size) return FALSE;
    if (pos > rb->pos) return FALSE;
    memmove(rb->buffer + pos + len, rb->buffer + pos, (rb->pos - pos + 1) * sizeof(WCHAR));
    memcpy(rb->buffer + pos, toinsert, len * sizeof(WCHAR));
    rb->pos += len;
    return TRUE;
}

static BOOL rebuild_append_redirection(struct command_rebuild *rb, const CMD_REDIRECTION *redir, BOOL expand)
{
    WCHAR number[2] = {L'0' + redir->fd, L'\0'};
    WCHAR clonestr[2] = {};
    const WCHAR *op;
    const WCHAR *dst = redir->file;

    switch (redir->kind)
    {
    case REDIR_READ_FROM:
        op = L"<";
        break;
    case REDIR_WRITE_TO:
        op = L">";
        break;
    case REDIR_WRITE_APPEND:
        op = L">>";
        break;
    case REDIR_WRITE_CLONE:
        op = L">&";
        clonestr[0] = L'0' + redir->clone;
        dst = clonestr;
        break;
    default: return FALSE;
    }
    return rebuild_append(rb, number) &&
        rebuild_append(rb, op) &&
        rebuild_expand_and_append(rb, dst, expand, dst == redir->file);
}

static BOOL rebuild_append_all_redirections(struct command_rebuild *rb, const CMD_NODE *node, BOOL expand)
{
    CMD_REDIRECTION *redir;
    BOOL ret = TRUE;

    for (redir = node->redirects; ret && redir != NULL; redir = redir->next)
    {
        if (rb->pos && !iswspace(rb->buffer[rb->pos - 1]))
            ret = ret && rebuild_append(rb, L" ");
        ret = ret && rebuild_append_redirection(rb, redir, expand);
    }
    return ret;
}

static BOOL rebuild_append_command(struct command_rebuild *rb, const CMD_NODE *node, struct rebuild_flags rbflags);

static BOOL rebuild_shall_echo(const CMD_NODE *node)
{
    if (!node->do_echo) return FALSE;
    switch (node->op)
    {
    case CMD_PIPE:
    case CMD_CONCAT:
    case CMD_ONFAILURE:
    case CMD_ONSUCCESS:
        return rebuild_shall_echo(node->left) && rebuild_shall_echo(node->right);
    default:
        return TRUE;
    }
}

static BOOL rebuild_command_binary(struct command_rebuild *rb, const CMD_NODE *node, struct rebuild_flags rbflags)
{
    const WCHAR *op_string;
    struct rebuild_flags new_rbflags = {.depth = rbflags.depth + 1, .in_echo = rbflags.in_echo};
    BOOL ret;

    switch (node->op)
    {
    case CMD_PIPE:       op_string = L"|";  break;
    case CMD_CONCAT:     op_string = L"&";  break;
    case CMD_ONFAILURE:  op_string = L"||"; break;
    case CMD_ONSUCCESS:  op_string = L"&&"; break;
    default: return FALSE;
    }

    ret = rebuild_append_command(rb, node->left, new_rbflags) &&
        ((node->left->op == CMD_SINGLE && node->op == CMD_CONCAT) ? rebuild_append(rb, L" ") : TRUE);
    if (!rbflags.in_echo || rebuild_shall_echo(node->left))
    {
        ret = ret && rebuild_append(rb, op_string);
        ret = ret && rebuild_append_command(rb, node->right, new_rbflags);
    }
    return ret;
}

static BOOL rebuild_command_if(struct command_rebuild *rb, const CMD_NODE *node, struct rebuild_flags rbflags)
{
    const WCHAR *unop = NULL, *binop = NULL;
    struct rebuild_flags new_rbflags = {.depth = rbflags.depth + 1, .in_echo = rbflags.in_echo};
    BOOL ret;

    ret = rebuild_append(rb, L"if ");
    if (node->condition.case_insensitive) ret = ret && rebuild_append(rb, L"/i ");
    if (node->condition.negated)          ret = ret && rebuild_append(rb, L"not ");

    switch (node->condition.op)
    {
    case CMD_IF_ERRORLEVEL:   unop = L"errorlevel "; break;
    case CMD_IF_EXIST:        unop = L"exist "; break;
    case CMD_IF_DEFINED:      unop = L"defined "; break;
    case CMD_IF_BINOP_EQUAL:  binop = L" == "; break;
    case CMD_IF_BINOP_LSS:    binop = L" LSS "; break;
    case CMD_IF_BINOP_LEQ:    binop = L" LEQ "; break;
    case CMD_IF_BINOP_EQU:    binop = L" EQU "; break;
    case CMD_IF_BINOP_NEQ:    binop = L" NEQ "; break;
    case CMD_IF_BINOP_GEQ:    binop = L" GEQ "; break;
    case CMD_IF_BINOP_GTR:    binop = L" GTR "; break;
    default:
        FIXME("Unexpected condition operator %u\n", node->condition.op);
        ret = FALSE;
        break;
    }
    if (unop)
    {
        ret = ret && rebuild_append(rb, unop);
        ret = ret && rebuild_expand_and_append(rb, node->condition.operand, rbflags.depth == 0, node->condition.op == CMD_IF_EXIST);
    }
    else if (binop)
    {
        ret = ret && rebuild_expand_and_append(rb, node->condition.left, rbflags.depth == 0, FALSE);
        ret = ret && rebuild_append(rb, binop);
        ret = ret && rebuild_expand_and_append(rb, node->condition.right, rbflags.depth == 0, FALSE);
    }
    else
        return FALSE;
    ret = ret && rebuild_append(rb, L" ");
    if (node->else_block)
    {
        ret = ret && rebuild_append(rb, L"(");
        ret = ret && rebuild_append_command(rb, node->then_block, new_rbflags);
        ret = ret && rebuild_append(rb, L" ) else ( ");
        ret = ret && rebuild_append_command(rb, node->else_block, new_rbflags);
        ret = ret && rebuild_append(rb, L" ) ");
    }
    else
        ret = ret && rebuild_append_command(rb, node->then_block, new_rbflags);

    return ret;
}

static const WCHAR *state_to_delim(int state)
{
    if (!state) return L"\"";
    return (state == 1) ? L"" : L",";
}

static BOOL rebuild_command_for(struct command_rebuild *rb, const CMD_NODE *node, struct rebuild_flags rbflags)
{
    const CMD_FOR_CONTROL *for_ctrl = &node->for_ctrl;
    struct rebuild_flags new_rflags = {.depth = rbflags.depth + 1, .in_echo = rbflags.in_echo};
    const WCHAR *opt = NULL;
    BOOL ret;

    ret = rebuild_append(rb, L"for ");

    /* append qualifiers (if needed) */
    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILETREE:
        switch (for_ctrl->flags)
        {
        case CMD_FOR_FLAG_TREE_INCLUDE_FILES: opt = L""; break;
        case CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES: opt = L"/D "; break;
        case CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES|CMD_FOR_FLAG_TREE_RECURSE: opt = L"/D/R "; break;
        case CMD_FOR_FLAG_TREE_INCLUDE_FILES|CMD_FOR_FLAG_TREE_RECURSE: opt = L"/R "; break;
        default: FIXME("Shouldn't happen\n"); break;
        }
        break;
    case CMD_FOR_NUMBERS: opt = L"/L "; break;
    case CMD_FOR_FILE_SET: opt = L"/F "; break;
    }
    if (opt)
        ret = ret && rebuild_append(rb, opt);

    /* append options (when needed) */
    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILETREE:
        if ((for_ctrl->flags & CMD_FOR_FLAG_TREE_RECURSE) && for_ctrl->root_dir)
            ret = ret && rebuild_expand_and_append(rb, for_ctrl->root_dir, rbflags.depth == 0, TRUE) &&
                rebuild_append(rb, L" ");
        break;
    case CMD_FOR_FILE_SET:
        {
            int state = 0;

            if (for_ctrl->eol != L'\0')
                ret = ret && rebuild_append(rb, state_to_delim(state++)) &&
                    rebuild_sprintf(rb, L"eol=%c", for_ctrl->eol);
            if (for_ctrl->num_lines_to_skip)
                ret = ret && rebuild_append(rb, state_to_delim(state++)) &&
                    rebuild_sprintf(rb, L"skip=%d", for_ctrl->num_lines_to_skip);
            if (for_ctrl->use_backq)
                ret = ret && rebuild_append(rb, state_to_delim(state++)) &&
                    rebuild_append(rb, L"useback");
            if (for_ctrl->delims[0])
                ret = ret && rebuild_append(rb, state_to_delim(state++)) &&
                    rebuild_sprintf(rb, L"delims=%s", for_ctrl->delims);
            if (for_ctrl->tokens[0])
                ret = ret && rebuild_append(rb, state_to_delim(state++)) &&
                    rebuild_sprintf(rb, L"tokens=%s", for_ctrl->tokens);
            if (state)
                ret = ret && rebuild_append(rb, L"\" ");
        }
        break;
    default:
        break;
    }

    /* append variable and the rest */
    ret = ret && rebuild_sprintf(rb, L"%%%c in (", for_ctrl->variable_index) &&
        rebuild_expand_and_append(rb, for_ctrl->set, rbflags.depth == 0, FALSE) &&
        rebuild_append(rb, L") do ") &&
        rebuild_append_command(rb, node->do_block, new_rflags);
    if (ret && node->do_block->op == CMD_SINGLE)
        ret = rebuild_append(rb, L" ");
    return ret;
}

static BOOL rebuild_append_command(struct command_rebuild *rb, const CMD_NODE *node, struct rebuild_flags rbflags)
{
    BOOL ret;

    if (!node->do_echo)
    {
        if (rbflags.in_echo) return TRUE;
        if (!rebuild_append(rb, L"@")) return FALSE;
    }
    switch (node->op)
    {
    case CMD_SINGLE:
        ret = rebuild_expand_and_append(rb, node->command, rbflags.depth == 0, FALSE);
        /* I don't know why Windows puts a space here but it does */
        /* Except for lines starting with 'echo.', 'echo:' or 'echo/'. Ask MS why */
        if (rbflags.in_echo &&
            (CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, node->command, 4, L"echo", 4) != CSTR_EQUAL ||
             node->command[4] == L'\0' ||
             wcschr(L".:/", node->command[4]) == NULL))
            rebuild_append(rb, L" ");
        break;
    case CMD_PIPE:
    case CMD_CONCAT:
    case CMD_ONFAILURE:
    case CMD_ONSUCCESS:
        ret = rebuild_command_binary(rb, node, rbflags);
        break;
    case CMD_IF:
        ret = rebuild_command_if(rb, node, rbflags);
        break;
    case CMD_FOR:
        ret = rebuild_command_for(rb, node, rbflags);
        break;
    case CMD_BLOCK:
        {
            struct rebuild_flags new_rbflags = {.depth = rbflags.depth = 1, .in_echo = rbflags.in_echo};
            ret = rebuild_append(rb, L"( ") &&
                rebuild_append_command(rb, node->block, new_rbflags) &&
                rebuild_append(rb, L" ) ");
        }
        break;
    default:
        FIXME("Shouldn't happen\n");
        ret = FALSE;
    }
    ret = ret && rebuild_append_all_redirections(rb, node, rbflags.depth == 0);

    return ret;
}

static BOOL lexer_can_accept_do(const struct node_builder *builder)
{
    unsigned d = 0;

    if (node_builder_top(builder, d++) != TKN_CLOSEPAR) return FALSE;
    while (node_builder_top(builder, d) == TKN_COMMAND || node_builder_top(builder, d) == TKN_EOL) d++;
    if (node_builder_top(builder, d++) != TKN_OPENPAR) return FALSE;
    return node_builder_top(builder, d) == TKN_IN;
}

static BOOL lexer_at_command_start(const struct node_builder *builder)
{
    int idx = 0;
    if (node_builder_top(builder, 0) == TKN_NOECHO) idx++;

    switch (node_builder_top(builder, idx))
    {
    case TKN_EOF:
    case TKN_EOL:
    case TKN_DO:
    case TKN_ELSE:
    case TKN_AMP:
    case TKN_AMPAMP:
    case TKN_BAR:
    case TKN_BARBAR:   return TRUE;
    case TKN_OPENPAR:  return node_builder_top(builder, idx + 1) != TKN_IN;
    case TKN_COMMAND:  return node_builder_top(builder, idx + 1) == TKN_IF;
    default:           return FALSE;
    }
}

static WCHAR *lexer_strip_for_command_start(struct node_builder *builder, WCHAR *string)
{
    BOOL do_echo = TRUE;
    while (*string == L' ' || *string == L'\t' || *string == L'@')
    {
        if (*string == L'@') do_echo = FALSE;
        string++;
    }
    if (!do_echo) node_builder_push_token(builder, TKN_NOECHO);

    return string;
}

static BOOL lexer_white_space_only(const WCHAR *string, int len)
{
    int i;

    for (i = 0; i < len; i++)
        if (!iswspace(string[i])) return FALSE;
    return TRUE;
}

/***************************************************************************
 * WCMD_ReadAndParseLine
 *
 *   Either uses supplied input or
 *     Reads a file from the handle, and then...
 *   Parse the text buffer, splitting into separate commands
 *     - unquoted && strings split 2 commands but the 2nd is flagged as
 *            following an &&
 *     - ( as the first character just ups the bracket depth
 *     - unquoted ) when bracket depth > 0 terminates a bracket and
 *            adds a CMD_LIST structure with null command
 *     - Anything else gets put into the command string (including
 *            redirects)
 */
enum read_parse_line WCMD_ReadAndParseLine(CMD_NODE **output)
{
    WCHAR    *curPos;
    WCHAR     curString[MAXSTRING];
    int       curStringLen = 0;
    WCHAR     curRedirs[MAXSTRING];
    int       curRedirsLen = 0;
    WCHAR    *curCopyTo;
    int      *curLen;
    static WCHAR    *extraSpace = NULL;  /* Deliberately never freed */
    struct node_builder builder;
    BOOL      ret;

    *output = NULL;
    /* Allocate working space for a command read from keyboard, file etc */
    if (!extraSpace)
        extraSpace = xalloc((MAXSTRING + 1) * sizeof(WCHAR));

    if (!(curPos = fetch_next_line(TRUE, extraSpace)))
        return RPL_EOF;

    TRACE("About to parse line (%s)\n", wine_dbgstr_w(extraSpace));

    node_builder_init(&builder);

    /* Start with an empty string, copying to the command string */
    curStringLen = 0;
    curRedirsLen = 0;
    curCopyTo    = curString;
    curLen       = &curStringLen;

    curPos = lexer_strip_for_command_start(&builder, curPos);
    /* Parse every character on the line being processed */
    for (;;) {
      /* Debugging AID:
      WINE_TRACE("Looking at '%c' (len:%d)\n", *curPos, *curLen);
      */

      /* Prevent overflow caused by the caret escape char */
      if (*curLen >= MAXSTRING) {
        WINE_ERR("Overflow detected in command\n");
        return RPL_SYNTAXERROR;
      }

      /* If we have reached the end, add this command into the list
         Do not add command to list if escape char ^ was last */
      if (*curPos == L'\0') {
          /* Add an entry to the command list */
          lexer_push_command(&builder, curString, &curStringLen,
                             curRedirs, &curRedirsLen,
                             &curCopyTo, &curLen);
          node_builder_push_token(&builder, TKN_EOL);

          /* If we have reached the end of the string, see if bracketing is outstanding */
          if (builder.opened_parenthesis > 0 && (curPos = fetch_next_line(FALSE, extraSpace)))
          {
              TRACE("Need to read more data as outstanding brackets or carets\n");
          }
          else break;
      }

      /* Certain commands need special handling */
      if (curStringLen == 0 && curCopyTo == curString) {
        if (lexer_at_command_start(&builder) && !*(curPos = lexer_strip_for_command_start(&builder, curPos)))
            continue;
        /* If command starts with 'rem ' or identifies a label, use whole line */
        if (WCMD_keyword_ws_found(L"rem", curPos) || *curPos == L':') {
            size_t line_len = wcslen(curPos);
            memcpy(curString, curPos, (line_len + 1) * sizeof(WCHAR));
            curPos += line_len;
            curStringLen += line_len;
            curRedirsLen = 0; /* even '>foo rem' doesn't touch foo */
            lexer_push_command(&builder, curString, &curStringLen,
                             curRedirs, &curRedirsLen,
                             &curCopyTo, &curLen);
            continue;
        } else if (WCMD_keyword_ws_found(L"for", curPos)) {
          node_builder_push_token(&builder, TKN_FOR);

          curPos = WCMD_skip_leading_spaces(curPos + 3); /* "for */
        /* If command starts with 'if ' or 'else ', handle ('s mid line. We should ensure this
           is only true in the command portion of the IF statement, but this
           should suffice for now.
           To be able to handle ('s in the condition part take as much as evaluate_if_condition
           would take and skip parsing it here. */
        } else if (lexer_at_command_start(&builder) && WCMD_keyword_ws_found(L"if", curPos)) {
          WCHAR *command;

          node_builder_push_token(&builder, TKN_IF);

          curPos = WCMD_skip_leading_spaces(curPos + 2); /* "if" */
          if (if_condition_parse(curPos, &command, NULL))
          {
              int if_condition_len = command - curPos;
              TRACE("p: %s, command: %s, if_condition_len: %d\n",
                    wine_dbgstr_w(curPos), wine_dbgstr_w(command), if_condition_len);
              memcpy(&curCopyTo[*curLen], curPos, if_condition_len * sizeof(WCHAR));
              (*curLen) += if_condition_len;
              curPos += if_condition_len;

              /* FIXME we do parsing twice of condition (once here, second time in node_builder_parse) */
              lexer_push_command(&builder, curString, &curStringLen,
                                 curRedirs, &curRedirsLen,
                                 &curCopyTo, &curLen);

          }
          continue;
        } else if (WCMD_keyword_ws_found(L"else", curPos)) {
          node_builder_push_token(&builder, TKN_ELSE);

          curPos = WCMD_skip_leading_spaces(curPos + 4 /* else */);
          continue;

        /* In a for loop, the DO command will follow a close bracket followed by
           whitespace, followed by DO, ie closeBracket inserts a NULL entry, curLen
           is then 0, and all whitespace is skipped                                */
        } else if (lexer_can_accept_do(&builder) && WCMD_keyword_ws_found(L"do", curPos)) {

          WINE_TRACE("Found 'DO '\n");

          node_builder_push_token(&builder, TKN_DO);
          curPos = WCMD_skip_leading_spaces(curPos + 2 /* do */);
          continue;
        }
      } else if (curCopyTo == curString) {

        /* Special handling for the 'FOR' command */
          if (node_builder_top(&builder, 0) == TKN_FOR) {
          WINE_TRACE("Found 'FOR ', comparing next parm: '%s'\n", wine_dbgstr_w(curPos));

          if (WCMD_keyword_ws_found(L"in", curPos)) {
            WINE_TRACE("Found 'IN '\n");

            lexer_push_command(&builder, curString, &curStringLen,
                               curRedirs, &curRedirsLen,
                               &curCopyTo, &curLen);
            node_builder_push_token(&builder, TKN_IN);
            curPos = WCMD_skip_leading_spaces(curPos + 2 /* in */);
            continue;
          }
        }
      }

      switch (*curPos) {

      case L'=': /* drop through - ignore token delimiters at the start of a command */
      case L',': /* drop through - ignore token delimiters at the start of a command */
      case L'\t':/* drop through - ignore token delimiters at the start of a command */
      case L' ':
          /* If finishing off a redirect, add a whitespace delimiter */
          if (curCopyTo == curRedirs) {
              curCopyTo[(*curLen)++] = L' ';
              curCopyTo = curString;
              curLen = &curStringLen;
          }
          if (*curLen > 0)
              curCopyTo[(*curLen)++] = *curPos;
          break;

      case L'>': /* drop through - handle redirect chars the same */
      case L'<':
          /* Make a redirect start here */
          curCopyTo = curRedirs;
          curLen = &curRedirsLen;

          /* See if 1>, 2> etc, in which case we have some patching up
             to do (provided there's a preceding whitespace, and enough
             chars read so far) */
          if (curStringLen && curPos[-1] >= L'1' && curPos[-1] <= L'9' &&
              (curStringLen == 1 || iswspace(curPos[-2])))
          {
              curStringLen--;
              curString[curStringLen] = L'\0';
              curCopyTo[(*curLen)++] = curPos[-1];
          }

          curCopyTo[(*curLen)++] = *curPos;

          /* If a redirect is immediately followed by '&' (ie. 2>&1) then
             do not process that ampersand as an AND operator */
          if ((*curPos == L'>' || *curPos == L'<') && curPos[1] == L'&')
          {
              curCopyTo[(*curLen)++] = curPos[1];
              curPos++;
          }
          /* advance until start of filename */
          while (iswspace(curPos[1]) || curPos[1] == L',' || curPos[1] == L'=')
          {
              curCopyTo[(*curLen)++] = curPos[1];
              curPos++;
          }
          break;

      case L'|': /* Pipe character only if not || */
          lexer_push_command(&builder, curString, &curStringLen,
                             curRedirs, &curRedirsLen,
                             &curCopyTo, &curLen);

          if (curPos[1] == L'|') {
              curPos++; /* Skip other | */
              node_builder_push_token(&builder, TKN_BARBAR);
          } else {
              node_builder_push_token(&builder, TKN_BAR);
          }
          break;

      case L'"':
          /* copy all chars between a pair of " */
          curCopyTo[(*curLen)++] = *curPos;
          while (curPos[1])
          {
              curCopyTo[(*curLen)++] = *++curPos;
              if (*curPos == L'"') break;
          }
          break;

      case L'(': /* If a '(' is the first non whitespace in a command portion
                   ie start of line or just after &&, then we read until an
                   unquoted ) is found                                       */

          /* In a FOR loop, an unquoted '(' may occur straight after
             IN or DO
             In an IF statement just handle it regardless as we don't
             parse the operands
             In an ELSE statement, only allow it straight away after
             the ELSE and whitespace
          */
          if ((lexer_at_command_start(&builder) || node_builder_top(&builder, 0) == TKN_IN) &&
              lexer_white_space_only(curString, curStringLen)) {
              node_builder_push_token(&builder, TKN_OPENPAR);
          } else {
              curCopyTo[(*curLen)++] = *curPos;
          }
          break;

      case L'^': /* If we reach the end of the input, we need to wait for more */
          if (curPos[1] == L'\0') {
              TRACE("Caret found at end of line\n");
              extraSpace[0] = L'^';
              if (!fetch_next_line(FALSE, extraSpace + 1))
                  break;
              if (!extraSpace[1]) /* empty line */
              {
                  extraSpace[1] = L'\r';
                  if (!fetch_next_line(FALSE, extraSpace + 2))
                      break;
              }
              curPos = extraSpace;
              break;
          }
          curPos++;
          curCopyTo[(*curLen)++] = *curPos;
          break;

      case L'&':
          /* Add an entry to the command list */
          lexer_push_command(&builder, curString, &curStringLen,
                             curRedirs, &curRedirsLen,
                             &curCopyTo, &curLen);

          if (*(curPos+1) == L'&') {
              curPos++; /* Skip other & */
              node_builder_push_token(&builder, TKN_AMPAMP);
          } else {
              node_builder_push_token(&builder, TKN_AMP);
          }
          break;

      case L')':
          if (builder.opened_parenthesis > 0) {
              /* Add the current command if there is one */
              lexer_push_command(&builder, curString, &curStringLen,
                                 curRedirs, &curRedirsLen,
                                 &curCopyTo, &curLen);
              node_builder_push_token(&builder, TKN_CLOSEPAR);
          } else if (curStringLen == 0 && curCopyTo == curString) {
              /* unmatched closing ')': silently skip rest of line */
              curPos += wcslen(curPos) - 1;
          } else {
              curCopyTo[(*curLen)++] = *curPos;
          }
          break;
      default:
          curCopyTo[(*curLen)++] = *curPos;
      }

      curPos++;
    }

    ret = node_builder_generate(&builder, output);
    node_builder_dispose(&builder);

    return ret ? RPL_SUCCESS : RPL_SYNTAXERROR;
}

static BOOL if_condition_evaluate(CMD_IF_CONDITION *cond, int *test)
{
    WCHAR expanded_left[MAXSTRING];
    WCHAR expanded_right[MAXSTRING];
    int (WINAPI *cmp)(const WCHAR*, const WCHAR*) = cond->case_insensitive ? lstrcmpiW : lstrcmpW;

    TRACE("About to evaluate condition %s\n", debugstr_if_condition(cond));
    *test = 0;
    switch (cond->op)
    {
    case CMD_IF_ERRORLEVEL:
        {
            WCHAR *endptr;
            int level;

            wcscpy(expanded_left, cond->operand);
            handleExpansion(expanded_left, TRUE);
            level = wcstol(expanded_left, &endptr, 10);
            if (*endptr) return FALSE;
            *test = errorlevel >= level;
        }
        break;
    case CMD_IF_EXIST:
        {
            size_t len;
            WIN32_FIND_DATAW fd;
            HANDLE hff;

            wcscpy(expanded_left, cond->operand);
            handleExpansion(expanded_left, TRUE);
            if ((len = wcslen(expanded_left)))
            {
                if (!wcspbrk(expanded_left, L"*?"))
                    *test = GetFileAttributesW(expanded_left) != INVALID_FILE_ATTRIBUTES;
                else
                {
                    hff = FindFirstFileW(expanded_left, &fd);
                    *test = (hff != INVALID_HANDLE_VALUE);
                    if (*test) FindClose(hff);
                }
            }
        }
        break;
    case CMD_IF_DEFINED:
        wcscpy(expanded_left, cond->operand);
        handleExpansion(expanded_left, TRUE);
        *test = GetEnvironmentVariableW(expanded_left, NULL, 0) > 0;
        break;
    case CMD_IF_BINOP_EQUAL:
        wcscpy(expanded_left, cond->left);
        handleExpansion(expanded_left, TRUE);
        wcscpy(expanded_right, cond->right);
        handleExpansion(expanded_right, TRUE);

        /* == is a special case, as it always compares strings */
        *test = (*cmp)(expanded_left, expanded_right) == 0;
        break;
    default:
        {
            int left_int, right_int;
            WCHAR *end_left, *end_right;
            int cmp_val;

            wcscpy(expanded_left, cond->left);
            handleExpansion(expanded_left, TRUE);
            wcscpy(expanded_right, cond->right);
            handleExpansion(expanded_right, TRUE);

            /* Check if we have plain integers (in decimal, octal or hexadecimal notation) */
            left_int = wcstol(expanded_left, &end_left, 0);
            right_int = wcstol(expanded_right, &end_right, 0);
            if (end_left > expanded_left && !*end_left && end_right > expanded_right && !*end_right)
                cmp_val = left_int - right_int;
            else
                cmp_val = (*cmp)(expanded_left, expanded_right);
            switch (cond->op)
            {
            case CMD_IF_BINOP_LSS: *test = cmp_val <  0; break;
            case CMD_IF_BINOP_LEQ: *test = cmp_val <= 0; break;
            case CMD_IF_BINOP_EQU: *test = cmp_val == 0; break;
            case CMD_IF_BINOP_NEQ: *test = cmp_val != 0; break;
            case CMD_IF_BINOP_GEQ: *test = cmp_val >= 0; break;
            case CMD_IF_BINOP_GTR: *test = cmp_val >  0; break;
            default:
                FIXME("Unexpected comparison operator %u\n", cond->op);
                return FALSE;
            }
        }
        break;
    }
    if (cond->negated) *test ^= 1;
    return TRUE;
}

static RETURN_CODE node_execute_with_echo(CMD_NODE *node, BOOL with_echo);

struct for_loop_variables
{
    unsigned char table[32];
    unsigned last, num_duplicates;
    unsigned has_star;
};

static void for_loop_variables_init(struct for_loop_variables *flv)
{
    flv->last = flv->num_duplicates = 0;
    flv->has_star = FALSE;
}

static BOOL for_loop_variables_push(struct for_loop_variables *flv, unsigned char o)
{
    unsigned i;
    for (i = 0; i < flv->last; i++)
         if (flv->table[i] == o)
         {
             flv->num_duplicates++;
             return TRUE;
         }
    if (flv->last >= ARRAY_SIZE(flv->table)) return FALSE;
    flv->table[flv->last] = o;
    flv->last++;
    return TRUE;
}

static int my_flv_compare(const void *a1, const void *a2)
{
    return *(const char*)a1 - *(const char*)a2;
}

static unsigned for_loop_variables_max(const struct for_loop_variables *flv)
{
    return flv->last == 0 ? -1 : flv->table[flv->last - 1];
}

static BOOL for_loop_fill_variables(const WCHAR *forf_tokens, struct for_loop_variables *flv)
{
    const WCHAR *pos = forf_tokens;

    /* Loop through the token string, parsing it.
     * Valid syntax is: token=m or x-y with comma delimiter and optionally * to finish
     */
    while (*pos)
    {
        unsigned num;
        WCHAR *nextchar;

        if (*pos == L'*')
        {
            if (pos[1] != L'\0') return FALSE;
            qsort(flv->table, flv->last, sizeof(flv->table[0]), my_flv_compare);
            if (flv->num_duplicates)
            {
                flv->num_duplicates++;
                return TRUE;
            }
            flv->has_star = TRUE;
            return for_loop_variables_push(flv, for_loop_variables_max(flv) + 1);
        }

        /* Get the next number */
        num = wcstoul(pos, &nextchar, 10);
        if (!num || num >= 32) return FALSE;
        num--;
        /* range x-y */
        if (*nextchar == L'-')
        {
            unsigned int end = wcstoul(nextchar + 1, &nextchar, 10);
            if (!end || end >= 32) return FALSE;
            end--;
            while (num <= end)
                if (!for_loop_variables_push(flv, num++)) return FALSE;
        }
        else if (!for_loop_variables_push(flv, num)) return FALSE;

        pos = nextchar;
        if (*pos == L',') pos++;
    }
    if (flv->last)
        qsort(flv->table, flv->last, sizeof(flv->table[0]), my_flv_compare);
    else
        for_loop_variables_push(flv, 0);
    return TRUE;
}

static RETURN_CODE for_loop_fileset_parse_line(CMD_NODE *node, unsigned varidx, WCHAR *buffer,
                                               WCHAR forf_eol, const WCHAR *forf_delims, const WCHAR *forf_tokens)
{
    RETURN_CODE return_code = NO_ERROR;
    struct word_iterator iterator;
    struct for_loop_variables flv;
    unsigned flv_idx, word_idx, i;

    for_loop_variables_init(&flv);
    if (!for_loop_fill_variables(forf_tokens, &flv))
    {
        TRACE("Error while parsing tokens=%ls\n", forf_tokens);
        return ERROR_INVALID_FUNCTION;
    }

    TRACE("Using var=%s on %u max%s\n", debugstr_for_var(varidx), flv.last, flv.has_star ? " with star" : "");
    /* Empty out variables */
    for (i = 0; i < flv.last + flv.num_duplicates; i++)
        WCMD_set_for_loop_variable(varidx + i, L"");

    WCMD_word_iterator_init(&iterator, buffer, forf_delims, 0);
    for (flv_idx = word_idx = 0; flv_idx < flv.last && WCMD_word_iterator_advance(&iterator); word_idx++)
    {
        for (i = 0; i < flv.last; i++)
            if (flv.table[i] == word_idx) break;
        if (i == flv.last) continue;
        if (flv.has_star && i + 1 == flv.last)
        {
            TRACE("Parsed all remaining tokens %d(%s) as parameter %s\n",
                  flv.table[i], debugstr_for_var(varidx + i), wine_dbgstr_w(&iterator.from[iterator.position]));
            WCMD_set_for_loop_variable(varidx + i, &iterator.from[iterator.position]);
            break;
        }
        /* Extract the token number requested and set into the next variable context */
        TRACE("Parsed token %d(%s) as parameter %s\n",
              flv.table[i], debugstr_for_var(varidx + i), wine_dbgstr_w(iterator.raw_argument));
        WCMD_set_for_loop_variable(varidx + i, iterator.raw_argument);
        flv_idx++;
    }
    WCMD_word_iterator_dispose(&iterator);

    /* Execute the body of the for loop with these values */
    if (forloopcontext->variable[varidx] && forloopcontext->variable[varidx][0] != forf_eol)
    {
        return_code = node_execute_with_echo(node, echo_mode);
    }
    else
    {
        TRACE("Skipping line because of eol\n");
    }
    return return_code;
}

void WCMD_save_for_loop_context(BOOL reset)
{
    FOR_CONTEXT *new = xalloc(sizeof(*new));
    if (reset)
        memset(new, 0, sizeof(*new));
    else /* clone existing */
        *new = *forloopcontext;
    new->previous = forloopcontext;
    forloopcontext = new;
}

void WCMD_restore_for_loop_context(void)
{
    FOR_CONTEXT *old = forloopcontext->previous;
    unsigned varidx;
    if (!old)
    {
        FIXME("Unexpected situation\n");
        return;
    }
    for (varidx = 0; varidx < ARRAY_SIZE(forloopcontext->variable); varidx++)
    {
        if (forloopcontext->variable[varidx] != old->variable[varidx])
            free(forloopcontext->variable[varidx]);
    }
    free(forloopcontext);
    forloopcontext = old;
}

void WCMD_set_for_loop_variable(unsigned varidx, const WCHAR *value)
{
    if (!for_var_is_valid(varidx)) return;
    if (forloopcontext->previous &&
        forloopcontext->previous->variable[varidx] != forloopcontext->variable[varidx])
        free(forloopcontext->variable[varidx]);
    forloopcontext->variable[varidx] = xstrdupW(value);
}

static BOOL match_ending_delim(WCHAR *string)
{
    WCHAR *to = string + wcslen(string);

    /* strip trailing delim */
    if (to > string) to--;
    if (to > string && *to == string[0])
    {
        *to = L'\0';
        return TRUE;
    }
    WARN("Can't find ending delimiter (%ls)\n", string);
    return FALSE;
}

static RETURN_CODE for_control_execute_from_FILE(CMD_FOR_CONTROL *for_ctrl, FILE *input, CMD_NODE *node)
{
    WCHAR buffer[MAXSTRING];
    int skip_count = for_ctrl->num_lines_to_skip;
    RETURN_CODE return_code = NO_ERROR;

    /* Read line by line until end of file */
    while (!WCMD_is_break(return_code) && fgetws(buffer, ARRAY_SIZE(buffer), input))
    {
        size_t len;

        if (skip_count)
        {
            TRACE("skipping %d\n", skip_count);
            skip_count--;
            continue;
        }
        len = wcslen(buffer);
        /* Either our buffer isn't large enough to fit a full line, or there's a stray
         * '\0' in the buffer.
         */
        if (!feof(input) && (len == 0 || (buffer[len - 1] != '\n' && buffer[len - 1] != '\r')))
            break;
        while (len && (buffer[len - 1] == '\n' || buffer[len - 1] == '\r'))
            buffer[--len] = L'\0';
        return_code = for_loop_fileset_parse_line(node, for_ctrl->variable_index, buffer,
                                                  for_ctrl->eol, for_ctrl->delims, for_ctrl->tokens);
        buffer[0] = 0;
    }
    return return_code;
}

static RETURN_CODE for_control_execute_fileset(CMD_FOR_CONTROL *for_ctrl, CMD_NODE *node)
{
    RETURN_CODE return_code = NO_ERROR;
    WCHAR set[MAXSTRING];
    WCHAR *args;
    size_t len;
    FILE *input;

    wcscpy(set, for_ctrl->set);
    handleExpansion(set, TRUE);

    args = WCMD_skip_leading_spaces(set);
    for (len = wcslen(args); len && (args[len - 1] == L' ' || args[len - 1] == L'\t'); len--)
        args[len - 1] = L'\0';
    if (args[0] == (for_ctrl->use_backq ? L'\'' : L'"') && match_ending_delim(args))
    {
        args++;
        if (!for_ctrl->num_lines_to_skip)
        {
            return_code = for_loop_fileset_parse_line(node, for_ctrl->variable_index, args,
                                                      for_ctrl->eol, for_ctrl->delims, for_ctrl->tokens);
        }
    }
    else if (args[0] == (for_ctrl->use_backq ? L'`' : L'\'') && match_ending_delim(args))
    {
        WCHAR  temp_cmd[MAX_PATH];

        args++;
        wsprintfW(temp_cmd, L"CMD.EXE /C %s", args);
        TRACE("Reading output of '%s'\n", wine_dbgstr_w(temp_cmd));
        input = _wpopen(temp_cmd, L"rt,ccs=unicode");
        if (!input)
        {
            WCMD_print_error();
            WCMD_output_stderr(WCMD_LoadMessage(WCMD_READFAIL), args);
            return errorlevel = ERROR_INVALID_FUNCTION; /* FOR loop aborts at first failure here */
        }
        return_code = for_control_execute_from_FILE(for_ctrl, input, node);
        pclose(input);
    }
    else
    {
        struct word_iterator iterator;
        WCMD_word_iterator_init(&iterator, args, STANDARD_DELIMS, 0);
        while (!WCMD_is_break(return_code) && WCMD_word_iterator_advance(&iterator))
        {
            /* Open the file, read line by line and process */
            TRACE("Reading input to parse from '%s'\n", wine_dbgstr_w(iterator.unquoted_argument));
            if ((input = _wfopen(iterator.unquoted_argument, L"rt,ccs=unicode")))
            {
                return_code = for_control_execute_from_FILE(for_ctrl, input, node);
                fclose(input);
            }
            else
            {
                WCMD_print_error();
                WCMD_output_stderr(WCMD_LoadMessage(WCMD_READFAIL), iterator.unquoted_argument);
                return_code = errorlevel = ERROR_INVALID_FUNCTION; /* FOR loop aborts at first failure here */
            }
        }
        WCMD_word_iterator_dispose(&iterator);
    }

    return return_code;
}

static RETURN_CODE for_control_execute_set(const CMD_FOR_CONTROL *for_ctrl, const WCHAR *from_dir, size_t ref_len, CMD_NODE *node)
{
    RETURN_CODE return_code = NO_ERROR;
    struct word_iterator iterator;
    size_t len;
    WCHAR set[MAXSTRING];
    WCHAR buffer[MAX_PATH];

    if (from_dir)
    {
        len = GetFullPathNameW(from_dir, ARRAY_SIZE(buffer) - 1, buffer, NULL);
        if (!len || len > ARRAY_SIZE(buffer) - 1) return ERROR_INVALID_FUNCTION;
        wcscpy(&buffer[len], L"\\");
        len++;
    }
    else
        len = 0;

    wcscpy(set, for_ctrl->set);
    handleExpansion(set, TRUE);
    WCMD_word_iterator_init(&iterator, set, STANDARD_DELIMS, 0);
    while (!WCMD_is_break(return_code) && WCMD_word_iterator_advance(&iterator))
    {
        TRACE("Doing set element %s + %s\n", wine_dbgstr_wn(buffer, len), wine_dbgstr_w(iterator.raw_argument));

        if (wcspbrk(iterator.raw_argument, L"?*"))
        {
            WIN32_FIND_DATAW fd;
            HANDLE hff;
            size_t insert_pos;

            /* wildcarded elements are always unquoted */
            if (len + wcslen(iterator.unquoted_argument) + 1 >= ARRAY_SIZE(buffer)) continue;
            wcscpy(&buffer[len], iterator.unquoted_argument);
            hff = FindFirstFileW(buffer, &fd);
            insert_pos = wcsrchr(buffer, L'\\') ? wcsrchr(buffer, L'\\') + 1 - buffer : 0;
            if (hff == INVALID_HANDLE_VALUE)
            {
                TRACE("Couldn't FindFirstFile on %s\n", wine_dbgstr_w(buffer));
                continue;
            }
            do
            {
                TRACE("Considering %s\n", wine_dbgstr_w(fd.cFileName));
                if (!lstrcmpW(fd.cFileName, L"..") || !lstrcmpW(fd.cFileName, L".")) continue;
                if (!(for_ctrl->flags & CMD_FOR_FLAG_TREE_INCLUDE_FILES) &&
                    !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                if (!(for_ctrl->flags & CMD_FOR_FLAG_TREE_INCLUDE_DIRECTORIES) &&
                    (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;

                if (insert_pos + wcslen(fd.cFileName) + 1 >= ARRAY_SIZE(buffer)) continue;
                wcscpy(&buffer[insert_pos], fd.cFileName);
                WCMD_set_for_loop_variable(for_ctrl->variable_index, buffer);
                return_code = node_execute_with_echo(node, echo_mode);
            } while (!WCMD_is_break(return_code) && FindNextFileW(hff, &fd) != 0);
            FindClose(hff);
        }
        else
        {
            /* non wildcarded elements keep their quotes if any */
            if (len + wcslen(iterator.raw_argument) + 1 >= ARRAY_SIZE(buffer)) continue;
            wcscpy(&buffer[len], iterator.raw_argument);
            WCMD_set_for_loop_variable(for_ctrl->variable_index, buffer);
            return_code = node_execute_with_echo(node, echo_mode);
        }
    }
    WCMD_word_iterator_dispose(&iterator);
    return return_code;
}

static RETURN_CODE for_control_execute_walk_files(const CMD_FOR_CONTROL *for_ctrl, CMD_NODE *node)
{
    DIRECTORY_STACK *dirs_to_walk;
    size_t ref_len;
    RETURN_CODE return_code = NO_ERROR;

    if (for_ctrl->root_dir)
    {
        WCHAR buffer[MAXSTRING];

        wcscpy(buffer, for_ctrl->root_dir);
        handleExpansion(buffer, TRUE);
        dirs_to_walk = WCMD_dir_stack_create(buffer, NULL);
    }
    else dirs_to_walk = WCMD_dir_stack_create(NULL, NULL);
    ref_len = wcslen(dirs_to_walk->dirName);

    while (!WCMD_is_break(return_code) && dirs_to_walk)
    {
        TRACE("About to walk %p %s for %s\n", dirs_to_walk, wine_dbgstr_w(dirs_to_walk->dirName), debugstr_for_control(for_ctrl));
        if (for_ctrl->flags & CMD_FOR_FLAG_TREE_RECURSE)
            WCMD_add_dirstowalk(dirs_to_walk);

        return_code = for_control_execute_set(for_ctrl, dirs_to_walk->dirName, ref_len, node);
        /* If we are walking directories, move on to any which remain */
        dirs_to_walk = WCMD_dir_stack_free(dirs_to_walk);
    }
    TRACE("Finished all directories.\n");

    return return_code;
}

static RETURN_CODE for_control_execute_numbers(const CMD_FOR_CONTROL *for_ctrl, CMD_NODE *node)
{
    RETURN_CODE return_code = NO_ERROR;
    WCHAR set[MAXSTRING];
    int numbers[3] = {0, 0, 0}, var;
    struct word_iterator iterator;
    int i;

    wcscpy(set, for_ctrl->set);
    handleExpansion(set, TRUE);

    /* Note: native doesn't check the actual number of parameters, and set
     * them by default to 0.
     * so (-10 1) is interpreted as (-10 1 0)
     * and (10) loops for ever !!!
     */
    WCMD_word_iterator_init(&iterator, set, STANDARD_DELIMS, 0);
    for (i = 0; i < ARRAY_SIZE(numbers) && WCMD_word_iterator_advance(&iterator); i++)
    {
        /* native doesn't do any error handling */
        numbers[i] = wcstol(iterator.raw_argument, NULL, 0);
    }

    for (var = numbers[0];
         !WCMD_is_break(return_code) && ((numbers[1] < 0) ? var >= numbers[2] : var <= numbers[2]);
         var += numbers[1])
    {
        WCHAR tmp[32];

        swprintf(tmp, ARRAY_SIZE(tmp), L"%d", var);
        WCMD_set_for_loop_variable(for_ctrl->variable_index, tmp);
        TRACE("Processing FOR number %s\n", wine_dbgstr_w(tmp));
        return_code = node_execute_with_echo(node, echo_mode);
    }
    WCMD_word_iterator_dispose(&iterator);
    return return_code;
}

static RETURN_CODE for_control_execute(CMD_FOR_CONTROL *for_ctrl, CMD_NODE *node)
{
    RETURN_CODE return_code;

    if (!for_ctrl->set[0] && for_ctrl->operator != CMD_FOR_NUMBERS) return NO_ERROR;

    WCMD_save_for_loop_context(FALSE);

    switch (for_ctrl->operator)
    {
    case CMD_FOR_FILETREE:
        if (for_ctrl->flags & CMD_FOR_FLAG_TREE_RECURSE)
            return_code = for_control_execute_walk_files(for_ctrl, node);
        else
            return_code = for_control_execute_set(for_ctrl, NULL, 0, node);
        break;
    case CMD_FOR_FILE_SET:
        return_code = for_control_execute_fileset(for_ctrl, node);
        break;
    case CMD_FOR_NUMBERS:
        return_code = for_control_execute_numbers(for_ctrl, node);
        break;
    default:
        return_code = NO_ERROR;
        break;
    }
    WCMD_restore_for_loop_context();
    return return_code;
}

static RETURN_CODE spawn_pipe_sub_command(CMD_NODE *node, HANDLE *child)
{
    WCHAR cmd_string[MAXSTRING];
    WCHAR comspec[MAX_PATH];
    struct command_rebuild rb = {cmd_string, ARRAY_SIZE(cmd_string), 0};
    struct rebuild_flags rbflags = {};
    RETURN_CODE return_code;

    switch (node->op)
    {
    case CMD_SINGLE:
        {
            struct search_command sc;

            /* command isn't delayed expanded... */
            return_code = search_command(node->command, &sc, TRUE);
            if (return_code != NO_ERROR && sc.cmd_index == WCMD_EXIT + 1)
                return RETURN_CODE_CANT_LAUNCH;
            if ((sc.cmd_index <= WCMD_EXIT && (return_code != NO_ERROR || (!sc.has_path && !sc.has_extension))) ||
                (sc.has_path && sc.is_command_file))
            {
                if (!rebuild_append_command(&rb, node, rbflags))
                    return ERROR_INVALID_FUNCTION;
            }
            else
            {
                HANDLE saved[3];

                if (!push_std_redirections(node->redirects, saved))
                {
                    WCMD_print_error();
                    return ERROR_INVALID_FUNCTION;
                }

                return_code = spawn_external_full_path(sc.path, node->command, child, NULL);
                pop_std_redirections(saved);
                return return_code;
            }
        }
        break;
    case CMD_PIPE:
    case CMD_CONCAT:
    case CMD_ONFAILURE:
    case CMD_ONSUCCESS:
    case CMD_IF:
    case CMD_FOR:
    case CMD_BLOCK:
        if (!rebuild_append_command(&rb, node, rbflags))
            return ERROR_INVALID_FUNCTION;
        break;
    default:
        FIXME("Shouldn't happen\n");
        return ERROR_INVALID_FUNCTION;
    }

    /* Any node except a single external command must be run in an alternate cmd.exe instance for concurrency.
     * Native doesn't use COMSPEC for IF and FOR commands (likely for historical reasons as command.com
     * didn't support these commands).
     */
    if (node->op == CMD_IF || node->op == CMD_FOR ||
        !GetEnvironmentVariableW(L"COMSPEC", comspec, ARRAY_SIZE(comspec)))
    {
        if (!GetModuleFileNameW(NULL, comspec, ARRAY_SIZE(comspec)))
            wcscpy(comspec, L"cmd.exe");
    }

    /* testings show that none of the options (extended commands, delayed expansions...) are passed as parameters */
    if (rebuild_insert(&rb, 0, L" /S /D /C \"") &&
        rebuild_insert(&rb, 0, comspec) &&
        rebuild_append(&rb, L"\""))
        return_code = spawn_external_full_path(comspec, rb.buffer, child, NULL);
    else
        return_code = ERROR_INVALID_FUNCTION;

    return return_code;
}

static RETURN_CODE handle_pipe_command(CMD_NODE *node)
{
    static SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .lpSecurityDescriptor = NULL, .bInheritHandle = TRUE};
    HANDLE lhs_child, rhs_child;
    HANDLE read_pipe, write_pipe;
    HANDLE saved_output;
    RETURN_CODE return_code;

    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0))
        return ERROR_INVALID_FUNCTION;
    saved_output = GetStdHandle(STD_OUTPUT_HANDLE);
    SetStdHandle(STD_OUTPUT_HANDLE, write_pipe);
    return_code = spawn_pipe_sub_command(node->left, &lhs_child);
    CloseHandle(write_pipe);
    SetStdHandle(STD_OUTPUT_HANDLE, saved_output);
    if (return_code == RETURN_CODE_CANT_LAUNCH && context) ExitProcess(255);
    if (return_code == NO_ERROR)
    {
        SetStdHandle(STD_INPUT_HANDLE, read_pipe);
        return_code = spawn_pipe_sub_command(node->right, &rhs_child);
        if (return_code == NO_ERROR)
        {
            HANDLE h[2] = {lhs_child, rhs_child};
            DWORD exit_code, result;
            /* We wait even on a GUI processes to terminate!
             * but no direct ctrl-c support here (shall be inherited & handled by sub processes though)
             */
            if ((result = WaitForMultipleObjects(ARRAY_SIZE(h), h, TRUE, INFINITE)) == WAIT_OBJECT_0)
            {
                if (!GetExitCodeProcess(rhs_child, &exit_code)) exit_code = 255;
                return_code = exit_code;
            }
            else FIXME("Wait shouldn't fail %lx\n", result);
            CloseHandle(rhs_child);
        }
        else
        {
            TerminateProcess(lhs_child, 255);
            if (return_code == RETURN_CODE_CANT_LAUNCH && context) ExitProcess(255);
        }
        CloseHandle(lhs_child);
    }
    CloseHandle(read_pipe);

    return errorlevel = return_code;
}

static RETURN_CODE node_execute_with_echo(CMD_NODE *node, BOOL with_echo)
{
    HANDLE saved[3];
    RETURN_CODE return_code;
    int test;

    if (!node) return NO_ERROR;
    if (with_echo && node->do_echo && (node->op != CMD_SINGLE || node->command[0] != L':'))
    {
        WCHAR buffer[MAXSTRING];
        struct command_rebuild rb = {buffer, ARRAY_SIZE(buffer), 0};
        struct rebuild_flags rbflags = {.depth = 0, .in_echo = 1};
        if (rebuild_append_command(&rb, node, rbflags))
        {
            WCMD_output_asis(L"\r\n");
            WCMD_show_prompt();
            WCMD_output_asis(buffer);
            WCMD_output_asis(L"\r\n");
        }
    }
    if (!push_std_redirections(node->redirects, saved))
    {
        WCMD_print_error();
        return_code = ERROR_INVALID_FUNCTION;
    }
    else switch (node->op)
    {
    case CMD_SINGLE:
        if (node->command[0] != ':')
            return_code = execute_single_command(node->command);
        else return_code = NO_ERROR;
        break;
    case CMD_CONCAT:
        return_code = node_execute_with_echo(node->left, FALSE);
        if (!WCMD_is_break(return_code))
            return_code = node_execute_with_echo(node->right, FALSE);
        break;
    case CMD_ONSUCCESS:
        return_code = node_execute_with_echo(node->left, FALSE);
        if (return_code == NO_ERROR)
            return_code = node_execute_with_echo(node->right, FALSE);
        break;
    case CMD_ONFAILURE:
        return_code = node_execute_with_echo(node->left, FALSE);
        if (return_code != NO_ERROR && !WCMD_is_break(return_code))
        {
            /* that's needed for commands (POPD, RMDIR) that don't set errorlevel in case of failure. */
            errorlevel = return_code;
            return_code = node_execute_with_echo(node->right, FALSE);
        }
        break;
    case CMD_PIPE:
        return_code = handle_pipe_command(node);
        break;
    case CMD_IF:
        if (if_condition_evaluate(&node->condition, &test))
            return_code = node_execute_with_echo(test ? node->then_block : node->else_block, FALSE);
        else
            return_code = ERROR_INVALID_FUNCTION;
        break;
    case CMD_FOR:
        return_code = for_control_execute(&node->for_ctrl, node->do_block);
        break;
    case CMD_BLOCK:
        return_code = node_execute_with_echo(node->block, FALSE);
        break;
    default:
        FIXME("Unexpected operator %u\n", node->op);
        return_code = ERROR_INVALID_FUNCTION;
    }
    pop_std_redirections(saved);

    return return_code;
}

RETURN_CODE node_execute(CMD_NODE *node)
{
    SetConsoleMode( GetStdHandle(STD_OUTPUT_HANDLE), internal_console_mode );
    return node_execute_with_echo(node, echo_mode && WCMD_is_in_context(NULL));
}

RETURN_CODE WCMD_ctrlc_status(void)
{
    return (WAIT_OBJECT_0 == WaitForSingleObject(control_c_event, 0)) ? STATUS_CONTROL_C_EXIT : NO_ERROR;
}

static BOOL WINAPI my_event_handler(DWORD ctrl)
{
    WCMD_output(L"\n");
    if (ctrl == CTRL_C_EVENT)
    {
        SetEvent(control_c_event);
    }
    return ctrl == CTRL_C_EVENT;
}

static BOOL query_default_color_key(HKEY from_key, DWORD *value)
{
    HKEY key;
    BOOL ret = FALSE;

    if (RegOpenKeyExW(from_key, L"Software\\Microsoft\\Command Processor", 0, KEY_READ, &key) == ERROR_SUCCESS)
    {
        DWORD size, type;

        /* See if DWORD or REG_SZ */
        if (RegQueryValueExW(key, L"DefaultColor", NULL, &type, NULL, NULL) == ERROR_SUCCESS)
        {
            if (type == REG_DWORD)
            {
                size = sizeof(DWORD);
                ret = RegQueryValueExW(key, L"DefaultColor", NULL, NULL, (BYTE *)value, &size);
            }
            else if (type == REG_SZ)
            {
                WCHAR  strvalue[4];

                size = sizeof(strvalue);
                if (RegQueryValueExW(key, L"DefaultColor", NULL, NULL, (BYTE *)strvalue, &size))
                {
                    WCHAR *end;
                    *value = wcstoul(strvalue, &end, 10);
                    ret = *end == L'\0';
                }
            }
        }
        RegCloseKey(key);
    }
    return ret;
}

static void set_console_default_color(unsigned color)
{
    if (color >= 0x100) /* no value from command line */
    {
        /* Check HKCU\Software\Microsoft\Command Processor
         * Then  HKLM\Software\Microsoft\Command Processor
         *    for defaultcolor value
         *    Note  Can be supplied as DWORD or REG_SZ
         *    Note2 When supplied as REG_SZ it's in decimal!!!
         */
        DWORD value;
        if (query_default_color_key(HKEY_CURRENT_USER, &value) ||
            query_default_color_key(HKEY_LOCAL_MACHINE, &value))
            color = value;
    }
    if (color < 0x100 && ((color >> 4) != (color & 0xf)))
    {
        swprintf(param1, ARRAY_SIZE(param1), L"%x", color);
        WCMD_color();
    }
    else color = 7;
}

struct cmd_parameters
{
    unsigned default_color;
    BOOL opt_c, opt_q, opt_k;
    WCHAR* initial_command;
};

static void parse_command_line_parameters(struct cmd_parameters *parameters)
{
    WCHAR *cmd_line, *arg;
    BOOL opt_s;

    parameters->default_color = 0x100;
    parameters->opt_c = parameters->opt_k = parameters->opt_q = FALSE;
    parameters->initial_command = NULL;

    opt_s = FALSE;
    /* Can't use argc/argv as it will have stripped quotes from parameters
     * meaning cmd.exe /C echo "quoted string" is impossible
     */
    cmd_line = GetCommandLineW();
    WINE_TRACE("Full commandline '%s'\n", wine_dbgstr_w(cmd_line));

    while (*cmd_line && *cmd_line != L'/') ++cmd_line;

    for (arg = cmd_line; *arg; ++arg)
    {
        if (arg[0] != L'/')
            continue;

        switch (towlower(arg[1]))
        {
        case L'a':
            unicodeOutput = FALSE;
            break;
        case L'c':
            parameters->opt_c = TRUE;
            break;
        case L'k':
            parameters->opt_k = TRUE;
            break;
        case L'q':
            parameters->opt_q = TRUE;
            break;
        case L's':
            opt_s = TRUE;
            break;
        case L't':
            if (arg[2] == ':')
            {
                WCHAR *end;
                unsigned long v = wcstoul(arg + 3, &end, 16);
                if (end == arg + 5 && !*end)
                    parameters->default_color = v;
            }
            break;
        case L'u':
            unicodeOutput = TRUE;
            break;
        case L'v':
            if (arg[2] == L':')
                delayedsubst = wcsnicmp(&arg[3], L"OFF", 3);
            break;
        }

        if (parameters->opt_c || parameters->opt_k)
        {
            arg += 2;
            break;
        }
    }

    while (*arg && wcschr(L" \t,=;", *arg)) arg++;

    if (parameters->opt_c || parameters->opt_k)
    {
        WCHAR *q1 = NULL, *q2 = NULL, *p;

        /* Take a copy */
        parameters->initial_command = xstrdupW(arg);

        /* opt_s left unflagged if the command starts with and contains exactly
         * one quoted string (exactly two quote characters). The quoted string
         * must be an executable name that has whitespace and must not have the
         * following characters: &<>@^|
         */

        /* 1. Confirm there is at least one quote */
        if (!opt_s && !(q1 = wcschr(arg, L'"'))) opt_s = TRUE;
        /* 2. Confirm there is a second quote */
        if (!opt_s && !(q2 = wcschr(q1 + 1, L'"'))) opt_s = TRUE;
        /* 3. Ensure there are no more quotes */
        if (!opt_s && wcschr(q2 + 1, L'"')) opt_s = TRUE;

        /* check first parameter for a space and invalid characters. There must not be any
         * invalid characters, but there must be one or more whitespace
         */
        if (!opt_s)
        {
            opt_s = TRUE;
            for (p = q1; p != q2; p++)
            {
                if (wcschr(L"&<>@^'", *p))
                {
                    opt_s = TRUE;
                    break;
                }
                if (iswspace(*p)) opt_s = FALSE;
            }
        }

        WINE_TRACE("/c command line: '%s'\n", wine_dbgstr_w(parameters->initial_command));

        /* Finally, we only stay in new mode IF the first parameter is quoted and
         * is a valid executable, i.e. must exist, otherwise drop back to old mode
         */
        if (!opt_s)
        {
            struct search_command sc;

            if (search_command(parameters->initial_command, &sc, TRUE) != NO_ERROR) /* no command found */
            {
                WINE_TRACE("Binary not found, dropping back to old behaviour\n");
                opt_s = TRUE;
            }
        }

        /* strip first and last quote characters if opt_s; check for invalid
         * executable is done later */
        if (opt_s && *parameters->initial_command == L'\"')
            WCMD_strip_quotes(parameters->initial_command);
    }
}

static void WCMD_setup(void)
{
    WCHAR string[MAX_PATH];
    RTL_OSVERSIONINFOEXW osv;
    char osver[50];
    WCHAR *cmd;

    srand(time(NULL));

    /* initialize some env variables */
    if (!GetEnvironmentVariableW(L"COMSPEC", string, ARRAY_SIZE(string)))
    {
        GetModuleFileNameW(NULL, string, ARRAY_SIZE(string));
        SetEnvironmentVariableW(L"COMSPEC", string);
    }
    if (!GetEnvironmentVariableW(L"PROMPT", string, ARRAY_SIZE(string)))
        SetEnvironmentVariableW(L"PROMPT", L"$P$G");

    /* Save cwd into appropriate env var (Must be before the /c processing */
    GetCurrentDirectoryW(ARRAY_SIZE(string), string);
    if (IsCharAlphaW(string[0]) && string[1] == ':')
    {
        WCHAR envvar[4];
        wsprintfW(envvar, L"=%c:", string[0]);
        SetEnvironmentVariableW(envvar, string);
        WINE_TRACE("Set %s to %s\n", wine_dbgstr_w(envvar), wine_dbgstr_w(string));
    }

    /* Get the windows version being emulated */
    osv.dwOSVersionInfoSize = sizeof(osv);
    RtlGetVersion(&osv);

    /* Pre initialize some messages */
    lstrcpyW(anykey, WCMD_LoadMessage(WCMD_ANYKEY));
    sprintf(osver, "%ld.%ld.%ld", osv.dwMajorVersion, osv.dwMinorVersion, osv.dwBuildNumber);
    cmd = WCMD_format_string(WCMD_LoadMessage(WCMD_VERSION), osver);
    lstrcpyW(version_string, cmd);
    LocalFree(cmd);

    /* init for loop context */
    forloopcontext = NULL;
    WCMD_save_for_loop_context(TRUE);
    GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &orig_console_mode);
}

/*****************************************************************************
 * Main entry point. This is a console application so we have a main() not a
 * winmain().
 */
int __cdecl wmain(int argc, WCHAR *argvW[])
{
    struct cmd_parameters parameters;
    CMD_NODE *toExecute = NULL;
    STARTUPINFOW startupInfo;
    enum read_parse_line rpl_status;

    WCMD_setup();

    parse_command_line_parameters(&parameters);
    if (parameters.opt_q) WCMD_echo(L"OFF");

    control_c_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(my_event_handler, TRUE);
    console_input = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, 0);

    if (parameters.opt_c)
    {
        RETURN_CODE return_code = WCMD_call_batch(NULL, parameters.initial_command);
        if (return_code == RETURN_CODE_GOTO) return NO_ERROR;
        if (return_code != RETURN_CODE_ABORTED && return_code != RETURN_CODE_EXITED && return_code != NO_ERROR)
            return return_code;
        return errorlevel;
    }

    GetStartupInfoW(&startupInfo);
    SetConsoleTitleW(startupInfo.lpTitle ? startupInfo.lpTitle : WCMD_LoadMessage(WCMD_CONSTITLE));

    /* Note: cmd.exe /c dir does not get a new color, /k dir does */
    set_console_default_color(parameters.default_color);

    if (parameters.opt_k)
    {
        RETURN_CODE return_code = WCMD_call_batch(NULL, parameters.initial_command);
        if (return_code == RETURN_CODE_ABORTED)
            return errorlevel;
    }
    else
        WCMD_output_asis(version_string);

    /* Loop forever getting commands and executing them. */
    if (echo_mode) WCMD_output_asis(L"\r\n");
    /* Read until EOF (which for std input is never, but if redirect in place, may occur */
    while ((rpl_status = WCMD_ReadAndParseLine(&toExecute)) != RPL_EOF)
    {
        if (rpl_status == RPL_SUCCESS && toExecute)
        {
            ResetEvent(control_c_event);
            node_execute(toExecute);
            node_dispose_tree(toExecute);
            if (echo_mode) WCMD_output_asis(L"\r\n");
        }
    }

    return 0;
}
