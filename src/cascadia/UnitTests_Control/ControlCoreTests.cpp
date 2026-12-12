// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>
#include "../TerminalControl/EventArgs.h"
#include "../TerminalControl/ControlCore.h"
#include "../TerminalControl/XamlUiaTextRange.h"
#include "MockControlSettings.h"
#include "MockConnection.h"
#include "../../inc/TestUtils.h"

using namespace Microsoft::Console;
using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace WEX::Common;

using namespace winrt;
using namespace winrt::Microsoft::Terminal;

namespace ControlUnitTests
{
    class ControlCoreTests
    {
        BEGIN_TEST_CLASS(ControlCoreTests)
            TEST_CLASS_PROPERTY(L"TestTimeout", L"0:0:10") // 10s timeout
        END_TEST_CLASS()

        TEST_METHOD(ComPtrSettings);
        TEST_METHOD(InstantiateCore);
        TEST_METHOD(TestInitialize);
        TEST_METHOD(TestAdjustAcrylic);

        TEST_METHOD(TestFreeAfterClose);

        TEST_METHOD(TestFontInitializedInCtor);

        TEST_METHOD(TestClearScrollback);
        TEST_METHOD(TestClearScreen);
        TEST_METHOD(TestClearAll);
        TEST_METHOD(TestReadEntireBuffer);
        TEST_METHOD(TestProjectedFindText);
        TEST_METHOD(TestProjectedFindTextBounds);
        TEST_METHOD(TestFindTextAtBufferEnd);
        TEST_METHOD(TestFindTextAcrossHardBreak);
        TEST_METHOD(TestFindTextDirection);
        TEST_METHOD(TestFindTextClippedRange);

        TEST_METHOD(TestSelectCommandSimple);
        TEST_METHOD(TestSelectOutputSimple);
        TEST_METHOD(TestCommandContext);
        TEST_METHOD(TestCommandContextWithPwshGhostText);

        TEST_METHOD(TestSelectOutputScrolling);
        TEST_METHOD(TestSelectOutputExactWrap);

        TEST_METHOD(TestSimpleClickSelection);

        TEST_METHOD(TestScrollPositionChangedIsThrottled);
        TEST_METHOD(TestUserScrollPositionChangedIsThrottled);
        TEST_METHOD(TestScrollToMarkRaisesVisibleViewport);
        TEST_METHOD(TestIdleColorSchemeReplyIsSentWithoutOutput);

        TEST_CLASS_SETUP(ModuleSetup)
        {
            winrt::init_apartment(winrt::apartment_type::single_threaded);

            return true;
        }
        TEST_CLASS_CLEANUP(ClassCleanup)
        {
            winrt::uninit_apartment();
            return true;
        }

        std::tuple<winrt::com_ptr<MockControlSettings>, winrt::com_ptr<MockConnection>> _createSettingsAndConnection()
        {
            Log::Comment(L"Create settings object");
            auto settings = winrt::make_self<MockControlSettings>();
            VERIFY_IS_NOT_NULL(settings);

            Log::Comment(L"Create connection object");
            auto conn = winrt::make_self<MockConnection>();
            VERIFY_IS_NOT_NULL(conn);

            return { settings, conn };
        }

        winrt::com_ptr<Control::implementation::ControlCore> createCore(Control::IControlSettings settings,
                                                                        TerminalConnection::ITerminalConnection conn)
        {
            Log::Comment(L"Create ControlCore object");

            auto core = winrt::make_self<Control::implementation::ControlCore>(settings, settings, conn);
            core->_inUnitTests = true;
            return core;
        }

        void _standardInit(winrt::com_ptr<Control::implementation::ControlCore> core)
        {
            // "Consolas" ends up with an actual size of 9x19 at 96DPI. So
            // let's just arbitrarily start with a 270x380px (30x20 chars) window
            core->Initialize(270, 380, 1.0);
#ifndef NDEBUG
            core->_terminal->_suppressLockChecks = true;
#endif
            VERIFY_IS_TRUE(core->_initializedTerminal);
            VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        }
    };

    void ControlCoreTests::ComPtrSettings()
    {
        Log::Comment(L"Just make sure we can instantiate a settings obj in a com_ptr");
        auto settings = winrt::make_self<MockControlSettings>();

        Log::Comment(L"Verify literally any setting, it doesn't matter");
        VERIFY_ARE_EQUAL(DEFAULT_FOREGROUND, settings->DefaultForeground());
    }

    void ControlCoreTests::InstantiateCore()
    {
        auto [settings, conn] = _createSettingsAndConnection();

        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
    }

    void ControlCoreTests::TestInitialize()
    {
        auto [settings, conn] = _createSettingsAndConnection();

        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);

