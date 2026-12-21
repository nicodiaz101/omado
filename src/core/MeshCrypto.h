#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QString>
#include <QtGlobal>

namespace MeshCrypto {

static constexpr int kGroupKeySize = 32;
static constexpr int kEd25519SeedSize = 32;
static constexpr int kEd25519PubKeySize = 32;
static constexpr int kEd25519SigSize = 64;
static constexpr int kX25519KeySize = 32;
static constexpr int kNonceSize = 32;
static constexpr int kAeadKeySize = 32;
static constexpr int kIvPrefixSize = 4;
static constexpr int kAeadNonceSize = 12;
static constexpr int kAeadTagSize = 16;
static constexpr int kSeqNumSize = 8;
static constexpr int kGroupIdSize = 16;
static constexpr int kMdnsGroupHintSize = 8;
static constexpr int kContractVersion = 1;
static constexpr quint8 kFrameTypeAead = 0x10;

// Contenedor seguro que limpia su memoria con OPENSSL_cleanse al destruirse o reasignarse.
struct SecretBytes {
    QByteArray data;

    SecretBytes() = default;
    explicit SecretBytes(QByteArray raw);
    SecretBytes(const SecretBytes &other);
    SecretBytes(SecretBytes &&other) noexcept;
    SecretBytes &operator=(const SecretBytes &other);
    SecretBytes &operator=(SecretBytes &&other) noexcept;
    ~SecretBytes();

    void cleanse();
    bool isEmpty() const { return data.isEmpty(); }
    int size() const { return data.size(); }
    const unsigned char *uconstData() const { return reinterpret_cast<const unsigned char *>(data.constData()); }
    unsigned char *udata() { return reinterpret_cast<unsigned char *>(data.data()); }
};

struct Ed25519KeyPair {
    SecretBytes privateSeed; // 32 bytes
    QByteArray  publicKey;   // 32 bytes
    bool        ok = false;

    void cleanse() { privateSeed.cleanse(); }
};

struct X25519KeyPair {
    SecretBytes privateKey; // 32 bytes
    QByteArray  publicKey;  // 32 bytes
    bool        ok = false;

    void cleanse() { privateKey.cleanse(); }
};

struct SessionKeys {
    SecretBytes sendKey;      // 32 bytes
    SecretBytes recvKey;      // 32 bytes
    QByteArray  sendIvPrefix; // 4 bytes
    QByteArray  recvIvPrefix; // 4 bytes
    bool        ok = false;

    void cleanse() {
        sendKey.cleanse();
        recvKey.cleanse();
    }
};

struct JoinUriParams {
    int     contractVersion = kContractVersion;
    SecretBytes groupKey; // 32 bytes
    QString ip;           // IPv4 o IPv6 literal opcional
    quint16 port = 0;     // 0 si no está especificado
    QString deviceId;     // UUIDv4 opcional del emisor
    QString deviceName;   // Nombre legible opcional del emisor
};

// Base64URL sin padding (RFC 4648 §5) con validación estricta.
QString toBase64UrlNoPad(const QByteArray &bytes);
bool fromBase64UrlNoPad(const QString &encoded, QByteArray &out, int expectedSize = -1);

// Generación aleatoria CSPRNG (OpenSSL RAND_bytes).
bool generateRandomBytes(int length, QByteArray &out);
SecretBytes generateGroupMasterKey();

// Ed25519 (RFC 8032) sobre OpenSSL EVP.
Ed25519KeyPair generateEd25519KeyPair();
bool deriveEd25519PublicKey(const QByteArray &privateSeed32, QByteArray &outPubKey32);
bool ed25519Sign(const QByteArray &privateSeed32,
                 const QByteArray &message,
                 QByteArray &outSignature64,
                 QString *errorOut = nullptr);
bool ed25519Verify(const QByteArray &publicKey32,
                   const QByteArray &message,
                   const QByteArray &signature64,
                   QString *errorOut = nullptr);

// X25519 (RFC 7748) sobre OpenSSL EVP (rechaza secretos compartidos nulos).
X25519KeyPair generateX25519KeyPair();
bool x25519ComputeSharedSecret(const QByteArray &localPrivKey32,
                               const QByteArray &peerPubKey32,
                               SecretBytes &outShared32,
                               QString *errorOut = nullptr);

// HKDF-SHA256 (RFC 5869) sobre OpenSSL EVP_KDF.
bool hkdfSha256(const QByteArray &ikm,
                const QByteArray &salt,
                const QByteArray &info,
                int outputLen,
                QByteArray &out,
                QString *errorOut = nullptr);

// Derivaciones normativas OmaDo Mesh v1.
QString deriveMeshGroupId(const QByteArray &groupKey32);
QString deriveMdnsGroupHint(const QByteArray &groupKey32);
bool deriveAuthKey(const QByteArray &groupKey32, SecretBytes &outAuthKey32, QString *errorOut = nullptr);

QByteArray computeTranscriptHash(const QByteArray &clientHelloRaw, const QByteArray &serverHelloRaw);
SessionKeys deriveSessionKeys(const QByteArray &dhShared32,
                              const QByteArray &authKey32,
                              const QByteArray &transcriptHash32,
                              bool isInitiator,
                              QString *errorOut = nullptr);

// AES-256-GCM sobre OpenSSL EVP (payload = [uint64_be seq_num][ciphertext][16B tag]).
bool sealAeadFramePayload(const QByteArray &key32,
                          const QByteArray &ivPrefix4,
                          quint64 seqNum,
                          const QByteArray &plaintext,
                          QByteArray &outPayload,
                          QString *errorOut = nullptr);

bool openAeadFramePayload(const QByteArray &key32,
                          const QByteArray &ivPrefix4,
                          quint64 expectedSeqNum,
                          const QByteArray &payload,
                          QByteArray &outPlaintext,
                          QString *errorOut = nullptr);

// URI de emparejamiento QR: omado-mesh://join?v=1&gk=...&ip=...&p=...&did=...&dn=...
QString buildJoinUri(const QByteArray &groupKey32,
                     const QString &ip,
                     quint16 port,
                     const QString &issuerDeviceId,
                     const QString &issuerDeviceName);
bool parseJoinUri(const QString &uri, JoinUriParams &out, QString *errorOut = nullptr);

// Ayudantes de validación y limpieza.
bool isValidUuidV4(const QString &uuid);
bool isSafeDeviceType(const QString &deviceType);
void cleanseByteArray(QByteArray &bytes);
void cleanseString(QString &str);

} // namespace MeshCrypto
