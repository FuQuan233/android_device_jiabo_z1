// SPDX-License-Identifier: GPL-2.0-only
/* Isolated ARM32 legacy control -> native, owned decoder jobs. */
#define _LARGEFILE64_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "mt6580-vcodec.h"
#include "val-buffer-bridge.h"
#include "legacy_loader.h"

#define SLOTS 32
#define LEGACY(n) (0x40044d00U | (n))
#define VDEC_BASE 0x14017000ULL
#define VDEC_SIZE 0x1000
#define AUX_BASE 0x14016000ULL
#define AUX_SIZE 0x1000
struct legacy_lock { uint32_t handle, handle_size, lock, timeout,
	reserved, reserved_size, type; };
struct legacy_isr { uint32_t handle, handle_size, type, isr_fn,
	reserved, reserved_size, timeout, count, status[16]; };
struct legacy_tids { uint32_t count, ids[16]; };
struct oal_header { uint32_t completed, timeout, count, status; };
struct oal_status { uint32_t address, value; };
struct context {
	struct legacy_tids tids;
	uintptr_t header;
	uint32_t handle, driver_type;
};
struct regmap { _Atomic uintptr_t va; _Atomic size_t size; _Atomic uint32_t offset; };
static pthread_mutex_t control = PTHREAD_MUTEX_INITIALIZER;
static int legacy_fds[128];
static struct context contexts[SLOTS];
static struct regmap registers[SLOTS];
struct legacy_memory { uint32_t type, size, va, iova, alignment, aligned_va, aligned_iova,
    codec, reserved, id; };
struct coherent_map { struct mt6580_vcodec_buffer buffer; uintptr_t va; };
static struct coherent_map coherent[SLOTS];

static int coherent_range(uintptr_t va, size_t size, uint32_t *id, uint32_t *offset)
{
    if (!mt6572_bridge_buffer(va, size, id, offset, 1))
        return 0;
    for (unsigned int i = 0; i < SLOTS; i++) {
        if (coherent[i].va && va >= coherent[i].va &&
            va - coherent[i].va <= coherent[i].buffer.size &&
            size <= coherent[i].buffer.size - (va - coherent[i].va)) {
            *id = coherent[i].buffer.id;
            *offset = va - coherent[i].va;
            return 0;
        }
    }
    return -1;
}
static unsigned int dec_users, enc_users;
static pid_t control_pid;
static uint32_t engine_type;
static void *(*next_dlopen)(const char *, int);
static pthread_once_t loader_once = PTHREAD_ONCE_INIT;
_Static_assert(sizeof(struct legacy_lock) == 28, "lock32");
_Static_assert(sizeof(struct legacy_isr) == 96, "isr32");
_Static_assert(sizeof(struct legacy_tids) == 68, "tids32");

__attribute__((constructor)) static void control_init(void)
{
	control_pid = getpid();
}
static int driver_type_valid(uint32_t type)
{
	return type == MT6580_VCODEC_H264_DRIVER ||
		type == MT6580_VCODEC_MP4_ENC_DRIVER;
}
int mt6572_bridge_set_engine(int encoder)
{
	if (encoder != 0 && encoder != 1) {
		errno = EINVAL;
		return -1;
	}
	uint32_t type = encoder ? MT6580_VCODEC_MP4_ENC_DRIVER : MT6580_VCODEC_H264_DRIVER;
	pthread_mutex_lock(&control);
	int ret = 0;
	if (engine_type && engine_type != type) {
		errno = EBUSY;
		ret = -1;
	} else {
		engine_type = type;
	}
	pthread_mutex_unlock(&control);
	return ret;
}

