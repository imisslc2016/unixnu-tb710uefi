/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host test with MdePkg/Include and MdePkg/Include/X64, -fshort-wchar.
 * All firmware operations are mocks over a single memory buffer.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#include "../Platform/Lenovo/tb710fuPkg/Applications/Tb710fuMenu/Tb710fuMenuConfig.h"

enum fault {
    OK, NO_VOLUME, NO_FS, DENIED, READ_ONLY, DIRECTORY, BAD_SIZE,
    NO_INFO, SHORT_INFO, READ_ERROR, SHORT_READ, ROOT_CLOSE, SEEK_ERROR,
    WRITE_ERROR, SHORT_WRITE, FLUSH_ERROR, FILE_CLOSE, LOST_WRITE,
    REOPEN_ERROR, BAD_READBACK, STATE_IS_FILE, PARENT_MISSING,
    DIR_CREATE_ERROR, DIR_FLUSH_ERROR, DIR_CLOSE_ERROR
};

static struct {
    UINT8 data[4096];
    int exists;
    int state_dir_exists;
    int parent_dir_exists;
    enum fault fault;
    unsigned opens, reads, writes, flushes, writable, pos, dir_creates;
    int root_open, file_open, dir_open, rw;
    int dir_is_state;
} m;

EFI_GUID gEfiFileInfoGuid, gEfiSimpleFileSystemProtocolGuid;
static EFI_FILE_PROTOCOL file, dir_handle, root;
static EFI_SIMPLE_FILE_SYSTEM_PROTOCOL fs;
static EFI_BOOT_SERVICES services;
EFI_BOOT_SERVICES *gBS = &services;

VOID *EFIAPI CopyMem(VOID *out, const VOID *in, UINTN n) {
    return memcpy(out, in, n);
}
VOID *EFIAPI ZeroMem(VOID *out, UINTN n) {
    return memset(out, 0, n);
}
INTN EFIAPI CompareMem(const VOID *a, const VOID *b, UINTN n) {
    return memcmp(a, b, n);
}

