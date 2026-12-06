#pragma once
#include "fernet.hpp"
#include "../persistence/io.hpp"
#include "pal_native/prompt_ir.hpp"
#include "pal_native/secret_values.hpp"
#include "pal_native/json_values.hpp"
#include <lease/lease.hpp>
#include <map>
#include <optional>

namespace pal::native_v1::security {
enum class StoreCode {
    invalid,
    missing,
    corrupt,
    crypto,
    busy,
    io,
    limit,
    uncertain,
    unavailable,
    closed
};
struct StoreFailure {
    StoreCode code;
    int system = 0;
};
template <class T> using StoreResult = std::variant<T, StoreFailure>;
using StoreStatus = std::optional<StoreFailure>;
inline StoreFailure store_io() noexcept {
    return {StoreCode::io, errno};
}
inline StoreFailure crypto_failure(fernet::Failure failure) noexcept {
    if (failure == fernet::Failure::limit)
        return {StoreCode::limit};
    if (failure == fernet::Failure::unavailable)
        return {StoreCode::crypto};
    return {StoreCode::corrupt};
}
struct OpenedSecret {
    std::string value;
    bool legacy = false;
};
// The owner configures its keys once; file transactions borrow it only on
// that owner's lane. No keys/record data are passed to the model transport.
class SecretKeys {
    fernet::Key primary_;
    std::optional<fernet::Key> legacy_;

  public:
    SecretKeys(fernet::Key primary, std::optional<fernet::Key> legacy)
        : primary_(std::move(primary)), legacy_(std::move(legacy)) {}
    SecretKeys(SecretKeys&&) = default;
    SecretKeys(SecretKeys const&) = delete;
    static StoreResult<SecretKeys> build(std::string primary,
                                         std::optional<std::string> legacy = {}) {
        auto key = fernet::Key::from_encoded(std::move(primary));
        if (auto* f = std::get_if<fernet::Failure>(&key))
            return crypto_failure(*f);
        std::optional<fernet::Key> old;
        if (legacy) {
            auto previous = fernet::Key::from_encoded(std::move(*legacy));
            if (auto* f = std::get_if<fernet::Failure>(&previous))
                return crypto_failure(*f);
            old.emplace(std::move(std::get<fernet::Key>(previous)));
        }
        return SecretKeys(std::move(std::get<fernet::Key>(key)), std::move(old));
    }
    static StoreResult<SecretKeys> derive(SecretStoreSetup input) {
        if (input.root.empty() || input.username.empty() ||
            input.root.find('\0') != std::string::npos ||
            input.username.find('\0') != std::string::npos ||
            input.hostname.find('\0') != std::string::npos)
            return StoreFailure{StoreCode::invalid};
        auto base = input.username + ":" + input.root + ":pal_v2_secrets";
        auto derive_one = [](std::string identity) -> StoreResult<fernet::Key> {
            constexpr unsigned char salt[] = "pal_v2_secret_salt";
            if (identity.size() > std::size_t(std::numeric_limits<int>::max()))
                return StoreFailure{StoreCode::limit};
            fernet::Cleansed raw(fernet::Bytes(32));
            if (PKCS5_PBKDF2_HMAC(identity.data(), static_cast<int>(identity.size()), salt,
                                  sizeof(salt) - 1, 200000, EVP_sha256(), raw.value.size(),
                                  raw.value.data()) != 1)
                return StoreFailure{StoreCode::crypto};
            auto key = fernet::Key::from_bytes(std::move(raw.value));
            if (auto* error = std::get_if<fernet::Failure>(&key))
                return crypto_failure(*error);
            return std::move(std::get<fernet::Key>(key));
        };
        auto primary = derive_one(base);
        if (auto* error = std::get_if<StoreFailure>(&primary))
            return *error;
        std::optional<fernet::Key> legacy;
        if (!input.hostname.empty()) {
            auto old = derive_one(input.hostname + ":" + base);
            if (auto* error = std::get_if<StoreFailure>(&old))
                return *error;
            legacy.emplace(std::move(std::get<fernet::Key>(old)));
        }
        return SecretKeys(std::move(std::get<fernet::Key>(primary)), std::move(legacy));
    }
    StoreResult<OpenedSecret> open(std::string token) const {
        auto actual = primary_.open(token);
        if (auto* text = std::get_if<std::string>(&actual))
            return OpenedSecret{std::move(*text)};
        if (std::get<fernet::Failure>(actual) != fernet::Failure::authentication || !legacy_)
            return crypto_failure(std::get<fernet::Failure>(actual));
        auto prior = legacy_->open(std::move(token));
        if (auto* text = std::get_if<std::string>(&prior))
            return OpenedSecret{std::move(*text), true};
        return crypto_failure(std::get<fernet::Failure>(prior));
    }
    StoreResult<std::string> seal(std::string value, std::uint64_t timestamp) const {
        auto token = primary_.seal(std::move(value), timestamp);
        if (auto* error = std::get_if<fernet::Failure>(&token))
            return crypto_failure(*error);
        return std::move(std::get<std::string>(token));
    }
};
using KeyAccess = lease::access::shared_access<SecretKeys const>;

class SecretFileTransaction {
    using Descriptor = persistence::Descriptor;
    using Index = std::map<std::pair<std::string, std::string>, std::string>;
    static constexpr std::size_t max_file = 32 * 1024 * 1024;
    Descriptor root_, fence_;
    Index records_;
    explicit SecretFileTransaction(Descriptor root, Descriptor fence, Index records)
        : root_(std::move(root)), fence_(std::move(fence)), records_(std::move(records)) {}

