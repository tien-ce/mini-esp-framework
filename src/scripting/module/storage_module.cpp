/**
 * @file storage_module.cpp
 * @brief Script module "storage": storage resources for scripts.
 *
 *   handle storage.NVS()                           closed nvs handle, see nvs_handle.cpp
 *   handle storage.FILE()                          closed file handle, see file_handle.cpp
 *   string storage.file_read(string path)          whole text file; null when it cannot be read (missing, ...)
 *   bool   storage.file_exists(string path)        true when a file or a directory has this path
 *   bool   storage.file_remove(string path)        true when removed; false when missing or not removed
 *   bool   storage.file_rename(string from, string to)   true when renamed; false when from is missing, to
 *                                                         already exists (never replaced) or not renamed
 *
 * Errors raised (a script mistake, or no memory); every other failure is the false / null result:
 *   - a path that does not start with '/' (TI_ERR_INVALID_VALUE)
 *   - file_read / file_remove on a directory (TI_ERR_INVALID_VALUE)
 *   - out of memory (TI_ERR_NO_MEMORY)
 */

/*---- INCLUDES ----*/
#include <Arduino.h>
#include <LittleFS.h>
#include <new>
#include "TienInterpreter.h"
#include "scripting/handle/storage/nvs_handle.h"
#include "scripting/handle/storage/file_handle.h"
#include "scripting/module/module_manager.h"
#include "core/file_system.h"
#include "core/core_log.h"

/*---- STATIC FUNCTION PROTOTYPES ----*/

static value_t *storage_nvs(ti_handle_t handle, value_t **argv, int argc);
static value_t *storage_file(ti_handle_t handle, value_t **argv, int argc);
static value_t *storage_file_read(ti_handle_t handle, value_t **argv, int argc);
static value_t *storage_file_exists(ti_handle_t handle, value_t **argv, int argc);
static value_t *storage_file_remove(ti_handle_t handle, value_t **argv, int argc);
static value_t *storage_file_rename(ti_handle_t handle, value_t **argv, int argc);

/*---- PARAMS ----*/

/** file_read(path), file_exists(path), file_remove(path). */
static const param_t s_storage_path_params[]   = { PARAM_STRING("path"), };
/** file_rename(from, to). */
static const param_t s_storage_rename_params[] = { PARAM_STRING("from"), PARAM_STRING("to"), };

/*---- FUNCTIONS ----*/

static const ti_builtin_def_t s_storage_funcs[] = {
    { "NVS",         VAL_HANDLE, NULL,                    0, storage_nvs         },
    { "FILE",        VAL_HANDLE, NULL,                    0, storage_file        },
    { "file_read",   VAL_STRING, s_storage_path_params,   1, storage_file_read   },
    { "file_exists", VAL_BOOL,   s_storage_path_params,   1, storage_file_exists },
    { "file_remove", VAL_BOOL,   s_storage_path_params,   1, storage_file_remove },
    { "file_rename", VAL_BOOL,   s_storage_rename_params, 2, storage_file_rename },
};

/*---- MODULE ----*/

static const ti_module_t s_storage_module = {
    "storage",                                                      /* name */
    s_storage_funcs,                                                /* funcs */
    (int)(sizeof(s_storage_funcs) / sizeof(s_storage_funcs[0])),    /* func_count */
    NULL,                                                           /* consts: none */
    0                                                               /* const_count */
};

/*---- STATIC FUNCTIONS ----*/

/**
 * @brief storage.NVS(): create a closed nvs handle; the script opens a namespace with nvs.open(namespace).
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Unused (no arguments).
 * @param argc Unused.
 * @return Handle value of type "nvs"; NULL after raising an error.
 */
static value_t *storage_nvs(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;

    // Step 1: the native object; new runs the Preferences constructor (nothrow: NULL instead of an exception)
    nvs_value_t *self = new (std::nothrow) nvs_value_t();
    if (self == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "storage.NVS: out of memory");
        return NULL;
    }

    // Step 2: wrap it; on success the value owns self (nvs_destroy deletes it)
    value_t *v = val_new_handle(self, &g_nvs_handle_type);
    if (v == NULL) {
        delete self;   // not taken by val_new_handle on failure
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "storage.NVS: out of memory");
        return NULL;
    }
    return v;
}

/**
 * @brief storage.FILE(): create a closed file handle; the script opens a file with file.open(path, mode).
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Unused (no arguments).
 * @param argc Unused.
 * @return Handle value of type "file"; NULL after raising an error.
 */