static int raw_ioctl(int fd, unsigned long cmd, void *arg)
{
	return syscall(__NR_ioctl, fd, cmd, arg);
}
static int is_legacy(int fd)
{
	if (fd < 0 || fd == INT32_MAX) return 0;
	for (unsigned int i = 0; i < 128; i++)
		if (__atomic_load_n(&legacy_fds[i], __ATOMIC_ACQUIRE) == fd + 1) return 1;
	return 0;
}
static int open_impl(const char *path, int flags, mode_t mode)
{
	if (!strcmp(path, "/dev/Vcodec")) {
		int fd, base;
		if (control_pid != getpid()) { errno = EPERM; return -1; }
		base = mt6572_bridge_fd();
		if (base < 0) return -1;
		fd = fcntl(base, F_DUPFD_CLOEXEC, 3);
		if (fd < 0) return -1;
		pthread_mutex_lock(&control);
		for (unsigned int i = 0; i < 128; i++) if (!legacy_fds[i]) {
			__atomic_store_n(&legacy_fds[i], fd + 1, __ATOMIC_RELEASE);
			pthread_mutex_unlock(&control);
			fprintf(stderr, "LEGACY_OPEN fd=%d native=%d\n", fd, base);
			return fd;
		}
		pthread_mutex_unlock(&control);
		syscall(__NR_close, fd);
		errno = EMFILE;
		return -1;
	}
	return syscall(__NR_openat, AT_FDCWD, path, flags, mode);
}
int open(const char *path, int flags, ...)
{
	mode_t mode = 0;
	if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
		va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
	}
	return open_impl(path, flags, mode);
}
int open64(const char *path, int flags, ...)
{
	mode_t mode = 0;
	if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
		va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
	}
	return open_impl(path, flags, mode);
}
int __open_2(const char *path, int flags)
{
	if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) { errno = EINVAL; return -1; }
	return open_impl(path, flags, 0);
}
int __open64_2(const char *path, int flags) { return __open_2(path, flags); }
int close(int fd)
{
	if (is_legacy(fd)) {
		pthread_mutex_lock(&control);
		for (unsigned int i = 0; i < 128; i++)
			if (legacy_fds[i] == fd + 1)
				__atomic_store_n(&legacy_fds[i], 0, __ATOMIC_RELEASE);
		pthread_mutex_unlock(&control);
	}
	return syscall(__NR_close, fd);
}
static struct context *thread_context(void)
{
	uint32_t tid = syscall(__NR_gettid);
	for (unsigned int i = 0; i < SLOTS; i++)
		for (unsigned int j = 0; j < contexts[i].tids.count; j++)
			if (contexts[i].tids.ids[j] == tid) return &contexts[i];
	return NULL;
}
/* IRQ completion drops the hardware owner, not its per-file result record.
 * DeInit must release that record before forgetting the native cookie. A live
 * job is cancelled by the kernel's normal IRQ synchronization/ISP-OFF path;
 * an unsafe stop retains its quarantine references independently of this ctx.
 */
static int release_context_job(struct context *ctx, int fd)
{
	struct mt6580_vcodec_job job = {
		.driver_type = ctx->driver_type,
		.handle = ctx->handle,
	};
	int rc;

	if (!ctx->handle) return 0;
	if (!driver_type_valid(ctx->driver_type)) { errno = EINVAL; return -1; }
	rc = raw_ioctl(fd, MT6580_VCODEC_JOB_RELEASE, &job);
	/* EALREADY removed a completed record; ENOENT proves it is gone. */
	if (rc && errno != EALREADY && errno != ENOENT) return rc;
	ctx->handle = 0;
	ctx->driver_type = 0;
	return 0;
}
static int bind_oal(struct context *ctx, uintptr_t address)
{
	struct mt6580_vcodec_oal bind = {0};
	struct oal_header *header = (void *)address;
	struct oal_status *status;
	if (coherent_range(address, sizeof(*header), &bind.header_id, &bind.header_offset)) return -1;
	if (header->count > 16) { errno = EINVAL; return -1; }
	bind.count = header->count;
	status = (void *)(uintptr_t)header->status;
	if (bind.count && coherent_range((uintptr_t)status,
		bind.count * sizeof(*status), &bind.status_id, &bind.status_offset)) return -1;
	for (unsigned int i = 0; i < bind.count; i++) {
		unsigned int j;
		if (status[i].address & 3) { errno = EINVAL; return -1; }
		for (j = 0; j < SLOTS; j++) {
			uintptr_t va = status[i].address;
			if (!registers[j].size || va < registers[j].va ||
			    va - registers[j].va > registers[j].size - 4) continue;
			bind.register_offsets[i] = registers[j].offset + va - registers[j].va;
			break;
		}
		if (j == SLOTS) { errno = EFAULT; return -1; }
	}
	int rc = raw_ioctl(mt6572_bridge_fd(), MT6580_VCODEC_OAL_BIND, &bind);
	if (!rc) ctx->header = address;
	return rc;
}

