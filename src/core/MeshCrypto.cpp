#include "MeshCrypto.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <QtEndian>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include <array>
#include <cstring>
#include <memory>

namespace {

using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
using EvpKdfPtr = std::unique_ptr<EVP_KDF, decltype(&EVP_KDF_free)>;
using EvpKdfCtxPtr = std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)>;

constexpr const char *kMeshSalt = "omado-mesh-v1";
constexpr const char *kInfoGroupId = "group-id";
constexpr const char *kInfoMdnsHint = "mdns-hint";
constexpr const char *kInfoAuthKey = "handshake-psk-auth";
constexpr const char *kTranscriptDomain = "OMADO-MESH-V1";
constexpr const char *kInfoC2SKey = "omado-v1-c2s-key";
constexpr const char *kInfoS2CKey = "omado-v1-s2c-key";
constexpr const char *kInfoC2SIv = "omado-v1-c2s-iv";
constexpr const char *kInfoS2CIv = "omado-v1-s2c-iv";
constexpr const char *kInfoPairOfferKey = "omado-v1-pair-offer-key";
constexpr const char *kInfoPairAckKey = "omado-v1-pair-ack-key";
constexpr const char *kAadPairOfferPrefix = "omado-v1-pair-offer";
constexpr const char *kAadPairAckPrefix = "omado-v1-pair-ack";

const QRegularExpression &strictBase64UrlRe() {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]*$"));
    return re;
}

const QRegularExpression &uuidV4Re() {
    static const QRegularExpression re(QStringLiteral(
        "^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re;
}

void appendUint32Be(QByteArray &out, quint32 value) {
    uchar buf[4] = {};
    qToBigEndian(value, buf);
    out.append(reinterpret_cast<const char *>(buf), 4);
}

void appendUint64Be(QByteArray &out, quint64 value) {
    uchar buf[8] = {};
    qToBigEndian(value, buf);
    out.append(reinterpret_cast<const char *>(buf), 8);
}

QByteArray buildNonce(const QByteArray &ivPrefix4, quint64 seqNum) {
    QByteArray nonce;
    nonce.reserve(MeshCrypto::kAeadNonceSize);
    nonce.append(ivPrefix4);
    appendUint64Be(nonce, seqNum);
    return nonce;
}

QByteArray buildAad(quint64 seqNum) {
    QByteArray aad;
    aad.reserve(1 + MeshCrypto::kSeqNumSize);
    aad.append(static_cast<char>(MeshCrypto::kFrameTypeAead));
    appendUint64Be(aad, seqNum);
    return aad;
}

bool hkdfExtractAndExpand(const QByteArray &ikm,
                          const QByteArray &salt,
                          const QByteArray &info,
                          int mode,
                          int outputLen,
                          QByteArray &out,
                          QString *errorOut) {
    if (outputLen <= 0 || outputLen > 255 * 32) {
        if (errorOut) *errorOut = QStringLiteral("Invalid HKDF output length");
        return false;
    }

    EvpKdfPtr kdf(EVP_KDF_fetch(nullptr, "HKDF", nullptr), &EVP_KDF_free);
    if (!kdf) {
        if (errorOut) *errorOut = QStringLiteral("Failed to fetch OpenSSL HKDF");
        return false;
    }
    EvpKdfCtxPtr kctx(EVP_KDF_CTX_new(kdf.get()), &EVP_KDF_CTX_free);
    if (!kctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create HKDF context");
        return false;
    }

    char digestName[] = "SHA256";
    OSSL_PARAM params[6];
    int idx = 0;
    params[idx++] = OSSL_PARAM_construct_int(OSSL_KDF_PARAM_MODE, &mode);
    params[idx++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digestName, 0);
    if (mode != EVP_KDF_HKDF_MODE_EXPAND_ONLY) {
        params[idx++] = OSSL_PARAM_construct_octet_string(
            OSSL_KDF_PARAM_SALT,
            const_cast<char *>(salt.constData()),
            static_cast<size_t>(salt.size()));
    }
    params[idx++] = OSSL_PARAM_construct_octet_string(
        OSSL_KDF_PARAM_KEY,
        const_cast<char *>(ikm.constData()),
        static_cast<size_t>(ikm.size()));
    if (mode != EVP_KDF_HKDF_MODE_EXTRACT_ONLY) {
        params[idx++] = OSSL_PARAM_construct_octet_string(
            OSSL_KDF_PARAM_INFO,
            const_cast<char *>(info.constData()),
            static_cast<size_t>(info.size()));
    }
    params[idx] = OSSL_PARAM_construct_end();

    QByteArray result(outputLen, Qt::Uninitialized);
    if (EVP_KDF_derive(kctx.get(),
                       reinterpret_cast<unsigned char *>(result.data()),
                       static_cast<size_t>(outputLen),
                       params) != 1) {
        MeshCrypto::cleanseByteArray(result);
        if (errorOut) *errorOut = QStringLiteral("HKDF-SHA256 derivation failed");
        return false;
    }
    out = std::move(result);
    return true;
}

} // namespace

namespace MeshCrypto {

SecretBytes::SecretBytes(QByteArray raw) : data(std::move(raw)) {}

SecretBytes::SecretBytes(const SecretBytes &other) : data(other.data) {}

SecretBytes::SecretBytes(SecretBytes &&other) noexcept : data(std::move(other.data)) {
    other.data.clear();
}

SecretBytes &SecretBytes::operator=(const SecretBytes &other) {
    if (this != &other) {
        cleanse();
        data = other.data;
    }
    return *this;
}

SecretBytes &SecretBytes::operator=(SecretBytes &&other) noexcept {
    if (this != &other) {
        cleanse();
        data = std::move(other.data);
        other.data.clear();
    }
    return *this;
}

SecretBytes::~SecretBytes() {
    cleanse();
}

void SecretBytes::cleanse() {
    cleanseByteArray(data);
}

void cleanseByteArray(QByteArray &bytes) {
    if (!bytes.isEmpty()) {
        OPENSSL_cleanse(bytes.data(), static_cast<size_t>(bytes.size()));
        bytes.clear();
    }
}

void cleanseString(QString &str) {
    if (!str.isEmpty()) {
        OPENSSL_cleanse(str.data(), static_cast<size_t>(str.size()) * sizeof(QChar));
        str.clear();
    }
}

QString toBase64UrlNoPad(const QByteArray &bytes) {
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

bool fromBase64UrlNoPad(const QString &encoded, QByteArray &out, int expectedSize) {
    if (encoded.contains(QLatin1Char('=')) || !strictBase64UrlRe().match(encoded).hasMatch()) {
        return false;
    }
    if ((encoded.size() % 4) == 1) {
        return false; // Longitud inválida en Base64 sin padding
    }
    const QByteArray ascii = encoded.toLatin1();
    const auto decoded = QByteArray::fromBase64Encoding(ascii, QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        return false;
    }
    QByteArray result = decoded.decoded;
    if (expectedSize >= 0 && result.size() != expectedSize) {
        cleanseByteArray(result);
        return false;
    }
    // Verificar forma canónica (rechaza bits de padding no nulos al final).
    if (result.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals) != ascii) {
        cleanseByteArray(result);
        return false;
    }
    out = std::move(result);
    return true;
}

bool generateRandomBytes(int length, QByteArray &out) {
    if (length < 0) return false;
    if (length == 0) {
        out.clear();
        return true;
    }
    QByteArray buf(length, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char *>(buf.data()), length) != 1) {
        cleanseByteArray(buf);
        return false;
    }
    out = std::move(buf);
    return true;
}

SecretBytes generateGroupMasterKey() {
    SecretBytes out;
    QByteArray raw;
    if (generateRandomBytes(kGroupKeySize, raw)) {
        out.data = std::move(raw);
    }
    return out;
}

Ed25519KeyPair generateEd25519KeyPair() {
    Ed25519KeyPair kp;
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), &EVP_PKEY_CTX_free);
    if (!ctx) return kp;

    EVP_PKEY *raw = nullptr;
    if (EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &raw) != 1 || !raw) {
        return kp;
    }
    EvpPkeyPtr pkey(raw, &EVP_PKEY_free);

    QByteArray pub(kEd25519PubKeySize, Qt::Uninitialized);
    QByteArray priv(kEd25519SeedSize, Qt::Uninitialized);
    size_t pubLen = static_cast<size_t>(pub.size());
    size_t privLen = static_cast<size_t>(priv.size());

    if (EVP_PKEY_get_raw_public_key(pkey.get(), reinterpret_cast<unsigned char *>(pub.data()), &pubLen) != 1
        || pubLen != kEd25519PubKeySize
        || EVP_PKEY_get_raw_private_key(pkey.get(), reinterpret_cast<unsigned char *>(priv.data()), &privLen) != 1
        || privLen != kEd25519SeedSize) {
        cleanseByteArray(priv);
        return kp;
    }

    kp.publicKey = std::move(pub);
    kp.privateSeed = SecretBytes(std::move(priv));
    kp.ok = true;
    return kp;
}

