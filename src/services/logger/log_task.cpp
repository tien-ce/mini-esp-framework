#include "services/logger/log_task.h"
#include "core/core_nvs.h"
#include "core/core_engine.h"
#include "scripting/builtins/built_in.h"
#include "TienInterpreter.h"
#include "core/task_priority.h"
#include <Arduino.h>
#include <esp_task_wdt.h>
#include <unordered_map>
#include <ArduinoJson.h>

/* -------------------------------------------------------------------------- */
/*                             DEFINES & CONSTANTS                            */
/* -------------------------------------------------------------------------- */

#define SERIAL_BAUDRATE     115200 
#define CMD_QUEUE_SIZE      4
/* -------------------------------------------------------------------------- */
/*                            TYPES & STRUCTURES                             */
/* -------------------------------------------------------------------------- */

/**
 * @brief Custom Hash Struct for Arduino String:
 * std::unordered_map requires a hashing function to map keys to bucket indices.
 * Because std::unordered_map does not natively support Arduino's 'String' class,
 * we convert 'String' to 'const char*' via .c_str() and pass it to std::hash<std::string>.
 */
struct StringHash {
    std::size_t operator()(const String& s) const {
        return std::hash<std::string>{}(s.c_str());
    }
};

/* -------------------------------------------------------------------------- */
/*                              STATIC VARIABLES                              */
/* -------------------------------------------------------------------------- */



// Local Module Log Mutex Handle


// Local Command Queue Handle
static QueueHandle_t commandQueue = NULL;

/** @brief Registry entry: handler, descriptive metadata and whether this name is only an alias. */
struct CmdEntry {
    CommandHandlerFunc handler;
    CmdMeta            meta;
    bool               isAlias;
};

// Command registry map storing command name and its entry (primary commands and aliases)
static std::unordered_map<String, CmdEntry, StringHash> commandMap;

/* -------------------------------------------------------------------------- */
/*                              STATIC FUNCTIONS                              */
/* -------------------------------------------------------------------------- */

/**
 * @brief Returns the mutex guarding commandMap (created on first use, thread-safe static init).
 * @return Mutex handle, or NULL if it could not be created.
 */
static SemaphoreHandle_t cmdMapMutex() {
    static SemaphoreHandle_t mtx = xSemaphoreCreateMutex();
    return mtx;
}

/**
 * @brief Copies the handler of a command out of the map under the lock.
 * @param name Upper-case command name or alias.
 * @param handler Receives the handler when found.
 * @return true when the command exists.
 */