int ioctl(int fd, int command, ...)
{
	unsigned long cmd = (uint32_t)command;
	va_list ap; void *arg;
	va_start(ap, command); arg = va_arg(ap, void *); va_end(ap);
	int rc = -1, saved;
	if ((cmd & 0xff00) != 0x4d00) return raw_ioctl(fd, cmd, arg);
	pthread_mutex_lock(&control);
	int legacy = is_legacy(fd);
	pthread_mutex_unlock(&control);
	if (!legacy) return raw_ioctl(fd, cmd, arg);
	if (control_pid != getpid()) { errno = EPERM; return -1; }
	pthread_mutex_lock(&control);
	struct context *ctx = thread_context();
	switch (cmd) {
    case LEGACY(0x22): {
        struct legacy_memory *request = arg;
        if (!request || !request->size) { errno = EINVAL; break; }
        for (unsigned int i = 0; i < SLOTS; i++) {
            if (coherent[i].buffer.id)
                continue;
            struct mt6580_vcodec_buffer q = { .fd = -1, .size = request->size };
            rc = raw_ioctl(fd, MT6580_VCODEC_ALLOC, &q);
            if (!rc) {
                coherent[i].buffer = q;
                request->iova = q.iova;
                request->id = q.id;
            }
            break;
        }
        break;
    }
    case LEGACY(0x23): {
        struct legacy_memory *request = arg;
        if (!request || !request->id) { errno = EINVAL; break; }
        for (unsigned int i = 0; i < SLOTS; i++) {
            if (coherent[i].buffer.id != request->id ||
                coherent[i].buffer.iova != request->iova)
                continue;
            struct mt6580_vcodec_buffer q = { .id = request->id };
            rc = raw_ioctl(fd, MT6580_VCODEC_RELEASE, &q);
            if (!rc) {
                memset(&coherent[i], 0, sizeof(coherent[i]));
                request->id = request->iova = 0;
            }
            break;
        }
        break;
    }
	case LEGACY(0x24): {
		struct legacy_tids *t = arg;
		struct legacy_tids caller = { .count = 1, .ids = {(uint32_t)syscall(__NR_gettid)} };
        if (!t) { errno = EINVAL; break; }
        if (!t->count || t->count > SLOTS)
            t = &caller;
		if (!ctx) for (unsigned int i = 0; i < SLOTS; i++)
			if (!contexts[i].tids.count) { ctx = &contexts[i]; break; }
		if (!ctx) { errno = ENOSPC; break; }
		for (unsigned int i = 0; i < t->count; i++) {
			if (syscall(__NR_tgkill, control_pid, t->ids[i], 0)) { ctx = NULL; break; }
		}
		if (!ctx) { errno = EINVAL; break; }
		ctx->tids = (struct legacy_tids){ .count = t->count };
		memcpy(ctx->tids.ids, t->ids, t->count * sizeof(t->ids[0]));
		rc = 0;
		break;
	}
	case LEGACY(0x20):
		if (!ctx) { errno = EINVAL; break; }
		rc = bind_oal(ctx, (uintptr_t)arg);
		break;
	case LEGACY(0x21):
		ctx = NULL;
		for (unsigned int i = 0; i < SLOTS; i++)
			if (contexts[i].header == (uintptr_t)arg && arg) { ctx = &contexts[i]; break; }
		if (!ctx) { errno = EINVAL; break; }
		if (release_context_job(ctx, fd)) break;
		rc = raw_ioctl(fd, MT6580_VCODEC_OAL_UNBIND, NULL);
		if (!rc) memset(ctx, 0, sizeof(*ctx));
		break;
	case LEGACY(0x0d): {
		struct legacy_lock *old = arg;
		if (!ctx || !ctx->header || !old || !driver_type_valid(engine_type)) { errno = EINVAL; break; }
		uint32_t type = engine_type;
		struct mt6580_vcodec_job job = {
			.driver_type = type,
			.handle = ctx->header,
			.timeout_ms = old->timeout && old->timeout <= 3000 ? old->timeout : 1000,
		};
		if (bind_oal(ctx, ctx->header) || mt6572_bridge_sync(0))
			break;
		rc = raw_ioctl(fd, MT6580_VCODEC_JOB_ACQUIRE, &job);
		if (!rc) {
			ctx->handle = job.handle;
			ctx->driver_type = type;
		}
		break;
	}
	case LEGACY(0x0b): {
		struct legacy_isr *old = arg;
		if (!ctx || !ctx->handle || !old) { errno = EINVAL; break; }
		struct mt6580_vcodec_job job = {
			.driver_type = ctx->driver_type,
			.handle = ctx->handle,
			.timeout_ms = old->timeout && old->timeout <= 3000 ? old->timeout : 1000,
		};
		pthread_mutex_unlock(&control);
		rc = raw_ioctl(fd, MT6580_VCODEC_JOB_WAIT, &job);
		saved = errno;
		pthread_mutex_lock(&control);
		if (!rc)
			mt6572_bridge_sync(1);
		if (rc && saved == ETIMEDOUT)
			saved = ENOENT;
		errno = saved;
		break;
	}
	case LEGACY(0x33):
		if (!ctx) { errno = EINVAL; break; }
		rc = release_context_job(ctx, fd);
		break;
	case LEGACY(0x15):
		if (!arg) { errno = EFAULT; break; }
		*(uint32_t *)arg = ++enc_users; rc = 0; break;
	case LEGACY(0x16):
		if (!arg || !enc_users) { errno = EINVAL; break; }
		*(uint32_t *)arg = --enc_users; rc = 0; break;
	case LEGACY(0x17):
		if (!arg) { errno = EFAULT; break; }
		*(uint32_t *)arg = ++dec_users; rc = 0; break;
	case LEGACY(0x18):
		if (!arg || !dec_users) { errno = EINVAL; break; }
		*(uint32_t *)arg = --dec_users; rc = 0; break;
	case LEGACY(0x27): case LEGACY(0x28):
		/* BSP's codec power-user commands do not program hardware;
		 * actual power is acquired/released with LOCK/IRQ/WAIT above.
		 */
		if (!arg) { errno = EINVAL; break; }
		rc = 0; break;
	case LEGACY(0x34):
		__sync_synchronize(); rc = 0; break;
	case LEGACY(0x31):
		if (!arg) { errno = EFAULT; break; }
		*(uint32_t *)arg = sysconf(_SC_NPROCESSORS_ONLN); rc = 0; break;
	default:
		errno = ENOTTY;
	}
	saved = errno;
	if (rc < 0)
		fprintf(stderr, "MT6572 codec ioctl %lx failed: %d\n", cmd, saved);
	pthread_mutex_unlock(&control);
	errno = saved;
	return rc < 0 ? rc : 255;
}

