// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include "WexTestClass.h"
#include "../../inc/consoletaeftemplates.hpp"
#include "../../../renderer/inc/RenderSettings.hpp"

#include "../Row.hpp"

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace Microsoft::Console::Render;

class TextAttributeTests
{
    TEST_CLASS(TextAttributeTests);
    TEST_CLASS_SETUP(ClassSetup);

    TEST_METHOD(TestRoundtripLegacy);
    TEST_METHOD(TestRoundtripMetaBits);
    TEST_METHOD(TestRoundtripExhaustive);
    TEST_METHOD(TestTextAttributeColorGetters);
    TEST_METHOD(TestReverseDefaultColors);
    TEST_METHOD(TestRoundtripDefaultColors);
    TEST_METHOD(TestIntenseAsBright);
    TEST_METHOD(DenseRowAttributeCapacity);
    TEST_METHOD(TestPackedColorAndMarkTags);
    TEST_METHOD(TestPackedMutations);
    TEST_METHOD(TestLegacyByteCodec);
    TEST_METHOD(TestPackedIndexedColorsConstantEvaluation);

    RenderSettings _renderSettings;
    const COLORREF _defaultFg = RGB(1, 2, 3);
    const COLORREF _defaultBg = RGB(4, 5, 6);
    const size_t _defaultFgIndex = TextColor::DEFAULT_FOREGROUND;
    const size_t _defaultBgIndex = TextColor::DEFAULT_BACKGROUND;
};

void TextAttributeTests::DenseRowAttributeCapacity()
{
    TextAttribute marked{ FOREGROUND_GREEN };
    marked.SetMarkAttributes(MarkKind::Output);
    marked.SetHyperlinkId(42);
    const TextAttribute other{ BACKGROUND_BLUE };

    for (const auto width : std::array<uint16_t, 2>{ 88, 100 })
    {
        RowAttributes row{ width, TextAttribute{} };
        const auto& runs = row.runs();
        const auto inlineData = runs.data();
        row.replace(0, width, TextAttribute{ FOREGROUND_RED });
        VERIFY_ARE_EQUAL(size_t{ 1 }, runs.size());
        VERIFY_ARE_EQUAL(size_t{ 2 }, runs.capacity());
        VERIFY_IS_TRUE(runs.data() == inlineData);

        std::vector<TextAttribute> expected(width);
        for (uint16_t x = 0; x < width; ++x)
        {
            const auto capacity = runs.capacity();
            const auto data = runs.data();
            expected[x] = x % 2 == 0 ? marked : other;
            row.replace(x, static_cast<uint16_t>(x + 1), expected[x]);
            if (runs.size() <= capacity)
            {
                VERIFY_ARE_EQUAL(capacity, runs.capacity());
                VERIFY_IS_TRUE(data == runs.data());
            }
            if (runs.size() == 3)
            {
                VERIFY_ARE_EQUAL(size_t{ 3 }, runs.capacity()); // First spill, not a row-wide reservation.
            }
        }

        VERIFY_ARE_EQUAL(static_cast<size_t>(width), runs.size());
        VERIFY_ARE_EQUAL(static_cast<size_t>(width), runs.capacity());
        VERIFY_IS_TRUE(std::equal(row.begin(), row.end(), expected.begin(), expected.end()));
        VERIFY_IS_TRUE(std::equal(row.rbegin(), row.rend(), expected.rbegin(), expected.rend()));
    }
}

bool TextAttributeTests::ClassSetup()
{
    _renderSettings.SetColorAlias(ColorAlias::DefaultForeground, _defaultFgIndex, _defaultFg);
    _renderSettings.SetColorAlias(ColorAlias::DefaultBackground, _defaultBgIndex, _defaultBg);
    return true;
}

