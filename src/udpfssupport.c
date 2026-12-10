#include "include/opl.h"
#include "include/lang.h"
#include "include/gui.h"
#include "include/supportbase.h"
#include "include/udpfssupport.h"
#include "include/util.h"
#include "include/renderman.h"
#include "include/themes.h"
#include "include/textures.h"
#include "include/ioman.h"
#include "include/system.h"
#include "include/extern_irx.h"
#include "include/cheatman.h"
#include "modules/iopcore/common/cdvd_config.h"

#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>

#include <string.h>

// udpfs is a network FILESYSTEM device: the iomanX device "udpfs:" is served by the udpfs_ioman IRX
// chain (smap -> ministack(ip=) -> udpfs_ioman). Games are read straight off "udpfs:/". In game the EE
// core reloads udpfs_smap -> udpfs_ministack -> udpfs_fhi, which reads the ISO by the server handle the
// menu kept open (see modules/iopcore/cdvdman/device-udpfs.c).
static char udpfsPrefix[40]; // full path to the folder that holds all the games ("udpfs:/")
static char *udpfsBase;
static int udpfsULSizePrev = -2;
static time_t udpfsModifiedCDPrev;
static time_t udpfsModifiedDVDPrev;
static int udpfsGameCount = 0;
static unsigned char udpfsModulesLoaded = 0;
static base_game_info_t *udpfsGames = NULL;

// forward declaration
static item_list_t udpfsGameList;

// Load the UDPFS ioman IRX chain ONCE per boot: smap (NIC) -> ministack (static ip= arg) ->
// udpfs_ioman (registers the "udpfs:" iomanX device). The ministack has no DHCP client, so it needs
// the PS2's static IP as an "ip=A.B.C.D" arg. The server is found by broadcast discovery, so no server
// IP/port is configured here (protocol constants live in the vendored transport).
static void udpfsLoadModules(void)
{
    char ipArg[24];

    LOG("UDPFSSUPPORT LoadModules\n");

    if (udpfsModulesLoaded)
        return;

    sysInitDev9();

    LOG("[UDPFS_SMAP]:\n");
    if (sysLoadModuleBuffer(&udpfs_smap_irx, size_udpfs_smap_irx, 0, NULL) >= 0) {
        snprintf(ipArg, sizeof(ipArg), "ip=%d.%d.%d.%d", ps2_ip[0], ps2_ip[1], ps2_ip[2], ps2_ip[3]);
        LOG("[UDPFS_MINISTACK]:\n");
        if (sysLoadModuleBuffer(&udpfs_ministack_irx, size_udpfs_ministack_irx, (int)strlen(ipArg) + 1, ipArg) >= 0) {
            LOG("[UDPFS_IOMAN]:\n");
            if (sysLoadModuleBuffer(&udpfs_ioman_irx, size_udpfs_ioman_irx, 0, NULL) >= 0) {
                udpfsModulesLoaded = 1;
                LOG("UDPFSSUPPORT Modules loaded\n");
                return;
            }
        }
    }

    LOG("UDPFSSUPPORT: module chain failed to load\n");
}

void udpfsDeinitModules(void)
{
    // The ministack socket is load-once (no udp_unbind); there is no safe per-module teardown. Forget
    // the latch so a later IOP reset can reload the chain.
    udpfsModulesLoaded = 0;
}

int udpfsGetModulesLoaded(void)
{
    return udpfsModulesLoaded;
}

void udpfsInit(item_list_t *itemList)
{
    LOG("UDPFSSUPPORT Init\n");

    udpfsBase = "udpfs:";
    // The games live directly at the device root; no share/prefix to prepend (unlike SMB).
    snprintf(udpfsPrefix, sizeof(udpfsPrefix), "udpfs:/");
    udpfsULSizePrev = -2;
    udpfsModifiedCDPrev = 0;
    udpfsModifiedDVDPrev = 0;
    udpfsGameCount = 0;
    udpfsGames = NULL;

    ioPutRequest(IO_CUSTOM_SIMPLEACTION, &udpfsLoadModules);
    udpfsGameList.enabled = 1;
}

item_list_t *udpfsGetObject(int initOnly)
{
    if (initOnly && !udpfsGameList.enabled)
        return NULL;
    return &udpfsGameList;
}

