#include "SmartEntityDetector.h"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <algorithm>

namespace {

struct Span {
    int start = 0;
    int end = 0;
    int priority = 0; // Url/MeetingUrl(4) > Email(3) > Phone(2) > Address(1)
    DetectedEntity entity;
};

QString trimTrailingUrlPunctuation(QString candidate, int &trimmedEndChars) {
    trimmedEndChars = 0;
    while (!candidate.isEmpty()) {
        const QChar last = candidate.back();
        if (last == QLatin1Char('.') || last == QLatin1Char(',') || last == QLatin1Char(';') ||
            last == QLatin1Char(':') || last == QLatin1Char('!') || last == QLatin1Char('?') ||
            last == QLatin1Char('"') || last == QLatin1Char('\'') || last == QLatin1Char('>')) {
            candidate.chop(1);
            trimmedEndChars++;
            continue;
        }
        if (last == QLatin1Char(')')) {
            if (candidate.count(QLatin1Char(')')) > candidate.count(QLatin1Char('('))) {
                candidate.chop(1);
                trimmedEndChars++;
                continue;
            }
        }
        if (last == QLatin1Char(']')) {
            if (candidate.count(QLatin1Char(']')) > candidate.count(QLatin1Char('['))) {
                candidate.chop(1);
                trimmedEndChars++;
                continue;
            }
        }
        break;
    }
    return candidate;
}

bool isSafeHttpUrl(const QUrl &url) {
    if (!url.isValid()) return false;
    const QString scheme = url.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) return false;
    return !url.host().trimmed().isEmpty();
}

bool overlapsAny(const QList<Span> &accepted, int start, int end) {
    for (const Span &s : accepted) {
        if (start < s.end && end > s.start) {
            return true;
        }
    }
    return false;
}

QString normalizePhone(const QString &raw) {
    QString out;
    out.reserve(raw.size());
    const bool hasPlus = raw.trimmed().startsWith(QLatin1Char('+'));
    if (hasPlus) out.append(QLatin1Char('+'));
    for (const QChar ch : raw) {
        if (ch.isDigit()) out.append(ch);
    }
    return out;
}

int countDigits(const QString &s) {
    int n = 0;
    for (const QChar ch : s) {
        if (ch.isDigit()) n++;
    }
    return n;
}

bool looksLikeDateOrTime(const QString &s) {
    static const QRegularExpression kIsoDateRe(QStringLiteral(R"(^\d{4}[-/]\d{1,2}[-/]\d{1,2}(?:[T ]\d{1,2}:\d{2}(?::\d{2})?)?$)"));
    static const QRegularExpression kDmyDateRe(QStringLiteral(R"(^\d{1,2}[-/]\d{1,2}[-/]\d{2,4}$)"));
    static const QRegularExpression kTimeRe(QStringLiteral(R"(^\d{1,2}:\d{2}(?::\d{2})?$)"));
    static const QRegularExpression kYearRangeRe(QStringLiteral(R"(^(?:19|20)\d{2}\s*[-–]\s*(?:19|20)\d{2}$)"));
    const QString trimmed = s.trimmed();
    return kIsoDateRe.match(trimmed).hasMatch()
        || kDmyDateRe.match(trimmed).hasMatch()
        || kTimeRe.match(trimmed).hasMatch()
        || kYearRangeRe.match(trimmed).hasMatch();
}

bool isInsideUuid(const QString &text, int start, int end) {
    static const QRegularExpression kUuidRe(QStringLiteral(
        R"(\b[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}\b)"));
    auto it = kUuidRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        if (start < m.capturedEnd() && end > m.capturedStart()) {
            return true;
        }
    }
    return false;
}

bool isAdjacentToHexOrIdToken(const QString &text, int start, int end) {
    if (start > 0) {
        const QChar prev = text.at(start - 1);
        if (prev.isLetterOrNumber() || prev == QLatin1Char('_')) {
            return true;
        }
        if (prev == QLatin1Char('-') && start >= 2 && text.at(start - 2).isLetterOrNumber()) {
            return true;
        }
    }
    if (end < text.size()) {
        const QChar next = text.at(end);
        if (next.isLetterOrNumber() || next == QLatin1Char('_')) {
            return true;
        }
        if (next == QLatin1Char('-') && end + 1 < text.size() && text.at(end + 1).isLetterOrNumber()) {
            return true;
        }
    }
    return false;
}