bool deriveEd25519PublicKey(const QByteArray &privateSeed32, QByteArray &outPubKey32) {
    if (privateSeed32.size() != kEd25519SeedSize) return false;
    EvpPkeyPtr pkey(EVP_PKEY_new_raw_private_key(
                        EVP_PKEY_ED25519, nullptr,
                        reinterpret_cast<const unsigned char *>(privateSeed32.constData()),
                        static_cast<size_t>(privateSeed32.size())),
                    &EVP_PKEY_free);
    if (!pkey) return false;

    QByteArray pub(kEd25519PubKeySize, Qt::Uninitialized);
    size_t pubLen = static_cast<size_t>(pub.size());
    if (EVP_PKEY_get_raw_public_key(pkey.get(), reinterpret_cast<unsigned char *>(pub.data()), &pubLen) != 1
        || pubLen != kEd25519PubKeySize) {
        return false;
    }
    outPubKey32 = std::move(pub);
    return true;
}

bool ed25519Sign(const QByteArray &privateSeed32,
                 const QByteArray &message,
                 QByteArray &outSignature64,
                 QString *errorOut) {
    if (privateSeed32.size() != kEd25519SeedSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid Ed25519 private seed length");
        return false;
    }

    EvpPkeyPtr pkey(EVP_PKEY_new_raw_private_key(
                        EVP_PKEY_ED25519, nullptr,
                        reinterpret_cast<const unsigned char *>(privateSeed32.constData()),
                        static_cast<size_t>(privateSeed32.size())),
                    &EVP_PKEY_free);
    if (!pkey) {
        if (errorOut) *errorOut = QStringLiteral("Failed to load Ed25519 private seed");
        return false;
    }

    EvpMdCtxPtr mdCtx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!mdCtx || EVP_DigestSignInit(mdCtx.get(), nullptr, nullptr, nullptr, pkey.get()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("EVP_DigestSignInit failed");
        return false;
    }

    QByteArray sig(kEd25519SigSize, Qt::Uninitialized);
    size_t sigLen = static_cast<size_t>(sig.size());
    if (EVP_DigestSign(mdCtx.get(),
                       reinterpret_cast<unsigned char *>(sig.data()),
                       &sigLen,
                       reinterpret_cast<const unsigned char *>(message.constData()),
                       static_cast<size_t>(message.size())) != 1
        || sigLen != kEd25519SigSize) {
        if (errorOut) *errorOut = QStringLiteral("EVP_DigestSign failed");
        return false;
    }

    outSignature64 = std::move(sig);
    return true;
}

bool ed25519Verify(const QByteArray &publicKey32,
                   const QByteArray &message,
                   const QByteArray &signature64,
                   QString *errorOut) {
    if (publicKey32.size() != kEd25519PubKeySize || signature64.size() != kEd25519SigSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid Ed25519 key or signature length");
        return false;
    }

    EvpPkeyPtr pkey(EVP_PKEY_new_raw_public_key(
                        EVP_PKEY_ED25519, nullptr,
                        reinterpret_cast<const unsigned char *>(publicKey32.constData()),
                        static_cast<size_t>(publicKey32.size())),
                    &EVP_PKEY_free);
    if (!pkey) {
        if (errorOut) *errorOut = QStringLiteral("Failed to load Ed25519 public key");
        return false;
    }

    EvpMdCtxPtr mdCtx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!mdCtx || EVP_DigestVerifyInit(mdCtx.get(), nullptr, nullptr, nullptr, pkey.get()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("EVP_DigestVerifyInit failed");
        return false;
    }

    const int rc = EVP_DigestVerify(
        mdCtx.get(),
        reinterpret_cast<const unsigned char *>(signature64.constData()),
        static_cast<size_t>(signature64.size()),
        reinterpret_cast<const unsigned char *>(message.constData()),
        static_cast<size_t>(message.size()));
    if (rc != 1) {
        if (errorOut) *errorOut = QStringLiteral("Ed25519 signature verification failed");
        return false;
    }
    return true;
}

