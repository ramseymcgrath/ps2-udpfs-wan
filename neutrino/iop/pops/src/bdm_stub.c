/*
 * An empty "bdm" library, so that a USB block device driver loaded after this
 * module still loads. Nothing is ever connected to it.
 *
 * From UDPFS Assault, Copyright (c) 2026 Okeanos, licensed under the Academic
 * Free License version 2.0.
 */
#include <bdm.h>

void bdm_connect_bd(struct block_device *bd)
{
    (void)bd;
}

void bdm_disconnect_bd(struct block_device *bd)
{
    (void)bd;
}

void bdm_connect_fs(struct file_system *fs)
{
    (void)fs;
}

void bdm_disconnect_fs(struct file_system *fs)
{
    (void)fs;
}

void bdm_get_bd(struct block_device **pbd, unsigned int count)
{
    unsigned int i;

    for (i = 0; i < count; i++)
        pbd[i] = NULL;
}

void bdm_RegisterCallback(bdm_cb cb)
{
    (void)cb;
}
