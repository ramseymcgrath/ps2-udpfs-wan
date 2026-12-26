#ifndef HOST_IRX_H
#define HOST_IRX_H

struct irx_export_table {
    int unused;
};

#define IRX_ID(name, major, minor) const char *const _irx_id = name

#endif
