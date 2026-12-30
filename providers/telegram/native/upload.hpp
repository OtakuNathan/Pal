#pragma once
#include <curl/curl.h>
#include <fcntl.h>
#include <memory>
#include <openssl/evp.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
namespace tg {
struct Upload {
    std::string path, name, mime, caption, digest;
    bool pin(std::string& bytes) const {
        if (path.empty() || path.front() != '/' || path.find('\0') != path.npos || name.empty() ||
            name.find_first_of("/\\\r\n") != name.npos || name.find('\0') != name.npos ||
            mime.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTU"
                                   "VWXYZ0123456789.-_+/") != mime.npos ||
            digest.size() != 64)
            return false;
        struct File {
            int fd;
            ~File() {
                if (fd >= 0)
                    ::close(fd);
            }
        } f{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
        struct stat st{};
        if (f.fd < 0 || fstat(f.fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
            st.st_size > 50 * 1024 * 1024)
            return false;
        bytes.resize(st.st_size);
        for (size_t offset = 0; offset < bytes.size();) {
            auto n = ::read(f.fd, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return false;
            offset += n;
        }
        char extra;
        if (::read(f.fd, &extra, 1) != 0)
            return false;
        unsigned char sum[EVP_MAX_MD_SIZE];
        unsigned length{};
        if (EVP_Digest(bytes.data(), bytes.size(), sum, &length, EVP_sha256(), nullptr) != 1 ||
            length != 32)
            return false;
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < length; ++i)
            if (hex[sum[i] >> 4] != digest[2 * i] || hex[sum[i] & 15] != digest[2 * i + 1])
                return false;
        return true;
    }
};
} // namespace tg
