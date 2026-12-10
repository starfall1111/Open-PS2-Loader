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

// udpfs 是网络文件系统设备：菜单态由 udpfs_ioman IRX 链（smap -> ministack(ip=) -> udpfs_ioman）
// 注册 iomanX 设备 "udpfs:"，游戏直接从 "udpfs:/" 读取。进入游戏后 EE core 重新加载
// udpfs_smap -> udpfs_ministack -> udpfs_fhi，由 fhi 按菜单一直保持打开的服务器句柄读 ISO。
// 协议层原样来自 RiptOPL，不自创包格式。
static char udpfsPrefix[40]; // 存放全部游戏的目录前缀（"udpfs:/"）
static int udpfsULSizePrev = -2;
static time_t udpfsModifiedCDPrev;
static time_t udpfsModifiedDVDPrev;
static int udpfsGameCount = 0;
static unsigned char udpfsModulesLoaded = 0;
static base_game_info_t *udpfsGames = NULL;

// forward declaration
static item_list_t udpfsGameList;

// 菜单态只加载一次 udpfs_ioman IRX 链：smap（网卡）-> ministack（静态 ip= 参数）->
// udpfs_ioman（注册 "udpfs:" 设备）。ministack 没有 DHCP 客户端，需要 PS2 静态 IP 作为
// "ip=A.B.C.D" 参数。服务器靠广播发现，这里不配置服务器 IP/端口（协议常量在 vendored 传输层）。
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
    // ministack 套接字为一次性加载（无 udp_unbind），没有安全的逐模块卸载。仅清掉加载标记，
    // 让后续 IOP 复位后可以重新加载整条链。
    udpfsModulesLoaded = 0;
}

int udpfsGetModulesLoaded(void)
{
    return udpfsModulesLoaded;
}

void udpfsInit(item_list_t *itemList)
{
    LOG("UDPFSSUPPORT Init\n");

    // 游戏直接位于设备根目录，不像 SMB 那样需要共享/前缀。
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
    int index, compatmask;
    int EnablePS2Logo = 0;
    char partname[256], filename[32];
    base_game_info_t *game = &udpfsGames[id];
    struct cdvdman_settings_udpfs *settings;
    u32 layer1_start;

    compatmask = sbPrepare(game, configSet, size_udpfs_cdvdman_irx, udpfs_cdvdman_irx, &index, gAutoMode1);
    if (compatmask < 0) // 补丁区未找到：`index` 未赋值
        return;
    settings = (struct cdvdman_settings_udpfs *)((u8 *)(&udpfs_cdvdman_irx) + index);

    sbCreatePath(game, partname, udpfsPrefix, "/", 0);

    if (gPS2Logo) {
        int fd = open(partname, O_RDONLY, 0666);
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

    int cheatRes;
    if ((cheatRes = sbLoadCheats(udpfsPrefix, game->startup, game->name, configSet)) < 0) {
        switch (cheatRes) {
            case -ENOENT:
                guiWarning(_l(_STR_NO_CHEATS_FOUND), 10);
                break;
            default:
                guiWarning(_l(_STR_ERR_CHEATS_LOAD_FAILED), 10);
        }
    }

    /* 界面/列表 ID 必须在 deinit 释放 game 之前拷出；filename 仍为实际引导 ELF。 */
    char gameid[GAME_STARTUP_MAX];
    memcpy(gameid, game->startup, GAME_STARTUP_MAX - 1);
    gameid[GAME_STARTUP_MAX - 1] = '\0';

    if (configGetStrCopy(configSet, CONFIG_ITEM_ALTSTARTUP, filename, sizeof(filename)) == 0)
        sbGetStartupExecNameForLaunch(partname, game->startup, filename, sizeof(filename) - 1);

    // 最后打开 ISO 且不关闭：服务器句柄就是复位前的游戏光盘。句柄经 settings->iso_handle 带到
    // cdvdman；复位后 udpfs_fhi 凭它读盘。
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

    deinit(NO_EXCEPTION, itemList->mode); // 注意：deinit 会释放游戏列表，连带释放 `game`

    // 游戏内网卡归 udpfs_fhi 所有：像 UDPBD 一样伪造游戏自带的 DEV9 和 SMAP。
    settings->common.fakemodule_flags |= FAKE_MODULE_FLAG_DEV9;
    settings->common.fakemodule_flags |= FAKE_MODULE_FLAG_SMAP;

    // UDPFS 上的 VMC 尚未接通：不携带 mcemu IRX。
    sysLaunchLoaderElf(filename, gameid, "UDPFS_MODE", size_udpfs_cdvdman_irx, udpfs_cdvdman_irx, 0, 0, NULL, EnablePS2Logo, compatmask, NULL, 0);
}

static config_set_t *udpfsGetConfig(item_list_t *itemList, int id)
{
    return sbPopulateConfig(&udpfsGames[id], udpfsPrefix, "/");
}

static int udpfsGetImage(item_list_t *itemList, char *folder, int isRelative, char *value, char *suffix, GSTEXTURE *resultTex, short psm, int id, int compactBackground)
{
    char path[256];
    if (isRelative)
        snprintf(path, sizeof(path), "%s%s/%s_%s", udpfsPrefix, folder, value, suffix);
    else
        snprintf(path, sizeof(path), "%s%s_%s", folder, value, suffix);
    return texDiscoverLoadEx(resultTex, path, -1, gEnableJpg, texSuffixDropsAlpha(suffix), compactBackground);
}

static int udpfsGetTextId(item_list_t *itemList)
{
    return _STR_NET_GAMES;
}

static int udpfsGetIconId(item_list_t *itemList)
{
    return ETH_ICON;
}

// 即使 udpfsInit() 未被调用，本函数也可能被触发。
static void udpfsCleanUp(item_list_t *itemList, int exception)
{
    if (udpfsGameList.enabled) {
        LOG("UDPFSSUPPORT CleanUp\n");
        free(udpfsGames);
    }
}

// 即使 udpfsInit() 未被调用，本函数也可能被触发。
static void udpfsShutdown(item_list_t *itemList)
{
    if (udpfsGameList.enabled) {
        LOG("UDPFSSUPPORT Shutdown\n");
        free(udpfsGames);
    }

    udpfsDeinitModules();

    // 只有本模块之前初始化过 dev9 时，才从这里关闭它。
    if (udpfsModulesLoaded)
        sysShutdownDev9();
}

// 本构建尚未实现 UDPFS 上的 VMC：返回记忆卡不可用。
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