        VERIFY_IS_FALSE(core->_initializedTerminal);
        // "Consolas" ends up with an actual size of 9x19 at 96DPI. So
        // let's just arbitrarily start with a 270x380px (30x20 chars) window
        core->Initialize(270, 380, 1.0);
#ifndef NDEBUG
        core->_terminal->_suppressLockChecks = true;
#endif
        VERIFY_IS_TRUE(core->_initializedTerminal);
        VERIFY_ARE_EQUAL(30, core->_terminal->GetViewport().Width());
    }

    void ControlCoreTests::TestAdjustAcrylic()
    {
        auto [settings, conn] = _createSettingsAndConnection();

        settings->UseAcrylic(true);
        settings->Opacity(0.5f);

        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);

        // A callback to make sure that we're raising TransparencyChanged events
        auto expectedOpacity = 0.5f;
        auto opacityCallback = [&](auto&&, Control::TransparencyChangedEventArgs args) mutable {
            VERIFY_ARE_EQUAL(expectedOpacity, args.Opacity());
            VERIFY_ARE_EQUAL(expectedOpacity, core->Opacity());
            // The Settings object's opacity shouldn't be changed
            VERIFY_ARE_EQUAL(0.5f, settings->Opacity());

            if (expectedOpacity < 1.0f)
            {
                VERIFY_IS_TRUE(settings->UseAcrylic());
                VERIFY_IS_TRUE(core->_settings.UseAcrylic());
            }

            // GH#603: Adjusting opacity shouldn't change whether or not we
            // requested acrylic.

            auto expectedUseAcrylic = expectedOpacity < 1.0f;
            VERIFY_IS_TRUE(core->_settings.UseAcrylic());
            VERIFY_ARE_EQUAL(expectedUseAcrylic, core->UseAcrylic());
        };
        core->TransparencyChanged(opacityCallback);

        VERIFY_IS_FALSE(core->_initializedTerminal);
        // "Cascadia Mono" ends up with an actual size of 9x19 at 96DPI. So
        // let's just arbitrarily start with a 270x380px (30x20 chars) window
        core->Initialize(270, 380, 1.0);
        VERIFY_IS_TRUE(core->_initializedTerminal);

        Log::Comment(L"Increasing opacity till fully opaque");
        expectedOpacity += 0.1f; // = 0.6;
        core->AdjustOpacity(0.1f);
        expectedOpacity += 0.1f; // = 0.7;
        core->AdjustOpacity(0.1f);
        expectedOpacity += 0.1f; // = 0.8;
        core->AdjustOpacity(0.1f);
        expectedOpacity += 0.1f; // = 0.9;
        core->AdjustOpacity(0.1f);
        expectedOpacity += 0.1f; // = 1.0;
        // cast to float because floating point numbers are mean
        VERIFY_ARE_EQUAL(1.0f, expectedOpacity);
        core->AdjustOpacity(0.1f);

        Log::Comment(L"Increasing opacity more doesn't actually change it to be >1.0");

        expectedOpacity = 1.0f;
        core->AdjustOpacity(0.1f);

        Log::Comment(L"Decrease opacity");
        expectedOpacity -= 0.25f; // = 0.75;
        core->AdjustOpacity(-0.25f);
        expectedOpacity -= 0.25f; // = 0.5;
        core->AdjustOpacity(-0.25f);
        expectedOpacity -= 0.25f; // = 0.25;
        core->AdjustOpacity(-0.25f);
        expectedOpacity -= 0.25f; // = 0.05;
        // cast to float because floating point numbers are mean
        VERIFY_ARE_EQUAL(0.0f, expectedOpacity);
        core->AdjustOpacity(-0.25f);

        Log::Comment(L"Decreasing opacity more doesn't actually change it to be < 0");
        expectedOpacity = 0.0f;
        core->AdjustOpacity(-0.25f);
    }

    void ControlCoreTests::TestFreeAfterClose()
    {
        {
            auto [settings, conn] = _createSettingsAndConnection();

            auto core = createCore(*settings, *conn);
            VERIFY_IS_NOT_NULL(core);

            Log::Comment(L"Close the Core, like a TermControl would");
            core->Close();
        }

        VERIFY_IS_TRUE(true, L"Make sure that the test didn't crash when the core when out of scope");
    }

    void ControlCoreTests::TestFontInitializedInCtor()
    {
        // This is to catch a dumb programming mistake I made while working on
        // the core/control split. We want the font initialized in the ctor,
        // before we even get to Core::Initialize.

        auto [settings, conn] = _createSettingsAndConnection();

        // Make sure to use something dumb like "Impact" as a font name here so
        // that you don't default to Cascadia*
        settings->FontFace(L"Impact");

        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);

        VERIFY_ARE_EQUAL(L"Impact", std::wstring_view{ core->_desiredFont.GetFaceName() });
    }

    void ControlCoreTests::TestClearScrollback()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print 40 rows of 'Foo', and a single row of 'Bar' "
                     L"(leaving the cursor after 'Bar')");
        for (auto i = 0; i < 40; ++i)
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"Foo\r\n"));
        }
        conn->WriteInput(winrt_wstring_to_array_view(L"Bar"));

        // We printed that 40 times, but the final \r\n bumped the view down one MORE row.
        Log::Comment(L"Check the buffer viewport before the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(21, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(41, core->BufferHeight());

        Log::Comment(L"Clear the buffer");
        core->ClearBuffer(Control::ClearBufferType::Scrollback);

        Log::Comment(L"Check the buffer after the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(0, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(20, core->BufferHeight());

        // In this test, we can't actually check if we cleared the buffer
        // contents. ConPTY will handle the actual clearing of the buffer
        // contents. We can only ensure that the viewport moved when we did a
        // clear scrollback.
    }
    void ControlCoreTests::TestClearScreen()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print 40 rows of 'Foo', and a single row of 'Bar' "
                     L"(leaving the cursor after 'Bar')");
        for (auto i = 0; i < 40; ++i)
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"Foo\r\n"));
        }
        conn->WriteInput(winrt_wstring_to_array_view(L"Bar"));

        // We printed that 40 times, but the final \r\n bumped the view down one MORE row.
        Log::Comment(L"Check the buffer viewport before the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(21, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(41, core->BufferHeight());

        Log::Comment(L"Clear the buffer");
        core->ClearBuffer(Control::ClearBufferType::Screen);

        Log::Comment(L"Check the buffer after the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(21, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(41, core->BufferHeight());

        // In this test, we can't actually check if we cleared the buffer
        // contents. ConPTY will handle the actual clearing of the buffer
        // contents. We can only ensure that the viewport moved when we did a
        // clear scrollback.
    }
    void ControlCoreTests::TestClearAll()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print 40 rows of 'Foo', and a single row of 'Bar' "
                     L"(leaving the cursor after 'Bar')");
        for (auto i = 0; i < 40; ++i)
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"Foo\r\n"));
        }
        conn->WriteInput(winrt_wstring_to_array_view(L"Bar"));

        // We printed that 40 times, but the final \r\n bumped the view down one MORE row.
        Log::Comment(L"Check the buffer viewport before the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(21, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(41, core->BufferHeight());

        Log::Comment(L"Clear the buffer");
        core->ClearBuffer(Control::ClearBufferType::All);

        Log::Comment(L"Check the buffer after the clear");
        VERIFY_ARE_EQUAL(20, core->_terminal->GetViewport().Height());
        VERIFY_ARE_EQUAL(0, core->ScrollOffset());
        VERIFY_ARE_EQUAL(20, core->ViewportSize().Height);
        VERIFY_ARE_EQUAL(20, core->BufferHeight());

        // In this test, we can't actually check if we cleared the buffer
        // contents. ConPTY will handle the actual clearing of the buffer
        // contents. We can only ensure that the viewport moved when we did a
        // clear scrollback.
    }

    void ControlCoreTests::TestReadEntireBuffer()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n"));

        Log::Comment(L"Check the buffer contents");
        VERIFY_ARE_EQUAL(L"This is some text\r\nwith varying amounts\r\nof whitespace\r\n",
                         core->ReadEntireBuffer());
    }

    void ControlCoreTests::TestProjectedFindText()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        _standardInit(core);
        conn->WriteInput(winrt_wstring_to_array_view(L"before needle after\r\n"));

        // Text search does not need a XAML element or screen geometry.
        ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
        THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));

        wil::com_ptr<::ITextRangeProvider> nativeRange;
        THROW_IF_FAILED(provider->get_DocumentRange(nativeRange.put()));
        const auto documentRange = winrt::make<Control::implementation::XamlUiaTextRange>(nativeRange.get(), nullptr);
        static_cast<void>(nativeRange.detach()); // the wrapper owns it now

        // The native provider reports a miss as S_OK and no range.
        {
            wil::com_ptr<::ITextRangeProvider> nativeDocument, nativeHit;
            THROW_IF_FAILED(provider->get_DocumentRange(nativeDocument.put()));
            const auto query = wil::make_bstr(L"missing");
            VERIFY_SUCCEEDED(nativeDocument->FindText(query.get(), FALSE, FALSE, nativeHit.put()));
            VERIFY_IS_NULL(nativeHit.get());
        }

        // A miss must come back as a null range, not a wrapper around a null provider.
        VERIFY_IS_FALSE(static_cast<bool>(documentRange.FindText(L"missing", false, false)));

        const auto match = documentRange.FindText(L"needle", false, false);
        VERIFY_IS_TRUE(static_cast<bool>(match));
        VERIFY_ARE_EQUAL(L"needle", match.GetText(-1));

        const auto backward = documentRange.FindText(L"needle", true, false);
        VERIFY_IS_TRUE(static_cast<bool>(backward));
        VERIFY_ARE_EQUAL(L"needle", backward.GetText(-1));

        // A hit that exactly fills the range searched is found in both directions...
        for (const auto searchBackward : { false, true })
        {
            const auto same = match.FindText(L"needle", searchBackward, false);
            VERIFY_IS_TRUE(static_cast<bool>(same));
            VERIFY_ARE_EQUAL(L"needle", same.GetText(-1));
        }

        // ...while text that only exists outside it is a miss (the native provider returns no range).
        VERIFY_IS_FALSE(static_cast<bool>(match.FindText(L"before", false, false)));
        VERIFY_IS_FALSE(static_cast<bool>(match.FindText(L"after", true, false)));
    }

    void ControlCoreTests::TestProjectedFindTextBounds()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        _standardInit(core);
        conn->WriteInput(winrt_wstring_to_array_view(L"needleXneedleY\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"01234567890123456789012345678ZQ!"));

        ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
        THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));
        wil::com_ptr<::ITextRangeProvider> nativeRange;
        THROW_IF_FAILED(provider->get_DocumentRange(nativeRange.put()));
        const auto document = winrt::make<Control::implementation::XamlUiaTextRange>(nativeRange.get(), nullptr);
        (void)nativeRange.detach();

        const auto first = document.FindText(L"needle", false, false);
        const auto last = document.FindText(L"needle", true, false);
        const auto adjacent = document.FindText(L"X", false, false);
        const auto wrap = document.FindText(L"ZQ", false, false);
        const auto rowEnd = document.FindText(L"Z", false, false);
        VERIFY_IS_TRUE(static_cast<bool>(first));
        VERIFY_IS_TRUE(static_cast<bool>(last));
        VERIFY_IS_TRUE(static_cast<bool>(adjacent));
        VERIFY_IS_TRUE(static_cast<bool>(wrap));
        VERIFY_IS_TRUE(static_cast<bool>(rowEnd));
        using Endpoint = winrt::Microsoft::UI::Xaml::Automation::Text::TextPatternRangeEndpoint;
        VERIFY_ARE_EQUAL(std::wstring_view{ L"needle" }, std::wstring_view{ first.GetText(-1) });
        VERIFY_ARE_EQUAL(0, first.CompareEndpoints(Endpoint::End, adjacent, Endpoint::Start));
        VERIFY_ARE_EQUAL(std::wstring_view{ L"needle" }, std::wstring_view{ last.GetText(-1) });
        VERIFY_ARE_EQUAL(std::wstring_view{ L"need" }, std::wstring_view{ first.GetText(4) });
        VERIFY_ARE_EQUAL(std::wstring_view{ L"X" }, std::wstring_view{ adjacent.GetText(-1) });
        VERIFY_ARE_EQUAL(std::wstring_view{ L"ZQ" }, std::wstring_view{ wrap.GetText(-1) });
        VERIFY_ARE_EQUAL(std::wstring_view{ L"Z" }, std::wstring_view{ rowEnd.GetText(-1) });
        VERIFY_IS_TRUE(static_cast<bool>(first.FindText(L"needle", false, false)));
        VERIFY_IS_FALSE(static_cast<bool>(first.FindText(L"X", false, false)));
        VERIFY_IS_TRUE(first.GetText(0).empty());
        const auto empty = first.Clone();
        empty.MoveEndpointByRange(Endpoint::End, empty, Endpoint::Start);
        VERIFY_IS_TRUE(empty.GetText(-1).empty());
    }

    void ControlCoreTests::TestFindTextAtBufferEnd()
    {
        for (const auto wrapped : { false, true })
        {
            auto [settings, conn] = _createSettingsAndConnection();
            settings->HistorySize(0);
            auto core = createCore(*settings, *conn);
            _standardInit(core);
            auto& buffer = core->_terminal->GetTextBuffer();
            const auto size = buffer.GetSize();
            const auto row = size.BottomInclusive();
            const auto width = size.Width();
            const auto text = std::wstring(static_cast<size_t>(width - 4), L'x') + L"tail";
            RowWriteState state{ .text = text };
            buffer.Replace(row, TextAttribute{}, state);
            buffer.GetMutableRowByOffset(row).SetWrapForced(wrapped);

            ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
            THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));
            wil::com_ptr<::ITextRangeProvider> range;
            THROW_IF_FAILED(provider->get_DocumentRange(range.put()));
            for (const auto backwards : { false, true })
            {
                for (const auto newline : { false, true })
                {
                    if (wrapped && newline)
                    {
                        continue;
                    }
                    Log::Comment(NoThrowString().Format(L"Final physical row: wrapped=%d, backwards=%d, newline=%d", wrapped, backwards, newline));
                    wil::com_ptr<::ITextRangeProvider> hit;
                    const auto query = wil::make_bstr(newline ? L"tail\n" : L"tail");
                    VERIFY_SUCCEEDED(range->FindText(query.get(), backwards, FALSE, hit.put()));
                    VERIFY_IS_NOT_NULL(hit.get());
                    auto& found = static_cast<::Microsoft::Console::Types::UiaTextRangeBase&>(*hit.get());
                    const auto expectedEnd = newline ? til::point{ 0, row + 1 } : til::point{ width, row };
                    const std::wstring_view expectedText{ newline ? L"tail\r\n" : L"tail" };
                    const WEX::TestExecution::DisableVerifyExceptions disableExceptionsScope;
                    VERIFY_ARE_EQUAL((til::point{ width - 4, row }), found.GetEndpoint(TextPatternRangeEndpoint_Start));
                    VERIFY_ARE_EQUAL(expectedEnd, found.GetEndpoint(TextPatternRangeEndpoint_End));
                    wil::unique_bstr actual;
                    VERIFY_SUCCEEDED(hit->GetText(-1, actual.put()));
                    VERIFY_ARE_EQUAL(expectedText, (std::wstring_view{ actual.get(), SysStringLen(actual.get()) }));
                    if (newline)
                    {
                        VERIFY_IS_FALSE(found.SetEndpoint(TextPatternRangeEndpoint_Start, { width, row }));
                        VERIFY_ARE_EQUAL((til::point{ width, row }), found.GetEndpoint(TextPatternRangeEndpoint_Start));
                        VERIFY_ARE_EQUAL((til::point{ 0, row + 1 }), found.GetEndpoint(TextPatternRangeEndpoint_End));
                        wil::unique_bstr newlineText;
                        VERIFY_SUCCEEDED(hit->GetText(-1, newlineText.put()));
                        VERIFY_ARE_EQUAL(std::wstring_view{ L"\r\n" }, (std::wstring_view{ newlineText.get(), SysStringLen(newlineText.get()) }));
                    }
                }
            }
        }
    }

    void ControlCoreTests::TestFindTextAcrossHardBreak()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        _standardInit(core);
        auto& buffer = core->_terminal->GetTextBuffer();
        const auto width = buffer.GetSize().Width();
        constexpr til::CoordType row = 5;
        const auto text = std::wstring(static_cast<size_t>(width - 1), L'x') + L"l";
        RowWriteState first{ .text = text };
        RowWriteState next{ .text = L"X" };
        buffer.Replace(row, TextAttribute{}, first);
        buffer.Replace(row + 1, TextAttribute{}, next);
        buffer.GetMutableRowByOffset(row).SetWrapForced(false);

        ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
        THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));
        wil::com_ptr<::ITextRangeProvider> range;
        THROW_IF_FAILED(provider->get_DocumentRange(range.put()));
        for (const auto backwards : { false, true })
        {
            const auto query = wil::make_bstr(L"\nX");
            wil::com_ptr<::ITextRangeProvider> hit;
            VERIFY_SUCCEEDED(range->FindText(query.get(), backwards, FALSE, hit.put()));
            VERIFY_IS_NOT_NULL(hit.get());
            auto& found = static_cast<::Microsoft::Console::Types::UiaTextRangeBase&>(*hit.get());
            const WEX::TestExecution::DisableVerifyExceptions disableExceptionsScope;
            VERIFY_ARE_EQUAL((til::point{ width, row }), found.GetEndpoint(TextPatternRangeEndpoint_Start));
            VERIFY_ARE_EQUAL((til::point{ 1, row + 1 }), found.GetEndpoint(TextPatternRangeEndpoint_End));
            wil::unique_bstr actual;
            VERIFY_SUCCEEDED(hit->GetText(-1, actual.put()));
            VERIFY_ARE_EQUAL(std::wstring_view{ L"\r\nX" }, (std::wstring_view{ actual.get(), SysStringLen(actual.get()) }));

            VERIFY_IS_FALSE(found.SetEndpoint(TextPatternRangeEndpoint_End, { 0, row + 1 }));
            wil::unique_bstr newlineText;
            VERIFY_SUCCEEDED(hit->GetText(-1, newlineText.put()));
            VERIFY_ARE_EQUAL(std::wstring_view{ L"\r\n" }, (std::wstring_view{ newlineText.get(), SysStringLen(newlineText.get()) }));
        }
    }

    void ControlCoreTests::TestFindTextDirection()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        _standardInit(core);
        conn->WriteInput(winrt_wstring_to_array_view(L"needle one needle two\r\n"));

        ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
        THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));
        const auto query = wil::make_bstr(L"needle");

        // Searching the same range again with the same text reuses its cached results; each search must still start
        // from its own direction's end of the range: forward finds the first needle, backward the last.
        const auto expect = [&](::ITextRangeProvider* range, const bool backward, const til::point start, const til::point end) {
            wil::com_ptr<::ITextRangeProvider> hit;
            VERIFY_SUCCEEDED(range->FindText(query.get(), backward, FALSE, hit.put()));
            VERIFY_IS_NOT_NULL(hit.get());
            const auto& found = static_cast<const ::Microsoft::Console::Types::UiaTextRangeBase&>(*hit.get());
            VERIFY_ARE_EQUAL(start, found.GetEndpoint(TextPatternRangeEndpoint_Start));
            VERIFY_ARE_EQUAL(end, found.GetEndpoint(TextPatternRangeEndpoint_End));
        };
        const til::point firstStart{ 0, 0 }, firstEnd{ 6, 0 }, lastStart{ 11, 0 }, lastEnd{ 17, 0 };

        wil::com_ptr<::ITextRangeProvider> forwardFirst;
        THROW_IF_FAILED(provider->get_DocumentRange(forwardFirst.put()));
        expect(forwardFirst.get(), false, firstStart, firstEnd);
        expect(forwardFirst.get(), true, lastStart, lastEnd);
        expect(forwardFirst.get(), false, firstStart, firstEnd);

        wil::com_ptr<::ITextRangeProvider> backwardFirst;
        THROW_IF_FAILED(provider->get_DocumentRange(backwardFirst.put()));
        expect(backwardFirst.get(), true, lastStart, lastEnd);
        expect(backwardFirst.get(), false, firstStart, firstEnd);
        expect(backwardFirst.get(), true, lastStart, lastEnd);
    }

    void ControlCoreTests::TestFindTextClippedRange()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        _standardInit(core);
        conn->WriteInput(winrt_wstring_to_array_view(L"needleXneedleY\r\n"));

        ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaProvider> provider;
        THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaProvider>(&provider, core->GetRenderData(), nullptr));
        const auto query = wil::make_bstr(L"needle");

        // The needles are [0,6) and [7,13). A range holding all of one and part of the other finds the whole one in
        // either direction; the partial one never counts, even when it's the nearer one in the search direction.
        const auto find = [&](const til::point start, const til::point end, const bool backward) {
            ::Microsoft::WRL::ComPtr<::Microsoft::Terminal::TermControlUiaTextRange> range;
            THROW_IF_FAILED(::Microsoft::WRL::MakeAndInitialize<::Microsoft::Terminal::TermControlUiaTextRange>(&range, core->GetRenderData(), provider.Get(), start, end));
            wil::com_ptr<::ITextRangeProvider> hit;
            VERIFY_SUCCEEDED(range->FindText(query.get(), backward, FALSE, hit.put()));
            return hit;
        };
        const auto expect = [&](const til::point start, const til::point end, const bool backward, const til::point hitStart, const til::point hitEnd) {
            const auto hit = find(start, end, backward);
            VERIFY_IS_NOT_NULL(hit.get());
            const auto& found = static_cast<const ::Microsoft::Console::Types::UiaTextRangeBase&>(*hit.get());
            VERIFY_ARE_EQUAL(hitStart, found.GetEndpoint(TextPatternRangeEndpoint_Start));
            VERIFY_ARE_EQUAL(hitEnd, found.GetEndpoint(TextPatternRangeEndpoint_End));
        };
        for (const auto backward : { false, true })
        {
            expect({ 0, 0 }, { 9, 0 }, backward, { 0, 0 }, { 6, 0 });
            expect({ 4, 0 }, { 13, 0 }, backward, { 7, 0 }, { 13, 0 });
            VERIFY_IS_NULL(find({ 3, 0 }, { 10, 0 }, backward).get());
        }
    }

    static void _writePrompt(const winrt::com_ptr<MockConnection>& conn, const std::wstring_view& path)
    {
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;D\x7"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;A\x7"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]9;9;"));
        conn->WriteInput(winrt_wstring_to_array_view(path));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x7"));
        conn->WriteInput(winrt_wstring_to_array_view(L"PWSH "));
        conn->WriteInput(winrt_wstring_to_array_view(path));
        conn->WriteInput(winrt_wstring_to_array_view(L"> "));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;B\x7"));
    }

    void ControlCoreTests::TestSelectCommandSimple()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows");
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n"));

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the buffer contents");
        const auto& buffer = core->_terminal->GetTextBuffer();
        const auto& cursor = buffer.GetCursor();

        {
            const til::point expectedCursor{ 17, 4 };
            VERIFY_ARE_EQUAL(expectedCursor, cursor.GetPosition());
        }

        VERIFY_IS_FALSE(core->HasSelection());
        core->SelectCommand(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 17, 0 };
            const til::point expectedEnd{ 24, 0 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }

        core->_terminal->ClearSelection();
        conn->WriteInput(winrt_wstring_to_array_view(L"Boo-far"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        VERIFY_IS_FALSE(core->HasSelection());
        {
            const til::point expectedCursor{ 24, 4 };
            VERIFY_ARE_EQUAL(expectedCursor, cursor.GetPosition());
        }
        VERIFY_IS_FALSE(core->HasSelection());
        core->SelectCommand(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 17, 4 };
            const til::point expectedEnd{ 24, 4 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        core->SelectCommand(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 17, 0 };
            const til::point expectedEnd{ 24, 0 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        core->SelectCommand(false);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 17, 4 };
            const til::point expectedEnd{ 24, 4 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
    }
    void ControlCoreTests::TestSelectOutputSimple()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows");
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n"));

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the buffer contents");
        const auto& buffer = core->_terminal->GetTextBuffer();
        const auto& cursor = buffer.GetCursor();

        {
            const til::point expectedCursor{ 17, 4 };
            VERIFY_ARE_EQUAL(expectedCursor, cursor.GetPosition());
        }

        VERIFY_IS_FALSE(core->HasSelection());
        core->SelectOutput(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 24, 0 }; // The character after the prompt
            const til::point expectedEnd{ 22, 3 }; // x = the end of the text + 1 (exclusive end)
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
    }
    void ControlCoreTests::TestCommandContext()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows");
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n"));

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the command context");

        const WEX::TestExecution::DisableVerifyExceptions disableExceptionsScope;
        {
            auto historyContext{ core->CommandHistory() };
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            VERIFY_ARE_EQUAL(L"", historyContext.CurrentCommandline());
        }

        Log::Comment(L"Write 'Bar' to the command...");
        conn->WriteInput(winrt_wstring_to_array_view(L"Bar"));
        {
            auto historyContext{ core->CommandHistory() };
            // Bar shouldn't be in the history, it should be the current command
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            VERIFY_ARE_EQUAL(L"Bar", historyContext.CurrentCommandline());
        }

        Log::Comment(L"then delete it");
        conn->WriteInput(winrt_wstring_to_array_view(L"\b \b"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\b \b"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\b \b"));
        {
            auto historyContext{ core->CommandHistory() };
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            // The current commandline is now empty
            VERIFY_ARE_EQUAL(L"", historyContext.CurrentCommandline());
        }
    }

    void ControlCoreTests::TestCommandContextWithPwshGhostText()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows");
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n"));

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the command context");

        const WEX::TestExecution::DisableVerifyExceptions disableExceptionsScope;
        {
            auto historyContext{ core->CommandHistory() };
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            VERIFY_ARE_EQUAL(L"", historyContext.CurrentCommandline());
        }

        Log::Comment(L"Write 'BarBar' to the command...");
        conn->WriteInput(winrt_wstring_to_array_view(L"BarBar"));
        {
            auto historyContext{ core->CommandHistory() };
            // BarBar shouldn't be in the history, it should be the current command
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            VERIFY_ARE_EQUAL(L"BarBar", historyContext.CurrentCommandline());
        }

        Log::Comment(L"then move the cursor to the left");
        // This emulates the state the buffer is in when pwsh does its "ghost
        // text" thing. We don't want to include all that ghost text in the
        // current commandline.
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b[D"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b[D"));
        {
            auto historyContext{ core->CommandHistory() };
            VERIFY_ARE_EQUAL(1u, historyContext.History().Size());
            // The current commandline is only the text to the left of the cursor
            auto curr{ historyContext.CurrentCommandline() };
            VERIFY_ARE_EQUAL(4u, curr.size());
            VERIFY_ARE_EQUAL(L"BarB", curr);
        }
    }

    void ControlCoreTests::TestSelectOutputScrolling()
    {
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows"); // row 0
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar")); // row 0
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n")); // row 1
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n")); // row 2
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n")); // row 3

        _writePrompt(conn, L"C:\\Windows"); // row 4
        conn->WriteInput(winrt_wstring_to_array_view(L"gci"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));

        // enough to scroll
        for (auto i = 0; i < 30; i++) // row 5-34
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"-a--- 2/8/2024  9:47 README\r\n"));
        }

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the buffer contents");
        const auto& buffer = core->_terminal->GetTextBuffer();
        const auto& cursor = buffer.GetCursor();

        {
            const til::point expectedCursor{ 17, 35 };
            VERIFY_ARE_EQUAL(expectedCursor, cursor.GetPosition());
        }

        VERIFY_IS_FALSE(core->HasSelection());

        // The second mark is the first one we'll see
        core->SelectOutput(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 20, 4 }; // The character after the prompt
            const til::point expectedEnd{ 27, 34 }; // x = the end of the text + 1 (exclusive end)
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        core->SelectOutput(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 24, 0 }; // The character after the prompt
            const til::point expectedEnd{ 22, 3 }; // x = the end of the text + 1 (exclusive end)
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
    }

    void ControlCoreTests::TestSelectOutputExactWrap()
    {
        // Just like the TestSelectOutputScrolling test, but these lines will
        // exactly wrap to the right edge of the buffer, to catch an edge case
        // present in `ControlCore::_selectSpan`
        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print some text");

        _writePrompt(conn, L"C:\\Windows"); // row 0
        conn->WriteInput(winrt_wstring_to_array_view(L"Foo-bar")); // row 0
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));

        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));
        conn->WriteInput(winrt_wstring_to_array_view(L"This is some text     \r\n")); // row 1
        conn->WriteInput(winrt_wstring_to_array_view(L"with varying amounts  \r\n")); // row 2
        conn->WriteInput(winrt_wstring_to_array_view(L"of whitespace         \r\n")); // row 3

        _writePrompt(conn, L"C:\\Windows"); // row 4
        conn->WriteInput(winrt_wstring_to_array_view(L"gci"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;C\x7"));
        conn->WriteInput(winrt_wstring_to_array_view(L"\r\n"));

        // enough to scroll
        for (auto i = 0; i < 30; i++) // row 5-35
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"-a--- 2/8/2024  9:47 README.md\r\n"));
        }

        _writePrompt(conn, L"C:\\Windows");

        Log::Comment(L"Check the buffer contents");
        const auto& buffer = core->_terminal->GetTextBuffer();
        const auto& cursor = buffer.GetCursor();

        {
            const til::point expectedCursor{ 17, 35 };
            VERIFY_ARE_EQUAL(expectedCursor, cursor.GetPosition());
        }

        VERIFY_IS_FALSE(core->HasSelection());
        // The second mark is the first one we'll see
        core->SelectOutput(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 20, 4 }; // The character after the prompt
            const til::point expectedEnd{ 30, 34 }; // x = the end of the text + 1 (exclusive end)
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        core->SelectOutput(true);
        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 24, 0 }; // The character after the prompt
            const til::point expectedEnd{ 22, 3 }; // x = the end of the text + 1 (exclusive end)
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
    }

    void ControlCoreTests::TestSimpleClickSelection()
    {
        // Create a simple selection with the mouse, then click somewhere else,
        // and confirm the selection got updated.

        auto [settings, conn] = _createSettingsAndConnection();
        Log::Comment(L"Create ControlCore object");
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        // Here, we're using the UpdateSelectionMarkers as a stand-in to check
        // if the selection got updated with the renderer. Standing up a whole
        // dummy renderer for this test would be not very ergonomic. Instead, we
        // are relying on ControlCore::_updateSelectionUI both
        // TriggerSelection()'ing and also rasing this event
        bool expectedSelectionUpdate = false;
        bool gotSelectionUpdate = false;
        core->UpdateSelectionMarkers([&](auto&& /*sender*/, auto&& /*args*/) {
            VERIFY_IS_TRUE(expectedSelectionUpdate);
            expectedSelectionUpdate = false;
            gotSelectionUpdate = true;
        });

        auto needToCopy = false;
        expectedSelectionUpdate = true;
        core->LeftClickOnTerminal(til::point{ 1, 1 },
                                  1,
                                  false,
                                  true,
                                  false,
                                  needToCopy);

        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 1, 1 };
            const til::point expectedEnd{ 1, 1 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        VERIFY_IS_TRUE(gotSelectionUpdate);

        expectedSelectionUpdate = true;
        core->LeftClickOnTerminal(til::point{ 1, 2 },
                                  1,
                                  false,
                                  true,
                                  false,
                                  needToCopy);

        VERIFY_IS_TRUE(core->HasSelection());
        {
            const auto& start = core->_terminal->GetSelectionAnchor();
            const auto& end = core->_terminal->GetSelectionEnd();
            const til::point expectedStart{ 1, 1 };
            const til::point expectedEnd{ 2, 2 };
            VERIFY_ARE_EQUAL(expectedStart, start);
            VERIFY_ARE_EQUAL(expectedEnd, end);
        }
        VERIFY_IS_TRUE(gotSelectionUpdate);
    }

    void ControlCoreTests::TestScrollPositionChangedIsThrottled()
    {
        // Declared before the core, so that they outlive it.
        std::atomic<int> callbacks{ 0 };
        std::atomic<bool> raisedOffDispatcher{ false };
        std::atomic<int> lastViewTop{ -1 };
        std::atomic<int> lastBufferSize{ -1 };

        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        core->ScrollPositionChanged([&, dispatcher = core->_dispatcher](auto&&, const Control::ScrollPositionChangedArgs& args) {
            ++callbacks;
            if (!dispatcher.HasThreadAccess())
            {
                raisedOffDispatcher = true;
            }
            lastViewTop = args.ViewTop();
            // Stored last: once the test thread sees it, it sees the values above too.
            lastBufferSize = args.BufferSize();
        });

        // _inUnitTests bypasses the throttle. Turn it off to test the real one.
        core->_inUnitTests = false;

        Log::Comment(L"Print 100 lines in a single write. The last 81 line feeds scroll the viewport.");
        std::wstring output;
        for (auto i = 0; i < 100; ++i)
        {
            output.append(L"Foo\r\n");
        }
        conn->WriteInput(winrt_wstring_to_array_view(output));

        const auto expectedViewTop = core->ScrollOffset();
        const auto expectedBufferSize = core->BufferHeight();
        VERIFY_ARE_EQUAL(81, expectedViewTop);
        VERIFY_ARE_EQUAL(101, expectedBufferSize);

        Log::Comment(L"Wait for the throttled update with the final position");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 5 };
        while (lastBufferSize.load() != expectedBufferSize && std::chrono::steady_clock::now() < deadline)
        {
            Sleep(1);
        }

        // That was the last update, so no callback is pending anymore.
        // Restore the flag; ~ControlCore relies on it.
        core->_inUnitTests = true;

        VERIFY_ARE_EQUAL(expectedBufferSize, lastBufferSize.load());
        VERIFY_ARE_EQUAL(expectedViewTop, lastViewTop.load());
        VERIFY_IS_FALSE(raisedOffDispatcher.load(), L"ScrollPositionChanged must be raised on the core's dispatcher");

        Log::Comment(NoThrowString().Format(L"81 scroll notifications resulted in %d ScrollPositionChanged events", callbacks.load()));
        VERIFY_IS_GREATER_THAN_OR_EQUAL(callbacks.load(), 1);
        VERIFY_IS_LESS_THAN(callbacks.load(), 81);
    }

    void ControlCoreTests::TestUserScrollPositionChangedIsThrottled()
    {
        // Declared before the core, so that they outlive it.
        std::atomic<int> callbacks{ 0 };
        std::atomic<bool> raisedOffDispatcher{ false };
        std::atomic<int> lastViewTop{ -1 };
        std::atomic<int> lastViewHeight{ -1 };
        std::atomic<int> lastBufferSize{ -1 };

        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        for (auto i = 0; i < 100; ++i)
        {
            conn->WriteInput(winrt_wstring_to_array_view(L"Foo\r\n"));
        }
        VERIFY_ARE_EQUAL(81, core->ScrollOffset());
        VERIFY_ARE_EQUAL(101, core->BufferHeight());

        core->ScrollPositionChanged([&, dispatcher = core->_dispatcher](auto&&, const Control::ScrollPositionChangedArgs& args) {
            ++callbacks;
            if (!dispatcher.HasThreadAccess())
            {
                raisedOffDispatcher = true;
            }
            lastViewTop = args.ViewTop();
            lastViewHeight = args.ViewHeight();
            // Stored last: once the test thread sees it, it sees the values above too.
            lastBufferSize = args.BufferSize();
        });

        // _inUnitTests bypasses the throttle. Exercise the real path used by user scrolling.
        core->_inUnitTests = false;
        Log::Comment(L"Scroll the viewport repeatedly; only the final position should be flushed.");
        for (auto viewTop = 80; viewTop >= 0; --viewTop)
        {
            core->UserScrollViewport(viewTop);
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 5 };
        while ((lastViewTop.load() != 0 || lastBufferSize.load() != 101) && std::chrono::steady_clock::now() < deadline)
        {
            Sleep(1);
        }

        // The final trailing update has been delivered. Restore the flag; ~ControlCore relies on it.
        core->_inUnitTests = true;

        VERIFY_ARE_EQUAL(0, lastViewTop.load());
        VERIFY_ARE_EQUAL(20, lastViewHeight.load());
        VERIFY_ARE_EQUAL(101, lastBufferSize.load());
        VERIFY_IS_FALSE(raisedOffDispatcher.load(), L"ScrollPositionChanged must be raised on the core's dispatcher");
        VERIFY_IS_GREATER_THAN_OR_EQUAL(callbacks.load(), 1);
        VERIFY_IS_LESS_THAN(callbacks.load(), 81);
    }

    void ControlCoreTests::TestScrollToMarkRaisesVisibleViewport()
    {
        // Declared before the core, so that they outlive it.
        auto events = 0;
        auto lastViewTop = -1;
        auto lastViewHeight = -1;
        auto lastBufferSize = -1;

        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"Print 100 lines, with prompt marks on rows 10 and 95");
        for (auto i = 0; i < 100; ++i)
        {
            if (i == 10 || i == 95)
            {
                conn->WriteInput(winrt_wstring_to_array_view(L"\x1b]133;A\x7"));
            }
            conn->WriteInput(winrt_wstring_to_array_view(L"Foo\r\n"));
        }
        VERIFY_ARE_EQUAL(81, core->ScrollOffset());
        VERIFY_ARE_EQUAL(101, core->BufferHeight());

        core->ScrollPositionChanged([&](auto&&, const Control::ScrollPositionChangedArgs& args) {
            ++events;
            lastViewTop = args.ViewTop();
            lastViewHeight = args.ViewHeight();
            lastBufferSize = args.BufferSize();
        });

        // Expect one ScrollPositionChanged per call, for the (possibly clamped) viewport it scrolled to.
        const auto scrollToMark = [&](const Control::ScrollToMarkDirection direction, const int expectedTop) {
            events = 0;
            core->ScrollToMark(direction);
            VERIFY_ARE_EQUAL(expectedTop, core->ScrollOffset());
            VERIFY_ARE_EQUAL(1, events);
            VERIFY_ARE_EQUAL(expectedTop, lastViewTop);
            VERIFY_ARE_EQUAL(20, lastViewHeight);
            VERIFY_ARE_EQUAL(101, lastBufferSize);
        };

        Log::Comment(L"Previous: from the bottom (row 81) to the mark on row 10");
        scrollToMark(Control::ScrollToMarkDirection::Previous, 10);
        Log::Comment(L"Previous: there's no mark above row 10, so scroll to the top");
        scrollToMark(Control::ScrollToMarkDirection::Previous, 0);
        Log::Comment(L"Next: back to the mark on row 10");
        scrollToMark(Control::ScrollToMarkDirection::Next, 10);
        Log::Comment(L"Next: the mark on row 95 is on the last page, so the viewport stops at row 81");
        scrollToMark(Control::ScrollToMarkDirection::Next, 81);
    }

    // #17: a ?2031 report for a dark/light scheme change (like a ?2048 report after a resize) is made outside
    // connection output. It used to wait for the app's next output, so an idle app never heard about it.
    void ControlCoreTests::TestIdleColorSchemeReplyIsSentWithoutOutput()
    {
        // Declared before the core, so that they outlive it.
        std::mutex mutex;
        std::wstring replies;

        auto [settings, conn] = _createSettingsAndConnection();
        auto core = createCore(*settings, *conn);
        VERIFY_IS_NOT_NULL(core);
        _standardInit(core);

        Log::Comment(L"The app asks for ?2031 dark/light reports, then goes quiet");
        conn->WriteInput(winrt_wstring_to_array_view(std::wstring_view{ L"\x1b[?2031h" }));

        // MockConnection echoes what the core sends it as output: collect that.
        const auto token = conn->TerminalOutput([&](const winrt::array_view<const char16_t> data) {
            const std::lock_guard guard{ mutex };
            replies.append(reinterpret_cast<const wchar_t*>(data.data()), data.size());
        });

        Log::Comment(L"Switch from the default dark scheme to a light one, with no output after it");
        const auto light = winrt::make_self<MockControlSettings>();
        light->DefaultBackground(til::color{ 0xFF, 0xFF, 0xFF });
        light->DefaultForeground(til::color{ 0x00, 0x00, 0x00 });
        core->SetOverrideColorScheme(light.as<Core::ICoreScheme>());

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 5 };
        auto received = false;
        while (!received && std::chrono::steady_clock::now() < deadline)
        {
            Sleep(1);
            const std::lock_guard guard{ mutex };
            received = !replies.empty();
        }
        // A second copy would arrive right behind the first.
        Sleep(100);
        conn->TerminalOutput(token);

        const std::lock_guard guard{ mutex };
        VERIFY_ARE_EQUAL(std::wstring{ L"\x1b[?997;2n" }, replies);
    }
}
