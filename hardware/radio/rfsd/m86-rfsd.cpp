/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Native Android 17 Shannon 333 (SS333) Remote File System (RFS v2) daemon
 * for Meizu PRO 5 (m86 / Exynos 7420).
 *
 * Implements the disassembly-verified Flyme 8 /sbin/rfsd wire protocol over
 * /dev/umts_rfs0 without root privileges (runs as user radio, group radio/system):
 *   - Serves runtime NV READ/WRITE on /mnt/vendor/efs/nv_data/nv_normal.bin (file_id=1)
 *     and /mnt/vendor/efs/nv_data/nv_user.bin (file_id=2) so Shannon 333 persists MRU
 *     EARFCN/PLMN/DSDS state and does not stall ~60s on cold boot waiting for
 *     RFS_IO_REQUEST write grants.
 *   - Enforces STRICT READ-ONLY protection on /mnt/vendor/efs/nv_data/nv_protected.bin
 *     (file_id=3, containing factory IMEI & RF calibration) and never modifies
 *     /mnt/vendor/mnv/bak/.
 */

#define LOG_TAG "m86-rfsd"

#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <log/log.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

constexpr const char* kRfsDevPath = "/dev/umts_rfs0";
constexpr const char* kNvDirPath = "/mnt/vendor/efs/nv_data/";
constexpr const char* kModemStateProp = "vendor.m86.modem.state";

// Matches Flyme 8 /sbin/rfsd reader buffer (0x840 = 2112) and chunk cap (0x7dc = 2012),
// keeping every TX frame <= 20 + 2012 = 2032 bytes inside DTS iod,ul_buffer_size = 2048.
constexpr size_t kMaxRxBuf = 2112;
constexpr uint32_t kMaxChunkBytes = 2012;
constexpr uint64_t kMaxNvUserSize = 512 * 1024;  // 512 KiB safety ceiling

enum RfsCmd : uint16_t {
    kCmdReadData = 1,
    kCmdWriteData = 2,
    kCmdOpStatus = 3,
    kCmdOpen = 4,
    kCmdClose = 5,
    kCmdIoRequest = 6,
    kCmdNvUnprotect = 7,
    kCmdNvProtect = 8,
    kCmdNvBackup = 0x101,
};

enum RfsIoType : uint32_t {
    kIoRead = 1,
    kIoWrite = 2,
};

enum RfsStatus : uint32_t {
    kStatusSuccess = 0,
    kStatusOpenErr = 1,
    kStatusIoErr = 3,
    kStatusWriteErr = 4,
    kStatusBadArg = 6,
};

enum KnownFileId : uint32_t {
    kFileNvNormal = 1,
    kFileNvUser = 2,
    kFileNvProtected = 3,
};

struct __attribute__((packed)) RfsHeader {
    uint16_t cmd;
    uint16_t seq;
    uint32_t len;  // payload bytes following this 8-byte header
};
static_assert(sizeof(RfsHeader) == 8, "RfsHeader must be 8 bytes");

struct __attribute__((packed)) RfsOpStatusPkt {
    RfsHeader hdr;
    uint32_t status;
    uint32_t file_id;
};
static_assert(sizeof(RfsOpStatusPkt) == 16, "RfsOpStatusPkt must be 16 bytes");

struct __attribute__((packed)) RfsWriteGrantPkt {
    RfsHeader hdr;
    uint32_t file_id;
    uint32_t offset;
    uint32_t chunk_size;
};
static_assert(sizeof(RfsWriteGrantPkt) == 20, "RfsWriteGrantPkt must be 20 bytes");

struct __attribute__((packed)) RfsReadRespHdr {
    RfsHeader hdr;
    uint32_t file_id;
    uint32_t offset;
    uint32_t chunk_len;
};
static_assert(sizeof(RfsReadRespHdr) == 20, "RfsReadRespHdr must be 20 bytes");

enum class ActiveOp {
    kIdle,
    kRead,
    kWrite,
};

struct FileSlot {
    uint32_t file_id = 0;
    std::string name;
    std::string path;
    int fd = -1;
    uint64_t file_size = 0;
    bool writable = false;
    bool allow_grow = false;

