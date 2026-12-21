#pragma once

// ---------------------------------------------------------------------------
// Compatibility shim: existing csd2csb readers are written against the
// Cocos Studio 3.10 flatbuffers schema. This header lets them compile against
// the cocos2d-x 3.3 schema (what quick-cocos2d-x 3.3 actually reads).
//
// For every control creator where 3.10 merely APPENDED fields, the prefix
// parameters are identical to 3.3. We accept the full 3.10 argument list and
// build the 3.3 table with only the shared prefix (extra fields dropped).
// Tables whose 3.10 signature is identical to 3.3 are left untouched.
//
// Structural differences (root CSParseBinary, Frame/TimeLine, AnimationInfo,
// EasingData) are handled by the dedicated 3.3 TimelineSerializer / serializer.
// ---------------------------------------------------------------------------

#include "CSParseBinary_generated.h"

#include <cstdint>

namespace flatbuffers {

// 3.10 defines BlendFunc as a flatbuffer struct; 3.3 has no such type.
// Define a placeholder so 3.10-style call sites still compile; it is ignored.
struct BlendFunc {
    int src;
    int dst;
    BlendFunc(int s = 1, int d = 771) : src(s), dst(d) {}
};

// WidgetOptions: 3.10 appends layoutComponent (1 tail field).
inline Offset<WidgetOptions> CreateWidgetOptions33(
    FlatBufferBuilder& fbb, Offset<String> name, int32_t actionTag,
    const RotationSkew* rotationSkew, int32_t zOrder, uint8_t visible,
    uint8_t alpha, int32_t tag, const Position* position, const Scale* scale,
    const AnchorPoint* anchorPoint, const Color* color, const FlatSize* size,
    uint8_t flipX, uint8_t flipY, uint8_t ignoreSize, uint8_t touchEnabled,
    Offset<String> frameEvent, Offset<String> customProperty,
    Offset<String> callBackType, Offset<String> callBackName,
    Offset<Table> /*layoutComponent*/ = 0) {
    WidgetOptionsBuilder b(fbb);
    b.add_callBackName(callBackName);
    b.add_callBackType(callBackType);
    b.add_customProperty(customProperty);
    b.add_frameEvent(frameEvent);
    b.add_touchEnabled(touchEnabled);
    b.add_ignoreSize(ignoreSize);
    b.add_flipY(flipY);
    b.add_flipX(flipX);
    b.add_size(size);
    b.add_color(color);
    b.add_anchorPoint(anchorPoint);
    b.add_scale(scale);
    b.add_position(position);
    b.add_tag(tag);
    b.add_alpha(alpha);
    b.add_visible(visible);
    b.add_zOrder(zOrder);
    b.add_rotationSkew(rotationSkew);
    b.add_actionTag(actionTag);
    b.add_name(name);
    return b.Finish();
}

// Button: 3.10 appends outline/shadow/isLocalized (9 tail fields).
inline Offset<ButtonOptions> CreateButtonOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> widgetOptions,
    Offset<ResourceData> normalData, Offset<ResourceData> pressedData,
    Offset<ResourceData> disabledData, Offset<ResourceData> fontResource,
    Offset<String> text, Offset<String> fontName, int32_t fontSize,
    const Color* textColor, const CapInsets* capInsets, const FlatSize* scale9Size,
    uint8_t scale9Enabled, uint8_t displaystate,
    uint8_t = 0, const Color* = 0, int32_t = 1, uint8_t = 0,
    const Color* = 0, float = 2, float = -2, int32_t = 0, uint8_t = 0) {
    ButtonOptionsBuilder b(fbb);
    b.add_scale9Size(scale9Size);
    b.add_capInsets(capInsets);
    b.add_textColor(textColor);
    b.add_fontSize(fontSize);
    b.add_fontName(fontName);
    b.add_text(text);
    b.add_fontResource(fontResource);
    b.add_disabledData(disabledData);
    b.add_pressedData(pressedData);
    b.add_normalData(normalData);
    b.add_widgetOptions(widgetOptions);
    b.add_displaystate(displaystate);
    b.add_scale9Enabled(scale9Enabled);
    return b.Finish();
}

// Text: 3.10 appends outline/shadow/isLocalized (9 tail fields).
inline Offset<TextOptions> CreateTextOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> widgetOptions,
    Offset<ResourceData> fontResource, Offset<String> fontName, int32_t fontSize,
    Offset<String> text, int32_t areaWidth, int32_t areaHeight,
    int32_t hAlignment, int32_t vAlignment, uint8_t touchScaleEnable,
    uint8_t isCustomSize,
    uint8_t = 0, const Color* = 0, int32_t = 1, uint8_t = 0,
    const Color* = 0, float = 2, float = -2, int32_t = 0, uint8_t = 0) {
    TextOptionsBuilder b(fbb);
    b.add_isCustomSize(isCustomSize);
    b.add_touchScaleEnable(touchScaleEnable);
    b.add_vAlignment(vAlignment);
    b.add_hAlignment(hAlignment);
    b.add_areaHeight(areaHeight);
    b.add_areaWidth(areaWidth);
    b.add_text(text);
    b.add_fontSize(fontSize);
    b.add_fontName(fontName);
    b.add_fontResource(fontResource);
    b.add_widgetOptions(widgetOptions);
    return b.Finish();
}