void TextAttributeTests::TestPackedColorAndMarkTags()
{
    const TextColor colors[]{ TextColor{}, TextColor{ BYTE{ 15 }, false }, TextColor{ BYTE{ 15 }, true }, TextColor{ RGB(255, 128, 1) } };
    for (const auto foreground : colors)
    {
        for (const auto background : colors)
        {
            for (const auto underline : colors)
            {
                for (auto mark = 0; mark < 4; ++mark)
                {
                    TextAttribute attributes{ CharacterAttributes::All, foreground, background, 0xffff, underline };
                    attributes.SetMarkAttributes(static_cast<MarkKind>(mark));
                    VERIFY_ARE_EQUAL(foreground, attributes.GetForeground());
                    VERIFY_ARE_EQUAL(background, attributes.GetBackground());
                    VERIFY_ARE_EQUAL(underline, attributes.GetUnderlineColor());
                    VERIFY_ARE_EQUAL(static_cast<MarkKind>(mark), attributes.GetMarkAttributes());
                    VERIFY_ARE_EQUAL(CharacterAttributes::All, attributes.GetCharacterAttributes());
                    VERIFY_ARE_EQUAL(uint16_t{ 0xffff }, attributes.GetHyperlinkId());
                    TextAttribute decoded;
                    VERIFY_IS_TRUE(TextAttribute::FromLegacyBytes(attributes.ToLegacyBytes(), decoded));
                    VERIFY_ARE_EQUAL(attributes, decoded);
                    VERIFY_ARE_EQUAL(0, memcmp(&attributes, &decoded, sizeof(attributes)));
                }
            }
        }
    }

    TextAttribute index16;
    index16.SetIndexedBackground(1);
    auto index256 = index16;
    index256.SetIndexedBackground256(1);
    VERIFY_ARE_NOT_EQUAL(index16, index256);
    VERIFY_IS_FALSE(index16.HasIdenticalVisualRepresentationForBlankSpace(index256));
    index16.SetIndexedForeground(1);
    index256 = index16;
    index256.SetIndexedForeground256(1);
    VERIFY_IS_FALSE(index16.HasIdenticalVisualRepresentationForBlankSpace(index256, true));
}

void TextAttributeTests::TestPackedMutations()
{
    const TextColor foreground{ RGB(1, 128, 255) };
    const TextColor background{ BYTE{ 255 }, true };
    const TextColor underline{ RGB(255, 254, 253) };
    TextAttribute attributes{ CharacterAttributes::All, foreground, background, 0xffff, underline };
    attributes.SetMarkAttributes(MarkKind::Output);
    attributes.SetForeground(TextColor{});
    VERIFY_ARE_EQUAL(background, attributes.GetBackground());
    VERIFY_ARE_EQUAL(underline, attributes.GetUnderlineColor());
    VERIFY_ARE_EQUAL(MarkKind::Output, attributes.GetMarkAttributes());
    attributes.SetBackground(TextColor{ BYTE{ 15 }, false });
    attributes.SetUnderlineColor(TextColor{ BYTE{ 255 }, true });
    attributes.SetForeground(foreground);
    attributes.SetBackground(background);
    attributes.SetUnderlineColor(underline);
    auto expected = TextAttribute{ CharacterAttributes::All, foreground, background, 0xffff, underline };
    expected.SetMarkAttributes(MarkKind::Output);
    VERIFY_ARE_EQUAL(expected, attributes);

    attributes.SetDefaultRenditionAttributes();
    VERIFY_ARE_EQUAL(CharacterAttributes::Protected, attributes.GetCharacterAttributes());
    VERIFY_ARE_EQUAL(uint16_t{ 0xffff }, attributes.GetHyperlinkId());
    VERIFY_ARE_EQUAL(MarkKind::Output, attributes.GetMarkAttributes());
    attributes.SetStandardErase();
    VERIFY_ARE_EQUAL(TextAttribute(CharacterAttributes::Normal, foreground, background, 0, underline), attributes);
    attributes.SetDefaultForeground();
    attributes.SetDefaultBackground();
    attributes.SetDefaultUnderlineColor();
    VERIFY_ARE_EQUAL(TextAttribute{}, attributes);
}