    ActiveOp op = ActiveOp::kIdle;
    uint16_t active_seq = 0;
    uint32_t io_offset = 0;
    uint32_t io_remaining = 0;
    uint32_t io_total = 0;
    uint32_t io_start_offset = 0;

    void CloseFd() {
        if (fd >= 0) {
            if (writable) {
                (void)fsync(fd);
            }
            close(fd);
            fd = -1;
        }
        op = ActiveOp::kIdle;
        io_remaining = 0;
    }
};

volatile sig_atomic_t g_stop = 0;

void SignalHandler(int) {
    g_stop = 1;
}

bool IsModemOnline() {
    return android::base::GetProperty(kModemStateProp, "") == "online";
}

bool WriteAll(int fd, const void* buf, size_t len) {
    const uint8_t* ptr = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len && !g_stop) {
        ssize_t n = write(fd, ptr + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                usleep(10 * 1000);
                continue;
            }
            ALOGE("write(%s, rem=%zu) failed: %s (errno=%d)",
                  kRfsDevPath, len - sent, strerror(errno), errno);
            return false;
        }
        if (n == 0) {
            ALOGE("write(%s) returned 0", kRfsDevPath);
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return sent == len;
}

bool PwriteAll(int fd, const uint8_t* data, size_t len, uint64_t offset) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = pwrite(fd, data + written, len - written,
                           static_cast<off_t>(offset + written));
        if (n < 0) {
            if (errno == EINTR) continue;
            ALOGE("pwrite(offset=0x%llx, rem=%zu) failed: %s",
                  static_cast<unsigned long long>(offset + written),
                  len - written, strerror(errno));
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

bool IsSafeFilename(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    if (name.find('/') != std::string::npos || name.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    return true;
}

bool IsProtectedName(const std::string& name) {
    return strcasecmp(name.c_str(), "nv_protected.bin") == 0 ||
           name.find("protected") != std::string::npos ||
           name.find("PROTECTED") != std::string::npos;
}

const char* KnownNvFilename(uint32_t file_id) {
    switch (file_id) {
        case kFileNvNormal: return "nv_normal.bin";
        case kFileNvUser: return "nv_user.bin";
        case kFileNvProtected: return "nv_protected.bin";
        default: return nullptr;
    }
}

class RfsServer {
  public:
    explicit RfsServer(int rfs_fd) : rfs_fd_(rfs_fd) {}

    ~RfsServer() { CloseAllFiles(); }

    void CloseAllFiles() {
        for (auto& [id, slot] : files_) {
            slot.CloseFd();
        }
        files_.clear();
    }

    bool HandlePacket(const uint8_t* buf, size_t len) {
        if (len < sizeof(RfsHeader)) {
            ALOGW("Ignoring undersized RFS packet (%zu bytes)", len);
            return true;
        }

        RfsHeader hdr {};
        std::memcpy(&hdr, buf, sizeof(hdr));
        if (len < sizeof(RfsHeader) + hdr.len) {
            ALOGW("Truncated RFS packet cmd=%u seq=%u (got=%zu, expected=%u)",
                  hdr.cmd, hdr.seq, len, static_cast<unsigned>(sizeof(RfsHeader) + hdr.len));
            return true;
        }

        switch (hdr.cmd) {
            case kCmdOpen:
                return HandleOpen(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdClose:
                return HandleClose(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdIoRequest:
                return HandleIoRequest(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdWriteData:
                return HandleWriteData(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdReadData:
                return HandleReadAck(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdOpStatus:
                return HandleOpStatus(hdr, buf + sizeof(RfsHeader), hdr.len);
            case kCmdNvUnprotect:
            case kCmdNvProtect:
            case kCmdNvBackup: {
                uint32_t fid = 0;
                if (hdr.len >= sizeof(uint32_t)) {
                    std::memcpy(&fid, buf + sizeof(RfsHeader), sizeof(fid));
                }
                ALOGW("Blocking protected NV op cmd=0x%x file_id=%u (nv_protected is read-only)",
                      hdr.cmd, fid);
                return SendOpStatus(hdr.seq, kStatusBadArg, fid);
            }
            default:
                ALOGW("Unsupported RFS cmd=0x%x seq=%u len=%u", hdr.cmd, hdr.seq, hdr.len);
                return true;
        }
    }

  private:
    bool SendOpStatus(uint16_t seq, uint32_t status, uint32_t file_id) {
        RfsOpStatusPkt pkt {};
        pkt.hdr.cmd = kCmdOpStatus;
        pkt.hdr.seq = seq;
        pkt.hdr.len = 8;
        pkt.status = status;
        pkt.file_id = file_id;
        return WriteAll(rfs_fd_, &pkt, sizeof(pkt));
    }

    bool SendWriteGrant(const FileSlot& slot) {
        RfsWriteGrantPkt pkt {};
        pkt.hdr.cmd = kCmdWriteData;
        pkt.hdr.seq = slot.active_seq;
        pkt.hdr.len = 12;
        pkt.file_id = slot.file_id;
        pkt.offset = slot.io_offset;
        pkt.chunk_size = std::min<uint32_t>(slot.io_remaining, kMaxChunkBytes);
        return WriteAll(rfs_fd_, &pkt, sizeof(pkt));
    }

    bool SendNextReadChunk(FileSlot& slot) {
        const uint32_t want = std::min<uint32_t>(slot.io_remaining, kMaxChunkBytes);
        std::vector<uint8_t> pkt(sizeof(RfsReadRespHdr) + want, 0);

        ssize_t got = -1;
        do {
            got = pread(slot.fd, pkt.data() + sizeof(RfsReadRespHdr), want,
                        static_cast<off_t>(slot.io_offset));
        } while (got < 0 && errno == EINTR);

        if (got <= 0) {
            ALOGE("pread(%s, offset=0x%x, want=%u) failed: got=%zd errno=%d (%s)",
                  slot.path.c_str(), slot.io_offset, want, got, errno, strerror(errno));
            slot.op = ActiveOp::kIdle;
            slot.io_remaining = 0;
            return SendOpStatus(slot.active_seq, kStatusIoErr, slot.file_id);
        }

        const uint32_t n = static_cast<uint32_t>(got);
        RfsReadRespHdr rhdr {};
        rhdr.hdr.cmd = kCmdReadData;
        rhdr.hdr.seq = slot.active_seq;
        rhdr.hdr.len = 12 + n;
        rhdr.file_id = slot.file_id;
        rhdr.offset = slot.io_offset;
        rhdr.chunk_len = n;
        std::memcpy(pkt.data(), &rhdr, sizeof(rhdr));

        slot.io_offset += n;
        slot.io_remaining -= n;
        if (slot.io_remaining == 0) {
            ALOGI("RFS READ complete: %s offset=0x%x size=%u bytes",
                  slot.name.c_str(), slot.io_start_offset, slot.io_total);
        }
        return WriteAll(rfs_fd_, pkt.data(), sizeof(RfsReadRespHdr) + n);
    }

    bool EnsureOpened(uint32_t file_id, const std::string& requested_name, FileSlot** out_slot) {
        auto it = files_.find(file_id);
        if (it != files_.end() && it->second.fd >= 0) {
            *out_slot = &it->second;
            return true;
        }

        std::string name = requested_name;
        const char* known = KnownNvFilename(file_id);
        if (known != nullptr) {
            if (!name.empty() && strcasecmp(name.c_str(), known) != 0) {
                ALOGE("RFS file_id=%u name mismatch: got '%s', expected '%s'",
                      file_id, name.c_str(), known);
                return false;
            }
            name = known;
        }
        if (!IsSafeFilename(name)) {
            ALOGE("Rejecting unsafe RFS filename '%s' (file_id=%u)", name.c_str(), file_id);
            return false;
        }

        const bool is_protected = (file_id == kFileNvProtected) || IsProtectedName(name);
        const bool is_nv_normal = (file_id == kFileNvNormal);
        const std::string full_path = std::string(kNvDirPath) + name;

        int flags = O_CLOEXEC;
        if (is_protected) {
            flags |= O_RDONLY;
        } else if (is_nv_normal) {
            // nv_normal.bin must already exist on /mnt/vendor/efs/nv_data; never truncate/recreate it.
            flags |= O_RDWR;
        } else {
            flags |= O_RDWR | O_CREAT;
        }

        int fd = open(full_path.c_str(), flags, 0660);
        if (fd < 0) {
            ALOGE("Failed to open %s (file_id=%u, protected=%d): %s",
                  full_path.c_str(), file_id, is_protected ? 1 : 0, strerror(errno));
            return false;
        }

        struct stat st {};
        if (fstat(fd, &st) != 0) {
            ALOGE("fstat(%s) failed: %s", full_path.c_str(), strerror(errno));
            close(fd);
            return false;
        }

        FileSlot& slot = files_[file_id];
        slot.CloseFd();
        slot.file_id = file_id;
        slot.name = name;
        slot.path = full_path;
        slot.fd = fd;
        slot.file_size = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
        slot.writable = !is_protected;
        slot.allow_grow = (!is_protected && !is_nv_normal);
        slot.op = ActiveOp::kIdle;

        ALOGI("Opened %s (file_id=%u, size=%llu, mode=%s)",
              slot.path.c_str(), file_id,
              static_cast<unsigned long long>(slot.file_size),
              slot.writable ? "rw" : "ro");
        *out_slot = &slot;
        return true;
    }

    bool HandleOpen(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 8) {
            return SendOpStatus(hdr.seq, kStatusBadArg, 0);
        }
        uint32_t file_id = 0;
        uint32_t name_len = 0;
        std::memcpy(&file_id, payload, 4);
        std::memcpy(&name_len, payload + 4, 4);

        const uint32_t avail = plen - 8;
        if (name_len > avail) {
            ALOGW("RFS_OPEN truncated name (file_id=%u name_len=%u avail=%u)",
                  file_id, name_len, avail);
            return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
        }

        std::string name(reinterpret_cast<const char*>(payload + 8), name_len);
        while (!name.empty() && name.back() == '\0') {
            name.pop_back();
        }

        FileSlot* slot = nullptr;
        if (!EnsureOpened(file_id, name, &slot)) {
            return SendOpStatus(hdr.seq, kStatusOpenErr, file_id);
        }
        return SendOpStatus(hdr.seq, kStatusSuccess, file_id);
    }

    bool HandleClose(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 4) {
            return SendOpStatus(hdr.seq, kStatusBadArg, 0);
        }
        uint32_t file_id = 0;
        std::memcpy(&file_id, payload, 4);
        auto it = files_.find(file_id);
        if (it != files_.end()) {
            ALOGI("Closing %s (file_id=%u)", it->second.name.c_str(), file_id);
            it->second.CloseFd();
            files_.erase(it);
        }
        return SendOpStatus(hdr.seq, kStatusSuccess, file_id);
    }

    bool HandleIoRequest(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 16) {
            return SendOpStatus(hdr.seq, kStatusBadArg, 0);
        }
        uint32_t file_id = 0;
        uint32_t offset = 0;
        uint32_t size = 0;
        uint32_t io_type = 0;
        std::memcpy(&file_id, payload + 0, 4);
        std::memcpy(&offset, payload + 4, 4);
        std::memcpy(&size, payload + 8, 4);
        std::memcpy(&io_type, payload + 12, 4);

        FileSlot* slot = nullptr;
        if (!EnsureOpened(file_id, "", &slot)) {
            return SendOpStatus(hdr.seq, kStatusOpenErr, file_id);
        }

        const uint64_t end = static_cast<uint64_t>(offset) + static_cast<uint64_t>(size);
        if (size == 0) {
            ALOGW("RFS_IO_REQUEST zero size on %s (file_id=%u, io_type=%u)",
                  slot->name.c_str(), file_id, io_type);
            return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
        }

        if (io_type == kIoWrite) {
            if (!slot->writable) {
                ALOGW("Rejecting WRITE on read-only file %s (file_id=%u, off=0x%x, size=%u)",
                      slot->name.c_str(), file_id, offset, size);
                return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
            }
            const uint64_t limit = slot->allow_grow ? kMaxNvUserSize : slot->file_size;
            if (end > limit) {
                ALOGE("Rejecting out-of-bounds WRITE on %s (off=0x%x size=%u limit=%llu)",
                      slot->name.c_str(), offset, size, static_cast<unsigned long long>(limit));
                return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
            }
            slot->op = ActiveOp::kWrite;
            slot->active_seq = hdr.seq;
            slot->io_start_offset = offset;
            slot->io_offset = offset;
            slot->io_remaining = size;
            slot->io_total = size;
            ALOGI("RFS_IO_REQUEST WRITE: %s offset=0x%x size=%u bytes (seq=%u)",
                  slot->name.c_str(), offset, size, hdr.seq);
            return SendWriteGrant(*slot);
        }

        if (io_type == kIoRead) {
            if (end > slot->file_size) {
                ALOGE("Rejecting out-of-bounds READ on %s (off=0x%x size=%u file_size=%llu)",
                      slot->name.c_str(), offset, size,
                      static_cast<unsigned long long>(slot->file_size));
                return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
            }
            slot->op = ActiveOp::kRead;
            slot->active_seq = hdr.seq;
            slot->io_start_offset = offset;
            slot->io_offset = offset;
            slot->io_remaining = size;
            slot->io_total = size;
            ALOGI("RFS_IO_REQUEST READ: %s offset=0x%x size=%u bytes (seq=%u)",
                  slot->name.c_str(), offset, size, hdr.seq);
            return SendNextReadChunk(*slot);
        }

        ALOGW("Unknown RFS io_type=%u on file_id=%u", io_type, file_id);
        return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
    }

    bool HandleWriteData(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 12) {
            return SendOpStatus(hdr.seq, kStatusBadArg, 0);
        }
        uint32_t status = 0;
        uint32_t file_id = 0;
        uint32_t chunk_len = 0;
        std::memcpy(&status, payload + 0, 4);
        std::memcpy(&file_id, payload + 4, 4);
        std::memcpy(&chunk_len, payload + 8, 4);

        auto it = files_.find(file_id);
        if (it == files_.end() || it->second.fd < 0 || it->second.op != ActiveOp::kWrite ||
            !it->second.writable) {
            ALOGW("Unexpected RFS_WRITE_DATA for file_id=%u", file_id);
            return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
        }
        FileSlot& slot = it->second;

        if (status != 0) {
            ALOGW("CP aborted RFS WRITE for %s (status=%u)", slot.name.c_str(), status);
            slot.op = ActiveOp::kIdle;
            slot.io_remaining = 0;
            return true;
        }
        if (chunk_len > slot.io_remaining || chunk_len > plen - 12) {
            ALOGE("Invalid RFS_WRITE_DATA chunk_len=%u (rem=%u, avail=%u)",
                  chunk_len, slot.io_remaining, plen - 12);
            slot.op = ActiveOp::kIdle;
            slot.io_remaining = 0;
            return SendOpStatus(slot.active_seq, kStatusBadArg, file_id);
        }

        if (chunk_len > 0) {
            if (!PwriteAll(slot.fd, payload + 12, chunk_len, slot.io_offset)) {
                slot.op = ActiveOp::kIdle;
                slot.io_remaining = 0;
                return SendOpStatus(slot.active_seq, kStatusWriteErr, file_id);
            }
            slot.io_offset += chunk_len;
            slot.io_remaining -= chunk_len;
            if (slot.io_offset > slot.file_size) {
                slot.file_size = slot.io_offset;
            }
        }

        if (slot.io_remaining > 0) {
            return SendWriteGrant(slot);
        }

        if (fsync(slot.fd) != 0) {
            ALOGW("fsync(%s) failed: %s", slot.path.c_str(), strerror(errno));
        }
        slot.op = ActiveOp::kIdle;
        ALOGI("RFS WRITE complete: %s offset=0x%x size=%u bytes synced to /mnt/vendor/efs",
              slot.name.c_str(), slot.io_start_offset, slot.io_total);
        return SendOpStatus(slot.active_seq, kStatusSuccess, file_id);
    }

    bool HandleReadAck(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 8) {
            return SendOpStatus(hdr.seq, kStatusBadArg, 0);
        }
        uint32_t status = 0;
        uint32_t file_id = 0;
        std::memcpy(&status, payload + 0, 4);
        std::memcpy(&file_id, payload + 4, 4);

        auto it = files_.find(file_id);
        if (it == files_.end() || it->second.fd < 0 || it->second.op != ActiveOp::kRead) {
            ALOGW("Unexpected RFS_READ_ACK for file_id=%u", file_id);
            return SendOpStatus(hdr.seq, kStatusBadArg, file_id);
        }
        FileSlot& slot = it->second;

        if (status != 0) {
            ALOGW("CP returned status=%u during READ on %s", status, slot.name.c_str());
            slot.op = ActiveOp::kIdle;
            slot.io_remaining = 0;
            return true;
        }
        if (slot.io_remaining > 0) {
            return SendNextReadChunk(slot);
        }
        slot.op = ActiveOp::kIdle;
        return true;
    }

    bool HandleOpStatus(const RfsHeader& hdr, const uint8_t* payload, uint32_t plen) {
        if (plen < 8) {
            return true;
        }
        uint32_t status = 0;
        uint32_t file_id = 0;
        std::memcpy(&status, payload + 0, 4);
        std::memcpy(&file_id, payload + 4, 4);
        auto it = files_.find(file_id);
        if (it != files_.end()) {
            it->second.op = ActiveOp::kIdle;
            it->second.io_remaining = 0;
        }
        if (status != 0) {
            ALOGW("CP RFS_OP_STATUS seq=%u file_id=%u status=%u", hdr.seq, file_id, status);
        }
        return true;
    }

    int rfs_fd_;
    std::unordered_map<uint32_t, FileSlot> files_;
};

}  // namespace

int main() {
    std::signal(SIGTERM, SignalHandler);
    std::signal(SIGINT, SignalHandler);
    std::signal(SIGPIPE, SIG_IGN);

    ALOGI("Starting m86-rfsd (channel=%s, nv_dir=%s, nv_protected=RO)",
          kRfsDevPath, kNvDirPath);

    std::vector<uint8_t> rx_buf(kMaxRxBuf);

    while (!g_stop) {
        // Wait for m86-cpboot to bring Shannon 333 ONLINE before opening /dev/umts_rfs0
        // (opening while OFFLINE causes modem_if misc_read to return 0 immediately).
        if (!IsModemOnline() || access(kRfsDevPath, R_OK | W_OK) != 0) {
            usleep(200 * 1000);
            continue;
        }

        android::base::unique_fd rfs_fd(open(kRfsDevPath, O_RDWR | O_CLOEXEC));
        if (rfs_fd < 0) {
            ALOGW("open(%s) failed: %s; retrying", kRfsDevPath, strerror(errno));
            usleep(500 * 1000);
            continue;
        }

        ALOGI("Connected to %s; serving Shannon 333 RFS v2 requests", kRfsDevPath);
        RfsServer server(rfs_fd.get());

        while (!g_stop) {
            struct pollfd pfd {
                .fd = rfs_fd.get(),
                .events = POLLIN | POLLERR | POLLHUP,
                .revents = 0,
            };
            const int ret = poll(&pfd, 1, 2000);
            if (ret < 0) {
                if (errno == EINTR) continue;
                ALOGW("poll(%s) failed: %s; reopening", kRfsDevPath, strerror(errno));
                break;
            }
            if (ret == 0) {
                if (!IsModemOnline()) {
                    ALOGI("Modem left ONLINE state; closing %s until recovery completes",
                          kRfsDevPath);
                    break;
                }
                continue;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                ALOGW("poll(%s) revents=0x%x; reopening channel", kRfsDevPath, pfd.revents);
                break;
            }
            if (!(pfd.revents & POLLIN)) {
                continue;
            }

            ssize_t n = read(rfs_fd.get(), rx_buf.data(), rx_buf.size());
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) {
                    usleep(10 * 1000);
                    continue;
                }
                ALOGW("read(%s) failed: %s (errno=%d); reopening",
                      kRfsDevPath, strerror(errno), errno);
                break;
            }
            if (n == 0) {
                ALOGI("read(%s) returned EOF (modem reset); reopening", kRfsDevPath);
                break;
            }

            if (!server.HandlePacket(rx_buf.data(), static_cast<size_t>(n))) {
                ALOGW("RFS write failed; reopening %s", kRfsDevPath);
                break;
            }
        }

        server.CloseAllFiles();
        rfs_fd.reset();
        if (!g_stop) {
            usleep(500 * 1000);
        }
    }

    ALOGI("m86-rfsd stopping cleanly");
    return 0;
}
