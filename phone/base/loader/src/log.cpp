#include "ol_loader/log.hpp"

#include <cstdio>

#include <unistd.h>

#include <ps5/klog.h>

#include "ol_version.hpp"

namespace ol::loader::detail {

namespace {

struct NotificationRequest {
    char unknown[45];
    char message[3075];
};

static_assert(sizeof(NotificationRequest) == 3120, "the request must match the system");

} // namespace

extern "C" int sceKernelSendNotificationRequest(int device, NotificationRequest *request, size_t size, int blocking);

void logLine(const char *line) {
    klog_printf("%s\n", line);
    if (FILE *file = std::fopen(files::log, "a")) {
        std::fprintf(file, "%s\n", line);
        std::fflush(file);
        fsync(fileno(file)); /* the last line has to be there also when the console goes down */
        std::fclose(file);
    }
}

void showNotification(const char *message) {
    static NotificationRequest request;
    TextWriter(request.message).append(version::menuName, " ", version::menu, "\n", message);
    sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
}

} // namespace ol::loader::detail

namespace ol::loader {

void startNewLog() {
    std::rename(files::log, files::previousLog);
}

} // namespace ol::loader
