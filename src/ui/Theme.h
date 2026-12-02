// Lossful Shrinking — colour tokens for the dark and light themes (pure data).
//
// Neutrals follow the Windows 11 Fluent layering model (window -> content
// layer -> cards -> controls); the accent is the product's own teal.
// Colours are 0xRRGGBB (Direct2D ColorF order).
#pragma once

namespace fs::ui {

struct Theme {
    bool dark = true;
    unsigned window, layer, layerStroke, card, cardStroke;
    unsigned ctrl, ctrlHover, ctrlPressed, ctrlStroke, ctrlDisabled;
    unsigned navHover, navSelected;
    unsigned text, text2, text3, textDisabled;
    unsigned accent, accentHover, accentPressed, onAccent, accentText;
    unsigned divider, popup, popupStroke;
    unsigned toggleOffStroke, toggleOffKnob;
    unsigned danger, dangerHover, warning;
    float    overlayAlpha;    // modal dim (black)
    float    shadowAlpha;

    static Theme Dark() {
        Theme t;
        t.dark = true;
        t.window = 0x1C1C1E; t.layer = 0x242426; t.layerStroke = 0x2E2E31;
        t.card = 0x2B2B2E; t.cardStroke = 0x343437;
        t.ctrl = 0x37373A; t.ctrlHover = 0x3E3E42; t.ctrlPressed = 0x323235; t.ctrlStroke = 0x47474B; t.ctrlDisabled = 0x2F2F32;
        t.navHover = 0x2A2A2D; t.navSelected = 0x323236;
        t.text = 0xF5F5F7; t.text2 = 0xC4C4C9; t.text3 = 0x9A9AA0; t.textDisabled = 0x6A6A70;
        t.accent = 0x3CC8B4; t.accentHover = 0x52D4C2; t.accentPressed = 0x34B3A1; t.onAccent = 0x07211D; t.accentText = 0x5BD6C5;
        t.divider = 0x37373A; t.popup = 0x2D2D30; t.popupStroke = 0x4A4A4F;
        t.toggleOffStroke = 0xA5A5AB; t.toggleOffKnob = 0xCFCFD4;
        t.danger = 0xE2574C; t.dangerHover = 0xEC6D63; t.warning = 0xF2B544;
        t.overlayAlpha = 0.55f; t.shadowAlpha = 0.35f;
        return t;
    }
    static Theme Light() {
        Theme t;
        t.dark = false;
        t.window = 0xEFF0F2; t.layer = 0xF8F8FA; t.layerStroke = 0xE2E3E6;
        t.card = 0xFFFFFF; t.cardStroke = 0xE1E2E5;
        t.ctrl = 0xFDFDFE; t.ctrlHover = 0xF4F5F6; t.ctrlPressed = 0xEDEEF0; t.ctrlStroke = 0xD0D2D6; t.ctrlDisabled = 0xF3F3F5;
        t.navHover = 0xE6E7EA; t.navSelected = 0xE0E1E5;
        t.text = 0x1A1A1C; t.text2 = 0x56575C; t.text3 = 0x85868C; t.textDisabled = 0xB2B3B8;
        t.accent = 0x0D7D70; t.accentHover = 0x138A7C; t.accentPressed = 0x0A6C61; t.onAccent = 0xFFFFFF; t.accentText = 0x0B7266;
        t.divider = 0xE3E4E7; t.popup = 0xFFFFFF; t.popupStroke = 0xD3D5D9;
        t.toggleOffStroke = 0x6E6F75; t.toggleOffKnob = 0x5B5C61;
        t.danger = 0xC4352A; t.dangerHover = 0xD2463A; t.warning = 0xB7791F;
        t.overlayAlpha = 0.30f; t.shadowAlpha = 0.16f;
        return t;
    }
};

} // namespace fs::ui