void TextAttributeTests::TestLegacyByteCodec()
{
    const TextAttribute::LegacyBytes expected{
        0x55, 0xaa, 0xef, 0xbe,
        0x12, 0x34, 0x56, 3,
        0xfe, 0, 0, 2,
        0x78, 0x9a, 0xbc, 3,
        3, 0
    };
    TextAttribute attributes{ static_cast<CharacterAttributes>(0xaa55), TextColor{ RGB(0x12, 0x34, 0x56) },
                              TextColor{ BYTE{ 0xfe }, true }, 0xbeef, TextColor{ RGB(0x78, 0x9a, 0xbc) } };
    attributes.SetMarkAttributes(MarkKind::Output);
    VERIFY_IS_TRUE(expected == attributes.ToLegacyBytes());
    TextAttribute decoded;
    VERIFY_IS_TRUE(TextAttribute::FromLegacyBytes(expected, decoded));
    VERIFY_ARE_EQUAL(attributes, decoded);

    // Legal tags can carry arbitrary payload bytes in the legacy representation.
    // Do not normalize them: TextColor compares the entire value, not just its visible color.
    auto bytes = expected;
    bytes[7] = 0;
    bytes[11] = 1;
    bytes[9] = 0xff;
    bytes[10] = 0x80;
    bytes[15] = 2;
    VERIFY_IS_TRUE(TextAttribute::FromLegacyBytes(bytes, decoded));
    VERIFY_IS_TRUE(bytes == decoded.ToLegacyBytes());
    VERIFY_ARE_EQUAL(ColorType::IsDefault, decoded.GetForeground().GetType());
    VERIFY_ARE_EQUAL(RGB(0x12, 0x34, 0x56), decoded.GetForeground().GetRGB());
    VERIFY_ARE_EQUAL(ColorType::IsIndex16, decoded.GetBackground().GetType());
    VERIFY_ARE_EQUAL(BYTE{ 0xfe }, decoded.GetBackground().GetIndex());
    VERIFY_ARE_EQUAL(BYTE{ 0xff }, decoded.GetBackground().GetG());
    VERIFY_ARE_EQUAL(BYTE{ 0x80 }, decoded.GetBackground().GetB());

    for (const auto offset : { 7, 11, 15, 16, 17 })
    {
        auto invalid = expected;
        invalid[offset] = 0xff;
        const auto before = decoded;
        VERIFY_IS_FALSE(TextAttribute::FromLegacyBytes(invalid, decoded));
        VERIFY_ARE_EQUAL(before, decoded);
    }
}

void TextAttributeTests::TestPackedIndexedColorsConstantEvaluation()
{
    // Constant evaluation rejects reads of an inactive union member, so these only
    // compile if unpacking makes TextColor::_index active for both indexed types.
    constexpr auto unpackedIndexes = [](const TextColor color) {
        const TextAttribute attributes{ CharacterAttributes::Normal, color, color, 0, color };
        return std::array<BYTE, 3>{ attributes._foreground.Unpack(attributes._meta).GetIndex(),
                                    attributes._background.Unpack(attributes._meta >> 2).GetIndex(),
                                    attributes._underlineColor.Unpack(attributes._meta >> 4).GetIndex() };
    };
    static_assert(unpackedIndexes(TextColor{ BYTE{ 0x0c }, false }) == std::array<BYTE, 3>{ 0x0c, 0x0c, 0x0c });
    static_assert(unpackedIndexes(TextColor{ BYTE{ 0xfe }, true }) == std::array<BYTE, 3>{ 0xfe, 0xfe, 0xfe });

    // FromLegacyBytes stores an arbitrary payload under an indexed tag; keep all of it.
    constexpr auto unpackedPayload = [](const ColorType type) {
        TextAttribute attributes;
        attributes._foreground = TextColor{ RGB(0x91, 0x23, 0x45) };
        attributes._meta = static_cast<uint8_t>(type);
        const auto color = attributes._foreground.Unpack(attributes._meta);
        return std::array<BYTE, 3>{ color.GetIndex(), color.GetG(), color.GetB() };
    };
    static_assert(unpackedPayload(ColorType::IsIndex16) == std::array<BYTE, 3>{ 0x91, 0x23, 0x45 });
    static_assert(unpackedPayload(ColorType::IsIndex256) == std::array<BYTE, 3>{ 0x91, 0x23, 0x45 });
}

