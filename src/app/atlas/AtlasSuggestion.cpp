#include "app/atlas/AtlasSuggestion.h"

#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace csdstudio::app {

namespace {

constexpr int kMinSide = 128;
constexpr int kMaxSide = 4096;

int normalizedSideCap(int requested) {
    int cap = std::clamp(requested, kMinSide, kMaxSide);
    int side = kMinSide;
    while (side * 2 <= cap) side *= 2;
    return side;
}

QString normalizedPath(QString path) {
    path = QDir::fromNativeSeparators(path.trimmed());
    while (path.startsWith(QLatin1String("./"))) path.remove(0, 2);
    if (path == QLatin1String(".")) path.clear();
    return path;
}

QString stemOf(const QString& path) {
    return QFileInfo(path).completeBaseName();
}

QString commonPrefix(const QString& a, const QString& b) {
    const int count = std::min(a.size(), b.size());
    int i = 0;
    while (i < count && a.at(i).toCaseFolded() == b.at(i).toCaseFolded()) ++i;
    return a.left(i);
}

// Filename prefixes usually end at a separator or a sprite number:
// btn_ok / btn_cancel -> "btn_", icon_16 / icon_32 -> "icon_". Keep the
// meaningful head so the proposed .csi name does not look like a fragment.
QString trimmedPrefix(const QString& prefix) {
    QString out = prefix;
    while (!out.isEmpty()) {
        const QChar last = out.back();
        if (last.isSpace() || last == QLatin1Char('-') || last == QLatin1Char('_') ||
            last == QLatin1Char('.') || last.isDigit()) {
            out.chop(1);
            continue;
        }
        break;
    }
    return out.trimmed();
}

// A one-letter prefix is too generic to group `bg` with `btn_*`, but the same
// prefix ending at a separator (`a_1`, `a_2`) is an intentional family name.
bool prefixStopsAtSeparator(const QString& prefix) {
    if (prefix.isEmpty()) return false;
    const QChar last = prefix.back();
    return last == QLatin1Char('_') || last == QLatin1Char('-') ||
           last == QLatin1Char('.');
}

QString sanitizedAtlasName(QString name) {
    name = name.trimmed();
    for (QChar& ch : name) {
        if (ch.isSpace() || QStringLiteral("\\/:*?\"<>|").contains(ch)) {
            ch = QLatin1Char('-');
        }
    }
    while (!name.isEmpty() &&
           (name.startsWith(QLatin1Char('-')) || name.startsWith(QLatin1Char('.')))) {
        name.remove(0, 1);
    }
    while (!name.isEmpty() &&
           (name.endsWith(QLatin1Char('-')) || name.endsWith(QLatin1Char('.')))) {
        name.chop(1);
    }
    if (name.size() > 48) name.truncate(48);
    if (name.isEmpty()) name = QStringLiteral("atlas");
    return name;
}

QString directoryName(const QString& dir) {
    if (dir.isEmpty()) return QStringLiteral("atlas");
    const QString base = QFileInfo(dir).fileName();
    return base.isEmpty() ? QStringLiteral("atlas") : base;
}

qint64 paddedArea(const AtlasCandidateImage& image, int padding) {
    return (static_cast<qint64>(image.width) + 2LL * padding) *
           (static_cast<qint64>(image.height) + 2LL * padding);
}

int estimatedSide(qint64 area, int sideCap, double fillTarget) {
    const double required = std::sqrt(static_cast<double>(area) / fillTarget);
    int side = kMinSide;
    while (side < sideCap && static_cast<double>(side) < required) side *= 2;
    return std::min(side, sideCap);
}

struct Cluster {
    QVector<AtlasCandidateImage> images;
    QString prefix;
};

QVector<Cluster> clustersFor(const QVector<AtlasCandidateImage>& images) {
    QVector<AtlasCandidateImage> sorted = images;
    std::sort(sorted.begin(), sorted.end(),
              [](const AtlasCandidateImage& a, const AtlasCandidateImage& b) {
                  const QString aStem = stemOf(a.path);
                  const QString bStem = stemOf(b.path);
                  const int stemOrder = QString::compare(aStem, bStem,
                                                         Qt::CaseInsensitive);
                  if (stemOrder != 0) return stemOrder < 0;
                  return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
              });

    QVector<Cluster> clusters;
    for (const AtlasCandidateImage& image : sorted) {
        const QString stem = stemOf(image.path);
        if (clusters.isEmpty()) {
            clusters.append(Cluster{{image}, stem});
            continue;
        }
        Cluster& last = clusters.last();
        const QString prefix = commonPrefix(last.prefix, stem);
        const int nameSize = trimmedPrefix(prefix).size();
        if (nameSize >= 2 || (nameSize >= 1 && prefixStopsAtSeparator(prefix))) {
            last.images.append(image);
            last.prefix = prefix;
        } else {
            clusters.append(Cluster{{image}, stem});
        }
    }
    return clusters;
}

QString groupName(const Cluster& cluster, const QString& dir) {
    QString name = trimmedPrefix(cluster.prefix);
    if (name.size() < 2) name = directoryName(dir);
    return sanitizedAtlasName(name);
}

QString uniqueCsiPath(const QString& dir, const QString& base, QSet<QString>* used) {
    const QString prefix = dir.isEmpty() ? QString() : dir + QLatin1Char('/');
    QString candidate = prefix + base + QStringLiteral(".csi");
    int suffix = 2;
    while (used->contains(candidate.toCaseFolded())) {
        candidate = prefix + base + QStringLiteral("-%1.csi").arg(suffix++);
    }
    used->insert(candidate.toCaseFolded());
    return candidate;
}

} // namespace

