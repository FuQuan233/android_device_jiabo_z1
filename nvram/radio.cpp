// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "z1-radio-nvram"

#include <android-base/file.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <log/log.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using android::base::unique_fd;

namespace {
constexpr char kDisk[] = "/dev/block/mmcblk0";
constexpr char kBluetoothRecord[] = "/data/nvram/APCFG/APRDEB/BT_Addr";
constexpr char kWifiRecord[] = "/data/nvram/APCFG/APRDEB/WIFI";

// The scatter file places PRO_INFO and NVRAM relative to the user-area MBR.
constexpr off64_t kMbr = 0x7e0000;
constexpr off64_t kProInfo = kMbr + 0x100000;
constexpr off64_t kNvram = kMbr + 0x400000;
constexpr size_t kSerialLength = 14;
constexpr off64_t kData = 0x20000;
constexpr off64_t kBackupIndex = 0x44006d;
constexpr uint32_t kBackupMagic = 0xaabbccdd;
constexpr size_t kTitleOffset = 0x34;
constexpr size_t kTitleSize = 140;  // Three little-endian u32 fields and 128 name bytes.
constexpr size_t kIndexSizePrefix = 12;
constexpr size_t kRecordTrailerSize = 2;

uint32_t readLe32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 |
           uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

template <size_t Size>
bool readRecord(int fd, off64_t index, const char* name, std::array<uint8_t, Size>& record) {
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
        if (memcmp(title + 12, name, strlen(name) + 1) != 0) continue;
        const uint32_t offset = readLe32(title + 4);
        const uint32_t length = readLe32(title + 8);
        if (length != record.size() + kRecordTrailerSize || offset > dataSize ||
            length > dataSize - offset)
            return false;
        return android::base::ReadFullyAtOffset(fd, record.data(), record.size(),
                                                kNvram + kData + offset);
    }
    return false;
}

bool hasBackupIndex(int fd) {
    std::array<uint8_t, 4> marker{};
    return android::base::ReadFullyAtOffset(fd, marker.data(), marker.size(),
                                            kNvram + kBackupIndex - marker.size()) &&
           readLe32(marker.data()) == kBackupMagic;
}

bool exportSerial(int fd) {
    std::array<char, kSerialLength + 1> serial{};
    if (fd < 0 || !android::base::ReadFullyAtOffset(fd, serial.data(), serial.size(), kProInfo) ||
        serial.back() != '\0' ||
        !std::all_of(serial.begin(), serial.end() - 1, [](char byte) {
            return (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ||
                   (byte >= 'a' && byte <= 'z');
        })) {
        ALOGE("Invalid factory serial in Z1 PRO_INFO");
        return false;
    }
    if (!android::base::SetProperty("vendor.z1.serialno", serial.data())) {
        ALOGE("Unable to publish the Z1 factory serial");
        return false;
    }
    return true;
}

template <size_t Size>
bool exportRecord(int fd, const char* name, const char* path) {
    // Do not reuse an export from a previous boot if this read fails.
    if (unlink(path) < 0 && errno != ENOENT) {
        ALOGE("Unable to clear old NVRAM export %s: %s", path, strerror(errno));
        return false;
    }

    std::array<uint8_t, Size> record{};
    if (fd < 0 || (!readRecord(fd, 0, name, record) &&
                   !(hasBackupIndex(fd) && readRecord(fd, kBackupIndex, name, record)))) {
        ALOGE("Unable to read %s from the Z1 NVRAM partition", name);
        return false;
    }

    const std::string temporary = std::string(path) + ".tmp";
    unique_fd output(open(temporary.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0640));
    if (output.get() < 0 || fchmod(output.get(), 0640) < 0 ||
        !android::base::WriteFully(output, record.data(), record.size()) ||
        fsync(output.get()) < 0 || rename(temporary.c_str(), path) < 0) {
        ALOGE("Unable to publish %s: %s", path, strerror(errno));
        unlink(temporary.c_str());
        return false;
    }
    ALOGI("Loaded %s from the Z1 NVRAM partition", name);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    unique_fd disk(open(kDisk, O_RDONLY | O_CLOEXEC));
    if (argc == 2 && strcmp(argv[1], "serial") == 0) return exportSerial(disk.get()) ? 0 : 1;
    if (argc != 1) return 2;

    const bool bluetooth = exportRecord<64>(disk.get(), kBluetoothRecord,
                                             "/data/vendor/bluetooth/z1/BT_Addr");
    const bool wifi = exportRecord<512>(disk.get(), kWifiRecord,
                                        "/mnt/z1-wifi-nvram/mt6572-wifi-nvram.bin");
    return bluetooth && wifi ? 0 : 1;
}