void TextAttributeTests::TestRoundtripLegacy()
{
    WORD expectedLegacy = FOREGROUND_BLUE | BACKGROUND_RED;
    WORD bgOnly = expectedLegacy & BG_ATTRS;
    WORD bgShifted = bgOnly >> 4;
    auto bgByte = (BYTE)(bgShifted);

    VERIFY_ARE_EQUAL(FOREGROUND_RED, bgByte);

    auto attr = TextAttribute(expectedLegacy);

    VERIFY_IS_TRUE(attr.IsLegacy());
    VERIFY_ARE_EQUAL(expectedLegacy, attr.GetLegacyAttributes());
}

void TextAttributeTests::TestRoundtripMetaBits()
{
    WORD metaFlags[] = {
        COMMON_LVB_GRID_HORIZONTAL,
        COMMON_LVB_GRID_LVERTICAL,
        COMMON_LVB_GRID_RVERTICAL,
        COMMON_LVB_REVERSE_VIDEO,
        COMMON_LVB_UNDERSCORE
    };

    for (auto i = 0; i < ARRAYSIZE(metaFlags); ++i)
    {
        auto flag = metaFlags[i];
        WORD expectedLegacy = FOREGROUND_BLUE | BACKGROUND_RED | flag;
        WORD metaOnly = expectedLegacy & META_ATTRS;
        VERIFY_ARE_EQUAL(flag, metaOnly);

        auto attr = TextAttribute(expectedLegacy);
        VERIFY_IS_TRUE(attr.IsLegacy());
        VERIFY_ARE_EQUAL(expectedLegacy, attr.GetLegacyAttributes());
        VERIFY_ARE_EQUAL(flag, static_cast<WORD>(attr._attrs));
    }
}

void TextAttributeTests::TestRoundtripExhaustive()
{
    WORD allAttrs = (META_ATTRS | FG_ATTRS | BG_ATTRS);
    // This test covers some 0xdfff test cases, printing out Verify: IsTrue for
    //      each takes a lot longer than checking.
    // Only VERIFY if the comparison actually fails to speed up the test.
    Log::Comment(L"This test will check each possible legacy attribute to make "
                 "sure it roundtrips through the creation of a text attribute.");
    Log::Comment(L"It will only log if it fails.");
    for (WORD wLegacy = 0; wLegacy < allAttrs; wLegacy++)
    {
        // 0x2000 is not an actual meta attribute
        // COMMON_LVB_TRAILING_BYTE and COMMON_LVB_TRAILING_BYTE are no longer
        //      stored in the TextAttributes, they're stored in the CharRow
        if (WI_IsFlagSet(wLegacy, 0x2000) ||
            WI_IsFlagSet(wLegacy, COMMON_LVB_LEADING_BYTE) ||
            WI_IsFlagSet(wLegacy, COMMON_LVB_TRAILING_BYTE))
        {
            continue;
        }

        auto attr = TextAttribute(wLegacy);

        if (wLegacy != attr.GetLegacyAttributes())
        {
            Log::Comment(NoThrowString().Format(
                L"Failed on wLegacy=0x%x", wLegacy));
            VERIFY_ARE_EQUAL(wLegacy, attr.GetLegacyAttributes());
        }
    }
}

