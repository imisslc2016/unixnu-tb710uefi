/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host test with MdePkg/Include and MdePkg/Include/X64, -fshort-wchar.
 * All firmware operations are mocks over a single memory buffer.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#ifndef TB710FU_MACOS
#define TB710FU_MACOS 1
#endif
#ifndef TB710FU_RAM_GIB
#define TB710FU_RAM_GIB 12
#endif
#include "../Platform/Lenovo/tb710fuPkg/Applications/Tb710fuMenu/Tb710fuMenuReturn.h"

enum fault {
    OK, ABSENT, NO_VOLUME, NO_FS, DENIED, READ_ONLY, DIRECTORY, BAD_SIZE,
    NO_INFO, SHORT_INFO, READ_ERROR, SHORT_READ, ROOT_CLOSE, SEEK_ERROR,
    WRITE_ERROR, SHORT_WRITE, FLUSH_ERROR, FILE_CLOSE, LOST_WRITE,
    REOPEN_ERROR, BAD_READBACK, CHANGED
};
static struct {
    UINT8 data[4096];
    enum fault fault;
    unsigned opens, reads, writes, flushes, writable, pos;
    int root_open, file_open, rw;
} m;

EFI_GUID gEfiFileInfoGuid, gEfiSimpleFileSystemProtocolGuid;
static EFI_FILE_PROTOCOL file, root;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs;
static EFI_BOOT_SERVICES services;
EFI_BOOT_SERVICES *gBS = &services;