static bool cmdFindHandler(const String &name, CommandHandlerFunc &handler) {
    // Lock the map only for the lookup so the handler itself runs without the lock
    bool found = false;
    SemaphoreHandle_t mtx = cmdMapMutex();
    if (mtx && xSemaphoreTake(mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        auto it = commandMap.find(name);
        if (it != commandMap.end()) {
            handler = it->second.handler;
            found = true;
        }
        xSemaphoreGive(mtx);
    }
    return found;
}

/**
 * @brief Splits a comma-separated list and calls fn(token) for every non-empty trimmed token.
 * @param list Comma-separated text (may be nullptr or empty).
 * @param fn Callback receiving each trimmed token.
 */
template <typename Fn>
static void forEachCsv(const char *list, Fn fn) {
    // Walk the list token by token
    if (list == nullptr) return;
    String s(list);
    int start = 0;
    while (start <= (int)s.length()) {
        int comma = s.indexOf(',', start);
        String token = (comma < 0) ? s.substring(start) : s.substring(start, comma);
        token.trim();
        if (token.length() > 0) fn(token);
        if (comma < 0) break;
        start = comma + 1;
    }
}


/** @brief Command handler: Restarts system. */
static void esp32_restart(const String &arg) {
    LOG_INFO("Received restart command, logging and restarting system");
    LOG_INFO("System restarting........");
    vTaskDelay(1000);
    ESP.restart();
}

/** @brief Crash kinds CRASH_TEST can trigger; the index is the command argument. */
static const char *const s_crash_types[] = {
    "Null pointer write (StoreProhibited)",
    "Integer divide by zero (IntegerDivideByZero)",
    "abort() call",
    "Call through invalid function pointer (InstrFetchProhibited)",
    "Stack overflow by endless recursion",
    "Task watchdog timeout (busy loop)",
};
#define CRASH_TYPE_COUNT ((int)(sizeof(s_crash_types) / sizeof(s_crash_types[0])))

/** @brief Recurses forever to overflow the calling task's stack. */
static int crash_recurse(int depth) {
    volatile char pad[256]; /* volatile keeps the frame from being optimized away */
    pad[0] = (char)depth;
    return crash_recurse(depth + 1) + pad[0];
}

/** @brief Command handler: Lists the crash types accepted by CRASH_TEST. */
static void crashTypes(const String &arg) {
    LOG_INFO("CRASH_TEST types:");
    for (int i = 0; i < CRASH_TYPE_COUNT; i++) {
        LOG_INFO_STR("  %d: %s", i, s_crash_types[i]);
    }
}

/** @brief Command handler: Crashes the device on purpose to test the crash log. */
static void crashTest(const String &arg) {
    String cleanArg = arg;
    cleanArg.trim();

    /* Accept only a plain number in range */
    bool is_number = cleanArg.length() > 0;
    for (unsigned int i = 0; i < cleanArg.length(); i++) {
        if (!isDigit(cleanArg[i])) is_number = false;
    }
    int type = is_number ? cleanArg.toInt() : -1;
    if (type < 0 || type >= CRASH_TYPE_COUNT) {
        LOG_WARNING("Invalid crash type: '" + arg + "', see " CMD_CRASH_TYPES);
        return;
    }

    LOG_WARNING_STR("Triggering crash %d: %s", type, s_crash_types[type]);
    vTaskDelay(pdMS_TO_TICKS(200)); /* Let the log task print the line before the crash */

    switch (type) {
        case 0: {
            volatile int *ptr = NULL;
            *ptr = 0;
            break;
        }
        case 1: {
            volatile int zero = 0;
            volatile int result = 1 / zero;
            (void)result;
            break;
        }
        case 2:
            abort();
            break;
        case 3: {
            void (*volatile fn)(void) = NULL;
            fn();
            break;
        }
        case 4:
            crash_recurse(0);
            break;
        case 5:
            /* Watch this task, then never feed the watchdog */
            if (esp_task_wdt_add(NULL) != ESP_OK) {
                LOG_ERROR("Task watchdog is not running, can't trigger crash 5");
                return;
            }
            for (;;) {
            }
            break;
        default:
            break;
    }
}

/** @brief Converts LogLevel enum value to string representation. */
static String levelToStr(LogLevel level) {
    switch (level) {
        case LOG_LEVEL_DEBUG:   return "LOG_LEVEL_DEBUG";
        case LOG_LEVEL_INFO:    return "LOG_LEVEL_INFO";
        case LOG_LEVEL_WARNING: return "LOG_LEVEL_WARNING";
        case LOG_LEVEL_ERROR:   return "LOG_LEVEL_ERROR";
        default:                return "LOG_LEVEL_UNKNOWN";
    }
}

static void execute_cmd(const String &raw_cmd);

/**
 * @brief Command handler: Executes multiple semicolon-separated commands sequentially.
 * @note Runs on vLogTask, so each sub-command is executed directly: vLogTask cannot empty the
 *       command queue while it is here, and sub-commands beyond the queue length would be dropped.
 */
static void backlogHandler(const String &arg) {
    if (arg.length() == 0) {
        LOG_WARNING("Backlog: No commands provided. Format: Backlog <cmd1:arg1>; <cmd2:arg2>; ...");
        return;
    }

    LOG_INFO("Processing Backlog: " + arg);

    int startIdx = 0;
    int len = arg.length();

    while (startIdx < len) {
        int semiIdx = arg.indexOf(';', startIdx);
        String subCmd = "";
        if (semiIdx != -1) {
            subCmd = arg.substring(startIdx, semiIdx);
            startIdx = semiIdx + 1;
        } else {
            subCmd = arg.substring(startIdx);
            startIdx = len;
        }

        subCmd.trim();
        if (subCmd.length() > 0) {
            LOG_DEBUG("Backlog running sub-command: " + subCmd);
            execute_cmd(subCmd);
        }
    }
}

/**
 * @brief Phân tích cú pháp chuỗi lệnh (Command Parser) và điều phối thực thi hàm callback handler đã đăng ký.
 * 
 * @details Hàm này thực hiện quy trình chuẩn hóa và bóc tách chuỗi lệnh đa bước:
 *          1. Làm sạch chuỗi thô (Sanitization): Xóa khoảng trắng, loại bỏ prompt terminal ('>'), lọc mã màu ANSI escape code, và xóa dấu chấm phẩy cuối.
 *          2. Xử lý lệnh hàng loạt (Batch / BACKLOG): Nhận diện lệnh BACKLOG tường minh hoặc chuỗi chứa dấu chấm phẩy ';' để chuyển tiếp cho backlogHandler.
 *          3. Phân tách Tên lệnh (Command Name) và Tham số (Arguments) dựa trên delimiter là dấu hai chấm ':' hoặc khoảng trắng ' '.
 *          4. Chuẩn hóa Quote: Tước bỏ cặp dấu ngoặc kép ("...") bao quanh tên lệnh và tham số nếu có.
 *          5. Tra cứu bảng băm (Lookup): Chuyển tên lệnh sang chữ in hoa và gọi hàm callback đã đăng ký trong commandMap.
 * 
 * @param[in] raw_cmd Chuỗi lệnh thô nhận được từ Serial Console, Web Terminal hoặc hàng đợi FreeRTOS.
 */
static void execute_cmd(const String &raw_cmd) {
    LOG_DEBUG("Raw command received: " + raw_cmd);

    String cleanCmd = raw_cmd;
    cleanCmd.trim();

    /*
     * NHÁNH 1: TIỀN XỬ LÝ VÀ CHUẨN HÓA DỮ LIỆU ĐẦU VÀO (Input Sanitization)
     */
    // 1.1. Loại bỏ các ký tự dấu nhắc terminal (ví dụ: ">>> ") nếu người dùng copy-paste từ console
    while (cleanCmd.startsWith(">")) {
        cleanCmd = cleanCmd.substring(1);
        cleanCmd.trim();
    }

    // 1.2. Loại bỏ các chuỗi mã điều khiển/mã màu ANSI escape sequences (ví dụ: \033[31m hoặc \033[0m)
    while (true) {
        int escIdx = cleanCmd.indexOf('\033');
        if (escIdx == -1) break;
        int mIdx = cleanCmd.indexOf('m', escIdx);
        if (mIdx != -1) {
            cleanCmd = cleanCmd.substring(0, escIdx) + cleanCmd.substring(mIdx + 1);
        } else {
            cleanCmd = cleanCmd.substring(0, escIdx);
        }
    }
    cleanCmd.trim();

    // 1.3. Loại bỏ các dấu chấm phẩy ';' thừa ở cuối chuỗi lệnh
    while (cleanCmd.endsWith(";")) {
        cleanCmd = cleanCmd.substring(0, cleanCmd.length() - 1);
        cleanCmd.trim();
    }

    if (cleanCmd.length() == 0) return;

    /*
     * NHÁNH 2: XỬ LÝ LỆNH HÀNG LOẠT (Batch Execution / BACKLOG)
     */
    // 2.1. Nhận diện tiền tố BACKLOG tường minh (không phân biệt hoa thường)
    // Hỗ trợ cú pháp: "BACKLOG:cmd1;cmd2", "BACKLOG cmd1;cmd2", hoặc "BACKLOGcmd1;cmd2"
    String upperCmd = cleanCmd;
    upperCmd.toUpperCase();
    if (upperCmd.startsWith("BACKLOG")) {
        String backlogArgs = "";
        if (upperCmd.startsWith("BACKLOG:")) {
            backlogArgs = cleanCmd.substring(8); // Bỏ qua tiền tố "BACKLOG:" (8 ký tự)
        } else if (upperCmd.startsWith("BACKLOG ")) {
            backlogArgs = cleanCmd.substring(8); // Bỏ qua tiền tố "BACKLOG " (8 ký tự)
        } else {
            backlogArgs = cleanCmd.substring(7); // Bỏ qua tiền tố "BACKLOG" (7 ký tự)
        }
        backlogArgs.trim();
        backlogHandler(backlogArgs);
        return;
    }

    // 2.2. Nhận diện ngầm định (Implicit Backlog): Nếu chuỗi chứa dấu phân cách ';' giữa các lệnh,
    // tự động kích hoạt backlogHandler để tách nhỏ và chạy tuần tự từng sub-command
    if (cleanCmd.indexOf(';') != -1) {
        backlogHandler(cleanCmd);
        return;
    }

    /*
     * NHÁNH 3: PHÂN TÁCH TÊN LỆNH (COMMAND NAME) VÀ THAM SỐ (ARGUMENTS)
     * Quy tắc phân cách: Delimiter đầu tiên xuất hiện có thể là dấu hai chấm ':' hoặc khoảng trắng ' '
     */
    String name = "";
    String arg = "";

    // Tìm chỉ số xuất hiện đầu tiên của dấu ':' và khoảng trắng ' '
    int colonIdx = cleanCmd.indexOf(':');
    int spaceIdx = cleanCmd.indexOf(' ');

    // Lựa chọn delimiter nào xuất hiện sớm hơn để làm ranh giới giữa tên lệnh và tham số
    int delimiterIdx = -1;
    if (colonIdx != -1 && spaceIdx != -1) {
        delimiterIdx = (colonIdx < spaceIdx) ? colonIdx : spaceIdx;
    } else if (colonIdx != -1) {
        delimiterIdx = colonIdx;
    } else if (spaceIdx != -1) {
        delimiterIdx = spaceIdx;
    }

    if (delimiterIdx != -1) {
        name = cleanCmd.substring(0, delimiterIdx);
        arg = cleanCmd.substring(delimiterIdx + 1);
    } else {
        // Lệnh đơn không kèm tham số (ví dụ: "STATUS", "RESTART")
        name = cleanCmd;
        arg = "";
    }

    /*
     * NHÁNH 4: CHUẨN HÓA DẤU NGOẶC KÉP (QUOTE SANITIZATION) VÀ ĐỊNH DẠNG CHUỖI
     */
    name.trim();
    arg.trim();
    while (arg.endsWith(";")) {
        arg = arg.substring(0, arg.length() - 1);
        arg.trim();
    }
    // Tước bỏ cặp dấu ngoặc kép bọc ngoài ("...") nếu tham số hoặc tên lệnh được truyền trong dấu ngoặc kép
    if (name.startsWith("\"") && name.endsWith("\"")) name = name.substring(1, name.length() - 1);
    if (arg.startsWith("\"") && arg.endsWith("\""))   arg = arg.substring(1, arg.length() - 1);

    // Chuyển tên lệnh sang chữ in hoa để đảm bảo tra cứu không phân biệt chữ hoa/chữ thường (case-insensitive)
    name.toUpperCase();

    LOG_DEBUG("Parsed command name: '" + name + "', arg: '" + arg + "'");

    /*
     * NHÁNH 5: TRA CỨU BẢNG BĂM VÀ THỰC THI CALLBACK (Execution Dispatching)
     */
    CommandHandlerFunc handler = nullptr;
    if (cmdFindHandler(name, handler) && handler != nullptr) {
        LOG_DEBUG("Executing handler for: " + name);
        handler(arg);
    } else {
        LOG_WARNING("Command not found: " + name);
    }
}

/** @brief Command handler: Lists acceptable parameters for log level. */
static void listLogLevel(const String &arg) {
    LOG_INFO("Acceptable setLogLevel parameters:");
    LOG_INFO("  0 or DEBUG / LOG_DEBUG / LOG_LEVEL_DEBUG");
    LOG_INFO("  1 or INFO  / LOG_INFO  / LOG_LEVEL_INFO");
    LOG_INFO("  2 or WARNING / LOG_WARNING / LOG_LEVEL_WARNING");
    LOG_INFO("  3 or ERROR / LOG_ERROR / LOG_LEVEL_ERROR");
}

/** @brief Saves current log level setting to NVS storage. */
static void saveLogConfig() {
    {
        core_nvs_save_int("log", "level", (int32_t)core_log_get_level());
        /* lock released */
    }
}

/** @brief Loads log level setting from NVS storage on startup. */
static void loadLogConfig() {
    core_nvs_register_namespace("log");
    {
        int32_t savedLevel = core_nvs_read_int("log", "level", (int32_t)LOG_LEVEL_DEBUG);
        if (savedLevel >= (int32_t)LOG_LEVEL_DEBUG && savedLevel <= (int32_t)LOG_LEVEL_ERROR) {
            core_log_set_level((LogLevel)savedLevel);
        }
        /* lock released */
    }
}

/** @brief Command handler: Sets current log severity level. */
static void setLogLevel(const String &arg) {
    String cleanArg = arg;
    cleanArg.trim();
    cleanArg.toUpperCase();

    LogLevel level = core_log_get_level(); // Default to existing level if invalid

    // Check for numeric string ("0" - "3")
    if (cleanArg.length() == 1 && cleanArg[0] >= '0' && cleanArg[0] <= '3') {
        level = (LogLevel)cleanArg.toInt();
    } 
    // Check for string level names
    else if (cleanArg == "LOG_LEVEL_DEBUG"   || cleanArg == "LOG_DEBUG"   || cleanArg == "DEBUG")   level = LOG_LEVEL_DEBUG;
    else if (cleanArg == "LOG_LEVEL_INFO"    || cleanArg == "LOG_INFO"    || cleanArg == "INFO")    level = LOG_LEVEL_INFO;
    else if (cleanArg == "LOG_LEVEL_WARNING" || cleanArg == "LOG_WARNING" || cleanArg == "WARNING") level = LOG_LEVEL_WARNING;
    else if (cleanArg == "LOG_LEVEL_ERROR"   || cleanArg == "LOG_ERROR"   || cleanArg == "ERROR")   level = LOG_LEVEL_ERROR;
    else {
        LOG_WARNING("Invalid log level arg: " + arg);
        return;
    }

    core_log_set_level(level);
    saveLogConfig();
    LOG_INFO("Set Log Level: " + String(core_log_get_level()) + " (" + levelToStr(core_log_get_level()) + ")");
}

/** @brief Command handler: Prints current log severity level. */
static void getLogLevel(const String &arg) {
    LOG_INFO("Current Log Level: " + String(levelToStr(core_log_get_level())));
}

#if !(defined(ARDUINO_USB_CDC_ON_BOOT) && (ARDUINO_USB_CDC_ON_BOOT > 0))
/** @brief Polls HardwareSerial RX buffer for standard UART interfaces. */
static void processHardwareSerialInput() {
    static String serialBuf = "";
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            serialBuf.trim();
            if (serialBuf.length() > 0) {
                postIncomingCommand(serialBuf);
                serialBuf = "";
            }
        } else {
            serialBuf += c;
        }
    }
}
#endif