void TextAttributeTests::TestTextAttributeColorGetters()
{
    const auto& colorTable = _renderSettings.GetColorTable();
    const auto red = RGB(255, 0, 0);
    const auto faintRed = RGB(127, 0, 0);
    const auto green = RGB(0, 255, 0);
    TextAttribute attr(red, green);

    // verify that calculated foreground/background are the same as the direct
    //      values when reverse video is not set
    VERIFY_IS_FALSE(attr.IsReverseVideo());

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(red, green), _renderSettings.GetAttributeColors(attr));

    // with reverse video set, calculated foreground/background values should be
    //      switched while getters stay the same
    attr.SetReverseVideo(true);

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(green, red), _renderSettings.GetAttributeColors(attr));

    // reset the reverse video
    attr.SetReverseVideo(false);

    // with faint set, the calculated foreground value should be fainter
    //      while the background and getters stay the same
    attr.SetFaint(true);

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(faintRed, green), _renderSettings.GetAttributeColors(attr));

    // with reverse video set, calculated foreground/background values should be
    //      switched, and the background fainter, while getters stay the same
    attr.SetReverseVideo(true);

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(green, faintRed), _renderSettings.GetAttributeColors(attr));

    // reset the reverse video and faint attributes
    attr.SetReverseVideo(false);
    attr.SetFaint(false);

    // with invisible set, the calculated foreground value should match the
    //       background, while getters stay the same
    attr.SetInvisible(true);

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(green, green), _renderSettings.GetAttributeColors(attr));

    // with reverse video set, the calculated background value should match
    //      the foreground, while getters stay the same
    attr.SetReverseVideo(true);

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(red, red), _renderSettings.GetAttributeColors(attr));
}