X25519KeyPair generateX25519KeyPair() {
    X25519KeyPair kp;
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), &EVP_PKEY_CTX_free);
    if (!ctx) return kp;

    EVP_PKEY *raw = nullptr;
    if (EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &raw) != 1 || !raw) {
        return kp;
    }
    EvpPkeyPtr pkey(raw, &EVP_PKEY_free);

    QByteArray pub(kX25519KeySize, Qt::Uninitialized);
    QByteArray priv(kX25519KeySize, Qt::Uninitialized);
    size_t pubLen = static_cast<size_t>(pub.size());
    size_t privLen = static_cast<size_t>(priv.size());

    if (EVP_PKEY_get_raw_public_key(pkey.get(), reinterpret_cast<unsigned char *>(pub.data()), &pubLen) != 1
        || pubLen != kX25519KeySize
        || EVP_PKEY_get_raw_private_key(pkey.get(), reinterpret_cast<unsigned char *>(priv.data()), &privLen) != 1
        || privLen != kX25519KeySize) {
        cleanseByteArray(priv);
        return kp;
    }

    kp.publicKey = std::move(pub);
    kp.privateKey = SecretBytes(std::move(priv));
    kp.ok = true;
    return kp;
}

bool x25519ComputeSharedSecret(const QByteArray &localPrivKey32,
                               const QByteArray &peerPubKey32,
                               SecretBytes &outShared32,
                               QString *errorOut) {
    if (localPrivKey32.size() != kX25519KeySize || peerPubKey32.size() != kX25519KeySize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid X25519 key length");
        return false;
    }

    EvpPkeyPtr localKey(EVP_PKEY_new_raw_private_key(
                            EVP_PKEY_X25519, nullptr,
                            reinterpret_cast<const unsigned char *>(localPrivKey32.constData()),
                            static_cast<size_t>(localPrivKey32.size())),
                        &EVP_PKEY_free);
    EvpPkeyPtr peerKey(EVP_PKEY_new_raw_public_key(
                           EVP_PKEY_X25519, nullptr,
                           reinterpret_cast<const unsigned char *>(peerPubKey32.constData()),
                           static_cast<size_t>(peerPubKey32.size())),
                       &EVP_PKEY_free);
    if (!localKey || !peerKey) {
        if (errorOut) *errorOut = QStringLiteral("Failed to construct X25519 keys");
        return false;
    }

    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new(localKey.get(), nullptr), &EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), peerKey.get()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("X25519 derive init failed");
        return false;
    }

    QByteArray secret(kX25519KeySize, Qt::Uninitialized);
    size_t secretLen = static_cast<size_t>(secret.size());
    if (EVP_PKEY_derive(ctx.get(), reinterpret_cast<unsigned char *>(secret.data()), &secretLen) != 1
        || secretLen != kX25519KeySize) {
        cleanseByteArray(secret);
        if (errorOut) *errorOut = QStringLiteral("X25519 derive failed");
        return false;
    }

    // Rechazar secreto nulo de tiempo constante (puntos de orden bajo RFC 7748).
    std::array<unsigned char, kX25519KeySize> zeros{};
    if (CRYPTO_memcmp(secret.constData(), zeros.data(), kX25519KeySize) == 0) {
        cleanseByteArray(secret);
        if (errorOut) *errorOut = QStringLiteral("ERR_X25519_LOW_ORDER_POINT");
        return false;
    }

    outShared32 = SecretBytes(std::move(secret));
    return true;
}

bool hkdfSha256(const QByteArray &ikm,
                const QByteArray &salt,
                const QByteArray &info,
                int outputLen,
                QByteArray &out,
                QString *errorOut) {
    return hkdfExtractAndExpand(ikm, salt, info, EVP_KDF_HKDF_MODE_EXTRACT_AND_EXPAND, outputLen, out, errorOut);
}

QString deriveMeshGroupId(const QByteArray &groupKey32) {
    if (groupKey32.size() != kGroupKeySize) return QString();
    QByteArray derived;
    if (!hkdfSha256(groupKey32, QByteArray(kMeshSalt), QByteArray(kInfoGroupId), kGroupIdSize, derived)) {
        return QString();
    }
    return QString::fromLatin1(derived.toHex());
}

QString deriveMdnsGroupHint(const QByteArray &groupKey32) {
    if (groupKey32.size() != kGroupKeySize) return QString();
    QByteArray derived;
    if (!hkdfSha256(groupKey32, QByteArray(kMeshSalt), QByteArray(kInfoMdnsHint), kMdnsGroupHintSize, derived)) {
        return QString();
    }
    return QString::fromLatin1(derived.toHex());
}

bool deriveAuthKey(const QByteArray &groupKey32, SecretBytes &outAuthKey32, QString *errorOut) {
    if (groupKey32.size() != kGroupKeySize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid group key length");
        return false;
    }
    QByteArray derived;
    if (!hkdfSha256(groupKey32, QByteArray(kMeshSalt), QByteArray(kInfoAuthKey), kAeadKeySize, derived, errorOut)) {
        return false;
    }
    outAuthKey32 = SecretBytes(std::move(derived));
    return true;
}

QByteArray computeTranscriptHash(const QByteArray &clientHelloRaw, const QByteArray &serverHelloRaw) {
    QByteArray transcript;
    transcript.reserve(static_cast<int>(std::strlen(kTranscriptDomain)) + 8 + clientHelloRaw.size() + serverHelloRaw.size());
    transcript.append(kTranscriptDomain);
    appendUint32Be(transcript, static_cast<quint32>(clientHelloRaw.size()));
    transcript.append(clientHelloRaw);
    appendUint32Be(transcript, static_cast<quint32>(serverHelloRaw.size()));
    transcript.append(serverHelloRaw);

    QByteArray digest(32, Qt::Uninitialized);
    unsigned int outLen = 0;
    if (EVP_Digest(transcript.constData(),
                   static_cast<size_t>(transcript.size()),
                   reinterpret_cast<unsigned char *>(digest.data()),
                   &outLen,
                   EVP_sha256(),
                   nullptr) != 1
        || outLen != 32) {
        return QByteArray();
    }
    return digest;
}

