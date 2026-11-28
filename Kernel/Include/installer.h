#ifndef INSTALLER_H
#define INSTALLER_H

#include "os/gui.h"

int64_t installer_run(const os_install_request_t *request);
int64_t installer_maintenance_run(
    const os_maintenance_request_t *request
);

#endif