void log_task_init(void) {
    core_log_init();

    if (commandQueue == NULL) {
        commandQueue = xQueueCreate(CMD_QUEUE_SIZE, sizeof(CommandPacket));
    }
    
#if defined(ARDUINO_USB_CDC_ON_BOOT) && (ARDUINO_USB_CDC_ON_BOOT > 0)
    Serial.onEvent(ARDUINO_HW_CDC_RX_EVENT, [](void* arg, esp_event_base_t base, int32_t id, void* data) {
        static String serialBuf = "";
        while (Serial.available()) {
            char c = (char)Serial.read();
            if (c == '\n' || c == '\r') {
                serialBuf.trim();
                if (serialBuf.length() > 0) {
                    postIncomingCommand(serialBuf);
                    serialBuf = "";
                }
            } else {
                serialBuf += c;
            }
        }
    });
#endif
}

/* -------------------------------------------------------------------------- */
/*                              PUBLIC FUNCTIONS                              */
/* -------------------------------------------------------------------------- */



/**
 * @brief Registers a command (and its aliases from meta.aliases) into the command map.
 * @param name The command identifier name string.
 * @param handler Function pointer callback to execute when the command is received.
 * @param meta Optional description data and comma-separated alias list.
 * @return true if successfully registered, false if command already exists.
 */
