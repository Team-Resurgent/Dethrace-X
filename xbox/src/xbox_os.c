/* xbox_os.c -- the harness's OS layer (harness/os.h) on the Xbox: files and folders through the RXDK's libc (its
 * working directory is D:\, where default.xbe is), no console, no network yet. */
#include "harness/os.h"
#include "harness/config.h"

#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <strings.h>

static DIR* directory_iterator;
static char name_buf[1024];

void OS_InstallSignalHandler(char* program_name) {
    (void)program_name;
}

void OS_RemoveSignalHandler(void) {
}

char* OS_GetNextFileInDirectory(void) {
    struct dirent* entry;

    if (directory_iterator == NULL) {
        return NULL;
    }
    while ((entry = readdir(directory_iterator)) != NULL) {
        if (entry->d_type == DT_REG) {
            return entry->d_name;
        }
    }
    closedir(directory_iterator);
    directory_iterator = NULL;
    return NULL;
}

char* OS_GetFirstFileInDirectory(char* path) {
    if (directory_iterator != NULL) {
        closedir(directory_iterator);
    }
    directory_iterator = opendir(path);
    if (directory_iterator == NULL) {
        return NULL;
    }
    return OS_GetNextFileInDirectory();
}

/* The Xbox's file systems ignore case, so a plain open does what the PC's case-insensitive search does. */
FILE* OS_fopen(const char* pathname, const char* mode) {
    FILE* f = fopen(pathname, mode);
    if (f == NULL && harness_game_config.verbose) {
        xbx_log("Failed to open \"%s\" (%s)\n", pathname, strerror(errno));
    }
    return f;
}

size_t OS_ConsoleReadPassword(char* pBuffer, size_t pBufferLen) {
    if (pBufferLen > 0) {
        pBuffer[0] = '\0';
    }
    return 0;
}

char* OS_Dirname(const char* path) {
    char* p;

    strncpy(name_buf, path, sizeof(name_buf) - 1);
    name_buf[sizeof(name_buf) - 1] = '\0';
    p = name_buf + strlen(name_buf);
    while (p > name_buf && p[-1] != '/' && p[-1] != '\\') {
        p--;
    }
    if (p == name_buf) {
        strcpy(name_buf, ".");
    } else {
        p[-1] = '\0';
        if (name_buf[0] == '\0' || (name_buf[1] == ':' && name_buf[2] == '\0')) {
            p[-1] = '\\';
            p[0] = '\0';
        }
    }
    return name_buf;
}

char* OS_Basename(const char* path) {
    const char* p = path + strlen(path);

    while (p > path && p[-1] != '/' && p[-1] != '\\') {
        p--;
    }
    strncpy(name_buf, p, sizeof(name_buf) - 1);
    name_buf[sizeof(name_buf) - 1] = '\0';
    return name_buf;
}

/* default.xbe's folder: the disc (or the folder on the hard disk it was started from) */
char* OS_GetWorkingDirectory(char* argv0) {
    (void)argv0;
    strcpy(name_buf, "D:\\");
    return name_buf;
}

/* No per-user folder: dethrace.ini is read from beside default.xbe. */
int OS_GetPrefPath(char* dest, char* name) {
    (void)dest;
    (void)name;
    return -1;
}

int OS_GetAdapterAddress(char* name, void* pSockaddr_in) {
    (void)name;
    (void)pSockaddr_in;
    return 0;
}

int OS_InitSockets(void) {
    return -1;
}

void OS_CleanupSockets(void) {
}

int OS_GetLastSocketError(void) {
    return 0;
}

int OS_SetSocketNonBlocking(int socket) {
    (void)socket;
    return -1;
}

int OS_CloseSocket(int socket) {
    (void)socket;
    return 0;
}
