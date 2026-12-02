// dwrite.h stub — compile surface only.
#pragma once
#include <windows.h>

typedef enum DWRITE_FACTORY_TYPE {
    DWRITE_FACTORY_TYPE_SHARED = 0, DWRITE_FACTORY_TYPE_ISOLATED = 1,
} DWRITE_FACTORY_TYPE;

typedef enum DWRITE_FONT_WEIGHT {
    DWRITE_FONT_WEIGHT_NORMAL = 400, DWRITE_FONT_WEIGHT_SEMI_BOLD = 600, DWRITE_FONT_WEIGHT_BOLD = 700,
} DWRITE_FONT_WEIGHT;

typedef enum DWRITE_FONT_STYLE {
    DWRITE_FONT_STYLE_NORMAL = 0, DWRITE_FONT_STYLE_OBLIQUE = 1, DWRITE_FONT_STYLE_ITALIC = 2,
} DWRITE_FONT_STYLE;

typedef enum DWRITE_FONT_STRETCH {
    DWRITE_FONT_STRETCH_NORMAL = 5, DWRITE_FONT_STRETCH_CONDENSED = 4,
} DWRITE_FONT_STRETCH;

typedef enum DWRITE_TEXT_ALIGNMENT {
    DWRITE_TEXT_ALIGNMENT_LEADING = 0, DWRITE_TEXT_ALIGNMENT_CENTER = 1, DWRITE_TEXT_ALIGNMENT_TRAILING = 2,
} DWRITE_TEXT_ALIGNMENT;

typedef enum DWRITE_PARAGRAPH_ALIGNMENT {
    DWRITE_PARAGRAPH_ALIGNMENT_NEAR = 0, DWRITE_PARAGRAPH_ALIGNMENT_FAR = 1,
    DWRITE_PARAGRAPH_ALIGNMENT_CENTER = 2, DWRITE_PARAGRAPH_ALIGNMENT_JUSTIFIED = 3,
} DWRITE_PARAGRAPH_ALIGNMENT;

typedef enum DWRITE_WORD_WRAPPING {
    DWRITE_WORD_WRAPPING_WRAP = 0, DWRITE_WORD_WRAPPING_NO_WRAP = 1,
} DWRITE_WORD_WRAPPING;

typedef enum DWRITE_TRIMMING_GRANULARITY {
    DWRITE_TRIMMING_GRANULARITY_NONE = 0, DWRITE_TRIMMING_GRANULARITY_CHARACTER = 1, DWRITE_TRIMMING_GRANULARITY_WORD = 2,
} DWRITE_TRIMMING_GRANULARITY;

typedef struct DWRITE_TRIMMING {
    DWRITE_TRIMMING_GRANULARITY granularity; UINT32 delimiter; UINT32 delimiterCount;
} DWRITE_TRIMMING;

typedef struct DWRITE_TEXT_METRICS {
    FLOAT left; FLOAT top; FLOAT width; FLOAT widthIncludingTrailingWhitespace; FLOAT height;
    FLOAT layoutWidth; FLOAT layoutHeight; UINT32 maxBidiReorderingDepth; UINT32 lineCount;
} DWRITE_TEXT_METRICS;

struct IDWriteInlineObject : IUnknown {};

struct IDWriteTextFormat : IUnknown {
    virtual HRESULT SetTextAlignment(DWRITE_TEXT_ALIGNMENT textAlignment) { (void)textAlignment; return S_OK; }
    virtual HRESULT SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT paragraphAlignment) {
        (void)paragraphAlignment; return S_OK;
    }
    virtual HRESULT SetWordWrapping(DWRITE_WORD_WRAPPING wordWrapping) { (void)wordWrapping; return S_OK; }
    virtual HRESULT SetTrimming(const DWRITE_TRIMMING* trimmingOptions, IDWriteInlineObject* trimmingSign) {
        (void)trimmingOptions; (void)trimmingSign; return S_OK;
    }
};
struct IDWriteTextLayout : IDWriteTextFormat {
    virtual HRESULT GetMetrics(DWRITE_TEXT_METRICS* textMetrics) { (void)textMetrics; return E_NOTIMPL; }
};
struct IDWriteFontCollection : IUnknown {
    virtual HRESULT FindFamilyName(const WCHAR* familyName, UINT32* index, BOOL* exists) {
        (void)familyName; (void)index; (void)exists; return E_NOTIMPL;
    }
};

struct IDWriteFactory : IUnknown {
    virtual HRESULT CreateTextFormat(const WCHAR* localeCode, IDWriteFontCollection* fontCollection,
                                     DWRITE_FONT_WEIGHT fontWeight, DWRITE_FONT_STYLE fontStyle,
                                     DWRITE_FONT_STRETCH fontStretch, FLOAT fontSize,
                                     const WCHAR* localeName, IDWriteTextFormat** textFormat) {
        (void)localeCode; (void)fontCollection; (void)fontWeight; (void)fontStyle; (void)fontStretch;
        (void)fontSize; (void)localeName; (void)textFormat; return E_NOTIMPL;
    }
    virtual HRESULT GetSystemFontCollection(IDWriteFontCollection** fontCollection, BOOL checkForUpdates = FALSE) {
        (void)fontCollection; (void)checkForUpdates; return E_NOTIMPL;
    }
    virtual HRESULT CreateTextLayout(const WCHAR* string, UINT32 stringLength, IDWriteTextFormat* textFormat,
                                     FLOAT maxWidth, FLOAT maxHeight, IDWriteTextLayout** textLayout) {
        (void)string; (void)stringLength; (void)textFormat; (void)maxWidth; (void)maxHeight; (void)textLayout;
        return E_NOTIMPL;
    }
    virtual HRESULT CreateEllipsisTrimmingSign(IDWriteTextFormat* textFormat, IDWriteInlineObject** trimmingSign) {
        (void)textFormat; (void)trimmingSign; return E_NOTIMPL;
    }
};

inline HRESULT DWriteCreateFactory(DWRITE_FACTORY_TYPE factoryType, REFIID iid, IUnknown** factory) {
    (void)factoryType; (void)iid; (void)factory; return E_NOTIMPL;
}

FS_UUID(IDWriteFactory,    0xb859ee5a, 0xd838, 0x4b5b, 0xa2,0xe8,0x1a,0xdc,0x7d,0x93,0xdb,0x48)
FS_UUID(IDWriteTextFormat, 0x9c906818, 0x31d7, 0x4fd3, 0xa2,0x02,0xe3,0x2a,0x2e,0x33,0x6a,0xe9)
