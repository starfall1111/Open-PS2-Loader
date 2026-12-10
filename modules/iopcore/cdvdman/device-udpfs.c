/*
 * UDPFS Files games on the OPL core. The menu opened the ISO on udpfs_ioman and kept it open across
 * the IOP reset; cdvdman_settings.iso_handle is the server's handle for it (ioctl2 0x80). After the
 * reset the EE core loads udpfs_smap, udpfs_ministack and udpfs_fhi, which reconnects to the server
 * and reads 512-byte sectors of that handle. A disc sector is four of them.
 *
 * Protocol layer and the fhi library are vendored verbatim from RiptOPL; this driver only binds the
 * fhi exports to the cdvdman device interface. VMC page I/O over UDPFS is deferred (see mcemu).
 */

#include <stdint.h>

#include "internal.h"

#include "device.h"
#include "cdvdman_bdm_fragment_rpc.h"

extern struct cdvdman_settings_udpfs cdvdman_settings;

// udpfs_fhi's "udpfsfhi" library: [4] read, [5] connected, [6] write
// (modules/network/udpfs_fhi/src/exports.tab).
static int (*fp_udpfs_fhi_read)(int handle, void *buffer, u32 sector, u32 count);
static int (*fp_udpfs_fhi_connected)(void);

static int udpfs_io_sema;
// 0 until DeviceFSInit saw the session up. A failed or timed-out init leaves it 0 so reads fail fast
// with SCECdErREAD instead of every read waiting out a server that is not there.
static int udpfs_dev_ready;

// How long to wait for the server: at start, and again when a read finds the session down.
#define UDPFS_WAIT_POLLS 300 // 30 s of 100 ms polls; the watchdog in udpfs_fhi re-discovers every ~6 s

void DeviceInit(void)
{
    iop_sema_t sema;

    DPRINTF("%s\n", __func__);

    sema.initial = 1;
    sema.max = 1;
    sema.option = 0;
    sema.attr = SA_THPRI;
    udpfs_io_sema = CreateSema(&sema);
}

void DeviceDeinit(void)
{
    DPRINTF("%s\n", __func__);
}

int DeviceReady(void)
{
    return SCECdComplete;
}

static int udpfs_wait_connected(void)
{
    int tries;

    for (tries = 0; tries < UDPFS_WAIT_POLLS; tries++) {
        if (fp_udpfs_fhi_connected && fp_udpfs_fhi_connected())
            return 1;
        DelayThread(100 * 1000); // 100ms
    }
    return 0;
}

int DeviceFSInit(void)
{
    modinfo_t info;

    DPRINTF("%s\n", __func__);

    // getModInfo leaves info.exports unset when the library is not resident, so check it first.
    if (!getModInfo("udpfsfhi", &info)) {
        udpfs_dev_ready = 0;
        DPRINTF("DeviceFSInit: udpfs_fhi not resident -- reads will fail fast\n");
        return 0;
    }
    fp_udpfs_fhi_read = (void *)info.exports[4];
    fp_udpfs_fhi_connected = (void *)info.exports[5];

    DPRINTF("Waiting for the UDPFS server (handle %d)...\n", (int)cdvdman_settings.iso_handle);
    udpfs_dev_ready = udpfs_wait_connected();
    DPRINTF("Waiting for the UDPFS server...%s\n", udpfs_dev_ready ? "connected" : "TIMED OUT -- reads will fail fast");
    return 0;
}

void DeviceLock(void)
{
    DPRINTF("%s\n", __func__);
    WaitSema(udpfs_io_sema);
}

void DeviceUnmount(void)
{
    DPRINTF("%s\n", __func__);
}

void DeviceStop(void)
{
    DPRINTF("%s\n", __func__);
}

// Shared by disc reads; only used with udpfs_io_sema held.
static u8 bounce[2048] __attribute__((aligned(64)));

// One attempt at a run of disc sectors, through a bounce buffer when the caller's is not word
// aligned (the ZSO reader can pass one; the network receive path writes words).
static int udpfs_read_once(u32 lsn, void *buffer, unsigned int sectors)
{
    u8 *p = buffer;

    if (((u32)buffer & 3) == 0)
        return fp_udpfs_fhi_read(cdvdman_settings.iso_handle, buffer, lsn * 4, sectors * 4) == (int)(sectors * 4);

    while (sectors > 0) {
        if (fp_udpfs_fhi_read(cdvdman_settings.iso_handle, bounce, lsn * 4, 4) != 4)
            return 0;
        memcpy(p, bounce, 2048);
        p += 2048;
        lsn++;
        sectors--;
    }
    return 1;
}

int DeviceReadSectors(u32 lsn, void *buffer, unsigned int sectors)
{
    int rv = SCECdErNO;
    int attempt;

    DPRINTF("%s(%u, 0x%p, %u)\n", __func__, lsn, buffer, sectors);

    if (fp_udpfs_fhi_read == NULL)
        return SCECdErREAD;

    WaitSema(udpfs_io_sema);
    if (!udpfs_dev_ready) {
        // Init never saw the server. One cheap check per read: a server started late recovers here.
        if (!fp_udpfs_fhi_connected || !fp_udpfs_fhi_connected()) {
            SignalSema(udpfs_io_sema);
            return SCECdErREAD;
        }
        udpfs_dev_ready = 1;
    }

    // A dropped session is re-discovered by udpfs_fhi's watchdog; wait for it once per attempt rather
    // than failing the game's read on the first blip. The server kept our handle, so the read resumes.
    for (attempt = 0; attempt < 3; attempt++) {
        if (udpfs_read_once((u32)lsn, buffer, sectors))
            break;
        // No wait after the last attempt: it would only delay the error.
        if (attempt < 2 && !udpfs_wait_connected())
            attempt = 3;
    }
    if (attempt >= 3) {
        DPRINTF("%s: read failed, sector: %u, count: %u\n", __func__, (unsigned int)lsn, sectors);
        rv = SCECdErREAD;
    }
    SignalSema(udpfs_io_sema);

    return rv;
}

// UDPFS 不走 BDM 碎片表；与 SMB / legacy HDD 一样提供同名空 stub，仅供共用 cdvdfsv 导出表解析。
void cdvdman_register_bdm_fragment_rpc(SifRpcDataQueue_t *qd)
{
    (void)qd;
}
