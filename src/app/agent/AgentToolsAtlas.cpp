#include "app/agent/AgentTools.h"
#include "app/agent/AgentToolSupport.h"
#include "app/agent/AgentToolsInternal.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

#include "app/agent/AgentBridge.h"
#include "app/agent/AgentHost.h"
#include "app/agent/ToolRegistry.h"

namespace csdstudio::app::agent {

using namespace tools;

void registerAtlasTools(ToolRegistry& registry, AgentBridge& bridge) {
    QJsonObject properties;
    properties.insert(
        QStringLiteral("csiPath"),
        stringProp(QStringLiteral("Atlas project path relative to the cocosstudio "
                                  "root, e.g. ui/common.csi. Must end with .csi and "
                                  "is created when missing.")));
    properties.insert(
        QStringLiteral("images"),
        arrayProp(QStringLiteral("string"),
                  QStringLiteral("Sub-image paths relative to the res root, e.g. "
                                 "ui/btn.png. When present, replaces the .csi image "
                                 "list; required when the .csi does not exist.")));
    properties.insert(
        QStringLiteral("exportType"),
        enumProp({QStringLiteral("png"), QStringLiteral("jpg")},
                 QStringLiteral("Texture format. Omit to keep the project setting.")));
    properties.insert(
        QStringLiteral("side"),
        integerProp(0, 4096, 0,
                    QStringLiteral("Square texture side 128..4096; rounds up to a "
                                   "power of two. 0 keeps the existing side (1024 for "
                                   "a new atlas).")));
    properties.insert(
        QStringLiteral("padding"),
        integerProp(-1, 64, -1,
                    QStringLiteral("Pixels between packed sprites. -1 keeps the "
                                   "existing padding.")));
    properties.insert(
        QStringLiteral("allowRotation"),
        boolProp(true, QStringLiteral("Allow rotated packing. Only applied when passed.")));
    properties.insert(
        QStringLiteral("allowTrim"),
        boolProp(false,
                 QStringLiteral("Trim transparent borders (alpha). Only applied when "
                                "passed.")));
    properties.insert(
        QStringLiteral("overwrite"),
        boolProp(true, QStringLiteral("Overwrite existing plist and texture outputs.")));
    ToolMeta meta = makeMeta(
        QStringLiteral("pack_atlas"), QStringLiteral("生成图集"),
        QStringLiteral("Create or update a Cocos Studio .csi SpriteSheet project and "
                       "pack it into a PNG/JPG + plist under the res root. Pass images "
                       "to replace the sub-image list (required for a new .csi); omit "
                       "it to repack the existing project, optionally with a new "
                       "side/exportType/padding."),
        {ToolEffect::AtlasWrite}, QStringLiteral("asset"),
        objectSchema(properties, {QStringLiteral("csiPath")}));
    meta.minProfile = Profile::Edit;

    registry.add(meta, [&bridge](const QJsonObject& arguments, const ToolContext& context) {
        if (!context.host) {
            return ToolResult::failure(QStringLiteral("INTERNAL"),
                                       QStringLiteral("宿主不可用。"));
        }

        const QJsonValue csiValue = arguments.value(QStringLiteral("csiPath"));
        if (!csiValue.isString() || csiValue.toString().trimmed().isEmpty()) {
            return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                       QStringLiteral("缺少 csiPath。"));
        }

        AtlasAuthorRequest request;
        request.csiPath = csiValue.toString().trimmed();

        const QJsonValue imagesValue = arguments.value(QStringLiteral("images"));
        if (!imagesValue.isUndefined()) {
            if (!imagesValue.isArray()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("images 应为字符串数组。"));
            }
            const QJsonArray images = imagesValue.toArray();
            for (const QJsonValue& value : images) {
                if (!value.isString()) {
                    return ToolResult::failure(
                        QStringLiteral("INVALID_ARGS"),
                        QStringLiteral("images 应为字符串数组。"));
                }
                request.images.append(value.toString());
            }
            request.replaceImages = true;
        }

        const QJsonValue exportTypeValue = arguments.value(QStringLiteral("exportType"));
        if (!exportTypeValue.isUndefined()) {
            if (!exportTypeValue.isString()) {
                return ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                           QStringLiteral("exportType 应为字符串。"));
            }
            request.exportType = exportTypeValue.toString();
        }