static value_t *storage_file(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;

    // Step 1: the native object; new runs the File constructor (empty File, no file opened yet)
    //         (nothrow: NULL instead of an exception)
    file_value_t *self = new (std::nothrow) file_value_t();
    if (self == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "storage.FILE: out of memory");
        return NULL;
    }

    // Step 2: wrap it; on success the value owns self (file_destroy deletes it)
    value_t *v = val_new_handle(self, &g_file_handle_type);
    if (v == NULL) {
        delete self;   // not taken by val_new_handle on failure
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "storage.FILE: out of memory");
        return NULL;
    }
    return v;
}

/**
 * @brief Raise TI_ERR_INVALID_VALUE when path is not absolute: LittleFS paths start with '/', any other
 *        path never matches a file (a script mistake, not a missing file).
 * @param handle Calling runtime handle, used to raise errors.
 * @param func Script function name, used in the message.
 * @param path Path given by the script.
 * @return true when path starts with '/'; false after raising the error.
 */
static bool storage_check_path(ti_handle_t handle, const char *func, const char *path) {
    if (path[0] != '/') {
        ti_raise_error(handle, TI_ERR_INVALID_VALUE, "storage.%s: the path must start with '/': \"%s\"", func, path);
        return false;
    }
    return true;
}

/**
 * @brief storage.file_read(string path): the whole file as a string.
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments: (path). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return String value (text stops at the first NUL byte); null when it cannot be read (missing, file system
 *         not mounted, read failed); NULL after raising an error.
 */
static value_t *storage_file_read(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;
    const char *path = argv[0]->string_val;

    // Step 1: relative path = script mistake
    if (!storage_check_path(handle, "file_read", path)) return NULL;

    // Step 2: read the whole file into a buffer allocated by read_file() (NULL on failure, freed here on success)
    char *buf = NULL;
    unsigned int len = 0;
    FsResult_t ret = read_file(path, &buf, &len);
    if (ret == FS_ERR_IS_DIRECTORY) {
        ti_raise_error(handle, TI_ERR_INVALID_VALUE, "storage.file_read: \"%s\" is a directory", path);
        return NULL;
    }
    if (ret == FS_ERR_ALLOC_FAILED) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "storage.file_read: out of memory");
        return NULL;
    }
    if (ret != FS_OK) {
        return ti_native_check_alloc(handle, val_new_null(), "storage.file_read");
    }

    // Step 3: string value (val_new_string copies the buffer)
    value_t *result = val_new_string(buf);
    free(buf);
    return ti_native_check_alloc(handle, result, "storage.file_read");
}

/**
 * @brief storage.file_exists(string path): whether a file or a directory has this path.
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments: (path). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return Bool value (false also when the file system is not mounted); NULL after raising an error.
 */
static value_t *storage_file_exists(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;
    const char *path = argv[0]->string_val;

    if (!storage_check_path(handle, "file_exists", path)) return NULL;
    return ti_native_check_alloc(handle, val_new_bool(LittleFS.exists(path)), "storage.file_exists");
}

/**
 * @brief storage.file_remove(string path): remove a file (a directory is refused).
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments: (path). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return Bool value: true when removed, false when missing or not removed; NULL after raising an error.
 */
static value_t *storage_file_remove(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;
    const char *path = argv[0]->string_val;

    // Step 1: relative path = script mistake
    if (!storage_check_path(handle, "file_remove", path)) return NULL;

    // Step 2: remove; a directory is a script mistake (this function removes files only)
    FsResult_t ret = remove_file(path);
    if (ret == FS_ERR_IS_DIRECTORY) {
        ti_raise_error(handle, TI_ERR_INVALID_VALUE, "storage.file_remove: \"%s\" is a directory", path);
        return NULL;
    }
    return ti_native_check_alloc(handle, val_new_bool(ret == FS_OK), "storage.file_remove");
}

/**
 * @brief storage.file_rename(string from, string to): rename (move) a file; an existing to is never replaced.
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments: (from, to). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return Bool value: true when renamed; false when from is missing, to already exists, or not renamed (e.g. the
 *         folder of to does not exist); NULL after raising an error.
 */
static value_t *storage_file_rename(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;
    const char *from = argv[0]->string_val;
    const char *to   = argv[1]->string_val;

    // Step 1: relative paths = script mistake
    if (!storage_check_path(handle, "file_rename", from)) return NULL;
    if (!storage_check_path(handle, "file_rename", to)) return NULL;

    // Step 2: never replace an existing file or directory: the script removes it first if it wants to
    bool renamed = false;
    if (!LittleFS.exists(to)) {
        renamed = (rename_file(from, to) == FS_OK);
    }
    return ti_native_check_alloc(handle, val_new_bool(renamed), "storage.file_rename");
}

/*---- PUBLIC FUNCTIONS ----*/

/**
 * @brief Make the module importable by scripts ('import storage;').
 */
void storage_module_init(void) {
    if (!ti_register_module(&s_storage_module)) {
        LOG_ERROR("storage module: registration failed");
    }
}
