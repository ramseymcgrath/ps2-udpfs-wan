#ifndef HOST_BDM_H
#define HOST_BDM_H

#include <stddef.h>

struct block_device;
struct file_system;
typedef void (*bdm_cb)(int event);

void bdm_connect_bd(struct block_device *bd);
void bdm_disconnect_bd(struct block_device *bd);
void bdm_connect_fs(struct file_system *fs);
void bdm_disconnect_fs(struct file_system *fs);
void bdm_get_bd(struct block_device **pbd, unsigned int count);
void bdm_RegisterCallback(bdm_cb cb);

#endif