QString trimTrailingAddressPunctuation(QString s) {
    while (!s.isEmpty()) {
        const QChar c = s.back();
        if (c.isSpace() || c == QLatin1Char('.') || c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char(')')) {
            s.chop(1);
            continue;
        }
        break;
    }
    return s.simplified();
}

} // namespace

QString DetectedEntity::kindString() const {
    switch (kind) {
        case Kind::Url: return QStringLiteral("url");
        case Kind::MeetingUrl: return QStringLiteral("meeting_url");
        case Kind::Email: return QStringLiteral("email");
        case Kind::Phone: return QStringLiteral("phone");
        case Kind::Address: return QStringLiteral("address");
    }
    return QStringLiteral("url");
}

QVariantMap DetectedEntity::toVariantMap() const {
    return {
        {QStringLiteral("type"), kindString()},
        {QStringLiteral("value"), value},
        {QStringLiteral("displayText"), displayText},
        {QStringLiteral("iconName"), iconName},
        {QStringLiteral("canOpen"), canOpen}
    };
}

bool SmartEntityDetector::isMeetingUrl(const QString &urlStr) {
    const QUrl url(urlStr);
    const QString host = url.host().toLower();
    return host == QLatin1String("meet.google.com")
        || host == QLatin1String("zoom.us")
        || host.endsWith(QLatin1String(".zoom.us"))
        || host == QLatin1String("teams.microsoft.com")
        || host == QLatin1String("teams.live.com")
        || host == QLatin1String("meet.jit.si");
}

