/*
 * Swiftify, a spotify player for desktop
 * Copyright (C) 2026  shred0s
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "spotify/CredentialStore.h"

#include "spotify/SpotifyError.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTimeZone>
#include <qt6keychain/keychain.h>

#include <openssl/evp.h>
#include <QCoroSignal>
#include <QLoggingCategory>

namespace swiftify {

Q_LOGGING_CATEGORY(lcCredentials, "swiftify.credentials")

namespace {

SpotifyError storeError(const QString &operation, const QString &detail)
{
    return {SpotifyError::Kind::Credentials,
            QStringLiteral("Could not %1 the saved Spotify login: %2").arg(operation, detail)};
}

/// the errors that mean the keychain cannot be used at all, as opposed to
/// one entry being refused: no backend, no service, no session bus, or a
/// backend that is not activatable (secret-service's answer to a bus with
/// nothing to start, or a keyring that is locked with no way to unlock it)
bool keychainUnusable(QKeychain::Error error)
{
    return error == QKeychain::NoBackendAvailable || error == QKeychain::NotImplemented
           || error == QKeychain::OtherError || error == QKeychain::AccessDenied;
}

/// what a sealed login starts with, so a file from an older build, or one
/// written by hand, is never mistaken for a sealed one
constexpr char kSealedPrefix[] = "swiftify-sealed-1:";

QByteArray randomBytes(int count)
{
    QByteArray bytes(count, Qt::Uninitialized);
    QRandomGenerator::system()->generate(bytes.begin(), bytes.end());
    return bytes;
}

/// the login sealed: a 12 byte nonce, then AES-256-GCM's ciphertext and tag
QByteArray seal(const QByteArray &plain, const QByteArray &key)
{
    if (key.size() != 32) {
        return {};
    }
    const QByteArray nonce = randomBytes(12);
    QByteArray sealed(nonce.size() + plain.size() + 16, Qt::Uninitialized);
    memcpy(sealed.data(), nonce.constData(), size_t(nonce.size()));
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        return {};
    }
    int written = 0;
    int total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
              && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
              && EVP_EncryptInit_ex(ctx, nullptr, nullptr,
                                    reinterpret_cast<const unsigned char *>(key.constData()),
                                    reinterpret_cast<const unsigned char *>(nonce.constData()))
                     == 1;
    auto *out = reinterpret_cast<unsigned char *>(sealed.data() + nonce.size());
    if (ok && !plain.isEmpty()) {
        ok = EVP_EncryptUpdate(ctx, out, &written,
                               reinterpret_cast<const unsigned char *>(plain.constData()),
                               int(plain.size()))
             == 1;
        total = written;
    }
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, out + total, &written) == 1;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, out + total) == 1;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok ? QByteArray(kSealedPrefix) + sealed : QByteArray();
}

/// the login unsealed, nullopt when it was changed after sealing or the key
/// is not the one it was sealed with
std::optional<QByteArray> unseal(const QByteArray &stored, const QByteArray &key)
{
    const QByteArray prefix(kSealedPrefix);
    if (key.size() != 32 || !stored.startsWith(prefix)) {
        return std::nullopt;
    }
    const QByteArray sealed = stored.mid(prefix.size());
    if (sealed.size() < 12 + 16) {
        return std::nullopt;
    }
    const QByteArray nonce = sealed.left(12);
    const int cipherSize = int(sealed.size()) - 12 - 16;
    QByteArray plain(cipherSize, Qt::Uninitialized);
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        return std::nullopt;
    }
    int written = 0;
    int total = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
              && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) == 1
              && EVP_DecryptInit_ex(ctx, nullptr, nullptr,
                                    reinterpret_cast<const unsigned char *>(key.constData()),
                                    reinterpret_cast<const unsigned char *>(nonce.constData()))
                     == 1;
    const auto *in = reinterpret_cast<const unsigned char *>(sealed.constData() + 12);
    auto *out = reinterpret_cast<unsigned char *>(plain.data());
    if (ok && cipherSize > 0) {
        ok = EVP_DecryptUpdate(ctx, out, &written, in, cipherSize) == 1;
        total = written;
    }
    if (ok) {
        // the tag is not written through, so the final step may see it
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16,
                                 const_cast<unsigned char *>(in + cipherSize))
             == 1
             && EVP_DecryptFinal_ex(ctx, out + total, &written) == 1;
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok ? std::optional(plain) : std::nullopt;
}

} // namespace

QByteArray StoredCredentials::toJson() const
{
    QJsonObject object {
        {QStringLiteral("clientID"), clientId},
        {QStringLiteral("refreshToken"), refreshToken},
        {QStringLiteral("authorizationVersion"), authorizationVersion},
    };
    if (!playbackLogin.isEmpty()) {
        object.insert(QStringLiteral("playbackLogin"), playbackLogin);
    }
    if (!accessToken.isEmpty() && accessTokenExpiration.isValid()) {
        object.insert(QStringLiteral("accessToken"), accessToken);
        object.insert(QStringLiteral("accessTokenExpiration"), accessTokenExpiration.toMSecsSinceEpoch());
    }
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

std::optional<StoredCredentials> StoredCredentials::fromJson(const QByteArray &json)
{
    const QJsonObject object = QJsonDocument::fromJson(json).object();
    StoredCredentials credentials;
    credentials.clientId = object.value(QStringLiteral("clientID")).toString();
    credentials.refreshToken = object.value(QStringLiteral("refreshToken")).toString();
    credentials.authorizationVersion = object.value(QStringLiteral("authorizationVersion")).toInt();
    credentials.playbackLogin = object.value(QStringLiteral("playbackLogin")).toString();
    credentials.accessToken = object.value(QStringLiteral("accessToken")).toString();
    if (const qint64 expiration = object.value(QStringLiteral("accessTokenExpiration")).toInteger(); expiration > 0) {
        credentials.accessTokenExpiration = QDateTime::fromMSecsSinceEpoch(expiration, QTimeZone::UTC);
    }
    // a login spotify revoked can still play through librespot's own
    if (credentials.clientId.isEmpty() || (credentials.refreshToken.isEmpty() && credentials.playbackLogin.isEmpty())) {
        return std::nullopt;
    }
    return credentials;
}

QString CredentialStore::accountName(Account account)
{
    return account == Account::Playback ? QStringLiteral("spotify-oauth") : QStringLiteral("spotify-library-oauth");
}

QString KeychainCredentialStore::fallbackPath() const
{
    return m_fallback ? credentialsPath() : QString();
}

QString KeychainCredentialStore::keyPath() const
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("login.key"));
}

QString KeychainCredentialStore::credentialsPath() const
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("login.ini"));
}

QByteArray &KeychainCredentialStore::fileKey()
{
    if (!m_key.isEmpty()) {
        return m_key;
    }
    QFile keyFile(keyPath());
    QByteArray key;
    if (keyFile.open(QIODevice::ReadOnly)) {
        key = QByteArray::fromBase64(keyFile.readAll().trimmed());
    }
    if (key.size() != 32) {
        // a key that cannot be written would be made afresh on every launch,
        // leaving every login unopenable, so the file must take it
        key = randomBytes(32);
        QDir().mkpath(QFileInfo(keyFile).absolutePath());
        if (!keyFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            qCWarning(lcCredentials) << "the login key cannot be written:" << keyFile.errorString();
            return m_key;
        }
        keyFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        keyFile.write(key.toBase64());
        keyFile.close();
        QFile written(keyPath());
        if (!written.open(QIODevice::ReadOnly)
            || QByteArray::fromBase64(written.readAll().trimmed()).size() != 32) {
            qCWarning(lcCredentials) << "the login key did not read back; the login cannot be kept";
            return m_key;
        }
    }
    m_key = key;
    return m_key;
}

QCoro::Task<std::optional<StoredCredentials>> KeychainCredentialStore::load(Account account)
{
    QKeychain::ReadPasswordJob job(service());
    job.setAutoDelete(false);
    job.setKey(accountName(account));
    job.start();
    co_await qCoro(&job, &QKeychain::Job::finished);

    if (job.error() == QKeychain::EntryNotFound) {
        // never saved to the keychain; the file, if one was, may still have it
    } else if (job.error() == QKeychain::NoError) {
        const auto credentials = StoredCredentials::fromJson(job.binaryData());
        if (!credentials) {
            throw storeError(QStringLiteral("load"), QStringLiteral("it is damaged."));
        }
        co_return credentials;
    } else if (keychainUnusable(job.error())) {
        qCInfo(lcCredentials) << "the keychain cannot be used, reading the login file:"
                              << job.errorString();
        m_fallback = true;
    } else {
        throw storeError(QStringLiteral("load"), job.errorString());
    }

    QSettings settings(credentialsPath(), QSettings::IniFormat);
    const QString stored = settings.value(accountName(account)).toString();
    if (stored.isEmpty()) {
        co_return std::nullopt;
    }
    const std::optional<QByteArray> plain = unseal(QByteArray::fromBase64(stored.toLatin1()), fileKey());
    if (!plain) {
        // a file this build cannot open, from one that sealed it another
        // way or with a key that was lost: kept beside it for a look, and
        // the login starts over rather than failing on every launch
        const QString aside = credentialsPath() + QStringLiteral(".unreadable");
        QFile::remove(aside);
        QFile::rename(credentialsPath(), aside);
        qCWarning(lcCredentials) << "the saved login cannot be unsealed; kept as" << aside;
        co_return std::nullopt;
    }
    const auto credentials = StoredCredentials::fromJson(*plain);
    if (!credentials) {
        throw storeError(QStringLiteral("load"), QStringLiteral("it is damaged."));
    }
    co_return credentials;
}

QCoro::Task<> KeychainCredentialStore::save(Account account, StoredCredentials credentials)
{
    if (!m_fallback) {
        QKeychain::WritePasswordJob job(service());
        job.setAutoDelete(false);
        job.setKey(accountName(account));
        job.setBinaryData(credentials.toJson());
        job.start();
        co_await qCoro(&job, &QKeychain::Job::finished);
        if (job.error() == QKeychain::NoError) {
            co_return;
        }
        if (!keychainUnusable(job.error())) {
            throw storeError(QStringLiteral("save"), job.errorString());
        }
        qCWarning(lcCredentials) << "the keychain cannot be used, saving the login to a file:"
                                 << job.errorString();
        m_fallback = true;
    }
    const QByteArray sealed = seal(credentials.toJson(), fileKey());
    if (sealed.isEmpty()) {
        throw storeError(QStringLiteral("save"), QStringLiteral("it could not be sealed."));
    }
    QSettings settings(credentialsPath(), QSettings::IniFormat);
    settings.setValue(accountName(account), QString::fromLatin1(sealed.toBase64()));
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        throw storeError(QStringLiteral("save"), QStringLiteral("the login file could not be written."));
    }
}

QCoro::Task<> KeychainCredentialStore::removeAll()
{
    QFile(credentialsPath()).remove();
    QFile(keyPath()).remove();
    m_key.clear();
    for (const Account account : {Account::Playback, Account::Library}) {
        QKeychain::DeletePasswordJob job(service());
        job.setAutoDelete(false);
        job.setKey(accountName(account));
        job.start();
        co_await qCoro(&job, &QKeychain::Job::finished);
        if (job.error() != QKeychain::NoError && job.error() != QKeychain::EntryNotFound) {
            throw storeError(QStringLiteral("delete"), job.errorString());
        }
    }
}

QCoro::Task<std::optional<StoredCredentials>> MemoryCredentialStore::load(Account account)
{
    const auto found = items.constFind(account);
    co_return found == items.cend() ? std::nullopt : std::optional(*found);
}

QCoro::Task<> MemoryCredentialStore::save(Account account, StoredCredentials credentials)
{
    items.insert(account, credentials);
    co_return;
}

QCoro::Task<> MemoryCredentialStore::removeAll()
{
    items.clear();
    co_return;
}

} // namespace swiftify