VOID *EFIAPI CopyMem(VOID *out, const VOID *in, UINTN n) {
    return memcpy(out, in, n);
}
INTN EFIAPI CompareMem(const VOID *a, const VOID *b, UINTN n) {
    return memcmp(a, b, n);
}
static EFI_STATUS EFIAPI handle(EFI_HANDLE vol, EFI_GUID *id, VOID **out) {
    assert(vol == &fs && id == &gEfiSimpleFileSystemProtocolGuid);
    *out = &fs;
    return m.fault == NO_FS ? EFI_UNSUPPORTED : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *self, EFI_FILE_PROTOCOL **out) {
    assert(self == &fs && !m.root_open && !m.file_open);
    if (m.fault == NO_VOLUME) return EFI_DEVICE_ERROR;
    *out = &root;
    m.root_open = 1;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI open_file(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **out,
                                    CHAR16 *name, UINT64 mode, UINT64 attr) {
    static const CHAR16 expected[] = L"\\EFI\\TB710FU\\STATE\\MENU.RTN";
    assert(self == &root && m.root_open && !m.file_open);
    assert(!memcmp(name, expected, sizeof expected) && attr == 0);
    assert(mode == EFI_FILE_MODE_READ || mode == (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE));
    m.opens++;
    if (m.fault == ABSENT) return EFI_NOT_FOUND;
    if (m.fault == REOPEN_ERROR && m.writes) return EFI_DEVICE_ERROR;
    m.rw = (mode & EFI_FILE_MODE_WRITE) != 0;
    if (m.rw) {
        m.writable++;
        if (m.fault == DENIED) return EFI_ACCESS_DENIED;
        if (m.fault == CHANGED) m.data[100] ^= 1;
    }
    m.file_open = 1;
    m.pos = 0;
    *out = &file;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI close_file(EFI_FILE_PROTOCOL *self) {
    if (self == &root) {
        assert(m.root_open);
        m.root_open = 0;
        return m.fault == ROOT_CLOSE ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    }
    assert(self == &file && m.file_open);
    m.file_open = 0;
    return m.rw && m.fault == FILE_CLOSE ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI info(EFI_FILE_PROTOCOL *self, EFI_GUID *id, UINTN *len, VOID *out) {
    EFI_FILE_INFO *i = out;
    assert(self == &file && m.file_open && id == &gEfiFileInfoGuid && *len >= sizeof *i);
    if (m.fault == NO_INFO) return EFI_DEVICE_ERROR;
    *len = m.fault == SHORT_INFO ? 1 : sizeof *i;
    memset(i, 0, sizeof *i);
    i->Size = *len;
    i->FileSize = m.fault == BAD_SIZE ? 4097 : sizeof m.data;
    if (m.fault == DIRECTORY) i->Attribute = EFI_FILE_DIRECTORY;
    if (m.fault == READ_ONLY) i->Attribute = EFI_FILE_READ_ONLY;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI read_file(EFI_FILE_PROTOCOL *self, UINTN *len, VOID *out) {
    assert(self == &file && m.file_open && !m.pos && *len == sizeof m.data);
    if (m.fault == READ_ERROR) return EFI_DEVICE_ERROR;
    m.reads++;
    if (m.fault == SHORT_READ) (*len)--;
    memcpy(out, m.data, *len);
    if (m.fault == BAD_READBACK && m.writes) ((UINT8 *)out)[100] ^= 1;
    m.pos = (unsigned)*len;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI seek_file(EFI_FILE_PROTOCOL *self, UINT64 pos) {
    assert(self == &file && m.file_open && m.rw && m.pos == sizeof m.data && !pos);
    m.pos = 0;
    return m.fault == SEEK_ERROR ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static EFI_STATUS EFIAPI write_file(EFI_FILE_PROTOCOL *self, UINTN *len, VOID *data) {
    assert(self == &file && m.file_open && m.rw && !m.pos && *len == sizeof m.data);
    m.writes++;
    if (m.fault == WRITE_ERROR) return EFI_WRITE_PROTECTED;
    if (m.fault == SHORT_WRITE) (*len)--;
    if (m.fault != LOST_WRITE) memcpy(m.data, data, *len);
    m.pos = (unsigned)*len;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI flush(EFI_FILE_PROTOCOL *self) {
    assert(self == &file && m.file_open && m.rw && m.pos == sizeof m.data);
    m.flushes++;
    return m.fault == FLUSH_ERROR ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static void setup(enum fault fault, int pending) {
    assert(!m.root_open && !m.file_open);
    memset(&m, 0, sizeof m);
    m.fault = fault;
    memcpy(m.data, pending ? "TBMENU01" : "TBMENU00", 8);
    memcpy(m.data + 4088, m.data, 8);
}
int main(void) {
    services.HandleProtocol = handle;
    fs.OpenVolume = volume;
    root.Open = open_file;
    root.Close = file.Close = close_file;
    file.GetInfo = info;
    file.Read = read_file;
    file.SetPosition = seek_file;
    file.Write = write_file;
    file.Flush = flush;

    assert(TbTakeReturn(NULL)==TbReturnError && !TbArmReturn(NULL,TbReturnTarget));
    setup(OK, 0);
    assert(TbTakeReturn(&fs)==TbReturnIdle && !m.writable && !m.writes);
    assert(!TbArmReturn(&fs,TbReturnIdle) && !TbArmReturn(&fs,TbReturnError));
    for (TB_RETURN_STATE choice = TbReturnPending; choice <= TbReturnTarget; choice++) {
        setup(OK, 0);
        assert(TbArmReturn(&fs, choice) && m.opens == 2 && m.reads == 2);
        assert(m.writes == 1 && m.flushes == 1 && !memcmp(m.data, TbReturnTag(choice), 8));
        assert(!memcmp(m.data, m.data+4088, 8) && !TbArmReturn(&fs, choice) && m.writes == 1);
        assert(TbTakeReturn(&fs)==choice && m.writes == 2 && m.flushes == 2 && m.reads == 6);
        assert(!memcmp(m.data, "TBMENU00", 8) && !memcmp(m.data, m.data+4088, 8));
        assert(TbTakeReturn(&fs)==TbReturnIdle && m.writes == 2);

        for (int fault = ABSENT; fault <= CHANGED; fault++) {
            setup((enum fault)fault, 0);
            assert(!TbArmReturn(&fs, choice));
            if (fault < WRITE_ERROR || fault == CHANGED) assert(!m.writes);
            setup((enum fault)fault, 0);
            memcpy(m.data,TbReturnTag(choice),8);
            memcpy(m.data+4088,m.data,8);
            assert(TbTakeReturn(&fs)==(fault==ABSENT?TbReturnAbsent:TbReturnError));
            if (fault < WRITE_ERROR || fault == CHANGED) assert(!m.writes);
            if (fault == REOPEN_ERROR || fault == BAD_READBACK) assert(m.opens == 3);
        }
        for (size_t i = 0; i < sizeof m.data; i++) {
            setup(OK, 0);
            memcpy(m.data,TbReturnTag(choice),8);
            memcpy(m.data+4088,m.data,8);
            m.data[i] ^= 1;
            assert(TbTakeReturn(&fs)==TbReturnError && !m.writable);
            assert(!TbArmReturn(&fs, choice) && !m.writes);
        }
    }
    const char *tags[] = { "TBRTM08M", "TBRTM12M", "TBRTL08L", "TBRTL12L",
                           "TBRTM08A", "TBRTM12A", "TBRTL08A", "TBRTL12A" };
    int matches=0;
    for (int i=0; i<8; i++) {
        setup(OK, 0);
        memcpy(m.data,tags[i],8);
        memcpy(m.data+4088,m.data,8);
        if (!memcmp(tags[i]+4,TB_RETRY_PROFILE,3)) {
            assert(TbTakeReturn(&fs)==(i<4?TbReturnTarget:TbReturnAndroid));
            matches++;
        } else {
            assert(TbTakeReturn(&fs)==TbReturnError && !m.writable);
        }
    }
    setup(OK,0);
    assert(TbArmReturn(&fs,TbReturnAndroid));
    assert(!TbClearReturn(&fs,TbReturnTarget) && m.writes==1);
    assert(TbReadReturn(&fs)==TbReturnAndroid && TbClearReturn(&fs,TbReturnAndroid));
    assert(TbTakeReturn(&fs)==TbReturnIdle);
    assert(matches==2 && !m.root_open && !m.file_open);
    printf("PASS: %s one-shot, legacy + Android + target, 8 tags, %d EFI faults per path, 12288 corruptions\n",
           TB_RETRY_PROFILE, CHANGED);
    return 0;
}
