// SPDX-License-Identifier: Apache-2.0
// MT6572 HCI over WMT/STP. The controller setup is based on MediaTek's
// bt_init_script_consys and CFG_BT_Default.h for MT6572.
#define LOG_TAG "mt6572-bluetooth"

#include <aidl/android/hardware/bluetooth/BnBluetoothHci.h>
#include <aidl/android/hardware/bluetooth/IBluetoothHciCallbacks.h>
#include <aidl/android/hardware/bluetooth/Status.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android-base/file.h>
#include <android-base/unique_fd.h>
#include <log/log.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/random.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iterator>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace aidl::android::hardware::bluetooth;
using android::base::unique_fd;
using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

namespace {
constexpr int kTimeoutMs = 3000;
constexpr char kNvramRecord[] = "/data/vendor/bluetooth/z1/BT_Addr";
constexpr char kIdentityDirectory[] = "/data/vendor/bluetooth/z1/identity";
constexpr char kSavedAddress[] = "address";
constexpr char kTemporaryAddress[] = "address.tmp";
const Bytes kDefaultAddress{0x01, 0x72, 0x65, 0x46, 0, 0};

uint16_t le16(const uint8_t* p) { return p[0] | (uint16_t(p[1]) << 8); }
[[noreturn]] void failure(const char* reason) { throw std::runtime_error(reason); }

bool validAddress(const Bytes& address) {
    return address.size() == 6 && !(address.back() & 1) &&
        std::any_of(address.begin(), address.end(), [](uint8_t byte) { return byte != 0; });
}

Bytes readSavedAddress(int directory) {
    unique_fd file(openat(directory, kSavedAddress, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (file.get() < 0) {
        if (errno == ENOENT) return {};
        failure("cannot read the saved Bluetooth address");
    }

    std::string saved;
    if (!android::base::ReadFdToString(file.get(), &saved))
        failure("cannot read the saved Bluetooth address");
    Bytes address(saved.rbegin(), saved.rend());
    if (!validAddress(address) || !(address.back() & 2))
        failure("saved Bluetooth address is invalid");
    return address;
}

Bytes generateAndSaveAddress(int directory) {
    // The stock HAL randomizes the first, second and last octets.
    uint8_t random[3];
    if (getentropy(random, sizeof(random)) < 0) failure("cannot generate a Bluetooth address");
    Bytes address = kDefaultAddress;
    address[5] = (random[0] & 0xfc) | 0x02;
    address[4] = random[1];
    address[0] = random[2];
    const Bytes saved(address.rbegin(), address.rend());

    unique_fd file(openat(directory, kTemporaryAddress,
                          O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.get() < 0 || !android::base::WriteFully(file.get(), saved.data(), saved.size()) ||
        fsync(file.get()) < 0 ||
        renameat(directory, kTemporaryAddress, directory, kSavedAddress) < 0) {
        unlinkat(directory, kTemporaryAddress, 0);
        failure("cannot save the generated Bluetooth address");
    }
    if (fsync(directory) < 0) failure("cannot sync the saved Bluetooth address");
    return address;
}

class BluetoothHci final : public BnBluetoothHci {
  public:
    BluetoothHci() : cancel_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
        LOG_ALWAYS_FATAL_IF(cancel_.get() < 0, "eventfd: %s", strerror(errno));
        death_ = AIBinder_DeathRecipient_new([](void* cookie) {
            static_cast<BluetoothHci*>(cookie)->close();
        });
        // The service manager and main() retain this cookie for process life.
        AIBinder_DeathRecipient_setOnUnlinked(death_, [](void*) {});
    }
    ~BluetoothHci() override {
        close();
        AIBinder_DeathRecipient_delete(death_);
    }

    ndk::ScopedAStatus initialize(const std::shared_ptr<IBluetoothHciCallbacks>& cb) override {
        if (!cb) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        std::lock_guard<std::mutex> guard(lifecycle_);
        if (thread_.joinable()) {
            cb->initializationComplete(Status::ALREADY_INITIALIZED);
            return ndk::ScopedAStatus::ok();
        }
        uint64_t pending;
        while (read(cancel_.get(), &pending, sizeof(pending)) > 0) {}
        stop_ = false;
        callback_ = cb;
        binder_status_t linked = AIBinder_linkToDeath(cb->asBinder().get(), death_, this);
        if (linked != STATUS_OK) {
            callback_.reset();
            return ndk::ScopedAStatus::fromStatus(linked);
        }
        thread_ = std::thread([this, cb] { run(cb); });
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus close() override {
        std::lock_guard<std::mutex> guard(lifecycle_);
        stop_ = true;
        uint64_t signal = 1;
        if (write(cancel_.get(), &signal, sizeof(signal)) < 0 && errno != EAGAIN)
            ALOGE("cancel write: %s", strerror(errno));
        if (thread_.joinable()) thread_.join();
        if (callback_) AIBinder_unlinkToDeath(callback_->asBinder().get(), death_, this);
        callback_.reset();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendHciCommand(const Bytes& packet) override {
        return send(1, packet, 3, packet.size() >= 3 ? packet[2] : 0);
    }
    ndk::ScopedAStatus sendAclData(const Bytes& packet) override {
        return send(2, packet, 4, packet.size() >= 4 ? le16(packet.data() + 2) : 0);
    }
    ndk::ScopedAStatus sendScoData(const Bytes& packet) override {
        return send(3, packet, 3, packet.size() >= 3 ? packet[2] : 0);
    }
    ndk::ScopedAStatus sendIsoData(const Bytes&) override {
        // This controller has no Bluetooth 5.2 isochronous transport.
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

  private:
    // Idle RX can wait indefinitely; partially received packets and command
    // initialization have a bounded deadline. close() cancels both through poll.
    void readExact(uint8_t* dst, size_t bytes, int timeout) {
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout > 0 ? timeout : 0);
        while (bytes) {
            if (stop_) failure("canceled");
            int remaining = -1;
            if (timeout >= 0) {
                remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - Clock::now()).count();
                if (remaining <= 0) failure("HCI receive timeout");
            }
            pollfd fds[] = {{fd_.get(), POLLIN, 0}, {cancel_.get(), POLLIN, 0}};
            int rc = poll(fds, 2, remaining);
            if (rc < 0 && errno == EINTR) continue;
            if (rc <= 0) failure("HCI poll timeout/error");
            if (fds[1].revents || stop_) failure("canceled");
            if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) failure("STP transport fault");
            ssize_t got = read(fd_.get(), dst, bytes);
            if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (got <= 0) failure("STP read failed");
            dst += got;
            bytes -= got;
        }
    }

    std::pair<uint8_t, Bytes> readPacket(int firstTimeout) {
        uint8_t type;
        readExact(&type, 1, firstTimeout);
        size_t header = type == 4 ? 2 : type == 2 ? 4 : type == 3 ? 3 : 0;
        if (!header) failure("invalid H4 packet type");
        Bytes packet(header);
        readExact(packet.data(), header, kTimeoutMs);
        size_t payload = type == 4 ? packet[1] : type == 3 ? packet[2] : le16(packet.data() + 2);
        packet.resize(header + payload);
        readExact(packet.data() + header, payload, kTimeoutMs);
        return {type, std::move(packet)};
    }

    void writePacket(uint8_t type, const Bytes& packet) {
        Bytes framed(1, type);
        framed.insert(framed.end(), packet.begin(), packet.end());
        if (framed.size() > 4096) failure("H4 packet exceeds STP write bound");
        auto deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
        size_t done = 0;
        while (done < framed.size()) {
            if (stop_) failure("canceled");
            ssize_t sent = write(fd_.get(), framed.data() + done, framed.size() - done);
            if (sent > 0) { done += sent; continue; }
            if (sent < 0 && errno == EINTR) continue;
            if (sent < 0 && errno == EAGAIN && Clock::now() < deadline) {
                usleep(1000);
                continue;
            }
            failure("STP write failed/timed out");
        }
    }

    Bytes command(uint16_t opcode, const Bytes& payload, bool allowOutOfRange = false) {
        Bytes packet{uint8_t(opcode), uint8_t(opcode >> 8), uint8_t(payload.size())};
        packet.insert(packet.end(), payload.begin(), payload.end());
        writePacket(1, packet);
        auto deadline = Clock::now() + std::chrono::milliseconds(kTimeoutMs);
        for (unsigned ignored = 0; ignored < 32; ignored++) {
            int remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now()).count();
            if (remaining <= 0) failure("HCI command timeout");
            auto [type, event] = readPacket(remaining);
            if (type == 4 && event.size() >= 6 && event[0] == 0x0e &&
                le16(event.data() + 3) == opcode) {
                if (allowOutOfRange && event[5] == 0x30) return {};
                if (event[5]) failure("controller rejected initialization command");
                ALOGI("HCI preload opcode=%04x complete status=0", opcode);
                return Bytes(event.begin() + 6, event.end());
            }
            if (type == 4 && event.size() >= 6 && event[0] == 0x0f &&
                le16(event.data() + 4) == opcode && event[2])
                failure("controller rejected initialization command status");
        }
        failure("no matching HCI command complete");
    }

    bool rejectsErroneousReporting() {
        writePacket(1, {0x5a, 0x0c, 0});
        auto [type, event] = readPacket(kTimeoutMs);
        if (type != 4 || event.size() < 6) failure("invalid optional HCI probe reply");
        if (event[0] == 0x0f && le16(event.data() + 4) == 0x0c5a)
            return event[2] == 1;
        if (event[0] == 0x0e && le16(event.data() + 3) == 0x0c5a)
            return event[5] == 1;
        failure("unexpected optional HCI probe opcode");
    }

    void preload() {
        Bytes radio{0x07, 0x80, 0x00, 0x06, 0x05, 0x07};
        Bytes sleep{0x03, 0x40, 0x1f, 0x40, 0x1f, 0x00, 0x04};
        Bytes txPower{0xff, 0xff, 0xff};
        Bytes address;
        std::string calibration;
        if (android::base::ReadFileToString(kNvramRecord, &calibration)) {
            if (calibration.size() != 64) failure("invalid BT calibration record");
            address.assign(std::make_reverse_iterator(calibration.begin() + 6),
                           calibration.rend());
            radio.assign(calibration.begin() + 12, calibration.begin() + 18);
            sleep.assign(calibration.begin() + 18, calibration.begin() + 25);
            txPower.assign(calibration.begin() + 27, calibration.begin() + 30);
        }
        if (!validAddress(address) || address == kDefaultAddress) {
            // This is the provisioned equivalent of the stock writable NVRAM copy.
            unique_fd directory(open(kIdentityDirectory,
                                     O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (directory.get() < 0) failure("cannot open the Bluetooth identity directory");
            Bytes saved = readSavedAddress(directory.get());
            if (!saved.empty()) {
                ALOGI("Using the saved Bluetooth address");
                address = std::move(saved);
            } else {
                Bytes controller = command(0x1009, {});
                if (validAddress(controller) && controller != kDefaultAddress) {
                    ALOGI("Using the Bluetooth controller address");
                    address = std::move(controller);
                } else if (address == kDefaultAddress && controller == kDefaultAddress) {
                    address = generateAndSaveAddress(directory.get());
                    ALOGI("Generated and saved a Bluetooth address");
                } else {
                    failure("NVRAM and controller have no usable BT address");
                }
            }
        }

        command(0xfc1a, address);
        command(0xfc79, radio);
        command(0xfc93, txPower);
        command(0xfc7a, sleep);
        command(0x0c03, {});

        if (command(0x1009, {}) != address) failure("controller BT address mismatch");
        Bytes version = command(0x1001, {});
        if (version.size() != 8) failure("invalid controller version reply");
        ALOGI("Controller ready: HCI=%u manufacturer=%u revision=%u subversion=%u",
              version[0], le16(version.data() + 4), le16(version.data() + 1),
              le16(version.data() + 6));

        limitedFeaturePages_ = false;
        Bytes page = command(0x1004, {0});
        if (page.size() == 10 && page[1] == 2) {
            Bytes first = command(0x1004, {1});
            limitedFeaturePages_ = first.size() == 10 &&
                command(0x1004, {2}, true).empty();
        }
        brokenReporting_ = rejectsErroneousReporting();
        limitedLeMask_ = command(0x2003, {}) == Bytes{1, 0, 0, 0, 0, 0, 0, 0};
        if (limitedLeMask_) command(0x2001, {0x1f, 0, 0, 0, 0, 0, 0, 0});
    }

    void run(const std::shared_ptr<IBluetoothHciCallbacks>& cb) {
        bool reported = false;
        try {
            fd_.reset(open("/dev/stpbt", O_RDWR | O_NONBLOCK | O_CLOEXEC));
            if (fd_.get() < 0) failure("cannot open STP BT channel");
            preload();
            ready_ = true;
            reported = true;
            cb->initializationComplete(Status::SUCCESS);
            while (!stop_) {
                auto [type, packet] = readPacket(-1);
                if (type == 4) {
                    // This ROM reports page 2 in the limit but rejects that
                    // page. Keep the features of both readable pages.
                    if (limitedFeaturePages_ && packet.size() == 16 &&
                        packet[0] == 0x0e && le16(packet.data() + 3) == 0x1004 &&
                        packet[5] == 0 && packet[7] == 2)
                        packet[7] = 1;
                    if (brokenReporting_ && packet.size() == 70 &&
                        packet[0] == 0x0e && le16(packet.data() + 3) == 0x1002 &&
                        packet[5] == 0)
                        packet[6 + 18] &= ~(1U << 2);
                    cb->hciEventReceived(packet);
                }
                else if (type == 2) cb->aclDataReceived(packet);
                else cb->scoDataReceived(packet);
            }
        } catch (const std::exception& error) {
            if (!stop_) {
                ALOGE("Bluetooth transport failed: %s", error.what());
                if (!reported) cb->initializationComplete(Status::HARDWARE_INITIALIZATION_ERROR);
                else LOG_ALWAYS_FATAL("Lost initialized Bluetooth transport: %s", error.what());
            }
        }
        std::lock_guard<std::mutex> guard(tx_);
        ready_ = false;
        fd_.reset();  // Release precisely this BT function vote; Wi-Fi remains owned by WMT.
    }

    ndk::ScopedAStatus send(uint8_t type, const Bytes& packet, size_t header, size_t payload) {
        if (packet.size() < header || packet.size() - header != payload)
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        std::lock_guard<std::mutex> guard(tx_);
        if (!ready_ || stop_) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        try {
            if (limitedLeMask_ && type == 1 && packet.size() == 11 &&
                le16(packet.data()) == 0x2001) {
                Bytes mask{0x01, 0x20, 0x08, uint8_t(packet[3] & 0x1f), 0, 0, 0, 0, 0, 0, 0};
                writePacket(type, mask);
            } else {
                writePacket(type, packet);
            }
        }
        catch (const std::exception& error) {
            ALOGE("HCI send: %s", error.what());
            return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
        }
        return ndk::ScopedAStatus::ok();
    }

    unique_fd fd_, cancel_;
    std::mutex lifecycle_, tx_;
    std::atomic<bool> stop_{false}, ready_{false};
    bool limitedFeaturePages_ = false;
    bool brokenReporting_ = false;
    bool limitedLeMask_ = false;
    std::thread thread_;
    AIBinder_DeathRecipient* death_;
    std::shared_ptr<IBluetoothHciCallbacks> callback_;
};
}  // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    auto service = ndk::SharedRefBase::make<BluetoothHci>();
    std::string instance = std::string(BluetoothHci::descriptor) + "/default";
    binder_status_t status = AServiceManager_addService(service->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) { ALOGE("Register Bluetooth HCI: %d", status); return 1; }
    ALOGI("MT6572 Bluetooth HCI registered");
    ABinderProcess_joinThreadPool();
    return 1;
}