AtlasSuggestionResult suggestAtlases(const QVector<AtlasCandidateImage>& images,
                                     const AtlasSuggestionOptions& options) {
    AtlasSuggestionResult result;

    const int padding = std::clamp(options.padding, 0, 64);
    const int sideCap = normalizedSideCap(options.sideCap);
    const int maxPerGroup = std::max(1, options.maxImagesPerGroup);
    const int maxGroups = std::max(1, options.maxGroups);
    const int minPerGroup = std::max(1, options.minImagesPerGroup);
    const double fillTarget =
        (options.fillTarget >= 0.30 && options.fillTarget <= 0.95)
            ? options.fillTarget
            : 0.70;
    const qint64 chunkArea = static_cast<qint64>(
        static_cast<double>(sideCap) * sideCap * fillTarget);

    QMap<QString, QVector<AtlasCandidateImage>> byDirectory;
    QSet<QString> seen;
    for (const AtlasCandidateImage& image : images) {
        const QString path = normalizedPath(image.path);
        if (path.isEmpty()) {
            result.skipped.append({image.path, QStringLiteral("图片路径为空。")});
            continue;
        }
        if (seen.contains(path)) continue;
        seen.insert(path);
        if (image.width <= 0 || image.height <= 0) {
            result.skipped.append({path, QStringLiteral("无法读取图片尺寸。")});
            continue;
        }
        if (static_cast<qint64>(image.width) + 2LL * padding > sideCap ||
            static_cast<qint64>(image.height) + 2LL * padding > sideCap) {
            result.skipped.append(
                {path, QStringLiteral("加入 %1px 间隔后超过图集上限 %2×%2。")
                           .arg(padding)
                           .arg(sideCap)});
            continue;
        }
        AtlasCandidateImage clean = image;
        clean.path = path;
        QString dir = QFileInfo(path).path();
        if (dir == QLatin1String(".")) dir.clear();
        byDirectory[dir].append(clean);
    }

    QSet<QString> usedCsiPaths;
    for (auto it = byDirectory.constBegin(); it != byDirectory.constEnd(); ++it) {
        const QString& dir = it.key();
        const QVector<Cluster>& clusters = clustersFor(it.value());
        for (const Cluster& cluster : clusters) {
            if (cluster.images.size() < minPerGroup) {
                for (const AtlasCandidateImage& image : cluster.images) {
                    result.skipped.append(
                        {image.path, QStringLiteral("同类图片只有 %1 张，未达到最少 %2 张。")
                                         .arg(cluster.images.size())
                                         .arg(minPerGroup)});
                }
                continue;
            }

            QVector<AtlasCandidateImage> packed = cluster.images;
            std::sort(packed.begin(), packed.end(),
                      [padding](const AtlasCandidateImage& a,
                                const AtlasCandidateImage& b) {
                          const qint64 aArea = paddedArea(a, padding);
                          const qint64 bArea = paddedArea(b, padding);
                          if (aArea != bArea) return aArea > bArea;
                          return QString::compare(a.path, b.path,
                                                  Qt::CaseInsensitive) < 0;
                      });

            QVector<QVector<AtlasCandidateImage>> chunks;
            QVector<AtlasCandidateImage> current;
            qint64 currentArea = 0;
            for (const AtlasCandidateImage& image : packed) {
                const qint64 area = paddedArea(image, padding);
                const bool full = static_cast<int>(current.size()) >= maxPerGroup ||
                                  (!current.isEmpty() && currentArea + area > chunkArea);
                if (full) {
                    chunks.append(current);
                    current.clear();
                    currentArea = 0;
                }
                current.append(image);
                currentArea += area;
            }
            if (!current.isEmpty()) chunks.append(current);

            const QString base = groupName(cluster, dir);
            for (int i = 0; i < chunks.size(); ++i) {
                QVector<AtlasCandidateImage>& chunk = chunks[i];
                std::sort(chunk.begin(), chunk.end(),
                          [](const AtlasCandidateImage& a,
                             const AtlasCandidateImage& b) {
                              return QString::compare(a.path, b.path,
                                                      Qt::CaseInsensitive) < 0;
                          });

                qint64 area = 0;
                qint64 pixels = 0;
                int largestWidth = 0;
                int largestHeight = 0;
                QStringList paths;
                for (const AtlasCandidateImage& image : chunk) {
                    area += paddedArea(image, padding);
                    pixels += static_cast<qint64>(image.width) * image.height;
                    largestWidth = std::max(largestWidth, image.width);
                    largestHeight = std::max(largestHeight, image.height);
                    paths.append(image.path);
                }

                const int side = estimatedSide(area, sideCap, fillTarget);
                const double fill =
                    side <= 0 ? 0.0
                              : static_cast<double>(area) /
                                    (static_cast<double>(side) * side);

                AtlasSuggestionGroup group;
                const QString name =
                    chunks.size() == 1
                        ? base
                        : QStringLiteral("%1-%2").arg(base).arg(i + 1);
                group.csiPath = uniqueCsiPath(dir, name, &usedCsiPaths);
                group.images = paths;
                group.suggestedSide = side;
                group.totalPixels = pixels;
                group.estimatedFill = fill;
                group.largestWidth = largestWidth;
                group.largestHeight = largestHeight;

                QString reason =
                    QStringLiteral("%1 张散图，估算占用 %2%")
                        .arg(paths.size())
                        .arg(fill * 100.0, 0, 'f', 0);
                if (chunks.size() > 1) {
                    reason.prepend(QStringLiteral("第 %1/%2 组，")
                                       .arg(i + 1)
                                       .arg(chunks.size()));
                }
                if (padding > 0) {
                    reason += QStringLiteral("；padding=%1").arg(padding);
                }
                reason += options.allowRotation ? QStringLiteral("；允许旋转")
                                                : QStringLiteral("；不旋转");
                if (options.allowTrim) reason += QStringLiteral("；裁剪透明边");
                group.reason = reason;

                result.groups.append(group);
            }
        }
    }

    result.totalGroups = result.groups.size();
    if (result.groups.size() > maxGroups) result.groups.resize(maxGroups);
    return result;
}

} // namespace csdstudio::app
