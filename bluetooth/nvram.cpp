// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "z1-bt-nvram"

#include <android-base/file.h>
#include <android-base/unique_fd.h>
#include <log/log.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using android::base::unique_fd;

namespace {
constexpr char kDisk[] = "/dev/block/mmcblk0";
constexpr char kOutput[] = "/data/vendor/bluetooth/z1/BT_Addr";
constexpr char kTemporary[] = "/data/vendor/bluetooth/z1/BT_Addr.tmp";
constexpr char kRecordName[] = "/data/nvram/APCFG/APRDEB/BT_Addr";

// V100 scatter NVRAM offset is 0x400000 relative to its user-area
// MBR. On Z1 Linux the legacy media layout starts that MBR at 0x7e0000.
constexpr off64_t kNvram = 0xbe0000;
constexpr off64_t kData = 0x20000;
constexpr off64_t kBackupIndex = 0x44006d;
constexpr uint32_t kBackupMagic = 0xaabbccdd;
constexpr size_t kTitleOffset = 0x34;
constexpr size_t kTitleSize = 140;  // Three little-endian u32 fields and 128 name bytes.
constexpr size_t kIndexSizePrefix = 12;
constexpr size_t kChecksumSize = 2;
using Record = std::array<uint8_t, 64>;

uint32_t readLe32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 |
           uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

bool readBluetoothRecord(int fd, off64_t index, Record& record) {
    std::array<uint8_t, kIndexSizePrefix> header{};
    if (!android::base::ReadFullyAtOffset(fd, header.data(), header.size(), kNvram + index))
        return false;

    const uint32_t indexSize = readLe32(header.data());
    const uint32_t dataSize = readLe32(header.data() + 4);
    if (readLe32(header.data() + 8) != 0xffffffff ||
        indexSize < kTitleOffset - kIndexSizePrefix + kTitleSize ||
        indexSize > kData - kIndexSizePrefix ||
        (indexSize + kIndexSizePrefix - kTitleOffset) % kTitleSize ||
        dataSize > kBackupIndex - kData)
        return false;

    std::vector<uint8_t> titles(indexSize + kIndexSizePrefix - kTitleOffset);
    if (!android::base::ReadFullyAtOffset(fd, titles.data(), titles.size(),
                                         kNvram + index + kTitleOffset))
        return false;

    for (size_t pos = 0; pos < titles.size(); pos += kTitleSize) {
        const uint8_t* title = titles.data() + pos;
        if (memcmp(title + 12, kRecordName, sizeof(kRecordName)) != 0) continue;
        const uint32_t offset = readLe32(title + 4);
        const uint32_t length = readLe32(title + 8);
        if (length != record.size() + kChecksumSize || offset > dataSize ||
            length > dataSize - offset)
            return false;
        return android::base::ReadFullyAtOffset(fd, record.data(), record.size(),
                                                kNvram + kData + offset);
    }
    return false;
}

bool readBackupIndex(int fd, Record& record) {
    std::array<uint8_t, 4> marker{};
    return android::base::ReadFullyAtOffset(fd, marker.data(), marker.size(),
                                            kNvram + kBackupIndex - marker.size()) &&
           readLe32(marker.data()) == kBackupMagic &&
           readBluetoothRecord(fd, kBackupIndex, record);
}
}  // namespace

int main() {
    // A failed read this boot must not hand an old record to the HAL.
    unlink(kOutput);
    unique_fd disk(open(kDisk, O_RDONLY | O_CLOEXEC));
    Record record{};
    if (disk.get() < 0 || (!readBluetoothRecord(disk.get(), 0, record) &&
                          !readBackupIndex(disk.get(), record))) {
        ALOGE("Unable to read BT_Addr from the Z1 NVRAM partition");
        return 1;
    }

    unique_fd output(open(kTemporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
                          0640));
    if (output.get() < 0 || fchmod(output.get(), 0640) < 0 ||
        !android::base::WriteFully(output, record.data(), record.size()) ||
        fsync(output.get()) < 0 || rename(kTemporary, kOutput) < 0) {
        ALOGE("Unable to publish the Bluetooth NVRAM record");
        unlink(kTemporary);
        return 1;
    }
    ALOGI("Loaded BT_Addr from the Z1 NVRAM partition");
    return 0;
}