bool register_cmd(const String &name, CommandHandlerFunc handler, const CmdMeta &meta) {
    // Normalize the primary name
    String cleanName = name;
    cleanName.trim();
    cleanName.toUpperCase();

    LOG_DEBUG("Register cmd " + cleanName);

    // Take the map lock for the whole registration (primary + aliases stay consistent)
    SemaphoreHandle_t mtx = cmdMapMutex();
    if (mtx == NULL || xSemaphoreTake(mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        LOG_WARNING("Can't register cmd: " + cleanName + ", registry busy");
        return false;
    }

    // Check if command already exists
    if (commandMap.find(cleanName) != commandMap.end()) {
        xSemaphoreGive(mtx);
        LOG_WARNING("Can't register cmd: " + cleanName + ", already existed");
        return false;
    }

    // Insert the primary command
    commandMap[cleanName] = CmdEntry{handler, meta, false};

    // Insert every alias pointing to the same handler; a clashing alias is skipped, not fatal
    forEachCsv(meta.aliases, [&](String &alias) {
        alias.toUpperCase();
        if (commandMap.find(alias) != commandMap.end()) {
            LOG_WARNING("Skip alias " + alias + " of " + cleanName + ", already existed");
            return;
        }
        commandMap[alias] = CmdEntry{handler, meta, true};
    });

    xSemaphoreGive(mtx);
    LOG_INFO("Register success cmd: " + cleanName);
    return true;
}

void cmd_list_json(Print &out) {
    // Build the document under the lock (copies the strings), serialize after releasing it
    JsonDocument doc;
    JsonArray list = doc["commands"].to<JsonArray>();

    SemaphoreHandle_t mtx = cmdMapMutex();
    if (mtx && xSemaphoreTake(mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        // Export primary commands only; aliases are listed inside their primary entry
        for (const auto &kv : commandMap) {
            if (kv.second.isAlias) continue;
            const CmdMeta &m = kv.second.meta;

            JsonObject o = list.add<JsonObject>();
            o["name"] = kv.first;
            o["info"] = m.info;
            o["usage"] = m.usage;

            // "alias": [...] is always present, empty when the command has none
            JsonArray aliasArr = o["alias"].to<JsonArray>();
            forEachCsv(m.aliases, [&](String &a) { a.toUpperCase(); aliasArr.add(a); });

            // Optional fields are emitted only when set
            if (m.args != nullptr && m.args[0] != '\0') {
                JsonArray argArr = o["args"].to<JsonArray>();
                forEachCsv(m.args, [&](String &a) { argArr.add(a); });
            }
            if (m.files) o["files"] = true;
        }
        xSemaphoreGive(mtx);
    }

    serializeJson(doc, out);
}

/**
 * @brief Thread-safe function to post incoming command from Serial or Web to vLogTask queue.
 * @param cmdText Command text string.
 */
void postIncomingCommand(const String &cmdText) {
    if (commandQueue == NULL) return;

    CommandPacket packet;
    memset(&packet, 0, sizeof(packet));
    strncpy(packet.text, cmdText.c_str(), sizeof(packet.text) - 1);

    if (xQueueSend(commandQueue, &packet, 0) != pdPASS) {
        LOG_WARNING("Command queue full, dropping command: " + cmdText);
    }
}

/**
 * @brief Starts the FreeRTOS Log & Command processing task.
 */
void log_task_start(void) {
    log_task_init();
    xTaskCreatePinnedToCore(
        vLogTask,
        "LogTask",
        4096,
        NULL,
        TASK_PRIORITY_COMMAND,
        NULL,
        1
    );
}

/**
 * @brief FreeRTOS Task function body (Event-driven execution loop for log task).
 */
void vLogTask(void *pvParameters) {
    /* Core engine is already up: services_start() runs after CoreEngine_Start() */
    CommandPacket packet;
    loadLogConfig();
    LOG_INFO("Init log task done. Current level: " + levelToStr(core_log_get_level())); 
    register_cmd(CMD_SET_LOG_LEVEL, setLogLevel,
                 CmdMeta{"Set the log level", "CMD_SET_LEVEL: <level>", "DEBUG,INFO,WARNING,ERROR"});
    register_cmd(CMD_GET_LOG_LEVEL, getLogLevel,
                 CmdMeta{"Show the current log level", "CMD_GET_LEVEL"});
    register_cmd(CMD_LIST_LOG_LEVEL, listLogLevel,
                 CmdMeta{"List the accepted log level values", "CMD_LIST_LEVEL"});
    register_cmd(CMD_RESTART, esp32_restart,
                 CmdMeta{"Restart the device", "ESP32_RESTART"});
    register_cmd(CMD_BACKLOG, backlogHandler,
                 CmdMeta{"Run several commands in order", "BACKLOG: <cmd1>; <cmd2>"});
    register_cmd(CMD_CRASH_TEST, crashTest,
                 CmdMeta{"Crash the device on purpose to test the crash log", "CRASH_TEST: <type>", "0,1,2,3,4,5"});
    register_cmd(CMD_CRASH_TYPES, crashTypes,
                 CmdMeta{"List the crash types of CRASH_TEST", "CRASH_TYPES"});
    LOG_INFO("vLogTask started, sleeping until command arrives...");
    for (;;) {
#if !(defined(ARDUINO_USB_CDC_ON_BOOT) && (ARDUINO_USB_CDC_ON_BOOT > 0))
        /* In case use UART, the callback is can't run in background by interupt, need to check manually per 50 ms */
        processHardwareSerialInput(); // Check the uart recive buffer and post into command Queue if command come in
        TickType_t waitTicks = pdMS_TO_TICKS(50);
#else
        TickType_t waitTicks = portMAX_DELAY;
#endif

        // Sleep on commandQueue (event driven for USB CDC, 50ms polling for HardwareSerial)
        if (commandQueue != NULL && xQueueReceive(commandQueue, &packet, waitTicks) == pdPASS) {
            String cmdText = String(packet.text);

            LOG_DEBUG("vLogTask woke up! Received command: '" + cmdText + "' (Size: " + String(cmdText.length()) + " bytes)");

            execute_cmd(cmdText);
        }
    }
}




