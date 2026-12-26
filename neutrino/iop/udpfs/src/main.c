#include <loadcore.h>
#include <irx.h>

#include "main.h"
#include "udpfs_core.h"

#ifdef FEATURE_UDPFS_BD
int udpfs_bd_init(void);
#endif
#ifdef FEATURE_UDPFS_IOMAN
int udpfs_init(void);
#endif
#ifdef FEATURE_UDPFS_FHI
int fhi_init(int argc, char *argv[]);
#endif

IRX_ID(MODNAME, 0x2, 0x1A);

#ifdef FEATURE_UDPFS_FHI
extern struct irx_export_table _exp_fhi __attribute__((section("data")));
#endif

int _start(int argc, char *argv[])
{
    udpfs_core_parse_args(argc, argv); /* server= key= */

    /* Start udpfs as local IOP file system: "udpfs:" */
#ifdef FEATURE_UDPFS_IOMAN
    udpfs_init();
#endif

    /* Start udpfs as BDM block device */
#ifdef FEATURE_UDPFS_BD
    udpfs_bd_init();
#endif

    /* Start udpfs FHI interface */
#ifdef FEATURE_UDPFS_FHI
    if (RegisterLibraryEntries(&_exp_fhi) != 0) {
        M_DEBUG("udpfs: module already loaded\n");
        return MODULE_NO_RESIDENT_END;
    }
    fhi_init(argc, argv); /* ra= rawin= ddepth= mtu= rlim= */
#endif

    /* Always resident, even when the init failed: the network thread, its
     * alarm and the udp_bind _ist hook may be live, and they all point into
     * this module (see udprdma_destroy). A failed variant is inert (no
     * device / exports that return errors). */
    return MODULE_RESIDENT_END;
}