SessionKeys deriveSessionKeys(const QByteArray &dhShared32,
                              const QByteArray &authKey32,
                              const QByteArray &transcriptHash32,
                              bool isInitiator,
                              QString *errorOut) {
    SessionKeys keys;
    if (dhShared32.size() != kX25519KeySize || authKey32.size() != kAeadKeySize || transcriptHash32.size() != 32) {
        if (errorOut) *errorOut = QStringLiteral("Invalid session key derivation inputs");
        return keys;
    }

    SecretBytes ikm;
    ikm.data.reserve(kX25519KeySize + kAeadKeySize);
    ikm.data.append(dhShared32);
    ikm.data.append(authKey32);

    SecretBytes prk;
    if (!hkdfExtractAndExpand(ikm.data, transcriptHash32, QByteArray(), EVP_KDF_HKDF_MODE_EXTRACT_ONLY, 32, prk.data, errorOut)) {
        return keys;
    }

    QByteArray kC2S, kS2C, ivC2S, ivS2C;
    const bool ok = hkdfExtractAndExpand(prk.data, QByteArray(), QByteArray(kInfoC2SKey), EVP_KDF_HKDF_MODE_EXPAND_ONLY, kAeadKeySize, kC2S, errorOut)
                 && hkdfExtractAndExpand(prk.data, QByteArray(), QByteArray(kInfoS2CKey), EVP_KDF_HKDF_MODE_EXPAND_ONLY, kAeadKeySize, kS2C, errorOut)
                 && hkdfExtractAndExpand(prk.data, QByteArray(), QByteArray(kInfoC2SIv), EVP_KDF_HKDF_MODE_EXPAND_ONLY, kIvPrefixSize, ivC2S, errorOut)
                 && hkdfExtractAndExpand(prk.data, QByteArray(), QByteArray(kInfoS2CIv), EVP_KDF_HKDF_MODE_EXPAND_ONLY, kIvPrefixSize, ivS2C, errorOut);
    if (!ok) {
        cleanseByteArray(kC2S);
        cleanseByteArray(kS2C);
        return keys;
    }

    if (isInitiator) {
        keys.sendKey = SecretBytes(std::move(kC2S));
        keys.recvKey = SecretBytes(std::move(kS2C));
        keys.sendIvPrefix = std::move(ivC2S);
        keys.recvIvPrefix = std::move(ivS2C);
    } else {
        keys.sendKey = SecretBytes(std::move(kS2C));
        keys.recvKey = SecretBytes(std::move(kC2S));
        keys.sendIvPrefix = std::move(ivS2C);
        keys.recvIvPrefix = std::move(ivC2S);
    }
    keys.ok = true;
    return keys;
}

bool sealAeadFramePayload(const QByteArray &key32,
                          const QByteArray &ivPrefix4,
                          quint64 seqNum,
                          const QByteArray &plaintext,
                          QByteArray &outPayload,
                          QString *errorOut) {
    if (key32.size() != kAeadKeySize || ivPrefix4.size() != kIvPrefixSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid AES-256-GCM key or IV prefix size");
        return false;
    }

    const QByteArray nonce = buildNonce(ivPrefix4, seqNum);
    const QByteArray aad = buildAad(seqNum);

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create cipher context");
        return false;
    }

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kAeadNonceSize, nullptr) != 1
        || EVP_EncryptInit_ex(ctx.get(),
                              nullptr,
                              nullptr,
                              reinterpret_cast<const unsigned char *>(key32.constData()),
                              reinterpret_cast<const unsigned char *>(nonce.constData())) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt init failed");
        return false;
    }

    int len = 0;
    if (EVP_EncryptUpdate(ctx.get(),
                          nullptr,
                          &len,
                          reinterpret_cast<const unsigned char *>(aad.constData()),
                          aad.size()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM AAD update failed");
        return false;
    }

    QByteArray ciphertext(plaintext.size(), Qt::Uninitialized);
    int totalLen = 0;
    if (!plaintext.isEmpty()) {
        if (EVP_EncryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(ciphertext.data()),
                              &len,
                              reinterpret_cast<const unsigned char *>(plaintext.constData()),
                              plaintext.size()) != 1) {
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt update failed");
            return false;
        }
        totalLen += len;
    }

    int finalLen = 0;
    if (EVP_EncryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(ciphertext.data()) + totalLen,
                            &finalLen) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt final failed");
        return false;
    }
    totalLen += finalLen;
    ciphertext.resize(totalLen);

    QByteArray tag(kAeadTagSize, Qt::Uninitialized);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kAeadTagSize, tag.data()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM get tag failed");
        return false;
    }

    QByteArray payload;
    payload.reserve(kSeqNumSize + ciphertext.size() + kAeadTagSize);
    appendUint64Be(payload, seqNum);
    payload.append(ciphertext);
    payload.append(tag);
    outPayload = std::move(payload);
    return true;
}

bool openAeadFramePayload(const QByteArray &key32,
                          const QByteArray &ivPrefix4,
                          quint64 expectedSeqNum,
                          const QByteArray &payload,
                          QByteArray &outPlaintext,
                          QString *errorOut) {
    if (key32.size() != kAeadKeySize || ivPrefix4.size() != kIvPrefixSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid AES-256-GCM key or IV prefix size");
        return false;
    }
    if (payload.size() < kSeqNumSize + kAeadTagSize) {
        if (errorOut) *errorOut = QStringLiteral("ERR_AEAD_TRUNCATED");
        return false;
    }

    const quint64 seqNum = qFromBigEndian<quint64>(reinterpret_cast<const uchar *>(payload.constData()));
    if (seqNum != expectedSeqNum) {
        if (errorOut) *errorOut = QStringLiteral("ERR_AEAD_SEQ_MISMATCH");
        return false;
    }

    const int cipherLen = payload.size() - kSeqNumSize - kAeadTagSize;
    const unsigned char *cipherPtr = reinterpret_cast<const unsigned char *>(payload.constData()) + kSeqNumSize;
    const unsigned char *tagPtr = cipherPtr + cipherLen;

    const QByteArray nonce = buildNonce(ivPrefix4, seqNum);
    const QByteArray aad = buildAad(seqNum);

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create cipher context");
        return false;
    }

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, kAeadNonceSize, nullptr) != 1
        || EVP_DecryptInit_ex(ctx.get(),
                              nullptr,
                              nullptr,
                              reinterpret_cast<const unsigned char *>(key32.constData()),
                              reinterpret_cast<const unsigned char *>(nonce.constData())) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM decrypt init failed");
        return false;
    }

    int len = 0;
    if (EVP_DecryptUpdate(ctx.get(),
                          nullptr,
                          &len,
                          reinterpret_cast<const unsigned char *>(aad.constData()),
                          aad.size()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM AAD verify failed");
        return false;
    }

    QByteArray plaintext(cipherLen, Qt::Uninitialized);
    int totalLen = 0;
    if (cipherLen > 0) {
        if (EVP_DecryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(plaintext.data()),
                              &len,
                              cipherPtr,
                              cipherLen) != 1) {
            cleanseByteArray(plaintext);
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM decrypt update failed");
            return false;
        }
        totalLen += len;
    }

    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kAeadTagSize, const_cast<unsigned char *>(tagPtr)) != 1) {
        cleanseByteArray(plaintext);
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM set tag failed");
        return false;
    }

    int finalLen = 0;
    if (EVP_DecryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(plaintext.data()) + totalLen,
                            &finalLen) != 1) {
        cleanseByteArray(plaintext);
        if (errorOut) *errorOut = QStringLiteral("ERR_AEAD_AUTH_FAILED");
        return false;
    }
    totalLen += finalLen;
    plaintext.resize(totalLen);
    outPlaintext = std::move(plaintext);
    return true;
}

