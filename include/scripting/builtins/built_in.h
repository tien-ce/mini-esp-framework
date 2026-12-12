#ifndef BUILT_IN_H
#define BUILT_IN_H

#define BUILTIN_PRINT              "print"
#define BUILTIN_PRINT_INFO         "print_info"
#define BUILTIN_PRINT_ERROR        "print_error"
#define BUILTIN_PRINT_WARNING      "print_warning"
#define BUILTIN_PRINT_DEBUG        "print_debug"
#define BUILTIN_DELAY              "delay"
#define BUILTIN_GET_DEVICE_IP      "get_device_ip"
#define BUILTIN_GET_DEVICE_INFO    "get_device_info"
#define BUILTIN_FILE_READ          "file_read"
#define BUILTIN_FILE_EXISTS        "file_exists"
#define BUILTIN_FILE_REMOVE        "file_remove"
#define BUILTIN_RUN_SCRIPT         "run_script"

void builtins_init(void);

void builtin_system_init(void);
void builtin_console_init(void);
void builtin_fs_init(void);
void builtin_web_init(void);
void builtin_script_init(void);

#endif // BUILT_IN_H
