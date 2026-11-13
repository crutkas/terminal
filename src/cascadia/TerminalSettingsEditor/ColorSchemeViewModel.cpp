// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "ColorSchemeViewModel.h"
#include "ColorSchemeViewModel.g.cpp"

#include "..\WinRTUtils\inc\Utils.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    ColorSchemeViewModel::ColorSchemeViewModel(const Model::ColorScheme scheme, const Editor::ColorSchemesPageViewModel parentPageVM, const Model::CascadiaSettings& settings) :
        _scheme{ scheme },
        _settings{ settings },
        _NonBrightColorTable{ single_threaded_observable_vector<Editor::ColorTableEntry>() },
        _BrightColorTable{ single_threaded_observable_vector<Editor::ColorTableEntry>() },
        _parentPageVM{ parentPageVM }
    {
        _Name = scheme.Name();

        for (uint8_t i = 0; i < ColorTableSize; ++i)
        {
            til::color currentColor{ scheme.Table()[i] };
            const auto& entry{ winrt::make<ColorTableEntry>(i, currentColor) };
            entry.PropertyChanged({ get_weak(), &ColorSchemeViewModel::_ColorEntryChangedHandler });
            if (i < ColorTableDivider)
            {
                _NonBrightColorTable.Append(entry);
            }
            else
            {
                _BrightColorTable.Append(entry);
            }
        }

        _ForegroundColor = winrt::make<ColorTableEntry>(ForegroundColorTag, til::color(scheme.Foreground()));
        _BackgroundColor = winrt::make<ColorTableEntry>(BackgroundColorTag, til::color(scheme.Background()));
        _CursorColor = winrt::make<ColorTableEntry>(CursorColorTag, til::color(scheme.CursorColor()));
        _SelectionBackgroundColor = winrt::make<ColorTableEntry>(SelectionBackgroundColorTag, til::color(scheme.SelectionBackground()));

        _ForegroundColor.PropertyChanged({ get_weak(), &ColorSchemeViewModel::_ColorEntryChangedHandler });
        _BackgroundColor.PropertyChanged({ get_weak(), &ColorSchemeViewModel::_ColorEntryChangedHandler });
        _CursorColor.PropertyChanged({ get_weak(), &ColorSchemeViewModel::_ColorEntryChangedHandler });
        _SelectionBackgroundColor.PropertyChanged({ get_weak(), &ColorSchemeViewModel::_ColorEntryChangedHandler });
    }

    winrt::hstring ColorSchemeViewModel::Name()
    {
        return _Name;
    }

    // This is used in the ComboBox and ListView.
    // It's the only way to expose the name of the inner UI item so the ComboBox can do quick search
    //  and screen readers can read the item out loud.
    winrt::hstring ColorSchemeViewModel::ToString()
    {
        if (IsDefaultScheme())
        {
            return til::hstring_format(FMT_COMPILE(L"{} ({})"), Name(), RS_(L"ColorScheme_DefaultTag/Text"));
        }
        return Name();
    }

    bool ColorSchemeViewModel::IsDefaultScheme()
    {
        const auto defaultAppearance = _settings.ProfileDefaults().DefaultAppearance();
        return defaultAppearance.LightColorSchemeName() == defaultAppearance.DarkColorSchemeName() &&
               _Name == defaultAppearance.LightColorSchemeName();
    }

    void ColorSchemeViewModel::RefreshIsDefault()
    {
        _NotifyChanges(L"IsDefaultScheme", L"IsInUse");
    }

    // A scheme is "in use" when any profile (or the profile defaults) picks it
    // for either its dark or light appearance.
    bool ColorSchemeViewModel::IsInUse()
    {
        const auto uses = [&](const Model::Profile& profile) {
            if (!profile)
            {
                return false;
            }
            const auto appearance = profile.DefaultAppearance();
            return appearance.DarkColorSchemeName() == _Name || appearance.LightColorSchemeName() == _Name;
        };
        if (uses(_settings.ProfileDefaults()))
        {
            return true;
        }
        for (const auto& profile : _settings.AllProfiles())
        {
            if (!profile.Deleted() && uses(profile))
            {
                return true;
            }
        }
        return false;
    }

    bool ColorSchemeViewModel::IsDark()
    {
        const auto c = BackgroundColor().Color();
        return (0.299 * c.R + 0.587 * c.G + 0.114 * c.B) < 128.0;
    }

    winrt::Microsoft::UI::Xaml::Media::Brush ColorSchemeViewModel::BrushAt(uint32_t index)
    {
        return winrt::Microsoft::UI::Xaml::Media::SolidColorBrush{ ColorEntryAt(index).Color() };
    }

    bool ColorSchemeViewModel::IsEditable() const
    {
        return _scheme.Origin() == Model::OriginTag::User;
    }

    bool ColorSchemeViewModel::RequestRename(winrt::hstring newName)
    {
        if (const auto parentPageVM{ _parentPageVM.get() })
        {
            return parentPageVM.RequestRenameCurrentScheme(newName);
        }
        return false;
    }

    void ColorSchemeViewModel::Name(winrt::hstring newName)
    {
        _scheme.Name(newName);
        _Name = newName;
    }

    void ColorSchemeViewModel::_ColorEntryChangedHandler(const IInspectable& sender, const PropertyChangedEventArgs& args)
    {
        if (const auto entry{ sender.try_as<ColorTableEntry>() })
        {
            if (args.PropertyName() == L"Color")
            {
                const til::color newColor{ entry->Color() };
                if (const auto& tag{ entry->Tag() })
                {
                    if (const auto index{ tag.try_as<uint8_t>() })
                    {
                        _scheme.SetColorTableEntry(*index, newColor);
                    }
                    else if (const auto stringTag{ tag.try_as<hstring>() })
                    {
                        if (stringTag == ForegroundColorTag)
                        {
                            _scheme.Foreground(newColor);
                        }
                        else if (stringTag == BackgroundColorTag)
                        {
                            _scheme.Background(newColor);
                        }
                        else if (stringTag == CursorColorTag)
                        {
                            _scheme.CursorColor(newColor);
                        }
                        else if (stringTag == SelectionBackgroundColorTag)
                        {
                            _scheme.SelectionBackground(newColor);
                        }
                    }
                }
            }
        }
    }

    void ColorSchemeViewModel::Duplicate_Click(const IInspectable& /*sender*/, const Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        if (const auto parentPageVM{ _parentPageVM.get() })
        {
            return parentPageVM.RequestDuplicateCurrentScheme();
        }
    }

    void ColorSchemeViewModel::DeleteConfirmation_Click(const IInspectable& /*sender*/, const Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        if (const auto parentPageVM{ _parentPageVM.get() })
        {
            return parentPageVM.RequestDeleteCurrentScheme();
        }
    }

    void ColorSchemeViewModel::SetAsDefault_Click(const IInspectable& /*sender*/, const Microsoft::UI::Xaml::RoutedEventArgs& /*e*/)
    {
        if (const auto parentPageVM{ _parentPageVM.get() })
        {
            return parentPageVM.RequestSetSelectedSchemeAsDefault();
        }
    }

    Editor::ColorTableEntry ColorSchemeViewModel::ColorEntryAt(uint32_t index)
    {
        if (index < ColorTableDivider)
        {
            return _NonBrightColorTable.GetAt(index);
        }
        else
        {
            return _BrightColorTable.GetAt(index - ColorTableDivider);
        }
    }

    ColorTableEntry::ColorTableEntry(uint8_t index, winrt::Windows::UI::Color color)
    {
        static const std::array<hstring, 16> TableColorNames = {
            RS_(L"ColorScheme_Black/Text"),
            RS_(L"ColorScheme_Red/Text"),
            RS_(L"ColorScheme_Green/Text"),
            RS_(L"ColorScheme_Yellow/Text"),
            RS_(L"ColorScheme_Blue/Text"),
            RS_(L"ColorScheme_Purple/Text"),
            RS_(L"ColorScheme_Cyan/Text"),
            RS_(L"ColorScheme_White/Text"),
            RS_(L"ColorScheme_BrightBlack/Text"),
            RS_(L"ColorScheme_BrightRed/Text"),
            RS_(L"ColorScheme_BrightGreen/Text"),
            RS_(L"ColorScheme_BrightYellow/Text"),
            RS_(L"ColorScheme_BrightBlue/Text"),
            RS_(L"ColorScheme_BrightPurple/Text"),
            RS_(L"ColorScheme_BrightCyan/Text"),
            RS_(L"ColorScheme_BrightWhite/Text")
        };

        Name(TableColorNames[index]);
        Tag(winrt::box_value<uint8_t>(index));
        Color(color);

        PropertyChanged({ get_weak(), &ColorTableEntry::_PropertyChangedHandler });
    }

    ColorTableEntry::ColorTableEntry(std::wstring_view tag, winrt::Windows::UI::Color color)
    {
        Name(LocalizedNameForEnumName(L"ColorScheme_", tag, L"Text"));
        Tag(winrt::box_value(tag));
        Color(color);

        PropertyChanged({ get_weak(), &ColorTableEntry::_PropertyChangedHandler });
    }

    void ColorTableEntry::_PropertyChangedHandler(const IInspectable& /*sender*/, const PropertyChangedEventArgs& args)
    {
        const auto propertyName{ args.PropertyName() };
        if (propertyName == L"Color" || propertyName == L"Name")
        {
            PropertyChanged.raise(*this, PropertyChangedEventArgs{ L"AccessibleName" });
        }
    }

}