QList<DetectedEntity> SmartEntityDetector::detect(const QString &text) {
    if (text.trimmed().isEmpty()) {
        return {};
    }

    static const auto kFlags = QRegularExpression::UseUnicodePropertiesOption;

    // 1. URLs / Meeting URLs
    static const QRegularExpression kUrlRe(
        QStringLiteral(R"(https?://[^\s<>"'\x00-\x1f\x7f\]]+)"), kFlags);
    // 2. Emails
    static const QRegularExpression kEmailRe(
        QStringLiteral(R"(\b[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,24}\b)"), kFlags);
    // 3. Candidate phone numbers (validated strictly in post-process)
    static const QRegularExpression kPhoneRe(
        QStringLiteral(R"((?<!\w)(?:\+\d{1,3}[\s.\-]?)?(?:\(\d{1,5}\)[\s.\-]?)?\d(?:[\s.\-]?\d){6,14}(?!\w))"),
        kFlags);
    // 4. Addresses ES & EN
    static const QRegularExpression kAddrEsRe(
        QStringLiteral(R"((?i:\b(?:Av\.?|Avenida|Calle|C/|Bv\.?|Bulevar|Paseo|Pasaje|Pje\.?|Ruta|Diagonal))\s+(?!\s)[A-ZÁÉÍÓÚÑa-záéíóúñ0-9.]+(?:\s+[A-ZÁÉÍÓÚÑa-záéíóúñ0-9.]+){0,5}\s+\d{1,6}(?:\s*(?:,-|(?i:Piso|Dto\.?|Depto\.?))\s*[A-Za-z0-9]{1,8})*)"),
        kFlags);
    static const QRegularExpression kAddrEnRe(
        QStringLiteral(R"(\b\d{1,6}\s+[A-Z][A-Za-z0-9.]+(?:\s+[A-Z][A-Za-z0-9.]+){0,4}\s+(?:St\.?|Street|Ave\.?|Avenue|Rd\.?|Road|Blvd\.?|Boulevard|Dr\.?|Drive|Ln\.?|Lane|Terrace|Ter\.?|Way|Court|Ct\.?|Place|Pl\.?)\b(?:\s+(?:Apt\.?|Suite|Ste\.?)\s*[A-Za-z0-9\-]+)?)"),
        kFlags);

    QList<Span> candidates;

    // Collect URLs
    {
        auto it = kUrlRe.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            int trimmed = 0;
            const QString cleaned = trimTrailingUrlPunctuation(m.captured(0), trimmed);
            QUrl url(cleaned, QUrl::StrictMode);
            if (!url.isValid()) url = QUrl::fromUserInput(cleaned);
            if (!isSafeHttpUrl(url)) continue;

            const bool meeting = isMeetingUrl(cleaned);
            Span sp;
            sp.start = static_cast<int>(m.capturedStart());
            sp.end = static_cast<int>(m.capturedEnd()) - trimmed;
            sp.priority = 4;
            sp.entity.kind = meeting ? DetectedEntity::Kind::MeetingUrl : DetectedEntity::Kind::Url;
            sp.entity.value = cleaned;
            sp.entity.displayText = meeting ? url.host() : cleaned;
            sp.entity.iconName = QStringLiteral("external-link");
            sp.entity.canOpen = true;
            candidates.append(std::move(sp));
        }
    }

    // Collect Emails
    {
        auto it = kEmailRe.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString email = m.captured(0);
            Span sp;
            sp.start = static_cast<int>(m.capturedStart());
            sp.end = static_cast<int>(m.capturedEnd());
            sp.priority = 3;
            sp.entity.kind = DetectedEntity::Kind::Email;
            sp.entity.value = email;
            sp.entity.displayText = email;
            sp.entity.iconName = QStringLiteral("mail");
            sp.entity.canOpen = false;
            candidates.append(std::move(sp));
        }
    }

    // Collect Phones
    {
        auto it = kPhoneRe.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            const int start = static_cast<int>(m.capturedStart());
            const int end = static_cast<int>(m.capturedEnd());
            const QString raw = m.captured(0).trimmed();

            if (looksLikeDateOrTime(raw)) continue;
            if (isInsideUuid(text, start, end)) continue;
            if (isAdjacentToHexOrIdToken(text, start, end)) continue;

            const int digits = countDigits(raw);
            if (digits < 7 || digits > 15) continue;

            // Descartar fechas tipo YYYY-MM-DD HH:MM capturadas con espacios
            static const QRegularExpression kIsoPrefixRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}\b)"));
            if (kIsoPrefixRe.match(raw).hasMatch()) continue;

            const QString norm = normalizePhone(raw);
            Span sp;
            sp.start = start;
            sp.end = end;
            sp.priority = 2;
            sp.entity.kind = DetectedEntity::Kind::Phone;
            sp.entity.value = norm;
            sp.entity.displayText = raw;
            sp.entity.iconName = QStringLiteral("phone");
            sp.entity.canOpen = false;
            candidates.append(std::move(sp));
        }
    }

    // Collect Addresses (ES + EN)
    auto collectAddressMatches = [&](const QRegularExpression &re) {
        auto it = re.globalMatch(text);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString cleaned = trimTrailingAddressPunctuation(m.captured(0));
            if (cleaned.size() < 6) continue;
            Span sp;
            sp.start = static_cast<int>(m.capturedStart());
            sp.end = static_cast<int>(m.capturedEnd());
            sp.priority = 1;
            sp.entity.kind = DetectedEntity::Kind::Address;
            sp.entity.value = cleaned;
            sp.entity.displayText = cleaned;
            sp.entity.iconName = QStringLiteral("map-pin");
            sp.entity.canOpen = false;
            candidates.append(std::move(sp));
        }
    };
    collectAddressMatches(kAddrEsRe);
    collectAddressMatches(kAddrEnRe);

    // Resolve overlaps by priority DESC, then earlier start ASC
    std::stable_sort(candidates.begin(), candidates.end(), [](const Span &a, const Span &b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        if (a.start != b.start) return a.start < b.start;
        return (a.end - a.start) > (b.end - b.start);
    });

    QList<Span> accepted;
    QSet<QString> seen;
    for (const Span &sp : candidates) {
        if (overlapsAny(accepted, sp.start, sp.end)) continue;
        const QString dedupKey = sp.entity.kindString() + QLatin1Char(':') + sp.entity.value.toLower();
        if (seen.contains(dedupKey)) continue;
        seen.insert(dedupKey);
        accepted.append(sp);
    }

    // Restore reading order
    std::sort(accepted.begin(), accepted.end(), [](const Span &a, const Span &b) {
        return a.start < b.start;
    });

    QList<DetectedEntity> out;
    out.reserve(accepted.size());
    for (const Span &sp : accepted) {
        out.append(sp.entity);
    }
    return out;
}

QVariantList SmartEntityDetector::detectAsVariantList(const QString &text) {
    const auto entities = detect(text);
    QVariantList list;
    list.reserve(entities.size());
    for (const DetectedEntity &e : entities) {
        list.append(e.toVariantMap());
    }
    return list;
}