void TextAttributeTests::TestReverseDefaultColors()
{
    const auto& colorTable = _renderSettings.GetColorTable();
    const auto red = RGB(255, 0, 0);
    const auto green = RGB(0, 255, 0);
    TextAttribute attr{};

    // verify that calculated foreground/background are the same as the direct
    //      values when reverse video is not set
    VERIFY_IS_FALSE(attr.IsReverseVideo());

    VERIFY_ARE_EQUAL(_defaultFg, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(_defaultBg, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, _defaultBg), _renderSettings.GetAttributeColors(attr));

    // with reverse video set, calculated foreground/background values should be
    //      switched while getters stay the same
    attr.SetReverseVideo(true);
    VERIFY_IS_TRUE(attr.IsReverseVideo());

    VERIFY_ARE_EQUAL(_defaultFg, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(_defaultBg, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(_defaultBg, _defaultFg), _renderSettings.GetAttributeColors(attr));

    attr.SetForeground(red);
    VERIFY_IS_TRUE(attr.IsReverseVideo());

    VERIFY_ARE_EQUAL(red, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(_defaultBg, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(_defaultBg, red), _renderSettings.GetAttributeColors(attr));

    attr.Invert();
    VERIFY_IS_FALSE(attr.IsReverseVideo());
    attr.SetDefaultForeground();
    attr.SetBackground(green);

    VERIFY_ARE_EQUAL(_defaultFg, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(green, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, green), _renderSettings.GetAttributeColors(attr));
}

void TextAttributeTests::TestRoundtripDefaultColors()
{
    // Set the legacy default colors to yellow on blue.
    const BYTE fgLegacyDefault = FOREGROUND_RED;
    const BYTE bgLegacyDefault = BACKGROUND_BLUE;
    TextAttribute::SetLegacyDefaultAttributes(fgLegacyDefault | bgLegacyDefault);

    WORD legacyAttribute;
    TextAttribute textAttribute;

    Log::Comment(L"Foreground legacy default index should map to default text color.");
    legacyAttribute = fgLegacyDefault | BACKGROUND_GREEN;
    textAttribute.SetDefaultForeground();
    textAttribute.SetIndexedBackground256(TextColor::DARK_GREEN);
    VERIFY_ARE_EQUAL(textAttribute, TextAttribute{ legacyAttribute });

    Log::Comment(L"Default foreground text color should map back to legacy default index.");
    VERIFY_ARE_EQUAL(legacyAttribute, textAttribute.GetLegacyAttributes());

    Log::Comment(L"Background legacy default index should map to default text color.");
    legacyAttribute = FOREGROUND_GREEN | bgLegacyDefault;
    textAttribute.SetIndexedForeground256(TextColor::DARK_GREEN);
    textAttribute.SetDefaultBackground();
    VERIFY_ARE_EQUAL(textAttribute, TextAttribute{ legacyAttribute });

    Log::Comment(L"Default background text color should map back to legacy default index.");
    VERIFY_ARE_EQUAL(legacyAttribute, textAttribute.GetLegacyAttributes());

    Log::Comment(L"Foreground and background legacy defaults should map to default text colors.");
    legacyAttribute = fgLegacyDefault | bgLegacyDefault;
    textAttribute.SetDefaultForeground();
    textAttribute.SetDefaultBackground();
    VERIFY_ARE_EQUAL(textAttribute, TextAttribute{ legacyAttribute });

    Log::Comment(L"Default foreground and background text colors should map back to legacy defaults.");
    VERIFY_ARE_EQUAL(legacyAttribute, textAttribute.GetLegacyAttributes());

    // Reset the legacy default colors to white on black.
    TextAttribute::SetLegacyDefaultAttributes(FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE);
}

void TextAttributeTests::TestIntenseAsBright()
{
    const auto& colorTable = _renderSettings.GetColorTable();
    const auto darkBlack = til::at(colorTable, 0);
    const auto brightBlack = til::at(colorTable, 8);
    const auto darkGreen = til::at(colorTable, 2);

    TextAttribute attr{};

    // verify that calculated foreground/background are the same as the direct
    //      values when not intense
    VERIFY_IS_FALSE(attr.IsIntense());

    VERIFY_ARE_EQUAL(_defaultFg, attr.GetForeground().GetColor(colorTable, _defaultFgIndex));
    VERIFY_ARE_EQUAL(_defaultBg, attr.GetBackground().GetColor(colorTable, _defaultBgIndex));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, _defaultBg), _renderSettings.GetAttributeColors(attr));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, _defaultBg), _renderSettings.GetAttributeColors(attr));

    // with intense set, calculated foreground/background values shouldn't change for the default colors.
    attr.SetIntense(true);
    VERIFY_IS_TRUE(attr.IsIntense());
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, _defaultBg), _renderSettings.GetAttributeColors(attr));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(_defaultFg, _defaultBg), _renderSettings.GetAttributeColors(attr));

    attr.SetIndexedForeground(TextColor::DARK_BLACK);
    VERIFY_IS_TRUE(attr.IsIntense());

    Log::Comment(L"Foreground should be bright black when intense is bright is enabled");
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(brightBlack, _defaultBg), _renderSettings.GetAttributeColors(attr));

    Log::Comment(L"Foreground should be dark black when intense is bright is disabled");
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(darkBlack, _defaultBg), _renderSettings.GetAttributeColors(attr));

    attr.SetIndexedBackground(TextColor::DARK_GREEN);
    VERIFY_IS_TRUE(attr.IsIntense());

    Log::Comment(L"background should be unaffected by 'intense is bright'");
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(brightBlack, darkGreen), _renderSettings.GetAttributeColors(attr));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(darkBlack, darkGreen), _renderSettings.GetAttributeColors(attr));

    attr.SetIntense(false);
    VERIFY_IS_FALSE(attr.IsIntense());
    Log::Comment(L"when not intense, 'intense is bright' changes nothing");
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(darkBlack, darkGreen), _renderSettings.GetAttributeColors(attr));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(darkBlack, darkGreen), _renderSettings.GetAttributeColors(attr));

    Log::Comment(L"When set to a bright color, and intense, 'intense is bright' changes nothing");
    attr.SetIntense(true);
    attr.SetIndexedForeground(TextColor::BRIGHT_BLACK);
    VERIFY_IS_TRUE(attr.IsIntense());
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
    VERIFY_ARE_EQUAL(std::make_pair(brightBlack, darkGreen), _renderSettings.GetAttributeColors(attr));
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, false);
    VERIFY_ARE_EQUAL(std::make_pair(brightBlack, darkGreen), _renderSettings.GetAttributeColors(attr));

    // Restore the default IntenseIsBright mode.
    _renderSettings.SetRenderMode(RenderSettings::Mode::IntenseIsBright, true);
}
