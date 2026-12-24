// SPDX-License-Identifier: MIT
#pragma once
#include <gio/gio.h>

struct cast {
    GDBusConnection *bus;
    char *session;
    guint32 node;
    guint64 serial;
    guint32 source_type;
    gint32 x, y;
};

int cast_open(struct cast *cast);
void cast_close(struct cast *cast);
