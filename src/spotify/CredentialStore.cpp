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
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimeZone>
#include <qt6keychain/keychain.h>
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
    return m_fallback && m_file ? m_file->fileName() : QString();
}

std::optional<QSettings> &KeychainCredentialStore::file()
{
    if (!m_file) {
        const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(folder);
        m_file.emplace(QDir(folder).filePath(QStringLiteral("login.ini")), QSettings::IniFormat);
    }
    return m_file;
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

    std::optional<QSettings> &settings = file();
    const QString stored = settings->value(accountName(account)).toString();
    if (stored.isEmpty()) {
        co_return std::nullopt;
    }
    const auto credentials = StoredCredentials::fromJson(stored.toUtf8());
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
    std::optional<QSettings> &settings = file();
    settings->setValue(accountName(account), QString::fromUtf8(credentials.toJson()));
    settings->sync();
    if (settings->status() != QSettings::NoError) {
        throw storeError(QStringLiteral("save"), QStringLiteral("the login file could not be written."));
    }
}

QCoro::Task<> KeychainCredentialStore::removeAll()
{
    if (m_file) {
        m_file->clear();
        m_file->sync();
    }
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