QString buildJoinUri(const QByteArray &groupKey32,
                     const QString &ip,
                     quint16 port,
                     const QString &issuerDeviceId,
                     const QString &issuerDeviceName) {
    if (groupKey32.size() != kGroupKeySize) {
        return QString();
    }

    QUrl url;
    url.setScheme(QStringLiteral("omado-mesh"));
    url.setHost(QStringLiteral("join"));

    QUrlQuery query;
    query.addQueryItem(QStringLiteral("v"), QString::number(kContractVersion));
    query.addQueryItem(QStringLiteral("gk"), toBase64UrlNoPad(groupKey32));
    if (!ip.trimmed().isEmpty()) {
        query.addQueryItem(QStringLiteral("ip"), QString::fromLatin1(QUrl::toPercentEncoding(ip.trimmed())));
    }
    if (port > 0) {
        query.addQueryItem(QStringLiteral("p"), QString::number(port));
    }
    if (!issuerDeviceId.trimmed().isEmpty()) {
        query.addQueryItem(QStringLiteral("did"), issuerDeviceId.trimmed().toLower());
    }
    if (!issuerDeviceName.trimmed().isEmpty()) {
        query.addQueryItem(QStringLiteral("dn"), QString::fromLatin1(QUrl::toPercentEncoding(issuerDeviceName.trimmed())));
    }
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

bool parseJoinUri(const QString &uri, JoinUriParams &out, QString *errorOut) {
    out = JoinUriParams();
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048) {
        if (errorOut) *errorOut = QStringLiteral("Empty or oversized join URI");
        return false;
    }

    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QLatin1String("omado-mesh") || url.host() != QLatin1String("join")) {
        if (errorOut) *errorOut = QStringLiteral("Invalid join URI scheme or host");
        return false;
    }

    const QUrlQuery query(url);
    bool vOk = false;
    const int version = query.queryItemValue(QStringLiteral("v")).toInt(&vOk);
    if (!vOk || version != kContractVersion) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported mesh contract version");
        return false;
    }

    const QString gkEncoded = query.queryItemValue(QStringLiteral("gk"), QUrl::FullyDecoded);
    QByteArray gkRaw;
    if (!fromBase64UrlNoPad(gkEncoded, gkRaw, kGroupKeySize)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid mesh group key");
        return false;
    }

    QString ipStr;
    if (query.hasQueryItem(QStringLiteral("ip"))) {
        ipStr = query.queryItemValue(QStringLiteral("ip"), QUrl::FullyDecoded).trimmed();
        if (!ipStr.isEmpty()) {
            QHostAddress addr;
            if (!addr.setAddress(ipStr)) {
                cleanseByteArray(gkRaw);
                if (errorOut) *errorOut = QStringLiteral("Invalid IP address in join URI");
                return false;
            }
            ipStr = addr.toString();
        }
    }

    quint16 portVal = 0;
    if (query.hasQueryItem(QStringLiteral("p"))) {
        bool pOk = false;
        const int parsedPort = query.queryItemValue(QStringLiteral("p")).toInt(&pOk);
        if (!pOk || parsedPort < 1 || parsedPort > 65535) {
            cleanseByteArray(gkRaw);
            if (errorOut) *errorOut = QStringLiteral("Invalid TCP port in join URI");
            return false;
        }
        portVal = static_cast<quint16>(parsedPort);
    }

    QString didStr;
    if (query.hasQueryItem(QStringLiteral("did"))) {
        didStr = query.queryItemValue(QStringLiteral("did"), QUrl::FullyDecoded).trimmed().toLower();
        if (!didStr.isEmpty() && !isValidUuidV4(didStr)) {
            cleanseByteArray(gkRaw);
            if (errorOut) *errorOut = QStringLiteral("Invalid issuer device_id in join URI");
            return false;
        }
    }

    QString dnStr;
    if (query.hasQueryItem(QStringLiteral("dn"))) {
        dnStr = query.queryItemValue(QStringLiteral("dn"), QUrl::FullyDecoded).trimmed().left(128);
    }

    out.contractVersion = version;
    out.groupKey = SecretBytes(std::move(gkRaw));
    out.ip = ipStr;
    out.port = portVal;
    out.deviceId = didStr;
    out.deviceName = dnStr;
    return true;
}

namespace {

bool aes256GcmSealRaw(const QByteArray &key32,
                      const QByteArray &iv12,
                      const QByteArray &aad,
                      const QByteArray &plaintext,
                      QByteArray &outCiphertextAndTag,
                      QString *errorOut) {
    if (key32.size() != MeshCrypto::kAeadKeySize || iv12.size() != MeshCrypto::kAeadNonceSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid AES-256-GCM key or IV size");
        return false;
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create cipher context");
        return false;
    }

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, MeshCrypto::kAeadNonceSize, nullptr) != 1
        || EVP_EncryptInit_ex(ctx.get(),
                              nullptr,
                              nullptr,
                              reinterpret_cast<const unsigned char *>(key32.constData()),
                              reinterpret_cast<const unsigned char *>(iv12.constData())) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt init failed");
        return false;
    }

    int len = 0;
    if (!aad.isEmpty()) {
        if (EVP_EncryptUpdate(ctx.get(),
                              nullptr,
                              &len,
                              reinterpret_cast<const unsigned char *>(aad.constData()),
                              aad.size()) != 1) {
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM AAD update failed");
            return false;
        }
    }

    QByteArray ciphertext(plaintext.size(), Qt::Uninitialized);
    int totalLen = 0;
    if (!plaintext.isEmpty()) {
        if (EVP_EncryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(ciphertext.data()),
                              &len,
                              reinterpret_cast<const unsigned char *>(plaintext.constData()),
                              plaintext.size()) != 1) {
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt update failed");
            return false;
        }
        totalLen += len;
    }

    int finalLen = 0;
    if (EVP_EncryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(ciphertext.data()) + totalLen,
                            &finalLen) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM encrypt final failed");
        return false;
    }
    totalLen += finalLen;
    ciphertext.resize(totalLen);

    QByteArray tag(MeshCrypto::kAeadTagSize, Qt::Uninitialized);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, MeshCrypto::kAeadTagSize, tag.data()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM get tag failed");
        return false;
    }

    outCiphertextAndTag.clear();
    outCiphertextAndTag.reserve(ciphertext.size() + tag.size());
    outCiphertextAndTag.append(ciphertext);
    outCiphertextAndTag.append(tag);
    return true;
}