    // Both native and portable writers participate in secrets.json.lock.
    // Commit an entirely encrypted document; no plaintext temporary file.
    StoreStatus publish() {
        ir::Json doc = ir::Json::object();
        for (auto const& [ref, token] : records_) {
            auto name = ref.first + ":" + ref.second;
            if (doc.contains(name))
                return StoreFailure{StoreCode::corrupt};
            doc.emplace(
                std::move(name),
                ir::Json{{"service", ref.first}, {"account", ref.second}, {"encrypted", token}});
        }
        auto encoded = doc.dump();
        encoded.push_back('\n');
        if (encoded.size() > max_file)
            return StoreFailure{StoreCode::limit};
        auto entropy = persistence::random_hash();
        if (!entropy.failure.ok())
            return StoreFailure{StoreCode::crypto};
        auto tmp = ".secrets-" + persistence::hex(entropy.value);
        Descriptor output(::openat(root_.get(), tmp.c_str(),
                                   O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (!output.valid())
            return store_io();
        auto cleanup = [&]() { (void)::unlinkat(root_.get(), tmp.c_str(), 0); };
        if (::fchmod(output.get(), 0600) != 0 ||
            !persistence::write_all(
                output.get(),
                {reinterpret_cast<unsigned char const*>(encoded.data()), encoded.size()}, 0) ||
            ::fsync(output.get()) != 0) {
            auto failure = store_io();
            cleanup();
            return failure;
        }
        if (auto error = output.close()) {
            cleanup();
            return StoreFailure{StoreCode::io, error};
        }
        if (::renameat(root_.get(), tmp.c_str(), root_.get(), "secrets.json") != 0) {
            auto failure = store_io();
            cleanup();
            return failure;
        }
        if (::fsync(root_.get()) != 0)
            return StoreFailure{StoreCode::uncertain, errno};
        return {};
    }
    static bool valid_ref(SecretRef ref) {
        return !ref.service.empty() && !ref.account.empty() &&
               ref.service.find('\0') == std::string::npos &&
               ref.account.find('\0') == std::string::npos && ir::valid_utf8(ref.service) &&
               ir::valid_utf8(ref.account);
    }

  public:
    SecretFileTransaction(SecretFileTransaction const&) = delete;
    SecretFileTransaction(SecretFileTransaction&&) = default;
    // Nonblocking lock admission, for a native FF owner to wait/retry without
    // blocking its model loop or monopolizing a libuv shared worker.
    static StoreResult<SecretFileTransaction> begin(std::string root, KeyAccess keys,
                                                    std::uint64_t timestamp) {
        if (root.empty() || root.find('\0') != std::string::npos)
            return StoreFailure{StoreCode::invalid};
        Descriptor directory(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (!directory.valid())
            return store_io();
        Descriptor fence(::openat(directory.get(), "secrets.json.lock",
                                  O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (!fence.valid())
            return store_io();
        struct stat fence_stat{};
        if (::fstat(fence.get(), &fence_stat) != 0)
            return store_io();
        if (!S_ISREG(fence_stat.st_mode))
            return StoreFailure{StoreCode::corrupt};
        if (::fchmod(fence.get(), 0600) != 0)
            return store_io();
        if (::flock(fence.get(), LOCK_EX | LOCK_NB) != 0)
            return errno == EAGAIN || errno == EWOULDBLOCK ? StoreFailure{StoreCode::busy, errno}
                                                           : store_io();
        Descriptor input(::openat(directory.get(), "secrets.json",
                                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!input.valid()) {
            if (errno != ENOENT)
                return store_io();
            return SecretFileTransaction(std::move(directory), std::move(fence), {});
        }
        struct stat stat{};
        if (::fstat(input.get(), &stat) != 0)
            return store_io();
        if (!S_ISREG(stat.st_mode) || stat.st_size <= 0)
            return StoreFailure{StoreCode::corrupt};
        if (::fchmod(input.get(), 0600) != 0)
            return store_io();
        if (std::uint64_t(stat.st_size) > max_file)
            return StoreFailure{StoreCode::limit};
        fernet::Cleansed bytes(std::string(std::size_t(stat.st_size), '\0'));
        if (!persistence::read_all(
                input.get(),
                {reinterpret_cast<unsigned char*>(bytes.value.data()), bytes.value.size()}))
            return store_io();
        auto parsed = ir::parse_json(bytes.value);
        auto* doc = std::get_if<ir::Json>(&parsed);
        if (!doc || !doc->is_object())
            return StoreFailure{StoreCode::corrupt};
        Index records;
        bool migrate = false;
        for (auto& entry : *doc) {
            if (!entry.is_object())
                continue;
            auto service = entry.find("service");
            if (service == entry.end() || !service->is_string() ||
                service->get_ref<std::string const&>().empty())
                continue;
            auto account = entry.find("account");
            std::string name = account != entry.end() && account->is_string() &&
                                       !account->get_ref<std::string const&>().empty()
                                   ? account->get<std::string>()
                                   : "api-key";
            auto ref = SecretRef{service->get<std::string>(), std::move(name)};
            if (!valid_ref(ref))
                return StoreFailure{StoreCode::corrupt};
            auto encrypted = entry.find("encrypted");
            std::string token;
            if (encrypted != entry.end() && encrypted->is_string() &&
                !encrypted->get_ref<std::string const&>().empty()) {
                token = encrypted->get<std::string>();
                auto opened =
                    keys.read([token](SecretKeys const& owner) { return owner.open(token); });
                if (auto* error = std::get_if<StoreFailure>(&opened))
                    return *error;
                auto value = std::move(std::get<OpenedSecret>(opened));
                fernet::Cleansed secret(std::move(value.value));
                if (!ir::valid_utf8(secret.value))
                    return StoreFailure{StoreCode::corrupt};
                if (value.legacy) {
                    auto sealed = keys.read([&](SecretKeys const& owner) {
                        return owner.seal(std::move(secret.value), timestamp);
                    });
                    if (auto* error = std::get_if<StoreFailure>(&sealed))
                        return *error;
                    token = std::move(std::get<std::string>(sealed));
                    migrate = true;
                }
            } else {
                auto plaintext = entry.find("value");
                if (plaintext == entry.end() || !plaintext->is_string() ||
                    plaintext->get_ref<std::string const&>().empty())
                    continue;
                auto value = std::move(plaintext->get_ref<std::string&>());
                auto sealed = keys.read([&](SecretKeys const& owner) {
                    return owner.seal(std::move(value), timestamp);
                });
                if (auto* error = std::get_if<StoreFailure>(&sealed))
                    return *error;
                token = std::move(std::get<std::string>(sealed));
                migrate = true;
            }
            if (!records
                     .emplace(std::pair{std::move(ref.service), std::move(ref.account)},
                              std::move(token))
                     .second)
                return StoreFailure{StoreCode::corrupt};
        }
        SecretFileTransaction tx(std::move(directory), std::move(fence), std::move(records));
        if (migrate)
            if (auto failure = tx.publish())
                return *failure;
        return tx;
    }
    StoreResult<std::string> get(SecretRef ref, KeyAccess keys) const {
        if (!valid_ref(ref))
            return StoreFailure{StoreCode::invalid};
        auto found = records_.find({std::move(ref.service), std::move(ref.account)});
        if (found == records_.end())
            return StoreFailure{StoreCode::missing};
        // The file was already authenticated while the transaction held its lock.
        auto opened = keys.read(
            [token = found->second](SecretKeys const& owner) { return owner.open(token); });
        if (auto* error = std::get_if<StoreFailure>(&opened))
            return *error;
        return std::move(std::get<OpenedSecret>(opened).value);
    }
    // The transaction is consumed on a final update, including any failure.
    // A failed publish never authorizes a subsequent in-memory commit.
    static StoreStatus set(SecretFileTransaction tx, SecretRef ref, std::string value,
                           KeyAccess keys, std::uint64_t timestamp) {
        fernet::Cleansed secret(std::move(value));
        if (!valid_ref(ref) || !ir::valid_utf8(secret.value))
            return StoreFailure{StoreCode::invalid};
        auto sealed = keys.read([&](SecretKeys const& owner) {
            return owner.seal(std::move(secret.value), timestamp);
        });
        if (auto* error = std::get_if<StoreFailure>(&sealed))
            return *error;
        tx.records_.insert_or_assign({std::move(ref.service), std::move(ref.account)},
                                     std::move(std::get<std::string>(sealed)));
        return tx.publish();
    }
};
}