static int udpfsNeedsUpdate(item_list_t *itemList)
{
    int result = 0;

    if (udpfsULSizePrev == -2)
        result = 1;

    struct stat st;
    char path[256];

    snprintf(path, sizeof(path), "%sCD", udpfsPrefix);
    if (stat(path, &st) != 0)
        st.st_mtime = 0;
    if (udpfsModifiedCDPrev != st.st_mtime) {
        udpfsModifiedCDPrev = st.st_mtime;
        result = 1;
    }

    snprintf(path, sizeof(path), "%sDVD", udpfsPrefix);
    if (stat(path, &st) != 0)
        st.st_mtime = 0;
    if (udpfsModifiedDVDPrev != st.st_mtime) {
        udpfsModifiedDVDPrev = st.st_mtime;
        result = 1;
    }

    if (!sbIsSameSize(udpfsPrefix, udpfsULSizePrev))
        result = 1;

    return result;
}

static int udpfsUpdateGameList(item_list_t *itemList)
{
    if ((sbReadList(&udpfsGames, udpfsPrefix, &udpfsULSizePrev, &udpfsGameCount)) < 0) {
        LOG("UDPFSSUPPORT: game list read error\n");
    }
    return udpfsGameCount;
}

static int udpfsGetGameCount(item_list_t *itemList)
{
    return udpfsGameCount;
}

static void *udpfsGetGame(item_list_t *itemList, int id)
{
    return (void *)&udpfsGames[id];
}

static char *udpfsGetGameName(item_list_t *itemList, int id)
{
    return udpfsGames[id].name;
}

static int udpfsGetGameNameLength(item_list_t *itemList, int id)
{
    if (udpfsGames[id].format != GAME_FORMAT_USBLD)
        return ISO_GAME_NAME_MAX + 1;
    else
        return UL_GAME_NAME_MAX + 1;
}

static char *udpfsGetGameStartup(item_list_t *itemList, int id)
{
    return udpfsGames[id].startup;
}

static void udpfsDeleteGame(item_list_t *itemList, int id)
{
    sbDelete(&udpfsGames, udpfsPrefix, "/", udpfsGameCount, id);
    udpfsULSizePrev = -2;
}

static void udpfsRenameGame(item_list_t *itemList, int id, char *newName)
{
    sbRename(&udpfsGames, udpfsPrefix, "/", udpfsGameCount, id, newName);
    udpfsULSizePrev = -2;
}

static void udpfsLaunchGame(item_list_t *itemList, int id, config_set_t *configSet)
{
    int index, compatmask, result;
    int EnablePS2Logo = 0;
    char partname[256], filename[32];
    base_game_info_t *game = &udpfsGames[id];
    struct cdvdman_settings_udpfs *settings;
    u32 layer1_start;
    u64 isoBytes = 0;

    compatmask = sbPrepare(game, configSet, size_udpfs_cdvdman_irx, udpfs_cdvdman_irx, &index);
    if (compatmask < 0) // patch zone not found: `index` is unset
        return;
    settings = (struct cdvdman_settings_udpfs *)((u8 *)udpfs_cdvdman_irx + index);

    sbCreatePath(game, partname, udpfsPrefix, "/", 0);

    // Size bounds cdvdman's out-of-range reads; an unknown size keeps the driver on the PVD.
    int fd = open(partname, O_RDONLY, 0666);
    if (fd >= 0) {
        s64 bytes = lseek64(fd, 0, SEEK_END);
        if (bytes > 0)
            isoBytes = (u64)bytes;
        close(fd);
    }

    if (gPS2Logo) {
        fd = open(partname, O_RDONLY, 0666);
        if (fd >= 0) {
            EnablePS2Logo = CheckPS2Logo(fd, 0);
            close(fd);
        }
    }

    layer1_start = sbGetISO9660MaxLBA(partname);
    if (sbProbeISO9660(partname, game, layer1_start) != 0) {
        layer1_start = 0;
        LOG("DVD detected.\n");
    } else {
        layer1_start -= 16;
        LOG("DVD-DL layer 1 @ sector 0x%lx.\n", layer1_start);
    }
    settings->common.layer1_start = layer1_start;

    if ((result = sbLoadCheats(udpfsPrefix, game->startup)) < 0) {
        switch (result) {
            case -ENOENT:
                guiWarning(_l(_STR_NO_CHEATS_FOUND), 10);
                break;
            default:
                guiWarning(_l(_STR_ERR_CHEATS_LOAD_FAILED), 10);
        }
    }

    if (configGetStrCopy(configSet, CONFIG_ITEM_ALTSTARTUP, filename, sizeof(filename)) == 0)
        strcpy(filename, game->startup);

    // Open the ISO last and never close it: the server's handle is the game's disc until reset. The
    // handle travels to cdvdman in settings->iso_handle; udpfs_fhi reads it after the IOP reset.
    int iso_file = fileXioOpen(partname, 1, 0666); // FIO_O_RDONLY
    int iso_handle = iso_file >= 0 ? fileXioIoctl2(iso_file, 0x80, NULL, 0, NULL, 0) : -1;
    if (iso_handle < 0) {
        LOG("UDPFSSUPPORT: cannot open %s for the OPL core (fd %d, handle %d)\n", partname, iso_file, iso_handle);
        if (iso_file >= 0)
            fileXioClose(iso_file);
        guiWarning(_l(_STR_ERR_FILE_INVALID), 8);
        sbUnprepare(&settings->common);
        return;
    }
    settings->iso_handle = iso_handle;

    // udpfs_fhi owns the network adapter in game: the game's own DEV9 and SMAP are faked, as for UDPBD.
    settings->common.fakemodule_flags |= FAKE_MODULE_FLAG_DEV9;
    settings->common.fakemodule_flags |= FAKE_MODULE_FLAG_SMAP;

    deinit(NO_EXCEPTION, itemList->mode); // CAREFUL: deinit frees the game lists, and with it `game`

    // VMC over UDPFS is not wired yet: pass no mcemu IRX.
    sysLaunchLoaderElf(filename, "UDPFS_MODE", size_udpfs_cdvdman_irx, udpfs_cdvdman_irx, 0, NULL, EnablePS2Logo, compatmask);
}