bool aes256GcmOpenRaw(const QByteArray &key32,
                      const QByteArray &iv12,
                      const QByteArray &aad,
                      const QByteArray &ciphertextAndTag,
                      QByteArray &outPlaintext,
                      QString *errorOut) {
    if (key32.size() != MeshCrypto::kAeadKeySize || iv12.size() != MeshCrypto::kAeadNonceSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid AES-256-GCM key or IV size");
        return false;
    }
    if (ciphertextAndTag.size() < MeshCrypto::kAeadTagSize) {
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_TRUNCATED");
        return false;
    }

    const int cipherLen = ciphertextAndTag.size() - MeshCrypto::kAeadTagSize;
    const unsigned char *cipherPtr = reinterpret_cast<const unsigned char *>(ciphertextAndTag.constData());
    const unsigned char *tagPtr = cipherPtr + cipherLen;

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create cipher context");
        return false;
    }

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, MeshCrypto::kAeadNonceSize, nullptr) != 1
        || EVP_DecryptInit_ex(ctx.get(),
                              nullptr,
                              nullptr,
                              reinterpret_cast<const unsigned char *>(key32.constData()),
                              reinterpret_cast<const unsigned char *>(iv12.constData())) != 1) {
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM decrypt init failed");
        return false;
    }

    int len = 0;
    if (!aad.isEmpty()) {
        if (EVP_DecryptUpdate(ctx.get(),
                              nullptr,
                              &len,
                              reinterpret_cast<const unsigned char *>(aad.constData()),
                              aad.size()) != 1) {
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM AAD verify failed");
            return false;
        }
    }

    QByteArray plaintext(cipherLen, Qt::Uninitialized);
    int totalLen = 0;
    if (cipherLen > 0) {
        if (EVP_DecryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(plaintext.data()),
                              &len,
                              cipherPtr,
                              cipherLen) != 1) {
            MeshCrypto::cleanseByteArray(plaintext);
            if (errorOut) *errorOut = QStringLiteral("AES-256-GCM decrypt update failed");
            return false;
        }
        totalLen += len;
    }

    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, MeshCrypto::kAeadTagSize,
                            const_cast<unsigned char *>(tagPtr)) != 1) {
        MeshCrypto::cleanseByteArray(plaintext);
        if (errorOut) *errorOut = QStringLiteral("AES-256-GCM set tag failed");
        return false;
    }

    int finalLen = 0;
    if (EVP_DecryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(plaintext.data()) + totalLen,
                            &finalLen) != 1) {
        MeshCrypto::cleanseByteArray(plaintext);
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_AUTH_FAILED");
        return false;
    }
    totalLen += finalLen;
    plaintext.resize(totalLen);
    outPlaintext = std::move(plaintext);
    return true;
}

QByteArray buildPairAad(const char *prefix,
                        const QByteArray &joinerEphPub32,
                        const QByteArray &inviterEphPub32) {
    QByteArray aad(prefix);
    aad.reserve(aad.size() + joinerEphPub32.size() + inviterEphPub32.size());
    aad.append(joinerEphPub32);
    aad.append(inviterEphPub32);
    return aad;
}

} // namespace

QString buildPairUri(const QByteArray &ephemeralPubKey32,
                     const QByteArray &pairToken16,
                     const QString &ip,
                     quint16 port,
                     const QString &deviceId,
                     const QString &deviceName) {
    if (ephemeralPubKey32.size() != kX25519KeySize
        || pairToken16.size() != kPairTokenSize
        || ip.trimmed().isEmpty()
        || port == 0) {
        return QString();
    }

    QHostAddress addr;
    if (!addr.setAddress(ip.trimmed())) {
        return QString();
    }

    QUrl url;
    url.setScheme(QStringLiteral("omado-mesh"));
    url.setHost(QStringLiteral("pair"));

    QUrlQuery query;
    query.addQueryItem(QStringLiteral("v"), QString::number(kContractVersion));
    query.addQueryItem(QStringLiteral("pk"), toBase64UrlNoPad(ephemeralPubKey32));
    query.addQueryItem(QStringLiteral("tk"), toBase64UrlNoPad(pairToken16));
    query.addQueryItem(QStringLiteral("ip"), QString::fromLatin1(QUrl::toPercentEncoding(addr.toString())));
    query.addQueryItem(QStringLiteral("p"), QString::number(port));
    if (!deviceId.trimmed().isEmpty()) {
        query.addQueryItem(QStringLiteral("did"), deviceId.trimmed().toLower());
    }
    if (!deviceName.trimmed().isEmpty()) {
        query.addQueryItem(QStringLiteral("dn"), QString::fromLatin1(QUrl::toPercentEncoding(deviceName.trimmed().left(128))));
    }
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

bool parsePairUri(const QString &uri, PairUriParams &out, QString *errorOut) {
    out = PairUriParams();
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048) {
        if (errorOut) *errorOut = QStringLiteral("Empty or oversized pair URI");
        return false;
    }

    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QLatin1String("omado-mesh") || url.host() != QLatin1String("pair")) {
        if (errorOut) *errorOut = QStringLiteral("Invalid pair URI scheme or host");
        return false;
    }

    const QUrlQuery query(url);
    bool vOk = false;
    const int version = query.queryItemValue(QStringLiteral("v")).toInt(&vOk);
    if (!vOk || version != kContractVersion) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported mesh contract version");
        return false;
    }

    QByteArray pkRaw;
    if (!fromBase64UrlNoPad(query.queryItemValue(QStringLiteral("pk"), QUrl::FullyDecoded), pkRaw, kX25519KeySize)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid ephemeral public key in pair URI");
        return false;
    }

    QByteArray tkRaw;
    if (!fromBase64UrlNoPad(query.queryItemValue(QStringLiteral("tk"), QUrl::FullyDecoded), tkRaw, kPairTokenSize)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid pairing token in pair URI");
        return false;
    }

    const QString ipRaw = query.queryItemValue(QStringLiteral("ip"), QUrl::FullyDecoded).trimmed();
    QHostAddress addr;
    if (ipRaw.isEmpty() || !addr.setAddress(ipRaw)) {
        cleanseByteArray(tkRaw);
        if (errorOut) *errorOut = QStringLiteral("Invalid or missing IP address in pair URI");
        return false;
    }

    bool pOk = false;
    const int parsedPort = query.queryItemValue(QStringLiteral("p")).toInt(&pOk);
    if (!pOk || parsedPort < 1 || parsedPort > 65535) {
        cleanseByteArray(tkRaw);
        if (errorOut) *errorOut = QStringLiteral("Invalid or missing TCP port in pair URI");
        return false;
    }

    QString didStr;
    if (query.hasQueryItem(QStringLiteral("did"))) {
        didStr = query.queryItemValue(QStringLiteral("did"), QUrl::FullyDecoded).trimmed().toLower();
        if (!didStr.isEmpty() && !isValidUuidV4(didStr)) {
            cleanseByteArray(tkRaw);
            if (errorOut) *errorOut = QStringLiteral("Invalid device_id in pair URI");
            return false;
        }
    }

    QString dnStr;
    if (query.hasQueryItem(QStringLiteral("dn"))) {
        dnStr = query.queryItemValue(QStringLiteral("dn"), QUrl::FullyDecoded).trimmed().left(128);
    }

    out.contractVersion = version;
    out.ephemeralPubKey = std::move(pkRaw);
    out.pairToken = SecretBytes(std::move(tkRaw));
    out.ip = addr.toString();
    out.port = static_cast<quint16>(parsedPort);
    out.deviceId = didStr;
    out.deviceName = dnStr;
    return true;
}

