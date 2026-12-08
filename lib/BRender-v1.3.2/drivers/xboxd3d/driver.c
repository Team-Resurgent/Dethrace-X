#include "drv.h"

br_device* BR_EXPORT BrDrv1XboxD3DBegin(const char* arguments) {
    return DeviceGLAllocate("xboxd3d", arguments);
}
