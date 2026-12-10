#ifndef __UDPFS_SUPPORT_H
#define __UDPFS_SUPPORT_H

#include "include/iosupport.h"

#define UDPFS_MODE_UPDATE_DELAY 300

// Init the udpfs: network-filesystem device (loads the UDPFS ioman IRX chain). GUI must be already
// initialized, used by GUI to start UDPFS mode.
void udpfsInit(item_list_t *itemList);
// Module-only deinitialization, without the GUI's knowledge.
void udpfsDeinitModules(void);
// 1 if the UDPFS NIC stack is loaded (SMB must not load on top).
int udpfsGetModulesLoaded(void);
item_list_t *udpfsGetObject(int initOnly);

#endif