        ToolResult error;
        const QJsonValue sideValue = arguments.value(QStringLiteral("side"));
        if (!sideValue.isUndefined()) {
            if (!readInteger(sideValue, 0, 4096, &request.side, &error,
                             QStringLiteral("side"))) {
                return error;
            }
        }

        const QJsonValue paddingValue = arguments.value(QStringLiteral("padding"));
        if (!paddingValue.isUndefined()) {
            int padding = -1;
            if (!readInteger(paddingValue, -1, 64, &padding, &error,
                             QStringLiteral("padding"))) {
                return error;
            }
            request.padding = padding;
            if (padding < 0) request.padding = -1;
        }

        auto readBool = [&](const QString& name, bool* out) -> bool {
            const QJsonValue value = arguments.value(name);
            if (value.isUndefined()) return true;
            if (!value.isBool()) {
                error = ToolResult::failure(QStringLiteral("INVALID_ARGS"),
                                            QStringLiteral("%1 应为布尔值。").arg(name));
                return false;
            }
            *out = value.toBool();
            return true;
        };
        if (!readBool(QStringLiteral("allowRotation"), &request.allowRotation)) {
            return error;
        }
        request.setAllowRotation = arguments.contains(QStringLiteral("allowRotation"));
        if (!readBool(QStringLiteral("allowTrim"), &request.allowTrim)) {
            return error;
        }
        request.setAllowTrim = arguments.contains(QStringLiteral("allowTrim"));
        if (!readBool(QStringLiteral("overwrite"), &request.overwriteExisting)) {
            return error;
        }

        const AtlasAuthorResult authored = context.host->packAtlas(request);
        if (!authored.ok) {
            QString hint;
            if (authored.errorCode == QLatin1String("NOT_FOUND")) {
                hint = QStringLiteral("先用 get_resources(kind=\"image\") 确认图片的"
                                      "工程内相对路径。");
            } else if (authored.errorCode == QLatin1String("OUT_OF_SCOPE")) {
                hint = QStringLiteral("只接受工程根内的相对路径，不能使用绝对路径或 ..。");
            } else if (authored.errorCode == QLatin1String("CONFLICT")) {
                hint = QStringLiteral("先处理图集编辑器的未保存修改，或调整 overwrite。");
            }
            return ToolResult::failure(
                authored.errorCode.isEmpty() ? QStringLiteral("INTERNAL")
                                             : authored.errorCode,
                authored.error.isEmpty() ? QStringLiteral("生成图集失败。")
                                         : authored.error,
                hint);
        }

        QJsonObject change;
        change.insert(QStringLiteral("property"), QStringLiteral("atlas"));
        change.insert(QStringLiteral("before"), QJsonValue());
        change.insert(QStringLiteral("after"),
                      authored.plistRelative.isEmpty() ? authored.plistPath
                                                       : authored.plistRelative);
        QJsonObject review;
        review.insert(QStringLiteral("docId"), QString());
        review.insert(QStringLiteral("nodeId"), QString());
        review.insert(QStringLiteral("nodeName"), QFileInfo(authored.csiPath).fileName());
        review.insert(QStringLiteral("action"), QStringLiteral("pack_atlas"));
        review.insert(QStringLiteral("changes"), QJsonArray{change});
        bridge.recordNodeChange(context.turnId, review);

        ToolResult result;
        result.summary =
            QStringLiteral("已生成图集 %1（%2 张子图，%3 × %3）%4")
                .arg(authored.plistRelative.isEmpty() ? authored.plistPath
                                                      : authored.plistRelative)
                .arg(authored.spriteCount)
                .arg(authored.side)
                .arg(authored.created ? QStringLiteral("，已新建 .csi 工程")
                                      : QString());
        result.data.insert(QStringLiteral("csiPath"), authored.csiRelative);
        result.data.insert(QStringLiteral("created"), authored.created);
        result.data.insert(QStringLiteral("wroteCsi"), authored.wroteCsi);
        result.data.insert(QStringLiteral("plistPath"), authored.plistRelative);
        result.data.insert(QStringLiteral("texturePath"), authored.textureRelative);
        result.data.insert(QStringLiteral("side"), authored.side);
        result.data.insert(QStringLiteral("spriteCount"), authored.spriteCount);
        result.data.insert(QStringLiteral("images"),
                           QJsonArray::fromStringList(authored.images));
        result.data.insert(QStringLiteral("overwrite"), request.overwriteExisting);
        result.data.insert(QStringLiteral("changed"), false);
        return result;
    });
}

} // namespace csdstudio::app::agent