// TextField: 3.10 appends isLocalized (1 tail field).
inline Offset<TextFieldOptions> CreateTextFieldOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> widgetOptions,
    Offset<ResourceData> fontResource, Offset<String> fontName, int32_t fontSize,
    Offset<String> text, Offset<String> placeHolder, uint8_t passwordEnabled,
    Offset<String> passwordStyleText, uint8_t maxLengthEnabled, int32_t maxLength,
    int32_t areaWidth, int32_t areaHeight, uint8_t isCustomSize,
    uint8_t = 0) {
    TextFieldOptionsBuilder b(fbb);
    b.add_isCustomSize(isCustomSize);
    b.add_areaHeight(areaHeight);
    b.add_areaWidth(areaWidth);
    b.add_maxLength(maxLength);
    b.add_maxLengthEnabled(maxLengthEnabled);
    b.add_passwordStyleText(passwordStyleText);
    b.add_passwordEnabled(passwordEnabled);
    b.add_placeHolder(placeHolder);
    b.add_text(text);
    b.add_fontSize(fontSize);
    b.add_fontName(fontName);
    b.add_fontResource(fontResource);
    b.add_widgetOptions(widgetOptions);
    return b.Finish();
}

// TextBMFont: 3.10 appends isLocalized (1 tail field).
inline Offset<TextBMFontOptions> CreateTextBMFontOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> widgetOptions,
    Offset<ResourceData> fileNameData, Offset<String> text, uint8_t = 0) {
    TextBMFontOptionsBuilder b(fbb);
    b.add_text(text);
    b.add_fileNameData(fileNameData);
    b.add_widgetOptions(widgetOptions);
    return b.Finish();
}

// Sprite: 3.10 appends blendFunc (1 tail field).
inline Offset<SpriteOptions> CreateSpriteOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> nodeOptions,
    Offset<ResourceData> fileNameData, const BlendFunc* = 0) {
    SpriteOptionsBuilder b(fbb);
    b.add_fileNameData(fileNameData);
    b.add_nodeOptions(nodeOptions);
    return b.Finish();
}

// ParticleSystem: 3.10 appends blendFunc (1 tail field).
inline Offset<ParticleSystemOptions> CreateParticleSystemOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> nodeOptions,
    Offset<ResourceData> fileNameData, const BlendFunc* = 0) {
    ParticleSystemOptionsBuilder b(fbb);
    b.add_fileNameData(fileNameData);
    b.add_nodeOptions(nodeOptions);
    return b.Finish();
}

// ProjectNode: 3.10 appends innerActionSpeed (1 tail field).
inline Offset<ProjectNodeOptions> CreateProjectNodeOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> nodeOptions,
    Offset<String> fileName, float = 0) {
    ProjectNodeOptionsBuilder b(fbb);
    b.add_fileName(fileName);
    b.add_nodeOptions(nodeOptions);
    return b.Finish();
}

// ScrollView: 3.10 appends 3 scrollbar fields.
inline Offset<ScrollViewOptions> CreateScrollViewOptions33(
    FlatBufferBuilder& fbb, Offset<WidgetOptions> widgetOptions,
    Offset<ResourceData> backGroundImageData, uint8_t clipEnabled,
    const Color* bgColor, const Color* bgStartColor, const Color* bgEndColor,
    int32_t colorType, uint8_t bgColorOpacity, const ColorVector* colorVector,
    const CapInsets* capInsets, const FlatSize* scale9Size,
    uint8_t backGroundScale9Enabled, const FlatSize* innerSize, int32_t direction,
    uint8_t bounceEnabled, uint8_t = 0, uint8_t = 0, float = 0) {
    ScrollViewOptionsBuilder b(fbb);
    b.add_bounceEnabled(bounceEnabled);
    b.add_direction(direction);
    b.add_innerSize(innerSize);
    b.add_backGroundScale9Enabled(backGroundScale9Enabled);
    b.add_scale9Size(scale9Size);
    b.add_capInsets(capInsets);
    b.add_colorVector(colorVector);
    b.add_bgColorOpacity(bgColorOpacity);
    b.add_colorType(colorType);
    b.add_bgEndColor(bgEndColor);
    b.add_bgStartColor(bgStartColor);
    b.add_bgColor(bgColor);
    b.add_clipEnabled(clipEnabled);
    b.add_backGroundImageData(backGroundImageData);
    b.add_widgetOptions(widgetOptions);
    return b.Finish();
}

} // namespace flatbuffers

#define CreateWidgetOptions        CreateWidgetOptions33
#define CreateButtonOptions        CreateButtonOptions33
#define CreateTextOptions          CreateTextOptions33
#define CreateTextFieldOptions     CreateTextFieldOptions33
#define CreateTextBMFontOptions    CreateTextBMFontOptions33
#define CreateSpriteOptions        CreateSpriteOptions33
#define CreateParticleSystemOptions CreateParticleSystemOptions33
#define CreateProjectNodeOptions   CreateProjectNodeOptions33
#define CreateScrollViewOptions    CreateScrollViewOptions33
#define CreateLayoutComponentTable(...) flatbuffers::Offset<flatbuffers::Table>(0)
