#include "jit_code_mem.h"

#include <mutex>
#include <vector>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__linux__) || defined(__ANDROID__)
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001u
#endif
#endif

namespace {

struct CodeChunk {
    uint8_t* rw = nullptr;
    uint8_t* rx = nullptr;
    size_t size = 0;
    size_t used = 0;
};

std::mutex s_code_lock;
std::vector<CodeChunk> s_chunks;
int s_available = -1;

constexpr size_t kChunkBytes = 1u << 20;   /* 1 MiB per memfd chunk */
constexpr size_t kAlign = 64;

#if defined(__linux__) || defined(__ANDROID__)
int make_memfd(const char* name)
{
#ifdef SYS_memfd_create
    return (int)syscall(SYS_memfd_create, name, MFD_CLOEXEC);
#else
    (void)name;
    errno = ENOSYS;
    return -1;
#endif
}

bool make_chunk(CodeChunk* out, size_t size)
{
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    if (!page) return false;
    size = (size + page - 1) & ~(page - 1);
    const int fd = make_memfd("dcps3-jit");
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return false;
    }
    void* rw = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    void* rx = mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    close(fd);
    if (rw == MAP_FAILED || rx == MAP_FAILED) {
        if (rw != MAP_FAILED) munmap(rw, size);
        if (rx != MAP_FAILED) munmap(rx, size);
        return false;
    }
    out->rw = (uint8_t*)rw;
    out->rx = (uint8_t*)rx;
    out->size = size;
    out->used = 0;
    return true;
}
#else
int make_memfd(const char*) { return -1; }
bool make_chunk(CodeChunk*, size_t) { return false; }
#endif

} // namespace

extern "C" int dcps3_jit_code_available(void)
{
    if (s_available < 0) {
        std::lock_guard<std::mutex> lock(s_code_lock);
        if (s_available < 0) {
            int fd = make_memfd("dcps3-jit-probe");
            if (fd >= 0) { close(fd); s_available = 1; }
            else s_available = 0;
        }
    }
    return s_available;
}

extern "C" int dcps3_jit_code_claim(size_t bytes, void** rw, void** rx)
{
    if (!bytes || !rw || !rx) return 0;
    bytes = (bytes + kAlign - 1) & ~(kAlign - 1);
    std::lock_guard<std::mutex> lock(s_code_lock);
    for (auto& c : s_chunks) {
        if (c.size - c.used >= bytes) {
            size_t off = c.used;
            c.used += bytes;
            *rw = c.rw + off;
            *rx = c.rx + off;
            return 1;
        }
    }
    CodeChunk c;
    size_t want = bytes > kChunkBytes ? bytes : kChunkBytes;
    if (!make_chunk(&c, want)) return 0;
    c.used = bytes;
    *rw = c.rw;
    *rx = c.rx;
    s_chunks.push_back(c);
    return 1;
}

extern "C" void dcps3_jit_code_commit(void* rx, size_t bytes)
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin___clear_cache((char*)rx, (char*)rx + bytes);
#else
    (void)rx; (void)bytes;
#endif
}