bool derivePairKeys(const QByteArray &dhShared32,
                    const QByteArray &pairToken16,
                    SecretBytes &outOfferKey32,
                    SecretBytes &outAckKey32,
                    QString *errorOut) {
    outOfferKey32.cleanse();
    outAckKey32.cleanse();
    if (dhShared32.size() != kX25519KeySize || pairToken16.size() != kPairTokenSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid DH shared secret or pair token size");
        return false;
    }

    QByteArray offerRaw;
    QByteArray ackRaw;
    if (!hkdfSha256(dhShared32, pairToken16, QByteArray(kInfoPairOfferKey), kAeadKeySize, offerRaw, errorOut)
        || !hkdfSha256(dhShared32, pairToken16, QByteArray(kInfoPairAckKey), kAeadKeySize, ackRaw, errorOut)) {
        cleanseByteArray(offerRaw);
        cleanseByteArray(ackRaw);
        return false;
    }

    outOfferKey32 = SecretBytes(std::move(offerRaw));
    outAckKey32 = SecretBytes(std::move(ackRaw));
    return true;
}

bool sealPairOffer(const QByteArray &joinerEphPub32,
                   const QByteArray &pairToken16,
                   const JoinUriParams &invite,
                   QByteArray &outInviterEphPub32,
                   SecretBytes &outAckKey32,
                   QByteArray &outPayload,
                   QString *errorOut) {
    outInviterEphPub32.clear();
    outAckKey32.cleanse();
    outPayload.clear();

    if (joinerEphPub32.size() != kX25519KeySize
        || pairToken16.size() != kPairTokenSize
        || invite.groupKey.size() != kGroupKeySize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid arguments to sealPairOffer");
        return false;
    }

    X25519KeyPair inviterEph = generateX25519KeyPair();
    if (!inviterEph.ok) {
        if (errorOut) *errorOut = QStringLiteral("Failed to generate ephemeral X25519 keypair");
        return false;
    }

    SecretBytes shared;
    if (!x25519ComputeSharedSecret(inviterEph.privateKey.data, joinerEphPub32, shared, errorOut)) {
        inviterEph.cleanse();
        return false;
    }
    inviterEph.cleanse();

    SecretBytes offerKey;
    SecretBytes ackKey;
    if (!derivePairKeys(shared.data, pairToken16, offerKey, ackKey, errorOut)) {
        shared.cleanse();
        return false;
    }
    shared.cleanse();

    QJsonObject obj;
    obj.insert(QStringLiteral("v"), kContractVersion);
    obj.insert(QStringLiteral("gk"), toBase64UrlNoPad(invite.groupKey.data));
    if (!invite.ip.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("ip"), invite.ip.trimmed());
    }
    if (invite.port > 0) {
        obj.insert(QStringLiteral("p"), static_cast<int>(invite.port));
    }
    if (!invite.deviceId.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("did"), invite.deviceId.trimmed().toLower());
    }
    if (!invite.deviceName.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("dn"), invite.deviceName.trimmed().left(128));
    }

    QByteArray plaintext = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QByteArray iv;
    if (!generateRandomBytes(kAeadNonceSize, iv)) {
        cleanseByteArray(plaintext);
        offerKey.cleanse();
        ackKey.cleanse();
        if (errorOut) *errorOut = QStringLiteral("Failed to generate IV for pair offer");
        return false;
    }

    const QByteArray aad = buildPairAad(kAadPairOfferPrefix, joinerEphPub32, inviterEph.publicKey);
    QByteArray ctAndTag;
    const bool ok = aes256GcmSealRaw(offerKey.data, iv, aad, plaintext, ctAndTag, errorOut);
    cleanseByteArray(plaintext);
    offerKey.cleanse();
    if (!ok) {
        ackKey.cleanse();
        return false;
    }

    outInviterEphPub32 = inviterEph.publicKey;
    outAckKey32 = std::move(ackKey);
    outPayload.reserve(kX25519KeySize + kAeadNonceSize + ctAndTag.size());
    outPayload.append(inviterEph.publicKey);
    outPayload.append(iv);
    outPayload.append(ctAndTag);
    return true;
}