static config_set_t *udpfsGetConfig(item_list_t *itemList, int id)
{
    return sbPopulateConfig(&udpfsGames[id], udpfsPrefix, "/");
}

static int udpfsGetImage(item_list_t *itemList, char *folder, int isRelative, char *value, char *suffix, GSTEXTURE *resultTex, short psm)
{
    char path[256];
    if (isRelative)
        snprintf(path, sizeof(path), "%s%s/%s_%s", udpfsPrefix, folder, value, suffix);
    else
        snprintf(path, sizeof(path), "%s%s_%s", folder, value, suffix);
    return texDiscoverLoad(resultTex, path, -1);
}

static int udpfsGetTextId(item_list_t *itemList)
{
    return _STR_NET_GAMES;
}

static int udpfsGetIconId(item_list_t *itemList)
{
    return ETH_ICON;
}

// This may be called, even if udpfsInit() was not.
static void udpfsCleanUp(item_list_t *itemList, int exception)
{
    if (udpfsGameList.enabled) {
        LOG("UDPFSSUPPORT CleanUp\n");
        free(udpfsGames);
    }
}

// This may be called, even if udpfsInit() was not.
static void udpfsShutdown(item_list_t *itemList)
{
    if (udpfsGameList.enabled) {
        LOG("UDPFSSUPPORT Shutdown\n");
        free(udpfsGames);
    }

    udpfsDeinitModules();

    // Only shut down dev9 from here, if it was initialized from here before.
    if (udpfsModulesLoaded)
        sysShutdownDev9();
}

// VMC over UDPFS is not implemented in this build; report the card as unavailable.
static int udpfsCheckVMC(item_list_t *itemList, char *name, int createSize)
{
    return -1;
}

static char *udpfsGetPrefix(item_list_t *itemList)
{
    return udpfsPrefix;
}

static item_list_t udpfsGameList = {
    UDPFS_MODE, 1, 0, 0, MENU_MIN_INACTIVE_FRAMES, UDPFS_MODE_UPDATE_DELAY, NULL, NULL, &udpfsGetTextId, &udpfsGetPrefix, &udpfsInit, &udpfsNeedsUpdate,
    &udpfsUpdateGameList, &udpfsGetGameCount, &udpfsGetGame, &udpfsGetGameName, &udpfsGetGameNameLength, &udpfsGetGameStartup, &udpfsDeleteGame, &udpfsRenameGame,
    &udpfsLaunchGame, &udpfsGetConfig, &udpfsGetImage, &udpfsCleanUp, &udpfsShutdown, &udpfsCheckVMC, &udpfsGetIconId};