static int same_wstr(const CHAR16 *a, const CHAR16 *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static EFI_STATUS EFIAPI handle(EFI_HANDLE vol, EFI_GUID *id, VOID **out) {
    assert(vol == &fs && id == &gEfiSimpleFileSystemProtocolGuid);
    *out = &fs;
    return m.fault == NO_FS ? EFI_UNSUPPORTED : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI volume(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *self, EFI_FILE_PROTOCOL **out) {
    assert(self == &fs && !m.root_open && !m.file_open && !m.dir_open);
    if (m.fault == NO_VOLUME) return EFI_DEVICE_ERROR;
    *out = &root;
    m.root_open = 1;
    return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI open_file(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **out,
                                   CHAR16 *name, UINT64 mode, UINT64 attr) {
    static const CHAR16 cfg_path[]    = L"\\EFI\\TB710FU\\STATE\\MENU.CFG";
    static const CHAR16 state_path[]  = L"\\EFI\\TB710FU\\STATE";
    static const CHAR16 parent_path[] = L"\\EFI\\TB710FU";

    assert(self == &root && m.root_open && !m.file_open && !m.dir_open);
    m.opens++;

    if (same_wstr(name, parent_path)) {
        assert(mode == EFI_FILE_MODE_READ && attr == 0);
        if (!m.parent_dir_exists || m.fault == PARENT_MISSING) return EFI_NOT_FOUND;
        m.dir_open = 1;
        m.dir_is_state = 0;
        *out = &dir_handle;
        return EFI_SUCCESS;
    }

    if (same_wstr(name, state_path)) {
        if (mode == EFI_FILE_MODE_READ) {
            assert(attr == 0);
            if (!m.state_dir_exists) return EFI_NOT_FOUND;
            m.dir_open = 1;
            m.dir_is_state = 1;
            *out = &dir_handle;
            return EFI_SUCCESS;
        }
        assert(mode == (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE));
        assert(attr == EFI_FILE_DIRECTORY);
        if (m.fault == DIR_CREATE_ERROR) return EFI_WRITE_PROTECTED;
        m.state_dir_exists = 1;
        m.dir_creates++;
        m.dir_open = 1;
        m.dir_is_state = 1;
        *out = &dir_handle;
        return EFI_SUCCESS;
    }

    assert(same_wstr(name, cfg_path));
    if ((mode & EFI_FILE_MODE_CREATE) != 0) {
        assert(mode == (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE));
        assert(attr == 0 && m.state_dir_exists);
        m.rw = 1;
        m.writable++;
        if (m.fault == DENIED) return EFI_ACCESS_DENIED;
        m.exists = 1;
        memset(m.data, 0, sizeof m.data);
        m.file_open = 1;
        m.pos = 0;
        *out = &file;
        return EFI_SUCCESS;
    }

    assert(mode == EFI_FILE_MODE_READ || mode == (EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE));
    assert(attr == 0);
    if (!m.exists) return EFI_NOT_FOUND;
    if (m.fault == REOPEN_ERROR && m.writes) return EFI_DEVICE_ERROR;
    m.rw = (mode & EFI_FILE_MODE_WRITE) != 0;
    if (m.rw) {
        m.writable++;
        if (m.fault == DENIED) return EFI_ACCESS_DENIED;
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
    if (self == &dir_handle) {
        assert(m.dir_open);
        m.dir_open = 0;
        return (m.dir_is_state && m.fault == DIR_CLOSE_ERROR) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    }
    assert(self == &file && m.file_open);
    m.file_open = 0;
    return m.rw && m.fault == FILE_CLOSE ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI info(EFI_FILE_PROTOCOL *self, EFI_GUID *id, UINTN *len, VOID *out) {
    EFI_FILE_INFO *i = out;
    assert(id == &gEfiFileInfoGuid && *len >= sizeof *i);
    if (self == &dir_handle) {
        assert(m.dir_open);
        *len = sizeof *i;
        memset(i, 0, sizeof *i);
        i->Size = *len;
        if (m.dir_is_state && m.fault == STATE_IS_FILE) {
            i->Attribute = 0;
        } else {
            i->Attribute = EFI_FILE_DIRECTORY;
        }
        return EFI_SUCCESS;
    }
    assert(self == &file && m.file_open);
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
    if (self == &dir_handle) {
        assert(m.dir_open && m.dir_is_state);
        return m.fault == DIR_FLUSH_ERROR ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    }
    assert(self == &file && m.file_open && m.rw && m.pos == sizeof m.data);
    m.flushes++;
    return m.fault == FLUSH_ERROR ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static void setup_existing(enum fault fault, int enabled) {
    assert(!m.root_open && !m.file_open && !m.dir_open);
    memset(&m, 0, sizeof m);
    m.fault = fault;
    m.exists = 1;
    m.state_dir_exists = 1;
    m.parent_dir_exists = 1;
    memcpy(m.data, enabled ? "TBCFG001" : "TBCFG000", 8);
    memcpy(m.data + 4088, m.data, 8);
}

static void setup_absent(enum fault fault, int has_state_dir) {
    assert(!m.root_open && !m.file_open && !m.dir_open);
    memset(&m, 0, sizeof m);
    m.fault = fault;
    m.exists = 0;
    m.state_dir_exists = has_state_dir;
    m.parent_dir_exists = 1;
}

int main(void) {
    services.HandleProtocol = handle;
    fs.OpenVolume = volume;
    root.Open = open_file;
    root.Close = dir_handle.Close = file.Close = close_file;
    dir_handle.GetInfo = file.GetInfo = info;
    dir_handle.Flush = file.Flush = flush;
    file.Read = read_file;
    file.SetPosition = seek_file;
    file.Write = write_file;

    assert(TbReadChargerConfig(NULL) == TbCfgError);
    assert(!TbWriteChargerConfig(NULL, TRUE));
    assert(!TbWriteChargerConfig(NULL, FALSE));

    // Absent file defaults to TbCfgAbsent; writing creates file (and STATE dir if needed).
    setup_absent(OK, 0);
    assert(TbReadChargerConfig(&fs) == TbCfgAbsent);
    assert(TbWriteChargerConfig(&fs, FALSE));
    assert(m.exists && m.state_dir_exists && m.dir_creates == 1 && m.writes == 1 && m.flushes == 1);
    assert(!memcmp(m.data, "TBCFG000", 8) && !memcmp(m.data, m.data + 4088, 8));
    assert(TbReadChargerConfig(&fs) == TbCfgChargerOff);

    // Idempotent write performs no extra flash write.
    assert(TbWriteChargerConfig(&fs, FALSE) && m.writes == 1);
    // In-place toggle Off -> On -> Off.
    assert(TbWriteChargerConfig(&fs, TRUE) && m.writes == 2 && m.flushes == 2);
    assert(TbReadChargerConfig(&fs) == TbCfgChargerOn);
    assert(!memcmp(m.data, "TBCFG001", 8) && !memcmp(m.data, m.data + 4088, 8));
    assert(TbWriteChargerConfig(&fs, TRUE) && m.writes == 2);
    assert(TbWriteChargerConfig(&fs, FALSE) && m.writes == 3 && m.flushes == 3);
    assert(TbReadChargerConfig(&fs) == TbCfgChargerOff);

    // Absent file when STATE dir already exists does not recreate STATE dir.
    setup_absent(OK, 1);
    assert(TbWriteChargerConfig(&fs, TRUE));
    assert(m.dir_creates == 0 && m.writes == 1 && TbReadChargerConfig(&fs) == TbCfgChargerOn);

    // Fault injection on existing file update.
    for (int f = NO_VOLUME; f <= BAD_READBACK; f++) {
        setup_existing((enum fault)f, 1);
        assert(!TbWriteChargerConfig(&fs, FALSE));
        assert(!m.root_open && !m.file_open && !m.dir_open);
        if (f < WRITE_ERROR) assert(!m.writes);
    }

    // Fault injection on absent file creation path.
    const enum fault create_faults[] = {
        NO_VOLUME, NO_FS, DENIED, ROOT_CLOSE, WRITE_ERROR, SHORT_WRITE,
        FLUSH_ERROR, FILE_CLOSE, LOST_WRITE, REOPEN_ERROR, BAD_READBACK,
        STATE_IS_FILE, PARENT_MISSING, DIR_CREATE_ERROR, DIR_FLUSH_ERROR, DIR_CLOSE_ERROR
    };
    for (size_t i = 0; i < sizeof create_faults / sizeof *create_faults; i++) {
        enum fault f = create_faults[i];
        setup_absent(f, f == STATE_IS_FILE ? 1 : 0);
        assert(!TbWriteChargerConfig(&fs, FALSE));
        assert(!m.root_open && !m.file_open && !m.dir_open);
    }

    // Single-bit corruption across all 4096 bytes for both tags: rejected and never overwritten.
    for (int enabled = 0; enabled <= 1; enabled++) {
        for (size_t i = 0; i < sizeof m.data; i++) {
            setup_existing(OK, enabled);
            m.data[i] ^= 1;
            assert(TbReadChargerConfig(&fs) == TbCfgError);
            assert(!TbWriteChargerConfig(&fs, !enabled) && m.writes == 0);
            assert(!m.root_open && !m.file_open && !m.dir_open);
        }
    }

    printf("PASS: MENU.CFG absent/create/in-place/idempotent, %d update faults, %zu create faults, 8192 corruptions\n",
           BAD_READBACK, sizeof create_faults / sizeof *create_faults);
    return 0;
}