bool openPairOffer(const QByteArray &joinerEphPriv32,
                   const QByteArray &joinerEphPub32,
                   const QByteArray &pairToken16,
                   const QByteArray &payload,
                   JoinUriParams &outInvite,
                   QByteArray &outInviterEphPub32,
                   SecretBytes &outAckKey32,
                   QString *errorOut) {
    outInvite = JoinUriParams();
    outInviterEphPub32.clear();
    outAckKey32.cleanse();

    if (joinerEphPriv32.size() != kX25519KeySize
        || joinerEphPub32.size() != kX25519KeySize
        || pairToken16.size() != kPairTokenSize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid local pairing keys");
        return false;
    }
    if (payload.size() < kX25519KeySize + kAeadNonceSize + kAeadTagSize) {
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_OFFER_TRUNCATED");
        return false;
    }

    const QByteArray inviterEphPub = payload.left(kX25519KeySize);
    const QByteArray iv = payload.mid(kX25519KeySize, kAeadNonceSize);
    const QByteArray ctAndTag = payload.mid(kX25519KeySize + kAeadNonceSize);

    SecretBytes shared;
    if (!x25519ComputeSharedSecret(joinerEphPriv32, inviterEphPub, shared, errorOut)) {
        return false;
    }

    SecretBytes offerKey;
    SecretBytes ackKey;
    if (!derivePairKeys(shared.data, pairToken16, offerKey, ackKey, errorOut)) {
        shared.cleanse();
        return false;
    }
    shared.cleanse();

    const QByteArray aad = buildPairAad(kAadPairOfferPrefix, joinerEphPub32, inviterEphPub);
    QByteArray plaintext;
    const bool decOk = aes256GcmOpenRaw(offerKey.data, iv, aad, ctAndTag, plaintext, errorOut);
    offerKey.cleanse();
    if (!decOk) {
        ackKey.cleanse();
        return false;
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(plaintext, &parseErr);
    cleanseByteArray(plaintext);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        ackKey.cleanse();
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_OFFER_JSON");
        return false;
    }

    const QJsonObject obj = doc.object();
    const int version = obj.value(QStringLiteral("v")).toInt(0);
    if (version != kContractVersion) {
        ackKey.cleanse();
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_VERSION_MISMATCH");
        return false;
    }

    QByteArray gkRaw;
    if (!fromBase64UrlNoPad(obj.value(QStringLiteral("gk")).toString(), gkRaw, kGroupKeySize)) {
        ackKey.cleanse();
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_INVALID_GROUP_KEY");
        return false;
    }

    QString ipStr = obj.value(QStringLiteral("ip")).toString().trimmed();
    if (!ipStr.isEmpty()) {
        QHostAddress addr;
        if (!addr.setAddress(ipStr)) {
            cleanseByteArray(gkRaw);
            ackKey.cleanse();
            if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_INVALID_IP");
            return false;
        }
        ipStr = addr.toString();
    }

    quint16 portVal = 0;
    if (obj.contains(QStringLiteral("p"))) {
        const int pInt = obj.value(QStringLiteral("p")).toInt(-1);
        if (pInt < 1 || pInt > 65535) {
            cleanseByteArray(gkRaw);
            ackKey.cleanse();
            if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_INVALID_PORT");
            return false;
        }
        portVal = static_cast<quint16>(pInt);
    }

    QString didStr = obj.value(QStringLiteral("did")).toString().trimmed().toLower();
    if (!didStr.isEmpty() && !isValidUuidV4(didStr)) {
        cleanseByteArray(gkRaw);
        ackKey.cleanse();
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_INVALID_DEVICE_ID");
        return false;
    }

    outInvite.contractVersion = version;
    outInvite.groupKey = SecretBytes(std::move(gkRaw));
    outInvite.ip = ipStr;
    outInvite.port = portVal;
    outInvite.deviceId = didStr;
    outInvite.deviceName = obj.value(QStringLiteral("dn")).toString().trimmed().left(128);
    outInviterEphPub32 = inviterEphPub;
    outAckKey32 = std::move(ackKey);
    return true;
}

bool sealPairAck(const QByteArray &ackKey32,
                 const QByteArray &joinerEphPub32,
                 const QByteArray &inviterEphPub32,
                 const QString &joinerDeviceId,
                 const QString &joinerDeviceName,
                 QByteArray &outPayload,
                 QString *errorOut) {
    outPayload.clear();
    if (ackKey32.size() != kAeadKeySize
        || joinerEphPub32.size() != kX25519KeySize
        || inviterEphPub32.size() != kX25519KeySize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid arguments to sealPairAck");
        return false;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("v"), kContractVersion);
    obj.insert(QStringLiteral("ok"), true);
    if (!joinerDeviceId.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("did"), joinerDeviceId.trimmed().toLower());
    }
    if (!joinerDeviceName.trimmed().isEmpty()) {
        obj.insert(QStringLiteral("dn"), joinerDeviceName.trimmed().left(128));
    }

    QByteArray plaintext = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QByteArray iv;
    if (!generateRandomBytes(kAeadNonceSize, iv)) {
        cleanseByteArray(plaintext);
        if (errorOut) *errorOut = QStringLiteral("Failed to generate IV for pair ack");
        return false;
    }

    const QByteArray aad = buildPairAad(kAadPairAckPrefix, joinerEphPub32, inviterEphPub32);
    QByteArray ctAndTag;
    const bool ok = aes256GcmSealRaw(ackKey32, iv, aad, plaintext, ctAndTag, errorOut);
    cleanseByteArray(plaintext);
    if (!ok) return false;

    outPayload.reserve(kAeadNonceSize + ctAndTag.size());
    outPayload.append(iv);
    outPayload.append(ctAndTag);
    return true;
}

bool openPairAck(const QByteArray &ackKey32,
                 const QByteArray &joinerEphPub32,
                 const QByteArray &inviterEphPub32,
                 const QByteArray &payload,
                 PairAckInfo &outAck,
                 QString *errorOut) {
    outAck = PairAckInfo();
    if (ackKey32.size() != kAeadKeySize
        || joinerEphPub32.size() != kX25519KeySize
        || inviterEphPub32.size() != kX25519KeySize) {
        if (errorOut) *errorOut = QStringLiteral("Invalid arguments to openPairAck");
        return false;
    }
    if (payload.size() < kAeadNonceSize + kAeadTagSize) {
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_ACK_TRUNCATED");
        return false;
    }

    const QByteArray iv = payload.left(kAeadNonceSize);
    const QByteArray ctAndTag = payload.mid(kAeadNonceSize);
    const QByteArray aad = buildPairAad(kAadPairAckPrefix, joinerEphPub32, inviterEphPub32);

    QByteArray plaintext;
    if (!aes256GcmOpenRaw(ackKey32, iv, aad, ctAndTag, plaintext, errorOut)) {
        return false;
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(plaintext, &parseErr);
    cleanseByteArray(plaintext);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_ACK_JSON");
        return false;
    }

    const QJsonObject obj = doc.object();
    const int version = obj.value(QStringLiteral("v")).toInt(0);
    if (version != kContractVersion || !obj.value(QStringLiteral("ok")).toBool(false)) {
        if (errorOut) *errorOut = QStringLiteral("ERR_PAIR_ACK_REJECTED");
        return false;
    }

    outAck.contractVersion = version;
    outAck.ok = true;
    outAck.deviceId = obj.value(QStringLiteral("did")).toString().trimmed().toLower();
    outAck.deviceName = obj.value(QStringLiteral("dn")).toString().trimmed().left(128);
    return true;
}

bool isValidUuidV4(const QString &uuid) {
    return uuidV4Re().match(uuid).hasMatch();
}

bool isSafeDeviceType(const QString &deviceType) {
    return deviceType == QLatin1String("linux_pc")
        || deviceType == QLatin1String("android_phone")
        || deviceType == QLatin1String("android_tablet")
        || deviceType == QLatin1String("wear_os");
}

} // namespace MeshCrypto
