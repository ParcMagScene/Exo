#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

// Stockage des jetons d'appareil (T-07).
//
// - Un jeton est opaque : 256 bits aléatoires, préfixe "exo_", remis une
//   seule fois lors de l'appairage.
// - Seule l'empreinte SHA-256 est écrite dans le fichier JSON. Le jeton en
//   clair n'est jamais archivé ni journalisé.
// - Rôles : lecture, pilotage, administration. La hiérarchie est
//   administration >= pilotage >= lecture.
// - Un jeton peut expirer, être désactivé ou être révoqué.
class TokenStore
{
public:
    static constexpr int kTokenBytes = 32;
    static constexpr int kTokenIdBytes = 8;
    static constexpr int kMaxDeviceNameLength = 80;
    static constexpr int kDefaultListLimit = 50;
    static constexpr int kMaxListLimit = 200;

    struct DeviceToken {
        QString tokenId;
        QString deviceName;
        QString deviceId;
        QString deviceType; // mobile, desktop, panel
        QString role;       // lecture, pilotage, administration
        QDateTime createdAt;
        QDateTime lastUsedAt;
        QDateTime expiresAt;
        bool enabled = true;
        // Empreinte SHA-256 en hexadécimal. Jamais exposée par l'API.
        QString tokenHash;

        bool isExpired(const QDateTime &now) const;
        // Schéma Token de l'API : sans valeur de jeton ni empreinte.
        QJsonObject toJson() const;
        // Format du fichier tokens.json : avec l'empreinte SHA-256.
        QJsonObject toStorageJson() const;
    };

    struct TokenPatch {
        bool hasDeviceName = false;
        QString deviceName;
        bool hasRole = false;
        QString role;
        bool hasExpiresAt = false;
        // Date invalide = pas d'expiration (valeur null dans l'API).
        QDateTime expiresAt;
        bool hasEnabled = false;
        bool enabled = true;

        bool isEmpty() const;
    };

    enum class AuthStatus {
        Allowed,
        Unauthorized,
        Forbidden,
    };

    struct AuthResult {
        AuthStatus status = AuthStatus::Unauthorized;
        DeviceToken token;

        bool allowed() const { return status == AuthStatus::Allowed; }
    };

    struct IssueResult {
        bool ok = false;
        DeviceToken token;
        QString plainToken; // renvoyé une seule fois, jamais écrit sur disque
        QString error;
    };

    struct UpdateResult {
        bool ok = false;
        bool notFound = false;
        DeviceToken token;
        QString error;
    };

    struct ListResult {
        QList<DeviceToken> items;
        int page = 1;
        int limit = kDefaultListLimit;
        int total = 0;
    };

    explicit TokenStore(const QString &filePath = QString());

    void setFilePath(const QString &filePath);
    QString filePath() const;

    // Lit le fichier des jetons. Un fichier absent donne une liste vide.
    bool load(QString *error = nullptr);
    // Écrit le fichier de façon atomique, avec les empreintes seulement.
    bool save(QString *error = nullptr) const;
    bool isLoaded() const;

    const QList<DeviceToken> &tokens() const;
    int size() const;
    const DeviceToken *findById(const QString &tokenId) const;

    // Génère un jeton opaque de 256 bits ("exo_" + base64url, sans "=").
    static QString generateToken();
    // Génère un identifiant de jeton ("tok_" + 16 chiffres hexadécimaux).
    static QString generateTokenId();
    // Empreinte SHA-256 en hexadécimal minuscule.
    static QString hashToken(const QString &plainToken);

    static QStringList roles();
    static bool isValidRole(const QString &role);
    static bool isValidDeviceType(const QString &deviceType);
    // Vrai si role couvre requiredRole (hiérarchie des rôles).
    static bool roleSatisfies(const QString &role, const QString &requiredRole);

    // Vérifie le jeton : inconnu, désactivé ou expiré -> Unauthorized.
    AuthResult verify(const QString &plainToken,
                      const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    // Vérifie le jeton puis le rôle exigé -> Allowed, Unauthorized ou Forbidden.
    AuthResult authorize(const QString &plainToken,
                         const QString &requiredRole,
                         const QDateTime &now = QDateTime::currentDateTimeUtc()) const;

    // Crée un jeton et l'enregistre. Sans expiration fournie, le jeton vaut
    // un an. Le jeton en clair est seulement dans IssueResult::plainToken.
    IssueResult issueToken(const QString &deviceName,
                           const QString &deviceType,
                           const QString &role,
                           const QString &deviceId = QString(),
                           const QDateTime &now = QDateTime::currentDateTimeUtc(),
                           const QDateTime &expiresAt = QDateTime());

    UpdateResult updateToken(const QString &tokenId,
                             const TokenPatch &patch,
                             const QDateTime &now = QDateTime::currentDateTimeUtc());
    // Révocation immédiate : le jeton est retiré du fichier.
    bool revokeToken(const QString &tokenId, QString *error = nullptr);
    bool markUsed(const QString &tokenId,
                  const QDateTime &now = QDateTime::currentDateTimeUtc());

    ListResult listTokens(int page, int limit) const;
    // Réponse de GET /api/v1/tokens (sans valeur de jeton ni empreinte).
    static QJsonObject listToJson(const ListResult &result);

private:
    QString m_filePath;
    QList<DeviceToken> m_tokens;
    bool m_loaded = false;
};