void *mmap64(void *address, size_t length, int prot, int flags, int fd, off64_t offset)
{
	int legacy;
	void *result;
	legacy = is_legacy(fd);
	if (legacy) {
        for (unsigned int i = 0; i < SLOTS; i++) {
            if (!coherent[i].buffer.id || coherent[i].buffer.iova != (uint64_t)offset)
                continue;
            if (!length || length > coherent[i].buffer.size) {
                errno = EINVAL;
                return MAP_FAILED;
            }
            result = (void *)syscall(__NR_mmap2, address, length, prot, flags, fd,
                                    coherent[i].buffer.mmap_offset >> 12);
            if (result != MAP_FAILED)
                coherent[i].va = (uintptr_t)result;
            return result;
        }
		if ((uint64_t)offset >= VDEC_BASE && (uint64_t)offset < VDEC_BASE + VDEC_SIZE &&
		    length && length <= VDEC_BASE + VDEC_SIZE - offset) {
			offset = MT6580_VCODEC_MMAP_REGS + offset - VDEC_BASE;
		} else if ((uint64_t)offset >= AUX_BASE && (uint64_t)offset < AUX_BASE + AUX_SIZE &&
			   length && length <= AUX_BASE + AUX_SIZE - offset) {
			offset = MT6580_VCODEC_MMAP_AUX + offset - AUX_BASE;
		} else {
			errno = EINVAL; return MAP_FAILED;
		}
	}
	if (offset < 0 || (offset & 4095) || ((uint64_t)offset >> 12) > UINT32_MAX) {
		errno = EINVAL; return MAP_FAILED;
	}
	result = (void *)syscall(__NR_mmap2, address, length, prot, flags, fd,
				(unsigned long)((uint64_t)offset >> 12));
	if (!legacy || result == MAP_FAILED) return result;
	pthread_mutex_lock(&control);
	for (unsigned int i = 0; i < SLOTS; i++) if (!registers[i].size) {
		registers[i].offset = (uint32_t)(offset - MT6580_VCODEC_MMAP_REGS);
		registers[i].va = (uintptr_t)result;
		registers[i].size = length;
		pthread_mutex_unlock(&control);
		return result;
	}
	pthread_mutex_unlock(&control);
	syscall(__NR_munmap, result, length);
	errno = ENOSPC;
	return MAP_FAILED;
}
void *mmap(void *address, size_t length, int prot, int flags, int fd, off_t offset)
{
	return mmap64(address, length, prot, flags, fd, offset);
}
int munmap(void *address, size_t length)
{
	int rc = syscall(__NR_munmap, address, length);
	if (!rc) {
		int found = 0;
		for (unsigned int i = 0; i < SLOTS; i++) {
			uintptr_t va = registers[i].va;
			size_t size = registers[i].size;
			if (size && (uintptr_t)address < va + size &&
			    va < (uintptr_t)address + length) found = 1;
		}
		if (found) {
			pthread_mutex_lock(&control);
			for (unsigned int i = 0; i < SLOTS; i++)
				if (registers[i].size && (uintptr_t)address < registers[i].va + registers[i].size &&
				    registers[i].va < (uintptr_t)address + length)
				{
					registers[i].size = 0;
					registers[i].va = 0;
					registers[i].offset = 0;
				}
			pthread_mutex_unlock(&control);
		}
	}
	return rc;
}
static void loader_init(void) { next_dlopen = dlsym(RTLD_NEXT, "dlopen"); }
void *dlopen(const char *path, int flags)
{
	pthread_once(&loader_once, loader_init);
	const char *directory = Z1_CODEC_LIBDIR;
	char mapped[512];
	if (path && directory && !strncmp(path, "/system/lib/", 12)) {
		const char *name = path + 12;
		if (!strcmp(name, "libh264dec_xa.ca7.so") || !strcmp(name, "libh264dec_xb.ca7.so") || !strcmp(name, "libmp4enc_xa.ca7.so")) {
			int n = snprintf(mapped, sizeof(mapped), "%s/%s", directory, name);
			if (n < 0 || n >= (int)sizeof(mapped)) { errno = ENAMETOOLONG; return NULL; }
			path = mapped;
		}
	}
	return next_dlopen ? next_dlopen(path, flags) : NULL;
}

void VCodecDrvMMAP(uint32_t *request)
{
    if (request[0] == 0x07fff000 && request[1] == 8192) {
        struct mt6572_vcodec_chip_id chip_id;
        int fd = mt6572_bridge_fd();
        if (fd < 0 || raw_ioctl(fd, MT6572_VCODEC_GET_CHIP_ID, &chip_id))
            _exit(92);
        uint8_t *view = mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (view == MAP_FAILED)
            _exit(93);
        memcpy(view + 4096, chip_id.words, sizeof(chip_id.words));
        if (mprotect(view, 8192, PROT_READ))
            _exit(93);
        request[2] = (uintptr_t)view;
        return;
    }
    if (request[0] == 0x14017000 && request[1] == 0x1020)
        request[1] = 4096;
    int fd = open("/dev/Vcodec", O_RDWR | O_CLOEXEC);
    request[2] = fd < 0 ? UINT32_MAX : (uintptr_t)mmap64(NULL, request[1],
        PROT_READ | PROT_WRITE, MAP_SHARED, fd, request[0]);
    if (fd >= 0)
        close(fd);
    if (request[2] == UINT32_MAX)
        _exit(94);
}
