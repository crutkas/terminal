// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"
#include <wextestclass.h>
#include "../../inc/consoletaeftemplates.hpp"
#include "../../parser/OutputStateMachineEngine.hpp"
#include "../../../renderer/inc/DummyRenderer.hpp"

#include "adaptDispatch.hpp"
#include "KittyParser.hpp"
#include "SixelParser.hpp"
#include "../../../buffer/out/Image.hpp"

using namespace WEX::Common;
using namespace WEX::Logging;
using namespace WEX::TestExecution;

// Test-only compositor for inspecting shared rectangular placements. Production
// code intentionally has no row-owned image representation.
class TestImageRow final
{
public:
    using RenderPosition = ImagePlacement::RenderPosition;
    static constexpr size_t RenderPositionCount = 3;

    TestImageRow(const til::size cellSize, const til::CoordType columnOffset, const til::CoordType columnCount) :
        _cellSize{ cellSize },
        _columnOffset{ columnOffset },
        _pixelWidth{ columnCount * cellSize.width },
        _columnOwners(gsl::narrow<size_t>(columnCount)),
        _columnLayers(gsl::narrow<size_t>(columnCount))
    {
        const auto pixelCount = gsl::narrow<size_t>(_pixelWidth) * gsl::narrow<size_t>(_cellSize.height);
        for (auto& plane : _planes)
        {
            plane.resize(pixelCount);
        }
    }

    til::size CellSize() const noexcept
    {
        return _cellSize;
    }

    til::CoordType ColumnOffset() const noexcept
    {
        return _columnOffset;
    }

    til::CoordType PixelWidth() const noexcept
    {
        return _pixelWidth;
    }

    std::span<const RGBQUAD> Pixels(const RenderPosition position) const noexcept
    {
        return _planes.at(static_cast<size_t>(position));
    }

    std::span<const RGBQUAD> Pixels() const noexcept
    {
        return Pixels(RenderPosition::AboveText);
    }

    const RGBQUAD* Pixels(const til::CoordType column) const noexcept
    {
        const auto index = column - _columnOffset;
        if (index < 0 || gsl::narrow<size_t>(index) >= _columnOwners.size())
        {
            return nullptr;
        }
        return Pixels().data() + gsl::narrow<size_t>(index) * gsl::narrow<size_t>(_cellSize.width);
    }

    uint32_t ColumnOwner(const til::CoordType column) const noexcept
    {
        const auto index = column - _columnOffset;
        return index >= 0 && gsl::narrow<size_t>(index) < _columnOwners.size() ?
                   til::at(_columnOwners, gsl::narrow<size_t>(index)) :
                   0;
    }

    bool HasPixels(const RenderPosition position) const noexcept
    {
        return std::ranges::any_of(_planes.at(static_cast<size_t>(position)), [](const RGBQUAD pixel) {
            return pixel.rgbReserved != 0;
        });
    }

    bool Contains(const uint32_t imageId) const noexcept
    {
        return _imageIds.contains(imageId);
    }

    bool ContainsPlacement(const uint64_t layerId) const noexcept
    {
        return _layerIds.contains(layerId);
    }

    bool PlacementCoversColumn(const uint64_t layerId, const til::CoordType column) const noexcept
    {
        const auto index = column - _columnOffset;
        return index >= 0 &&
               gsl::narrow<size_t>(index) < _columnLayers.size() &&
               til::at(_columnLayers, gsl::narrow<size_t>(index)).contains(layerId);
    }

    bool Rasterize(const ImagePlacement& placement,
                   const til::CoordType row,
                   til::CoordType columnBegin,
                   til::CoordType columnEnd)
    {
        const auto bounds = placement.CellBounds();
        if (row < bounds.top || row >= bounds.bottom)
        {
            return false;
        }

        columnBegin = std::max({ columnBegin, bounds.left, _columnOffset });
        columnEnd = std::min({ columnEnd, bounds.right, _columnOffset + _pixelWidth / _cellSize.width });
        if (columnBegin >= columnEnd)
        {
            return false;
        }

        const auto position = placement.Position();
        const auto positionIndex = static_cast<size_t>(position);
        _positions.at(positionIndex) = true;
        const auto key = placement.Identity();
        _imageIds.emplace(key.imageId);
        _layerIds.emplace(key.layerId);

        auto& destination = _planes.at(positionIndex);
        const auto geometry = placement.Geometry();
        const auto originalBounds = placement.OriginalCellBounds();
        const auto sourceRect = placement.SourceInPixels();
        const auto surfaceSize = placement.Surface().PixelSize();
        const auto sourcePixels = placement.Surface().Pixels();

        for (auto outputY = 0; outputY < _cellSize.height; ++outputY)
        {
            const auto placementY = (static_cast<int64_t>(row) - originalBounds.top) * geometry.cellSize.height +
                                    static_cast<int64_t>(outputY) * geometry.cellSize.height / _cellSize.height;
            const auto targetY = placementY - geometry.offset.y;
            if (targetY < 0 || static_cast<uint64_t>(targetY) >= geometry.targetHeight)
            {
                continue;
            }
            const auto sourceY = sourceRect.top + std::min<int64_t>(
                                                      sourceRect.height() - 1,
                                                      targetY * sourceRect.height() / gsl::narrow_cast<int64_t>(geometry.targetHeight));

            for (auto column = columnBegin; column < columnEnd; ++column)
            {
                til::at(_columnLayers, gsl::narrow<size_t>(column - _columnOffset)).emplace(key.layerId);
                if (key.protocol == ImagePlacement::Key::Protocol::Kitty)
                {
                    til::at(_columnOwners, gsl::narrow<size_t>(column - _columnOffset)) = key.imageId;
                }
                for (auto outputX = 0; outputX < _cellSize.width; ++outputX)
                {
                    const auto placementX = (static_cast<int64_t>(column) - originalBounds.left) * geometry.cellSize.width +
                                            static_cast<int64_t>(outputX) * geometry.cellSize.width / _cellSize.width;
                    const auto targetX = placementX - geometry.offset.x;
                    if (targetX < 0 || static_cast<uint64_t>(targetX) >= geometry.targetWidth)
                    {
                        continue;
                    }
                    const auto sourceX = sourceRect.left + std::min<int64_t>(
                                                               sourceRect.width() - 1,
                                                               targetX * sourceRect.width() / gsl::narrow_cast<int64_t>(geometry.targetWidth));
                    const auto sourceIndex = gsl::narrow<size_t>(sourceY) * gsl::narrow<size_t>(surfaceSize.width) +
                                             gsl::narrow<size_t>(sourceX);
                    const auto destinationIndex = gsl::narrow<size_t>(outputY) * gsl::narrow<size_t>(_pixelWidth) +
                                                  gsl::narrow<size_t>(column - _columnOffset) * gsl::narrow<size_t>(_cellSize.width) +
                                                  gsl::narrow<size_t>(outputX);
                    if (sourceIndex < sourcePixels.size() && destinationIndex < destination.size())
                    {
                        const auto source = til::at(sourcePixels, sourceIndex);
                        if (source.rgbReserved == 0xff)
                        {
                            til::at(destination, destinationIndex) = source;
                        }
                        else if (source.rgbReserved != 0)
                        {
                            auto& target = til::at(destination, destinationIndex);
                            const auto inverseAlpha = 255 - source.rgbReserved;
                            target.rgbBlue = gsl::narrow_cast<BYTE>(source.rgbBlue + (target.rgbBlue * inverseAlpha + 127) / 255);
                            target.rgbGreen = gsl::narrow_cast<BYTE>(source.rgbGreen + (target.rgbGreen * inverseAlpha + 127) / 255);
                            target.rgbRed = gsl::narrow_cast<BYTE>(source.rgbRed + (target.rgbRed * inverseAlpha + 127) / 255);
                            target.rgbReserved = gsl::narrow_cast<BYTE>(source.rgbReserved + (target.rgbReserved * inverseAlpha + 127) / 255);
                        }
                    }
                }
            }
        }
        return true;
    }

private:
    til::size _cellSize;
    til::CoordType _columnOffset = 0;
    til::CoordType _pixelWidth = 0;
    std::array<std::vector<RGBQUAD>, RenderPositionCount> _planes;
    std::array<bool, RenderPositionCount> _positions{};
    std::vector<uint32_t> _columnOwners;
    std::vector<std::unordered_set<uint64_t>> _columnLayers;
    std::unordered_set<uint32_t> _imageIds;
    std::unordered_set<uint64_t> _layerIds;
};

using ImageSlice = TestImageRow;

namespace Microsoft
{
    namespace Console
    {
        namespace VirtualTerminal
        {
            class AdapterTest;
            class ConAdapterTestGetSet;
        };
    };
};

enum class CursorY
{
    TOP,
    BOTTOM,
    YCENTER
};

enum class CursorX
{
    LEFT,
    RIGHT,
    XCENTER
};

enum class CursorDirection : Microsoft::Console::VirtualTerminal::VTInt
{
    UP = 0,
    DOWN = 1,
    RIGHT = 2,
    LEFT = 3,
    NEXTLINE = 4,
    PREVLINE = 5
};

enum class AbsolutePosition : Microsoft::Console::VirtualTerminal::VTInt
{
    CursorHorizontal = 0,
    VerticalLine = 1,
};

using namespace Microsoft::Console::VirtualTerminal;

class TestGetSet final : public ITerminalApi
{
public:
    void UnknownSequence() noexcept override
    {
    }

    void ReturnResponse(const std::wstring_view response) override
    {
        Log::Comment(L"ReturnResponse MOCK called...");
        ++_returnResponseCallCount;

        THROW_HR_IF(E_FAIL, !_returnResponseResult);

        if (_retainResponse)
        {
            _response += response;
        }
        else
        {
            _response = response;
        }
    }

    bool IsConPTY() const noexcept override
    {
        return _isPty;
    }

    StateMachine& GetStateMachine() override
    {
        return *_stateMachine;
    }

    BufferState GetBufferAndViewport() override
    {
        const auto viewport = til::rect{ _viewport.left, _viewport.top, _viewport.right, _viewport.bottom };
        return { *_textBuffer.get(), viewport, true };
    }

    void SetViewportPosition(const til::point position) override
    {
        Log::Comment(L"SetViewportPosition MOCK called...");
        _viewportPositions.push_back(position);
    }

    void SetViewportPositionInternal(const til::point position) override
    {
        const auto width = _viewport.right - _viewport.left;
        const auto height = _viewport.bottom - _viewport.top;
        _viewport = { position.x, position.y, position.x + width, position.y + height };
    }

    void RestoreViewportPositionInternal(const til::point position) override
    {
        SetViewportPositionInternal(position);
    }

    bool IsVtInputEnabled() const override
    {
        return false;
    }

    void SetSystemMode(const Mode mode, const bool enabled)
    {
        Log::Comment(L"SetSystemMode MOCK called...");
        _systemMode.set(mode, enabled);
    }

    bool GetSystemMode(const Mode mode) const
    {
        Log::Comment(L"GetSystemMode MOCK called...");
        return _systemMode.test(mode);
    }

    void ReturnAnswerback()
    {
        Log::Comment(L"ReturnAnswerback MOCK called...");
    }

    void WarningBell() override
    {
        Log::Comment(L"WarningBell MOCK called...");
    }

    void SetWindowTitle(const std::wstring_view title)
    {
        Log::Comment(L"SetWindowTitle MOCK called...");

        if (_setWindowTitleResult)
        {
            // Put into WEX strings for rich logging when they don't compare.
            VERIFY_ARE_EQUAL(String(_expectedWindowTitle.data(), gsl::narrow<int>(_expectedWindowTitle.size())),
                             String(title.data(), gsl::narrow<int>(title.size())));
        }
    }

    void UseAlternateScreenBuffer(const TextAttribute& /*attr*/) override
    {
        Log::Comment(L"UseAlternateScreenBuffer MOCK called...");
    }

    void UseMainScreenBuffer() override
    {
        Log::Comment(L"UseMainScreenBuffer MOCK called...");
        if (_mainImagesOnUseMain)
        {
            _textBuffer->GetMutableImages() = std::move(*_mainImagesOnUseMain);
            _mainImagesOnUseMain.reset();
        }
    }

    CursorType GetUserDefaultCursorStyle() const override
    {
        return CursorType::Legacy;
    }

    void ShowWindow(bool showOrHide) override
    {
        Log::Comment(L"ShowWindow MOCK called...");
        VERIFY_ARE_EQUAL(_expectedShowWindow, showOrHide);
    }

    bool ResizeWindow(const til::CoordType /*width*/, const til::CoordType /*height*/) override
    {
        Log::Comment(L"ResizeWindow MOCK called...");
        return true;
    }

    void SetCodePage(const unsigned int codepage) override
    {
        Log::Comment(L"SetCodePage MOCK called...");
        THROW_HR_IF(E_FAIL, !_setCodePageResult);
        VERIFY_ARE_EQUAL(_expectedCodePage, codepage);
    }

    void ResetCodePage() override
    {
        Log::Comment(L"ResetCodePage MOCK called...");
    }

    unsigned int GetOutputCodePage() const override
    {
        Log::Comment(L"GetOutputCodePage MOCK called...");
        return _expectedCodePage;
    }

    unsigned int GetInputCodePage() const override
    {
        Log::Comment(L"GetInputCodePage MOCK called...");
        return _expectedCodePage;
    }

    void CopyToClipboard(const wil::zwstring_view /*content*/)
    {
        Log::Comment(L"CopyToClipboard MOCK called...");
    }

    void SetTaskbarProgress(const DispatchTypes::TaskbarState /*state*/, const size_t /*progress*/)
    {
        Log::Comment(L"SetTaskbarProgress MOCK called...");
    }

    void SetWorkingDirectory(const std::wstring_view /*uri*/)
    {
        Log::Comment(L"SetWorkingDirectory MOCK called...");
    }

    void PlayMidiNote(const int /*noteNumber*/, const int /*velocity*/, const std::chrono::microseconds /*duration*/) override
    {
        Log::Comment(L"PlayMidiNote MOCK called...");
    }

    void NotifyBufferRotation(const int delta) override
    {
        Log::Comment(L"NotifyBufferRotation MOCK called...");
        _bufferRotations.push_back(delta);
    }

    void NotifyShellIntegrationMark() override
    {
        Log::Comment(L"NotifyShellIntegrationMark MOCK called...");
    }

    void InvokeCompletions(std::wstring_view menuJson, unsigned int replaceLength) override
    {
        Log::Comment(L"InvokeCompletions MOCK called...");
        VERIFY_ARE_EQUAL(_expectedMenuJson, menuJson);
        VERIFY_ARE_EQUAL(_expectedReplaceLength, replaceLength);
    }

    void SearchMissingCommand(const std::wstring_view /*command*/) override
    {
        Log::Comment(L"SearchMissingCommand MOCK called...");
    }

    void ShowNotification(const std::wstring_view /*title*/, const std::wstring_view /*body*/) override
    {
        Log::Comment(L"ShowNotification MOCK called...");
    }

    std::wstring GetHostIdentity() const override
    {
        return L"Test Host 1.0";
    }

    void SetTimedContentHandler(std::function<void()> handler) override
    {
        _timedContentHandler = std::move(handler);
    }

    void RequestTimedContentUpdate(const std::optional<std::chrono::steady_clock::time_point> deadline) override
    {
        if (_failTimedContentUpdate)
        {
            _failTimedContentUpdate = false;
            throw std::bad_alloc{};
        }
        _timedContentDeadline = deadline;
    }

    bool DecodeImageToBgra(const std::span<const uint8_t> data, std::vector<RGBQUAD>& pixels, til::size& size) noexcept override
    {
        Log::Comment(L"DecodeImageToBgra MOCK called...");
        _decodeImageCallCount++;
        if (!_decodeImageSucceeds || data.empty())
        {
            return false;
        }
        // Return a fixed 2x2 opaque blue image so tests can verify the PNG path.
        size = { 2, 2 };
        // When asked, return an inconsistent pixel count (3 != 2*2) to exercise the
        // adapter's host-contract guard.
        pixels.assign(_decodeImageMismatched ? 3 : 4, RGBQUAD{ 255, 0, 0, 255 });
        return true;
    }

    til::size GetCellSize() const noexcept override
    {
        return _cellSize;
    }

    til::read_file_result ReadLocalFile(const std::wstring_view path, uint64_t offset, uint64_t size, bool deleteAfter, const std::wstring_view deleteNameMarker, std::vector<uint8_t>& out) noexcept override
    {
        Log::Comment(L"ReadLocalFile MOCK called...");
        _readLocalFileCallCount++;
        _lastKittyFilePath = std::wstring{ path };
        _lastKittyFileOffset = offset;
        _lastKittyFileSize = size;
        _lastKittyFileDeleteAfter = deleteAfter;
        _lastKittyFileDeleteNameMarker = std::wstring{ deleteNameMarker };
        if (!_readLocalFileSucceeds)
        {
            return _readLocalFileResult;
        }
        // Return a synthetic image payload (not the real file contents) so unit tests
        // never touch the filesystem. Tests set _kittyFileBytes to match their f=/s=/v=.
        out = _kittyFileBytes;
        if (deleteAfter)
        {
            _deleteLocalFileCallCount++;
        }
        return til::read_file_result::ok;
    }

    Microsoft::Console::Utils::ReadSharedMemoryResult ReadSharedMemory(const std::wstring_view name, uint64_t offset, uint64_t size, std::vector<uint8_t>& out) noexcept override
    {
        Log::Comment(L"ReadSharedMemory MOCK called...");
        _readSharedMemoryCallCount++;
        _lastKittySharedMemoryName = std::wstring{ name };
        _lastKittySharedMemoryOffset = offset;
        _lastKittySharedMemorySize = size;
        if (!_readSharedMemorySucceeds)
        {
            return _readSharedMemoryResult;
        }
        if (offset > _kittySharedMemoryBytes.size())
        {
            out.clear();
            return Microsoft::Console::Utils::ReadSharedMemoryResult::invalid;
        }
        const auto available = static_cast<uint64_t>(_kittySharedMemoryBytes.size()) - offset;
        if (size != 0 && size > available)
        {
            out.clear();
            return Microsoft::Console::Utils::ReadSharedMemoryResult::invalid;
        }
        const auto count = gsl::narrow_cast<size_t>(size == 0 ? available : size);
        const auto begin = _kittySharedMemoryBytes.begin() + gsl::narrow_cast<size_t>(offset);
        out.assign(begin, begin + count);
        return Microsoft::Console::Utils::ReadSharedMemoryResult::ok;
    }

    void PrepData()
    {
        PrepData(CursorDirection::UP); // if called like this, the cursor direction doesn't matter.
    }

    void PrepData(CursorDirection dir)
    {
        switch (dir)
        {
        case CursorDirection::UP:
            return PrepData(CursorX::LEFT, CursorY::TOP);
        case CursorDirection::DOWN:
            return PrepData(CursorX::LEFT, CursorY::BOTTOM);
        case CursorDirection::LEFT:
            return PrepData(CursorX::LEFT, CursorY::TOP);
        case CursorDirection::RIGHT:
            return PrepData(CursorX::RIGHT, CursorY::TOP);
        case CursorDirection::NEXTLINE:
            return PrepData(CursorX::LEFT, CursorY::BOTTOM);
        case CursorDirection::PREVLINE:
            return PrepData(CursorX::LEFT, CursorY::TOP);
        }
    }

    void PrepData(CursorX xact, CursorY yact)
    {
        Log::Comment(L"Resetting mock data state.");

        // APIs succeed by default
        _returnResponseResult = TRUE;
        _returnResponseCallCount = 0;

        _textBuffer = std::make_unique<TextBuffer>(til::size{ 100, 600 }, TextAttribute{}, 0, false, &_renderer);

        // Viewport sitting in the "middle" of the buffer somewhere (so all sides have excess buffer around them)
        _viewport.top = 20;
        _viewport.bottom = 49;
        _viewport.left = 30;
        _viewport.right = 59;

        // Call cursor positions separately
        PrepCursor(xact, yact);

        // Attribute default is gray on black.
        _textBuffer->SetCurrentAttributes(TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED });
        _expectedAttribute = _textBuffer->GetCurrentAttributes();

        _response.clear();
        _retainResponse = false;
        _viewportPositions.clear();
        _bufferRotations.clear();
        _mainImagesOnUseMain.reset();
    }

    void PrepCursor(CursorX xact, CursorY yact)
    {
        Log::Comment(L"Adjusting cursor within viewport... Expected will match actual when done.");

        til::point cursorPos;
        const auto bufferSize = _textBuffer->GetSize().Dimensions();

        switch (xact)
        {
        case CursorX::LEFT:
            Log::Comment(L"Cursor set to left edge of buffer.");
            cursorPos.x = 0;
            break;
        case CursorX::RIGHT:
            Log::Comment(L"Cursor set to right edge of buffer.");
            cursorPos.x = bufferSize.width - 1;
            break;
        case CursorX::XCENTER:
            Log::Comment(L"Cursor set to centered X of buffer.");
            cursorPos.x = bufferSize.width / 2;
            break;
        }

        switch (yact)
        {
        case CursorY::TOP:
            Log::Comment(L"Cursor set to top edge of viewport.");
            cursorPos.y = _viewport.top;
            break;
        case CursorY::BOTTOM:
            Log::Comment(L"Cursor set to bottom edge of viewport.");
            cursorPos.y = _viewport.bottom - 1;
            break;
        case CursorY::YCENTER:
            Log::Comment(L"Cursor set to centered Y of viewport.");
            cursorPos.y = _viewport.top + ((_viewport.bottom - _viewport.top) / 2);
            break;
        }

        _textBuffer->GetCursor().SetPosition(cursorPos);
        _expectedCursorPos = cursorPos;
    }

    static void MakeSubParamsAndRanges(std::initializer_list<std::initializer_list<const VTParameter>> subParamList, _Out_ std::vector<VTParameter>& subParams, _Out_ std::vector<std::pair<BYTE, BYTE>>& subParamRanges)
    {
        // Args are a list of lists of VTParameters:
        //    { {P1S1, P1S2, P1S3, ... }, { P2S1, P2S2, P2S3, ... } ... }
        //
        // P1 and P2 denotes the parameters, while S1, S2, S3 denotes the
        // subparameters of the corresponding parameter.
        size_t totalSubParams = 0;
        subParams.clear();
        subParamRanges.clear();
        for (const auto& it : subParamList)
        {
            subParams.insert(subParams.end(), it.begin(), it.end());
            subParamRanges.push_back({ gsl::narrow_cast<BYTE>(totalSubParams), gsl::narrow_cast<BYTE>(it.size() + totalSubParams) });
            totalSubParams += it.size();
        }
    }

    void ValidateExpectedCursorPos()
    {
        VERIFY_ARE_EQUAL(_expectedCursorPos, _textBuffer->GetCursor().GetPosition());
    }

    void ValidateExpectedAttributes()
    {
        VERIFY_ARE_EQUAL(_expectedAttribute, _textBuffer->GetCurrentAttributes());
    }

    void ValidateInputEvent(_In_ PCWSTR pwszExpectedResponse)
    {
        VERIFY_ARE_EQUAL(pwszExpectedResponse, _response);
    }

    ~TestGetSet() = default;

    static const WCHAR s_wchErase = (WCHAR)0x20;
    static const WCHAR s_wchDefault = L'Z';
    static const WORD s_wAttrErase = FOREGROUND_BLUE | FOREGROUND_GREEN | BACKGROUND_RED | BACKGROUND_INTENSITY;
    static const WORD s_wDefaultAttribute = 0;
    static const WORD s_defaultFill = FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED; // dark gray on black.

    std::wstring _response;
    bool _retainResponse{ false };
    std::vector<til::point> _viewportPositions;
    std::vector<int> _bufferRotations;
    std::unique_ptr<ImageCollection> _mainImagesOnUseMain;

    auto EnableInputRetentionInScope()
    {
        auto oldRetainValue{ _retainResponse };
        _retainResponse = true;
        return wil::scope_exit([oldRetainValue, this] {
            _retainResponse = oldRetainValue;
        });
    }

    StateMachine* _stateMachine;
    DummyRenderer _renderer;
    std::unique_ptr<TextBuffer> _textBuffer;
    til::inclusive_rect _viewport;

    til::point _expectedCursorPos;

    TextAttribute _expectedAttribute = {};
    unsigned int _expectedCodePage = 0;
    bool _isPty = false;

    bool _returnResponseResult = false;
    size_t _returnResponseCallCount = 0;

    bool _decodeImageSucceeds = true;
    bool _decodeImageMismatched = false;
    int _decodeImageCallCount = 0;
    til::size _cellSize{ 10, 20 };

    // Kitty file-transmission (t=f / t=t) mock state. The mock returns synthetic bytes
    // instead of reading the filesystem, and records what the adapter requested so
    // tests can assert path/offset/size/delete plumbing without touching real files.
    bool _readLocalFileSucceeds = true;
    til::read_file_result _readLocalFileResult{ til::read_file_result::read_error };
    int _readLocalFileCallCount = 0;
    int _deleteLocalFileCallCount = 0;
    std::wstring _lastKittyFilePath;
    uint64_t _lastKittyFileOffset = 0;
    uint64_t _lastKittyFileSize = 0;
    bool _lastKittyFileDeleteAfter = false;
    std::wstring _lastKittyFileDeleteNameMarker;
    std::vector<uint8_t> _kittyFileBytes{ 255, 0, 0 }; // default: 1x1 red RGB (f=24,s=1,v=1)

    // Kitty shared-memory transmission (t=s) mock state.
    bool _readSharedMemorySucceeds = true;
    Microsoft::Console::Utils::ReadSharedMemoryResult _readSharedMemoryResult{ Microsoft::Console::Utils::ReadSharedMemoryResult::read_error };
    int _readSharedMemoryCallCount = 0;
    std::wstring _lastKittySharedMemoryName;
    uint64_t _lastKittySharedMemoryOffset = 0;
    uint64_t _lastKittySharedMemorySize = 0;
    std::vector<uint8_t> _kittySharedMemoryBytes{ 255, 0, 0 };

    til::enumset<Mode> _systemMode{ Mode::AutoWrap };

    bool _setWindowTitleResult = false;
    std::wstring_view _expectedWindowTitle{};
    bool _setCodePageResult = false;
    bool _expectedShowWindow = false;

    std::wstring _expectedMenuJson{};
    unsigned int _expectedReplaceLength = 0;

    std::function<void()> _timedContentHandler;
    std::optional<std::chrono::steady_clock::time_point> _timedContentDeadline;
    bool _failTimedContentUpdate = false;

private:
    HANDLE _hCon;
};

namespace
{
    // A Kitty graphics command paired with the exact acknowledgement it must produce.
    // Whole families of these share one shape -- send the command, expect the ack -- so each
    // family rides a single index-driven TEST_METHOD (see ArrayIndexTaefAdapterSource) instead
    // of one near-identical method apiece.
    struct KittyGraphicsCase
    {
        std::wstring_view name;
        const wchar_t* input;
        const wchar_t* expected;
    };

    // Malformed commands each report one specific error acknowledgement.
    constexpr KittyGraphicsCase kittyErrorCases[] = {
        { L"put unknown id", L"\x1b_Ga=p,i=50;\x1b\\", L"\x1b_Gi=50;ENOENT:image not found\x1b\\" },
        { L"i and I together", L"\x1b_Ga=t,i=2,I=3;\x1b\\", L"\x1b_Gi=2;EINVAL:i and I are mutually exclusive\x1b\\" },
        { L"unknown action", L"\x1b_Ga=z,i=4;\x1b\\", L"\x1b_Gi=4;EINVAL:unknown action\x1b\\" },
        { L"payload size mismatch", L"\x1b_Ga=t,i=3,f=24,s=2,v=2;AQIDBA==\x1b\\", L"\x1b_Gi=3;EINVAL:payload size mismatch\x1b\\" },
        { L"bad base64 length", L"\x1b_Ga=t,i=4,f=32,s=1,v=1;AAA\x1b\\", L"\x1b_Gi=4;EINVAL:bad payload\x1b\\" },
        { L"invalid base64 char", L"\x1b_Ga=t,i=7,f=100;A@==\x1b\\", L"\x1b_Gi=7;EINVAL:bad payload\x1b\\" },
        { L"non-ascii payload", L"\x1b_Ga=t,i=8,f=100;\u00FF\u00FF\u00FF\u00FF\x1b\\", L"\x1b_Gi=8;EINVAL:bad payload\x1b\\" },
        { L"query invalid payload", L"\x1b_Ga=q,i=5,f=100;AAA\x1b\\", L"\x1b_Gi=5;EINVAL:bad payload\x1b\\" },
        { L"unsupported format", L"\x1b_Ga=t,i=6,f=99;\x1b\\", L"\x1b_Gi=6;EINVAL:unsupported format\x1b\\" },
        { L"unsupported compression", L"\x1b_Ga=t,i=7,o=x;\x1b\\", L"\x1b_Gi=7;EINVAL:unsupported compression\x1b\\" },
        { L"overflow dimensions", L"\x1b_Ga=t,i=14,f=32,s=2147483648,v=2147483648;AQIDBA==\x1b\\", L"\x1b_Gi=14;EFBIG:image dimensions exceed renderer limit\x1b\\" },
        { L"renderer dimension limit", L"\x1b_Ga=t,i=15,f=32,s=8193,v=1;AQIDBA==\x1b\\", L"\x1b_Gi=15;EFBIG:image dimensions exceed renderer limit\x1b\\" },
        { L"semicolon in payload", L"\x1b_Ga=t,i=1,f=100;AAAA;BBBB\x1b\\", L"\x1b_Gi=1;EINVAL:bad payload\x1b\\" },
        { L"missing dimensions", L"\x1b_Ga=t,i=1,f=24;AAAA\x1b\\", L"\x1b_Gi=1;EINVAL:missing dimensions\x1b\\" },
        { L"unsupported medium", L"\x1b_Ga=t,i=1,f=24,s=1,v=1,t=x;AAAA\x1b\\", L"\x1b_Gi=1;EINVAL:unsupported transmission medium\x1b\\" },
        { L"malformed o=z stream", L"\x1b_Ga=T,i=1,f=100,o=z;iVBORw0K\x1b\\", L"\x1b_Gi=1;EINVAL:invalid compressed data\x1b\\" },
        { L"unsupported delete target", L"\x1b_Ga=d,d=b,i=5;\x1b\\", L"\x1b_Gi=5;EINVAL:unsupported delete target\x1b\\" },
        { L"delete by id needs i", L"\x1b_Ga=d,d=i;\x1b\\", L"\x1b_G;EINVAL:delete by id requires i\x1b\\" },
        { L"q=1 does not suppress error", L"\x1b_Ga=p,i=77,q=1;\x1b\\", L"\x1b_Gi=77;ENOENT:image not found\x1b\\" },
        { L"relative missing parent", L"\x1b_Ga=T,i=2,p=1,P=99,Q=1,H=0,V=0,f=24,s=1,v=1;/wAA\x1b\\", L"\x1b_Gi=2,p=1;ENOPARENT:relative parent not found\x1b\\" },
    };

    // Well-formed (or gracefully tolerated) requests each echo the expected OK acknowledgement.
    constexpr KittyGraphicsCase kittyAcceptedCases[] = {
        { L"explicit id echoed", L"\x1b_Gi=1,a=t,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=1;OK\x1b\\" },
        { L"large id echoed", L"\x1b_Ga=t,i=42,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=42;OK\x1b\\" },
        { L"number assigns id", L"\x1b_GI=7,a=t,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=1,I=7;OK\x1b\\" },
        { L"query validates ok", L"\x1b_Ga=q,i=99,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=99;OK\x1b\\" },
        { L"rgb payload size matches", L"\x1b_Ga=t,i=2,f=24,s=2,v=2;AAAAAAAAAAAAAAAA\x1b\\", L"\x1b_Gi=2;OK\x1b\\" },
        { L"rgba payload size matches", L"\x1b_Ga=t,i=1,f=32,s=1,v=1;AQIDBA==\x1b\\", L"\x1b_Gi=1;OK\x1b\\" },
        { L"multi-char keys ignored", L"\x1b_Ga=t,ab=5,zz,i=1,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=1;OK\x1b\\" },
        { L"PNG f=100 skips raw size check", L"\x1b_Ga=t,i=5,f=100,s=1,v=1;AQIDBA==\x1b\\", L"\x1b_Gi=5;OK\x1b\\" },
        { L"overflow id clamped to uint32 max", L"\x1b_Ga=t,i=99999999999999999999,f=24,s=1,v=1;AAAA\x1b\\", L"\x1b_Gi=4294967295;OK\x1b\\" },
        { L"single-pad base64 accepted", L"\x1b_Ga=t,i=12,f=32,s=2,v=1;AAAAAAAAAAA=\x1b\\", L"\x1b_Gi=12;OK\x1b\\" },
    };

    // Malformed zlib (RFC 1950) streams that _inflateZlib must reject. Each row is the raw
    // resource bytes; the shared shape -- feed the bytes, expect false -- rides one
    // index-driven TEST_METHOD instead of one method apiece.
    struct KittyInflateRejectCase
    {
        std::wstring_view name;
        std::vector<uint8_t> bytes;
    };

    const std::vector<KittyInflateRejectCase> kittyInflateRejectCases = {
        { L"raw deflate, no zlib wrapper", { 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00 } },
        // c12 with the low byte of the trailing Adler-32 flipped (0x4f ^ 0xff == 0xb0).
        { L"corrupt adler-32 trailer", { 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0xb0 } },
        { L"header too short", { 0x78, 0xda, 0x00 } },
        // CMF=0x78, FLG=0x00 -> (0x7800 % 31) != 0 -> FCHECK fails.
        { L"bad FCHECK header", { 0x78, 0x00, 0x01, 0x00, 0x00, 0x00 } },
        // c12 with an extra 0x00 spliced in before the 4-byte checksum.
        { L"trailing garbage before adler", { 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x00, 0x01, 0x78, 0x00, 0x4f } },
        { L"inflates to zero bytes", { 0x78, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01 } },
        { L"six-byte empty deflate body", { 0x78, 0x9c, 0x00, 0x00, 0x00, 0x01 } },
        { L"FDICT preset-dictionary header", { 0x78, 0xbb, 0x04, 0x09, 0x01, 0xa5, 0x63, 0x64, 0x62, 0x06, 0x00, 0x00, 0x0d, 0x00, 0x07 } },
        { L"truncated deflate stream", { 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x01, 0x78, 0x00, 0x4f } },
    };
}

extern "C" HRESULT __declspec(dllexport) __cdecl KittyGraphicsErrorDataSource(IDataSource** ppDataSource, void*)
{
    return Microsoft::WRL::MakeAndInitialize<ArrayIndexTaefAdapterSource>(ppDataSource, std::size(kittyErrorCases));
}

extern "C" HRESULT __declspec(dllexport) __cdecl KittyGraphicsAcceptedDataSource(IDataSource** ppDataSource, void*)
{
    return Microsoft::WRL::MakeAndInitialize<ArrayIndexTaefAdapterSource>(ppDataSource, std::size(kittyAcceptedCases));
}

extern "C" HRESULT __declspec(dllexport) __cdecl KittyInflateRejectDataSource(IDataSource** ppDataSource, void*)
{
    return Microsoft::WRL::MakeAndInitialize<ArrayIndexTaefAdapterSource>(ppDataSource, kittyInflateRejectCases.size());
}

class AdapterTest
{
public:
    TEST_CLASS(AdapterTest);

    TEST_METHOD_SETUP(SetupMethods)
    {
        auto fSuccess = true;

        auto api = std::make_unique<TestGetSet>();
        fSuccess = api.get() != nullptr;
        if (fSuccess)
        {
            _testGetSet = std::move(api);
            _terminalInput = TerminalInput{};
            auto& renderer = _testGetSet->_renderer;
            auto& renderSettings = renderer._renderSettings;
            auto adapter = std::make_unique<AdaptDispatch>(*_testGetSet, &renderer, renderSettings, _terminalInput);

            fSuccess = adapter.get() != nullptr;
            if (fSuccess)
            {
                _pDispatch = adapter.get();
                auto engine = std::make_unique<OutputStateMachineEngine>(std::move(adapter));
                _stateMachine = std::make_unique<StateMachine>(std::move(engine));
                _testGetSet->_stateMachine = _stateMachine.get();
            }
        }
        return fSuccess;
    }

    TEST_METHOD_CLEANUP(CleanupMethods)
    {
        _stateMachine.reset();
        _pDispatch = nullptr;
        _testGetSet = nullptr;
        return true;
    }

    TEST_METHOD(CursorMovementTest)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:uiDirection", L"{0, 1, 2, 3, 4, 5}") // These values align with the CursorDirection enum class to try all the directions.
        END_TEST_METHOD_PROPERTIES()

        Log::Comment(L"Starting test...");

        // Used to switch between the various function options.
        typedef void (AdaptDispatch::*CursorMoveFunc)(VTInt);
        CursorMoveFunc moveFunc = nullptr;

        // Modify variables based on directionality of this test
        CursorDirection direction;
        size_t dir;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"uiDirection", dir));
        direction = (CursorDirection)dir;

        switch (direction)
        {
        case CursorDirection::UP:
            Log::Comment(L"Testing up direction.");
            moveFunc = &AdaptDispatch::CursorUp;
            break;
        case CursorDirection::DOWN:
            Log::Comment(L"Testing down direction.");
            moveFunc = &AdaptDispatch::CursorDown;
            break;
        case CursorDirection::RIGHT:
            Log::Comment(L"Testing right direction.");
            moveFunc = &AdaptDispatch::CursorForward;
            break;
        case CursorDirection::LEFT:
            Log::Comment(L"Testing left direction.");
            moveFunc = &AdaptDispatch::CursorBackward;
            break;
        case CursorDirection::NEXTLINE:
            Log::Comment(L"Testing next line direction.");
            moveFunc = &AdaptDispatch::CursorNextLine;
            break;
        case CursorDirection::PREVLINE:
            Log::Comment(L"Testing prev line direction.");
            moveFunc = &AdaptDispatch::CursorPrevLine;
            break;
        }

        if (moveFunc == nullptr)
        {
            VERIFY_FAIL();
            return;
        }

        // success cases
        // place cursor in top left. moving up is expected to go nowhere (it should get bounded by the viewport)
        Log::Comment(L"Test 1: Cursor doesn't move when placed in corner of viewport.");
        _testGetSet->PrepData(direction);

        (_pDispatch->*moveFunc)(1);
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Test 1b: Cursor moves to left of line with next/prev line command when cursor can't move higher/lower.");

        auto fDoTest1b = false;

        switch (direction)
        {
        case CursorDirection::NEXTLINE:
            _testGetSet->PrepData(CursorX::RIGHT, CursorY::BOTTOM);
            fDoTest1b = true;
            break;
        case CursorDirection::PREVLINE:
            _testGetSet->PrepData(CursorX::RIGHT, CursorY::TOP);
            fDoTest1b = true;
            break;
        }

        if (fDoTest1b)
        {
            _testGetSet->_expectedCursorPos.x = 0;
            (_pDispatch->*moveFunc)(1);
            _testGetSet->ValidateExpectedCursorPos();
        }
        else
        {
            Log::Comment(L"Test not applicable to direction selected. Skipping.");
        }

        // place cursor lower, move up 1.
        Log::Comment(L"Test 2: Cursor moves 1 in the correct direction from viewport.");
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        switch (direction)
        {
        case CursorDirection::UP:
            _testGetSet->_expectedCursorPos.y--;
            break;
        case CursorDirection::DOWN:
            _testGetSet->_expectedCursorPos.y++;
            break;
        case CursorDirection::RIGHT:
            _testGetSet->_expectedCursorPos.x++;
            break;
        case CursorDirection::LEFT:
            _testGetSet->_expectedCursorPos.x--;
            break;
        case CursorDirection::NEXTLINE:
            _testGetSet->_expectedCursorPos.y++;
            _testGetSet->_expectedCursorPos.x = 0;
            break;
        case CursorDirection::PREVLINE:
            _testGetSet->_expectedCursorPos.y--;
            _testGetSet->_expectedCursorPos.x = 0;
            break;
        }

        (_pDispatch->*moveFunc)(1);
        _testGetSet->ValidateExpectedCursorPos();

        // place cursor and move it up too far. It should get bounded by the viewport.
        Log::Comment(L"Test 3: Cursor moves and gets stuck at viewport when started away from edges and moved beyond edges.");
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        // Bottom and right viewports are -1 because those two sides are specified to be 1 outside the viewable area.

        switch (direction)
        {
        case CursorDirection::UP:
            _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.top;
            break;
        case CursorDirection::DOWN:
            _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.bottom - 1;
            break;
        case CursorDirection::RIGHT:
            _testGetSet->_expectedCursorPos.x = _testGetSet->_textBuffer->GetSize().Dimensions().width - 1;
            break;
        case CursorDirection::LEFT:
            _testGetSet->_expectedCursorPos.x = 0;
            break;
        case CursorDirection::NEXTLINE:
            _testGetSet->_expectedCursorPos.x = 0;
            _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.bottom - 1;
            break;
        case CursorDirection::PREVLINE:
            _testGetSet->_expectedCursorPos.x = 0;
            _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.top;
            break;
        }

        (_pDispatch->*moveFunc)(100);
        _testGetSet->ValidateExpectedCursorPos();
    }

    TEST_METHOD(CursorPositionTest)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Place cursor within the viewport. Start from top left, move to middle.");
        _testGetSet->PrepData(CursorX::LEFT, CursorY::TOP);

        auto sCol = (_testGetSet->_viewport.right - _testGetSet->_viewport.left) / 2;
        auto sRow = (_testGetSet->_viewport.bottom - _testGetSet->_viewport.top) / 2;

        // The X coordinate is unaffected by the viewport.
        _testGetSet->_expectedCursorPos.x = sCol - 1;
        _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.top + (sRow - 1);

        _pDispatch->CursorPosition(sRow, sCol);
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Test 2: Move to 0, 0 (which is 1,1 in VT speak)");
        _testGetSet->PrepData(CursorX::RIGHT, CursorY::BOTTOM);

        // The X coordinate is unaffected by the viewport.
        _testGetSet->_expectedCursorPos.x = 0;
        _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.top;

        _pDispatch->CursorPosition(1, 1);
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Test 3: Move beyond rectangle (down/right too far). Should be bounded back in.");
        _testGetSet->PrepData(CursorX::LEFT, CursorY::TOP);

        sCol = (_testGetSet->_textBuffer->GetSize().Dimensions().width) * 2;
        sRow = (_testGetSet->_viewport.bottom - _testGetSet->_viewport.top) * 2;

        _testGetSet->_expectedCursorPos.x = _testGetSet->_textBuffer->GetSize().Dimensions().width - 1;
        _testGetSet->_expectedCursorPos.y = _testGetSet->_viewport.bottom - 1;

        _pDispatch->CursorPosition(sRow, sCol);
        _testGetSet->ValidateExpectedCursorPos();
    }

    TEST_METHOD(CursorSingleDimensionMoveTest)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:uiDirection", L"{0, 1}") // These values align with the CursorDirection enum class to try all the directions.
        END_TEST_METHOD_PROPERTIES()

        Log::Comment(L"Starting test...");

        //// Used to switch between the various function options.
        typedef void (AdaptDispatch::*CursorMoveFunc)(VTInt);
        CursorMoveFunc moveFunc = nullptr;
        auto sRangeEnd = 0;
        auto sRangeStart = 0;
        til::CoordType* psCursorExpected = nullptr;

        // Modify variables based on directionality of this test
        AbsolutePosition direction;
        size_t dir;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"uiDirection", dir));
        direction = (AbsolutePosition)dir;
        _testGetSet->PrepData();

        switch (direction)
        {
        case AbsolutePosition::CursorHorizontal:
            Log::Comment(L"Testing cursor horizontal movement.");
            sRangeEnd = _testGetSet->_textBuffer->GetSize().Dimensions().width;
            sRangeStart = 0;
            psCursorExpected = &_testGetSet->_expectedCursorPos.x;
            moveFunc = &AdaptDispatch::CursorHorizontalPositionAbsolute;
            break;
        case AbsolutePosition::VerticalLine:
            Log::Comment(L"Testing vertical line movement.");
            sRangeEnd = _testGetSet->_viewport.bottom;
            sRangeStart = _testGetSet->_viewport.top;
            psCursorExpected = &_testGetSet->_expectedCursorPos.y;
            moveFunc = &AdaptDispatch::VerticalLinePositionAbsolute;
            break;
        }

        if (moveFunc == nullptr || psCursorExpected == nullptr)
        {
            VERIFY_FAIL();
            return;
        }

        Log::Comment(L"Test 1: Place cursor within the viewport. Start from top left, move to middle.");
        _testGetSet->PrepData(CursorX::LEFT, CursorY::TOP);

        auto sVal = (sRangeEnd - sRangeStart) / 2;

        *psCursorExpected = sRangeStart + (sVal - 1);

        (_pDispatch->*moveFunc)(sVal);
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Test 2: Move to 0 (which is 1 in VT speak)");
        _testGetSet->PrepData(CursorX::RIGHT, CursorY::BOTTOM);

        *psCursorExpected = sRangeStart;
        sVal = 1;

        (_pDispatch->*moveFunc)(sVal);
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Test 3: Move beyond rectangle (down/right too far). Should be bounded back in.");
        _testGetSet->PrepData(CursorX::LEFT, CursorY::TOP);

        sVal = (sRangeEnd - sRangeStart) * 2;

        *psCursorExpected = sRangeEnd - 1;

        (_pDispatch->*moveFunc)(sVal);
        _testGetSet->ValidateExpectedCursorPos();
    }

    TEST_METHOD(CursorSaveRestoreTest)
    {
        Log::Comment(L"Starting test...");

        til::point coordExpected;

        Log::Comment(L"Test 1: Restore with no saved data should move to top-left corner, the null/default position.");

        // Move cursor to top left and save off expected position.
        _testGetSet->PrepData(CursorX::LEFT, CursorY::TOP);
        coordExpected = _testGetSet->_expectedCursorPos;

        // Then move cursor to the middle and reset the expected to the top left.
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);
        _testGetSet->_expectedCursorPos = coordExpected;

        // Attributes are restored to defaults.
        _testGetSet->_expectedAttribute = {};

        _pDispatch->CursorRestoreState();
        _testGetSet->ValidateExpectedCursorPos();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Place cursor in center. Save. Move cursor to corner. Restore. Should come back to center.");
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);
        _pDispatch->CursorSaveState();
        _testGetSet->ValidateExpectedCursorPos();

        Log::Comment(L"Backup expected cursor (in the middle). Move cursor to corner. Then re-set expected cursor to middle.");
        // save expected cursor position
        coordExpected = _testGetSet->_expectedCursorPos;

        // adjust cursor to corner
        _testGetSet->PrepData(CursorX::LEFT, CursorY::BOTTOM);

        // restore expected cursor position to center.
        _testGetSet->_expectedCursorPos = coordExpected;

        _pDispatch->CursorRestoreState();
        _testGetSet->ValidateExpectedCursorPos();
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(CursorHideShowTest)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:fStartingVis", L"{TRUE, FALSE}")
            TEST_METHOD_PROPERTY(L"Data:fEndingVis", L"{TRUE, FALSE}")
        END_TEST_METHOD_PROPERTIES()

        Log::Comment(L"Starting test...");

        // Modify variables based on permutations of this test.
        bool fStart;
        bool fEnd;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"fStartingVis", fStart));
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"fEndingVis", fEnd));

        Log::Comment(L"Verify successful API call modifies visibility state.");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsVisible(fStart);
        if (fEnd)
        {
            _pDispatch->SetMode(DispatchTypes::DECTCEM_TextCursorEnableMode);
        }
        else
        {
            _pDispatch->ResetMode(DispatchTypes::DECTCEM_TextCursorEnableMode);
        }
        VERIFY_ARE_EQUAL(fEnd, _testGetSet->_textBuffer->GetCursor().IsVisible());
    }

    TEST_METHOD(GraphicsBaseTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Send no options.");

        _testGetSet->PrepData();

        VTParameter rgOptions[16];
        size_t cOptions = 0;

        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(GraphicsSingleTests)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:uiGraphicsOptions", L"{0, 1, 2, 4, 7, 8, 9, 21, 22, 24, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 39, 40, 41, 42, 43, 44, 45, 46, 47, 49, 53, 55, 90, 91, 92, 93, 94, 95, 96, 97, 100, 101, 102, 103, 104, 105, 106, 107}") // corresponds to options in DispatchTypes::GraphicsOptions
        END_TEST_METHOD_PROPERTIES()

        Log::Comment(L"Starting test...");
        _testGetSet->PrepData();

        // Modify variables based on type of this test
        DispatchTypes::GraphicsOptions graphicsOption;
        size_t uiGraphicsOption;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"uiGraphicsOptions", uiGraphicsOption));
        graphicsOption = (DispatchTypes::GraphicsOptions)uiGraphicsOption;

        VTParameter rgOptions[16];
        size_t cOptions = 1;
        rgOptions[0] = graphicsOption;

        TextAttribute startingAttribute;
        switch (graphicsOption)
        {
        case DispatchTypes::GraphicsOptions::Off:
            Log::Comment(L"Testing graphics 'Off/Reset'");
            startingAttribute = TextAttribute{ (WORD)~_testGetSet->s_defaultFill };
            _testGetSet->_expectedAttribute = TextAttribute{};
            break;
        case DispatchTypes::GraphicsOptions::Intense:
            Log::Comment(L"Testing graphics 'Intense'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetIntense(true);
            break;
        case DispatchTypes::GraphicsOptions::RGBColorOrFaint:
            Log::Comment(L"Testing graphics 'Faint'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetFaint(true);
            break;
        case DispatchTypes::GraphicsOptions::Underline:
            Log::Comment(L"Testing graphics 'Underline'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
            break;
        case DispatchTypes::GraphicsOptions::DoublyUnderlined:
            Log::Comment(L"Testing graphics 'Doubly Underlined'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
            break;
        case DispatchTypes::GraphicsOptions::Overline:
            Log::Comment(L"Testing graphics 'Overline'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ COMMON_LVB_GRID_HORIZONTAL };
            break;
        case DispatchTypes::GraphicsOptions::Negative:
            Log::Comment(L"Testing graphics 'Negative'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ COMMON_LVB_REVERSE_VIDEO };
            break;
        case DispatchTypes::GraphicsOptions::Invisible:
            Log::Comment(L"Testing graphics 'Invisible'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetInvisible(true);
            break;
        case DispatchTypes::GraphicsOptions::CrossedOut:
            Log::Comment(L"Testing graphics 'Crossed Out'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetCrossedOut(true);
            break;
        case DispatchTypes::GraphicsOptions::NotIntenseOrFaint:
            Log::Comment(L"Testing graphics 'No Intense or Faint'");
            startingAttribute = TextAttribute{ 0 };
            startingAttribute.SetIntense(true);
            startingAttribute.SetFaint(true);
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::NoUnderline:
            Log::Comment(L"Testing graphics 'No Underline'");
            startingAttribute = TextAttribute{ 0 };
            startingAttribute.SetUnderlineStyle(UnderlineStyle::CurlyUnderlined);
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::NoOverline:
            Log::Comment(L"Testing graphics 'No Overline'");
            startingAttribute = TextAttribute{ COMMON_LVB_GRID_HORIZONTAL };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::Positive:
            Log::Comment(L"Testing graphics 'Positive'");
            startingAttribute = TextAttribute{ COMMON_LVB_REVERSE_VIDEO };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::Visible:
            Log::Comment(L"Testing graphics 'Visible'");
            startingAttribute = TextAttribute{ 0 };
            startingAttribute.SetInvisible(true);
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::NotCrossedOut:
            Log::Comment(L"Testing graphics 'Not Crossed Out'");
            startingAttribute = TextAttribute{ 0 };
            startingAttribute.SetCrossedOut(true);
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            break;
        case DispatchTypes::GraphicsOptions::ForegroundBlack:
            Log::Comment(L"Testing graphics 'Foreground Color Black'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLACK);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundBlue:
            Log::Comment(L"Testing graphics 'Foreground Color Blue'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLUE);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundGreen:
            Log::Comment(L"Testing graphics 'Foreground Color Green'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundCyan:
            Log::Comment(L"Testing graphics 'Foreground Color Cyan'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_CYAN);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundRed:
            Log::Comment(L"Testing graphics 'Foreground Color Red'");
            startingAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundMagenta:
            Log::Comment(L"Testing graphics 'Foreground Color Magenta'");
            startingAttribute = TextAttribute{ FOREGROUND_GREEN | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_MAGENTA);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundYellow:
            Log::Comment(L"Testing graphics 'Foreground Color Yellow'");
            startingAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_YELLOW);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundWhite:
            Log::Comment(L"Testing graphics 'Foreground Color White'");
            startingAttribute = TextAttribute{ FOREGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_WHITE);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundDefault:
            Log::Comment(L"Testing graphics 'Foreground Color Default'");
            startingAttribute = TextAttribute{ (WORD)~_testGetSet->s_wDefaultAttribute }; // set the current attribute to the opposite of default so we can ensure all relevant bits flip.
            // To get expected value, take what we started with and change ONLY the background series of bits to what the Default says.
            _testGetSet->_expectedAttribute = startingAttribute; // expect = starting
            _testGetSet->_expectedAttribute.SetDefaultForeground(); // set the foreground as default
            break;
        case DispatchTypes::GraphicsOptions::BackgroundBlack:
            Log::Comment(L"Testing graphics 'Background Color Black'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_GREEN | BACKGROUND_BLUE | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_BLACK);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundBlue:
            Log::Comment(L"Testing graphics 'Background Color Blue'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_GREEN | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_BLUE);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundGreen:
            Log::Comment(L"Testing graphics 'Background Color Green'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_BLUE | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_GREEN);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundCyan:
            Log::Comment(L"Testing graphics 'Background Color Cyan'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_CYAN);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundRed:
            Log::Comment(L"Testing graphics 'Background Color Red'");
            startingAttribute = TextAttribute{ BACKGROUND_BLUE | BACKGROUND_GREEN | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_RED);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundMagenta:
            Log::Comment(L"Testing graphics 'Background Color Magenta'");
            startingAttribute = TextAttribute{ BACKGROUND_GREEN | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_MAGENTA);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundYellow:
            Log::Comment(L"Testing graphics 'Background Color Yellow'");
            startingAttribute = TextAttribute{ BACKGROUND_BLUE | BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_YELLOW);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundWhite:
            Log::Comment(L"Testing graphics 'Background Color White'");
            startingAttribute = TextAttribute{ BACKGROUND_INTENSITY };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_WHITE);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundDefault:
            Log::Comment(L"Testing graphics 'Background Color Default'");
            startingAttribute = TextAttribute{ (WORD)~_testGetSet->s_wDefaultAttribute }; // set the current attribute to the opposite of default so we can ensure all relevant bits flip.
            // To get expected value, take what we started with and change ONLY the background series of bits to what the Default says.
            _testGetSet->_expectedAttribute = startingAttribute; // expect = starting
            _testGetSet->_expectedAttribute.SetDefaultBackground(); // set the background as default
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundBlack:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Black'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_BLACK);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundBlue:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Blue'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_BLUE);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundGreen:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Green'");
            startingAttribute = TextAttribute{ FOREGROUND_RED | FOREGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_GREEN);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundCyan:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Cyan'");
            startingAttribute = TextAttribute{ FOREGROUND_RED };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_CYAN);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundRed:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Red'");
            startingAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_RED);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundMagenta:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Magenta'");
            startingAttribute = TextAttribute{ FOREGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_MAGENTA);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundYellow:
            Log::Comment(L"Testing graphics 'Bright Foreground Color Yellow'");
            startingAttribute = TextAttribute{ FOREGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_YELLOW);
            break;
        case DispatchTypes::GraphicsOptions::BrightForegroundWhite:
            Log::Comment(L"Testing graphics 'Bright Foreground Color White'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_WHITE);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundBlack:
            Log::Comment(L"Testing graphics 'Bright Background Color Black'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_GREEN | BACKGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_BLACK);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundBlue:
            Log::Comment(L"Testing graphics 'Bright Background Color Blue'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_BLUE);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundGreen:
            Log::Comment(L"Testing graphics 'Bright Background Color Green'");
            startingAttribute = TextAttribute{ BACKGROUND_RED | BACKGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_GREEN);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundCyan:
            Log::Comment(L"Testing graphics 'Bright Background Color Cyan'");
            startingAttribute = TextAttribute{ BACKGROUND_RED };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_CYAN);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundRed:
            Log::Comment(L"Testing graphics 'Bright Background Color Red'");
            startingAttribute = TextAttribute{ BACKGROUND_BLUE | BACKGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_RED);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundMagenta:
            Log::Comment(L"Testing graphics 'Bright Background Color Magenta'");
            startingAttribute = TextAttribute{ BACKGROUND_GREEN };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_MAGENTA);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundYellow:
            Log::Comment(L"Testing graphics 'Bright Background Color Yellow'");
            startingAttribute = TextAttribute{ BACKGROUND_BLUE };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_YELLOW);
            break;
        case DispatchTypes::GraphicsOptions::BrightBackgroundWhite:
            Log::Comment(L"Testing graphics 'Bright Background Color White'");
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = startingAttribute;
            _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::BRIGHT_WHITE);
            break;
        default:
            VERIFY_FAIL(L"Test not implemented yet!");
            break;
        }

        _testGetSet->_textBuffer->SetCurrentAttributes(startingAttribute);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(GraphicsSingleWithSubParamTests)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:uiGraphicsOptions", L"{4, 38, 48, 58}") // corresponds to options in DispatchTypes::GraphicsOptions
        END_TEST_METHOD_PROPERTIES()

        Log::Comment(L"Starting test...");
        _testGetSet->PrepData();

        // Modify variables based on type of this test
        DispatchTypes::GraphicsOptions graphicsOption;
        std::vector<VTParameter> subParams;
        std::vector<std::pair<BYTE, BYTE>> subParamRanges;
        size_t uiGraphicsOption;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"uiGraphicsOptions", uiGraphicsOption));
        graphicsOption = (DispatchTypes::GraphicsOptions)uiGraphicsOption;

        VTParameter rgOptions[16];
        size_t cOptions = 1;
        rgOptions[0] = graphicsOption;

        TextAttribute startingAttribute;
        switch (graphicsOption)
        {
        case DispatchTypes::GraphicsOptions::Underline:
            Log::Comment(L"Testing graphics 'Underline'");
            _testGetSet->MakeSubParamsAndRanges({ { 3 } }, subParams, subParamRanges);
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::CurlyUnderlined);
            break;
        case DispatchTypes::GraphicsOptions::ForegroundExtended:
            Log::Comment(L"Testing graphics 'ForegroundExtended'");
            _testGetSet->MakeSubParamsAndRanges({ { DispatchTypes::GraphicsOptions::BlinkOrXterm256Index, TextColor::DARK_RED } }, subParams, subParamRanges);
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetIndexedForeground256(TextColor::DARK_RED);
            break;
        case DispatchTypes::GraphicsOptions::BackgroundExtended:
            Log::Comment(L"Testing graphics 'BackgroundExtended'");
            _testGetSet->MakeSubParamsAndRanges({ { DispatchTypes::GraphicsOptions::BlinkOrXterm256Index, TextColor::BRIGHT_WHITE } }, subParams, subParamRanges);
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetIndexedBackground256(TextColor::BRIGHT_WHITE);
            break;
        case DispatchTypes::GraphicsOptions::UnderlineColor:
            Log::Comment(L"Testing graphics 'UnderlineColor'");
            _testGetSet->MakeSubParamsAndRanges({ { DispatchTypes::GraphicsOptions::BlinkOrXterm256Index, TextColor::DARK_RED } }, subParams, subParamRanges);
            startingAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute = TextAttribute{ 0 };
            _testGetSet->_expectedAttribute.SetUnderlineColor({ TextColor::DARK_RED, true });
            break;
        default:
            VERIFY_FAIL(L"Test not implemented yet!");
            break;
        }
        _testGetSet->_textBuffer->SetCurrentAttributes(startingAttribute);
        _pDispatch->SetGraphicsRendition({ std::span{ rgOptions, cOptions }, subParams, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(GraphicsPushPopTests)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED

        VTParameter rgOptions[16];
        std::vector<VTParameter> subParams;
        std::vector<std::pair<BYTE, BYTE>> subParamRanges;
        VTParameter rgStackOptions[16];
        size_t cOptions = 1;

        Log::Comment(L"Test 1: Basic push and pop");

        rgOptions[0] = DispatchTypes::GraphicsOptions::Off;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        cOptions = 0;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Push, change color, pop");

        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundCyan;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_CYAN);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        cOptions = 0;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 3: two pushes (nested) and pops");

        // First push:
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundRed;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // Second push:
        cOptions = 0;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundGreen;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // First pop:
        cOptions = 0;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        // Second pop:
        cOptions = 0;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 4: Save and restore partial attributes");

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundGreen;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::Intense;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetIntense(true);
        _testGetSet->_expectedAttribute.SetDefaultBackground();
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundBlue;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_BLUE);
        _testGetSet->_expectedAttribute.SetIntense(true);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // Push, specifying that we only want to save the background, the intensity, and double-underline-ness:
        cOptions = 3;
        rgStackOptions[0] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::Intense;
        rgStackOptions[1] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::SaveBackgroundColor;
        rgStackOptions[2] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::DoublyUnderlined;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        // Now change everything...
        cOptions = 2;
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundGreen;
        rgOptions[1] = DispatchTypes::GraphicsOptions::DoublyUnderlined;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetIntense(true);
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundRed;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
        _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetIntense(true);
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        rgOptions[0] = DispatchTypes::GraphicsOptions::NotIntenseOrFaint;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
        _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_GREEN);
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // And then restore...
        cOptions = 0;
        _testGetSet->_expectedAttribute = {};
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_RED);
        _testGetSet->_expectedAttribute.SetIndexedBackground(TextColor::DARK_BLUE);
        _testGetSet->_expectedAttribute.SetIntense(true);
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 5: Save 'no singly underline' state, set singly underlined, and pop. "
                     L"Singly underlined is off after the pop.");

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::NoUnderline;
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::NoUnderline);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // save 'no underlined' state
        cOptions = 1;
        rgStackOptions[0] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::Underline;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        // set underlined
        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::Underline;
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // restore, expect no underline
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::NoUnderline);
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 6: Save 'no singly underlined' state, set doubly underlined, and pop. "
                     L"Doubly underlined is retained after the pop.");

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::NoUnderline;
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::NoUnderline);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // save no underline state
        cOptions = 1;
        rgStackOptions[0] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::Underline;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        // set doubly underlined
        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::DoublyUnderlined;
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // restore, expect doubly underlined
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 7: Save 'curly underlined' state, set doubly underlined, and pop. "
                     L"Curly underlined is restored after the pop.");

        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::Underline;
        _testGetSet->MakeSubParamsAndRanges({ { 3 } }, subParams, subParamRanges);
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::CurlyUnderlined);
        _pDispatch->SetGraphicsRendition({ std::span{ rgOptions, cOptions }, subParams, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        // save curly underlined state
        cOptions = 1;
        rgStackOptions[0] = (size_t)DispatchTypes::SgrSaveRestoreStackOptions::Underline;
        _pDispatch->PushGraphicsRendition({ rgStackOptions, cOptions });

        // set doubly underlined
        cOptions = 1;
        rgOptions[0] = DispatchTypes::GraphicsOptions::DoublyUnderlined;
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        // restore, expect curly underlined
        _testGetSet->_expectedAttribute.SetUnderlineStyle(UnderlineStyle::CurlyUnderlined);
        _pDispatch->PopGraphicsRendition();
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(GraphicsPersistBrightnessTests)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED

        VTParameter rgOptions[16];
        size_t cOptions = 1;

        Log::Comment(L"Test 1: Basic brightness test");
        Log::Comment(L"Resetting graphics options");
        rgOptions[0] = DispatchTypes::GraphicsOptions::Off;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Blue'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Enabling brightness");
        rgOptions[0] = DispatchTypes::GraphicsOptions::Intense;
        _testGetSet->_expectedAttribute.SetIntense(true);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Green, with brightness'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundGreen;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(WI_IsFlagSet(_testGetSet->_textBuffer->GetCurrentAttributes().GetLegacyAttributes(), FOREGROUND_GREEN));
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Disable brightness, use a bright color, next normal call remains not bright");
        Log::Comment(L"Resetting graphics options");
        rgOptions[0] = DispatchTypes::GraphicsOptions::Off;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(WI_IsFlagClear(_testGetSet->_textBuffer->GetCurrentAttributes().GetLegacyAttributes(), FOREGROUND_INTENSITY));
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Bright Blue'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BrightForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Blue', brightness of 9x series doesn't persist");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 3: Enable brightness, use a bright color, brightness persists to next normal call");
        Log::Comment(L"Resetting graphics options");
        rgOptions[0] = DispatchTypes::GraphicsOptions::Off;
        _testGetSet->_expectedAttribute = {};
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Blue'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Enabling brightness");
        rgOptions[0] = DispatchTypes::GraphicsOptions::Intense;
        _testGetSet->_expectedAttribute.SetIntense(true);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Bright Blue'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BrightForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::BRIGHT_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Blue, with brightness', brightness of 9x series doesn't affect brightness");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundBlue;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_BLUE);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Testing graphics 'Foreground Color Green, with brightness'");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundGreen;
        _testGetSet->_expectedAttribute.SetIndexedForeground(TextColor::DARK_GREEN);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCurrentAttributes().IsIntense());
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(DeviceStatus_OperatingStatusTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify good operating condition.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::OperatingStatus, {});

        _testGetSet->ValidateInputEvent(L"\x1b[0n");
    }

    TEST_METHOD(DeviceStatus_CursorPositionReportTests)
    {
        Log::Comment(L"Starting test...");

        {
            Log::Comment(L"Test 1: Verify normal cursor response position.");
            _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

            // start with the cursor position in the buffer.
            til::point coordCursorExpected{ _testGetSet->_textBuffer->GetCursor().GetPosition() };

            // to get to VT, we have to adjust it to its position relative to the viewport top.
            coordCursorExpected.y -= _testGetSet->_viewport.top;

            // Then note that VT is 1,1 based for the top left, so add 1. (The rest of the console uses 0,0 for array index bases.)
            coordCursorExpected.x++;
            coordCursorExpected.y++;

            _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::CursorPositionReport, {});

            wchar_t pwszBuffer[50];

            swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[%d;%dR", coordCursorExpected.y, coordCursorExpected.x);
            _testGetSet->ValidateInputEvent(pwszBuffer);
        }

        {
            Log::Comment(L"Test 2: Verify multiple CPRs with a cursor move between them");
            _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

            // enable retention so that the two DSR responses don't delete each other
            auto retentionScope{ _testGetSet->EnableInputRetentionInScope() };

            // start with the cursor position in the buffer.
            til::point coordCursorExpectedFirst{ _testGetSet->_textBuffer->GetCursor().GetPosition() };

            // to get to VT, we have to adjust it to its position relative to the viewport top.
            coordCursorExpectedFirst -= til::point{ 0, _testGetSet->_viewport.top };

            // Then note that VT is 1,1 based for the top left, so add 1. (The rest of the console uses 0,0 for array index bases.)
            coordCursorExpectedFirst += til::point{ 1, 1 };

            _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::CursorPositionReport, {});

            auto cursorPos = _testGetSet->_textBuffer->GetCursor().GetPosition();
            cursorPos.x++;
            cursorPos.y++;
            _testGetSet->_textBuffer->GetCursor().SetPosition(cursorPos);

            auto coordCursorExpectedSecond{ coordCursorExpectedFirst };
            coordCursorExpectedSecond += til::point{ 1, 1 };

            _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::CursorPositionReport, {});

            wchar_t pwszBuffer[50];

            swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[%d;%dR\x1b[%d;%dR", coordCursorExpectedFirst.y, coordCursorExpectedFirst.x, coordCursorExpectedSecond.y, coordCursorExpectedSecond.x);
            _testGetSet->ValidateInputEvent(pwszBuffer);
        }
    }

    TEST_METHOD(DeviceStatus_ExtendedCursorPositionReportTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify extended cursor position report.");
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        // start with the cursor position in the buffer.
        til::point coordCursorExpected{ _testGetSet->_textBuffer->GetCursor().GetPosition() };

        // to get to VT, we have to adjust it to its position relative to the viewport top.
        coordCursorExpected.y -= _testGetSet->_viewport.top;

        // Then note that VT is 1,1 based for the top left, so add 1. (The rest of the console uses 0,0 for array index bases.)
        coordCursorExpected.x++;
        coordCursorExpected.y++;

        // By default, the initial page number should be 1.
        auto pageExpected = 1;

        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::ExtendedCursorPositionReport, {});

        wchar_t pwszBuffer[50];
        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[?%d;%d;%dR", coordCursorExpected.y, coordCursorExpected.x, pageExpected);
        _testGetSet->ValidateInputEvent(pwszBuffer);

        // Now test with the page number set to 3.
        pageExpected = 3;
        _pDispatch->PagePositionAbsolute(pageExpected);

        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::ExtendedCursorPositionReport, {});

        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[?%d;%d;%dR", coordCursorExpected.y, coordCursorExpected.x, pageExpected);
        _testGetSet->ValidateInputEvent(pwszBuffer);
    }

    TEST_METHOD(DeviceStatus_MacroSpaceReportTest)
    {
        Log::Comment(L"Starting test...");

        // Space is measured in blocks of 16 bytes.
        const auto availableSpace = MacroBuffer::MAX_SPACE / 16;

        Log::Comment(L"Test 1: Verify maximum space available");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MacroSpaceReport, {});

        wchar_t pwszBuffer[50];
        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[%zu*{", availableSpace);
        _testGetSet->ValidateInputEvent(pwszBuffer);

        Log::Comment(L"Test 2: Verify space decrease");
        _testGetSet->PrepData();
        // Define four 8-byte macros, i.e. 32 bytes (2 macro blocks).
        _stateMachine->ProcessString(L"\033P1;0;0!z12345678\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!z12345678\033\\");
        _stateMachine->ProcessString(L"\033P3;0;0!z12345678\033\\");
        _stateMachine->ProcessString(L"\033P4;0;0!z12345678\033\\");
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MacroSpaceReport, {});

        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[%zu*{", availableSpace - 2);
        _testGetSet->ValidateInputEvent(pwszBuffer);

        Log::Comment(L"Test 3: Verify space reset");
        _testGetSet->PrepData();
        _pDispatch->HardReset(true);
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MacroSpaceReport, {});

        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\x1b[%zu*{", availableSpace);
        _testGetSet->ValidateInputEvent(pwszBuffer);
    }

    TEST_METHOD(DeviceStatus_MemoryChecksumReportTest)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify initial checksum is 0");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MemoryChecksum, 12);

        _testGetSet->ValidateInputEvent(L"\033P12!~0000\033\\");

        Log::Comment(L"Test 2: Verify checksum after macros defined");
        _testGetSet->PrepData();
        // Define a couple of text macros
        _stateMachine->ProcessString(L"\033P1;0;0!zABCD\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!zabcd\033\\");
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MemoryChecksum, 34);

        // Checksum is a 16-bit negated sum of the macro buffer characters.
        const auto checksum = gsl::narrow_cast<uint16_t>(-('A' + 'B' + 'C' + 'D' + 'a' + 'b' + 'c' + 'd'));
        wchar_t pwszBuffer[50];
        swprintf_s(pwszBuffer, ARRAYSIZE(pwszBuffer), L"\033P34!~%04X\033\\", checksum);
        _testGetSet->ValidateInputEvent(pwszBuffer);

        Log::Comment(L"Test 3: Verify checksum resets to 0");
        _testGetSet->PrepData();
        _pDispatch->HardReset(true);
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MemoryChecksum, 56);

        _testGetSet->ValidateInputEvent(L"\033P56!~0000\033\\");
    }

    TEST_METHOD(DeviceStatus_PrivateStatusTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify printer is not connected.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::PrinterStatus, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?13n");

        Log::Comment(L"Test 2: Verify UDKs are not supported.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::UserDefinedKeys, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?23n");

        Log::Comment(L"Test 3: Verify PC keyboard with unknown dialect.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::KeyboardStatus, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?27;0;0;5n");

        Log::Comment(L"Test 4: Verify locator is not connected.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::LocatorStatus, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?53n");

        Log::Comment(L"Test 5: Verify locator type is unknown.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::LocatorIdentity, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?57;0n");

        Log::Comment(L"Test 6: Verify terminal is ready.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::DataIntegrity, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?70n");

        Log::Comment(L"Test 7: Verify multiple sessions are not supported.");
        _testGetSet->PrepData();
        _pDispatch->DeviceStatusReport(DispatchTypes::StatusType::MultipleSessionStatus, {});
        _testGetSet->ValidateInputEvent(L"\x1b[?83n");
    }

    TEST_METHOD(DeviceAttributesTests)
    {
        for (const auto sendC1 : { false, true })
        {
            _terminalInput.SetInputMode(TerminalInput::Mode::SendC1, sendC1);
            const std::wstring prefix = sendC1 ? L"\x9b" : L"\x1b[";

            Log::Comment(L"Verify default response with clipboard enabled.");
            _testGetSet->PrepData();
            _pDispatch->DeviceAttributes();
            _testGetSet->ValidateInputEvent((prefix + L"?61;4;6;7;14;21;22;23;24;28;32;42;52c").c_str());
            VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_returnResponseCallCount);
        }

        _pDispatch->SetOptionalFeatures({});
        for (const auto sendC1 : { false, true })
        {
            _terminalInput.SetInputMode(TerminalInput::Mode::SendC1, sendC1);
            const std::wstring prefix = sendC1 ? L"\x9b" : L"\x1b[";

            Log::Comment(L"Verify response with clipboard disabled.");
            _testGetSet->PrepData();
            _pDispatch->DeviceAttributes();
            _testGetSet->ValidateInputEvent((prefix + L"?61;4;6;7;14;21;22;23;24;28;32;42c").c_str());
            VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_returnResponseCallCount);

            Log::Comment(L"Verify failure when ReturnResponse doesn't work.");
            _testGetSet->PrepData();
            _testGetSet->_returnResponseResult = FALSE;
            VERIFY_THROWS(_pDispatch->DeviceAttributes(), std::exception);
            VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_returnResponseCallCount);
        }
    }

    TEST_METHOD(ReturnCsiResponseTest)
    {
        for (const auto sendC1 : { false, true })
        {
            _terminalInput.SetInputMode(TerminalInput::Mode::SendC1, sendC1);
            const std::wstring prefix = sendC1 ? L"\x9b" : L"\x1b[";

            for (const auto length : { 0, 61, 62, 63, 64, 65, 4096 })
            {
                std::wstring response(length, L'1');
                if (!response.empty())
                {
                    response[response.size() / 2] = L'\0';
                }

                _testGetSet->PrepData();
                _pDispatch->_ReturnCsiResponse(response);
                VERIFY_ARE_EQUAL(prefix + response, _testGetSet->_response);
                VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_returnResponseCallCount);

                _testGetSet->PrepData();
                _testGetSet->_returnResponseResult = FALSE;
                VERIFY_THROWS(_pDispatch->_ReturnCsiResponse(response), std::exception);
                VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_returnResponseCallCount);
            }
        }
    }

    TEST_METHOD(SecondaryDeviceAttributesTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify normal response.");
        _testGetSet->PrepData();
        _pDispatch->SecondaryDeviceAttributes();

        auto pwszExpectedResponse = L"\x1b[>0;10;1c";
        _testGetSet->ValidateInputEvent(pwszExpectedResponse);

        Log::Comment(L"Test 2: Verify failure when ReturnResponse doesn't work.");
        _testGetSet->PrepData();
        _testGetSet->_returnResponseResult = FALSE;

        VERIFY_THROWS(_pDispatch->SecondaryDeviceAttributes(), std::exception);
    }

    TEST_METHOD(TertiaryDeviceAttributesTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify normal response.");
        _testGetSet->PrepData();
        _pDispatch->TertiaryDeviceAttributes();

        auto pwszExpectedResponse = L"\x1bP!|00000000\x1b\\";
        _testGetSet->ValidateInputEvent(pwszExpectedResponse);

        Log::Comment(L"Test 2: Verify failure when ReturnResponse doesn't work.");
        _testGetSet->PrepData();
        _testGetSet->_returnResponseResult = FALSE;

        VERIFY_THROWS(_pDispatch->TertiaryDeviceAttributes(), std::exception);
    }

    TEST_METHOD(RequestDisplayedExtentTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify DECRQDE response in home position");
        _testGetSet->PrepData();
        _testGetSet->_viewport.left = 0;
        _testGetSet->_viewport.right = 80;
        _testGetSet->_viewport.top = 0;
        _testGetSet->_viewport.bottom = 24;
        _pDispatch->RequestDisplayedExtent();
        _testGetSet->ValidateInputEvent(L"\x1b[24;80;1;1;1\"w");

        Log::Comment(L"Test 2: Verify DECRQDE response when panned horizontally");
        _testGetSet->_viewport.left += 5;
        _testGetSet->_viewport.right += 5;
        _pDispatch->RequestDisplayedExtent();
        _testGetSet->ValidateInputEvent(L"\x1b[24;80;6;1;1\"w");

        Log::Comment(L"Test 3: Verify DECRQDE response on page 3");
        _pDispatch->PagePositionAbsolute(3);
        _pDispatch->RequestDisplayedExtent();
        _testGetSet->ValidateInputEvent(L"\x1b[24;80;6;1;3\"w");

        Log::Comment(L"Test 3: Verify DECRQDE response when active page not visible");
        _pDispatch->ResetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        _pDispatch->PagePositionAbsolute(1);
        _pDispatch->RequestDisplayedExtent();
        _testGetSet->ValidateInputEvent(L"\x1b[24;80;6;1;3\"w");

        Log::Comment(L"Test 4: Verify DECRQDE response when page 1 visible again");
        _pDispatch->SetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        _pDispatch->RequestDisplayedExtent();
        _testGetSet->ValidateInputEvent(L"\x1b[24;80;6;1;1\"w");
    }

    TEST_METHOD(RequestTerminalParametersTests)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Verify response for unsolicited permission.");
        _testGetSet->PrepData();
        _pDispatch->RequestTerminalParameters(DispatchTypes::ReportingPermission::Unsolicited);
        _testGetSet->ValidateInputEvent(L"\x1b[2;1;1;128;128;1;0x");

        Log::Comment(L"Test 2: Verify response for solicited permission.");
        _testGetSet->PrepData();
        _pDispatch->RequestTerminalParameters(DispatchTypes::ReportingPermission::Solicited);
        _testGetSet->ValidateInputEvent(L"\x1b[3;1;1;128;128;1;0x");

        Log::Comment(L"Test 3: Verify failure when ReturnResponse doesn't work.");
        _testGetSet->PrepData();
        _testGetSet->_returnResponseResult = FALSE;
        VERIFY_THROWS(_pDispatch->RequestTerminalParameters(DispatchTypes::ReportingPermission::Unsolicited), std::exception);
    }

    TEST_METHOD(LineRenditionHorizontalMarginTransitions)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        const auto top = _testGetSet->_viewport.top;
        const auto bottom = _testGetSet->_viewport.bottom;
        buffer.GetCursor().SetPosition({ 0, top - 1 });
        buffer.SetCurrentLineRendition(LineRendition::DoubleWidth, TextAttribute{});

        _stateMachine->ProcessString(L"\033[1;1H\033#6\033[2;1H\033#3\033[3;1H\033#4");
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleWidth), static_cast<int>(buffer.GetLineRendition(top)));
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleHeightTop), static_cast<int>(buffer.GetLineRendition(top + 1)));
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleHeightBottom), static_cast<int>(buffer.GetLineRendition(top + 2)));
        _stateMachine->ProcessString(L"\033[1;999H");
        VERIFY_ARE_EQUAL(buffer.GetSize().Width() / 2 - 1, buffer.GetCursor().GetPosition().x);

        _stateMachine->ProcessString(L"\033[?69h");
        for (auto row = top; row < bottom; ++row)
        {
            VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::SingleWidth), static_cast<int>(buffer.GetLineRendition(row)));
        }
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleWidth), static_cast<int>(buffer.GetLineRendition(top - 1)));
        _stateMachine->ProcessString(L"\033[1;1H\033#6\033#3\033#4");
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::SingleWidth), static_cast<int>(buffer.GetLineRendition(top)));
        _stateMachine->ProcessString(L"\033[1;999H");
        VERIFY_ARE_EQUAL(buffer.GetSize().Width() - 1, buffer.GetCursor().GetPosition().x);

        _stateMachine->ProcessString(L"\033[?69l\033[1;1H\033#4");
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleHeightBottom), static_cast<int>(buffer.GetLineRendition(top)));
        _stateMachine->ProcessString(L"\033#5");
        VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::SingleWidth), static_cast<int>(buffer.GetLineRendition(top)));
    }

    TEST_METHOD(LineRenditionAfterMarginModeReset)
    {
        for (const auto hardReset : { false, true })
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(L"\033[?69h\033[1;1H\033#6");
            auto& buffer = *_testGetSet->_textBuffer;
            VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::SingleWidth), static_cast<int>(buffer.GetLineRendition(buffer.GetCursor().GetPosition().y)));

            const auto reset = hardReset ? L"\033c" : L"\033[!p";
            _stateMachine->ProcessString(reset);
            _stateMachine->ProcessString(L"\033[1;1H\033#4");
            const auto row = buffer.GetCursor().GetPosition().y;
            VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleHeightBottom), static_cast<int>(buffer.GetLineRendition(row)));

            _stateMachine->ProcessString(reset);
            VERIFY_ARE_EQUAL(static_cast<int>(hardReset ? LineRendition::SingleWidth : LineRendition::DoubleHeightBottom),
                             static_cast<int>(buffer.GetLineRendition(row)));
            _stateMachine->ProcessString(L"\033[1;1H\033#6");
            VERIFY_ARE_EQUAL(static_cast<int>(LineRendition::DoubleWidth), static_cast<int>(buffer.GetLineRendition(buffer.GetCursor().GetPosition().y)));
        }
    }

    TEST_METHOD(RequestSettingsTests)
    {
        const auto requestSetting = [=](const std::wstring_view settingId = {}) {
            const auto stringHandler = _pDispatch->RequestSetting();
            for (auto ch : settingId)
            {
                stringHandler(ch);
            }
            stringHandler(L'\033'); // String terminator
        };

        Log::Comment(L"Requesting DECSTBM margins (5 to 10).");
        _testGetSet->PrepData();
        _pDispatch->SetTopBottomScrollingMargins(5, 10);
        requestSetting(L"r");
        _testGetSet->ValidateInputEvent(L"\033P1$r5;10r\033\\");

        Log::Comment(L"Requesting DECSTBM margins (full screen).");
        _testGetSet->PrepData();
        // Set screen height to 25 - this will be the expected margin range.
        _testGetSet->_viewport.bottom = _testGetSet->_viewport.top + 25;
        _pDispatch->SetTopBottomScrollingMargins(0, 0);
        requestSetting(L"r");
        _testGetSet->ValidateInputEvent(L"\033P1$r1;25r\033\\");

        Log::Comment(L"Requesting DECSLRM margins (5 to 10).");
        _testGetSet->PrepData();
        // We need to enable DECLRMM for horizontal margins to work.
        _pDispatch->SetMode(DispatchTypes::DECLRMM_LeftRightMarginMode);
        _pDispatch->SetLeftRightScrollingMargins(5, 10);
        requestSetting(L"s");
        _testGetSet->ValidateInputEvent(L"\033P1$r5;10s\033\\");

        Log::Comment(L"Requesting DECSLRM margins (full width).");
        _testGetSet->PrepData();
        _pDispatch->SetLeftRightScrollingMargins(0, 0);
        requestSetting(L"s");
        _testGetSet->ValidateInputEvent(L"\033P1$r1;100s\033\\");
        // Reset DECLRMM once we're done with horizontal margin testing.
        _pDispatch->ResetMode(DispatchTypes::DECLRMM_LeftRightMarginMode);

        Log::Comment(L"Requesting SGR attributes (default).");
        _testGetSet->PrepData();
        TextAttribute attribute = {};
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0m\033\\");

        Log::Comment(L"Requesting SGR attributes (intense, underlined, reversed).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetIntense(true);
        attribute.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
        attribute.SetReverseVideo(true);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;1;4;7m\033\\");

        Log::Comment(L"Requesting SGR attributes (extended underline style).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetUnderlineStyle(UnderlineStyle::CurlyUnderlined);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;4:3m\033\\");

        Log::Comment(L"Requesting SGR attributes (faint, blinking, invisible).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetFaint(true);
        attribute.SetBlinking(true);
        attribute.SetInvisible(true);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;2;5;8m\033\\");

        Log::Comment(L"Requesting SGR attributes (italic, crossed-out).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetItalic(true);
        attribute.SetCrossedOut(true);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;3;9m\033\\");

        Log::Comment(L"Requesting SGR attributes (doubly underlined, overlined).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetUnderlineStyle(UnderlineStyle::DoublyUnderlined);
        attribute.SetOverlined(true);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;21;53m\033\\");

        Log::Comment(L"Requesting SGR attributes (standard colors).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetIndexedForeground(TextColor::DARK_YELLOW);
        attribute.SetIndexedBackground(TextColor::DARK_CYAN);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;33;46m\033\\");

        Log::Comment(L"Requesting SGR attributes (AIX colors).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetIndexedForeground(TextColor::BRIGHT_CYAN);
        attribute.SetIndexedBackground(TextColor::BRIGHT_YELLOW);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;96;103m\033\\");

        Log::Comment(L"Requesting SGR attributes (ITU indexed colors).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetIndexedForeground256(123);
        attribute.SetIndexedBackground256(45);
        attribute.SetUnderlineColor(TextColor{ 128, true });
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;38:5:123;48:5:45;58:5:128m\033\\");

        Log::Comment(L"Requesting SGR attributes (ITU RGB colors).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetForeground(RGB(12, 34, 56));
        attribute.SetBackground(RGB(65, 43, 21));
        attribute.SetUnderlineColor(RGB(128, 222, 45));
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"m");
        _testGetSet->ValidateInputEvent(L"\033P1$r0;38:2::12:34:56;48:2::65:43:21;58:2::128:222:45m\033\\");

        Log::Comment(L"Requesting DECSCUSR style (blinking block).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(true);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::FullBox);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r1 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (steady block).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(false);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::FullBox);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r2 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (blinking underline).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(true);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::Underscore);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r3 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (steady underline).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(false);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::Underscore);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r4 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (blinking bar).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(true);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::VerticalBar);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r5 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (steady bar).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(false);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::VerticalBar);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r6 q\033\\");

        Log::Comment(L"Requesting DECSCUSR style (non-standard).");
        _testGetSet->PrepData();
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(true);
        _testGetSet->_textBuffer->GetCursor().SetType(CursorType::Legacy);
        requestSetting(L" q");
        _testGetSet->ValidateInputEvent(L"\033P1$r0 q\033\\");

        Log::Comment(L"Requesting DECSCA attributes (unprotected).");
        _testGetSet->PrepData();
        attribute = {};
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"\"q");
        _testGetSet->ValidateInputEvent(L"\033P1$r0\"q\033\\");

        Log::Comment(L"Requesting DECSCA attributes (protected).");
        _testGetSet->PrepData();
        attribute = {};
        attribute.SetProtected(true);
        _testGetSet->_textBuffer->SetCurrentAttributes(attribute);
        requestSetting(L"\"q");
        _testGetSet->ValidateInputEvent(L"\033P1$r1\"q\033\\");

        // Initialize the color alias indices for the DECAC tests below.
        _testGetSet->PrepData();
        auto& renderSettings = _testGetSet->_renderer._renderSettings;
        renderSettings.SetColorAliasIndex(ColorAlias::DefaultForeground, 3);
        renderSettings.SetColorAliasIndex(ColorAlias::DefaultBackground, 5);
        renderSettings.SetColorAliasIndex(ColorAlias::FrameForeground, 4);
        renderSettings.SetColorAliasIndex(ColorAlias::FrameBackground, 6);

        Log::Comment(L"Requesting DECAC colors (default).");
        requestSetting(L",|");
        _testGetSet->ValidateInputEvent(L"\033P1$r1;3;5,|\033\\");

        Log::Comment(L"Requesting DECAC colors (normal text).");
        requestSetting(L"1,|");
        _testGetSet->ValidateInputEvent(L"\033P1$r1;3;5,|\033\\");

        Log::Comment(L"Requesting DECAC colors (window frame).");
        requestSetting(L"2,|");
        _testGetSet->ValidateInputEvent(L"\033P1$r2;4;6,|\033\\");

        Log::Comment(L"Requesting DECAC colors (invalid item).");
        requestSetting(L"3,|");
        _testGetSet->ValidateInputEvent(L"\033P0$r\033\\");

        Log::Comment(L"Requesting an unsupported setting.");
        _testGetSet->PrepData();
        requestSetting(L"x");
        _testGetSet->ValidateInputEvent(L"\033P0$r\033\\");
    }

    TEST_METHOD(RequestStandardModeTests)
    {
        // The mode numbers below correspond to the ANSIStandardMode values
        // in the ModeParams enum in DispatchTypes.hpp.

        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:modeNumber", L"{4, 20}")
        END_TEST_METHOD_PROPERTIES()

        VTInt modeNumber;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"modeNumber", modeNumber));
        const auto mode = DispatchTypes::ANSIStandardMode(modeNumber);

        // DISABLE_
        Log::Comment(NoThrowString().Format(L"Setting standard mode %d", modeNumber));
        _testGetSet->PrepData();
        _pDispatch->SetMode(mode);
        _pDispatch->RequestMode(mode);

        wchar_t expectedResponse[20];
        swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1b[%d;1$y", modeNumber);
        _testGetSet->ValidateInputEvent(expectedResponse);

        Log::Comment(NoThrowString().Format(L"Resetting standard mode %d", modeNumber));
        _testGetSet->PrepData();
        _pDispatch->ResetMode(mode);
        _pDispatch->RequestMode(mode);

        swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1b[%d;2$y", modeNumber);
        _testGetSet->ValidateInputEvent(expectedResponse);
    }

    TEST_METHOD(RequestPrivateModeTests)
    {
        // The mode numbers below correspond to the DECPrivateMode values
        // in the ModeParams enum in DispatchTypes.hpp. We don't include
        // AnsiMode (2), because once that's disabled we'd be in VT52 mode,
        // and DECRQM would not then be applicable.

        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:modeNumber", L"{1, 3, 5, 6, 7, 8, 12, 25, 40, 66, 67, 69, 117, 1000, 1002, 1003, 1004, 1005, 1006, 1007, 1049, 2004, 9001}")
        END_TEST_METHOD_PROPERTIES()

        VTInt modeNumber;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"modeNumber", modeNumber));
        const auto mode = DispatchTypes::DECPrivateMode(modeNumber);

        if (mode == DispatchTypes::DECCOLM_SetNumberOfColumns)
        {
            Log::Comment(L"Make sure DECCOLM is allowed");
            _pDispatch->SetMode(DispatchTypes::XTERM_EnableDECCOLMSupport);
        }

        Log::Comment(NoThrowString().Format(L"Setting private mode %d", modeNumber));
        _testGetSet->PrepData();
        _pDispatch->SetMode(mode);
        _pDispatch->RequestMode(mode);

        wchar_t expectedResponse[20];
        swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1b[?%d;1$y", modeNumber);
        _testGetSet->ValidateInputEvent(expectedResponse);

        Log::Comment(NoThrowString().Format(L"Resetting private mode %d", modeNumber));
        _testGetSet->PrepData();
        _pDispatch->ResetMode(mode);
        _pDispatch->RequestMode(mode);

        swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1b[?%d;2$y", modeNumber);
        _testGetSet->ValidateInputEvent(expectedResponse);
    }

    TEST_METHOD(RequestPermanentModeTests)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"Data:modeNumber", L"{2027}")
        END_TEST_METHOD_PROPERTIES()

        VTInt modeNumber;
        VERIFY_SUCCEEDED_RETURN(TestData::TryGetValue(L"modeNumber", modeNumber));
        const auto mode = DispatchTypes::DECPrivateMode(modeNumber);

        _testGetSet->PrepData();
        _pDispatch->ResetMode(mode); // as a test to ensure that it stays permanently enabled (= 3)
        _pDispatch->RequestMode(mode);

        wchar_t expectedResponse[20];
        swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1b[?%d;3$y", modeNumber);
        _testGetSet->ValidateInputEvent(expectedResponse);
    }

    TEST_METHOD(RequestChecksumReportTests)
    {
        if (!Feature_VtChecksumReport::IsEnabled())
        {
            Log::Result(WEX::Logging::TestResults::Skipped);
            return;
        }

        const auto requestChecksumReport = [this](const auto length) {
            wchar_t checksumQuery[30];
            swprintf_s(checksumQuery, ARRAYSIZE(checksumQuery), L"\033[99;1;1;1;1;%zu*y", length);
            _stateMachine->ProcessString(checksumQuery);
        };

        const auto verifyChecksumReport = [this](const auto checksum) {
            wchar_t expectedResponse[20];
            swprintf_s(expectedResponse, ARRAYSIZE(expectedResponse), L"\x1bP99!~%s\033\\", checksum);
            _testGetSet->ValidateInputEvent(expectedResponse);
        };

        const auto outputText = [&](const auto text) {
            _testGetSet->PrepData();
            _pDispatch->PrintString(text);
            requestChecksumReport(text.length());
        };

        const auto outputTextWithAttributes = [&](const auto text, const auto& attrCallback) {
            _testGetSet->PrepData();
            auto attr = TextAttribute{};
            attrCallback(attr);
            _testGetSet->_textBuffer->SetCurrentAttributes(attr);
            _pDispatch->PrintString(text);
            requestChecksumReport(text.length());
        };

        using namespace std::string_view_literals;

        _pDispatch->SetOptionalFeatures(ITermDispatch::OptionalFeature::ChecksumReport);

        Log::Comment(L"Test 1: ASCII characters");
        outputText(L"A"sv);
        verifyChecksumReport(L"FF4F");
        outputText(L" "sv);
        verifyChecksumReport(L"FF70");
        outputText(L"~"sv);
        verifyChecksumReport(L"FF12");
        outputText(L"ABC"sv);
        verifyChecksumReport(L"FDEA");

        Log::Comment(L"Test 2: Latin-1 characters");
        outputText(L"Á"sv);
        verifyChecksumReport(L"FECF");
        outputText(L"¡"sv);
        verifyChecksumReport(L"FEEF");
        outputText(L"ÿ"sv);
        verifyChecksumReport(L"FE91");
        outputText(L"ÁÂÃ"sv);
        verifyChecksumReport(L"FC6A");

        Log::Comment(L"Test 3: Rendition attributes");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetIntense(true);
        });
        verifyChecksumReport(L"FECF");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
        });
        verifyChecksumReport(L"FF3F");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetBlinking(true);
        });
        verifyChecksumReport(L"FF0F");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetReverseVideo(true);
        });
        verifyChecksumReport(L"FF2F");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetInvisible(true);
        });
        verifyChecksumReport(L"FF47");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetIntense(true);
            attr.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
            attr.SetReverseVideo(true);
        });
        verifyChecksumReport(L"FE9F");

        Log::Comment(L"Test 4: Selective erase");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetProtected(true);
        });
        verifyChecksumReport(L"FF4B");
        outputTextWithAttributes(L"B"sv, [](auto& attr) {
            attr.SetProtected(true);
        });
        verifyChecksumReport(L"FF4A");

        Log::Comment(L"Test 5: Color attributes");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetIndexedForeground(TextColor::DARK_RED);
        });
        verifyChecksumReport(L"FFAF");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetIndexedBackground(TextColor::DARK_GREEN);
        });
        verifyChecksumReport(L"FF4D");
        outputTextWithAttributes(L"A"sv, [](auto& attr) {
            attr.SetIndexedForeground(TextColor::DARK_YELLOW);
            attr.SetIndexedBackground(TextColor::DARK_BLUE);
        });
        verifyChecksumReport(L"FF8B");
    }

    TEST_METHOD(ColorTableReportTests)
    {
        _testGetSet->PrepData();

        // The test cases below are copied from the VT525 default color table,
        // but our color table holds many more values, so we're just filling the
        // remaining slots with black for the purposes of this test.
        auto& renderSettings = _testGetSet->_renderer._renderSettings;
        renderSettings.SetColorTableEntry(0, RGB(0, 0, 0));
        renderSettings.SetColorTableEntry(1, RGB(204, 36, 36));
        renderSettings.SetColorTableEntry(2, RGB(51, 204, 51));
        renderSettings.SetColorTableEntry(3, RGB(204, 204, 51));
        renderSettings.SetColorTableEntry(4, RGB(51, 51, 204));
        renderSettings.SetColorTableEntry(5, RGB(204, 51, 204));
        renderSettings.SetColorTableEntry(6, RGB(51, 204, 204));
        renderSettings.SetColorTableEntry(7, RGB(120, 120, 120));
        renderSettings.SetColorTableEntry(8, RGB(69, 69, 69));
        renderSettings.SetColorTableEntry(9, RGB(255, 0, 0));
        renderSettings.SetColorTableEntry(10, RGB(0, 255, 0));
        renderSettings.SetColorTableEntry(11, RGB(255, 255, 0));
        renderSettings.SetColorTableEntry(12, RGB(0, 0, 255));
        renderSettings.SetColorTableEntry(13, RGB(255, 0, 255));
        renderSettings.SetColorTableEntry(14, RGB(0, 255, 255));
        renderSettings.SetColorTableEntry(15, RGB(255, 255, 255));
        for (size_t i = 16; i < TextColor::TABLE_SIZE; i++)
        {
            renderSettings.SetColorTableEntry(i, RGB(0, 0, 0));
        }

        // Color table reports start with a DCS $s introducer with a parameter
        // value of 2, and end with an ST terminator.
        const auto DECCTR = L"\033P2$s";
        const auto ST = L"\033\\";

        Log::Comment(L"HLS color model");

        const auto hlsColorModel = static_cast<int>(DispatchTypes::ColorModel::HLS);
        _pDispatch->RequestTerminalStateReport(DispatchTypes::ReportFormat::ColorTableReport, hlsColorModel);

        std::wstring expectedResponse = DECCTR;
        // RGB(0,0,0) -> HLS(0°,0%,0%)
        expectedResponse += L"0;1;0;0;0/";
        // RGB(204,36,36) -> HLS(120°,47%,70%)
        expectedResponse += L"1;1;120;47;70/";
        // RGB(51,204,51) -> HLS(240°,50%,60%)
        expectedResponse += L"2;1;240;50;60/";
        // RGB(204,204,51) -> HLS(180°,50%,60%)
        expectedResponse += L"3;1;180;50;60/";
        // RGB(51,51,204) -> HLS(0°,50%,60%)
        expectedResponse += L"4;1;0;50;60/";
        // RGB(204,51,204) -> HLS(60°,50%,60%)
        expectedResponse += L"5;1;60;50;60/";
        // RGB(51,204,204) -> HLS(300°,50%,60%)
        expectedResponse += L"6;1;300;50;60/";
        // RGB(120,120,120) -> HLS(0°,47%,0%)
        expectedResponse += L"7;1;0;47;0/";
        // RGB(69,69,69) -> HLS(0°,27%,0%)
        expectedResponse += L"8;1;0;27;0/";
        // RGB(255,0,0) -> HLS(120°,50%,100%)
        expectedResponse += L"9;1;120;50;100/";
        // RGB(0,255,0) -> HLS(240°,50%,100%)
        expectedResponse += L"10;1;240;50;100/";
        // RGB(255,255,0) -> HLS(180°,50%,100%)
        expectedResponse += L"11;1;180;50;100/";
        // RGB(0,0,255) -> HLS(0°,50%,100%)
        expectedResponse += L"12;1;0;50;100/";
        // RGB(255,0,255) -> HLS(60°,50%,100%)
        expectedResponse += L"13;1;60;50;100/";
        // RGB(0,255,255) -> HLS(300°,50%,100%)
        expectedResponse += L"14;1;300;50;100/";
        // RGB(255,255,255) -> HLS(0°,100%,0%)
        expectedResponse += L"15;1;0;100;0/";
        // Remaining slots are black, i.e. HLS(0°,0%,0%)
        for (size_t i = 16; i < TextColor::TABLE_SIZE; i++)
        {
            expectedResponse += std::to_wstring(i) + L";1;0;0;0";
            if (i + 1 < TextColor::TABLE_SIZE)
            {
                expectedResponse += L'/';
            }
        }
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        Log::Comment(L"RGB color model");

        const auto rgbColorModel = static_cast<int>(DispatchTypes::ColorModel::RGB);
        _pDispatch->RequestTerminalStateReport(DispatchTypes::ReportFormat::ColorTableReport, rgbColorModel);

        expectedResponse = DECCTR;
        // RGB(0,0,0) -> RGB(0%,0%,0%)
        expectedResponse += L"0;2;0;0;0/";
        // RGB(204,36,36) -> RGB(80%,14%,14%)
        expectedResponse += L"1;2;80;14;14/";
        // RGB(51,204,51) -> RGB(20%,80%,20%)
        expectedResponse += L"2;2;20;80;20/";
        // RGB(204,204,51) -> RGB(80%,80%,20%)
        expectedResponse += L"3;2;80;80;20/";
        // RGB(51,51,204) -> RGB(20%,20%,80%)
        expectedResponse += L"4;2;20;20;80/";
        // RGB(204,51,204) -> RGB(80%,20%,80%)
        expectedResponse += L"5;2;80;20;80/";
        // RGB(51,204,204) -> RGB(20%,80%,80%)
        expectedResponse += L"6;2;20;80;80/";
        // RGB(120,120,120) -> RGB(47%,47%,47%)
        expectedResponse += L"7;2;47;47;47/";
        // RGB(69,69,69) -> RGB(27%,27%,27%)
        expectedResponse += L"8;2;27;27;27/";
        // RGB(255,0,0) -> RGB(100%,0%,0%)
        expectedResponse += L"9;2;100;0;0/";
        // RGB(0,255,0) -> RGB(0%,100%,0%)
        expectedResponse += L"10;2;0;100;0/";
        // RGB(255,255,0) -> RGB(100%,100%,0%)
        expectedResponse += L"11;2;100;100;0/";
        // RGB(0,0,255) -> RGB(0%,0%,100%)
        expectedResponse += L"12;2;0;0;100/";
        // RGB(255,0,255) -> RGB(100%,0%,100%)
        expectedResponse += L"13;2;100;0;100/";
        // RGB(0,255,255) -> RGB(0%,100%,100%)
        expectedResponse += L"14;2;0;100;100/";
        // RGB(255,255,255) -> RGB(100%,100%,100%)
        expectedResponse += L"15;2;100;100;100/";
        // Remaining slots are black, i.e. RGB(0%,0%,0%)
        for (size_t i = 16; i < TextColor::TABLE_SIZE; i++)
        {
            expectedResponse += std::to_wstring(i) + L";2;0;0;0";
            if (i + 1 < TextColor::TABLE_SIZE)
            {
                expectedResponse += L'/';
            }
        }
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());
    }

    TEST_METHOD(Osc4ColorPaletteReportTests)
    {
        _testGetSet->PrepData();

        // The colors below use the same VT525 colors as the other color table report tests.
        auto& renderSettings = _testGetSet->_renderer._renderSettings;
        renderSettings.SetColorTableEntry(0, RGB(0, 0, 0));
        renderSettings.SetColorTableEntry(1, RGB(204, 36, 36));
        renderSettings.SetColorTableEntry(2, RGB(51, 204, 51));
        renderSettings.SetColorTableEntry(3, RGB(204, 204, 51));
        renderSettings.SetColorTableEntry(4, RGB(51, 51, 204));
        renderSettings.SetColorTableEntry(5, RGB(204, 51, 204));
        renderSettings.SetColorTableEntry(6, RGB(51, 204, 204));
        renderSettings.SetColorTableEntry(7, RGB(120, 120, 120));
        renderSettings.SetColorTableEntry(8, RGB(69, 69, 69));
        renderSettings.SetColorTableEntry(9, RGB(255, 0, 0));
        renderSettings.SetColorTableEntry(10, RGB(0, 255, 0));
        renderSettings.SetColorTableEntry(11, RGB(255, 255, 0));
        renderSettings.SetColorTableEntry(12, RGB(0, 0, 255));
        renderSettings.SetColorTableEntry(13, RGB(255, 0, 255));
        renderSettings.SetColorTableEntry(14, RGB(0, 255, 255));
        renderSettings.SetColorTableEntry(15, RGB(255, 255, 255));
        for (size_t i = 16; i < TextColor::TABLE_SIZE; i++)
        {
            renderSettings.SetColorTableEntry(i, RGB(0, 0, 0));
        }

        // Dynamic color reports begin with an OSC, parameter 4, another parameter for the index, and end with ST.
        const auto OSC = L"\033]";
        const auto ST = L"\033\\";

        _pDispatch->RequestColorTableEntry(0);
        std::wstring expectedResponse = OSC;
        expectedResponse += L"4;0;rgb:0000/0000/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(1);
        expectedResponse = OSC;
        expectedResponse += L"4;1;rgb:cccc/2424/2424";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(2);
        expectedResponse = OSC;
        expectedResponse += L"4;2;rgb:3333/cccc/3333";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(3);
        expectedResponse = OSC;
        expectedResponse += L"4;3;rgb:cccc/cccc/3333";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(4);
        expectedResponse = OSC;
        expectedResponse += L"4;4;rgb:3333/3333/cccc";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(5);
        expectedResponse = OSC;
        expectedResponse += L"4;5;rgb:cccc/3333/cccc";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(6);
        expectedResponse = OSC;
        expectedResponse += L"4;6;rgb:3333/cccc/cccc";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(7);
        expectedResponse = OSC;
        expectedResponse += L"4;7;rgb:7878/7878/7878";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(8);
        expectedResponse = OSC;
        expectedResponse += L"4;8;rgb:4545/4545/4545";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(9);
        expectedResponse = OSC;
        expectedResponse += L"4;9;rgb:ffff/0000/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(10);
        expectedResponse = OSC;
        expectedResponse += L"4;10;rgb:0000/ffff/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(11);
        expectedResponse = OSC;
        expectedResponse += L"4;11;rgb:ffff/ffff/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(12);
        expectedResponse = OSC;
        expectedResponse += L"4;12;rgb:0000/0000/ffff";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(13);
        expectedResponse = OSC;
        expectedResponse += L"4;13;rgb:ffff/0000/ffff";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(14);
        expectedResponse = OSC;
        expectedResponse += L"4;14;rgb:0000/ffff/ffff";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->RequestColorTableEntry(15);
        expectedResponse = OSC;
        expectedResponse += L"4;15;rgb:ffff/ffff/ffff";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());
    }

    TEST_METHOD(XtermColorResourceReportTests)
    {
        _testGetSet->PrepData();

        // The colors below use the same VT525 colors as the other color table report tests.
        auto& renderSettings = _testGetSet->_renderer._renderSettings;
        renderSettings.SetColorTableEntry(0, RGB(0, 0, 0));
        renderSettings.SetColorTableEntry(1, RGB(204, 36, 36));
        renderSettings.SetColorTableEntry(2, RGB(51, 204, 51));
        renderSettings.SetColorTableEntry(3, RGB(204, 204, 51));
        renderSettings.SetColorTableEntry(4, RGB(51, 51, 204));
        renderSettings.SetColorTableEntry(5, RGB(204, 51, 204));
        renderSettings.SetColorTableEntry(6, RGB(51, 204, 204));
        renderSettings.SetColorTableEntry(7, RGB(120, 120, 120));
        renderSettings.SetColorTableEntry(8, RGB(69, 69, 69));
        renderSettings.SetColorTableEntry(9, RGB(255, 0, 0));
        renderSettings.SetColorTableEntry(10, RGB(0, 255, 0));
        renderSettings.SetColorTableEntry(11, RGB(255, 255, 0));
        renderSettings.SetColorTableEntry(12, RGB(0, 0, 255));
        renderSettings.SetColorTableEntry(13, RGB(255, 0, 255));
        renderSettings.SetColorTableEntry(14, RGB(0, 255, 255));
        renderSettings.SetColorTableEntry(15, RGB(255, 255, 255));

        renderSettings.SetColorTableEntry(TextColor::DEFAULT_FOREGROUND, RGB(190, 190, 190));
        renderSettings.SetColorTableEntry(TextColor::DEFAULT_BACKGROUND, RGB(12, 12, 12));
        renderSettings.SetColorTableEntry(TextColor::CURSOR_COLOR, RGB(255, 0, 0));

        // Dynamic color reports begin with an OSC, a parameter matching the requested value, and end with ST.
        const auto OSC = L"\033]";
        const auto ST = L"\033\\";

        // Foreground mapped to DARK_WHITE
        _pDispatch->RequestXtermColorResource(10);
        std::wstring expectedResponse = OSC;
        expectedResponse += L"10;rgb:7878/7878/7878";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Foreground mapped to independent foreground color
        renderSettings.SetColorAliasIndex(ColorAlias::DefaultForeground, TextColor::DEFAULT_FOREGROUND);
        _pDispatch->RequestXtermColorResource(10);
        expectedResponse = OSC;
        expectedResponse += L"10;rgb:bebe/bebe/bebe";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Background mapped to DARK_BLACK
        _pDispatch->RequestXtermColorResource(11);
        expectedResponse = OSC;
        expectedResponse += L"11;rgb:0000/0000/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Background mapped to independent background color
        renderSettings.SetColorAliasIndex(ColorAlias::DefaultBackground, TextColor::DEFAULT_BACKGROUND);
        _pDispatch->RequestXtermColorResource(11);
        expectedResponse = OSC;
        expectedResponse += L"11;rgb:0c0c/0c0c/0c0c";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Foreground and Background mapped to different indices (e.g. via DECAC)
        {
            _testGetSet->_response.clear(); // manually clear (since we aren't issuing a call that will empty it)
            auto retentionScope = _testGetSet->EnableInputRetentionInScope();
            renderSettings.SetColorAliasIndex(ColorAlias::DefaultForeground, TextColor::DARK_RED);
            renderSettings.SetColorAliasIndex(ColorAlias::DefaultBackground, TextColor::BRIGHT_GREEN);
            _pDispatch->RequestXtermColorResource(10);
            _pDispatch->RequestXtermColorResource(11);
            expectedResponse = OSC;
            expectedResponse += L"10;rgb:cccc/2424/2424";
            expectedResponse += ST;
            expectedResponse += OSC;
            expectedResponse += L"11;rgb:0000/ffff/0000";
            expectedResponse += ST;
            _testGetSet->ValidateInputEvent(expectedResponse.c_str());
        }

        _pDispatch->RequestXtermColorResource(12);
        expectedResponse = OSC;
        expectedResponse += L"12;rgb:ffff/0000/0000";
        expectedResponse += ST;
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Resource set to unrepresentable color
        _testGetSet->_response.clear(); // manually clear (since we aren't issuing a call that will empty it)
        renderSettings.SetColorTableEntry(TextColor::CURSOR_COLOR, INVALID_COLOR);
        _pDispatch->RequestXtermColorResource(12);
        expectedResponse = L"";
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        // Unsupported resource - no mapped color
        _testGetSet->_response.clear();
        _pDispatch->RequestXtermColorResource(13);
        expectedResponse = L"";
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());
    }

    TEST_METHOD(TabulationStopReportTests)
    {
        _testGetSet->PrepData();
        auto& textBuffer = *_testGetSet->_textBuffer;
        auto& stateMachine = *_testGetSet->_stateMachine;

        Log::Comment(L"Default tabs stops in 80-column mode");
        textBuffer.ResizeTraditional({ 80, 600 });
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u9/17/25/33/41/49/57/65/73\033\\");

        Log::Comment(L"Default tabs stops in 132-column mode");
        textBuffer.ResizeTraditional({ 132, 600 });
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u9/17/25/33/41/49/57/65/73/81/89/97/105/113/121/129\033\\");

        Log::Comment(L"Custom tab stops in 80 columns");
        textBuffer.ResizeTraditional({ 80, 600 });
        _testGetSet->_stateMachine->ProcessString(L"\033P2$t30/60/120/240\033\\");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u30/60\033\\");

        Log::Comment(L"After expanding width to 132 columns");
        textBuffer.ResizeTraditional({ 132, 600 });
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u30/60/120\033\\");
        textBuffer.ResizeTraditional({ 80, 600 });

        Log::Comment(L"Out of order tab stops");
        stateMachine.ProcessString(L"\033P2$t44/22/66\033\\");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u22/44/66\033\\");

        Log::Comment(L"Empty tab stop are ignored");
        stateMachine.ProcessString(L"\033P2$t3//7\033\\");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u3/7\033\\");

        Log::Comment(L"'0' tab stops are ignored");
        stateMachine.ProcessString(L"\033P2$t0/5/10\033\\");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u5/10\033\\");

        Log::Comment(L"'1' tab stops are ignored");
        stateMachine.ProcessString(L"\033P2$t1/8/18\033\\");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u8/18\033\\");

        Log::Comment(L"Clear tab stops");
        _pDispatch->TabClear(DispatchTypes::TabClearType::ClearAllColumns);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::TabulationStopReport);
        _testGetSet->ValidateInputEvent(L"\033P2$u\033\\");
    }

    TEST_METHOD(CursorInformationReportTests)
    {
        _testGetSet->PrepData();
        auto& textBuffer = *_testGetSet->_textBuffer;
        auto& stateMachine = *_testGetSet->_stateMachine;
        auto& termOutput = _pDispatch->_termOutput;
        const auto viewportTop = _testGetSet->_viewport.top;
        auto attributes = TextAttribute{};

        Log::Comment(L"Initial state");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;1;1;@;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Cursor position");
        textBuffer.GetCursor().SetPosition({ 3, viewportTop + 2 });
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;@;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Intense rendition");
        attributes.SetIntense(true);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;A;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Underlined rendition");
        attributes.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;C;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Blinking rendition");
        attributes.SetBlinking(true);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;G;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Reverse video rendition");
        attributes.SetReverseVideo(true);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;O;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Invisible rendition");
        attributes.SetInvisible(true);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;_;@;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Protected attribute");
        attributes.SetProtected(true);
        textBuffer.SetCurrentAttributes(attributes);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u3;4;1;_;A;@;0;2;@;BBBB\033\\");

        Log::Comment(L"Origin mode");
        _pDispatch->SetMode(DispatchTypes::DECOM_OriginMode);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;1;1;_;A;A;0;2;@;BBBB\033\\");

        Log::Comment(L"Single shift 2");
        _pDispatch->SingleShift(2);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;1;1;_;A;C;0;2;@;BBBB\033\\");

        Log::Comment(L"Single shift 3");
        _pDispatch->SingleShift(3);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;1;1;_;A;E;0;2;@;BBBB\033\\");

        Log::Comment(L"Delayed EOL wrap");
        _pDispatch->CursorForward(999);
        _pDispatch->Print(L'*');
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;0;2;@;BBBB\033\\");

        Log::Comment(L"Locking shifts");
        _pDispatch->LockingShift(1);
        _pDispatch->LockingShiftRight(3);
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;1;3;@;BBBB\033\\");

        Log::Comment(L"94 charset designations");
        termOutput.AssignUserPreferenceCharset(VTID("%5"), false);
        _pDispatch->Designate94Charset(0, "%5");
        _pDispatch->Designate94Charset(1, "<");
        _pDispatch->Designate94Charset(2, "0");
        _pDispatch->Designate94Charset(3, "K");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;1;3;@;%5<0K\033\\");

        Log::Comment(L"96 charset designation (G1)");
        _pDispatch->Designate96Charset(1, "H");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;1;3;B;%5H0K\033\\");

        Log::Comment(L"96 charset designation (G2)");
        _pDispatch->Designate96Charset(2, "M");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;1;3;F;%5HMK\033\\");

        Log::Comment(L"96 charset designation (G3)");
        _pDispatch->Designate96Charset(3, "B");
        _pDispatch->RequestPresentationStateReport(DispatchTypes::PresentationReportFormat::CursorInformationReport);
        _testGetSet->ValidateInputEvent(L"\033P1$u1;100;1;_;A;I;1;3;N;%5HMB\033\\");

        Log::Comment(L"Restore cursor position");
        stateMachine.ProcessString(L"\033P1$t3;4;1;@;@;@;0;2;@;BBBB\033\\");
        auto expectedPosition = til::point{ 3, viewportTop + 2 };
        VERIFY_ARE_EQUAL(expectedPosition, textBuffer.GetCursor().GetPosition());

        Log::Comment(L"Restore rendition attributes");

        // In the following sequence, U (0101 0101) represents the bold, blinking, invisible attributes to be active.
        stateMachine.ProcessString(L"\033P1$t1;1;1;U;@;@;0;2;@;BBBB\033\\");
        attributes = {};
        attributes.SetIntense(true); // bold
        attributes.SetBlinking(true);
        attributes.SetInvisible(true);
        VERIFY_ARE_EQUAL(attributes, textBuffer.GetCurrentAttributes());

        // In the following sequence, J (0100 1010) represents the underline, reverse video attributes to be active.
        stateMachine.ProcessString(L"\033P1$t1;1;1;J;A;@;0;2;@;BBBB\033\\");
        attributes = {};
        attributes.SetUnderlineStyle(UnderlineStyle::SinglyUnderlined);
        attributes.SetReverseVideo(true);
        attributes.SetProtected(true);
        VERIFY_ARE_EQUAL(attributes, textBuffer.GetCurrentAttributes());

        Log::Comment(L"Restore flags");
        stateMachine.ProcessString(L"\033P1$t1;1;1;@;@;E;0;2;@;BBBB\033\\");
        VERIFY_IS_TRUE(_pDispatch->_modes.test(AdaptDispatch::Mode::Origin));
        VERIFY_IS_FALSE(termOutput.IsSingleShiftPending(2));
        VERIFY_IS_TRUE(termOutput.IsSingleShiftPending(3));
        VERIFY_IS_FALSE(textBuffer.GetCursor().GetDelayEOLWrap().has_value());
        stateMachine.ProcessString(L"\033P1$t1;1;1;@;@;J;0;2;@;BBBB\033\\");
        VERIFY_IS_FALSE(_pDispatch->_modes.test(AdaptDispatch::Mode::Origin));
        VERIFY_IS_TRUE(termOutput.IsSingleShiftPending(2));
        VERIFY_IS_FALSE(termOutput.IsSingleShiftPending(3));
        VERIFY_IS_TRUE(textBuffer.GetCursor().GetDelayEOLWrap().has_value());

        Log::Comment(L"Restore charset configuration");
        stateMachine.ProcessString(L"\033P1$t1;1;1;@;@;@;3;1;H;ABCF\033\\");
        VERIFY_ARE_EQUAL(3u, termOutput.GetLeftSetNumber());
        VERIFY_ARE_EQUAL(1u, termOutput.GetRightSetNumber());
        VERIFY_ARE_EQUAL(94u, termOutput.GetCharsetSize(0));
        VERIFY_ARE_EQUAL(94u, termOutput.GetCharsetSize(1));
        VERIFY_ARE_EQUAL(94u, termOutput.GetCharsetSize(2));
        VERIFY_ARE_EQUAL(96u, termOutput.GetCharsetSize(3));
        VERIFY_ARE_EQUAL(VTID("A"), termOutput.GetCharsetId(0));
        VERIFY_ARE_EQUAL(VTID("B"), termOutput.GetCharsetId(1));
        VERIFY_ARE_EQUAL(VTID("C"), termOutput.GetCharsetId(2));
        VERIFY_ARE_EQUAL(VTID("F"), termOutput.GetCharsetId(3));
    }

    TEST_METHOD(CursorKeysModeTest)
    {
        Log::Comment(L"Starting test...");
        _terminalInput.SetInputMode(TerminalInput::Mode::CursorKey, true);

        // success cases
        // set numeric mode = true
        Log::Comment(L"Test 1: application mode = false");
        _pDispatch->ResetMode(DispatchTypes::DECCKM_CursorKeysMode);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::CursorKey));

        // set numeric mode = false
        Log::Comment(L"Test 2: application mode = true");
        _pDispatch->SetMode(DispatchTypes::DECCKM_CursorKeysMode);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::CursorKey));
    }

    TEST_METHOD(KeypadModeTest)
    {
        Log::Comment(L"Starting test...");
        _terminalInput.SetInputMode(TerminalInput::Mode::Keypad, true);

        // success cases
        // set numeric mode = true
        Log::Comment(L"Test 1: application mode = false");
        _pDispatch->SetKeypadMode(false);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::Keypad));

        // set numeric mode = false
        Log::Comment(L"Test 2: application mode = true");
        _pDispatch->SetKeypadMode(true);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::Keypad));
    }

    TEST_METHOD(AnsiModeTest)
    {
        Log::Comment(L"Starting test...");
        _stateMachine->SetParserMode(StateMachine::Mode::Ansi, false);

        // success cases
        // set ansi mode = true
        Log::Comment(L"Test 1: ansi mode = true");
        _pDispatch->SetAnsiMode(true);
        VERIFY_IS_TRUE(_stateMachine->GetParserMode(StateMachine::Mode::Ansi));

        // set ansi mode = false
        Log::Comment(L"Test 2: ansi mode = false.");
        _pDispatch->SetAnsiMode(false);
        VERIFY_IS_FALSE(_stateMachine->GetParserMode(StateMachine::Mode::Ansi));
    }

    TEST_METHOD(AllowBlinkingTest)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData();

        // success cases
        // set blinking mode = true
        Log::Comment(L"Test 1: enable blinking = true");
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(false);
        _pDispatch->SetMode(DispatchTypes::ATT610_StartCursorBlink);
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCursor().IsBlinking());

        // set blinking mode = false
        Log::Comment(L"Test 2: enable blinking = false");
        _testGetSet->_textBuffer->GetCursor().SetIsBlinking(true);
        _pDispatch->ResetMode(DispatchTypes::ATT610_StartCursorBlink);
        VERIFY_IS_FALSE(_testGetSet->_textBuffer->GetCursor().IsBlinking());
    }

    TEST_METHOD(ScrollMarginsTest)
    {
        Log::Comment(L"Starting test...");

        til::inclusive_rect srTestMargins;
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 100, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport.right = 8;
        _testGetSet->_viewport.bottom = 8;
        auto sScreenHeight = _testGetSet->_viewport.bottom - _testGetSet->_viewport.top;

        Log::Comment(L"Test 1: Verify having both values is valid.");
        _pDispatch->SetTopBottomScrollingMargins(2, 6);
        VERIFY_ARE_EQUAL(2, _pDispatch->_scrollMargins.top + 1);
        VERIFY_ARE_EQUAL(6, _pDispatch->_scrollMargins.bottom + 1);

        Log::Comment(L"Test 2: Verify having only top is valid.");
        _pDispatch->SetTopBottomScrollingMargins(7, 0);
        VERIFY_ARE_EQUAL(7, _pDispatch->_scrollMargins.top + 1);
        VERIFY_ARE_EQUAL(sScreenHeight, _pDispatch->_scrollMargins.bottom + 1);

        Log::Comment(L"Test 3: Verify having only bottom is valid.");
        _pDispatch->SetTopBottomScrollingMargins(0, 7);
        VERIFY_ARE_EQUAL(1, _pDispatch->_scrollMargins.top + 1);
        VERIFY_ARE_EQUAL(7, _pDispatch->_scrollMargins.bottom + 1);

        Log::Comment(L"Test 4: Verify having no values is valid.");
        _pDispatch->SetTopBottomScrollingMargins(0, 0);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 5: Verify having both values, but bad bounds has no effect.");
        _pDispatch->_scrollMargins = {};
        _pDispatch->SetTopBottomScrollingMargins(7, 3);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 6: Verify setting margins to (0, height) clears them");
        // First set,
        _pDispatch->SetTopBottomScrollingMargins(2, 6);
        // Then clear
        _pDispatch->SetTopBottomScrollingMargins(0, sScreenHeight);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 7: Verify setting margins to (1, height) clears them");
        // First set,
        _pDispatch->SetTopBottomScrollingMargins(2, 6);
        // Then clear
        _pDispatch->SetTopBottomScrollingMargins(1, sScreenHeight);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 8: Verify setting margins to (1, 0) clears them");
        // First set,
        _pDispatch->SetTopBottomScrollingMargins(2, 6);
        // Then clear
        _pDispatch->SetTopBottomScrollingMargins(1, 0);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 9: Verify having top and bottom margin the same has no effect.");
        _pDispatch->_scrollMargins = {};
        _pDispatch->SetTopBottomScrollingMargins(4, 4);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 10: Verify having top margin out of bounds has no effect.");
        _pDispatch->_scrollMargins = {};
        _pDispatch->SetTopBottomScrollingMargins(sScreenHeight + 1, sScreenHeight + 10);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);

        Log::Comment(L"Test 11: Verify having bottom margin out of bounds has no effect.");
        _pDispatch->_scrollMargins = {};
        _pDispatch->SetTopBottomScrollingMargins(1, sScreenHeight + 1);
        VERIFY_ARE_EQUAL(til::inclusive_rect{}, _pDispatch->_scrollMargins);
    }

    TEST_METHOD(PartialMarginRotationGate)
    {
        struct Case
        {
            VTInt marginTop;
            VTInt marginBottom;
            til::rect rect;
            VTInt delta;
            bool rotate;
        };
        static constexpr Case cases[]{
            { 0, 0, { 0, 0, 8, 8 }, -1, false },
            { 1, 8, { 0, 0, 8, 8 }, 1, false },
            { 0, 0, { 0, 3, 8, 8 }, 1, false },
            { 2, 7, { 0, 1, 8, 7 }, -1, true },
            { 2, 7, { 0, 3, 8, 7 }, 2, true },
            { 2, 7, { 0, 3, 8, 7 }, -2, true },
            { 2, 7, { 1, 1, 7, 7 }, -1, false },
            { 2, 7, { 1, 1, 7, 7 }, 2, false },
            { 1, 6, { 0, 0, 8, 6 }, -1, true },
            { 3, 8, { 0, 2, 8, 8 }, 1, true },
            { 2, 6, { 0, 0, 8, 6 }, -1, false },
            { 2, 6, { 0, 6, 8, 9 }, 1, false },
            { 2, 6, { 0, 1, 8, 7 }, -1, false },
            { 2, 7, { 0, 1, 8, 7 }, 6, false },
            { 2, 7, { 0, 1, 8, 7 }, -8, false },
            { 2, 7, { 0, 1, 8, 7 }, 0, false },
        };

        for (const auto pageTop : { 0, 2 })
        {
            for (const auto& c : cases)
            {
                _testGetSet->PrepData();
                _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 8, 12 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
                _testGetSet->_viewport = { 0, pageTop, 8, pageTop + 8 };
                auto& buffer = *_testGetSet->_textBuffer;
                _pDispatch->SetTopBottomScrollingMargins(c.marginTop, c.marginBottom);
                for (auto i = 0; i < 3; ++i)
                {
                    buffer.IncrementCircularBuffer(TextAttribute{});
                }
                for (til::CoordType y = 0; y < 12; ++y)
                {
                    const auto text = std::wstring(8, static_cast<wchar_t>(L'A' + y));
                    RowWriteState state{ .text = text, .columnLimit = 8 };
                    buffer.GetMutableRowByOffset(y).ReplaceText(state);
                }
                std::array<const wchar_t*, 12> storage;
                for (til::CoordType y = 0; y < 12; ++y)
                {
                    til::at(storage, y) = buffer.GetRowByOffset(y).GetText().data();
                }

                auto rect = c.rect;
                rect.top += pageTop;
                rect.bottom += pageTop;
                const auto distance = std::min(std::abs(c.delta), rect.height());
                const auto destinationTop = c.delta > 0 ? rect.top + distance : rect.top;
                const auto destinationBottom = c.delta > 0 ? rect.bottom : rect.bottom - distance;
                const auto eraseTop = c.delta > 0 ? rect.top : rect.bottom - distance;
                _pDispatch->_ScrollRectVertically(_pDispatch->_pages.ActivePage(), rect, c.delta);
                for (til::CoordType y = 0; y < 12; ++y)
                {
                    const auto moved = y >= destinationTop && y < destinationBottom;
                    const auto erased = y >= eraseTop && y < eraseTop + distance;
                    const auto source = moved ? y - c.delta : y;
                    auto expected = std::wstring(8, static_cast<wchar_t>(L'A' + y));
                    const auto ch = erased ? L' ' : static_cast<wchar_t>(L'A' + source);
                    std::fill(expected.begin() + rect.left, expected.begin() + rect.right, ch);
                    VERIFY_IS_TRUE(buffer.GetRowByOffset(y).GetText() == expected);
                    if (c.rotate && moved)
                    {
                        VERIFY_IS_TRUE(buffer.GetRowByOffset(y).GetText().data() == til::at(storage, source));
                    }
                    else if (!c.rotate || y < rect.top || y >= rect.bottom)
                    {
                        VERIFY_IS_TRUE(buffer.GetRowByOffset(y).GetText().data() == til::at(storage, y));
                    }
                }
            }
        }
    }

    TEST_METHOD(PartialMarginRotationCommands)
    {
        enum class Command
        {
            LineFeed,
            ReverseLineFeed,
            ScrollUp,
            ScrollDown,
            InsertLine,
            DeleteLine,
        };
        for (const auto command : { Command::LineFeed, Command::ReverseLineFeed, Command::ScrollUp,
                                    Command::ScrollDown, Command::InsertLine, Command::DeleteLine })
        {
            _testGetSet->PrepData();
            _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 8, 12 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
            _testGetSet->_viewport = { 0, 2, 8, 10 };
            _pDispatch->SetTopBottomScrollingMargins(2, 7);
            auto& buffer = *_testGetSet->_textBuffer;
            TextBuffer expected{ til::size{ 8, 12 }, TextAttribute{}, 0, false, &_testGetSet->_renderer };
            for (til::CoordType y = 0; y < 12; ++y)
            {
                const auto text = std::wstring(8, static_cast<wchar_t>(L'A' + y));
                RowWriteState state{ .text = text, .columnLimit = 8 };
                buffer.GetMutableRowByOffset(y).ReplaceText(state);
                buffer.CopyRow(y, y, expected);
            }
            const auto insertDelete = command == Command::InsertLine || command == Command::DeleteLine;
            const auto down = command == Command::ReverseLineFeed || command == Command::ScrollDown || command == Command::InsertLine;
            const auto rectTop = insertDelete ? 5 : 3;
            const auto rectBottom = 9;
            const auto delta = down ? 1 : -1;
            const auto top = down ? rectTop : rectTop + 1;
            const auto destination = top + delta;
            const auto sourceStorage = buffer.GetRowByOffset(top).GetText().data();
            buffer.GetCursor().SetPosition({ 0, insertDelete ? 5 : down ? 3 : 8 });
            expected.ScrollRows(top, rectBottom - rectTop - 1, delta);
            const auto eraseTop = down ? rectTop : rectBottom - 1;
            expected.FillRect({ 0, eraseTop, 8, eraseTop + 1 }, L" ", TextAttribute{});
            expected.ResetLineRenditionRange(eraseTop, eraseTop + 1);
            switch (command)
            {
            case Command::LineFeed:
                _pDispatch->LineFeed(DispatchTypes::LineFeedType::WithoutReturn);
                break;
            case Command::ReverseLineFeed:
                _pDispatch->ReverseLineFeed();
                break;
            case Command::ScrollUp:
                _pDispatch->ScrollUp(1);
                break;
            case Command::ScrollDown:
                _pDispatch->ScrollDown(1);
                break;
            case Command::InsertLine:
                _pDispatch->InsertLine(1);
                break;
            case Command::DeleteLine:
                _pDispatch->DeleteLine(1);
                break;
            }
            VERIFY_IS_TRUE(buffer.GetRowByOffset(destination).GetText().data() == sourceStorage);
            for (til::CoordType y = 0; y < 12; ++y)
            {
                VERIFY_IS_TRUE(buffer.GetRowByOffset(y).GetText() == expected.GetRowByOffset(y).GetText());
                VERIFY_IS_TRUE(buffer.GetRowByOffset(y).Attributes() == expected.GetRowByOffset(y).Attributes());
            }
        }
    }

    TEST_METHOD(LineFeedTest)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData();
        auto& cursor = _testGetSet->_textBuffer->GetCursor();

        Log::Comment(L"Test 1: Line feed without carriage return.");
        cursor.SetPosition({ 10, 0 });
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::WithoutReturn);
        VERIFY_ARE_EQUAL(til::point(10, 1), cursor.GetPosition());

        Log::Comment(L"Test 2: Line feed with carriage return.");
        cursor.SetPosition({ 10, 0 });
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::WithReturn);
        VERIFY_ARE_EQUAL(til::point(0, 1), cursor.GetPosition());

        Log::Comment(L"Test 3: Line feed depends on mode, and mode reset.");
        _testGetSet->_systemMode.reset(ITerminalApi::Mode::LineFeed);
        cursor.SetPosition({ 10, 0 });
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::DependsOnMode);
        VERIFY_ARE_EQUAL(til::point(10, 1), cursor.GetPosition());

        Log::Comment(L"Test 4: Line feed depends on mode, and mode set.");
        _testGetSet->_systemMode.set(ITerminalApi::Mode::LineFeed);
        cursor.SetPosition({ 10, 0 });
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::DependsOnMode);
        VERIFY_ARE_EQUAL(til::point(0, 1), cursor.GetPosition());
    }

    TEST_METHOD(SetConsoleTitleTest)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: set title to be non-null");
        _testGetSet->_setWindowTitleResult = TRUE;
        _testGetSet->_expectedWindowTitle = L"Foo bar";

        _pDispatch->SetWindowTitle(_testGetSet->_expectedWindowTitle);

        Log::Comment(L"Test 2: set title to be null");
        _testGetSet->_setWindowTitleResult = FALSE;
        _testGetSet->_expectedWindowTitle = {};

        _pDispatch->SetWindowTitle({});
    }

    TEST_METHOD(TestMouseModes)
    {
        Log::Comment(L"Starting test...");

        Log::Comment(L"Test 1: Test Default Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::DefaultMouseTracking, false);
        _pDispatch->SetMode(DispatchTypes::VT200_MOUSE_MODE);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::DefaultMouseTracking));
        _pDispatch->ResetMode(DispatchTypes::VT200_MOUSE_MODE);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::DefaultMouseTracking));

        Log::Comment(L"Test 2: Test UTF-8 Extended Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::Utf8MouseEncoding, false);
        _pDispatch->SetMode(DispatchTypes::UTF8_EXTENDED_MODE);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::Utf8MouseEncoding));
        _pDispatch->ResetMode(DispatchTypes::UTF8_EXTENDED_MODE);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::Utf8MouseEncoding));

        Log::Comment(L"Test 3: Test SGR Extended Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::SgrMouseEncoding, false);
        _pDispatch->SetMode(DispatchTypes::SGR_EXTENDED_MODE);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::SgrMouseEncoding));
        _pDispatch->ResetMode(DispatchTypes::SGR_EXTENDED_MODE);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::SgrMouseEncoding));

        Log::Comment(L"Test 4: Test Button-Event Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::ButtonEventMouseTracking, false);
        _pDispatch->SetMode(DispatchTypes::BUTTON_EVENT_MOUSE_MODE);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::ButtonEventMouseTracking));
        _pDispatch->ResetMode(DispatchTypes::BUTTON_EVENT_MOUSE_MODE);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::ButtonEventMouseTracking));

        Log::Comment(L"Test 5: Test Any-Event Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::AnyEventMouseTracking, false);
        _pDispatch->SetMode(DispatchTypes::ANY_EVENT_MOUSE_MODE);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::AnyEventMouseTracking));
        _pDispatch->ResetMode(DispatchTypes::ANY_EVENT_MOUSE_MODE);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::AnyEventMouseTracking));

        Log::Comment(L"Test 6: Test Alt Scroll Mouse Mode");
        _terminalInput.SetInputMode(TerminalInput::Mode::AlternateScroll, false);
        _pDispatch->SetMode(DispatchTypes::ALTERNATE_SCROLL);
        VERIFY_IS_TRUE(_terminalInput.GetInputMode(TerminalInput::Mode::AlternateScroll));
        _pDispatch->ResetMode(DispatchTypes::ALTERNATE_SCROLL);
        VERIFY_IS_FALSE(_terminalInput.GetInputMode(TerminalInput::Mode::AlternateScroll));
    }

    TEST_METHOD(Xterm256ColorTest)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED

        VTParameter rgOptions[16];
        size_t cOptions = 3;

        _testGetSet->_expectedAttribute = _testGetSet->_textBuffer->GetCurrentAttributes();

        Log::Comment(L"Test 1: Change Foreground");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = (DispatchTypes::GraphicsOptions)2; // Green
        _testGetSet->_expectedAttribute.SetIndexedForeground256(TextColor::DARK_GREEN);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Change Background");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = (DispatchTypes::GraphicsOptions)9; // Bright Red
        _testGetSet->_expectedAttribute.SetIndexedBackground256(TextColor::BRIGHT_RED);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 3: Change Foreground to RGB color");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = (DispatchTypes::GraphicsOptions)42; // Arbitrary Color
        _testGetSet->_expectedAttribute.SetIndexedForeground256(42);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 4: Change Background to RGB color");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = (DispatchTypes::GraphicsOptions)142; // Arbitrary Color
        _testGetSet->_expectedAttribute.SetIndexedBackground256(142);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 5: Change Foreground to Legacy Attr while BG is RGB color");
        // Unfortunately this test isn't all that good, because the adapterTest adapter isn't smart enough
        //   to have its own color table and translate the preexisting RGB BG into a legacy BG.
        // Fortunately, the ft_api:RgbColorTests IS smart enough to test that.
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = (DispatchTypes::GraphicsOptions)9; // Bright Red
        _testGetSet->_expectedAttribute.SetIndexedForeground256(TextColor::BRIGHT_RED);
        _pDispatch->SetGraphicsRendition({ rgOptions, cOptions });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(XtermExtendedColorDefaultParameterTest)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED

        VTParameter rgOptions[16];

        _testGetSet->_expectedAttribute = _testGetSet->_textBuffer->GetCurrentAttributes();

        Log::Comment(L"Test 1: Change Indexed Foreground without index parameter");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        _testGetSet->_expectedAttribute.SetIndexedForeground256(TextColor::DARK_BLACK);
        _pDispatch->SetGraphicsRendition({ rgOptions, 2 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Change Indexed Background with default index parameter");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = {};
        _testGetSet->_expectedAttribute.SetIndexedBackground256(TextColor::DARK_BLACK);
        _pDispatch->SetGraphicsRendition({ rgOptions, 3 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 3: Change RGB Foreground with all RGB parameters missing");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::RGBColorOrFaint;
        _testGetSet->_expectedAttribute.SetForeground(RGB(0, 0, 0));
        _pDispatch->SetGraphicsRendition({ rgOptions, 2 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 4: Change RGB Background with some missing RGB parameters");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::RGBColorOrFaint;
        rgOptions[2] = 123;
        _testGetSet->_expectedAttribute.SetBackground(RGB(123, 0, 0));
        _pDispatch->SetGraphicsRendition({ rgOptions, 3 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 5: Change RGB Foreground with some default RGB parameters");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::RGBColorOrFaint;
        rgOptions[2] = {};
        rgOptions[3] = {};
        rgOptions[4] = 123;
        _testGetSet->_expectedAttribute.SetForeground(RGB(0, 0, 123));
        _pDispatch->SetGraphicsRendition({ rgOptions, 5 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 6: Ignore Rgb color when R, G or B is out of range (>255)");
        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::RGBColorOrFaint;
        rgOptions[2] = 283;
        rgOptions[3] = 182;
        rgOptions[4] = 123;
        // expect no change
        _testGetSet->_expectedAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED };
        _pDispatch->SetGraphicsRendition({ rgOptions, 5 });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 7: Ignore indexed color when index is out of range (>255)");
        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        rgOptions[1] = DispatchTypes::GraphicsOptions::BlinkOrXterm256Index;
        rgOptions[2] = 283;
        // expect no change
        _testGetSet->_expectedAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED };
        _pDispatch->SetGraphicsRendition({ rgOptions, 3 });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(XtermExtendedSubParameterColorTest)
    {
        Log::Comment(L"Starting test...");

        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED

        VTParameter rgOptions[1];
        std::vector<VTParameter> rgSubParamOpts;
        std::vector<std::pair<BYTE, BYTE>> subParamRanges;

        _testGetSet->_expectedAttribute = _testGetSet->_textBuffer->GetCurrentAttributes();

        Log::Comment(L"Test 1: Change Indexed Foreground without index sub parameter");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 5 } }, rgSubParamOpts, subParamRanges);
        _testGetSet->_expectedAttribute.SetIndexedForeground256(TextColor::DARK_BLACK);
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 2: Change Indexed Background with default index sub parameter");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 5, {} } }, rgSubParamOpts, subParamRanges);
        _testGetSet->_expectedAttribute.SetIndexedBackground256(TextColor::DARK_BLACK);
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 3: Change RGB Foreground with all RGB sub parameters missing");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 2 } }, rgSubParamOpts, subParamRanges);
        _testGetSet->_expectedAttribute.SetForeground(RGB(0, 0, 0));
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 4: Change RGB Background with some missing RGB sub parameters");
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 2, {}, 123 } }, rgSubParamOpts, subParamRanges);
        _testGetSet->_expectedAttribute.SetBackground(RGB(123, 0, 0));
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 5: Change RGB Foreground with some default RGB sub parameters");
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 2, {}, {}, {}, 123 } }, rgSubParamOpts, subParamRanges);
        _testGetSet->_expectedAttribute.SetForeground(RGB(0, 0, 123));
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 6: Ignore color when ColorSpaceID is not empty");
        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 2, 7, 182, 182, 123 } }, rgSubParamOpts, subParamRanges);
        // expect no change
        _testGetSet->_expectedAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED };
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 7: Ignore Rgb color when R, G or B is out of range (>255)");
        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED
        rgOptions[0] = DispatchTypes::GraphicsOptions::BackgroundExtended;
        // Ensure r, g and b set a color that is different from current color.
        // Otherwise, the test will pass even if the color is not ignored.
        _testGetSet->MakeSubParamsAndRanges({ { 2, {}, 128, 283, 155 } }, rgSubParamOpts, subParamRanges);
        // expect no change
        _testGetSet->_expectedAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED };
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();

        Log::Comment(L"Test 8: Ignore indexed color when index is out of range (>255)");
        _testGetSet->PrepData(); // default color from here is gray on black, FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED
        rgOptions[0] = DispatchTypes::GraphicsOptions::ForegroundExtended;
        _testGetSet->MakeSubParamsAndRanges({ { 5, 283 } }, rgSubParamOpts, subParamRanges);
        // expect no change
        _testGetSet->_expectedAttribute = TextAttribute{ FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_RED };
        _pDispatch->SetGraphicsRendition({ rgOptions, rgSubParamOpts, subParamRanges });
        _testGetSet->ValidateExpectedAttributes();
    }

    TEST_METHOD(SetColorTableValue)
    {
        _testGetSet->PrepData();

        const auto testColor = RGB(1, 2, 3);
        const auto& renderSettings = _testGetSet->_renderer._renderSettings;

        for (size_t i = 0; i < 256; i++)
        {
            _pDispatch->SetColorTableEntry(i, testColor);
            VERIFY_ARE_EQUAL(testColor, renderSettings.GetColorTableEntry(i));
        }
    }

    TEST_METHOD(SoftFontSizeDetection)
    {
        using CellMatrix = DispatchTypes::DrcsCellMatrix;
        using FontSet = DispatchTypes::DrcsFontSet;
        using FontUsage = DispatchTypes::DrcsFontUsage;

        FontBuffer fontBuffer;
        til::size expectedCellSize;

        const auto decdld = [&](const auto cmw, const auto cmh, const auto ss, const auto u, const std::wstring_view data = {}) {
            const auto cellMatrix = static_cast<DispatchTypes::DrcsCellMatrix>(cmw);
            if (!fontBuffer.SetEraseControl(DispatchTypes::DrcsEraseControl::AllChars))
            {
                return false;
            }
            if (!fontBuffer.SetAttributes(cellMatrix, cmh, ss, u))
            {
                return false;
            }
            if (!fontBuffer.SetStartChar(0, DispatchTypes::CharsetSize::Size94))
            {
                return false;
            }

            fontBuffer.AddSixelData(L'B'); // Charset identifier
            for (auto ch : data)
            {
                fontBuffer.AddSixelData(ch);
            }
            if (!fontBuffer.FinalizeSixelData())
            {
                return false;
            }

            const auto cellSize = fontBuffer.GetCellSize();
            Log::Comment(NoThrowString().Format(L"Cell size: %dx%d", cellSize.width, cellSize.height));
            VERIFY_ARE_EQUAL(expectedCellSize.width, cellSize.width);
            VERIFY_ARE_EQUAL(expectedCellSize.height, cellSize.height);
            return true;
        };

        // Matrix sizes at 80x24 should always use a 10x10 cell size (VT2xx).
        Log::Comment(L"Matrix 5x10 for 80x24 font set with text usage");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size5x10, 0, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Matrix 6x10 for 80x24 font set with text usage");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size6x10, 0, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Matrix 7x10 for 80x24 font set with text usage");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size7x10, 0, FontSet::Size80x24, FontUsage::Text));

        // At 132x24 the cell size is typically 6x10 (VT240), but could be 10x10 (VT220)
        Log::Comment(L"Matrix 5x10 for 132x24 font set with text usage");
        expectedCellSize = { 6, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size5x10, 0, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Matrix 6x10 for 132x24 font set with text usage");
        expectedCellSize = { 6, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size6x10, 0, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Matrix 7x10 for 132x24 font set with text usage (VT220 only)");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size7x10, 0, FontSet::Size132x24, FontUsage::Text));

        // Full cell usage is invalid for all matrix sizes except 6x10 at 132x24.
        Log::Comment(L"Matrix 5x10 for 80x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Size5x10, 0, FontSet::Size80x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 6x10 for 80x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Size6x10, 0, FontSet::Size80x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 7x10 for 80x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Size7x10, 0, FontSet::Size80x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 5x10 for 132x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Size5x10, 0, FontSet::Size132x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 6x10 for 132x24 font set with full cell usage");
        expectedCellSize = { 6, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size6x10, 0, FontSet::Size132x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 7x10 for 132x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Size7x10, 0, FontSet::Size132x24, FontUsage::FullCell));

        // Matrix size 1 is always invalid.
        Log::Comment(L"Matrix 1 for 80x24 font set with text usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Invalid, 0, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Matrix 1 for 132x24 font set with text usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Invalid, 0, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Matrix 1 for 80x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Invalid, 0, FontSet::Size80x24, FontUsage::FullCell));
        Log::Comment(L"Matrix 1 for 132x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(CellMatrix::Invalid, 0, FontSet::Size132x24, FontUsage::FullCell));

        // The height parameter has no effect when a matrix size is used.
        Log::Comment(L"Matrix 7x10 with unused height parameter");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Size7x10, 20, FontSet::Size80x24, FontUsage::Text));

        // Full cell fonts with explicit dimensions are accepted as their given cell size.
        Log::Comment(L"Explicit 13x17 for 80x24 font set with full cell usage");
        expectedCellSize = { 13, 17 };
        VERIFY_IS_TRUE(decdld(13, 17, FontSet::Size80x24, FontUsage::FullCell));
        Log::Comment(L"Explicit 9x25 for 132x24 font set with full cell usage");
        expectedCellSize = { 9, 25 };
        VERIFY_IS_TRUE(decdld(9, 25, FontSet::Size132x24, FontUsage::FullCell));

        // Cell sizes outside the maximum supported range (16x32) are invalid.
        Log::Comment(L"Explicit 18x38 for 80x24 font set with full cell usage (invalid)");
        VERIFY_IS_FALSE(decdld(18, 38, FontSet::Size80x24, FontUsage::FullCell));

        // Text fonts with explicit dimensions are interpreted as their closest matching device.
        Log::Comment(L"Explicit 12x12 for 80x24 font set with text usage (VT320)");
        expectedCellSize = { 15, 12 };
        VERIFY_IS_TRUE(decdld(12, 12, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Explicit 9x20 for 80x24 font set with text usage (VT340)");
        expectedCellSize = { 10, 20 };
        VERIFY_IS_TRUE(decdld(9, 20, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Explicit 10x30 for 80x24 font set with text usage (VT382)");
        expectedCellSize = { 12, 30 };
        VERIFY_IS_TRUE(decdld(10, 30, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Explicit 8x16 for 80x24 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 10, 16 };
        VERIFY_IS_TRUE(decdld(8, 16, FontSet::Size80x24, FontUsage::Text));
        Log::Comment(L"Explicit 7x12 for 132x24 font set with text usage (VT320)");
        expectedCellSize = { 9, 12 };
        VERIFY_IS_TRUE(decdld(7, 12, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Explicit 5x20 for 132x24 font set with text usage (VT340)");
        expectedCellSize = { 6, 20 };
        VERIFY_IS_TRUE(decdld(5, 20, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Explicit 6x30 for 132x24 font set with text usage (VT382)");
        expectedCellSize = { 7, 30 };
        VERIFY_IS_TRUE(decdld(6, 30, FontSet::Size132x24, FontUsage::Text));
        Log::Comment(L"Explicit 5x16 for 132x24 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 6, 16 };
        VERIFY_IS_TRUE(decdld(5, 16, FontSet::Size132x24, FontUsage::Text));

        // Font sets with more than 24 lines must be VT420/VT5xx.
        Log::Comment(L"80x36 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x36, FontUsage::Text));
        Log::Comment(L"80x48 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 10, 8 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x48, FontUsage::Text));
        Log::Comment(L"132x36 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 6, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x36, FontUsage::Text));
        Log::Comment(L"132x48 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 6, 8 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x48, FontUsage::Text));
        Log::Comment(L"80x36 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 10, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x36, FontUsage::FullCell));
        Log::Comment(L"80x48 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 10, 8 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x48, FontUsage::FullCell));
        Log::Comment(L"132x36 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 6, 10 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x36, FontUsage::FullCell));
        Log::Comment(L"132x48 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 6, 8 };
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x48, FontUsage::FullCell));

        // Without an explicit size, the cell size is estimated from the number of sixels
        // used in the character bitmaps. But note that sixel heights are always a multiple
        // of 6, so will often be larger than the cell size for which they were intended.
        Log::Comment(L"8x12 bitmap for 80x24 font set with text usage (VT2xx)");
        expectedCellSize = { 10, 10 };
        const auto bitmapOf8x12 = L"????????/????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::Text, bitmapOf8x12));
        Log::Comment(L"12x12 bitmap for 80x24 font set with text usage (VT320)");
        expectedCellSize = { 15, 12 };
        const auto bitmapOf12x12 = L"????????????/????????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::Text, bitmapOf12x12));
        Log::Comment(L"9x24 bitmap for 80x24 font set with text usage (VT340)");
        expectedCellSize = { 10, 20 };
        const auto bitmapOf9x24 = L"?????????/?????????/?????????/?????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::Text, bitmapOf9x24));
        Log::Comment(L"10x30 bitmap for 80x24 font set with text usage (VT382)");
        expectedCellSize = { 12, 30 };
        const auto bitmapOf10x30 = L"??????????/??????????/??????????/??????????/??????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::Text, bitmapOf10x30));
        Log::Comment(L"8x18 bitmap for 80x24 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 10, 16 };
        const auto bitmapOf8x18 = L"????????/????????/????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::Text, bitmapOf8x18));

        Log::Comment(L"5x12 bitmap for 132x24 font set with text usage (VT240)");
        expectedCellSize = { 6, 10 };
        const auto bitmapOf5x12 = L"?????/?????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::Text, bitmapOf5x12));
        Log::Comment(L"7x12 bitmap for 132x24 font set with text usage (VT320)");
        expectedCellSize = { 9, 12 };
        const auto bitmapOf7x12 = L"???????/???????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::Text, bitmapOf7x12));
        Log::Comment(L"5x24 bitmap for 132x24 font set with text usage (VT340)");
        expectedCellSize = { 6, 20 };
        const auto bitmapOf5x24 = L"?????/?????/?????/?????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::Text, bitmapOf5x24));
        Log::Comment(L"6x30 bitmap for 132x24 font set with text usage (VT382)");
        expectedCellSize = { 7, 30 };
        const auto bitmapOf6x30 = L"??????/??????/??????/??????/??????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::Text, bitmapOf6x30));
        Log::Comment(L"5x18 bitmap for 132x24 font set with text usage (VT420/VT5xx)");
        expectedCellSize = { 6, 16 };
        const auto bitmapOf5x18 = L"?????/?????/?????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::Text, bitmapOf5x18));

        Log::Comment(L"15x12 bitmap for 80x24 font set with full cell usage (VT320)");
        expectedCellSize = { 15, 12 };
        const auto bitmapOf15x12 = L"???????????????/???????????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::FullCell, bitmapOf15x12));
        Log::Comment(L"10x24 bitmap for 80x24 font set with full cell usage (VT340)");
        expectedCellSize = { 10, 20 };
        const auto bitmapOf10x24 = L"??????????/??????????/??????????/??????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::FullCell, bitmapOf10x24));
        Log::Comment(L"12x30 bitmap for 80x24 font set with full cell usage (VT382)");
        expectedCellSize = { 12, 30 };
        const auto bitmapOf12x30 = L"????????????/????????????/????????????/????????????/????????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::FullCell, bitmapOf12x30));
        Log::Comment(L"10x18 bitmap for 80x24 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 10, 16 };
        const auto bitmapOf10x18 = L"??????????/??????????/??????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size80x24, FontUsage::FullCell, bitmapOf10x18));

        Log::Comment(L"6x12 bitmap for 132x24 font set with full cell usage (VT240)");
        expectedCellSize = { 6, 10 };
        const auto bitmapOf6x12 = L"??????/??????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::FullCell, bitmapOf6x12));
        Log::Comment(L"9x12 bitmap for 132x24 font set with full cell usage (VT320)");
        expectedCellSize = { 9, 12 };
        const auto bitmapOf9x12 = L"?????????/?????????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::FullCell, bitmapOf9x12));
        Log::Comment(L"6x24 bitmap for 132x24 font set with full cell usage (VT340)");
        expectedCellSize = { 6, 20 };
        const auto bitmapOf6x24 = L"??????/??????/??????/??????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::FullCell, bitmapOf6x24));
        Log::Comment(L"7x30 bitmap for 132x24 font set with full cell usage (VT382)");
        expectedCellSize = { 7, 30 };
        const auto bitmapOf7x30 = L"???????/???????/???????/???????/???????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::FullCell, bitmapOf7x30));
        Log::Comment(L"6x18 bitmap for 132x24 font set with full cell usage (VT420/VT5xx)");
        expectedCellSize = { 6, 16 };
        const auto bitmapOf6x18 = L"??????/??????/??????";
        VERIFY_IS_TRUE(decdld(CellMatrix::Default, 0, FontSet::Size132x24, FontUsage::FullCell, bitmapOf6x18));
    }

    TEST_METHOD(TogglingC1ParserMode)
    {
        _stateMachine->SetParserMode(StateMachine::Mode::AcceptC1, false);

        Log::Comment(L"1. Accept C1 controls");
        _pDispatch->AcceptC1Controls(true);
        VERIFY_IS_TRUE(_stateMachine->GetParserMode(StateMachine::Mode::AcceptC1));

        Log::Comment(L"2. Don't accept C1 controls");
        _pDispatch->AcceptC1Controls(false);
        VERIFY_IS_FALSE(_stateMachine->GetParserMode(StateMachine::Mode::AcceptC1));

        Log::Comment(L"3. Designate ISO-2022 coding system");
        // Code page should be set to ISO-8859-1 and C1 parsing enabled
        _testGetSet->_setCodePageResult = true;
        _testGetSet->_expectedCodePage = 28591;
        _pDispatch->DesignateCodingSystem(DispatchTypes::CodingSystem::ISO2022);
        VERIFY_IS_TRUE(_stateMachine->GetParserMode(StateMachine::Mode::AcceptC1));

        Log::Comment(L"4. Designate UTF-8 coding system");
        // Code page should be set to UTF-8 and C1 parsing disabled
        _testGetSet->_setCodePageResult = true;
        _testGetSet->_expectedCodePage = CP_UTF8;
        _pDispatch->DesignateCodingSystem(DispatchTypes::CodingSystem::UTF8);
        VERIFY_IS_FALSE(_stateMachine->GetParserMode(StateMachine::Mode::AcceptC1));
    }

    TEST_METHOD(AssignUserPreferenceCharsets)
    {
        const auto assignCharset = [=](const auto charsetSize, const std::wstring_view charsetId = {}) {
            const auto stringHandler = _pDispatch->AssignUserPreferenceCharset(charsetSize);
            for (auto ch : charsetId)
            {
                stringHandler(ch);
            }
            stringHandler(L'\033'); // String terminator
        };
        auto& termOutput = _pDispatch->_termOutput;
        termOutput.SoftReset();

        Log::Comment(L"DECAUPSS: DEC Supplemental");
        assignCharset(DispatchTypes::CharsetSize::Size94, L"%5");
        VERIFY_ARE_EQUAL(VTID("%5"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(94u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: DEC Greek");
        assignCharset(DispatchTypes::CharsetSize::Size94, L"\"?");
        VERIFY_ARE_EQUAL(VTID("\"?"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(94u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: DEC Hebrew");
        assignCharset(DispatchTypes::CharsetSize::Size94, L"\"4");
        VERIFY_ARE_EQUAL(VTID("\"4"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(94u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: DEC Turkish");
        assignCharset(DispatchTypes::CharsetSize::Size94, L"%0");
        VERIFY_ARE_EQUAL(VTID("%0"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(94u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: DEC Cyrillic");
        assignCharset(DispatchTypes::CharsetSize::Size94, L"&4");
        VERIFY_ARE_EQUAL(VTID("&4"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(94u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-1");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"A");
        VERIFY_ARE_EQUAL(VTID("A"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-2");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"B");
        VERIFY_ARE_EQUAL(VTID("B"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-Greek");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"F");
        VERIFY_ARE_EQUAL(VTID("F"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-Hebrew");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"H");
        VERIFY_ARE_EQUAL(VTID("H"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-Cyrillic");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"L");
        VERIFY_ARE_EQUAL(VTID("L"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());

        Log::Comment(L"DECAUPSS: ISO Latin-5");
        assignCharset(DispatchTypes::CharsetSize::Size96, L"M");
        VERIFY_ARE_EQUAL(VTID("M"), termOutput.GetUserPreferenceCharsetId());
        VERIFY_ARE_EQUAL(96u, termOutput.GetUserPreferenceCharsetSize());
    }

    TEST_METHOD(RequestUserPreferenceCharsets)
    {
        auto& termOutput = _pDispatch->_termOutput;

        Log::Comment(L"DECRQUPSS: DEC Supplemental");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("%5"), false);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P0!u%5\033\\");

        Log::Comment(L"DECRQUPSS: DEC Greek");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("\"?"), false);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P0!u\"?\033\\");

        Log::Comment(L"DECRQUPSS: DEC Hebrew");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("\"4"), false);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P0!u\"4\033\\");

        Log::Comment(L"DECRQUPSS: DEC Turkish");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("%0"), false);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P0!u%0\033\\");

        Log::Comment(L"DECRQUPSS: DEC Cyrillic");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("&4"), false);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P0!u&4\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-1");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("A"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uA\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-2");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("B"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uB\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-Greek");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("F"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uF\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-Hebrew");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("H"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uH\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-Cyrillic");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("L"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uL\033\\");

        Log::Comment(L"DECRQUPSS: ISO Latin-5");
        _testGetSet->PrepData();
        termOutput.AssignUserPreferenceCharset(VTID("M"), true);
        _pDispatch->RequestUserPreferenceCharset();
        _testGetSet->ValidateInputEvent(L"\033P1!uM\033\\");
    }

    TEST_METHOD(MacroDefinitions)
    {
        const auto getMacroText = [&](const auto id) {
            return _pDispatch->_macroBuffer->_macros.at(id);
        };

        Log::Comment(L"Text encoding");
        _stateMachine->ProcessString(L"\033P1;0;0!zText Encoding\033\\");
        VERIFY_ARE_EQUAL(L"Text Encoding", getMacroText(1));

        Log::Comment(L"Hex encoding (uppercase)");
        _stateMachine->ProcessString(L"\033P2;0;1!z486578204A4B4C4D4E4F\033\\");
        VERIFY_ARE_EQUAL(L"Hex JKLMNO", getMacroText(2));

        Log::Comment(L"Hex encoding (lowercase)");
        _stateMachine->ProcessString(L"\033P3;0;1!z486578206a6b6c6d6e6f\033\\");
        VERIFY_ARE_EQUAL(L"Hex jklmno", getMacroText(3));

        Log::Comment(L"Default encoding is text");
        _stateMachine->ProcessString(L"\033P4;0;!zDefault Encoding\033\\");
        VERIFY_ARE_EQUAL(L"Default Encoding", getMacroText(4));

        Log::Comment(L"Default ID is 0");
        _stateMachine->ProcessString(L"\033P;0;0!zDefault ID\033\\");
        VERIFY_ARE_EQUAL(L"Default ID", getMacroText(0));

        Log::Comment(L"Replacing a single macro");
        _stateMachine->ProcessString(L"\033P1;0;0!zRetained\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!zReplaced\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!zNew\033\\");
        VERIFY_ARE_EQUAL(L"Retained", getMacroText(1));
        VERIFY_ARE_EQUAL(L"New", getMacroText(2));

        Log::Comment(L"Replacing all macros");
        _stateMachine->ProcessString(L"\033P1;0;0!zErased\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!zReplaced\033\\");
        _stateMachine->ProcessString(L"\033P2;1;0!zNew\033\\");
        VERIFY_ARE_EQUAL(L"", getMacroText(1));
        VERIFY_ARE_EQUAL(L"New", getMacroText(2));

        Log::Comment(L"Default replacement is a single macro");
        _stateMachine->ProcessString(L"\033P1;0;0!zRetained\033\\");
        _stateMachine->ProcessString(L"\033P2;0;0!zReplaced\033\\");
        _stateMachine->ProcessString(L"\033P2;;0!zNew\033\\");
        VERIFY_ARE_EQUAL(L"Retained", getMacroText(1));
        VERIFY_ARE_EQUAL(L"New", getMacroText(2));

        Log::Comment(L"Repeating three times");
        _stateMachine->ProcessString(L"\033P5;0;1!z526570656174!3;206563686F;207468726565\033\\");
        VERIFY_ARE_EQUAL(L"Repeat echo echo echo three", getMacroText(5));

        Log::Comment(L"Zero repeats once");
        _stateMachine->ProcessString(L"\033P6;0;1!z526570656174!0;206563686F;207A65726F\033\\");
        VERIFY_ARE_EQUAL(L"Repeat echo zero", getMacroText(6));

        Log::Comment(L"Default repeats once");
        _stateMachine->ProcessString(L"\033P7;0;1!z526570656174!;206563686F;2064656661756C74\033\\");
        VERIFY_ARE_EQUAL(L"Repeat echo default", getMacroText(7));

        Log::Comment(L"Unterminated repeat sequence");
        _stateMachine->ProcessString(L"\033P8;0;1!z556E7465726D696E61746564!3;206563686F\033\\");
        VERIFY_ARE_EQUAL(L"Unterminated echo echo echo", getMacroText(8));

        Log::Comment(L"Unexpected semicolon cancels definition");
        _stateMachine->ProcessString(L"\033P9;0;0!zReplaced\033\\");
        _stateMachine->ProcessString(L"\033P9;0;1!z526570656174!3;206563;686F;207468726565\033\\");
        VERIFY_ARE_EQUAL(L"", getMacroText(9));

        Log::Comment(L"Control characters in a text encoding");
        _stateMachine->ProcessString(L"\033P10;0;0!zA\aB\bC\tD\nE\vF\fG\rH\033\\");
        VERIFY_ARE_EQUAL(L"ABCDEFGH", getMacroText(10));

        Log::Comment(L"Control characters in a hex encoding");
        _stateMachine->ProcessString(L"\033P11;0;1!z41\a42\b43\t44\n45\v46\f47\r48\033\\");
        VERIFY_ARE_EQUAL(L"ABCDEFGH", getMacroText(11));

        Log::Comment(L"Control characters in a repeat");
        _stateMachine->ProcessString(L"\033P12;0;1!z!\a3\b;\t4\n1\v4\f2\r4\a3\b;\033\\");
        VERIFY_ARE_EQUAL(L"ABCABCABC", getMacroText(12));

        Log::Comment(L"Encoded control characters");
        _stateMachine->ProcessString(L"\033P13;0;1!z410742084309440A450B460C470D481B49\033\\");
        VERIFY_ARE_EQUAL(L"A\aB\bC\tD\nE\vF\fG\rH\033I", getMacroText(13));

        _pDispatch->_macroBuffer = nullptr;
    }

    TEST_METHOD(MacroInvokes)
    {
        _pDispatch->_macroBuffer = std::make_shared<MacroBuffer>();

        const auto setMacroText = [&](const auto id, const auto value) {
            _pDispatch->_macroBuffer->_macros.at(id) = value;
        };

        setMacroText(0, L"Macro 0");
        setMacroText(1, L"Macro 1");
        setMacroText(2, L"Macro 2");
        setMacroText(63, L"Macro 63");

        const auto getBufferOutput = [&]() {
            const auto& textBuffer = _testGetSet->GetBufferAndViewport().buffer;
            const auto cursorPos = textBuffer.GetCursor().GetPosition();
            return textBuffer.GetRowByOffset(cursorPos.y).GetText().substr(0, cursorPos.x);
        };

        Log::Comment(L"Simple macro invoke");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[2*z");
        VERIFY_ARE_EQUAL(L"Macro 2", getBufferOutput());

        Log::Comment(L"Default macro invoke");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[*z");
        VERIFY_ARE_EQUAL(L"Macro 0", getBufferOutput());

        Log::Comment(L"Maximum ID number");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[63*z");
        VERIFY_ARE_EQUAL(L"Macro 63", getBufferOutput());

        Log::Comment(L"Out of range ID number");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[64*z");
        VERIFY_ARE_EQUAL(L"", getBufferOutput());

        Log::Comment(L"Only one ID parameter allowed");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[2;0;1*z");
        VERIFY_ARE_EQUAL(L"Macro 2", getBufferOutput());

        Log::Comment(L"DECDMAC ignored when inside a macro");
        setMacroText(10, L"[\033P1;0;0!zReplace Macro 1\033\\]");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[10*z");
        _stateMachine->ProcessString(L"\033[1*z");
        VERIFY_ARE_EQUAL(L"[]Macro 1", getBufferOutput());

        Log::Comment(L"Maximum recursive depth is 16");
        setMacroText(0, L"<\033[1*z>");
        setMacroText(1, L"[\033[0*z]");
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\033[0*z");
        VERIFY_ARE_EQUAL(L"<[<[<[<[<[<[<[<[]>]>]>]>]>]>]>]>", getBufferOutput());

        _pDispatch->_macroBuffer = nullptr;
    }

    TEST_METHOD(WindowManipulationTypeTests)
    {
        // Our pixel size reports are based on a virtual cell size of 10x20 pixels
        // for compatibility with the VT240 and VT340 graphic terminals.
        const auto cellSize = til::size{ 10, 20 };

        _testGetSet->PrepData();
        const auto [textBuffer, viewport, _] = _testGetSet->GetBufferAndViewport();

        _pDispatch->WindowManipulation(DispatchTypes::WindowManipulationType::ReportTextSizeInCharacters, NULL, NULL);
        std::wstring expectedResponse = fmt::format(L"\033[8;{};{}t", viewport.height(), textBuffer.GetSize().Width());
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->WindowManipulation(DispatchTypes::WindowManipulationType::ReportTextSizeInPixels, NULL, NULL);
        expectedResponse = fmt::format(L"\033[4;{};{}t", viewport.height() * cellSize.height, textBuffer.GetSize().Width() * cellSize.width);
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());

        _pDispatch->WindowManipulation(DispatchTypes::WindowManipulationType::ReportCharacterCellSize, NULL, NULL);
        expectedResponse = fmt::format(L"\033[6;{};{}t", cellSize.height, cellSize.width);
        _testGetSet->ValidateInputEvent(expectedResponse.c_str());
    }

    TEST_METHOD(MenuCompletionsTests)
    {
        _testGetSet->PrepData();

        Log::Comment(L"Not enough parameters");
        _pDispatch->DoVsCodeAction(LR"(garbage)");

        Log::Comment(L"Not enough parameters");
        _pDispatch->DoVsCodeAction(LR"(Completions)");
        _pDispatch->DoVsCodeAction(LR"(Completions;)");
        _pDispatch->DoVsCodeAction(LR"(Completions;10;)");
        _pDispatch->DoVsCodeAction(LR"(Completions;10;20)");
        _pDispatch->DoVsCodeAction(LR"(Completions;10;20;)");
        Log::Comment(L"No trailing semicolon");
        _pDispatch->DoVsCodeAction(LR"(Completions;10;20;3)");

        Log::Comment(L"Normal, good case");
        _testGetSet->_expectedMenuJson = LR"({ "foo": 1, "bar": 2 })";
        _testGetSet->_expectedReplaceLength = 2;
        _pDispatch->DoVsCodeAction(LR"(Completions;1;2;3;{ "foo": 1, "bar": 2 })");

        Log::Comment(L"JSON has a semicolon in it");
        _testGetSet->_expectedMenuJson = LR"({ "foo": "what;ever", "bar": 2 })";
        _testGetSet->_expectedReplaceLength = 20;
        _pDispatch->DoVsCodeAction(LR"(Completions;10;20;30;{ "foo": "what;ever", "bar": 2 })");
    }

    TEST_METHOD(PageMovementTests)
    {
        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);
        auto& pages = _pDispatch->_pages;
        const auto startPos = pages.ActivePage().Cursor().GetPosition();
        const auto homePos = til::point{ 0, pages.ActivePage().Top() };

        // Testing PPA (page position absolute)
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"Initial page is 1");
        _pDispatch->PagePositionAbsolute(3);
        VERIFY_ARE_EQUAL(3, pages.ActivePage().Number(), L"PPA 3 moves to page 3");
        _pDispatch->PagePositionAbsolute(VTParameter{});
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"PPA with omitted page moves to 1");
        _pDispatch->PagePositionAbsolute(9999);
        VERIFY_ARE_EQUAL(6, pages.ActivePage().Number(), L"PPA is clamped at page 6");
        VERIFY_ARE_EQUAL(startPos, pages.ActivePage().Cursor().GetPosition(), L"Cursor position never changes");

        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);
        _pDispatch->PagePositionAbsolute(1); // Reset to page 1

        // Testing PPR (page position relative)
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"Initial page is 1");
        _pDispatch->PagePositionRelative(2);
        VERIFY_ARE_EQUAL(3, pages.ActivePage().Number(), L"PPR 2 moves forward 2 pages");
        _pDispatch->PagePositionRelative(VTParameter{});
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number(), L"PPR with omitted count moves forward 1");
        _pDispatch->PagePositionRelative(9999);
        VERIFY_ARE_EQUAL(6, pages.ActivePage().Number(), L"PPR is clamped at page 6");
        VERIFY_ARE_EQUAL(startPos, pages.ActivePage().Cursor().GetPosition(), L"Cursor position never changes");

        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        // Testing PPB (page position back)
        VERIFY_ARE_EQUAL(6, pages.ActivePage().Number(), L"Initial page is 6");
        _pDispatch->PagePositionBack(2);
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number(), L"PPB 2 moves back 2 pages");
        _pDispatch->PagePositionBack(VTParameter{});
        VERIFY_ARE_EQUAL(3, pages.ActivePage().Number(), L"PPB with omitted count moves back 1");
        _pDispatch->PagePositionBack(9999);
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"PPB is clamped at page 1");
        VERIFY_ARE_EQUAL(startPos, pages.ActivePage().Cursor().GetPosition(), L"Cursor position never changes");

        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        // Testing NP (next page)
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"Initial page is 1");
        _pDispatch->NextPage(2);
        VERIFY_ARE_EQUAL(3, pages.ActivePage().Number(), L"NP 2 moves forward 2 pages");
        _pDispatch->NextPage(VTParameter{});
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number(), L"NP with omitted count moves forward 1");
        _pDispatch->NextPage(9999);
        VERIFY_ARE_EQUAL(6, pages.ActivePage().Number(), L"NP is clamped at page 6");
        VERIFY_ARE_EQUAL(homePos, pages.ActivePage().Cursor().GetPosition(), L"Cursor position is reset to home");

        _testGetSet->PrepData(CursorX::XCENTER, CursorY::YCENTER);

        // Testing PP (preceding page)
        VERIFY_ARE_EQUAL(6, pages.ActivePage().Number(), L"Initial page is 6");
        _pDispatch->PrecedingPage(2);
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number(), L"PP 2 moves back 2 pages");
        _pDispatch->PrecedingPage(VTParameter{});
        VERIFY_ARE_EQUAL(3, pages.ActivePage().Number(), L"PP with omitted count moves back 1");
        _pDispatch->PrecedingPage(9999);
        VERIFY_ARE_EQUAL(1, pages.ActivePage().Number(), L"PP is clamped at page 1");
        VERIFY_ARE_EQUAL(homePos, pages.ActivePage().Cursor().GetPosition(), L"Cursor position is reset to home");

        // Testing DECPCCM (page cursor coupling mode)
        _pDispatch->SetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        _pDispatch->PagePositionAbsolute(2);
        VERIFY_ARE_EQUAL(2, pages.ActivePage().Number());
        VERIFY_ARE_EQUAL(2, pages.VisiblePage().Number(), L"Visible page should follow active if DECPCCM set");
        _pDispatch->ResetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        _pDispatch->PagePositionAbsolute(4);
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number());
        VERIFY_ARE_EQUAL(2, pages.VisiblePage().Number(), L"Visible page should not change if DECPCCM reset");
        _pDispatch->SetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        VERIFY_ARE_EQUAL(4, pages.ActivePage().Number());
        VERIFY_ARE_EQUAL(4, pages.VisiblePage().Number(), L"Active page should become visible when DECPCCM set");

        // Reset to page 1
        _pDispatch->PagePositionAbsolute(1);
    }

    TEST_METHOD(SendC1ControlTest)
    {
        const auto S7C1T = L"\033 F";
        const auto S8C1T = L"\033 G";

        _testGetSet->PrepData();
        _testGetSet->_expectedCodePage = CP_UTF8;

        Log::Comment(L"Generating reports with C1 control sequences");
        _stateMachine->ProcessString(S8C1T);

        _pDispatch->SecondaryDeviceAttributes();
        _testGetSet->ValidateInputEvent(L"\x9b>0;10;1c");

        _pDispatch->TertiaryDeviceAttributes();
        _testGetSet->ValidateInputEvent(L"\x90!|00000000\x9c");

        _pDispatch->RequestColorTableEntry(0);
        _testGetSet->ValidateInputEvent(L"\x9d\x34;0;rgb:0c0c/0c0c/0c0c\x9c");

        Log::Comment(L"Generating reports with 7-bit escape sequence");
        _stateMachine->ProcessString(S7C1T);

        _pDispatch->SecondaryDeviceAttributes();
        _testGetSet->ValidateInputEvent(L"\x1b[>0;10;1c");

        _pDispatch->TertiaryDeviceAttributes();
        _testGetSet->ValidateInputEvent(L"\x1bP!|00000000\x1b\\");

        _pDispatch->RequestColorTableEntry(0);
        _testGetSet->ValidateInputEvent(L"\x1b]4;0;rgb:0c0c/0c0c/0c0c\x1b\\");
    }

    // Scans the whole buffer for the first row covered by a shared placement.
    // Sixel images are written at the cursor position, so the exact row depends
    // on cursor/viewport state; scanning keeps these tests position-independent.
    static const ImageSlice* FindFirstImageSlice(const TextBuffer& buffer, til::CoordType& outRow)
    {
        const auto height = buffer.GetSize().Height();
        for (til::CoordType y = 0; y < height; y++)
        {
            if (const auto slice = DirectImageSlice(buffer, y))
            {
                outRow = y;
                return slice;
            }
        }
        outRow = -1;
        return nullptr;
    }

    static bool SliceContainsColor(const ImageSlice* slice, BYTE r, BYTE g, BYTE b)
    {
        if (!slice)
        {
            return false;
        }
        // "Anywhere in this slice" spans every plane: content behind the text is
        // no less present than content above it.
        for (size_t plane = 0; plane < ImageSlice::RenderPositionCount; ++plane)
        {
            for (const auto& px : slice->Pixels(static_cast<ImageSlice::RenderPosition>(plane)))
            {
                if (px.rgbRed == r && px.rgbGreen == g && px.rgbBlue == b)
                {
                    return true;
                }
            }
        }
        return false;
    }

    static bool BufferContainsColor(const TextBuffer& buffer, BYTE r, BYTE g, BYTE b)
    {
        const auto height = buffer.GetSize().Height();
        for (til::CoordType y = 0; y < height; y++)
        {
            if (SliceContainsColor(DirectImageSlice(buffer, y), r, g, b))
            {
                return true;
            }
        }
        return false;
    }

    static int CountImageRows(const TextBuffer& buffer)
    {
        auto count = 0;
        const auto height = buffer.GetSize().Height();
        for (til::CoordType y = 0; y < height; y++)
        {
            if (!buffer.GetImages().IntersectingRows(y, y + 1).empty())
            {
                count++;
            }
        }
        return count;
    }

    static void VerifyNoDirectImageLayers(const TextBuffer& buffer, const til::CoordType row)
    {
        for (const auto placement : buffer.GetImages().IntersectingRows(row, row + 1))
        {
            VERIFY_IS_FALSE(placement->Surface().Pixels().empty(), L"all image pixels must be owned by shared surfaces");
        }
    }

    static void VerifyNoDirectImageLayers(const TextBuffer& buffer)
    {
        for (til::CoordType row = 0; row < buffer.GetSize().Height(); ++row)
        {
            VerifyNoDirectImageLayers(buffer, row);
        }
    }

    // Adapter tests inspect the collection through a test-only rectangular
    // compositor that never becomes part of TextBuffer.
    static const ImageSlice* DirectImageSlice(const TextBuffer& buffer, const til::CoordType row)
    {
        VerifyNoDirectImageLayers(buffer, row);

        const auto placements = buffer.GetImages().IntersectingRows(row, row + 1);
        if (placements.empty())
        {
            return nullptr;
        }

        static thread_local std::vector<std::unique_ptr<ImageSlice>> slices;
        if (slices.size() == 64)
        {
            slices.erase(slices.begin());
        }
        auto left = buffer.GetSize().Width();
        auto right = til::CoordType{ 0 };
        for (const auto placement : placements)
        {
            left = std::min(left, placement->CellBounds().left);
            right = std::max(right, placement->CellBounds().right);
        }
        auto slice = std::make_unique<ImageSlice>(placements.front()->Geometry().cellSize, left, right - left);
        const auto width = buffer.GetSize().Width();
        for (const auto& placement : placements)
        {
            const auto fragment = placement.Crop(placement->CellBounds());
            VERIFY_IS_TRUE(fragment && slice->Rasterize(*fragment, row, 0, width));
        }

        const auto result = slice.get();
        slices.emplace_back(std::move(slice));
        return result;
    }

    // Returns the pixel at (px, py) within an image slice's own pixel buffer (px is
    // relative to the slice's left edge). Used for exact positional color checks
    // rather than the "is this color anywhere in the slice" SliceContainsColor scan.
    static RGBQUAD SlicePixelAt(const ImageSlice* slice, til::CoordType px, til::CoordType py)
    {
        // A placement with no explicit z sits above the text, so that is the
        // plane an unqualified positional check means.
        const auto pixels = slice->Pixels(ImageSlice::RenderPosition::AboveText);
        const auto idx = static_cast<size_t>(py) * slice->PixelWidth() + px;
        return idx < pixels.size() ? pixels[idx] : RGBQUAD{};
    }

    static RGBQUAD SlicePixelAt(const ImageSlice* slice, const ImageSlice::RenderPosition position, til::CoordType px, til::CoordType py)
    {
        const auto pixels = slice->Pixels(position);
        const auto idx = static_cast<size_t>(py) * slice->PixelWidth() + px;
        return idx < pixels.size() ? pixels[idx] : RGBQUAD{};
    }

    // Counts device-pixel columns whose pixel in the given row exactly matches a color.
    // A sixel column is one device pixel wide, so with a transparent background this
    // yields the precise drawn width -- unlike the slice's cell-rounded PixelWidth(),
    // which an opaque (row-filling) background inflates to the full row.
    static int CountColorColumnsInRow(const ImageSlice* slice, til::CoordType py, BYTE r, BYTE g, BYTE b)
    {
        auto count = 0;
        const auto width = slice->PixelWidth();
        for (til::CoordType px = 0; px < width; px++)
        {
            const auto p = SlicePixelAt(slice, px, py);
            if (p.rgbRed == r && p.rgbGreen == g && p.rgbBlue == b)
            {
                count++;
            }
        }
        return count;
    }

    // True if the slice pixel at (px, py) is exactly (r, g, b). Lets a test assert WHICH
    // grid tile landed in WHICH cell, not just that a color appears somewhere in the row.
    static bool SlicePixelIs(const ImageSlice* slice, til::CoordType px, til::CoordType py, BYTE r, BYTE g, BYTE b)
    {
        if (!slice)
        {
            return false;
        }
        const auto p = SlicePixelAt(slice, px, py);
        return p.rgbRed == r && p.rgbGreen == g && p.rgbBlue == b;
    }

    // ---- Kitty Unicode placeholders (U=1 virtual placement) -------------------
    // A single U+10EEEE placeholder cell (one UTF-16 surrogate pair).
    static const std::wstring& Placeholder()
    {
        static const std::wstring p = L"\xDBFB\xDEEE";
        return p;
    }

    // Baseline smoke test: the simplest valid sixel (one color, one full column) must produce a
    // rendered image slice whose pixels contain the declared color. The other tests assume this
    // fundamental path works, so this is the canary if the Sixel pipeline breaks entirely.
    TEST_METHOD(SixelBasicRedImageTest)
    {
        _testGetSet->PrepData();

        // DCS q ... ST: define color 0 as RGB(100%,0,0) = red, then '~' (0x7E),
        // which sets all six pixels of a single sixel column.
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~\x1b\\");

        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);

        VERIFY_IS_NOT_NULL(slice, L"A sixel image should produce an image slice in the buffer.");
        VERIFY_IS_TRUE(slice->PixelWidth() > 0, L"The image slice should have a non-zero pixel width.");

        auto foundRed = false;
        for (const auto& px : slice->Pixels())
        {
            if (px.rgbRed == 255 && px.rgbGreen == 0 && px.rgbBlue == 0)
            {
                foundRed = true;
                break;
            }
        }
        VERIFY_IS_TRUE(foundRed, L"The image should contain the red pixel defined by the sixel data.");
    }

    // The default (P2=0) opaque background is painted across the full available row width, so even
    // a one-column sixel yields a slice spanning the whole buffer. Pins that width contract; the
    // transparent-background counterpart below asserts the opposite, so a background-handling
    // regression flips exactly one of the pair.
    TEST_METHOD(SixelOpaqueBackgroundFillsRow)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~\x1b\\");

        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);

        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(0, slice->ColumnOffset());
        VERIFY_ARE_EQUAL(buffer.GetSize().Width() * slice->CellSize().width, slice->PixelWidth());
    }

    // '!N' run-length compression must be exactly equivalent to N explicit sixels; this guards the
    // repeat decoder against off-by-one or leftover-count bugs. A transparent background (P2=1) is
    // used so the drawn width reflects the run-length expansion itself -- with an opaque background
    // both forms fill the whole row, so the count of drawn columns (not PixelWidth()) is asserted.
    TEST_METHOD(SixelRepeatMatchesExplicit)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0!12~\x1b\\");
        til::CoordType repeatRow = -1;
        const auto repeatSlice = FindFirstImageSlice(*_testGetSet->_textBuffer, repeatRow);
        VERIFY_IS_NOT_NULL(repeatSlice);
        const auto repeatColumns = CountColorColumnsInRow(repeatSlice, 0, 255, 0, 0);

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~~~~~~~~~~~~\x1b\\");
        til::CoordType explicitRow = -1;
        const auto explicitSlice = FindFirstImageSlice(*_testGetSet->_textBuffer, explicitRow);
        VERIFY_IS_NOT_NULL(explicitSlice);
        const auto explicitColumns = CountColorColumnsInRow(explicitSlice, 0, 255, 0, 0);

        VERIFY_ARE_EQUAL(12, explicitColumns, L"Twelve explicit sixels must draw twelve columns.");
        VERIFY_ARE_EQUAL(explicitColumns, repeatColumns, L"!12~ must draw the same twelve columns as twelve explicit sixels.");
    }

    // Exercises the HLS -> RGB conversion (sixel color format 1), a separate decode path from the
    // RGB format (2) used by the other tests. In DEC's HLS convention (hue 0 deg = blue, 120 deg =
    // red) HLS 120;50;100 is pure red, so it must resolve to the same pixel as an RGB red --
    // isolating the HLS math. (Color introducer: VT330/VT340 Programmer Reference, Ch.14 Sixel
    // Graphics -- https://vt100.net/docs/vt3xx-gp/chapter14.html)
    TEST_METHOD(SixelHlsColorMatchesRgb)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;1;120;50;100~\x1b\\");

        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);

        VERIFY_IS_NOT_NULL(slice);
        auto foundRed = false;
        for (const auto& px : slice->Pixels())
        {
            if (px.rgbRed == 255 && px.rgbGreen == 0 && px.rgbBlue == 0)
            {
                foundRed = true;
                break;
            }
        }
        VERIFY_IS_TRUE(foundRed, L"HLS 120;50;100 should decode to red.");
    }

    // Regression (#18855): erasing the display must clear image content.
    TEST_METHOD(SixelEraseDisplayClearsImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"Image should be present before erase.");

        _stateMachine->ProcessString(L"\x1b[2J");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"Erase in Display should clear image content.");
    }

    // Regression (#17951): a sixel present during reflow must not crash.
    TEST_METHOD(SixelReflowDoesNotCrash)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~~~~~~\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));

        auto newBuffer = std::make_unique<TextBuffer>(til::size{ 50, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(*_testGetSet->_textBuffer, *newBuffer);

        // Reaching here without crashing or asserting is the regression guard.
        VERIFY_ARE_EQUAL(50, newBuffer->GetSize().Width());
    }

    // A tall sixel spans multiple buffer rows (cf. alignment fix #17724). Uses a
    // transparent background so the height reflects the drawn content rather than
    // the (vertically-filling) opaque background.
    TEST_METHOD(SixelTallImageSpansMultipleRows)
    {
        _testGetSet->PrepData();

        // Six transparent sixel bands (6px each = 36px) clearly exceed one 20px
        // cell row, so the image spans multiple rows.
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~-~-~-~-~-~\x1b\\");

        VERIFY_IS_TRUE(CountImageRows(*_testGetSet->_textBuffer) >= 2, L"A 36px-tall image should span multiple rows.");
    }

    // Transparent background (P2=1) does not fill the row, unlike the opaque default.
    TEST_METHOD(SixelTransparentBackgroundDoesNotFillRow)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~\x1b\\");
        til::CoordType opaqueRow = -1;
        const auto opaqueSlice = FindFirstImageSlice(*_testGetSet->_textBuffer, opaqueRow);
        VERIFY_IS_NOT_NULL(opaqueSlice);
        const auto opaqueWidth = opaqueSlice->PixelWidth();

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");
        til::CoordType transparentRow = -1;
        const auto transparentSlice = FindFirstImageSlice(*_testGetSet->_textBuffer, transparentRow);
        VERIFY_IS_NOT_NULL(transparentSlice);

        VERIFY_IS_TRUE(transparentSlice->PixelWidth() < opaqueWidth, L"Transparent background should not fill the whole row.");
    }

    // Robustness: a degenerate (empty) sixel sequence must be handled gracefully.
    // The default opaque background still allocates a slice, but with no color
    // defined it must not produce any drawn (colored) content.
    TEST_METHOD(SixelEmptySequenceNoCrash)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq\x1b\\");

        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"An empty sixel must not produce colored content.");
    }

    // Switching the color register mid-image (#0 draws, then #1 draws) must apply per column so
    // both colors appear -- guards that a '#Pc' select updates the active color mid-stream instead
    // of latching the first register.
    TEST_METHOD(SixelMultipleColorsRendered)
    {
        _testGetSet->PrepData();

        // Color 0 = red, color 1 = blue; draw one column with each.
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~#1;2;0;0;100~\x1b\\");

        const auto& buffer = *_testGetSet->_textBuffer;
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0), L"Red (color 0) should be rendered.");
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 0, 0, 255), L"Blue (color 1) should be rendered.");
    }

    // Robustness: an image far wider than the buffer must not crash and must
    // stay bounded by the row width.
    TEST_METHOD(SixelOversizedWidthClamped)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0!5000~\x1b\\");

        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);

        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->PixelWidth() > 0);
        VERIFY_IS_TRUE(slice->PixelWidth() <= buffer.GetSize().Width() * slice->CellSize().width, L"An oversized image should be bounded by the row width.");
    }

    // Sixel images anchor at the CURRENT cursor column, not column 0. After advancing the cursor
    // with text, a (transparent, non-row-filling) image must start its slice at that column --
    // guards cursor-relative horizontal placement.
    TEST_METHOD(SixelImageRendersAtCursorColumn)
    {
        _testGetSet->PrepData();

        // Advance the cursor five cells with text, then draw a transparent image
        // (so the slice starts at the drawn column rather than filling the row).
        _stateMachine->ProcessString(L"     ");
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");

        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, imageRow);

        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(5, slice->ColumnOffset(), L"The image should begin at the cursor column.");
    }

    // A taller image occupies more rows than a shorter one (monotonic, so it does
    // not depend on the exact band-to-row rounding).
    TEST_METHOD(SixelTallerImageOccupiesMoreRows)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");
        const auto shortRows = CountImageRows(*_testGetSet->_textBuffer);

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~-~-~-~-~-~\x1b\\");
        const auto tallRows = CountImageRows(*_testGetSet->_textBuffer);

        VERIFY_IS_TRUE(tallRows > shortRows, L"A taller image should occupy more rows than a shorter one.");
    }

    // Raster attributes (") are parsed; a zero x-aspect (the division-by-zero guard)
    // and an oversized raster size must not crash and must stay screen-bounded.
    // (Raster attributes " Pan;Pad;Ph;Pv: VT330/VT340 Programmer Reference, Ch.14 Sixel
    //  Graphics -- https://vt100.net/docs/vt3xx-gp/chapter14.html)
    TEST_METHOD(SixelRasterAttributesAreBounded)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq\"5;0;100;100#0;2;100;0;0~\x1b\\"); // xAspect=0 div-guard
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"A zero x-aspect raster must be ignored, not crash.");

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq\"1;1;99999;99999#0;2;100;0;0~\x1b\\"); // oversized raster
        til::CoordType row = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->PixelWidth() <= _testGetSet->_textBuffer->GetSize().Width() * slice->CellSize().width, L"Oversized raster width must stay bounded by the row.");
    }

    // '$' (graphics carriage return) returns to the band start so a second color
    // overlays the SAME band, unlike '-' which advances to a new band. Uses a
    // transparent background (P2=1) so only the drawn band occupies a row.
    TEST_METHOD(SixelDollarOverlaysSameBand)
    {
        _testGetSet->PrepData();
        // Red across three columns, then '$' back to start, then blue on the first column.
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~~~$#1;2;0;0;100~\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType overlayRow = -1;
        const auto slice = FindFirstImageSlice(buffer, overlayRow);
        VERIFY_IS_NOT_NULL(slice);
        // '$' returned to the band start, so column 0 must now be the BLUE overlay while the
        // columns the overlay didn't cover keep the original red. Asserting exact columns (not
        // just "blue exists somewhere") is what actually proves the graphics carriage return:
        // had '$' failed, the blue '~' would have drawn at column 3, leaving column 0 red.
        const auto col0 = SlicePixelAt(slice, 0, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), col0.rgbRed, L"Column 0 was overlaid, so it is no longer red.");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), col0.rgbBlue, L"Column 0 shows the blue overlaid at the band start via '$'.");
        const auto col2 = SlicePixelAt(slice, 2, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), col2.rgbRed, L"Column 2 keeps the original red the overlay did not cover.");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), col2.rgbBlue, L"Column 2 was not overlaid, so it has no blue.");
        VERIFY_ARE_EQUAL(1, CountImageRows(buffer), L"'$' overlays the same band; it must not advance to a new row.");
    }

    // P1=9 selects pixel aspect ratio 1:1, a separately optimized render path that none of the
    // other tests (all default 2:1) exercise. Beyond "it renders", assert the geometry actually
    // differs: 1:1 pixels are half as tall as the default 2:1, so the SAME six-band image must
    // occupy no more buffer rows at 1:1 than at 2:1 (fewer once it crosses a cell boundary).
    // Transparent background (P2=1) so row occupancy reflects the drawn content's height.
    TEST_METHOD(SixelAspectRatioOneRenders)
    {
        // Six green bands at the default 2:1 aspect (pixels twice as tall).
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;0;100;0~-~-~-~-~-~\x1b\\");
        const auto tallRows = CountImageRows(*_testGetSet->_textBuffer);

        // The same six bands at 1:1 (square pixels) -- half the device height.
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP9;1q#0;2;0;100;0~-~-~-~-~-~\x1b\\");
        til::CoordType squareRow = -1;
        const auto squareSlice = FindFirstImageSlice(*_testGetSet->_textBuffer, squareRow);
        VERIFY_IS_NOT_NULL(squareSlice);
        const auto squareRows = CountImageRows(*_testGetSet->_textBuffer);

        VERIFY_IS_TRUE(SliceContainsColor(squareSlice, 0, 255, 0), L"The 1:1 aspect render path should render the image.");
        VERIFY_IS_TRUE(squareRows <= tallRows, L"1:1 (square) pixels are half as tall, so must occupy no more rows than 2:1.");
    }

    // '!1' is the lower boundary of the run-length parser; it must draw exactly one column,
    // identical to a bare '~'. Guards an off-by-one where a count of 1 could draw zero or two
    // columns. Transparent background (P2=1) + an exact drawn-column count is required: an
    // opaque background would hide the miscount behind a full-row-width slice.
    TEST_METHOD(SixelRepeatCountOne)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");
        til::CoordType r1 = -1;
        const auto single = FindFirstImageSlice(*_testGetSet->_textBuffer, r1);
        VERIFY_IS_NOT_NULL(single);
        const auto singleColumns = CountColorColumnsInRow(single, 0, 255, 0, 0);

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0!1~\x1b\\");
        til::CoordType r2 = -1;
        const auto repeated = FindFirstImageSlice(*_testGetSet->_textBuffer, r2);
        VERIFY_IS_NOT_NULL(repeated);
        const auto repeatedColumns = CountColorColumnsInRow(repeated, 0, 255, 0, 0);

        VERIFY_ARE_EQUAL(1, singleColumns, L"A bare '~' draws exactly one column.");
        VERIFY_ARE_EQUAL(singleColumns, repeatedColumns, L"!1~ must draw the same single column as a bare '~'.");
    }

    // HLS and RGB can define the same color. WT also wraps the HLS hue modulo 360
    // (Utils::ColorFromHLS does `hue = h % 360`), so hue 480 resolves to 120. NOTE this is
    // WT's own leniency, not cross-emulator parity -- xterm instead rejects hue > 360. This
    // test pins WT's documented behavior; it is not a claim about the DEC spec or xterm.
    TEST_METHOD(SixelHlsEquivalentToRgb)
    {
        _testGetSet->PrepData();
        // col 0 = RGB red; col 1 = HLS red (hue 120); col 2 = HLS red, hue wrapped (480 % 360 = 120).
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~#1;1;120;50;100~#2;1;480;50;100~\x1b\\");
        til::CoordType row = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, row);
        VERIFY_IS_NOT_NULL(slice);
        const auto rgb = SlicePixelAt(slice, 0, 0);
        const auto hls = SlicePixelAt(slice, 1, 0);
        const auto wrapped = SlicePixelAt(slice, 2, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), rgb.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), rgb.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), rgb.rgbBlue);
        VERIFY_ARE_EQUAL(rgb.rgbRed, hls.rgbRed, L"HLS red must equal RGB red.");
        VERIFY_ARE_EQUAL(rgb.rgbGreen, hls.rgbGreen);
        VERIFY_ARE_EQUAL(rgb.rgbBlue, hls.rgbBlue);
        VERIFY_ARE_EQUAL(rgb.rgbRed, wrapped.rgbRed, L"A wrapped HLS hue (480) must equal hue 120.");
        VERIFY_ARE_EQUAL(rgb.rgbGreen, wrapped.rgbGreen);
        VERIFY_ARE_EQUAL(rgb.rgbBlue, wrapped.rgbBlue);
    }

    // Percent color channels (0..100) are converted to WT's internal 8-bit values; 50% -> 128
    // via ((50*255 + 50) / 100). This pins WT's own conversion/rounding -- the DEC spec defines
    // only the 0..100 percent input, not the resulting 8-bit value.
    TEST_METHOD(SixelRgb100MidpointRounding)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;50;50;50~\x1b\\");
        til::CoordType row = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, row);
        VERIFY_IS_NOT_NULL(slice);
        const auto p = SlicePixelAt(slice, 0, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(128), p.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(128), p.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(128), p.rgbBlue);
    }

    // Sixel has two '#' forms: '#Pc;...' DEFINES a register while a bare '#Pc' SELECTS a
    // previously defined one. This pins the bare-select form (define 0 and 1 up front, then switch
    // by bare id) so the parser doesn't conflate select with define or drop earlier definitions.
    TEST_METHOD(SixelBareColorRegisterSelect)
    {
        _testGetSet->PrepData();
        // Define 0=red and 1=blue up front, then bare-select each and draw a column.
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0#1;2;0;0;100#0~#1~\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0), L"Bare #0 must select the red register.");
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 0, 0, 255), L"Bare #1 must select the blue register.");
    }

    TEST_METHOD(SixelUsesSharedSurfaceWithProtocolIdentity)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");

        const auto& images = _testGetSet->_textBuffer->GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 1 }, images.size());
        VERIFY_ARE_EQUAL(ImagePlacement::Key::Protocol::Sixel, images.front().Identity().protocol);
        VERIFY_ARE_EQUAL(uint32_t{ 0 }, images.front().Identity().imageId);
        VERIFY_IS_NOT_NULL(images.front().SurfacePointer().get());
        VERIFY_IS_TRUE(SliceContainsColor(DirectImageSlice(*_testGetSet->_textBuffer, images.front().CellBounds().top), 255, 0, 0));
    }

    TEST_METHOD(SixelRepeatedFramesCompactSharedTiles)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b[?80h");
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~~~\x1b\\");

        for (auto frame = 0; frame < 64; ++frame)
        {
            const auto color = frame % 2 == 0 ? L"#0;2;0;0;100" : L"#0;2;0;100;0";
            _stateMachine->ProcessString(std::wstring{ L"\x1bP0;1q" } + color + L"~??\x1b\\");
            VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().Size(), L"one row tile must replace prior Sixel frames in place");
        }

        const auto placements = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 1 }, placements.size());
        std::vector<const Image*> surfaces;
        size_t pixelCount = 0;
        for (const auto& placement : placements)
        {
            surfaces.emplace_back(placement.SurfacePointer().get());
            pixelCount += placement.Surface().Pixels().size();
        }
        std::ranges::sort(surfaces);
        const auto uniqueEnd = std::ranges::unique(surfaces).begin();
        VERIFY_ARE_EQUAL(ptrdiff_t{ 1 }, std::distance(surfaces.begin(), uniqueEnd));
        VERIFY_IS_TRUE(pixelCount <= static_cast<size_t>(buffer.GetSize().Width()) * 10 * 20,
                       L"repeated frames must retain only one row-sized backing tile");

        const auto slice = DirectImageSlice(buffer, placements.front().CellBounds().top);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 255, 0), L"the latest opaque pixel must replace the prior frame");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 2, 0, 255, 0, 0), L"transparent pixels must preserve visible prior Sixel content");
    }

    TEST_METHOD(SixelIncrementalFlushReusesTileRevision)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;

        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~-");
        VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().Size());
        const auto firstKey = buffer.GetImages().All().front().Identity();
        const auto surface = buffer.GetImages().All().front().SurfacePointer();
        const auto firstRevision = surface->Revision();
        const auto firstSize = surface->PixelSize();
        VERIFY_IS_TRUE(std::ranges::any_of(surface->Pixels(), [](const RGBQUAD pixel) { return pixel.rgbRed == 255; }));

        _stateMachine->ProcessString(L"#1;2;0;0;100~\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 2 }, buffer.GetImages().Size());
        const auto placements = buffer.GetImages().All();
        const auto placement = std::ranges::find(placements, firstKey, &ImagePlacement::Identity);
        VERIFY_IS_TRUE(placement != placements.end());
        VERIFY_ARE_EQUAL(surface.get(), placement->SurfacePointer().get());
        VERIFY_ARE_NOT_EQUAL(firstRevision, surface->Revision(), L"one streamed flush must commit a new complete-surface revision");
        VERIFY_ARE_EQUAL(firstSize, surface->PixelSize(), L"fixed row tiles refresh without growing one GPU surface");
        VERIFY_IS_TRUE(std::ranges::any_of(surface->Pixels(), [](const RGBQUAD pixel) { return pixel.rgbRed == 255; }),
                       L"refreshing the tile must preserve the first flushed band");
        VERIFY_IS_TRUE(std::ranges::any_of(surface->Pixels(), [](const RGBQUAD pixel) { return pixel.rgbBlue == 255; }),
                       L"the intersecting portion of the second band must appear in the same surface");
        VERIFY_IS_TRUE(std::ranges::all_of(placements, [](const auto& candidate) {
            return candidate.Surface().Pixels().size() <=
                   static_cast<size_t>(Image::MaximumDimension) * Image::MaximumDimension;
        }));
    }

    TEST_METHOD(SixelPannedFlushRetainsScrollback)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;

        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~-");
        VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().Size());
        const auto firstTop = buffer.GetImages().All().front().CellBounds().top;

        ++_testGetSet->_viewport.top;
        ++_testGetSet->_viewport.bottom;
        _stateMachine->ProcessString(L"#1;2;0;0;100~\x1b\\");

        const auto placements = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 2 }, placements.size());
        const auto firstTile = std::ranges::find_if(placements, [&](const auto& placement) {
            return placement.CellBounds().top == firstTop;
        });
        VERIFY_IS_TRUE(firstTile != placements.end(), L"viewport panning must not discard the flushed band in scrollback");
        VERIFY_IS_TRUE(std::ranges::any_of(firstTile->Surface().Pixels(), [](const RGBQUAD pixel) { return pixel.rgbRed == 255; }));
        VERIFY_IS_TRUE(std::ranges::any_of(firstTile->Surface().Pixels(), [](const RGBQUAD pixel) { return pixel.rgbBlue == 255; }));
    }

    TEST_METHOD(SixelDisplayModeClipsPartialBandAtPageBottom)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        const auto pageBottom = _testGetSet->_viewport.bottom;
        _stateMachine->ProcessString(L"\x1b[?80h");

        std::wstring sequence{ L"\x1bPq#0;2;100;0;0~" };
        for (auto band = 1; band < 97; ++band)
        {
            sequence.append(L"-~");
        }
        sequence.append(L"\x1b\\");
        _stateMachine->ProcessString(sequence);

        VERIFY_IS_FALSE(buffer.GetImages().Empty());
        VERIFY_IS_TRUE(std::ranges::all_of(buffer.GetImages().All(), [&](const auto& placement) {
            return placement.CellBounds().bottom <= pageBottom;
        }));
        VERIFY_IS_TRUE(std::ranges::any_of(buffer.GetImages().All(), [&](const auto& placement) {
                           return placement.CellBounds().bottom == pageBottom;
                       }),
                       L"DECSDM must clip a partial final band to the page");

        ++_testGetSet->_viewport.top;
        ++_testGetSet->_viewport.bottom;
        VERIFY_IS_TRUE(buffer.GetImages().IntersectingRows(pageBottom, pageBottom + 1).empty(),
                       L"clipped display-mode overflow must not appear after viewport panning");
    }

    TEST_METHOD(SixelScrollingStreamBeyondMaximumSurfaceHeightUsesTiles)
    {
        _testGetSet->PrepData();
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 4, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, 4, 10 };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 0, 0 });
        _stateMachine->ProcessString(L"\x1b[?80l");

        auto& cursor = buffer.GetCursor();
        cursor.SetIsVisible(true);
        auto handler = _pDispatch->DefineSixelImage(0, DispatchTypes::SixelBackground::Transparent, {});
        VERIFY_IS_TRUE(static_cast<bool>(handler));

        const auto send = [&](const std::wstring_view text) {
            for (const auto ch : text)
            {
                VERIFY_IS_TRUE(handler(ch), L"the scrolling stream must not abort");
            }
        };
        send(L"#0;2;100;0;0");
        constexpr auto bandCount = 700;
        static_assert(bandCount * 12 > Image::MaximumDimension);
        for (auto line = 0; line < bandCount; ++line)
        {
            send(L"~-");
        }
        send(L"#1;2;0;0;100~");
        _pDispatch->_sixelParser->_maybeFlushImageBuffer(false, true);

        VERIFY_IS_FALSE(cursor.IsVisible(), L"the in-flight stream must still own cursor visibility");
        VERIFY_IS_NOT_NULL(_pDispatch->_sixelParser.get());
        VERIFY_IS_TRUE(_pDispatch->_sixelParser->_imageBuffer.size() <=
                           static_cast<size_t>(Image::MaximumDimension) * _pDispatch->_sixelParser->_imageMaxWidth,
                       L"a forced intermediate flush must keep parser staging bounded");
        VERIFY_IS_FALSE(buffer.GetImages().Empty());
        std::vector<const Image*> surfaces;
        for (const auto& placement : buffer.GetImages().All())
        {
            const auto size = placement.Surface().PixelSize();
            VERIFY_IS_TRUE(size.width <= Image::MaximumDimension);
            VERIFY_IS_TRUE(size.height <= Image::MaximumDimension);
            surfaces.emplace_back(placement.SurfacePointer().get());
        }
        std::ranges::sort(surfaces);
        const auto uniqueSurfaceCount = std::distance(surfaces.begin(), std::ranges::unique(surfaces).begin());
        VERIFY_IS_TRUE(uniqueSurfaceCount <= buffer.GetSize().Height(), L"surface count must be bounded by retained buffer rows");
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0), L"retained scrolled bands must remain visible");
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 0, 0, 255), L"the final band beyond 8192px must be decoded");

        VERIFY_IS_TRUE(handler(L'\x1b'));
        VERIFY_IS_TRUE(cursor.IsVisible(), L"a completed long Sixel sequence must restore cursor visibility");
    }

    // Lowercase d=i on a VIRTUAL (U=1) image deletes the virtual placement -- a later placeholder is
    // inert -- but keeps the image DATA so a=p still displays it. (Virtual placements are deleted by
    // i/I/n/N/r/R regardless of case; only the data free is case-gated.)
    TEST_METHOD(KittyGraphicsDeleteLowercaseVirtualDropsPlacementKeepsData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder overlays the virtual image");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // lowercase: drop virtual placement, keep data
        _stateMachine->ProcessString(Placeholder()); // a new placeholder must be inert now
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"the virtual placement is gone; a re-printed placeholder is inert");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\"); // image DATA survived
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
    }

    // Lowercase single-placement delete (d=i,i=1,p=1) of a VIRTUAL placement drops the per-image
    // virtual grid (a re-printed placeholder is inert) and keeps the image DATA. A virtual placement
    // draws no cells of its own, so d=i,p exercises _deletePlacement's virtual-grid teardown
    // rather than a per-placement cell erase -- without it the grid (and pixels) would survive and
    // the lowercase p= delete would be a no-op.
    TEST_METHOD(KittyGraphicsDeleteLowercaseVirtualPlacementByIdKeepsData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red, placement id 1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m"); // underline = placement id 1
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder overlays the virtual image");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\"); // lowercase: drop just this virtual placement, keep data
        _stateMachine->ProcessString(Placeholder()); // a new placeholder must be inert now
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"the virtual placement is gone; a re-printed placeholder is inert");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\"); // image DATA survived
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
    }

    // Uppercase single-placement delete (d=I,i=1,p=1) of a VIRTUAL placement drops the grid AND
    // frees the image data (the image has no placements left) -- the case-gated other half of the
    // lowercase test above, proving _deletePlacement's freeData path reaches virtual images.
    TEST_METHOD(KittyGraphicsDeleteUppercaseVirtualPlacementByIdFreesData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red, placement id 1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m"); // underline = placement id 1
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder overlays the virtual image");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1,p=1;\x1b\\"); // uppercase: drop placement AND free data
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\"); // image DATA freed
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\");
    }

    // Deleting a VIRTUAL placement of an image that ALSO has a NORMAL placement erases only the
    // virtual placement's retained layer, leaving the sibling normal placement intact.
    TEST_METHOD(KittyGraphicsDeleteVirtualPlacementKeepsSiblingNormalPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;

        // A NORMAL placement (1,1) drawn at a known cell (C=1 keeps the cursor put).
        _pDispatch->CursorPosition(3, 3);
        const auto normalPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red, non-virtual
        const auto* normalSlice = DirectImageSlice(buf, normalPos.y);
        VERIFY_IS_NOT_NULL(normalSlice);
        VERIFY_ARE_EQUAL(1u, normalSlice->ColumnOwner(normalPos.x), L"the normal placement (1,1) owns its cell");

        // A VIRTUAL placement (1,2) of the SAME image, shown by a placeholder on a different row.
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=2,c=1,r=1;\x1b\\"); // register the virtual grid + placement (1,2)
        _pDispatch->CursorPosition(12, 12);
        const auto phPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:2m"); // underline = placement id 2
        _stateMachine->ProcessString(L"\xDBFB\xDEEE"); // one U+10EEEE placeholder
        const auto* phSlice = DirectImageSlice(buf, phPos.y);
        VERIFY_IS_NOT_NULL(phSlice);
        VERIFY_ARE_EQUAL(1u, phSlice->ColumnOwner(phPos.x), L"the virtual placement's placeholder owns its cell");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=2;\x1b\\"); // lowercase: delete just the virtual placement

        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 2u }), L"the virtual placement (1,2) is gone");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 1u }), L"the normal placement (1,1) survives");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1u), L"lowercase kept the image data");
        // The invariant we guarantee: the surviving normal placement (1,1) keeps its pixels.
        const auto* normalAfter = DirectImageSlice(buf, normalPos.y);
        VERIFY_IS_NOT_NULL(normalAfter);
        VERIFY_ARE_EQUAL(1u, normalAfter->ColumnOwner(normalPos.x), L"the surviving normal placement (1,1) keeps its pixels");
        const auto* phAfter = DirectImageSlice(buf, phPos.y);
        VERIFY_IS_TRUE(phAfter == nullptr || phAfter->ColumnOwner(phPos.x) != 1u, L"only the deleted virtual placement's layer is erased");
    }

    // Deleting the ONLY (virtual) placement of an image still erases its placeholder pixels even
    // after the buffer scrolls -- the erase is owner-tag-based (scroll-safe), not anchor-based.
    TEST_METHOD(KittyGraphicsDeleteVirtualPlacementErasesAfterScroll)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red, placement id 1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m"); // underline = placement id 1
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder overlays the virtual image");

        _stateMachine->ProcessString(L"\r\n\r\n"); // scroll the placeholder up a couple rows
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\"); // lowercase single-placement delete
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the scroll-safe erase clears the placeholder pixels wherever they scrolled");
    }

    TEST_METHOD(KittyAnonymousVirtualEvictionDropsPlaceholderGrid)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }));
        _kitty()._anonymousPlacements.resize(KittyParser::MaxPlacements);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._virtualIds.count({ 1u, 0u }), L"physical insertion evicts the anonymous virtual grid with its placement");

        _kitty()._clearImages();
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _kitty()._anonymousPlacements.resize(KittyParser::MaxPlacements);
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._virtualIds.count({ 1u, 0u }), L"virtual insertion evicts the anonymous virtual grid with its placement");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 2u, 0u }));
    }

    TEST_METHOD(KittyAnonymousPhysicalPlacementKeepsVirtualPrototype)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._anonymousPlacements.size());
        VERIFY_IS_TRUE(_kitty()._anonymousPlacements.front().isVirtual);
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }));

        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,C=1;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._anonymousPlacements.size());
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), static_cast<size_t>(std::count_if(_kitty()._anonymousPlacements.begin(), _kitty()._anonymousPlacements.end(), [](const auto& placement) {
                             return placement.isVirtual;
                         })));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }), L"an anonymous physical put must not replace the image's anonymous virtual prototype");
    }

    // a=T,U=1 stores the image but must NOT draw it at the cursor (virtual placement).
    TEST_METHOD(KittyVirtualPlacementStoresWithoutDrawing)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"U=1 must store only, not draw at the cursor");
    }

    // a=p,U=1 against a stored image is also virtual: still no cursor-anchored draw.
    TEST_METHOD(KittyVirtualPutStoresWithoutDrawing)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1;\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"a=p,U=1 must not draw at the cursor");
    }

    // A placeholder cell whose fg = image id renders that image's pixel.
    TEST_METHOD(KittyPlaceholderRendersImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // red, virtual
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg id 1
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder cell must overlay the image pixel");
        VERIFY_IS_TRUE(CountImageRows(*_testGetSet->_textBuffer) >= 1);
    }

    // The fg id selects WHICH image: id 2 (green), so red (id 1) must not appear.
    TEST_METHOD(KittyPlaceholderForegroundSelectsImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // id1 red
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=2,f=24,s=1,v=1;AP8A\x1b\\"); // id2 green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;2m"); // fg id 2
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"id 2 selects the green image");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"id 1 must not be drawn");
    }

    // The image id may also be carried by a 256-color foreground (38;5;N), not just a
    // 24-bit RGB color. A virtual image stored as id N then renders via a placeholder
    // whose foreground is the 256-color index N.
    TEST_METHOD(KittyPlaceholder256ColorForegroundSelectsImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=200,f=24,s=1,v=1;AP8A\x1b\\"); // id 200 green
        _stateMachine->ProcessString(L"\x1b[38;5;200m"); // 256-color fg index 200 = image id 200
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"256-color fg index selects image id 200");
    }

    // A run of placeholders forms a grid; a 2px-wide red|green image with a host cell size of
    // 1px spans a 2x1 grid, so the left cell is red ONLY and the right cell is green ONLY.
    // Positional pixel checks (not a whole-row color scan) prove the two tiles are distinct.
    TEST_METHOD(KittyPlaceholderBlockFormsGrid)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1;/wAAAP8A\x1b\\"); // 2px: red,green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + Placeholder());
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0), L"grid col 0 (left cell) = red only");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 0, 255, 0), L"grid col 1 (right cell) = green only");
    }

    // Equivalence: the placeholder render must produce the SAME pixels as a direct
    // a=T,c,r placement of the same image, proving the two independent code paths agree
    // (this is the basis for the side-by-side screenshot's 0-pixel diff).
    TEST_METHOD(KittyPlaceholderMatchesDirectRender)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 4, 4 };
        auto& buf = *_testGetSet->_textBuffer;
        const auto cell = _testGetSet->_cellSize;
        const std::wstring payload = L"/wAAAP8AAAD/////"; // 2x2: TL red, TR green, BL blue, BR white
        const til::CoordType directRow = buf.GetCursor().GetPosition().y;
        const til::CoordType phRow = directRow + 6;

        // Direct placement (geometry path) at column 0, C=1 so the cursor stays put.
        buf.GetCursor().SetPosition({ 0, directRow });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=2,c=2,r=2,C=1;" + payload + L"\x1b\\");

        // The same image via U=1 + a 2x2 placeholder grid at column 0.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,U=1,f=24,s=2,v=2,c=2,r=2;" + payload + L"\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;2m"); // fg = image id 2
        buf.GetCursor().SetPosition({ 0, phRow });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + Placeholder()); // explicit grid row 0, then inherit
        buf.GetCursor().SetPosition({ 0, phRow + 1 });
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + Placeholder()); // explicit grid row 1, then inherit
        _stateMachine->ProcessString(L"\x1b[0m");

        // Every pixel of the 2-cell x 2-row footprint must be identical between the renders.
        for (til::CoordType r = 0; r < 2; ++r)
        {
            const auto* sd = DirectImageSlice(buf, directRow + r);
            const auto* sp = DirectImageSlice(buf, phRow + r);
            VERIFY_IS_NOT_NULL(sd, L"direct render produced an image slice");
            VERIFY_IS_NOT_NULL(sp, L"placeholder render produced an image slice");
            for (til::CoordType py = 0; py < cell.height; ++py)
            {
                for (til::CoordType px = 0; px < 2 * cell.width; ++px)
                {
                    const auto a = SlicePixelAt(sd, px, py);
                    const auto b = SlicePixelAt(sp, px, py);
                    VERIFY_IS_TRUE(a.rgbRed == b.rgbRed && a.rgbGreen == b.rgbGreen && a.rgbBlue == b.rgbBlue,
                                   L"placeholder pixel must equal the direct-render pixel");
                }
            }
        }
    }

    // A relative placement MAY refer to a virtual parent; that parent's position is derived from
    // the on-screen Unicode-placeholder cells referring to it (min x / min y).
    TEST_METHOD(KittyRelativeVirtualParentDerivesFromPlaceholders)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        // Virtual parent (id 1, placement 1).
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\"); // red, virtual
        // Give it on-screen presence via a placeholder cell at the cursor.
        _pDispatch->CursorPosition(5, 5);
        auto& buf = *_testGetSet->_textBuffer;
        const auto phPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m"); // underline = placement id 1
        _stateMachine->ProcessString(L"\xDBFB\xDEEE"); // one U+10EEEE placeholder
        const auto* phSlice = DirectImageSlice(buf, phPos.y);
        VERIFY_IS_NOT_NULL(phSlice);
        VERIFY_ARE_EQUAL(1u, phSlice->ColumnOwner(phPos.x), L"virtual parent placeholder owns its cell");
        // Child relative to the virtual parent, +H=1,+V=1.
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m"); // reset fg so the child isn't a placeholder
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1;AP8A\x1b\\"); // green
        const auto* childSlice = DirectImageSlice(buf, phPos.y + 1);
        VERIFY_IS_NOT_NULL(childSlice);
        VERIFY_ARE_EQUAL(2u, childSlice->ColumnOwner(phPos.x + 1), L"child anchored at virtual-parent min(x,y)+(1,1)");
    }

    TEST_METHOD(KittyVirtualParentRepaintMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point oldParent{ 5, 5 };
        const til::point newParent{ 12, 9 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const til::point oldChild{ oldParent.x + 1, oldParent.y };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b[0mX");
        const auto* removedSlice = DirectImageSlice(buffer, oldChild.y);
        VERIFY_IS_TRUE(removedSlice == nullptr || removedSlice->ColumnOwner(oldChild.x) != 2u);
        buffer.GetCursor().SetPosition(newParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());

        const auto* oldSlice = DirectImageSlice(buffer, oldChild.y);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(oldChild.x) != 2u);
        const til::point newChild{ newParent.x + 1, newParent.y };
        const auto* newSlice = DirectImageSlice(buffer, newChild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_ARE_EQUAL(2u, newSlice->ColumnOwner(newChild.x));
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(newChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(newChild.y, child.anchorRow);
    }

    TEST_METHOD(KittyParentDeletionFailureRestoresNoOrphan)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 10, 10 };
        const til::point child{ parent.x + 1, parent.y };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        const auto parentMetadata = *buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x);
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        _kitty()._testMovePlacementFailureCountdown = 0;
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"X");

        const auto* restoredMetadata = buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x);
        VERIFY_IS_NOT_NULL(restoredMetadata);
        VERIFY_ARE_EQUAL(parentMetadata.layerId, restoredMetadata->layerId);
        VERIFY_ARE_EQUAL(std::wstring{ Placeholder() }, std::wstring{ buffer.GetRowByOffset(parent.y).GlyphAt(parent.x) });
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        const auto& placement = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(child.x, placement.anchorCol);
        VERIFY_ARE_EQUAL(child.y, placement.anchorRow);
        VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value());
    }

    TEST_METHOD(KittyNewTextNotificationCommitsOnlyAfterImageTransaction)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 10, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        std::vector<std::wstring> notifications;
        _pDispatch->_testOnNewTextNotification = [&](const std::wstring_view text) {
            notifications.emplace_back(text);
        };
        const auto clearCallback = wil::scope_exit([&] {
            _pDispatch->_testOnNewTextNotification = {};
        });

        _kitty()._testMovePlacementFailureCountdown = 0;
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"X");
        VERIFY_IS_TRUE(notifications.empty());
        VERIFY_IS_NOT_NULL(buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x));

        _stateMachine->ProcessString(L"Y");
        VERIFY_ARE_EQUAL(size_t{ 1 }, notifications.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"Y" }, notifications.front());
    }

    TEST_METHOD(KittyFillAndCopyFailureRestoreRelativePlacement)
    {
        const til::point parent{ 10, 10 };
        const til::point child{ parent.x + 1, parent.y };
        const auto setup = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            auto& buffer = *_testGetSet->_textBuffer;
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
            buffer.GetCursor().SetPosition(parent);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        };
        const auto verify = [&]() {
            const auto& buffer = *_testGetSet->_textBuffer;
            VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
            VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
            VERIFY_IS_NOT_NULL(buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x));
            const auto& placement = _kitty()._placements.at({ 2u, 1u });
            VERIFY_ARE_EQUAL(child.x, placement.anchorCol);
            VERIFY_ARE_EQUAL(child.y, placement.anchorRow);
            VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value());
        };

        setup();
        const auto page = _pDispatch->_pages.ActivePage();
        const auto vtRow = parent.y - page.Top() + 1;
        const auto vtColumn = parent.x + 1;
        _kitty()._testMovePlacementFailureCountdown = 0;
        _pDispatch->EraseRectangularArea(vtRow, vtColumn, vtRow, vtColumn);
        verify();

        setup();
        const auto destination = til::point{ parent.x - 3, parent.y };
        _kitty()._testMovePlacementFailureCountdown = 0;
        _pDispatch->CopyRectangularArea(vtRow, vtColumn, vtRow, vtColumn, 1, vtRow, destination.x + 1, 1);
        verify();
        const auto& buffer = *_testGetSet->_textBuffer;
        VERIFY_IS_NULL(buffer.GetRowByOffset(destination.y).GetImageCellRef(destination.x));
    }

    TEST_METHOD(KittyVirtualParentInsertMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 5, 5 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[@");

        const til::point movedParent{ parent.x + 1, parent.y };
        const til::point movedChild{ movedParent.x + 1, movedParent.y };
        const auto* slice = DirectImageSlice(buffer, movedChild.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(movedChild.x));
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(movedChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(movedChild.y, child.anchorRow);
    }

    TEST_METHOD(KittyInsertFailureRestoresVirtualParentAndNegativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point textPosition{ 1, 1 };
        const til::point parent{ 5, 5 };
        const til::point child{ parent.x - 1, parent.y };
        buffer.GetCursor().SetPosition(textPosition);
        _stateMachine->ProcessString(L"K");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        const auto parentMetadata = *buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x);
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=-1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));

        _kitty()._testMovePlacementFailureCountdown = 0;
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[@");

        const auto* restoredMetadata = buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x);
        VERIFY_IS_NOT_NULL(restoredMetadata);
        VERIFY_ARE_EQUAL(parentMetadata.layerId, restoredMetadata->layerId);
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        VERIFY_IS_NULL(buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x + 1));
        VERIFY_ARE_EQUAL(std::wstring{ Placeholder() }, std::wstring{ buffer.GetRowByOffset(parent.y).GlyphAt(parent.x) });
        VERIFY_ARE_EQUAL(L'K', buffer.GetRowByOffset(textPosition.y).GlyphAt(textPosition.x).front());
        const auto& placement = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(child.x, placement.anchorCol);
        VERIFY_ARE_EQUAL(child.y, placement.anchorRow);
        VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value());
    }

    TEST_METHOD(KittyMutationJournalKeepsUntouchedRowsLazy)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 5, 5 };
        const til::point child{ parent.x - 1, parent.y };
        constexpr auto untouchedRow = til::CoordType{ 500 };
        VERIFY_IS_FALSE(buffer._isRowCommitted(untouchedRow));

        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=-1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        _kitty()._testMovePlacementFailureCountdown = 0;
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[@");

        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        VERIFY_IS_FALSE(buffer._isRowCommitted(untouchedRow));
    }

    TEST_METHOD(KittyWrappedWriteExceptionRestoresRowsAndCursor)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 10, 5 };
        const til::point child{ parent.x + 1, parent.y };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const til::point writeStart{ buffer.GetSize().Width() - 2, parent.y };
        buffer.GetCursor().SetPosition(writeStart);
        const auto cursorBefore = buffer.GetCursor().GetPosition();
        _pDispatch->_testThrowAfterRowMutationCountdown = 1;
        VERIFY_THROWS(_pDispatch->PrintString(L"ABC"), std::bad_alloc);

        VERIFY_ARE_EQUAL(cursorBefore, buffer.GetCursor().GetPosition());
        VERIFY_IS_NOT_NULL(buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x));
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        VERIFY_ARE_EQUAL(L' ', buffer.GetRowByOffset(writeStart.y).GlyphAt(writeStart.x).front());
        VERIFY_ARE_EQUAL(L' ', buffer.GetRowByOffset(writeStart.y + 1).GlyphAt(0).front());
        VERIFY_IS_FALSE(_pDispatch->_testThrowAfterRowMutationCountdown.has_value());
    }

    TEST_METHOD(KittyStandaloneCircularLineFeedTransactionsDescendantsAndNotifications)
    {
        const til::point parent{ 0, 0 };
        const til::point child{ 1, 5 };
        const til::point cursorAtBottom{ 0, 9 };
        const auto setup = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            _testGetSet->_textBuffer = std::make_unique<TextBuffer>(
                til::size{ 4, 10 },
                TextAttribute{},
                0,
                false,
                &_testGetSet->_renderer);
            _testGetSet->_viewport = { 0, 0, 4, 10 };
            auto& buffer = *_testGetSet->_textBuffer;
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
            buffer.GetCursor().SetPosition(parent);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=5,f=24,s=1,v=1,C=1;AP8A\x1b\\");
            buffer.GetCursor().SetPosition(cursorAtBottom);
        };
        const auto childVisible = [&]() {
            const auto& buffer = *_testGetSet->_textBuffer;
            for (auto row = 0; row < buffer.GetSize().Height(); ++row)
            {
                if (const auto* slice = DirectImageSlice(buffer, row); slice && slice->Contains(2))
                {
                    return true;
                }
            }
            return false;
        };

        setup();
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::WithoutReturn);
        VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_bufferRotations.size());
        VERIFY_ARE_EQUAL(1, _testGetSet->_bufferRotations.front());
        VERIFY_IS_TRUE(_testGetSet->_viewportPositions.empty());
        VERIFY_IS_FALSE(childVisible());

        setup();
        auto& buffer = *_testGetSet->_textBuffer;
        const auto firstRow = buffer.GetFirstRowIndex();
        _kitty()._testMovePlacementFailureCountdown = 0;
        _pDispatch->LineFeed(DispatchTypes::LineFeedType::WithoutReturn);
        VERIFY_ARE_EQUAL(firstRow, buffer.GetFirstRowIndex());
        VERIFY_ARE_EQUAL(cursorAtBottom, buffer.GetCursor().GetPosition());
        VERIFY_IS_NOT_NULL(buffer.GetRowByOffset(parent.y).GetImageCellRef(parent.x));
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        VERIFY_IS_TRUE(_testGetSet->_bufferRotations.empty());
        VERIFY_IS_TRUE(_testGetSet->_viewportPositions.empty());
    }

    TEST_METHOD(KittyStandaloneLineFeedCommitsViewportNotificationOnce)
    {
        const auto setup = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            auto& buffer = *_testGetSet->_textBuffer;
            const auto page = _pDispatch->_pages.ActivePage();
            const til::point parent{ 20, page.Bottom() - 1 };
            const til::point child{ parent.x + 1, parent.y };
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
            buffer.GetCursor().SetPosition(parent);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
            const til::point wrapStart{ page.Width() - 1, page.Bottom() - 1 };
            buffer.GetCursor().SetPosition(wrapStart);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
            return std::tuple{ page, parent, child, wrapStart };
        };

        {
            auto [page, parent, child, wrapStart] = setup();
            auto& buffer = *_testGetSet->_textBuffer;
            const auto newRow = page.Bottom();
            VERIFY_IS_NULL(buffer.GetRowByOffset(newRow).GetImageCellRef(0));
            const auto* before = DirectImageSlice(buffer, newRow);
            VERIFY_IS_TRUE(before == nullptr || before->ColumnOwner(0) != 1u);

            _stateMachine->ProcessString(std::wstring{ L"X" } + Placeholder());

            VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_viewportPositions.size());
            const til::point expectedViewportPosition{ page.XPanOffset(), page.Top() + 1 };
            VERIFY_ARE_EQUAL(expectedViewportPosition, _testGetSet->_viewportPositions.front());
            VERIFY_IS_TRUE(_testGetSet->_bufferRotations.empty());
            VERIFY_IS_NOT_NULL(buffer.GetRowByOffset(newRow).GetImageCellRef(0));
            VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, newRow)->ColumnOwner(0));
            const auto& placement = _kitty()._placements.at({ 2u, 1u });
            VERIFY_ARE_EQUAL(1, placement.anchorCol);
            VERIFY_ARE_EQUAL(parent.y, placement.anchorRow);
            VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(1));
        }

        {
            auto [page, parent, child, wrapStart] = setup();
            auto& buffer = *_testGetSet->_textBuffer;
            const auto oldViewport = _testGetSet->_viewport;
            const auto newRow = page.Bottom();
            _kitty()._testPersistentMovePlacementFailure = true;
            _stateMachine->ProcessString(std::wstring{ L"X" } + Placeholder());
            _kitty()._testPersistentMovePlacementFailure = false;

            VERIFY_ARE_EQUAL(oldViewport, _testGetSet->_viewport);
            VERIFY_ARE_EQUAL(wrapStart, buffer.GetCursor().GetPosition());
            VERIFY_IS_NULL(buffer.GetRowByOffset(newRow).GetImageCellRef(0));
            VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
            VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
            const auto& placement = _kitty()._placements.at({ 2u, 1u });
            VERIFY_ARE_EQUAL(child.x, placement.anchorCol);
            VERIFY_ARE_EQUAL(child.y, placement.anchorRow);
            VERIFY_IS_TRUE(_testGetSet->_viewportPositions.empty());
            VERIFY_IS_TRUE(_testGetSet->_bufferRotations.empty());
        }
    }

    TEST_METHOD(KittyVirtualParentMovesAnonymousSiblingChildrenWithSharedImageId)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point textPosition{ 1, 1 };
        const til::point oldParent{ 10, 10 };
        const til::point newParent{ 20, 15 };
        buffer.GetCursor().SetPosition(textPosition);
        _stateMachine->ProcessString(L"K");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,P=1,Q=1,H=1,V=0,c=1,r=1,C=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,P=1,Q=1,H=3,V=1,c=1,r=1,C=1;\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 2 }, _kitty()._anonymousPlacements.size());
        const auto firstLayer = _kitty()._anonymousPlacements[0].layerId;
        const auto secondLayer = _kitty()._anonymousPlacements[1].layerId;
        VERIFY_ARE_NOT_EQUAL(firstLayer, secondLayer);

        const til::point prototype{ 50, 5 };
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=2,c=1,r=1;\x1b\\");
        buffer.GetCursor().SetPosition(prototype);
        _stateMachine->ProcessString(L"\x1b[0m\x1b[38;2;0;0;2m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        const til::point prototypeChild{ prototype.x + 1, prototype.y };
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, prototypeChild.y)->ColumnOwner(prototypeChild.x));

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"X");
        buffer.GetCursor().SetPosition(newParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());

        const til::point firstChild{ newParent.x + 1, newParent.y };
        const til::point secondChild{ newParent.x + 3, newParent.y + 1 };
        const auto* firstSlice = DirectImageSlice(buffer, firstChild.y);
        const auto* secondSlice = DirectImageSlice(buffer, secondChild.y);
        VERIFY_IS_NOT_NULL(firstSlice);
        VERIFY_IS_NOT_NULL(secondSlice);
        VERIFY_IS_TRUE(firstSlice->PlacementCoversColumn(firstLayer, firstChild.x));
        VERIFY_IS_TRUE(secondSlice->PlacementCoversColumn(secondLayer, secondChild.x));
        const auto& firstPlacement = _kitty()._anonymousPlacements[0];
        const auto& secondPlacement = _kitty()._anonymousPlacements[1];
        VERIFY_ARE_EQUAL(firstChild.x, firstPlacement.anchorCol);
        VERIFY_ARE_EQUAL(firstChild.y, firstPlacement.anchorRow);
        VERIFY_ARE_EQUAL(secondChild.x, secondPlacement.anchorCol);
        VERIFY_ARE_EQUAL(secondChild.y, secondPlacement.anchorRow);
        VERIFY_ARE_EQUAL(1, firstPlacement.cols);
        VERIFY_ARE_EQUAL(1, firstPlacement.rows);
        VERIFY_ARE_EQUAL(1, secondPlacement.cols);
        VERIFY_ARE_EQUAL(1, secondPlacement.rows);
        VERIFY_IS_TRUE(_testGetSet->_response.find(L"ECYCLE") == std::wstring::npos);
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, prototypeChild.y)->ColumnOwner(prototypeChild.x));
        const auto& prototypePlacement = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(prototypeChild.x, prototypePlacement.anchorCol);
        VERIFY_ARE_EQUAL(prototypeChild.y, prototypePlacement.anchorRow);
        VERIFY_ARE_EQUAL(L'K', buffer.GetRowByOffset(textPosition.y).GlyphAt(textPosition.x).front());
    }

    TEST_METHOD(KittyVirtualParentRepaintMovesRecursiveNamedDescendants)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point textPosition{ 1, 1 };
        const til::point oldParent{ 10, 10 };
        const til::point newParent{ 20, 15 };
        buffer.GetCursor().SetPosition(textPosition);
        _stateMachine->ProcessString(L"K");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");

        const til::point oldChild{ oldParent.x + 1, oldParent.y };
        const til::point oldGrandchild{ oldParent.x + 2, oldParent.y + 1 };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, oldGrandchild.y)->ColumnOwner(oldGrandchild.x));

        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b[0mX");
        const auto* oldChildSlice = DirectImageSlice(buffer, oldChild.y);
        const auto* oldGrandchildSlice = DirectImageSlice(buffer, oldGrandchild.y);
        VERIFY_IS_TRUE(oldChildSlice == nullptr || oldChildSlice->ColumnOwner(oldChild.x) != 2u);
        VERIFY_IS_TRUE(oldGrandchildSlice == nullptr || oldGrandchildSlice->ColumnOwner(oldGrandchild.x) != 3u);

        buffer.GetCursor().SetPosition(newParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());

        const til::point newChild{ newParent.x + 1, newParent.y };
        const til::point newGrandchild{ newParent.x + 2, newParent.y + 1 };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, newChild.y)->ColumnOwner(newChild.x));
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, newGrandchild.y)->ColumnOwner(newGrandchild.x));
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        const auto& grandchild = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(newChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(newChild.y, child.anchorRow);
        VERIFY_ARE_EQUAL(newGrandchild.x, grandchild.anchorCol);
        VERIFY_ARE_EQUAL(newGrandchild.y, grandchild.anchorRow);
        VERIFY_ARE_EQUAL(L'K', buffer.GetRowByOffset(textPosition.y).GlyphAt(textPosition.x).front());
    }

    TEST_METHOD(KittyVirtualParentReflowMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const til::point parent{ origin.x + 10, origin.y };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);
        _testGetSet->_textBuffer = std::move(reflowed);

        const auto parentLayer = _kitty()._virtualIds.at({ 1u, 1u }).layerId;
        auto foundParent = false;
        til::point reflowedParent;
        for (auto y = 0; y < _testGetSet->_textBuffer->GetSize().Height() && !foundParent; ++y)
        {
            const auto& row = _testGetSet->_textBuffer->GetRowByOffset(y);
            for (auto x = 0; x < _testGetSet->_textBuffer->GetSize().Width(); ++x)
            {
                if (const auto metadata = row.GetImageCellRef(x);
                    metadata && metadata->layerId == parentLayer)
                {
                    reflowedParent = { x, y };
                    foundParent = true;
                    break;
                }
            }
        }

        VERIFY_IS_TRUE(foundParent);
        const auto* copiedChild = DirectImageSlice(*_testGetSet->_textBuffer, reflowedParent.y);
        VERIFY_IS_NOT_NULL(copiedChild);
        VERIFY_ARE_EQUAL(2u, copiedChild->ColumnOwner(reflowedParent.x + 1), L"reflow keeps the child contiguous with its parent");
        VERIFY_IS_TRUE(_pDispatch->SynchronizeImagePlacements());
        const auto parentAnchor = _kitty()._deriveVirtualPlacementAnchor(1, 1);
        VERIFY_IS_TRUE(parentAnchor.has_value());
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(parentAnchor->x + 1, child.anchorCol);
        VERIFY_ARE_EQUAL(parentAnchor->y, child.anchorRow);
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, child.anchorRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(child.anchorCol));
    }

    TEST_METHOD(KittyVirtualParentWrappedReflowMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const til::point parent{ origin.x + 1, origin.y + 1 };
        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"A");
        buffer.GetMutableRowByOffset(origin.y).SetWrapForced(true);
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        auto reflowed = std::make_unique<TextBuffer>(
            til::size{ buffer.GetSize().Width() * 2, buffer.GetSize().Height() },
            TextAttribute{},
            0,
            false,
            &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);
        _testGetSet->_textBuffer = std::move(reflowed);

        const auto parentLayer = _kitty()._virtualIds.at({ 1u, 1u }).layerId;
        auto foundParent = false;
        til::point reflowedParent;
        for (auto y = 0; y < _testGetSet->_textBuffer->GetSize().Height() && !foundParent; ++y)
        {
            const auto& row = _testGetSet->_textBuffer->GetRowByOffset(y);
            for (auto x = 0; x < _testGetSet->_textBuffer->GetSize().Width(); ++x)
            {
                if (const auto metadata = row.GetImageCellRef(x);
                    metadata && metadata->layerId == parentLayer)
                {
                    reflowedParent = { x, y };
                    foundParent = true;
                    break;
                }
            }
        }

        VERIFY_IS_TRUE(foundParent);
        const auto* copiedChild = DirectImageSlice(*_testGetSet->_textBuffer, reflowedParent.y);
        VERIFY_IS_NOT_NULL(copiedChild);
        VERIFY_ARE_EQUAL(2u, copiedChild->ColumnOwner(reflowedParent.x + 1), L"wrapped reflow keeps the child contiguous with its parent");
        VERIFY_IS_TRUE(_pDispatch->SynchronizeImagePlacements());
        const auto parentAnchor = _kitty()._deriveVirtualPlacementAnchor(1, 1);
        VERIFY_IS_TRUE(parentAnchor.has_value());
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(parentAnchor->x + 1, child.anchorCol);
        VERIFY_ARE_EQUAL(parentAnchor->y, child.anchorRow);
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, child.anchorRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(child.anchorCol));
    }

    TEST_METHOD(KittyMainBufferRestoreSynchronizesRelativeDescendants)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 10, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        auto mainImages = buffer.GetImages().Snapshot();
        _kitty().SaveMainBufferState();
        _kitty().DiscardBufferState();
        buffer.GetMutableImages() = std::move(mainImages);
        buffer.GetMutableImages().Translate({ 2, 0 });
        _kitty().RestoreMainBufferState();

        VERIFY_IS_TRUE(_pDispatch->SynchronizeImagePlacements());
        const til::point restoredParent{ parent.x + 2, parent.y };
        const til::point restoredChild{ restoredParent.x + 1, restoredParent.y };
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(restoredChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(restoredChild.y, child.anchorRow);
        const auto* slice = DirectImageSlice(buffer, restoredChild.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(restoredChild.x));
    }

    TEST_METHOD(KittyPersistentMainRestoreFailureRestoresCursorAndFailsClosed)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point mainCursor{ 2, 22 };
        const til::point parent{ 10, 10 };
        buffer.GetCursor().SetPosition(mainCursor);
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        buffer.GetCursor().SetPosition(mainCursor);

        const auto parentLayer = _kitty()._virtualIds.at({ 1u, 1u }).layerId;
        const ImagePlacement::Key parentKey{ 1u, parentLayer, ImagePlacement::Key::Protocol::Kitty };
        auto mainImages = buffer.GetImages().Snapshot();
        const auto parentFragment = *std::ranges::find_if(mainImages.All(), [&](const auto& placement) {
            return placement.Identity() == parentKey;
        });

        _pDispatch->_SetAlternateScreenBufferMode(true);
        mainImages.Erase(parentKey);
        mainImages.Add(parentFragment.Translated({ 3, 0 }));
        _testGetSet->_mainImagesOnUseMain = std::make_unique<ImageCollection>(std::move(mainImages));
        buffer.GetCursor().SetPosition({ 20, 20 });
        _kitty()._testPersistentMovePlacementFailure = true;

        VERIFY_THROWS(_pDispatch->_SetAlternateScreenBufferMode(false), wil::ResultException);
        VERIFY_IS_FALSE(_pDispatch->_usingAltBuffer);
        VERIFY_ARE_EQUAL(mainCursor, buffer.GetCursor().GetPosition());
        VERIFY_IS_TRUE(_kitty()._images.empty());
        VERIFY_IS_TRUE(buffer.GetImages().Empty());

        _kitty()._testPersistentMovePlacementFailure = false;
        VERIFY_NO_THROW(_pDispatch->_SetAlternateScreenBufferMode(false));
        VERIFY_ARE_EQUAL(mainCursor, buffer.GetCursor().GetPosition());
    }

    TEST_METHOD(KittySynchronizeReportsAndRollsBackDescendantFailure)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parent{ 10, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        const til::point oldChild{ parent.x + 1, parent.y };
        const til::point oldGrandchild{ parent.x + 2, parent.y + 1 };

        const auto parentLayer = _kitty()._virtualIds.at({ 1u, 1u }).layerId;
        const ImagePlacement::Key parentKey{ 1u, parentLayer, ImagePlacement::Key::Protocol::Kitty };
        const auto parentFragment = *std::ranges::find_if(buffer.GetImages().All(), [&](const auto& placement) {
            return placement.Identity() == parentKey;
        });
        buffer.GetMutableImages().Erase(parentKey);
        buffer.GetMutableImages().Add(parentFragment.Translated({ 5, 0 }));

        _kitty()._testMovePlacementFailureCountdown = 1;
        VERIFY_IS_FALSE(_pDispatch->SynchronizeImagePlacements());
        VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value());
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, oldGrandchild.y)->ColumnOwner(oldGrandchild.x));
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        const auto& grandchild = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(oldChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(oldChild.y, child.anchorRow);
        VERIFY_ARE_EQUAL(oldGrandchild.x, grandchild.anchorCol);
        VERIFY_ARE_EQUAL(oldGrandchild.y, grandchild.anchorRow);
    }

    TEST_METHOD(KittyVirtualParentMultiFragmentRepaintMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point firstParent{ 12, 5 };
        const til::point secondParent{ 3, 8 };
        const til::point replacementParent{ 14, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");

        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        buffer.GetCursor().SetPosition(firstParent);
        _stateMachine->ProcessString(Placeholder());
        buffer.GetCursor().SetPosition(secondParent);
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const til::point oldChild{ secondParent.x + 1, firstParent.y };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));

        buffer.GetCursor().SetPosition(secondParent);
        _stateMachine->ProcessString(L"\x1b[0mX");
        buffer.GetCursor().SetPosition(replacementParent);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());

        const til::point newChild{ firstParent.x + 1, firstParent.y };
        const auto* oldSlice = DirectImageSlice(buffer, oldChild.y);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(oldChild.x) != 2u);
        const auto* newSlice = DirectImageSlice(buffer, newChild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_ARE_EQUAL(2u, newSlice->ColumnOwner(newChild.x));
    }

    // Non-divisible geometry: a 3px-wide image scaled across a 2-cell grid at a 3px cell size
    // (target width 6) has tile boundaries that DON'T fall on source-pixel edges. The placeholder
    // render must STILL equal the direct c/r placement pixel-for-pixel (#35 item 2) -- the old
    // per-cell source split diverged here (cell 0's rightmost pixel sampled the wrong source column).
    TEST_METHOD(KittyPlaceholderMatchesDirectRenderNonDivisible)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 3, 3 };
        auto& buf = *_testGetSet->_textBuffer;
        const auto cell = _testGetSet->_cellSize;
        const std::wstring payload = L"/wAAAP8AAAD//wAAAP8AAAD//wAAAP8AAAD/"; // 3x3: columns red|green|blue
        const til::CoordType directRow = buf.GetCursor().GetPosition().y;
        const til::CoordType phRow = directRow + 6;

        // Direct placement (geometry path) at column 0, C=1 so the cursor stays put.
        buf.GetCursor().SetPosition({ 0, directRow });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=3,v=3,c=2,r=2,C=1;" + payload + L"\x1b\\");

        // The same image via U=1 + a 2x2 placeholder grid at column 0.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,U=1,f=24,s=3,v=3,c=2,r=2;" + payload + L"\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;2m"); // fg = image id 2
        buf.GetCursor().SetPosition({ 0, phRow });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + Placeholder()); // explicit grid row 0, then inherit
        buf.GetCursor().SetPosition({ 0, phRow + 1 });
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + Placeholder()); // explicit grid row 1, then inherit
        _stateMachine->ProcessString(L"\x1b[0m");

        for (til::CoordType r = 0; r < 2; ++r)
        {
            const auto* sd = DirectImageSlice(buf, directRow + r);
            const auto* sp = DirectImageSlice(buf, phRow + r);
            VERIFY_IS_NOT_NULL(sd, L"direct render produced an image slice");
            VERIFY_IS_NOT_NULL(sp, L"placeholder render produced an image slice");
            for (til::CoordType py = 0; py < cell.height; ++py)
            {
                for (til::CoordType px = 0; px < 2 * cell.width; ++px)
                {
                    const auto a = SlicePixelAt(sd, px, py);
                    const auto b = SlicePixelAt(sp, px, py);
                    VERIFY_IS_TRUE(a.rgbRed == b.rgbRed && a.rgbGreen == b.rgbGreen && a.rgbBlue == b.rgbBlue,
                                   L"non-divisible placeholder pixel must equal the direct-render pixel");
                }
            }
        }
    }

    // A virtual placement requesting an enormous c/r must clamp its grid to maxCells (8192) so a
    // hostile geometry can't blow up memory or the auto-counter (#35 test gap).
    TEST_METHOD(KittyPlaceholderGridClampsToMaxCells)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1,c=100000,r=100000;/wAA\x1b\\");
        const auto it = _kitty()._virtualIds.find({ 1u, 0u });
        VERIFY_IS_TRUE(it != _kitty()._virtualIds.end(), L"the virtual grid is registered");
        VERIFY_ARE_EQUAL(8192u, it->second.cols, L"grid columns clamp to maxCells");
        VERIFY_ARE_EQUAL(8192u, it->second.rows, L"grid rows clamp to maxCells");
    }

    // Aspect-preserving (r-only) scaling makes the exact target WIDTH exceed 2^32 for a wide image;
    // caching it in a 32-bit field truncated it (even to 0 -> wrong "legacy" fallback), diverging the
    // placeholder render from the direct one. The stored target size must keep full 64-bit width
    // (#35 item 2 review finding).
    TEST_METHOD(KittyPlaceholderLargeTargetNotTruncated)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1000 };
        std::wstring payload;
        for (auto i = 0; i < 525; ++i)
        {
            payload += L"/wAA"; // one red pixel (FF0000); 525 px total => a 525x1 f=24 image
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=525,v=1,r=8192;" + payload + L"\x1b\\");
        const auto it = _kitty()._virtualIds.find({ 1u, 0u });
        VERIFY_IS_TRUE(it != _kitty()._virtualIds.end(), L"the virtual grid is registered");
        // r-only: targetW = cropW * (r*cellHeight) / cropH = 525 * (8192*1000) / 1 = 4,300,800,000.
        const uint64_t expectedTargetW = 525ull * 8192ull * 1000ull;
        VERIFY_IS_TRUE(expectedTargetW > (1ull << 32), L"sanity: this target width genuinely exceeds 32 bits");
        VERIFY_ARE_EQUAL(expectedTargetW, static_cast<uint64_t>(it->second.targetW), L"the exact target width must not be truncated to 32 bits");
    }

    // A very long run of placeholders must render without error, bounded to the buffer: each
    // screen row resolves left-to-right and the per-segment redraw stays bounded (#35 test gap;
    // also exercises the batched-redraw path that replaced the per-cell TriggerRedraw).
    TEST_METHOD(KittyPlaceholderHugeRunIsBounded)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // 2x1 grid: red|green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        std::wstring run;
        for (auto n = 0; n < 2000; ++n)
        {
            run += Placeholder();
        }
        _stateMachine->ProcessString(run);
        _stateMachine->ProcessString(L"\x1b[0m");
        VERIFY_IS_TRUE(CountImageRows(*_testGetSet->_textBuffer) >= 1, L"the huge placeholder run renders");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the red tile (grid col 0) appears");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"the green tile (grid col 1) appears");
    }

    // A virtual (U=1) placement created WITH a crop rect (x/y/w/h) must render the cropped
    // sub-image, not the whole image. The 4x4 source has four distinct 2x2 quadrants (TL red,
    // TR green, BL blue, BR white); cropping to the bottom-right (x=2,y=2,w=2,h=2) and scaling
    // to a 2x2 grid at 1px cells must show WHITE in every placeholder cell and NONE of the
    // other quadrants' colours. Before the crop was captured for virtual placements this drew
    // the full image, so red/green/blue leaked in.
    TEST_METHOD(KittyPlaceholderCropSelectsSubImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        const std::wstring payload = L"/wAA/wAAAP8AAP8A/wAA/wAAAP8AAP8AAAD/AAD/////////AAD/AAD/////////"; // 4x4 quadrants
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,U=1,f=24,s=4,v=4,x=2,y=2,w=2,h=2,c=2,r=2;" + payload + L"\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + Placeholder()); // explicit grid row 0, then inherit
        _testGetSet->_textBuffer->GetCursor().SetPosition({ origin.x, origin.y + 1 });
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + Placeholder()); // explicit grid row 1, then inherit
        _stateMachine->ProcessString(L"\x1b[0m");

        const auto* r0 = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        const auto* r1 = DirectImageSlice(*_testGetSet->_textBuffer, origin.y + 1);
        VERIFY_IS_NOT_NULL(r0);
        VERIFY_IS_NOT_NULL(r1);
        VERIFY_IS_TRUE(SlicePixelIs(r0, 0, 0, 255, 255, 255), L"crop=BR: grid (0,0) must be white");
        VERIFY_IS_TRUE(SlicePixelIs(r0, 1, 0, 255, 255, 255), L"crop=BR: grid (0,1) must be white");
        VERIFY_IS_TRUE(SlicePixelIs(r1, 0, 0, 255, 255, 255), L"crop=BR: grid (1,0) must be white");
        VERIFY_IS_TRUE(SlicePixelIs(r1, 1, 0, 255, 255, 255), L"crop=BR: grid (1,1) must be white");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"cropped-out red must not appear");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"cropped-out green must not appear");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 0, 255), L"cropped-out blue must not appear");
    }

    // A virtual placement whose crop is entirely OUTSIDE the image (x past the right edge) must
    // display nothing -- matching a direct a=T with an empty crop -- rather than storing a 1px
    // edge crop that samples past the crop into the adjacent pixel row. Regression for the
    // degenerate-crop leak (the crop was forced to a minimum of 1px).
    TEST_METHOD(KittyPlaceholderCropOutsideImageDrawsNothing)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        // 2x2 image (TL red, TR green, BL blue, BR white); x=5 is past the 2px width -> empty crop.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,U=1,f=24,s=2,v=2,x=5,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(Placeholder() + Placeholder());
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"an empty crop must draw no placeholder cells");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"no image pixel may leak from an empty crop (red)");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 0, 255), L"no adjacent-row pixel may leak from an empty crop (blue)");
    }

    // A 4th combining diacritic must be IGNORED (spec: only the first three are used). Regression:
    // idHighByte started at 0, so a 4th diacritic overwrote an explicit 3rd diacritic of index 0
    // and wrongly skipped the cell. With row 0 + col 0 + 3rd=0 (U+0305) + a non-zero 4th (U+030D),
    // the cell must still render the plain 24-bit image.
    TEST_METHOD(KittyPlaceholderFourthDiacriticIgnored)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // id 1 red
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305" + L"\x0305" + L"\x030D"); // row0,col0,3rd=0,4th=1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"a 4th diacritic must be ignored; the cell still renders (3rd byte = 0)");
    }

    // Deleting the image by id erases placeholder-rendered cells too.
    TEST_METHOD(KittyPlaceholderDeleteErases)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"delete by id must erase placeholder pixels");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
    }

    // Non-placeholder text must never produce an image slice.
    TEST_METHOD(KittyPlaceholderTextUnaffected)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"hello");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"plain text must not render the image");
    }

    // A placeholder fg with no matching stored image renders nothing (and no crash).
    TEST_METHOD(KittyPlaceholderUnknownIdRendersNothing)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;9m"); // id 9: never transmitted
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
    }

    // A multi-row grid splits vertically: a 1x2 (red-over-green) image with a 1px host cell
    // spans a 1x2 grid. Two cells on one line tagged row 0 and row 1 show the top tile (red)
    // in the first cell and the bottom tile (green) in the second. Positional checks confirm
    // each cell holds ONLY its tile (the old default 1x1 grid let both cells show the whole
    // image, so this passed without actually splitting).
    TEST_METHOD(KittyPlaceholderMultiRowSplitsVertically)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=2;/wAAAP8A\x1b\\"); // top red, bottom green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + Placeholder() + L"\x030D"); // row 0, row 1
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0), L"row-0 cell = top tile (red) only");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 0, 255, 0), L"row-1 cell = bottom tile (green) only");
    }

    // A line mixing text and a placeholder keeps the glyphs and overlays the image.
    TEST_METHOD(KittyPlaceholderMixedTextKeepsGlyphs)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"ab" + Placeholder() + L"cd");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"placeholder still overlays");
        const auto& row = _testGetSet->_textBuffer->GetRowByOffset(origin.y);
        VERIFY_ARE_EQUAL(L'a', row.GlyphAt(origin.x).front());
        VERIFY_ARE_EQUAL(L'b', row.GlyphAt(origin.x + 1).front());
        VERIFY_ARE_EQUAL(L'c', row.GlyphAt(origin.x + 3).front(), L"text after the placeholder cell survives");
        VERIFY_ARE_EQUAL(L'd', row.GlyphAt(origin.x + 4).front());
    }

    // A non-RGB (legacy/default) foreground is not an image id: no overlay.
    TEST_METHOD(KittyPlaceholderNonRgbFgNoOp)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(Placeholder()); // default legacy fg, never set to RGB
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"legacy fg must not select an image");
    }

    // A 256-palette foreground (38;5;n) is indexed, not 24-bit RGB, so it must not trigger.
    // A 256-color foreground whose index does NOT match a stored virtual id must not
    // overlay — the U=1 gate still applies to indexed ids just like RGB ids.
    TEST_METHOD(KittyPlaceholder256ColorUnknownIdNoOp)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // only id 1 is virtual
        _stateMachine->ProcessString(L"\x1b[38;5;7m"); // 256-color index 7, no such image
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"a 256-color id with no virtual image must not overlay");
    }

    // Placeholders honor a non-default host cell size (sub-rect sampling still fills the cell).
    TEST_METHOD(KittyPlaceholderScaledCell)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 5, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(5, slice->CellSize().width);
        VERIFY_ARE_EQUAL(10, slice->CellSize().height);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
    }

    // A placeholder fg pointing at a NON-virtual (ordinary) stored image must not
    // overlay it: only U=1 images are placeholder-eligible.
    TEST_METHOD(KittyPlaceholderNonVirtualIdRendersNothing)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // stored, NOT virtual
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"plain colored placeholder must not overlay a non-virtual image");
    }

    // Non-divisible split keeps edge pixels: a 3px red/green/blue image forced to a 2-col grid
    // (c=2) splits 1px | 2px, so the second tile keeps the rightmost (blue) pixel with no drop.
    // Positional checks prove col 0 is red and the slice's rightmost pixel is blue.
    TEST_METHOD(KittyPlaceholderNonDivisibleKeepsRightPixel)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=2,r=1;/wAAAP8AAAD/\x1b\\"); // red,green,blue; grid 2x1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + Placeholder());
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0), L"grid col 0 starts at the red pixel");
        VERIFY_IS_TRUE(SlicePixelIs(slice, slice->PixelWidth() - 1, 0, 0, 0, 255), L"rightmost pixel (blue) must survive the 3px/2col split");
    }

    // The grid comes from the STORED geometry, so a multi-row placement printed one line
    // per write (as the StateMachine splits output on newlines) slices correctly. A 1x2px
    // image (top red, bottom green) stored as a 1col x 2row grid: writing grid row 0 then
    // grid row 1 in TWO separate calls must show ONLY the top tile on the first screen row
    // and ONLY the bottom tile on the next. The old per-run inference made the first write
    // see rows=1 and draw the whole image (green leaking into the top row).
    TEST_METHOD(KittyPlaceholderMultiRowAcrossWritesUsesStoredRows)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=2,c=1,r=2;/wAAAP8A\x1b\\"); // 1x2: top red, bottom green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");

        // Write 1: grid row 0 on the origin screen row -> top tile (red), no green.
        _stateMachine->ProcessString(Placeholder() + L"\x0305");
        const auto* row0 = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SliceContainsColor(row0, 255, 0, 0), L"grid row 0 = top tile (red)");
        VERIFY_IS_FALSE(SliceContainsColor(row0, 0, 255, 0), L"stored rows=2 must keep the bottom tile (green) out of grid row 0");

        // Write 2: a SEPARATE call on the next screen row, grid row 1 -> bottom tile (green).
        _testGetSet->_textBuffer->GetCursor().SetPosition({ origin.x, origin.y + 1 });
        _stateMachine->ProcessString(Placeholder() + L"\x030D");
        const auto* row1 = DirectImageSlice(*_testGetSet->_textBuffer, origin.y + 1);
        VERIFY_IS_TRUE(SliceContainsColor(row1, 0, 255, 0), L"grid row 1 = bottom tile (green)");
        VERIFY_IS_FALSE(SliceContainsColor(row1, 255, 0, 0), L"grid row 1 must not contain the top tile (red)");
    }

    // The screen column is tracked by real glyph width, so a wide (CJK = 2 cells) glyph
    // before a placeholder doesn't shift it: the placeholder must land at origin.x+2, not
    // origin.x+1 (the old one-column-per-grapheme walk).
    TEST_METHOD(KittyPlaceholderWideGlyphKeepsColumn)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // red
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(std::wstring{ L'\x4E00' } + Placeholder()); // U+4E00 is East Asian Wide
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(origin.x + 2, slice->ColumnOffset(), L"a wide glyph before the placeholder must not shift its column");
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(origin.x + 2), L"the placeholder cell at origin.x+2 is owned by image id 1");
    }

    // The grid dimensions come from the stored c=/r=, NOT the number of placeholder cells
    // printed: a 2px red|green image stored as a 2col x 1row grid, then ONE placeholder, is
    // grid column 0 (left tile = red only). The old run-length inference made cols=1 and
    // drew the whole image, so green appeared too.
    TEST_METHOD(KittyPlaceholderGridUsesStoredColsNotRunLength)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // 2px: red|green, grid 2x1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder()); // ONE cell -> grid col 0 only
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"grid col 0 = left tile (red)");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"stored cols=2 must keep the right tile (green) out of grid col 0");
    }

    TEST_METHOD(KittyPlaceholderLargeGridPublishesOneBatch)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        constexpr auto columns = 16;
        constexpr auto rows = 8;
        VERIFY_IS_TRUE(origin.x + columns <= buffer.GetSize().Width());
        VERIFY_IS_TRUE(origin.y + rows <= buffer.GetSize().Height());

        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1,c=16,r=8;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        constexpr std::array rowDiacritics{ L'\x0305', L'\x030d', L'\x030e', L'\x0310', L'\x0312', L'\x033d', L'\x033e', L'\x033f' };

        const auto revision = buffer.GetImages().Revision();
        for (auto row = 0; row < rows; ++row)
        {
            buffer.GetCursor().SetPosition({ origin.x, origin.y + row });
            auto placeholders = Placeholder() + rowDiacritics[row] + rowDiacritics[0];
            for (auto column = 1; column < columns; ++column)
            {
                placeholders += Placeholder();
            }
            _stateMachine->ProcessString(placeholders);
        }

        VERIFY_ARE_EQUAL(revision + rows, buffer.GetImages().Revision(), L"commit growth is bounded by row segments, not placeholder cells");
        VERIFY_ARE_EQUAL(size_t{ columns * rows }, buffer.GetImages().Size(), L"placement growth is bounded to one fragment per visible grid cell");
        const til::rect expectedOriginal{ origin.x, origin.y, origin.x + columns, origin.y + rows };
        std::vector<bool> covered(columns * rows);
        const ::Image* surface = nullptr;
        for (const auto& placement : buffer.GetImages().All())
        {
            VERIFY_ARE_EQUAL(ImagePlacement::Key::Protocol::Kitty, placement.Identity().protocol);
            VERIFY_ARE_EQUAL(expectedOriginal, placement.OriginalCellBounds());
            VERIFY_ARE_EQUAL(uint64_t{ columns }, placement.Geometry().targetWidth);
            VERIFY_ARE_EQUAL(uint64_t{ rows }, placement.Geometry().targetHeight);
            VERIFY_ARE_EQUAL(1, placement.CellBounds().width());
            VERIFY_ARE_EQUAL(1, placement.CellBounds().height());
            const auto column = placement.CellBounds().left - origin.x;
            const auto row = placement.CellBounds().top - origin.y;
            VERIFY_IS_TRUE(column >= 0 && column < columns);
            VERIFY_IS_TRUE(row >= 0 && row < rows);
            covered[row * columns + column] = true;
            if (!surface)
            {
                surface = &placement.Surface();
            }
            else
            {
                VERIFY_ARE_EQUAL(surface, &placement.Surface());
            }
        }
        VERIFY_IS_TRUE(std::ranges::all_of(covered, std::identity{}));
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0), L"the batched grid still renders its image pixels");
    }

    // An explicit COLUMN diacritic (the 2nd recognized diacritic) selects the grid column
    // independently of the row: a 2px red|green image in a 2-col grid addressed (row 0, col 1)
    // shows ONLY green; the left tile (red) must be absent.
    TEST_METHOD(KittyPlaceholderColDiacriticSelectsColumn)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // red|green, grid 2x1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // row 0, col 1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"col diacritic 1 selects the right tile (green)");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"col 1 must not show the left tile (red)");
    }

    // The rowcolumn-diacritic table now covers all 297 kitty entries (was 16), resolved by binary
    // search including astral (surrogate-pair) combining marks. Direct checks of the private lookup
    // (AdapterTest is a friend) at the boundaries the old 16-entry table missed.
    TEST_METHOD(KittyPlaceholderDiacriticTableIsComplete)
    {
        VERIFY_ARE_EQUAL(0, KittyParser::_PlaceholderDiacriticIndex(0x0305)); // first entry
        VERIFY_ARE_EQUAL(15, KittyParser::_PlaceholderDiacriticIndex(0x0357)); // last of the old 16
        VERIFY_ARE_EQUAL(16, KittyParser::_PlaceholderDiacriticIndex(0x035B)); // first newly-covered entry
        VERIFY_ARE_EQUAL(282, KittyParser::_PlaceholderDiacriticIndex(0xFE26)); // last BMP entry
        VERIFY_ARE_EQUAL(283, KittyParser::_PlaceholderDiacriticIndex(0x10A0F)); // first astral entry
        VERIFY_ARE_EQUAL(296, KittyParser::_PlaceholderDiacriticIndex(0x1D244)); // last entry (index 296)
        VERIFY_ARE_EQUAL(-1, KittyParser::_PlaceholderDiacriticIndex(0x0041)); // 'A' is not a diacritic
        VERIFY_ARE_EQUAL(-1, KittyParser::_PlaceholderDiacriticIndex(0x0306)); // a gap between entries
    }

    // Regression (why): a 3rd rowcolumn diacritic encodes the high byte of a >24-bit image id,
    // which isn't supported yet (#24). The old code IGNORED the 3rd diacritic and rendered the
    // low-24-bit image -- the WRONG image (an id collision). This guards that a NON-ZERO 3rd
    // diacritic skips the cell (draws nothing) rather than mis-rendering, while a plain 24-bit
    // id (3rd diacritic absent or 0) still renders.
    // #38: a 3rd rowcolumn diacritic supplies the HIGH byte of a >24-bit image id. The fg gives
    // the low 24 bits, so a 3rd diacritic of index N selects id (N<<24)|low -- a DIFFERENT image
    // than the low-24-bit one. Transmit id=1 (red) and id=0x01000001 (green) with the same low
    // bits; the 3rd diacritic picks between them.
    TEST_METHOD(KittyPlaceholderThirdDiacriticSelectsHighByteImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // id 0x000001 red
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=16777217,f=24,s=1,v=1;AP8A\x1b\\"); // id 0x01000001 green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg low bits = 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305"); // no 3rd -> id 1 -> red
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305" + L"\x030D"); // 3rd=1 -> id 0x01000001 -> green
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"no 3rd diacritic selects the low-24-bit image (red)");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"a 3rd diacritic of index 1 selects the >24-bit image (green)");
    }

    // End-to-end: a COLUMN diacritic for index 16 (U+035B) -- the first entry the old 16-entry table
    // missed -- must resolve to grid column 16, not fall through to the auto-increment counter. A
    // 20-wide image whose only red pixel is column 16 (all others green) shows red when addressed
    // (row 0, col 16); the old table drew column 0 (green).
    TEST_METHOD(KittyPlaceholderHighColumnDiacriticResolves)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=20,v=1,c=20,r=1;AP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8AAP8A/wAAAP8AAP8AAP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x035B"); // row 0 (index 0), col 16 (index 16)
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"col diacritic index 16 (U+035B) must select grid column 16 (red)");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"column 16 is red only; the auto-increment fallback (col 0 = green) must not be used");
    }

    // A 3rd diacritic composing an id with no transmitted image draws nothing -- it is NOT
    // mis-rendered as the low-24-bit image (the original id-collision hazard).
    TEST_METHOD(KittyPlaceholderUnknownHighByteIdSkips)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // only id 1 (red) exists
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg low bits = 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305" + L"\x030D"); // 3rd=1 -> id 0x01000001 (absent)
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"a >24-bit id with no image must skip, not render the low-24-bit image");
    }

    // A 3rd diacritic whose index exceeds 255 cannot be an image-id high byte (a byte is 0-255).
    // Without a guard, index 285 (astral U+1D185) shift-wraps to high byte 0x1D and would compose
    // id 0x1D000001 with fg low bits 1; an image at that id must NOT render -- the cell is skipped.
    TEST_METHOD(KittyPlaceholderThirdDiacriticAboveByteRangeSkips)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=486539265,f=24,s=1,v=1;AP8A\x1b\\"); // id 0x1D000001 green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg low bits = 1
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305" + L"\xD834\xDD85"); // 3rd = U+1D185 (index 285 > 255)
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"a 3rd diacritic index > 255 must not shift-wrap into a valid id (green must not render)");
    }

    // Regression (why): an explicit column/row diacritic OUTSIDE the placement grid used to be
    // CLAMPED to the edge tile (std::min(cellCol, gridCols-1)), duplicating that tile. This
    // guards that an out-of-grid cell draws NOTHING instead. A 2x1 grid (red|green) addressed at
    // col index 2 (>= the 2 columns) must render neither tile.
    TEST_METHOD(KittyPlaceholderOutOfGridDrawsNothing)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // red|green, 2x1 grid
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030E"); // row 0, col 2 (out of a 2-col grid)
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"out-of-grid col must not clamp to the left tile");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"out-of-grid col must not clamp to the right (edge) tile");
    }

    // Row + column diacritics address a 2D tile: a 2x2 image (red,green / blue,white) in a
    // 2x2 grid addressed (row 1, col 1) shows ONLY white; the other three tiles are absent.
    TEST_METHOD(KittyPlaceholderRowColAddressesTile)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\"); // red,green / blue,white
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x030D"); // row 1, col 1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 255, 255), L"(row 1, col 1) selects the bottom-right tile (white)");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the red (0,0) tile must be absent");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"the green (1,0) tile must be absent");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 0, 255), L"the blue (0,1) tile must be absent");
    }

    // With no c=/r=, the grid is inferred from the image's pixel size vs the host cell size:
    // a 2px-wide image with a 1px cell gives a 2-col grid, so ONE placeholder shows only the
    // left (red) tile. The old default 1x1 grid drew the whole image, leaking green.
    TEST_METHOD(KittyPlaceholderDefaultGridFromPixels)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1;/wAAAP8A\x1b\\"); // red|green, no c/r
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder()); // ONE cell -> grid col 0
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"inferred grid col 0 = red");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"inferred 2-col grid keeps green out of col 0");
    }

    // An explicit left cell establishes the resolved column inherited by a row-only cell
    // immediately to its right. This documents the #17 spec rule in one write; the old
    // placement-global counter happened to pass common sequential layouts but was not cell-based.
    TEST_METHOD(KittyPlaceholderExplicitLeftInheritsSameWrite)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x0305" + Placeholder() + L"\x030D"); // (1,0), then row-only (1,1)

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 0, 255), L"explicit (row 1, col 0) selects blue");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 255, 255), L"the row-only cell inherits col 1 from the matching left row (white)");
    }

    // The left cell can have been written by an earlier ProcessString call. This requires
    // persistent cell metadata; transient per-segment state cannot resolve the second write.
    TEST_METHOD(KittyPlaceholderExplicitLeftInheritsAcrossWrites)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x0305"); // explicit (1,0)
        _stateMachine->ProcessString(Placeholder()); // separate call, inherited (1,1)

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 0, 255), L"the earlier explicit cell remains blue");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 255, 255), L"the later write inherits from the stored left cell");
    }

    // Writing another tile elsewhere must not advance global state used by a later omission.
    // Old failure: explicit (0,2) reset the per-image counter, so the cell at x=1 repeated col 0
    // instead of inheriting col 1 from its actual left neighbour.
    TEST_METHOD(KittyPlaceholderInterleavedWriteUsesLeftNeighbor)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305"); // x=0, explicit col 0 (red)
        buffer.GetCursor().SetPosition({ 10, origin.y });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030E"); // elsewhere, explicit col 2 (blue)
        buffer.GetCursor().SetPosition({ 1, origin.y });
        _stateMachine->ProcessString(Placeholder()); // must inherit col 1 from x=0

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 0, 255, 0), L"interleaving cannot corrupt immediate-left inheritance (col 1 = green)");
    }

    // Foreground is part of Kitty's inheritance gate. Even though the left glyph has resolved
    // col 1, a different foreground image id cannot inherit it and therefore defaults to col 0.
    TEST_METHOD(KittyPlaceholderForegroundMismatchUsesDefaults)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        const std::wstring payload = L"/wAAAP8AAAD/"; // red|green|blue
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;" + payload + L"\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=2,f=24,s=3,v=1,c=3,r=1;" + payload + L"\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // image 1, explicit col 1 (green)
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;2m");
        _stateMachine->ProcessString(Placeholder());

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 255, 0), L"the explicit image-1 cell is col 1 (green)");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 0, 0), L"foreground mismatch rejects inheritance and defaults image 2 to col 0 (red)");
    }

    // Underline color carries the placement id and is also an exact inheritance gate.
    TEST_METHOD(KittyPlaceholderUnderlineMismatchUsesDefaults)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=2,c=3,r=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // placement color 1, col 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:2m");
        _stateMachine->ProcessString(Placeholder()); // placement color 2: no inheritance

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 255, 0), L"the explicit left cell is col 1 (green)");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 0, 0), L"underline mismatch defaults to col 0 (red), not stale col 2");
    }

    // At buffer column 0 there is no left cell, so all omitted values default to zero regardless
    // of earlier writes for the same image. The old global counter selected col 2 (blue).
    TEST_METHOD(KittyPlaceholderColumnZeroUsesDefaults)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        buffer.GetCursor().SetPosition({ 10, origin.y });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // explicit col 1 elsewhere
        buffer.GetCursor().SetPosition({ 0, origin.y + 1 });
        _stateMachine->ProcessString(Placeholder()); // no left cell => (0,0)

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0), L"column 0 omission defaults to grid col 0 (red)");
    }

    // A no-diacritic cell inherits the optional image-id high byte as well as row/column.
    // Old failure: the second cell looked up low id 1 and skipped instead of continuing the
    // >24-bit image selected explicitly by its left neighbour.
    TEST_METHOD(KittyPlaceholderOmittedHighByteInheritsFromLeft)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=16777217,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // id 0x01000001
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // low 24 bits
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305" + L"\x030D" + Placeholder());

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0), L"explicit high byte selects the >24-bit image at col 0");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 0, 255, 0), L"omitting all marks inherits high byte and advances to col 1");
    }

    // Placeholder metadata moves with its row. After copying the row downward (the same row
    // lifecycle used by scrolling), an unrelated explicit write perturbs the old global counter;
    // the adjacent omission must still inherit (1,1) from the moved left cell and render white.
    TEST_METHOD(KittyPlaceholderMetadataSurvivesScroll)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x0305"); // (1,0) blue
        const auto surface = buffer.GetImages().All()[0].SurfacePointer();

        buffer.ScrollRows(origin.y, 1, 1);
        buffer.GetCursor().SetPosition({ 10, origin.y + 2 });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // unrelated (0,1)
        buffer.GetCursor().SetPosition({ 1, origin.y + 1 });
        _stateMachine->ProcessString(Placeholder()); // inherit from the moved (1,0) cell

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 0, 255), L"the explicit blue cell moved with the row");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 255, 255), L"the moved metadata resolves the adjacent omission as (1,1) white");
        const auto* metadata = buffer.GetRowByOffset(origin.y + 1).GetImageCellRef(origin.x);
        VERIFY_IS_NOT_NULL(metadata);
        const til::rect expectedOriginal{ origin.x, origin.y, origin.x + 2, origin.y + 2 };
        auto movedFragments = size_t{ 0 };
        for (const auto& fragment : buffer.GetImages().All())
        {
            const auto bounds = fragment.CellBounds();
            if (fragment.Identity() == ImagePlacement::Key{ 1, metadata->layerId } &&
                bounds.top == origin.y + 1 && bounds.left >= origin.x && bounds.right <= origin.x + 2)
            {
                ++movedFragments;
                VERIFY_ARE_EQUAL(expectedOriginal, fragment.OriginalCellBounds());
                VERIFY_ARE_EQUAL(surface.get(), fragment.SurfacePointer().get());
            }
        }
        VERIFY_ARE_EQUAL(size_t{ 2 }, movedFragments, L"the collection follows both moved placeholder cells");
    }

    // ICH moves cells horizontally through AdaptDispatch's cell-walking scroll path. The image
    // pixels already moved via ImageSlice::CopyBlock, but the first metadata implementation lost
    // the resolved placeholder coordinates because WriteLine cleared each destination cell. After
    // shifting explicit (0,0) right, an adjacent omission must still inherit (0,1), not default
    // back to (0,0).
    TEST_METHOD(KittyPlaceholderMetadataSurvivesInsertCharacter)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\"); // red|green|blue
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305"); // explicit (0,0) red

        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"\x1b[@"); // ICH: move the explicit cell from x=0 to x=1
        buffer.GetCursor().SetPosition({ origin.x + 2, origin.y });
        _stateMachine->ProcessString(Placeholder()); // inherit (0,1) from moved x=1

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(0u, slice->ColumnOwner(origin.x), L"ICH clears the newly inserted cell's image ownership");
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(origin.x + 1), L"ICH moved the explicit placeholder one cell right");
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(origin.x + 2), L"the adjacent omitted placeholder rendered for image 1");
        VERIFY_IS_TRUE(SlicePixelIs(slice, origin.x + 1 - slice->ColumnOffset(), 0, 255, 0, 0), L"the moved explicit placeholder remains grid col 0 (red)");
        VERIFY_IS_TRUE(SlicePixelIs(slice, origin.x + 2 - slice->ColumnOffset(), 0, 0, 255, 0), L"the adjacent omission inherits grid col 1 (green)");
    }

    // A partial-width vertical scroll uses the cell-walking path rather than rotating whole ROW
    // storage. Metadata must be restored after each destination WriteLine just like image pixels
    // are restored by CopyBlock. Otherwise the adjacent omission defaults to (0,0) red instead of
    // inheriting (1,1) white from the moved (1,0) blue cell.
    TEST_METHOD(KittyPlaceholderMetadataSurvivesPartialWidthScroll)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x0305"); // explicit (1,0) blue

        const auto page = _pDispatch->_pages.ActivePage();
        _pDispatch->_ScrollRectVertically(page, { origin.x, origin.y, origin.x + 3, origin.y + 2 }, 1);
        buffer.GetCursor().SetPosition({ origin.x + 1, origin.y + 1 });
        _stateMachine->ProcessString(Placeholder()); // inherit from moved (1,0)

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 0, 255), L"the explicit blue cell moved down with the partial-width scroll");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 255, 255, 255), L"the adjacent omission inherits (1,1) white after the move");
        const auto* metadata = buffer.GetRowByOffset(origin.y + 1).GetImageCellRef(origin.x);
        VERIFY_IS_NOT_NULL(metadata);
        const til::rect expectedOriginal{ origin.x, origin.y, origin.x + 2, origin.y + 2 };
        auto movedFragments = size_t{ 0 };
        for (const auto& fragment : buffer.GetImages().All())
        {
            const auto bounds = fragment.CellBounds();
            if (fragment.Identity() == ImagePlacement::Key{ 1, metadata->layerId } &&
                bounds.top == origin.y + 1 && bounds.left >= origin.x && bounds.right <= origin.x + 2)
            {
                ++movedFragments;
                VERIFY_ARE_EQUAL(expectedOriginal, fragment.OriginalCellBounds());
            }
        }
        VERIFY_ARE_EQUAL(size_t{ 2 }, movedFragments);
    }

    // DECCRA copies cells through the same WriteLine-plus-CopyBlock pattern. Copying explicit
    // (0,1) green to x=5 must carry its resolved metadata so an omitted cell at x=6 continues to
    // (0,2) blue. Without the metadata copy the omission falls back to (0,0) red.
    TEST_METHOD(KittyPlaceholderMetadataSurvivesRectangularCopy)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const auto page = _pDispatch->_pages.ActivePage();
        const auto vtRow = origin.y - page.Top() + 1;
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\"); // red|green|blue
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x030D"); // explicit (0,1) green

        const auto* sourceSlice = DirectImageSlice(buffer, origin.y);
        const auto* sourceMetadata = buffer.GetRowByOffset(origin.y).GetImageCellRef(origin.x);
        VERIFY_IS_NOT_NULL(sourceMetadata);
        VERIFY_ARE_NOT_EQUAL(0u, sourceMetadata->layerId);
        VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().Size());
        VERIFY_IS_NOT_NULL(sourceSlice);
        const auto sourcePixel = SlicePixelAt(sourceSlice, 0, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), sourcePixel.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), sourcePixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), sourcePixel.rgbBlue);
        _pDispatch->CopyRectangularArea(vtRow, 1, vtRow, 1, 1, vtRow, 6, 1); // copy x=0 to x=5
        buffer.GetCursor().SetPosition({ 6, origin.y });
        _stateMachine->ProcessString(Placeholder()); // inherit (0,2) from copied x=5

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto copiedPixel = SlicePixelAt(slice, 5, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), copiedPixel.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), copiedPixel.rgbGreen, L"DECCRA copied the explicit grid-col-1 cell (green)");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), copiedPixel.rgbBlue);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 6, 0, 0, 0, 255), L"the adjacent omission inherits grid col 2 (blue)");
        const auto* metadata = buffer.GetRowByOffset(origin.y).GetImageCellRef(5);
        VERIFY_IS_NOT_NULL(metadata);
        const til::rect expectedOriginal{ 4, origin.y, 7, origin.y + 1 };
        auto copiedFragments = size_t{ 0 };
        for (const auto& fragment : buffer.GetImages().All())
        {
            const auto bounds = fragment.CellBounds();
            if (fragment.Identity() == ImagePlacement::Key{ 1, metadata->layerId } &&
                bounds.top == origin.y && bounds.left >= 5 && bounds.right <= 7)
            {
                ++copiedFragments;
                VERIFY_ARE_EQUAL(expectedOriginal, fragment.OriginalCellBounds());
            }
        }
        VERIFY_ARE_EQUAL(size_t{ 2 }, copiedFragments);
    }

    // Reflow copies text in cell ranges rather than moving whole ROW objects. The resolved
    // placeholder metadata must follow that text to its new coordinates instead of remaining
    // attached to the old absolute row/column.
    TEST_METHOD(KittyPlaceholderMetadataSurvivesReflow)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        buffer.GetCursor().SetPosition({ 10, origin.y });
        _stateMachine->ProcessString(Placeholder() + L"\x030D" + L"\x030D"); // explicit (1,1)
        const auto sourceSurface = buffer.GetImages().All()[0].SurfacePointer();
        const auto sourceMetadata = *buffer.GetRowByOffset(origin.y).GetImageCellRef(10);

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);

        auto found = false;
        til::point movedTo{ -1, -1 };
        for (auto y = 0; y < reflowed->GetSize().Height() && !found; ++y)
        {
            const auto& row = reflowed->GetRowByOffset(y);
            for (auto x = 0; x < reflowed->GetSize().Width(); ++x)
            {
                if (const auto metadata = row.GetImageCellRef(x))
                {
                    found = true;
                    movedTo = { x, y };
                    VERIFY_ARE_EQUAL(1u, metadata->column, L"reflow preserves the resolved grid column");
                    VERIFY_ARE_EQUAL(static_cast<uint16_t>(1), metadata->row, L"reflow preserves the resolved grid row");
                    break;
                }
            }
        }

        VERIFY_IS_TRUE(found, L"reflowed placeholder retains its resolved metadata");
        const til::point oldPosition{ 10, origin.y };
        VERIFY_IS_TRUE(movedTo != oldPosition, L"metadata moved with the text rather than staying at its old absolute position");
        const til::rect expectedOriginal{ movedTo.x - 1, movedTo.y - 1, movedTo.x + 1, movedTo.y + 1 };
        auto foundPlacement = false;
        for (const auto& fragment : reflowed->GetImages().All())
        {
            if (fragment.Identity() == ImagePlacement::Key{ 1, sourceMetadata.layerId } &&
                fragment.CellBounds() == til::rect{ movedTo.x, movedTo.y, movedTo.x + 1, movedTo.y + 1 })
            {
                foundPlacement = true;
                VERIFY_ARE_EQUAL(expectedOriginal, fragment.OriginalCellBounds());
                VERIFY_ARE_EQUAL(sourceSurface.get(), fragment.SurfacePointer().get());
            }
        }
        VERIFY_IS_TRUE(foundPlacement, L"the collection fragment follows the exact placeholder cell");
    }

    // Two placeholder cells of a multi-COLUMN grid sent in SEPARATE writes on the same
    // screen row must continue along the grid columns (0,0)->(0,1), not advance the grid
    // row. Persisting the first cell's resolved coordinates makes chunked writes stable.
    TEST_METHOD(KittyPlaceholderChunkedSameRowContinuesColumns)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        // 2x2 image: TL red, TR green, BL blue, BR white.
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder()); // (0,0) = TL red
        _stateMachine->ProcessString(Placeholder()); // separate write, same row -> (0,1) = TR green
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0), L"col 0 = TL red");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 255, 0), L"col 1 = TR green (auto col continued, same grid row)");
        VERIFY_IS_FALSE(SliceContainsColor(slice, 0, 0, 255), L"must not drop to grid row 1 (blue) on a same-row chunk");
    }

    // A write can be split anywhere, including between a placeholder's two diacritics - the console
    // write path chunks long runs. The orphaned diacritic then opens the next segment, where it
    // joins the cell the previous segment already wrote and so occupies no column of its own.
    // Old failure: it was counted as a cell, shifting every placeholder after it one column right
    // onto a cell with no image foreground, which dropped that tile silently. Reproduced in the
    // real host as a hole in a 12x6 grid, at a different tile per screen column, deterministically.
    TEST_METHOD(KittyPlaceholderSplitBetweenDiacriticsStillRenders)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // red|green, grid 2x1
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        // Cell 0 is written with its row diacritic only; its column diacritic is orphaned into the
        // next write, immediately ahead of cell 1's placeholder.
        _stateMachine->ProcessString(Placeholder() + L"\x0305");
        _stateMachine->ProcessString(L"\x0305" + Placeholder() + L"\x0305" + L"\x030D"); // orphan, then row 0 col 1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"col 0 = red");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"col 1 = green; a split between diacritics must not drop the cell");
    }

    // Re-storing a virtual placement must not erase the resolved metadata attached to existing
    // placeholder text. Old failure: resetting placement-global counters made the adjacent
    // no-diacritic cell repeat col 0 instead of inheriting col 1 from the left cell.
    // The split can also fall between the placeholder base and its FIRST diacritic, so a whole
    // write consists of nothing but the row/column marks. They join the cell the previous write
    // placed, which was resolved from the base alone and therefore addressed grid (0,0). The
    // completed cell has to be resolved again from the row's finished grapheme, or the tile the
    // application asked for is never drawn.
    TEST_METHOD(KittyPlaceholderSplitBeforeDiacriticsResolvesCell)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        // 2x2 image: TL red, TR green, BL blue, BR white.
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=2,c=2,r=2;/wAAAP8AAAD/////\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder()); // base only: resolves to (0,0)
        _stateMachine->ProcessString(L"\x030D"
                                     L"\x030D"); // row 1, col 1 arrive on their own

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 255, 255), L"the completed cell is grid (1,1) = white, not the (0,0) red the base alone selected");
        VERIFY_ARE_EQUAL(origin.x + 1, _testGetSet->_textBuffer->GetCursor().GetPosition().x, L"diacritics that join the previous cell consume no column");
    }

    // The re-resolved cell also has to keep feeding the inheritance chain, and must not shift
    // anything: the marks occupy no column, so the next placeholder lands one cell to the right
    // and continues from the column the re-resolved cell actually holds.
    TEST_METHOD(KittyPlaceholderSplitBeforeDiacriticsKeepsColumns)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=3,v=1,c=3,r=1;/wAAAP8AAAD/\x1b\\"); // red|green|blue
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder()); // base only
        _stateMachine->ProcessString(L"\x0305"
                                     L"\x030D"); // row 0, col 1
        _stateMachine->ProcessString(Placeholder()); // inherits col 2 from the re-resolved cell

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 255, 0), L"the re-resolved cell is grid col 1 (green)");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 1, 0, 0, 0, 255), L"the next cell inherits col 2 (blue) from it, with no column drift");
    }

    // o=z composes with file (t=f) and temporary-file (t=t) media: the compressed bytes
    // come from the file read, then inflate, and t=t still requests deletion.
    TEST_METHOD(KittyGraphicsZlibFileAndTempMediaInflate)
    {
        const std::vector<uint8_t> c12{ 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0x4f };

        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = c12; // a file whose contents are the zlib stream
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=16,f=24,s=2,v=2,t=f,o=z;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=16;OK\x1b\\");
        VERIFY_IS_FALSE(_testGetSet->_lastKittyFileDeleteAfter, L"t=f must not request deletion.");

        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = c12;
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=17,f=24,s=2,v=2,t=t,o=z;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=17;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_lastKittyFileDeleteAfter, L"t=t must request deletion.");
    }

    // o=z also composes with shared memory: S= describes the compressed resource size,
    // then format validation runs on the inflated bytes.
    TEST_METHOD(KittyGraphicsZlibSharedMemoryInflates)
    {
        const std::vector<uint8_t> c12{ 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0x4f };

        // S=20 describes the compressed resource size.
        {
            _prepDataWithKittyLocalMedia();
            _testGetSet->_kittySharedMemoryBytes = c12;
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=18,f=24,s=2,v=2,t=s,S=20,o=z;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=18;OK\x1b\\");
            VERIFY_ARE_EQUAL(1, _testGetSet->_readSharedMemoryCallCount);
            VERIFY_ARE_EQUAL(static_cast<uint64_t>(c12.size()), _testGetSet->_lastKittySharedMemorySize);

            const auto it = _kitty()._images.find(18);
            VERIFY_IS_TRUE(it != _kitty()._images.end());
            VERIFY_ARE_EQUAL(static_cast<size_t>(4), it->second.pixels->size());
            VERIFY_ARE_EQUAL(1, static_cast<int>((*it->second.pixels)[0].rgbRed));
            VERIFY_ARE_EQUAL(12, static_cast<int>((*it->second.pixels)[3].rgbBlue));
        }

        // With S omitted, Windows exposes the mapping's page-rounded zero tail. Locate the
        // complete zlib stream, verify its Adler-32, and ignore only that zero padding.
        {
            _prepDataWithKittyLocalMedia();
            _testGetSet->_readSharedMemoryCallCount = 0; // count this block's read alone
            _testGetSet->_kittySharedMemoryBytes = c12;
            _testGetSet->_kittySharedMemoryBytes.resize(4096);
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=19,f=24,s=2,v=2,t=s,o=z;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=19;OK\x1b\\");
            VERIFY_ARE_EQUAL(1, _testGetSet->_readSharedMemoryCallCount);
            VERIFY_ARE_EQUAL(static_cast<uint64_t>(0), _testGetSet->_lastKittySharedMemorySize);

            const auto it = _kitty()._images.find(19);
            VERIFY_IS_TRUE(it != _kitty()._images.end());
            VERIFY_ARE_EQUAL(static_cast<size_t>(4), it->second.pixels->size());
            VERIFY_ARE_EQUAL(1, static_cast<int>((*it->second.pixels)[0].rgbRed));
            VERIFY_ARE_EQUAL(12, static_cast<int>((*it->second.pixels)[3].rgbBlue));
        }
    }

    // With S omitted, Windows exposes the mapping's page-rounded zero tail. Locate the
    // complete zlib stream, verify its Adler-32, and ignore only that zero padding.
    TEST_METHOD(KittyGraphicsZlibSharedMemoryRejectsNonzeroTrailingData)
    {
        const std::vector<uint8_t> c12{ 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0x4f };

        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittySharedMemoryBytes = c12;
        _testGetSet->_kittySharedMemoryBytes.push_back(1);
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=19,f=24,s=2,v=2,t=s,o=z;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=19;EINVAL:invalid compressed data\x1b\\");
        VERIFY_IS_TRUE(_kitty()._images.find(19) == _kitty()._images.end());
    }

    // Placeholder-rendered images are text, not physical placements, so d=a does not erase them.
    TEST_METHOD(KittyPlaceholderDeleteAllPreservesVirtualPlacement)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"delete-all must not erase Unicode-placeholder pixels");
    }

    // A leading combining mark that is a kitty diacritic but joins ordinary text must be left
    // alone: there is no placeholder to resolve, and the text after it still starts at the
    // write's own column.
    TEST_METHOD(KittyPlaceholderDiacriticOnPlainTextIsInert)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"A");
        _stateMachine->ProcessString(L"\x0305"
                                     L"B"); // combining overline joins the A, then a B

        VERIFY_IS_NULL(DirectImageSlice(buffer, origin.y), L"a diacritic over ordinary text draws no image");
        VERIFY_ARE_EQUAL(L"B", buffer.GetRowByOffset(origin.y).GlyphAt(origin.x + 1), L"the text after the mark keeps its column");
    }

    // Re-storing a virtual placement must not erase the resolved metadata attached to existing
    // placeholder text. Old failure: resetting placement-global counters made the adjacent
    // no-diacritic cell repeat col 0 instead of inheriting col 1 from the left cell.
    TEST_METHOD(KittyPlaceholderRestoreKeepsLeftNeighborState)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // red|green
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");

        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305"); // explicit (0,0)
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\"); // re-store same virtual id
        _testGetSet->_textBuffer->GetCursor().SetPosition({ origin.x + 1, origin.y });
        _stateMachine->ProcessString(Placeholder());

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(origin.x + 1, slice->ColumnOffset(), L"only the newly rendered adjacent cell remains after re-transmit");
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 0, 255, 0), L"re-storing the image preserves left-cell inheritance (col 1 = green)");
    }

    // Re-transmitting a virtual id as a NON-virtual image cancels placeholder eligibility, so a
    // later U+10EEEE cell no longer overlays it (and the prior overlay is erased by the new
    // transmit). The placeholder becomes inert.
    TEST_METHOD(KittyPlaceholderVirtualToNonVirtualStopsOverlay)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"virtual id overlays red");

        // Re-transmit the same id WITHOUT U=1: non-virtual, so the placeholder eligibility is
        // dropped (a=t does not draw at the cursor).
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"a non-virtual id must not overlay via placeholders");
    }

    // An anonymous non-virtual PUT creates a separate physical placement and leaves the
    // previously registered anonymous virtual prototype available to later placeholders.
    TEST_METHOD(KittyPlaceholderNonVirtualPutKeepsOverlay)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=t,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // transmit + virtual, no draw
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"virtual id overlays red before the put");

        // The non-virtual put draws once at the cursor without replacing the virtual prototype.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");

        // A placeholder on a fresh empty row still resolves through the virtual prototype.
        const auto freshRow = origin.y + 10;
        _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, freshRow });
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_NOT_NULL(DirectImageSlice(*_testGetSet->_textBuffer, freshRow), L"non-virtual put preserves placeholder eligibility");
    }

    // Direct (t=d), file (t=f), temporary-file (t=t), and shared-memory (t=s)
    // media are supported; any other medium is rejected.
    // Shared-memory transmission decodes the mapping name, forwards O=/S= to the
    // host, and processes the copied bytes through the normal pixel path.
    TEST_METHOD(KittyGraphicsSharedMemoryTransmitRenders)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittySharedMemoryBytes.assign(10, 0);
        _testGetSet->_kittySharedMemoryBytes.insert(_testGetSet->_kittySharedMemoryBytes.end(), { 255, 0, 0 });
        // Base64 of "Local\\kitty-shm-test".
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=20,f=24,s=1,v=1,t=s,O=10,S=3;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=20;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_readSharedMemoryCallCount);
        VERIFY_IS_TRUE(_testGetSet->_lastKittySharedMemoryName == L"Local\\kitty-shm-test");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(10), _testGetSet->_lastKittySharedMemoryOffset);
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(3), _testGetSet->_lastKittySharedMemorySize);
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    // Windows rounds named mappings to pages. Without S=, raw dimensions provide the
    // exact byte count and prevent page padding from becoming image data.
    TEST_METHOD(KittyGraphicsSharedMemoryInfersRawSize)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittySharedMemoryBytes.assign(12, 0);
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=21,f=24,s=2,v=2,t=s;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=21;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(12), _testGetSet->_lastKittySharedMemorySize);

        // S defaults to zero, so explicit S=0 is equivalent to omission. Both use the
        // raw format's expected byte extent rather than page-rounded mapping padding.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=22,f=24,s=2,v=2,t=s,S=0;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=22;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(12), _testGetSet->_lastKittySharedMemorySize);
    }

    // Shared-memory payloads carry one resource name, so m=1 must be ignored rather
    // than delaying the read forever.
    TEST_METHOD(KittyGraphicsSharedMemoryIgnoresMoreChunks)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittySharedMemoryBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=23,f=24,s=1,v=1,t=s,S=3,m=1;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=23;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_readSharedMemoryCallCount);
    }

    // The adapter rejects malformed or NUL-truncated mapping names before any host
    // IPC call, so Win32 never opens a different object than the client named.
    TEST_METHOD(KittyGraphicsSharedMemoryRejectsInvalidNameEncoding)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=24,f=24,s=1,v=1,t=s;//79\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=24;EINVAL:invalid shared memory request\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=25,f=24,s=1,v=1,t=s;QQBC\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=25;EINVAL:invalid shared memory request\x1b\\");
        VERIFY_ARE_EQUAL(0, _testGetSet->_readSharedMemoryCallCount);
    }

    // Host failures retain their protocol distinction and never register an image.
    TEST_METHOD(KittyGraphicsSharedMemoryFailuresCollapseToEbadf)
    {
        for (const auto result : { Microsoft::Console::Utils::ReadSharedMemoryResult::not_found,
                                   Microsoft::Console::Utils::ReadSharedMemoryResult::invalid,
                                   Microsoft::Console::Utils::ReadSharedMemoryResult::read_error })
        {
            _prepDataWithKittyLocalMedia();
            _testGetSet->_readSharedMemorySucceeds = false;
            _testGetSet->_readSharedMemoryResult = result;
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=26,f=24,s=1,v=1,t=s;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=26;EBADF:could not read shared memory\x1b\\");
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=26;\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=26;ENOENT:image not found\x1b\\");
        }
    }

    // File transmission (t=f): the base64 payload is the file PATH; the host reads the
    // file and its contents render exactly like a direct payload (here, 1x1 red RGB).
    TEST_METHOD(KittyGraphicsFileTransmitRendersFromFile)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 }; // 1x1 red RGB == f=24,s=1,v=1
        // "L3RtcC94" is base64 of the path "/tmp/x"; the mock ignores the path content.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_readLocalFileCallCount > 0, L"t=f must invoke the host file read.");
        VERIFY_IS_TRUE(_testGetSet->_lastKittyFilePath == L"/tmp/x", L"the UTF-8 payload path must reach the host as a wstring.");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"t=f with a=T should place an image slice.");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0), L"the file's pixels should render red.");
    }

    // Temporary file (t=t): the host is asked to delete the file after reading. The
    // adapter must pass deleteAfter=true (the host enforces temp-dir containment).
    TEST_METHOD(KittyGraphicsTempFileTransmitRequestsDelete)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_lastKittyFileDeleteAfter, L"t=t must request deletion of the temporary file.");
    }

    // O= (byte offset) and S= (byte count) are forwarded to the host read; t=f must not
    // request deletion.
    TEST_METHOD(KittyGraphicsFileTransmitForwardsOffsetAndSize)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1,t=f,O=10,S=3;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=3;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(10), _testGetSet->_lastKittyFileOffset, L"O= must pass through as the file offset.");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(3), _testGetSet->_lastKittyFileSize, L"S= must pass through as the byte count.");
        VERIFY_IS_FALSE(_testGetSet->_lastKittyFileDeleteAfter, L"t=f must not request deletion.");
    }

    // A file that cannot be read (host returns false) reports EBADF and stores nothing.
    TEST_METHOD(KittyGraphicsFileTransmitFailuresCollapseToEbadf)
    {
        for (const auto result : { til::read_file_result::not_found,
                                   til::read_file_result::invalid,
                                   til::read_file_result::read_error })
        {
            _prepDataWithKittyLocalMedia();
            _testGetSet->_readLocalFileSucceeds = false;
            _testGetSet->_readLocalFileResult = result;
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=4,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=4;EBADF:could not read file\x1b\\");
            // The failed transfer must not register a phantom image.
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=4;\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=4;ENOENT:image not found\x1b\\");
        }
    }

    // f=100 (PNG) over a file: the file bytes go through the host PNG decoder, exactly
    // like a direct PNG payload.
    TEST_METHOD(KittyGraphicsPngFileTransmitDecodes)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 0x89, 0x50, 0x4E, 0x47 }; // arbitrary non-empty "PNG" bytes
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=5,f=100,t=f;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_decodeImageCallCount > 0, L"f=100 from a file must use the host PNG decoder.");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"the decoded PNG should be placed.");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 0, 255), L"the mock decoder returns a blue image.");
    }

    // O=/S= are 64-bit: a real >4 GiB size is preserved end-to-end, not truncated to
    // 32 bits. The adapter never allocates from S (the host caps the actual read at
    // 32 MiB), so the transfer still succeeds; only the value forwarded changes.
    TEST_METHOD(KittyGraphicsFileTransmitLargeSizePassesThrough64Bit)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=6,f=24,s=1,v=1,t=f,S=9999999999;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=6;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(9999999999ull), _testGetSet->_lastKittyFileSize, L"a >4 GiB S= must pass through as 64-bit, not truncate to 32 bits.");
    }

    // A digit run that overflows even 64 bits clamps to UINT64_MAX rather than wrapping;
    // the host rejects such an offset (past EOF) so it fails cleanly, never wraps to a
    // small in-range value.
    TEST_METHOD(KittyGraphicsFileOffsetOverflowClampsTo64Max)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=7,f=24,s=1,v=1,t=f,O=99999999999999999999999;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=7;OK\x1b\\");
        VERIFY_ARE_EQUAL(UINT64_MAX, _testGetSet->_lastKittyFileOffset, L"an O= that overflows 64 bits must clamp to UINT64_MAX, not wrap.");
    }

    // An empty (or non-UTF-8) payload yields an empty path: the adapter reports EINVAL
    // (a malformed request) WITHOUT ever calling the host (no filesystem access for a
    // path it cannot form).
    TEST_METHOD(KittyGraphicsFileTransmitUnreadablePathIsEinval)
    {
        // An empty payload yields an empty path.
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=8,f=24,s=1,v=1,t=f;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=8;EINVAL:invalid image file request\x1b\\");
        VERIFY_ARE_EQUAL(0, _testGetSet->_readLocalFileCallCount, L"an empty path must not reach the host.");

        // "//79" is base64 of bytes {0xFF,0xFE,0xFD} -> MB_ERR_INVALID_CHARS -> empty path.
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=8,f=24,s=1,v=1,t=f;//79\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=8;EINVAL:invalid image file request\x1b\\");
        VERIFY_ARE_EQUAL(0, _testGetSet->_readLocalFileCallCount, L"an invalid-UTF-8 path must not reach the host.");
    }

    // A payload that base64-decodes to invalid UTF-8 is rejected at conversion time
    // (MB_ERR_INVALID_CHARS) -> empty path -> EINVAL, again without any host call.
    // The file's contents are validated exactly like a direct payload: a raw size that
    // does not match s=*v=*depth is EINVAL, after the (successful) host read.
    TEST_METHOD(KittyGraphicsFileTransmitSizeMismatchIsEinval)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 }; // 3 bytes, but s=2,v=2,f=24 needs 12
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=2,v=2,t=f;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=9;EINVAL:payload size mismatch\x1b\\");
    }

    // a=q over t=f validates the request (the host IS asked to read) but stores nothing,
    // so a later put of that id is ENOENT.
    TEST_METHOD(KittyGraphicsFileTransmitQueryValidatesWithoutStoring)
    {
        _prepDataWithKittyLocalMedia();
        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=q,i=10,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=10;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_readLocalFileCallCount > 0, L"a=q must still validate by reading the file.");
        // The query must not have registered an image.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=10;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=10;ENOENT:image not found\x1b\\");
    }

    // Kitty consumes t=t resources even for a=q after the read succeeds. The query still
    // stores nothing, allocates no id, and leaves eviction/accounting state untouched.
    TEST_METHOD(KittyGraphicsTempFileQueryDeletesAfterSuccessfulRead)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        const auto imagesBefore = _kitty()._images.size();
        const auto orderBefore = _kitty()._imageOrder;
        const auto bytesBefore = _kitty()._retainedBytes();
        const auto nextIdBefore = _kitty()._nextImageId;

        _testGetSet->_kittyFileBytes = { 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=q,i=11,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=11;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_readLocalFileCallCount > 0, L"a=q must still read the file to validate.");
        VERIFY_IS_TRUE(_testGetSet->_lastKittyFileDeleteAfter, L"a=q,t=t must consume the temporary file after a successful read.");
        VERIFY_ARE_EQUAL(1, _testGetSet->_deleteLocalFileCallCount);
        VERIFY_ARE_EQUAL(imagesBefore, _kitty()._images.size());
        VERIFY_IS_TRUE(_kitty()._images.contains(1));
        VERIFY_IS_FALSE(_kitty()._images.contains(11));
        VERIFY_IS_TRUE(orderBefore == _kitty()._imageOrder);
        VERIFY_ARE_EQUAL(bytesBefore, _kitty()._retainedBytes());
        VERIFY_ARE_EQUAL(nextIdBefore, _kitty()._nextImageId);
    }

    TEST_METHOD(KittyGraphicsTempFileQueryFailureDoesNotDeleteOrMutate)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        const auto orderBefore = _kitty()._imageOrder;
        const auto bytesBefore = _kitty()._retainedBytes();
        const auto nextIdBefore = _kitty()._nextImageId;

        _testGetSet->_readLocalFileSucceeds = false;
        _testGetSet->_readLocalFileResult = til::read_file_result::read_error;
        _stateMachine->ProcessString(L"\x1b_Ga=q,i=11,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=11;EBADF:could not read file\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_lastKittyFileDeleteAfter, L"the host may delete only if its read succeeds.");
        VERIFY_ARE_EQUAL(0, _testGetSet->_deleteLocalFileCallCount, L"a failed read must leave the temporary file intact.");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.size());
        VERIFY_IS_TRUE(orderBefore == _kitty()._imageOrder);
        VERIFY_ARE_EQUAL(bytesBefore, _kitty()._retainedBytes());
        VERIFY_ARE_EQUAL(nextIdBefore, _kitty()._nextImageId);
    }

    // Delete-all does not affect virtual placements, so later placeholder text can reuse the grid.
    TEST_METHOD(KittyPlaceholderDeleteAllKeepsVirtualMap)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual red
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"virtual id overlays red");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\"); // delete all
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the preserved virtual map renders later placeholder text");
    }

    // A virtual parent's anchor is min(x) and min(y) taken INDEPENDENTLY across all its
    // placeholder cells, even when those mins come from different rows.
    TEST_METHOD(KittyRelativeVirtualParentUsesMinXAndMinYAcrossRows)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        auto& buf = *_testGetSet->_textBuffer;

        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m"); // fg = image id 1
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m"); // underline = placement id 1
        _pDispatch->CursorPosition(11, 3);
        const auto cellA = buf.GetCursor().GetPosition(); // first placeholder cell
        _stateMachine->ProcessString(L"\xDBFB\xDEEE");
        _pDispatch->CursorPosition(6, 21);
        const auto cellB = buf.GetCursor().GetPosition(); // second placeholder cell, a different row/col
        _stateMachine->ProcessString(L"\xDBFB\xDEEE");
        VERIFY_ARE_NOT_EQUAL(cellA.x, cellB.x);
        VERIFY_ARE_NOT_EQUAL(cellA.y, cellB.y);
        const auto minX = std::min(cellA.x, cellB.x);
        const auto minY = std::min(cellA.y, cellB.y);

        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m"); // reset fg so the child isn't a placeholder
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1;AP8A\x1b\\");
        // Child anchor = (min over all placeholder x, min over all placeholder y) + (H=1, V=1),
        // with the two mins taken independently (so they may come from different rows).
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(minX + 1, child.anchorCol, L"child x = min(all placeholder x) + H");
        VERIFY_ARE_EQUAL(minY + 1, child.anchorRow, L"child y = min(all placeholder y) + V");
        const auto* childSlice = DirectImageSlice(buf, minY + 1);
        VERIFY_IS_NOT_NULL(childSlice);
        VERIFY_ARE_EQUAL(2u, childSlice->ColumnOwner(minX + 1));
    }

    // A virtual put (a=p,U=1) with a NEW placement id must replace only that (i,p) -- it must not
    // cascade-delete the image's other placements or their relative children.
    TEST_METHOD(KittyVirtualPutDoesNotOverDeleteOtherPlacements)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(3, 3);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // real placement (1,1)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // child image 2 rel (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=2,c=2,r=2;\x1b\\"); // virtual put of image 1, new placement id 2
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 1u }), L"the real placement (1,1) must survive");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 2u, 1u }), L"the relative child (2,1) must survive");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=9;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,p=9;OK\x1b\\"); // child image 2 was not deleted
    }

    // Referencing a virtual parent with a placement id it does not have is ENOPARENT (the
    // virtual fallback only resolves the anonymous (imageId, 0) reference, not an arbitrary Q).
    TEST_METHOD(KittyRelativeVirtualParentWrongPlacementIdIsEnoparent)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\"); // virtual placement (1,1)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=2,f=24,s=1,v=1;AP8A\x1b\\"); // wrong Q=2
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,p=1;ENOPARENT:relative parent not found\x1b\\");
    }

    TEST_METHOD(KittyGraphicsCoveredVirtualParentStillAnchorsRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,z=-1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,z=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const auto anchor = _kitty()._deriveVirtualPlacementAnchor(1, 1);
        VERIFY_IS_TRUE(anchor.has_value());
        VERIFY_ARE_EQUAL(origin, *anchor);
    }

    // Fix M1 (registry-cap eviction integrity): when _placements hits its cap, evicting a
    // victim must erase the victim's drawn cells (no ghost pixels) AND cascade-delete its relative
    // children (no dangling child referencing a gone parent). The prior code only erased the map
    // entry. Here a real drawn parent (1,1) has a relative child (2,1); flooding the registry past
    // the cap evicts (1,1) (the lowest key) and must take its child and its pixels with it.
    TEST_METHOD(KittyRegistryCapEvictionErasesGhostAndCascadesChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // store image 1 (red)

        _pDispatch->CursorPosition(4, 4);
        const auto parentPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // parent (1,1) drawn at the cursor
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // child (2,1) rel (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 2u, 1u }));

        // Flood the registry past its cap with cheap VIRTUAL placements of image 1 (no draw, no
        // re-transmit). (1,1) is the lowest-keyed entry, so it is the first eviction victim.
        for (uint32_t k = 2; k <= KittyParser::MaxPlacements + 2; ++k)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=" + std::to_wstring(k) + L";\x1b\\");
        }

        VERIFY_IS_TRUE(_kitty()._placements.size() <= KittyParser::MaxPlacements, L"the placement registry must stay bounded");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 1u }), L"the parent (1,1) was evicted at the cap");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 2u, 1u }), L"the evicted parent's relative child must be cascaded, not left dangling");
        const auto* ghost = DirectImageSlice(buf, parentPos.y);
        VERIFY_IS_TRUE(ghost == nullptr || ghost->ColumnOwner(parentPos.x) == 0, L"the evicted parent's drawn cell must be erased (no ghost pixels)");
    }

    TEST_METHOD(KittyGraphicsDeleteByZPreservesCoexistingVirtualPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=3,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,z=5;\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        buffer.GetCursor().SetPosition({ origin.x + 2, origin.y });
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=Z,z=3;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->ColumnOwner(origin.x) != 1, L"the physical z=3 placement must be deleted");
        VERIFY_IS_TRUE(slice->ColumnOwner(origin.x + 2) == 1, L"the coexisting virtual z=5 placement must survive");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"the surviving virtual placement must retain shared data");
    }

    TEST_METHOD(KittyGraphicsDeleteByZAndQIgnoreVirtualPlacements)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,z=5,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");
        auto page = _pDispatch->_pages.ActivePage();
        const auto x = origin.x + 1;
        const auto y = origin.y - page.Top() + 1;

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=z,z=5;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=Q,x=" + std::to_wstring(x) + L",y=" + std::to_wstring(y) + L",z=5;\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->Contains(1), L"z-based selectors must not affect virtual placements");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"uppercase d=Q must not free virtual image data");
    }

    TEST_METHOD(KittyGraphicsVirtualPlacementUsesZIndex)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,z=-1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbRed);
        VERIFY_IS_FALSE(slice->HasPixels(ImageSlice::RenderPosition::AboveText));
    }

    TEST_METHOD(KittyGraphicsUnresolvedPlaceholderDoesNotMoveOverlappingLayer)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const til::point placeholderPosition{ 10, origin.y };

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:99m");
        buffer.GetCursor().SetPosition(placeholderPosition);
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");
        const auto metadata = buffer.GetRowByOffset(placeholderPosition.y).GetImageCellRef(placeholderPosition.x);
        VERIFY_IS_NOT_NULL(metadata);
        VERIFY_ARE_EQUAL(0u, metadata->layerId, L"an unresolved placement has no retained-layer identity");

        buffer.GetCursor().SetPosition({ 3, placeholderPosition.y });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,z=1,C=1;\x1b\\");
        const auto physicalLayer = _kitty()._placements.at({ 1u, 1u }).layerId;

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);

        auto foundPlaceholder = false;
        auto foundPhysicalLayer = false;
        for (auto y = 0; y < reflowed->GetSize().Height(); ++y)
        {
            const auto& row = reflowed->GetRowByOffset(y);
            const auto* slice = DirectImageSlice(*reflowed, y);
            foundPhysicalLayer |= slice && slice->ContainsPlacement(physicalLayer);
            for (auto x = 0; x < reflowed->GetSize().Width(); ++x)
            {
                if (const auto* reflowedMetadata = row.GetImageCellRef(x))
                {
                    foundPlaceholder = true;
                    VERIFY_ARE_EQUAL(0u, reflowedMetadata->layerId);
                    VERIFY_IS_TRUE(slice == nullptr || !slice->ContainsPlacement(physicalLayer),
                                   L"an unresolved placeholder must not wildcard-move another layer of the same image");
                }
            }
        }

        VERIFY_IS_TRUE(foundPlaceholder);
        VERIFY_IS_TRUE(foundPhysicalLayer, L"the overlapping physical layer remains on the cloned source row");
    }

    // A placeholder that names a grid cell OUTSIDE the placement's grid draws nothing --
    // and must therefore not claim the placement's layer id either. It used to record the
    // layer id unconditionally, before knowing whether anything would be drawn, which left
    // cells asserting "my pixels live in layer N" for columns that layer never covered.
    // Reflow trusts that claim: it builds its move list from the cell reference alone and
    // hands the source column straight to ImageSlice::CopyLayerCells, which read outside
    // the layer's pixel plane and memmove'd the result into a layer that was then
    // composited and painted -- an attacker-triggerable heap disclosure, since any process
    // writing to the terminal can emit placeholders past the grid and any window resize
    // reflows. Everything here is reachable from a plain escape-sequence stream.
    TEST_METHOD(KittyPlaceholderOutsideGridClaimsNoLayerAcrossReflow)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();

        // A 2x1 virtual grid (red | green), then a long run of bare placeholders. The first
        // two resolve to grid columns 0 and 1; every one after that is outside the grid.
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        std::wstring run;
        for (auto n = 0; n < 40; ++n)
        {
            run += Placeholder();
        }
        _stateMachine->ProcessString(run);
        _stateMachine->ProcessString(L"\x1b[0m");

        const auto& row = buffer.GetRowByOffset(origin.y);
        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        auto sawInsideGrid = false;
        auto sawOutsideGrid = false;
        for (auto x = origin.x; x < buffer.GetSize().Width(); ++x)
        {
            const auto* metadata = row.GetImageCellRef(x);
            if (!metadata)
            {
                continue;
            }
            if (metadata->column < 2)
            {
                sawInsideGrid = true;
                VERIFY_ARE_NOT_EQUAL(0u, metadata->layerId, L"a drawn placeholder records the layer it drew into");
            }
            else
            {
                sawOutsideGrid = true;
                VERIFY_ARE_EQUAL(0u, metadata->layerId, L"a placeholder outside the grid draws nothing, so it must claim no layer");
                VERIFY_ARE_EQUAL(0u, slice->ColumnOwner(x), L"and the layer must genuinely not cover that column");
            }
        }
        VERIFY_IS_TRUE(sawInsideGrid, L"sanity: the first two placeholders resolved inside the grid");
        VERIFY_IS_TRUE(sawOutsideGrid, L"sanity: the run extends past the grid width");

        // Reflowing is what consumed the bad claim. Narrowing forces every one of those
        // cells through the move list. Under ASAN this read past the layer's allocation.
        auto reflowed = std::make_unique<TextBuffer>(til::size{ 7, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);

        for (auto y = 0; y < reflowed->GetSize().Height(); ++y)
        {
            const auto& reflowedRow = reflowed->GetRowByOffset(y);
            const auto* reflowedSlice = DirectImageSlice(*reflowed, y);
            for (auto x = 0; x < reflowed->GetSize().Width(); ++x)
            {
                const auto* metadata = reflowedRow.GetImageCellRef(x);
                if (metadata && metadata->column >= 2)
                {
                    VERIFY_ARE_EQUAL(0u, metadata->layerId, L"the claim must stay absent across reflow");
                    VERIFY_IS_TRUE(reflowedSlice == nullptr || reflowedSlice->ColumnOwner(x) == 0u,
                                   L"no pixels may be carried across for a cell that was never drawn");
                }
            }
        }

        // Only the two real tiles survive; nothing else was invented out of adjacent heap.
        VERIFY_IS_TRUE(BufferContainsColor(*reflowed, 255, 0, 0), L"the red tile survives the reflow");
        VERIFY_IS_TRUE(BufferContainsColor(*reflowed, 0, 255, 0), L"the green tile survives the reflow");
    }

    TEST_METHOD(KittyGraphicsPlaceholderReflowPreservesOverlappingDirectMapping)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const til::point placeholderPosition{ 10, origin.y };

        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,z=-1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(L"\x1b[58:2::0:0:1m");
        buffer.GetCursor().SetPosition(placeholderPosition);
        _stateMachine->ProcessString(Placeholder() + L"\x0305" + L"\x0305");
        const auto virtualLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
        const auto* placeholderSlice = DirectImageSlice(buffer, placeholderPosition.y);
        VERIFY_IS_NOT_NULL(placeholderSlice);
        VERIFY_IS_TRUE(placeholderSlice->Contains(1));
        VERIFY_IS_TRUE(placeholderSlice->ContainsPlacement(virtualLayer));
        buffer.GetCursor().SetPosition(placeholderPosition);
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,z=1,C=1;\x1b\\");
        const auto physicalLayer = _kitty()._placements.at({ 1u, 2u }).layerId;
        buffer.GetCursor().SetPosition(placeholderPosition);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=2,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const auto* sourceSlice = DirectImageSlice(buffer, placeholderPosition.y);
        VERIFY_IS_NOT_NULL(sourceSlice);
        VERIFY_IS_TRUE(sourceSlice->Contains(1));
        VERIFY_IS_TRUE(sourceSlice->Contains(2));
        VERIFY_IS_TRUE(sourceSlice->ContainsPlacement(virtualLayer));
        VERIFY_IS_TRUE(sourceSlice->ContainsPlacement(physicalLayer));

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);

        auto foundPlaceholder = false;
        auto foundOverlappingImage = false;
        auto foundOverlappingPlacement = false;
        for (auto y = 0; y < reflowed->GetSize().Height(); ++y)
        {
            const auto& row = reflowed->GetRowByOffset(y);
            const auto* slice = DirectImageSlice(*reflowed, y);
            foundOverlappingImage |= slice && slice->Contains(2);
            foundOverlappingPlacement |= slice && slice->ContainsPlacement(physicalLayer);
            for (auto x = 0; x < reflowed->GetSize().Width(); ++x)
            {
                if (!row.GetImageCellRef(x))
                {
                    continue;
                }

                foundPlaceholder = true;
                const auto foreground = row.GetAttrByColumn(x).GetForeground();
                VERIFY_IS_TRUE(foreground.IsRgb());
                VERIFY_ARE_EQUAL(RGB(0, 0, 1), foreground.GetRGB());
                VERIFY_IS_NOT_NULL(slice);
                VERIFY_IS_TRUE(slice->Contains(1), L"the placeholder's image follows its reflowed text cell");
                VERIFY_IS_TRUE(slice->ContainsPlacement(virtualLayer), L"the placeholder's exact placement follows its reflowed text cell");
                VERIFY_IS_TRUE(slice->ContainsPlacement(physicalLayer), L"another direct placement follows its own mapped source cell");
                VERIFY_IS_TRUE(slice->Contains(2), L"an unrelated direct layer follows its own mapped source cell");
                const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, x - slice->ColumnOffset(), 0);
                VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbRed);
            }
        }

        VERIFY_IS_TRUE(foundPlaceholder);
        VERIFY_IS_TRUE(foundOverlappingPlacement, L"the overlapping direct placement follows the same exact source-cell mapping");
        VERIFY_IS_TRUE(foundOverlappingImage, L"the unrelated direct layer follows its own source cells");
        VERIFY_ARE_EQUAL(size_t{ 3 }, reflowed->GetImages().Size());
    }

    TEST_METHOD(SixelNewlineOnlyScrollingStreamPrunesStaging)
    {
        _testGetSet->PrepData();
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 4, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, 4, 10 };
        auto& buffer = *_testGetSet->_textBuffer;
        auto& cursor = buffer.GetCursor();
        cursor.SetPosition({ 0, 0 });
        cursor.SetIsVisible(true);
        _stateMachine->ProcessString(L"\x1b[?80l");

        auto handler = _pDispatch->DefineSixelImage(0, DispatchTypes::SixelBackground::Transparent, {});
        VERIFY_IS_TRUE(static_cast<bool>(handler));

        constexpr auto bandCount = 700;
        static_assert(bandCount * 12 > Image::MaximumDimension);
        for (auto line = 0; line < bandCount; ++line)
        {
            VERIFY_IS_TRUE(handler(L'-'), L"a newline-only scrolling stream must not abort");
        }

        const auto& parser = *_pDispatch->_sixelParser;
        VERIFY_ARE_EQUAL(til::CoordType{ 0 }, parser._imageWidth);
        VERIFY_IS_TRUE(buffer.GetImages().Empty(), L"newlines without sixel values must not publish placements");
        VERIFY_IS_TRUE(parser._imageBuffer.size() <=
                           static_cast<size_t>(Image::MaximumDimension) * parser._imageMaxWidth,
                       L"scrolled-off newline-only staging rows must be pruned");
        VERIFY_IS_TRUE(parser._textMargins.top > 0, L"the long stream must scroll the viewport");
        VERIFY_IS_TRUE(parser._imageOriginCell.y > 0, L"staging origin must advance when scrolled rows are pruned");
        VERIFY_IS_TRUE(parser._imageOriginCell.y <= parser._textMargins.top);

        VERIFY_IS_TRUE(handler(L'\x1b'));
        VERIFY_IS_TRUE(cursor.IsVisible(), L"a completed newline-only sequence must restore cursor visibility");
        VERIFY_ARE_EQUAL(_testGetSet->_viewport.bottom, cursor.GetPosition().y, L"the cursor must remain aligned with the next sixel row after scrolling");
    }

    TEST_METHOD(SixelDisplayModeBeyondMaximumSurfaceHeightUsesTiles)
    {
        _testGetSet->PrepData();
        constexpr auto pageRows = 411;
        constexpr auto finalBandTop = 684 * 12;
        static_assert(pageRows * 20 > Image::MaximumDimension);
        static_assert(finalBandTop > Image::MaximumDimension);
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 4, pageRows }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, 4, pageRows };
        auto& buffer = *_testGetSet->_textBuffer;
        auto& cursor = buffer.GetCursor();
        cursor.SetPosition({ 0, 0 });
        cursor.SetIsVisible(true);
        _stateMachine->ProcessString(L"\x1b[?80h");

        auto handler = _pDispatch->DefineSixelImage(0, DispatchTypes::SixelBackground::Transparent, {});
        VERIFY_IS_TRUE(static_cast<bool>(handler));
        const auto send = [&](const std::wstring_view text) {
            for (const auto ch : text)
            {
                VERIFY_IS_TRUE(handler(ch), L"the large display-mode image must not abort");
            }
        };

        send(L"#0;2;100;0;0");
        for (auto band = 0; band < 684; ++band)
        {
            send(L"~-");
        }
        send(L"#1;2;0;0;100~");
        _pDispatch->_sixelParser->_maybeFlushImageBuffer(false, true);

        const auto& parser = *_pDispatch->_sixelParser;
        const auto stagingHeight = parser._imageBuffer.size() / gsl::narrow<size_t>(parser._imageMaxWidth);
        VERIFY_IS_TRUE(stagingHeight > Image::MaximumDimension,
                       L"parser staging must not inherit the renderer surface-height limit");
        VERIFY_IS_TRUE(parser._imageBuffer.size() <= SixelParser::MAX_STAGING_PIXELS);
        VERIFY_ARE_EQUAL(pageRows, CountImageRows(buffer));
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 0, 0, 255), L"content beyond 8192 device pixels must reach the final page row");
        VERIFY_IS_TRUE(std::ranges::all_of(buffer.GetImages().All(), [](const auto& placement) {
            const auto size = placement.Surface().PixelSize();
            return size.width <= Image::MaximumDimension && size.height <= Image::MaximumDimension;
        }));

        send(L"#0;2;0;100;0$");
        _pDispatch->_sixelParser->_maybeFlushImageBuffer(false, true);
        VERIFY_IS_FALSE(BufferContainsColor(buffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 0, 255, 0),
                       L"palette redefinition must refresh rows already committed by an incremental flush");

        VERIFY_IS_TRUE(handler(L'\x1b'));
        VERIFY_IS_TRUE(cursor.IsVisible());
        VERIFY_IS_TRUE(parser._imageBuffer.empty());
    }

    TEST_METHOD(SixelOpaqueBackgroundBeyondMaximumSurfaceHeightUsesTiles)
    {
        _testGetSet->PrepData();
        constexpr auto pageRows = 411;
        static_assert(pageRows * 20 > Image::MaximumDimension);
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ 4, pageRows }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, 4, pageRows };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 0, 0 });

        _stateMachine->ProcessString(L"\x1bPq#1;2;100;0;0~\x1b\\");

        VERIFY_ARE_EQUAL(pageRows, CountImageRows(buffer));
        const auto finalRow = DirectImageSlice(buffer, pageRows - 1);
        VERIFY_IS_NOT_NULL(finalRow);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(finalRow, 0, 0).rgbReserved, L"background initialization must remain opaque beyond one renderer surface height");
        VERIFY_IS_TRUE(std::ranges::all_of(buffer.GetImages().All(), [](const auto& placement) {
            const auto size = placement.Surface().PixelSize();
            return size.width <= Image::MaximumDimension && size.height <= Image::MaximumDimension;
        }));
        VERIFY_IS_TRUE(_pDispatch->_sixelParser->_imageBuffer.empty());
    }

    TEST_METHOD(SixelWideRepeatBeyondMaximumSurfaceWidthUsesTiles)
    {
        _testGetSet->PrepData();
        constexpr auto pageColumns = 821;
        constexpr auto repeatedPixels = 8201;
        static_assert(pageColumns * 10 > Image::MaximumDimension);
        static_assert(repeatedPixels > Image::MaximumDimension);
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ pageColumns, 4 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, pageColumns, 4 };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 0, 0 });

        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0!8201~$#1;2;0;0;100!8200?~\x1b\\");

        const auto placements = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 2 }, placements.size(), L"wide Sixel output must split at renderer-safe tile boundaries");
        VERIFY_IS_TRUE(std::ranges::all_of(placements, [](const auto& placement) {
            const auto size = placement.Surface().PixelSize();
            return placement.Identity().protocol == ImagePlacement::Key::Protocol::Sixel &&
                   size.width <= Image::MaximumDimension &&
                   size.height <= Image::MaximumDimension;
        }));

        const auto slice = DirectImageSlice(buffer, 0);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(pageColumns * 10, slice->PixelWidth());
        VERIFY_IS_TRUE(SlicePixelIs(slice, 0, 0, 255, 0, 0));
        VERIFY_IS_TRUE(SlicePixelIs(slice, 8200, 0, 0, 0, 255),
                       L"a transparent overlay beyond the first 8192 pixels must reach the second tile");
        VERIFY_IS_TRUE(_pDispatch->_sixelParser->_imageBuffer.empty());
    }

    TEST_METHOD(SixelOpaqueBackgroundBeyondMaximumSurfaceWidthUsesTiles)
    {
        _testGetSet->PrepData();
        constexpr auto pageColumns = 821;
        static_assert(pageColumns * 10 > Image::MaximumDimension);
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ pageColumns, 4 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, pageColumns, 4 };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 0, 0 });

        _stateMachine->ProcessString(L"\x1bPq\"1;1;8210;20#1;2;100;0;0~\x1b\\");

        const auto placements = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 2 }, placements.size());
        VERIFY_IS_TRUE(std::ranges::all_of(placements, [](const auto& placement) {
            return placement.Surface().PixelSize().width <= Image::MaximumDimension;
        }));
        const auto slice = DirectImageSlice(buffer, 0);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(pageColumns * 10, slice->PixelWidth());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(slice, 8209, 0).rgbReserved, L"opaque raster initialization must cover the second horizontal tile");
        VERIFY_IS_TRUE(_pDispatch->_sixelParser->_imageBuffer.empty());
    }

    TEST_METHOD(SixelStagingBudgetFailureReleasesParserState)
    {
        _testGetSet->PrepData();
        constexpr auto pageColumns = 821;
        constexpr auto pageRows = 411;
        _testGetSet->_textBuffer = std::make_unique<TextBuffer>(til::size{ pageColumns, pageRows }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        _testGetSet->_viewport = { 0, 0, pageColumns, pageRows };
        auto& buffer = *_testGetSet->_textBuffer;
        auto& cursor = buffer.GetCursor();
        cursor.SetPosition({ 0, 0 });
        cursor.SetIsVisible(true);

        auto handler = _pDispatch->DefineSixelImage(0, DispatchTypes::SixelBackground::Transparent, {});
        VERIFY_IS_TRUE(static_cast<bool>(handler));
        for (const auto ch : std::wstring_view{ L"\"9999;1" })
        {
            VERIFY_IS_TRUE(handler(ch));
        }
        VERIFY_IS_FALSE(handler(L'#'), L"a single raster row larger than the fixed staging budget must be rejected");

        const auto& parser = *_pDispatch->_sixelParser;
        VERIFY_IS_TRUE(parser._imageBuffer.empty());
        VERIFY_IS_TRUE(parser._activeTiles.empty());
        VERIFY_IS_TRUE(buffer.GetImages().Empty());
        VERIFY_IS_TRUE(cursor.IsVisible(), L"staging failure must restore cursor visibility");
    }

    TEST_METHOD(SixelFinalizationReleasesParserSurface)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~\x1b\\");

        std::weak_ptr<Image> surface = buffer.GetImages().All().front().SurfacePointer();
        buffer.GetMutableImages().Clear();
        VERIFY_IS_TRUE(buffer.GetImages().All().empty());
        VERIFY_IS_TRUE(surface.expired(), L"completed output must be owned by placements, not retained by the parser");
    }

    TEST_METHOD(KittyGraphicsAnonymousTransmitIsSilent)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,f=24,s=1,v=1;AAAA\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An anonymous transmit should not produce a response.");
    }

    TEST_METHOD(KittyGraphicsQuietModeSuppressesAck)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Gi=1,a=t,q=1,f=24,s=1,v=1;AAAA\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"q=1 should suppress the success acknowledgement.");
    }

    TEST_METHOD(KittyGraphicsProtocolErrors)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"DataSource", L"Export:KittyGraphicsErrorDataSource")
        END_TEST_METHOD_PROPERTIES()

        size_t i{};
        TestData::TryGetValue(L"index", i);
        const auto& tc = kittyErrorCases[i];
        Log::Comment(NoThrowString().Format(L"[%zu] %.*s", i, static_cast<int>(tc.name.size()), tc.name.data()));

        _testGetSet->PrepData();
        _stateMachine->ProcessString(tc.input);
        _testGetSet->ValidateInputEvent(tc.expected);
    }

    TEST_METHOD(KittyGraphicsAccepted)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"DataSource", L"Export:KittyGraphicsAcceptedDataSource")
        END_TEST_METHOD_PROPERTIES()

        size_t i{};
        TestData::TryGetValue(L"index", i);
        const auto& tc = kittyAcceptedCases[i];
        Log::Comment(NoThrowString().Format(L"[%zu] %.*s", i, static_cast<int>(tc.name.size()), tc.name.data()));

        _testGetSet->PrepData();
        _stateMachine->ProcessString(tc.input);
        _testGetSet->ValidateInputEvent(tc.expected);
    }

    TEST_METHOD(KittyGraphicsDeleteByIdPreservesOthers)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=8,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=8;\x1b\\");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=8;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=8;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=9;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=9;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsDeleteLowercaseKeepsImageData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // display red
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_textBuffer->GetImages().Size());
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // lowercase: keep the image data
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"lowercase delete still erases on-screen pixels");
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetImages().Empty());
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\"); // image data survived -> OK, not ENOENT
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        VERIFY_ARE_EQUAL(size_t{ 1 }, _testGetSet->_textBuffer->GetImages().Size());
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
    }

    TEST_METHOD(KittyGraphicsDeleteAllHonorsCase)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=8,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(8));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(9));

        _stateMachine->ProcessString(L"\x1b_Ga=p,i=8,C=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=9,C=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=A;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(8));
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(9));
    }

    TEST_METHOD(KittyGraphicsDeleteAllUppercaseFreesOnlyPlacedImages)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1;AAD/\x1b\\");
        buffer.GetCursor().SetPosition({ 1, page.Top() });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        buffer.GetCursor().SetPosition({ 3, page.Top() });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,C=1;\x1b\\");
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD) * 3, _kitty()._totalRetainedBytes);

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=A;\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._images.count(1));
        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._images.count(2));
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._images.count(3), L"unplaced image data is outside the d=A target set");
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._retainedBytes());
        VERIFY_IS_TRUE(_kitty()._placements.empty());
        VERIFY_IS_TRUE(_kitty()._anonymousPlacements.empty());

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=3,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=3;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsQuietTwoSuppressesErrors)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=77,q=2;\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"q=2 should suppress error responses.");
    }

    // A virtual (U=1) placement that is also relative (P=) is a contradiction between two
    // control keys, and it has to be settled before the image is stored. Registering first
    // and failing afterwards replaced whatever was already at that id -- and could evict a
    // different image to make room -- on behalf of a command that then reported EINVAL.
    TEST_METHOD(KittyGraphicsVirtualRelativeRejectionLeavesRegistryIntact)
    {
        _testGetSet->PrepData();
        // A parent placement for P=/Q= to name, and the image the rejected command targets.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=7,f=24,s=1,v=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=7;OK\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=8,f=24,s=1,v=1;AP8A\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,p=8;OK\x1b\\");

        auto& kitty = _kitty();
        const auto images = kitty._images.size();
        const auto order = kitty._imageOrder;
        const auto numbers = kitty._imageNumbers;
        const auto bytes = kitty._totalRetainedBytes;
        const auto placements = kitty._placements.size();
        const auto anonymous = kitty._anonymousPlacements.size();
        const auto virtualIds = kitty._virtualIds.size();
        const auto storedPixels = kitty._images.at(2).pixels;

        // Re-transmitting id 2 with a 2x2 image would replace the 1x1 image already stored
        // there -- so if anything below has changed, the rejected command still mutated.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=8,U=1,P=1,Q=7,f=24,s=2,v=2;AQIDBAUGBwgJCgsM\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,p=8;EINVAL:virtual placements cannot be relative\x1b\\");

        VERIFY_ARE_EQUAL(images, kitty._images.size(), L"no image may be added or evicted.");
        VERIFY_IS_TRUE(order == kitty._imageOrder, L"the eviction order must be untouched.");
        VERIFY_IS_TRUE(numbers == kitty._imageNumbers, L"the number -> id map must be untouched.");
        VERIFY_ARE_EQUAL(bytes, kitty._totalRetainedBytes, L"the byte accounting must be untouched.");
        VERIFY_ARE_EQUAL(placements, kitty._placements.size(), L"no placement may be added or replaced.");
        VERIFY_ARE_EQUAL(anonymous, kitty._anonymousPlacements.size(), L"no anonymous placement may be added.");
        VERIFY_ARE_EQUAL(virtualIds, kitty._virtualIds.size(), L"the rejected U=1 must not store a virtual grid.");
        VERIFY_IS_TRUE(storedPixels == kitty._images.at(2).pixels, L"image 2 must still hold the pixels transmitted before the rejected command.");
        VERIFY_ARE_EQUAL(static_cast<uint32_t>(1), kitty._images.at(2).width, L"image 2 must not have been replaced by the 2x2 image.");

        // And it still displays from what was actually stored.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;OK\x1b\\");
    }

    // The same rejection on a transmit-only (a=t) command, where the id is auto-assigned
    // from an image number: nothing is registered, so no id is minted or reported either.
    TEST_METHOD(KittyGraphicsVirtualRelativeRejectionAssignsNoId)
    {
        _testGetSet->PrepData();
        auto& kitty = _kitty();
        const auto nextId = kitty._nextImageId;

        _stateMachine->ProcessString(L"\x1b_Ga=t,I=5,U=1,P=1,f=24,s=1,v=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_GI=5;EINVAL:virtual placements cannot be relative\x1b\\");
        VERIFY_IS_TRUE(kitty._images.empty(), L"nothing may be registered.");
        VERIFY_ARE_EQUAL(nextId, kitty._nextImageId, L"no id may be consumed for a command that stored nothing.");
    }

    TEST_METHOD(KittyGraphicsChunkedTransmitAssembles)
    {
        _testGetSet->PrepData();
        // First chunk carries the control + half the base64; it must not respond.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=6,f=24,s=2,v=2,m=1;AAAAAAAA\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An intermediate chunk should not respond.");
        // Final chunk (m=0) completes 12 bytes == 2*2*3 and is acknowledged.
        _stateMachine->ProcessString(L"\x1b_Gm=0;AAAAAAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=6;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsHardResetClearsChunk)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=100,m=1;AAAA\x1b\\");
        _pDispatch->HardReset(true);
        _testGetSet->_response.clear();
        // After RIS the pending transfer is gone, so this is a fresh single command.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=10,f=100;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=10;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsTransmitAndDisplayRendersPixels)
    {
        _testGetSet->PrepData();
        // "/wAA/w==" decodes to RGBA {255,0,0,255} (opaque red).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=32,s=1,v=1;/wAA/w==\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"a=T should place an image slice in the buffer.");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0), L"The placed image should contain the red pixel.");
        VERIFY_ARE_EQUAL(1, CountImageRows(buffer));
    }

    TEST_METHOD(KittyGraphicsPutDisplaysStoredImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=32,s=1,v=1;/wAA/w==\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer)); // a=t must not display
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"a=p should display the stored image.");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsRgbImageDisplays)
    {
        _testGetSet->PrepData();
        // "/wAA" decodes to RGB {255,0,0}.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,f=24,s=1,v=1;/wAA\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsRgbaChannelOrderExact)
    {
        _testGetSet->PrepData();
        // "ChQe/w==" decodes to RGBA {10,20,30,255}.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=32,s=1,v=1;ChQe/w==\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        const auto px = slice->Pixels(ImageSlice::RenderPosition::AboveText)[0];
        VERIFY_ARE_EQUAL(10, static_cast<int>(px.rgbRed));
        VERIFY_ARE_EQUAL(20, static_cast<int>(px.rgbGreen));
        VERIFY_ARE_EQUAL(30, static_cast<int>(px.rgbBlue));
        VERIFY_ARE_EQUAL(255, static_cast<int>(px.rgbReserved));
    }

    TEST_METHOD(KittyGraphicsPremultipliedAlpha)
    {
        _testGetSet->PrepData();
        // "/wAAgA==" decodes to RGBA {255,0,0,128}.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=32,s=1,v=1;/wAAgA==\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        const auto px = slice->Pixels(ImageSlice::RenderPosition::AboveText)[0];
        VERIFY_ARE_EQUAL(128, static_cast<int>(px.rgbRed));
        VERIFY_ARE_EQUAL(0, static_cast<int>(px.rgbGreen));
        VERIFY_ARE_EQUAL(0, static_cast<int>(px.rgbBlue));
        VERIFY_ARE_EQUAL(128, static_cast<int>(px.rgbReserved));
    }

    TEST_METHOD(KittyGraphicsRetransmitReplacesPixels)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=32,s=1,v=1;/wAA/w==\x1b\\"); // red
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=32,s=1,v=1;AP8A/w==\x1b\\"); // green
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 255, 0));
        VERIFY_IS_FALSE(SliceContainsColor(slice, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsPngTransmitAndDisplay)
    {
        _testGetSet->PrepData();
        // The mock host decodes any non-empty data to a 2x2 opaque blue image.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"a PNG a=T should render the host-decoded image.");
        VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 0, 255)); // blue
        VERIFY_ARE_EQUAL(1, CountImageRows(buffer)); // 2px tall => 1 row
    }

    TEST_METHOD(KittyGraphicsPngDecodeFailureIsError)
    {
        _testGetSet->PrepData();
        _testGetSet->_decodeImageSucceeds = false;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;EBADPNG:could not decode image\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
        // The failed image must not be registered (no phantom entry).
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\");
    }

    TEST_METHOD(KittyGraphicsPngIgnoresClientSizeUsesHostDims)
    {
        _testGetSet->PrepData();
        // Client claims 25x40 (would be 3 columns, 2 rows); host decodes 2x2
        // (1 column, 1 row). The render must reflect the host's 2x2.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=100,s=25,v=40;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(10, slice->PixelWidth()); // 1 cell (host 2px), not 30 (client 25px)
        VERIFY_ARE_EQUAL(1, CountImageRows(buffer)); // host 2px => 1 row, not client 40px => 2
    }

    TEST_METHOD(KittyGraphicsPngInconsistentDecodeRejected)
    {
        _testGetSet->PrepData();
        _testGetSet->_decodeImageMismatched = true; // returns 3 pixels for a 2x2 size
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;EBADPNG:could not decode image\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
    }

    TEST_METHOD(KittyGraphicsPngQueryValidatesWithoutSideEffects)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,I=7,f=24,s=1,v=1;/wAA\x1b\\");

        auto& kitty = _kitty();
        const auto nextImageId = kitty._nextImageId;
        const auto nextLayerId = kitty._nextLayerId;
        const auto totalRetainedBytes = kitty._totalRetainedBytes;
        const auto imageCount = kitty._images.size();
        const auto imageNumbers = kitty._imageNumbers;
        const auto imageOrder = kitty._imageOrder;
        const auto cursorPosition = _testGetSet->_textBuffer->GetCursor().GetPosition();
        const auto placementCount = _testGetSet->_textBuffer->GetImages().Size();
        const auto placementRevision = _testGetSet->_textBuffer->GetImages().Revision();

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=q,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_G;OK\x1b\\");

        _testGetSet->_decodeImageSucceeds = false;
        _stateMachine->ProcessString(L"\x1b_Ga=q,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_G;EBADPNG:could not decode image\x1b\\");

        VERIFY_ARE_EQUAL(2, _testGetSet->_decodeImageCallCount);
        VERIFY_ARE_EQUAL(nextImageId, kitty._nextImageId);
        VERIFY_ARE_EQUAL(nextLayerId, kitty._nextLayerId);
        VERIFY_ARE_EQUAL(totalRetainedBytes, kitty._totalRetainedBytes);
        VERIFY_ARE_EQUAL(imageCount, kitty._images.size());
        VERIFY_IS_TRUE(imageNumbers == kitty._imageNumbers);
        VERIFY_IS_TRUE(imageOrder == kitty._imageOrder);
        VERIFY_ARE_EQUAL(cursorPosition, _testGetSet->_textBuffer->GetCursor().GetPosition());
        VERIFY_ARE_EQUAL(placementCount, _testGetSet->_textBuffer->GetImages().Size());
        VERIFY_ARE_EQUAL(placementRevision, _testGetSet->_textBuffer->GetImages().Revision());
    }

    TEST_METHOD(KittyGraphicsUsesHostCellSize)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 5, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=32,s=1,v=1;/wAA/w==\x1b\\");
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL((til::size{ 5, 10 }), slice->CellSize()); // host cell, not {10,20}
        VERIFY_ARE_EQUAL(5, slice->PixelWidth()); // 1 cell * 5px
    }

    TEST_METHOD(KittyGraphicsPutByNumberDisplays)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=32,s=1,v=1;/wAA/w==\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,I=7;\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsTransmitByNumberNewIdEachTime)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,I=7;OK\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,I=7;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsDuplicateNumberPromotesPreviousAfterDelete)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=32,s=1,v=1;/wAA/w==\x1b\\"); // red, id 1
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=32,s=1,v=1;AP8A/w==\x1b\\"); // green, id 2
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=2;\x1b\\");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,I=7;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_GI=7;OK\x1b\\");

        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
        VERIFY_IS_FALSE(SliceContainsColor(slice, 0, 255, 0));
    }

    TEST_METHOD(KittyGraphicsDeleteByNumber)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=8,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=N,I=7;\x1b\\");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,I=7;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_GI=7;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,I=8;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_GI=8;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsHardResetClearsRegistry)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=5,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;OK\x1b\\");
        _pDispatch->HardReset(true);
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=5;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;ENOENT:image not found\x1b\\");
    }

    TEST_METHOD(KittyGraphicsZlibTransmitDecodes)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=13,f=24,s=2,v=2,o=z;eNpjZGJmYWVj5+Dk4uYBAAF4AE8=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=13;OK\x1b\\");

        // Round-trip proof: the stored image must hold the EXACT inflated pixels, not merely
        // a correctly-sized buffer. The payload inflates to [1..12] = four f=24 pixels
        // (1,2,3)(4,5,6)(7,8,9)(10,11,12); f=24 sets reserved (alpha) to 255.
        const auto it = _kitty()._images.find(13);
        VERIFY_IS_TRUE(it != _kitty()._images.end(), L"the o=z transmit must store an image under id 13.");
        VERIFY_ARE_EQUAL(2u, it->second.width);
        VERIFY_ARE_EQUAL(2u, it->second.height);
        VERIFY_ARE_EQUAL(static_cast<size_t>(4), it->second.pixels->size());
        const BYTE expected[4][3]{ { 1, 2, 3 }, { 4, 5, 6 }, { 7, 8, 9 }, { 10, 11, 12 } };
        for (size_t i = 0; i < 4; ++i)
        {
            VERIFY_ARE_EQUAL(static_cast<int>(expected[i][0]), static_cast<int>((*it->second.pixels)[i].rgbRed));
            VERIFY_ARE_EQUAL(static_cast<int>(expected[i][1]), static_cast<int>((*it->second.pixels)[i].rgbGreen));
            VERIFY_ARE_EQUAL(static_cast<int>(expected[i][2]), static_cast<int>((*it->second.pixels)[i].rgbBlue));
            VERIFY_ARE_EQUAL(255, static_cast<int>((*it->second.pixels)[i].rgbReserved));
        }
    }

    TEST_METHOD(KittyInflateZlibRoundTripsCompressed)
    {
        // zlib.deflateSync(Buffer.alloc(64, 0xAB)) -- inflates to 64 bytes of 0xAB.
        const std::vector<uint8_t> cAB{ 0x78, 0xda, 0x5b, 0xbd, 0x9a, 0x32, 0x00, 0x00, 0x6d, 0xeb, 0x2a, 0xc1 };
        std::vector<uint8_t> out;
        VERIFY_IS_TRUE(KittyParser::_inflateZlib(cAB, out, 32 * 1024 * 1024));
        VERIFY_ARE_EQUAL(64u, out.size());
        for (const auto b : out)
        {
            VERIFY_ARE_EQUAL(0xABu, static_cast<unsigned>(b));
        }

        // zlib.deflateSync([1..12]) -- inflates back to the 1..12 ramp.
        const std::vector<uint8_t> c12{ 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0x4f };
        const std::vector<uint8_t> ramp{ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        out.clear();
        VERIFY_IS_TRUE(KittyParser::_inflateZlib(c12, out, 32 * 1024 * 1024));
        VERIFY_ARE_EQUAL(ramp.size(), out.size());
        VERIFY_IS_TRUE(std::equal(out.begin(), out.end(), ramp.begin()));
    }

    TEST_METHOD(KittyInflateZlibEnforcesCap)
    {
        const std::vector<uint8_t> cAB{ 0x78, 0xda, 0x5b, 0xbd, 0x9a, 0x32, 0x00, 0x00, 0x6d, 0xeb, 0x2a, 0xc1 };
        std::vector<uint8_t> out;
        VERIFY_IS_FALSE(KittyParser::_inflateZlib(cAB, out, 32)); // 64 > 32 -> reject
        VERIFY_IS_TRUE(out.empty());
        VERIFY_IS_TRUE(KittyParser::_inflateZlib(cAB, out, 64)); // 64 <= 64 -> accept
        VERIFY_ARE_EQUAL(64u, out.size());
    }

    TEST_METHOD(KittyInflateZlibRejectsMalformed)
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"DataSource", L"Export:KittyInflateRejectDataSource")
        END_TEST_METHOD_PROPERTIES()

        size_t i{};
        TestData::TryGetValue(L"index", i);
        const auto& tc = kittyInflateRejectCases[i];
        Log::Comment(NoThrowString().Format(L"[%zu] %.*s", i, static_cast<int>(tc.name.size()), tc.name.data()));

        std::vector<uint8_t> out;
        VERIFY_IS_FALSE(KittyParser::_inflateZlib(tc.bytes, out, 32 * 1024 * 1024));
    }

    TEST_METHOD(KittyGraphicsZlibChunkedTransmitDecodes)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=15,f=24,s=2,v=2,o=z,m=1;eNpjZGJm\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An intermediate chunk should not respond.");
        _stateMachine->ProcessString(L"\x1b_Gm=0;YWVj5+Dk4uYBAAF4AE8=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=15;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsZlibPngTransmitDecodes)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=14,f=100,o=z;eJzrDPBz5+UCAAb9AYY=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=14;OK\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_decodeImageCallCount > 0, L"o=z + f=100 must reach the host PNG decoder.");
    }

    TEST_METHOD(KittyGraphicsZlibWrongInflatedSizeIsEinval)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=21,f=24,s=3,v=2,o=z;eNpjZGJmYWVj5+Dk4uYBAAF4AE8=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=21;EINVAL:payload size mismatch\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(21), L"a size-mismatched o=z payload must not store an image.");
    }

    TEST_METHOD(KittyGraphicsZlibF32TransmitDecodes)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=22,f=32,s=4,v=4,o=z;eNpbvZoyAABt6yrB\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=22;OK\x1b\\");
        const auto it = _kitty()._images.find(22);
        VERIFY_IS_TRUE(it != _kitty()._images.end(), L"the o=z f=32 transmit must store an image under id 22.");
        VERIFY_ARE_EQUAL(4u, it->second.width);
        VERIFY_ARE_EQUAL(4u, it->second.height);
        VERIFY_ARE_EQUAL(static_cast<size_t>(16), it->second.pixels->size());
        for (const auto& p : *it->second.pixels)
        {
            VERIFY_ARE_EQUAL(114, static_cast<int>(p.rgbRed));
            VERIFY_ARE_EQUAL(114, static_cast<int>(p.rgbGreen));
            VERIFY_ARE_EQUAL(114, static_cast<int>(p.rgbBlue));
            VERIFY_ARE_EQUAL(0xAB, static_cast<int>(p.rgbReserved));
        }
    }

    TEST_METHOD(KittyGraphicsRegistryEvictsOldest)
    {
        _testGetSet->PrepData();
        for (auto i = 1; i <= 4097; ++i)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=" + std::to_wstring(i) + L",f=24,s=1,v=1;AAAA\x1b\\");
        }
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=4097;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=4097;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsRetransmitMovesToBackOfEviction)
    {
        _testGetSet->PrepData();
        for (auto i = 1; i <= 4096; ++i)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=" + std::to_wstring(i) + L",f=24,s=1,v=1;AAAA\x1b\\");
        }
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;AAAA\x1b\\"); // re-transmit -> moves id 1 to back
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=4097,f=24,s=1,v=1;AAAA\x1b\\"); // over cap -> evicts the new front (id 2)
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\"); // survived
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\"); // evicted
    }

    TEST_METHOD(KittyGraphicsRegistryEvictsUnplacedBeforePlaced)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;AAAA\x1b\\");
        for (auto i = 2; i <= 4096; ++i)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=" + std::to_wstring(i) + L",f=24,s=1,v=1;AAAA\x1b\\");
        }

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=4097,f=24,s=1,v=1;AAAA\x1b\\");
        VERIFY_IS_TRUE(_kitty()._images.contains(1u), L"a visible image must survive while an unplaced image can be evicted");
        VERIFY_IS_FALSE(_kitty()._images.contains(2u), L"the least-recently used unplaced image should be evicted");
        VERIFY_IS_TRUE(_kitty()._images.contains(4097u));
    }

    TEST_METHOD(KittyGraphicsSuccessfulPutRefreshesEvictionRecency)
    {
        _testGetSet->PrepData();
        for (auto i = 1; i <= 4096; ++i)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=" + std::to_wstring(i) + L",f=24,s=1,v=1;AAAA\x1b\\");
        }
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=4097,f=24,s=1,v=1;AAAA\x1b\\");
        VERIFY_IS_TRUE(_kitty()._images.contains(1u), L"a successfully used image should become most recently used");
        VERIFY_IS_FALSE(_kitty()._images.contains(2u), L"the next-oldest image should be evicted after the recency refresh");
        VERIFY_IS_TRUE(_kitty()._images.contains(4097u));
    }

    TEST_METHOD(KittyGraphicsLocalMediaAreOffByDefault)
    {
        const std::pair<std::wstring_view, std::wstring_view> cases[]{
            { L"\x1b_Ga=t,i=30,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\", L"\x1b_Gi=30;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=t,i=31,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\", L"\x1b_Gi=31;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=t,i=32,f=24,s=1,v=1,t=s;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\", L"\x1b_Gi=32;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=T,i=33,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\", L"\x1b_Gi=33;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=q,i=34,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\", L"\x1b_Gi=34;EINVAL:unsupported transmission medium\x1b\\" },
            // The refusal is indistinguishable from a medium the protocol has never heard of.
            { L"\x1b_Ga=t,i=35,f=24,s=1,v=1,t=x;AAAA\x1b\\", L"\x1b_Gi=35;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=t,i=38,f=24,s=1,v=1,t=f,m=1;L3Rtc\x1b\\", L"\x1b_Gi=38;EINVAL:unsupported transmission medium\x1b\\" },
            { L"\x1b_Ga=t,i=39,f=24,s=1,v=1,t=x,m=1;AAAA\x1b\\", L"\x1b_Gi=39;EINVAL:unsupported transmission medium\x1b\\" },
        };

        for (const auto& [sequence, expected] : cases)
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(sequence);
            _testGetSet->ValidateInputEvent(expected.data());
            VERIFY_ARE_EQUAL(0, _testGetSet->_readLocalFileCallCount, L"a gated medium must never reach the host file read.");
            VERIFY_ARE_EQUAL(0, _testGetSet->_readSharedMemoryCallCount, L"a gated medium must never reach the host shared memory read.");
            VERIFY_IS_FALSE(_testGetSet->_lastKittyFileDeleteAfter, L"a gated t=t must never ask for a deletion.");
            VERIFY_ARE_EQUAL(0, _testGetSet->_deleteLocalFileCallCount, L"a gated t=t must never delete.");
            VERIFY_IS_TRUE(_kitty()._images.empty(), L"a gated medium must not register an image.");
            VERIFY_IS_FALSE(_kitty()._chunkActive, L"a gated medium must not retain chunk state.");
            VERIFY_IS_TRUE(_kitty()._chunkPayload.empty(), L"a gated medium must not retain payload bytes.");
        }
    }

    TEST_METHOD(KittyGraphicsInlineMediaUnaffectedByLocalMediaGate)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=36,f=24,s=1,v=1,t=d;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=36;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(36));

        // An omitted t= is t=d, and the inline error codes are untouched by the gate.
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=37,f=24,s=2,v=2;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=37;EINVAL:payload size mismatch\x1b\\");
    }

    TEST_METHOD(KittyGraphicsByteAccounting)
    {
        _testGetSet->PrepData();
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._totalRetainedBytes);
        // 2x2 RGBA = 4 px stored as 4 RGBQUAD = 16 bytes.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=32,s=2,v=2;AAAAAAAAAAAAAAAAAAAAAA==\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(16), _kitty()._totalRetainedBytes);
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=32,s=2,v=2;AAAAAAAAAAAAAAAAAAAAAA==\x1b\\"); // replace
        VERIFY_ARE_EQUAL(static_cast<size_t>(16), _kitty()._totalRetainedBytes);
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\"); // delete frees bytes
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._totalRetainedBytes);
    }

    TEST_METHOD(KittyGraphicsNewTransferResetsOrphanedChunk)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=2,m=1;/wAA\x1b\\"); // orphaned (no m=0)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1;AP8A\x1b\\"); // fresh transfer
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;OK\x1b\\"); // id 2 registered cleanly
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\"); // id 1 discarded
    }

    TEST_METHOD(KittyGraphicsChunkedContinuationQuietDoesNotDropTransfer)
    {
        _testGetSet->PrepData();
        // Three chunks of "AAAA" (3 bytes each) assemble 9 bytes == 3*1*3 for f=24.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=42,f=24,s=3,v=1,m=1;AAAA\x1b\\"); // first chunk
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An intermediate chunk must not respond.");
        _stateMachine->ProcessString(L"\x1b_Gm=1;AAAA\x1b\\"); // middle continuation chunk
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An intermediate chunk must not respond.");
        // Final continuation chunk carries q=2: the transfer must complete (not drop),
        // storing the image, and q=2 must suppress the acknowledgement.
        _stateMachine->ProcessString(L"\x1b_Gm=0,q=2;AAAA\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"q=2 on the final chunk must suppress the ack.");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(42), L"The chunked image must be stored, not dropped.");
    }

    TEST_METHOD(KittyGraphicsCanAbortClearsChunkState)
    {
        _testGetSet->PrepData();
        // First chunk completes normally (ESC), leaving a transfer in progress with
        // exactly 3 pending bytes ("AAAA") that would satisfy s=1,v=1,f=24.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=90,f=24,s=1,v=1,m=1;AAAA\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"An intermediate chunk must not respond.");
        VERIFY_IS_TRUE(_kitty()._chunkActive, L"The first chunk should leave a transfer active.");

        // A continuation chunk is aborted mid-APC by a CAN; its payload must be
        // dropped AND the pending transfer discarded.
        _stateMachine->ProcessString(L"\x1b_Gm=1;BBBB\x18");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"CAN must abort without an acknowledgement.");
        VERIFY_IS_FALSE(_kitty()._chunkActive, L"CAN must clear the pending chunk state.");

        // A later bare "m=0" must NOT finalize the aborted transfer. Because the chunk
        // state was cleared it is treated as a fresh (and here, incomplete) command, so
        // no stale image id 90 is ever stored.
        _stateMachine->ProcessString(L"\x1b_Gm=0;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(90), L"The aborted transfer must not have been finalized.");

        // A normal (unaborted) chunked transfer must still assemble and store.
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=92,f=24,s=2,v=1,m=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Gm=0;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=92;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(92), L"A normal chunked transfer must still work.");
    }

    TEST_METHOD(KittyGraphicsBufferSwitchDiscardsAnInProgressChunkedTransfer)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=1,v=1,m=1;/w\x1b\\");
        VERIFY_IS_TRUE(_kitty()._chunkActive, L"sanity: a transfer is in progress");

        _stateMachine->ProcessString(L"\x1b[?1049h");
        VERIFY_IS_FALSE(_kitty()._chunkActive, L"entering the alt buffer discards it");

        // The continuation that would have completed it must now do nothing at all.
        _stateMachine->ProcessString(L"\x1b_Gm=0;AAA=\x1b\\");
        VERIFY_IS_FALSE(_kitty()._images.contains(9u), L"the orphaned continuation must not produce an image");

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=1,v=1,m=1;/w\x1b\\");
        VERIFY_IS_TRUE(_kitty()._chunkActive);
        _stateMachine->ProcessString(L"\x1b[?1049l");
        VERIFY_IS_FALSE(_kitty()._chunkActive, L"leaving the alt buffer discards it too");
    }

    TEST_METHOD(KittyGraphicsOverlongControlBlockIsRefusedNotTruncated)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };

        // Pad so the bound falls in the MIDDLE of the image id: truncation would keep
        // "i=12" and store a different image entirely. This is the dangerous shape -- the
        // result is not malformed, it is a different perfectly valid command.
        constexpr size_t bound = 1024;
        std::wstring prefix = L"a=t,f=24,s=1,v=1";
        while (prefix.size() + 4 <= bound - 5)
        {
            prefix += L",q=0";
        }
        while (prefix.size() < bound - 5)
        {
            prefix += L"0";
        }
        const auto control = prefix + L",i=1234";
        VERIFY_ARE_EQUAL(std::wstring_view{ L",i=12" }, std::wstring_view{ control }.substr(bound - 5, 5), L"sanity: truncation would keep i=12");
        VERIFY_IS_GREATER_THAN(control.size(), bound, L"sanity: the id straddles the bound");
        _stateMachine->ProcessString(L"\x1b_G" + control + L";/wAA\x1b\\");

        VERIFY_IS_TRUE(_kitty()._images.empty(), L"nothing may be stored from a control block we could not read");
        VERIFY_IS_FALSE(_kitty()._images.contains(12u), L"and certainly not under the truncated id");

        // Also the simpler shape, where the bound falls before the id entirely and
        // truncation would leave a valid id-less transmit that gets an auto-assigned id.
        std::wstring past = L"a=t,f=24,s=1,v=1";
        while (past.size() < 1100)
        {
            past += L",q=0";
        }
        past += L",i=1234";
        _stateMachine->ProcessString(L"\x1b_G" + past + L";/wAA\x1b\\");
        VERIFY_IS_TRUE(_kitty()._images.empty(), L"nor may an over-long block store an auto-assigned image");

        // And the same command within the bound still works, so the guard has not simply
        // disabled long-but-legal control blocks.
        std::wstring shorter = L"a=t,f=24,s=1,v=1";
        while (shorter.size() < 900)
        {
            shorter += L",q=0";
        }
        shorter += L",i=1234";
        _stateMachine->ProcessString(L"\x1b_G" + shorter + L";/wAA\x1b\\");
        VERIFY_IS_TRUE(_kitty()._images.contains(1234u), L"a long but in-bounds control block still parses");
    }

    TEST_METHOD(KittyGraphicsIsNotParsedByConpty)
    {
        _testGetSet->PrepData();
        _testGetSet->_isPty = true;
        const auto cursorPosition = _testGetSet->_textBuffer->GetCursor().GetPosition();
        const auto imageRevision = _testGetSet->_textBuffer->GetImages().Revision();

        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=100;iVBORw0K\x1b\\");

        VERIFY_IS_NULL(_pDispatch->_kittyParser.get(), L"ConPTY must leave Kitty parsing to the downstream terminal");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"ConPTY must not emit a Kitty response");
        VERIFY_ARE_EQUAL(0, _testGetSet->_decodeImageCallCount);
        VERIFY_ARE_EQUAL(cursorPosition, _testGetSet->_textBuffer->GetCursor().GetPosition());
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetImages().Empty());
        VERIFY_ARE_EQUAL(imageRevision, _testGetSet->_textBuffer->GetImages().Revision());
    }

    TEST_METHOD(KittyGraphicsDirectPlacementRegistersRectangularImage)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=5,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        const auto& images = _testGetSet->_textBuffer->GetImages();
        VERIFY_ARE_EQUAL(size_t{ 1 }, images.Size());
        const auto& placement = images.All()[0];
        VERIFY_ARE_EQUAL(5u, placement.Identity().imageId);
        VERIFY_ARE_NOT_EQUAL(0ull, placement.Identity().layerId);
        const til::rect expectedBounds{ origin.x, origin.y, origin.x + 1, origin.y + 1 };
        const til::rect expectedSource{ 0, 0, 1, 1 };
        VERIFY_ARE_EQUAL(expectedBounds, placement.CellBounds());
        VERIFY_ARE_EQUAL(expectedSource, placement.SourceInPixels());
        VERIFY_ARE_EQUAL(1ull, placement.Geometry().targetWidth);
        VERIFY_ARE_EQUAL(1ull, placement.Geometry().targetHeight);
        VERIFY_ARE_EQUAL(size_t{ 1 }, placement.Surface().Pixels().size());
        const auto pixel = placement.Surface().Pixels()[0];
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbBlue);
        VERIFY_IS_TRUE(placement.Surface().Storage() == _kitty()._images.at(5).pixels);
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes, L"the renderer surface shares the budgeted decoded frame");
    }

    TEST_METHOD(KittyGraphicsPlacementPaddingRevealsLowerLayer)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 10, 20 }; // a cell is 10px wide
        _stateMachine->ProcessString(L"\x1b[1;1H"); // home the cursor so the image sits at column 0
        // Image A: solid RED, exactly one cell wide (s=10, v=1), placed with C=1 so
        // the cursor does not move.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=10,v=1,C=1;/wAA/wAA/wAA/wAA/wAA/wAA/wAA/wAA/wAA/wAA\x1b\\");
        // Image B: solid GREEN, a HALF cell wide (s=5, v=1), placed at the SAME cursor.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=5,v=1,C=1;AP8AAP8AAP8AAP8AAP8A\x1b\\");

        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(*_testGetSet->_textBuffer, imageRow);
        VERIFY_IS_NOT_NULL(slice, L"An image slice must exist after placement.");
        // A content pixel inside B's drawn half-cell must be green.
        const auto content = SlicePixelAt(slice, 2, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), content.rgbRed, L"Content pixel must not be red.");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), content.rgbGreen, L"Content pixel must be green.");
        // A padding pixel beyond B's 5px width remains transparent in B and reveals A.
        const auto padding = SlicePixelAt(slice, 7, 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), padding.rgbRed, L"Transparent padding must reveal the lower image.");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), padding.rgbGreen, L"Padding must be transparent.");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), padding.rgbBlue, L"Padding must be transparent.");
    }

    TEST_METHOD(KittyGraphicsColsScalesWidth)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=3;/wAA\x1b\\"); // 1px red, c=3
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(30, slice->PixelWidth()); // 3 cells * 10px
        VERIFY_IS_TRUE(SliceContainsColor(slice, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsRowsScalesHeight)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,r=2;/wAA\x1b\\"); // 1px red, r=2
        VERIFY_ARE_EQUAL(2, CountImageRows(*_testGetSet->_textBuffer)); // 2 rows, not 1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsColsRowsBothScale)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=2,r=2;/wAA\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(20, slice->PixelWidth()); // 2 cells * 10px
        VERIFY_ARE_EQUAL(2, CountImageRows(buffer)); // 2 rows
    }

    TEST_METHOD(KittyGraphicsColsOnlyPreservesAspect)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=2,c=4;/wAA/wAA/wAA/wAA\x1b\\"); // 2x2 red
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(40, slice->PixelWidth()); // 4 cells * 10px
        VERIFY_ARE_EQUAL(2, CountImageRows(buffer)); // 2*40/2 = 40px => 2 rows
    }

    TEST_METHOD(KittyGraphicsCropSelectsSubRect)
    {
        // x=1,w=1: an explicit one-pixel crop.
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,x=1,w=1;/wAAAP8A\x1b\\"); // red|green, crop right
            const auto& buffer = *_testGetSet->_textBuffer;
            til::CoordType imageRow = -1;
            const auto slice = FindFirstImageSlice(buffer, imageRow);
            VERIFY_IS_NOT_NULL(slice);
            VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 255, 0), L"cropped sub-rect is the green pixel");
            VERIFY_IS_FALSE(SliceContainsColor(slice, 255, 0, 0), L"cropped-out red must not render");
        }

        // x=1,w=0: width zero extends the crop to the right edge, still yielding green.
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,x=1;/wAAAP8A\x1b\\"); // crop x=1 to edge
            const auto& buffer = *_testGetSet->_textBuffer;
            til::CoordType imageRow = -1;
            const auto slice = FindFirstImageSlice(buffer, imageRow);
            VERIFY_IS_NOT_NULL(slice);
            VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 255, 0));
            VERIFY_IS_FALSE(SliceContainsColor(slice, 255, 0, 0));
        }
    }

    TEST_METHOD(KittyGraphicsHugeColsClamps)
    {
        _testGetSet->PrepData();
        const auto width = _testGetSet->_textBuffer->GetSize().Width();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=99999999;/wAA\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->PixelWidth() <= width * slice->CellSize().width, L"a huge c must stay page-bounded");
        VERIFY_ARE_EQUAL(width - 1, buffer.GetCursor().GetPosition().x);
    }

    TEST_METHOD(KittyGraphicsOversizeClipsNotSquash)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,c=200;/wAAAP8A\x1b\\"); // red|green, huge c
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"left source clips into view");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"right source must clip off-screen, not squash in");
    }

    TEST_METHOD(KittyGraphicsRowsOnlyPreservesAspect)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=2,r=4;/wAA/wAA/wAA/wAA\x1b\\"); // 2x2, r=4
        VERIFY_ARE_EQUAL(4, CountImageRows(*_testGetSet->_textBuffer));
    }

    TEST_METHOD(KittyGraphicsCropThenScale)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,x=1,w=1,c=3,r=2;/wAAAP8A\x1b\\"); // crop right green, scale 3x2
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0));
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"cropped-out red absent");
        VERIFY_ARE_EQUAL(2, CountImageRows(*_testGetSet->_textBuffer));
    }

    TEST_METHOD(KittyGraphicsPutAppliesGeometry)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;/wAA\x1b\\"); // store only
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,c=3,r=2;\x1b\\"); // put scaled
        VERIFY_ARE_EQUAL(2, CountImageRows(*_testGetSet->_textBuffer));
        til::CoordType r = -1;
        const auto s = FindFirstImageSlice(*_testGetSet->_textBuffer, r);
        VERIFY_IS_NOT_NULL(s);
        VERIFY_ARE_EQUAL(30, s->PixelWidth());
    }

    TEST_METHOD(KittyGraphicsScaledOwnershipSpansAllCols)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,I=9,f=24,s=1,v=1,c=3,r=2;/wAA\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=n,I=9;\x1b\\");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsTallAspectNoOverflow)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=500,c=8192;" + std::wstring(2000, L'/') + L"\x1b\\");
        const auto bottom = _testGetSet->_textBuffer->GetSize().Height();
        VERIFY_IS_TRUE(CountImageRows(*_testGetSet->_textBuffer) >= 1, L"tall scaled image renders");
        VERIFY_IS_TRUE(_testGetSet->_textBuffer->GetCursor().GetPosition().y < bottom, L"row span stays page-bounded");
    }

    TEST_METHOD(KittyGraphicsHugeCropWidthClampsToEdge)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,w=4294967295;/wAAAP8A\x1b\\"); // w=UINT32_MAX
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"huge w clamps to edge, image still renders");
    }

    TEST_METHOD(KittyGraphicsCellOffsetShiftsImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 4, 4 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,X=2,Y=0;/wAA\x1b\\"); // 1px red, X offset 2
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(0, static_cast<int>(SlicePixelAt(slice, 0, 0).rgbRed), L"the X-offset gutter pixel (0,0) is transparent");
        VERIFY_ARE_EQUAL(255, static_cast<int>(SlicePixelAt(slice, 2, 0).rgbRed), L"the red pixel is shifted to x=2");
    }

    TEST_METHOD(KittyGraphicsCellOffsetClearsStaleGutter)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 4, 4 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red at (0,0)
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,X=2,C=1;\x1b\\"); // re-put red shifted to (2,0)
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(0, static_cast<int>(SlicePixelAt(slice, 0, 0).rgbRed), L"the reused gutter pixel must be cleared, not the old red");
        VERIFY_ARE_EQUAL(255, static_cast<int>(SlicePixelAt(slice, 2, 0).rgbRed), L"red sits at the X offset");
    }

    TEST_METHOD(KittyGraphicsCellOffsetDoesNotEnlargeSpan)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 4, 4 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        // A 4px-wide image is exactly one 4px cell; X=2 shifts it right by 2px WITHIN that cell.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=4,v=1,X=2,C=1;/wAA/wAA/wAA/wAA\x1b\\");
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(origin.x), L"the image's single cell is owned");
        VERIFY_ARE_EQUAL(0u, slice->ColumnOwner(origin.x + 1), L"a sub-cell X offset must not extend the placement into a 2nd column");
    }

    TEST_METHOD(KittyGraphicsTransmitThenPutOk)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=5,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;OK\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=5;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsDeleteLowercaseByNumberKeepsData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,I=7,f=24,s=1,v=1;AAAA\x1b\\"); // image number 7
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=n,I=7;\x1b\\"); // lowercase n: keep data
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,I=7;\x1b\\"); // still resolvable by number
        _testGetSet->ValidateInputEvent(L"\x1b_GI=7;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsDeleteLastPlacementLowercaseKeepsImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // only placement (1,1)
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\"); // lowercase: delete placement, keep data
        VERIFY_IS_TRUE(_kitty()._placements.empty(), L"the placement is removed");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2;\x1b\\"); // image data survived -> new placement OK
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=2;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsDeleteRangeLowercaseKeepsData)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=5,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=r,x=5,y=5;\x1b\\"); // lowercase r: keep data
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(5), L"lowercase d=r keeps the image data");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=5;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=5;OK\x1b\\");
    }

    // Group lifetime: even a LOWERCASE parent delete frees a relative child's image (the child has
    // no placement left), per the group semantics, while the parent's OWN data is kept (lowercase).
    TEST_METHOD(KittyGraphicsDeleteLowercaseParentKeepsDataFreesChild)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent (1,1)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // child (2,1) rel parent
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // lowercase delete of the parent image
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\"); // child image freed by the group cascade
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\"); // parent DATA kept (lowercase)
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");
    }

    TEST_METHOD(KittyGraphicsTallImageSpansRows)
    {
        _testGetSet->PrepData();
        std::wstring payload;
        for (auto i = 0; i < 40; ++i)
        {
            payload += L"/wAA"; // 40 red RGB pixels arranged 1 wide x 40 tall
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=4,f=24,s=1,v=40;" + payload + L"\x1b\\");
        VERIFY_ARE_EQUAL(2, CountImageRows(*_testGetSet->_textBuffer));
    }

    TEST_METHOD(KittyGraphicsImagePlacedAtCursorColumn)
    {
        _testGetSet->PrepData();
        _pDispatch->CursorPosition(1, 6); // row 1, column 6 (1-based) => column 5
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=5,f=32,s=1,v=1;/wAA/w==\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(5, slice->ColumnOffset());
    }

    TEST_METHOD(KittyGraphicsWideImageSpansColumns)
    {
        _testGetSet->PrepData();
        std::wstring payload;
        for (auto i = 0; i < 20; ++i)
        {
            payload += L"AP8A"; // 20 green RGB pixels, 20 wide x 1 tall
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=20,v=1;" + payload + L"\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType imageRow = -1;
        const auto slice = FindFirstImageSlice(buffer, imageRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(20, slice->PixelWidth());
        VERIFY_IS_TRUE(SliceContainsColor(slice, 0, 255, 0));
    }

    TEST_METHOD(KittyGraphicsCursorAdvancesBelowImage)
    {
        _testGetSet->PrepData();
        _pDispatch->CursorPosition(1, 4); // row 1, column 4 (1-based) => column 3
        const auto before = _testGetSet->_textBuffer->GetCursor().GetPosition();
        std::wstring payload;
        for (auto i = 0; i < 40; ++i)
        {
            payload += L"/wAA"; // 1 wide x 40 tall => 1 column, 2 rows
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=40;" + payload + L"\x1b\\");
        const auto after = _testGetSet->_textBuffer->GetCursor().GetPosition();
        VERIFY_ARE_EQUAL(before.x + 1, after.x); // right by the 1-column span
        VERIFY_ARE_EQUAL(before.y + 2, after.y); // down by the 2-row span
    }

    TEST_METHOD(KittyGraphicsTallImageEachRowHasColor)
    {
        _testGetSet->PrepData();
        std::wstring payload;
        for (auto i = 0; i < 40; ++i)
        {
            payload += L"AP8A"; // green, 1 wide x 40 tall => 2 rows
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=40;" + payload + L"\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        auto greenRows = 0;
        for (til::CoordType y = 0; y < buffer.GetSize().Height(); ++y)
        {
            const auto slice = DirectImageSlice(buffer, y);
            if (slice && SliceContainsColor(slice, 0, 255, 0))
            {
                ++greenRows;
            }
        }
        VERIFY_ARE_EQUAL(2, greenRows);
    }

    TEST_METHOD(KittyGraphicsDeleteByIdRange)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=5,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=6,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=9,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=R,x=5,y=6;\x1b\\"); // delete ids 5..6 (uppercase frees data)
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(5), L"id 5 (in range) deleted");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(6), L"id 6 (in range) deleted");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(9), L"id 9 (outside range) survives");
    }

    TEST_METHOD(KittyGraphicsDeleteAtCursor)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, 0 });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red at cursor (0,0), cursor stays
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=c;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the image at the cursor cell must be deleted");
    }

    TEST_METHOD(KittyGraphicsDeleteAtCell)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _testGetSet->_textBuffer->GetCursor().SetPosition({ 2, 26 }); // col 2, buffer row 26 (viewport row 7)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=p,x=1,y=1;\x1b\\"); // protocol (1,1) -> col 0, buffer row 20: no match
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"a non-matching cell must not delete it");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=p,x=3,y=7;\x1b\\"); // protocol (3,7) -> col 2, buffer row 26: match
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the image at viewport cell (3,7) must be deleted");
    }

    TEST_METHOD(KittyGraphicsDeleteAtCellPreservesCoexistingVirtualPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=t,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        const auto virtualLayer = _kitty()._anonymousPlacements.front().layerId;

        const til::point physicalPosition{ 2, 26 };
        buffer.GetCursor().SetPosition(physicalPosition);
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,C=1;\x1b\\");
        const auto physicalLayer = _kitty()._anonymousPlacements.back().layerId;

        const til::point placeholderPosition{ 5, 26 };
        buffer.GetCursor().SetPosition(placeholderPosition);
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        const auto* placeholderSlice = DirectImageSlice(buffer, placeholderPosition.y);
        VERIFY_IS_NOT_NULL(placeholderSlice);
        VERIFY_IS_TRUE(placeholderSlice->ContainsPlacement(virtualLayer));

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=p,x=3,y=7;\x1b\\");

        const auto* physicalSlice = DirectImageSlice(buffer, physicalPosition.y);
        VERIFY_IS_TRUE(physicalSlice == nullptr || !physicalSlice->ContainsPlacement(physicalLayer));
        placeholderSlice = DirectImageSlice(buffer, placeholderPosition.y);
        VERIFY_IS_NOT_NULL(placeholderSlice);
        VERIFY_IS_TRUE(placeholderSlice->ContainsPlacement(virtualLayer), L"positional deletion must preserve a coexisting virtual placement");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._virtualIds.count({ 1u, 0u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1));
    }

    TEST_METHOD(KittyGraphicsDeleteByColumnOrRow)
    {
        // d=x,x=1 deletes column 0 (1-based col 1); an image in another column survives.
        {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, 25 });
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red at col 0
            _testGetSet->_textBuffer->GetCursor().SetPosition({ 3, 25 });
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // green at col 3
            _stateMachine->ProcessString(L"\x1b_Ga=d,d=x,x=1;\x1b\\"); // column 1 (1-based) = col 0
            VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the image in column 0 must be deleted");
            VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"the image in column 3 must survive");
        }

        // d=y,y=6 deletes viewport row 6 (buffer row 25); an image on another row survives.
        {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, 25 });
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red on buffer row 25 (viewport row 6)
            _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, 27 });
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // green on buffer row 27
            _stateMachine->ProcessString(L"\x1b_Ga=d,d=y,y=6;\x1b\\"); // protocol row 6 -> buffer row 25
            VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the image on viewport row 6 must be deleted");
            VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"the image on row 27 must survive");
        }
    }

    TEST_METHOD(KittyGraphicsGeometryDeleteTargetsExactPlacementIdentities)
    {
        struct SelectorCase
        {
            wchar_t target;
            std::wstring_view firstArgs;
            std::wstring_view secondArgs;
        };
        constexpr std::array selectors{
            SelectorCase{ L'c', L"", L"" },
            SelectorCase{ L'C', L"", L"" },
            SelectorCase{ L'p', L",x=3,y=3", L",x=7,y=7" },
            SelectorCase{ L'P', L",x=3,y=3", L",x=7,y=7" },
            SelectorCase{ L'x', L",x=3", L",x=7" },
            SelectorCase{ L'X', L",x=3", L",x=7" },
            SelectorCase{ L'y', L",y=3", L",y=7" },
            SelectorCase{ L'Y', L",y=3", L",y=7" },
        };

        for (const auto& selector : selectors)
        {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            auto page = _pDispatch->_pages.ActivePage();
            auto& buffer = page.Buffer();
            const til::point target{ 2, page.Top() + 2 };
            const til::point sibling{ 6, page.Top() + 6 };
            _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");

            buffer.GetCursor().SetPosition(target);
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,C=1;\x1b\\");
            const auto targetNamedLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
            const auto targetAnonymousLayer = _kitty()._anonymousPlacements.back().layerId;

            buffer.GetCursor().SetPosition(sibling);
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,C=1;\x1b\\");
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,C=1;\x1b\\");
            const auto siblingNamedLayer = _kitty()._placements.at({ 1u, 2u }).layerId;
            const auto siblingAnonymousLayer = _kitty()._anonymousPlacements.back().layerId;

            buffer.GetCursor().SetPosition(target);
            _stateMachine->ProcessString(fmt::format(FMT_COMPILE(L"\x1b_Ga=d,d={}{};\x1b\\"), selector.target, selector.firstArgs));

            VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._placements.count({ 1u, 1u }));
            VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._placements.count({ 1u, 2u }));
            VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._anonymousPlacements.size());
            VERIFY_ARE_EQUAL(siblingAnonymousLayer, _kitty()._anonymousPlacements.front().layerId);
            const auto* targetSlice = DirectImageSlice(buffer, target.y);
            VERIFY_IS_TRUE(targetSlice == nullptr || (!targetSlice->ContainsPlacement(targetNamedLayer) && !targetSlice->ContainsPlacement(targetAnonymousLayer)));
            const auto* siblingSlice = DirectImageSlice(buffer, sibling.y);
            VERIFY_IS_NOT_NULL(siblingSlice);
            VERIFY_IS_TRUE(siblingSlice->ContainsPlacement(siblingNamedLayer));
            VERIFY_IS_TRUE(siblingSlice->ContainsPlacement(siblingAnonymousLayer));
            VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._images.count(1));
            VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);

            buffer.GetCursor().SetPosition(sibling);
            _stateMachine->ProcessString(fmt::format(FMT_COMPILE(L"\x1b_Ga=d,d={}{};\x1b\\"), selector.target, selector.secondArgs));

            VERIFY_IS_TRUE(_kitty()._placements.empty());
            VERIFY_IS_TRUE(_kitty()._anonymousPlacements.empty());
            const auto freesData = selector.target >= L'A' && selector.target <= L'Z';
            VERIFY_ARE_EQUAL(freesData ? size_t{ 0 } : size_t{ 1 }, _kitty()._images.count(1));
            VERIFY_ARE_EQUAL(freesData ? size_t{ 0 } : sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
        }
    }

    TEST_METHOD(KittyGraphicsGeometryDeleteErasesCopiedScrolledFragmentsOnly)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition({ 1, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        buffer.GetCursor().SetPosition({ 4, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,C=1;\x1b\\");
        const auto firstLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
        const auto secondLayer = _kitty()._placements.at({ 1u, 2u }).layerId;

        buffer.ScrollRows(origin.y, 1, 1);
        const auto movedRow = origin.y + 1;
        const auto vtRow = movedRow - page.Top() + 1;
        _pDispatch->CopyRectangularArea(vtRow, 2, vtRow, 2, 1, vtRow, 8, 1);
        _stateMachine->ProcessString(fmt::format(FMT_COMPILE(L"\x1b_Ga=d,d=p,x=2,y={};\x1b\\"), vtRow));

        const auto* slice = DirectImageSlice(buffer, movedRow);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(firstLayer), L"selecting one fragment erases every copy of that placement identity");
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer), L"the same-image sibling survives geometry deletion");
        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._placements.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._placements.count({ 1u, 2u }));
    }

    TEST_METHOD(KittyGraphicsCursorPolicyNoMove)
    {
        _testGetSet->PrepData();
        _pDispatch->CursorPosition(1, 4);
        const auto before = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        const auto after = _testGetSet->_textBuffer->GetCursor().GetPosition();
        VERIFY_ARE_EQUAL(before.x, after.x);
        VERIFY_ARE_EQUAL(before.y, after.y);
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    TEST_METHOD(KittyGraphicsDifferentCellSizesRemainIndependent)
    {
        _testGetSet->PrepData();
        _pDispatch->CursorPosition(2, 1);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // cell {10,20}
        _testGetSet->_cellSize = { 5, 10 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // same row, new size
        const auto& buffer = *_testGetSet->_textBuffer;
        VERIFY_ARE_EQUAL(size_t{ 2 }, buffer.GetImages().Size());
        const auto placements = buffer.GetImages().All();
        VERIFY_ARE_EQUAL((til::size{ 10, 20 }), placements[0].Geometry().cellSize);
        VERIFY_ARE_EQUAL((til::size{ 5, 10 }), placements[1].Geometry().cellSize);
        VerifyNoDirectImageLayers(buffer);
    }

    TEST_METHOD(KittyGraphicsClipsAtRightEdge)
    {
        _testGetSet->PrepData();
        const auto width = _testGetSet->_textBuffer->GetSize().Width();
        _pDispatch->CursorPosition(1, width); // last column
        std::wstring payload;
        for (auto i = 0; i < 30; ++i)
        {
            payload += L"/wAA"; // 30px-wide red image (3 cells at cellWidth 10)
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=30,v=1;" + payload + L"\x1b\\");
        const auto& buffer = *_testGetSet->_textBuffer;
        til::CoordType row = -1;
        const auto slice = FindFirstImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(width - 1, buffer.GetCursor().GetPosition().x); // clamped to last column
    }

    TEST_METHOD(KittyGraphicsClipsAtBottomEdge)
    {
        _testGetSet->PrepData();
        _pDispatch->CursorPosition(9999, 1); // clamps to the last page row
        std::wstring payload;
        for (auto i = 0; i < 40; ++i)
        {
            payload += L"/wAA"; // 1px wide x 40px tall => 2 rows
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=40;" + payload + L"\x1b\\");
        VERIFY_ARE_EQUAL(1, CountImageRows(*_testGetSet->_textBuffer)); // clipped to one row
    }

    TEST_METHOD(KittyGraphicsDeleteErasesPixels)
    {
        // A 1x1 placement.
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\");
            VERIFY_IS_TRUE(CountImageRows(*_testGetSet->_textBuffer) >= 1, L"image should render");
            _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
            VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"delete must erase on-screen pixels");
        }

        // A scaled 3-col x 2-row placement: the larger footprint must be fully erased.
        {
            _testGetSet->PrepData();
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=3,r=2;/wAA\x1b\\"); // 3 cols x 2 rows
            VERIFY_ARE_EQUAL(2, CountImageRows(*_testGetSet->_textBuffer));
            VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
            _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
            VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer));
            VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"scaled placement must be fully erased");
        }
    }

    TEST_METHOD(KittyRelativePlacementPositionsFromParent)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(6, 6); // row 5, col 5 (within the viewport)
        auto& buf = *_testGetSet->_textBuffer;
        const auto parentPos = buf.GetCursor().GetPosition();
        // Parent (id 1, placement 1) at the cursor; C=1 leaves the cursor put.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // red
        const auto* parentSlice = DirectImageSlice(buf, parentPos.y);
        VERIFY_IS_NOT_NULL(parentSlice);
        VERIFY_ARE_EQUAL(1u, parentSlice->ColumnOwner(parentPos.x), L"parent owns its cursor cell");

        // Child (id 2) +H=2,+V=1 => anchor parent+(2,1).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=2,V=1,f=24,s=1,v=1;AP8A\x1b\\"); // green
        VERIFY_ARE_EQUAL(parentPos, buf.GetCursor().GetPosition(), L"relative placement must not move the cursor");
        const auto* childSlice = DirectImageSlice(buf, parentPos.y + 1);
        VERIFY_IS_NOT_NULL(childSlice);
        VERIFY_ARE_EQUAL(2u, childSlice->ColumnOwner(parentPos.x + 2), L"+offset child anchored at parent+(2,1)");

        // Child (id 3) -H=2,-V=1 => anchor parent+(-2,-1).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=1,Q=1,H=-2,V=-1,f=24,s=1,v=1;AAD/\x1b\\"); // blue
        const auto* child2Slice = DirectImageSlice(buf, parentPos.y - 1);
        VERIFY_IS_NOT_NULL(child2Slice);
        VERIFY_ARE_EQUAL(3u, child2Slice->ColumnOwner(parentPos.x - 2), L"-offset child anchored at parent+(-2,-1)");
    }

    // A re-put that makes A relative to B while B is relative to A closes a cycle: ECYCLE.
    TEST_METHOD(KittyRelativeCycleIsEcycle)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // A normal
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // B rel A
        // Re-put A relative to B => A -> B -> A.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,P=2,Q=1,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=1;ECYCLE:relative placement cycle\x1b\\");
    }

    // A chain of relative placements is allowed to depth 8; the 9th link is ETOODEEP.
    TEST_METHOD(KittyRelativeChainDepth)
    {
        _testGetSet->PrepData();
        // A0 (id 1) is a normal placement; Ak (id k+1) is relative to A(k-1) (id k).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        for (uint32_t k = 1; k <= 8; ++k)
        {
            const auto cmd = L"\x1b_Ga=T,i=" + std::to_wstring(k + 1) + L",p=1,P=" + std::to_wstring(k) + L",Q=1,H=0,V=0,f=24,s=1,v=1,C=1;/wAA\x1b\\";
            _stateMachine->ProcessString(cmd);
        }
        // Depth 8 (id 9, parent id 8) succeeded above.
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=9,p=1;OK\x1b\\");
        // Depth 9 (id 10, parent id 9) exceeds the maximum.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=10,p=1,P=9,Q=1,H=0,V=0,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=10,p=1;ETOODEEP:relative placement chain too deep\x1b\\");
    }

    TEST_METHOD(KittyRelativeCursorDoesNotMove)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent
        auto& buf = *_testGetSet->_textBuffer;
        const auto pos = buf.GetCursor().GetPosition();
        // C absent.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1;AP8A\x1b\\");
        VERIFY_ARE_EQUAL(pos, buf.GetCursor().GetPosition(), L"C absent: relative placement keeps the cursor put");
        // C=0 (would otherwise move the cursor) must also keep it put for a relative placement.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=1,Q=1,H=2,V=2,f=24,s=1,v=1,C=0;AAD/\x1b\\");
        VERIFY_ARE_EQUAL(pos, buf.GetCursor().GetPosition(), L"C=0: relative placement still keeps the cursor put");
    }

    // Deleting the parent image cascades to its relative children; an image left with no
    // placements is deleted too, leaving the placement registry empty.
    TEST_METHOD(KittyPlacementGroupDeleteCascades)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // child rel parent
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\"); // delete parent image
        VERIFY_IS_TRUE(_kitty()._placements.empty(), L"deleting the parent cascades to remove all group placements");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\"); // child image gone too
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\");
    }

    TEST_METHOD(KittyRePutReplacesPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // store only
        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // place at the cursor
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size());
        _pDispatch->CursorPosition(7, 7);
        const auto movedPos = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // re-put at the new cursor
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size(), L"same (i,p) overwrites, not appends");
        const auto& placement = _kitty()._placements.at({ 1u, 1u });
        VERIFY_ARE_EQUAL(movedPos.x, placement.anchorCol);
        VERIFY_ARE_EQUAL(movedPos.y, placement.anchorRow);
    }

    TEST_METHOD(KittyRePutEmptyCropRemovesPriorPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=2;/wAA/wAA/wAA/wAA\x1b\\");

        buffer.GetCursor().SetPosition({ 2, 22 });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=7,C=1;\x1b\\");
        const auto firstLayer = _kitty()._placements.at({ 1u, 7u }).layerId;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=7,x=2,w=1,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=7;OK\x1b\\");
        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._placements.count({ 1u, 7u }));
        const auto* firstSlice = DirectImageSlice(buffer, 22);
        VERIFY_IS_TRUE(firstSlice == nullptr || !firstSlice->ContainsPlacement(firstLayer));

        buffer.GetCursor().SetPosition({ 4, 24 });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=7,C=1;\x1b\\");
        const auto secondLayer = _kitty()._placements.at({ 1u, 7u }).layerId;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=7,y=2,h=1,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=7;OK\x1b\\");
        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._placements.count({ 1u, 7u }));
        const auto* secondSlice = DirectImageSlice(buffer, 24);
        VERIFY_IS_TRUE(secondSlice == nullptr || !secondSlice->ContainsPlacement(secondLayer));
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._images.count(1));
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD) * 4, _kitty()._totalRetainedBytes);
    }

    TEST_METHOD(KittyParentRePutMovesRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        const auto oldParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const til::point oldChild{ oldParent.x + 1, oldParent.y + 1 };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));

        _pDispatch->CursorPosition(10, 8);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point newChild{ newParent.x + 1, newParent.y + 1 };

        const auto* oldSlice = DirectImageSlice(buffer, oldChild.y);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(oldChild.x) == 0, L"the child's old cells must be erased");
        const auto* newSlice = DirectImageSlice(buffer, newChild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_ARE_EQUAL(2u, newSlice->ColumnOwner(newChild.x), L"the child must follow its moved parent");
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(newChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(newChild.y, child.anchorRow);
    }

    // Issue #33: relocation is recursive and each link remains relative to its immediate parent.
    TEST_METHOD(KittyParentRePutMovesRelativeGrandchild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(3, 3);
        const auto oldParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=2,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        const til::point oldGrandchild{ oldParent.x + 3, oldParent.y + 2 };
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, oldGrandchild.y)->ColumnOwner(oldGrandchild.x));

        _pDispatch->CursorPosition(12, 9);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point newChild{ newParent.x + 1, newParent.y + 1 };
        const til::point newGrandchild{ newChild.x + 2, newChild.y + 1 };

        const auto* oldSlice = DirectImageSlice(buffer, oldGrandchild.y);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(oldGrandchild.x) == 0, L"the grandchild's old cells must be erased");
        const auto* newSlice = DirectImageSlice(buffer, newGrandchild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_ARE_EQUAL(3u, newSlice->ColumnOwner(newGrandchild.x), L"the grandchild must follow its immediate parent");
        const auto& grandchild = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(newGrandchild.x, grandchild.anchorCol);
        VERIFY_ARE_EQUAL(newGrandchild.y, grandchild.anchorRow);
    }

    // Anonymous relative placements are tracked outside the registered-placement map, but they
    // are still members of the parent group and must follow a re-put.
    TEST_METHOD(KittyParentRePutMovesAnonymousRelativeChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,P=1,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._anonymousPlacements.size());
        const auto oldChild = _kitty()._anonymousPlacements.front();

        _pDispatch->CursorPosition(10, 8);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point newChild{ newParent.x + 1, newParent.y + 1 };

        const auto* oldSlice = DirectImageSlice(buffer, oldChild.anchorRow);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(oldChild.anchorCol) == 0);
        const auto* newSlice = DirectImageSlice(buffer, newChild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_ARE_EQUAL(2u, newSlice->ColumnOwner(newChild.x));
        VERIFY_ARE_EQUAL(newChild.x, _kitty()._anonymousPlacements.front().anchorCol);
        VERIFY_ARE_EQUAL(newChild.y, _kitty()._anonymousPlacements.front().anchorRow);
    }

    // Moving a group is erase-all-then-draw-all. Without that ordering, the first same-image
    // sibling can move into the second sibling's old cell and then be erased when the second moves.
    TEST_METHOD(KittyParentRePutKeepsOverlappingSameImageChildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        const auto oldParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=1,P=1,Q=1,H=1,C=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=2,P=1,Q=1,H=3,C=1;\x1b\\");

        _pDispatch->CursorPosition(oldParent.y + 1, oldParent.x + 3);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point firstChild{ newParent.x + 1, newParent.y };
        const til::point secondChild{ newParent.x + 3, newParent.y };

        const auto* slice = DirectImageSlice(buffer, newParent.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(firstChild.x), L"the first sibling must survive the second sibling's old-cell erase");
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(secondChild.x), L"the second sibling must be redrawn at its new anchor");
    }

    // A same-image child's old rectangle can overlap the parent's new rectangle. The group move
    // must restore the parent after stale child cells are erased, not leave a hole in the parent.
    TEST_METHOD(KittyParentRePutKeepsOverlappingSameImageParent)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        const auto oldParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,P=1,Q=1,H=1,C=1;\x1b\\");

        _pDispatch->CursorPosition(oldParent.y + 1, oldParent.x + 2);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point newChild{ newParent.x + 1, newParent.y };

        const auto* slice = DirectImageSlice(buffer, newParent.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(newParent.x), L"the child's stale erase must not punch a hole in the parent");
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(newChild.x), L"the same-image child must move after the restored parent");
    }

    TEST_METHOD(KittyParentRePutMovesChildAfterScroll)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        const auto originalParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const auto childLayer = _kitty()._placements.at({ 2u, 1u }).layerId;
        buffer.ScrollRows(originalParent.y, 2, 1);
        buffer.GetMutableImages().EraseArea({ 0, originalParent.y, buffer.GetSize().Width(), originalParent.y + 1 });
        VERIFY_IS_TRUE(DirectImageSlice(buffer, originalParent.y + 2)->ContainsPlacement(childLayer));

        // The registry still contains the creation-time anchor. Re-put at that same coordinate
        // must compare against the retained layer's scrolled position and move the child back.
        buffer.GetCursor().SetPosition(originalParent);
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point expectedChild{ originalParent.x + 1, originalParent.y + 1 };

        const auto* oldSlice = DirectImageSlice(buffer, originalParent.y + 2);
        VERIFY_IS_TRUE(oldSlice == nullptr || !oldSlice->ContainsPlacement(childLayer));
        const auto* newSlice = DirectImageSlice(buffer, expectedChild.y);
        VERIFY_IS_NOT_NULL(newSlice);
        VERIFY_IS_TRUE(newSlice->PlacementCoversColumn(childLayer, expectedChild.x));
    }

    TEST_METHOD(KittyRelativeChildUsesScrolledParentAnchor)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        const auto originalParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.ScrollRows(originalParent.y, 1, 1);
        buffer.GetMutableImages().EraseArea({ 0, originalParent.y, buffer.GetSize().Width(), originalParent.y + 1 });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const til::point expectedChild{ originalParent.x + 1, originalParent.y + 2 };
        const auto childLayer = _kitty()._placements.at({ 2u, 1u }).layerId;
        const auto* slice = DirectImageSlice(buffer, expectedChild.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->PlacementCoversColumn(childLayer, expectedChild.x), L"relative resolution must use the parent's retained scrolled layer");
    }

    // The retained redraw parameters must preserve sub-cell offsets, scaling, crop, and z rather
    // than changing the child's appearance when only its parent anchor changes.
    TEST_METHOD(KittyParentRePutPreservesRelativeChildGeometry)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 4, 4 };
        auto& buffer = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,V=1,c=1,r=1,X=2,Y=1,z=4,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        _pDispatch->CursorPosition(10, 8);
        const auto newParent = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\");
        const til::point newChild{ newParent.x, newParent.y + 1 };

        const auto* slice = DirectImageSlice(buffer, newChild.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(0, static_cast<int>(SlicePixelAt(slice, 0, 0).rgbGreen), L"the retained X/Y gutter remains transparent");
        VERIFY_ARE_EQUAL(255, static_cast<int>(SlicePixelAt(slice, 2, 1).rgbGreen), L"the child retains its scaled, shifted pixels");
        const auto& placement = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(1u, placement.displayCols);
        VERIFY_ARE_EQUAL(1u, placement.displayRows);
        VERIFY_ARE_EQUAL(2u, placement.cellOffsetX);
        VERIFY_ARE_EQUAL(1u, placement.cellOffsetY);
        VERIFY_ARE_EQUAL(4, placement.zIndex);
    }

    // Reparenting must account for both the new ancestor depth and the existing subtree depth.
    TEST_METHOD(KittyRelativeReparentRejectsOverdeepSubtree)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        const auto oldRoot = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        for (uint32_t id = 2; id <= 9; ++id)
        {
            const auto parentId = id - 1;
            const auto command = L"\x1b_Ga=T,i=" + std::to_wstring(id) +
                                 L",p=1,P=" + std::to_wstring(parentId) +
                                 L",Q=1,H=1,f=24,s=1,v=1,C=1;/wAA\x1b\\";
            _stateMachine->ProcessString(command);
        }
        _pDispatch->CursorPosition(15, 15);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=20,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,P=20,Q=1,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=1;ETOODEEP:relative placement chain too deep\x1b\\");
        const auto& root = _kitty()._placements.at({ 1u, 1u });
        VERIFY_IS_FALSE(root.hasParent, L"the rejected reparent must retain the prior root placement");
        VERIFY_ARE_EQUAL(oldRoot.x, root.anchorCol);
        VERIFY_ARE_EQUAL(oldRoot.y, root.anchorRow);
    }

    TEST_METHOD(KittyPlacementIdEchoedInAck)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=7,f=24,s=1,v=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=7;OK\x1b\\");
        // A query with a placement id but no image id/number ignores p in the response.
        _stateMachine->ProcessString(L"\x1b_Ga=q,p=5,f=24,s=1,v=1;/wAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_G;OK\x1b\\");
    }

    TEST_METHOD(KittyRetransmitClearsPlacementsAndGrandchildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,V=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), _kitty()._placements.size());

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;////\x1b\\"); // re-transmit id 1
        VERIFY_IS_TRUE(_kitty()._placements.empty(), L"re-transmit must clear the image's placements + group");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer), L"cascaded children's pixels must be erased");

        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=3;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=3;ENOENT:image not found\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\"); // id 1 itself was re-registered
    }

    // Deleting a parent removes its relative children, but a child image that ALSO holds an
    // independent (non-relative) placement must survive.
    TEST_METHOD(KittyDeletingParentKeepsChildImageWithIndependentPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(3, 3);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // (2,1) rel (1,1)
        _pDispatch->CursorPosition(10, 10);
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=2,C=1;\x1b\\"); // (2,2) independent placement of image 2
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), _kitty()._placements.size());

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // delete parent image 1
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size());
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 2u, 1u }), L"the relative child is removed");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 2u, 2u }), L"the independent placement survives");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=3;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2,p=3;OK\x1b\\"); // image 2 still exists
    }

    // Negative H/V that would place a child off the top-left is clamped to the page origin.
    TEST_METHOD(KittyRelativeNegativeOffsetsClampToPage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(2, 2);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=-999,V=-999,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const auto& placement = _kitty()._placements.at({ 2u, 1u });
        VERIFY_ARE_EQUAL(0, placement.anchorCol);
        VERIFY_ARE_EQUAL(0, placement.anchorRow);
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, 0);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(0));
    }

    // A cycle longer than two links (A -> C -> B -> A, closed by a re-put) is ECYCLE.
    TEST_METHOD(KittyRelativeLongerCycleIsEcycle)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,P=3,Q=1;\x1b\\"); // close the loop 1 -> 3 -> 2 -> 1
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=1;ECYCLE:relative placement cycle\x1b\\");
    }

    TEST_METHOD(KittyRePutMoveErasesOldPixels)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // store red

        _pDispatch->CursorPosition(4, 4);
        const auto posA = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // put at A
        const auto* firstSlice = DirectImageSlice(buf, posA.y);
        VERIFY_IS_NOT_NULL(firstSlice);
        VERIFY_ARE_EQUAL(1u, firstSlice->ColumnOwner(posA.x), L"A owns the placement after the first put");

        _pDispatch->CursorPosition(8, 8);
        const auto posB = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // re-put at B
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size(), L"re-put replaces, not appends");

        const auto* sliceA = DirectImageSlice(buf, posA.y);
        VERIFY_IS_TRUE(sliceA == nullptr || sliceA->ColumnOwner(posA.x) == 0, L"the prior position's pixels must be erased on re-put");
        const auto* sliceB = DirectImageSlice(buf, posB.y);
        VERIFY_IS_NOT_NULL(sliceB);
        VERIFY_ARE_EQUAL(1u, sliceB->ColumnOwner(posB.x), L"the new position holds the re-put placement");
        VERIFY_IS_TRUE(SliceContainsColor(sliceB, 255, 0, 0), L"the re-put placement still shows the image color");
    }

    TEST_METHOD(KittyRePutMoveKeepsSiblingPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // store red

        _pDispatch->CursorPosition(3, 3);
        const auto posA = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // placement (1,1) at A

        _pDispatch->CursorPosition(6, 6);
        const auto posB = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,C=1;\x1b\\"); // placement (1,2) at B
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        _pDispatch->CursorPosition(9, 9);
        const auto posC = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,C=1;\x1b\\"); // re-put (1,1) to C
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        const auto* sliceB = DirectImageSlice(buf, posB.y);
        VERIFY_IS_NOT_NULL(sliceB);
        VERIFY_ARE_EQUAL(1u, sliceB->ColumnOwner(posB.x), L"the sibling placement (1,2) must be intact after re-putting (1,1)");

        const auto* sliceA = DirectImageSlice(buf, posA.y);
        VERIFY_IS_TRUE(sliceA == nullptr || sliceA->ColumnOwner(posA.x) == 0, L"the old (1,1) position must be erased");

        const auto* sliceC = DirectImageSlice(buf, posC.y);
        VERIFY_IS_NOT_NULL(sliceC);
        VERIFY_ARE_EQUAL(1u, sliceC->ColumnOwner(posC.x), L"the re-put (1,1) now lives at C");
    }

    TEST_METHOD(KittyPlacementIdentityDeletesScrolledPlacementOnly)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");

        buffer.GetCursor().SetPosition({ 1, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,z=4,C=1;\x1b\\");
        buffer.GetCursor().SetPosition({ 4, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,z=4,C=1;\x1b\\");
        const auto firstLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
        const auto secondLayer = _kitty()._placements.at({ 1u, 2u }).layerId;

        buffer.ScrollRows(origin.y, 1, 1);
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(firstLayer), L"delete follows the first placement after it scrolls");
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer), L"same-image/same-z sibling survives exact deletion");
    }

    TEST_METHOD(KittyPlacementIdentitySurvivesIchAndRectangularCopy)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const auto page = _pDispatch->_pages.ActivePage();
        const auto vtRow = origin.y - page.Top() + 1;
        buffer.GetCursor().SetPosition({ 0, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        const auto layerId = _kitty()._placements.at({ 1u, 1u }).layerId;

        buffer.GetCursor().SetPosition({ 0, origin.y });
        _stateMachine->ProcessString(L"\x1b[@");
        _pDispatch->CopyRectangularArea(vtRow, 2, vtRow, 2, 1, vtRow, 6, 1);
        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->PlacementCoversColumn(layerId, 1), L"ICH moves the placement identity");
        VERIFY_IS_TRUE(slice->PlacementCoversColumn(layerId, 5), L"DECCRA copies the placement identity");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\");
        slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_TRUE(slice == nullptr || !slice->ContainsPlacement(layerId), L"exact delete removes every copied cell");
    }

    TEST_METHOD(KittyPlacementIdentitySurvivesReflow)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        buffer.GetCursor().SetPosition({ 3, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        const auto layerId = _kitty()._placements.at({ 1u, 1u }).layerId;

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);
        auto found = false;
        for (auto row = 0; row < reflowed->GetSize().Height(); ++row)
        {
            const auto* slice = DirectImageSlice(*reflowed, row);
            found |= slice && slice->ContainsPlacement(layerId);
        }
        VERIFY_IS_TRUE(found, L"reflow preserves the retained placement identity");
        VERIFY_ARE_EQUAL(size_t{ 1 }, reflowed->GetImages().Size());
        const auto& placement = reflowed->GetImages().All()[0];
        VERIFY_ARE_EQUAL(ImagePlacement::Key({ 1, layerId }), placement.Identity());
        VERIFY_ARE_EQUAL(3, placement.CellBounds().left, L"an unwrapped direct placement follows its source cells");
    }

    TEST_METHOD(KittyAnonymousRelativeCascadeErasesPixels)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        auto& buf = *_testGetSet->_textBuffer;
        const auto parentPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent red

        // Anonymous relative child (image 2, NO p=) at parent+(1,1).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,P=1,Q=1,H=1,V=1,f=24,s=1,v=1;AP8A\x1b\\"); // green
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._anonymousPlacements.size(), L"an anonymous relative placement is tracked for cascade");
        const auto* childSlice = DirectImageSlice(buf, parentPos.y + 1);
        VERIFY_IS_NOT_NULL(childSlice);
        VERIFY_ARE_EQUAL(2u, childSlice->ColumnOwner(parentPos.x + 1), L"anonymous child drew at parent+(1,1)");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // delete parent image 1
        VERIFY_IS_TRUE(_kitty()._anonymousPlacements.empty(), L"deleting the parent removes the anonymous child tracking");
        const auto* gone = DirectImageSlice(buf, parentPos.y + 1);
        VERIFY_IS_TRUE(gone == nullptr || gone->ColumnOwner(parentPos.x + 1) == 0, L"the anonymous child's pixels must be erased");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\"); // child image 2 deleted too
    }

    // Bug #29 (precise cascade): deleting a parent erases a registered relative child's pixels, but
    // an independent placement of the SAME child image must survive (not be cleared by a broad erase).
    TEST_METHOD(KittyChildPlacementCascadeKeepsSiblingImagePixels)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(3, 3);
        auto& buf = *_testGetSet->_textBuffer;
        const auto parentPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent (1,1)

        // Image 2 placed relative to (1,1) as (2,1), at parent+(1,0).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const auto relChildCol = parentPos.x + 1;
        const auto relChildRow = parentPos.y;
        const auto* relSlice = DirectImageSlice(buf, relChildRow);
        VERIFY_IS_NOT_NULL(relSlice);
        VERIFY_ARE_EQUAL(2u, relSlice->ColumnOwner(relChildCol), L"relative child of image 2 drew next to parent");

        // Image 2 ALSO placed independently (no parent) elsewhere as (2,2).
        _pDispatch->CursorPosition(9, 9);
        const auto indepPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,p=2,C=1;\x1b\\");
        const auto* indepSlice = DirectImageSlice(buf, indepPos.y);
        VERIFY_IS_NOT_NULL(indepSlice);
        VERIFY_ARE_EQUAL(2u, indepSlice->ColumnOwner(indepPos.x), L"independent placement of image 2 drew at the cursor");
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), _kitty()._placements.size());

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\"); // delete parent image 1
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size());
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 2u, 1u }), L"the relative child placement is removed");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 2u, 2u }), L"the independent placement survives");

        const auto* relGone = DirectImageSlice(buf, relChildRow);
        VERIFY_IS_TRUE(relGone == nullptr || relGone->ColumnOwner(relChildCol) == 0, L"the relative child's pixels must be erased");

        const auto* indepStill = DirectImageSlice(buf, indepPos.y);
        VERIFY_IS_NOT_NULL(indepStill);
        VERIFY_ARE_EQUAL(2u, indepStill->ColumnOwner(indepPos.x), L"the independent placement of image 2 must survive");
    }

    // Fix H1 (mutate-after-validate): a RELATIVE re-put that fails to resolve must NOT destroy the
    // existing placement. The prior code erased the old (i,p) placement and removed its registry
    // entry BEFORE resolving the new anchor, so a re-put resolving to ECYCLE/ENOPARENT/ETOODEEP
    // wiped a still-valid placement. This guards that a failed re-put leaves the placement intact.
    TEST_METHOD(KittyFailedRelativeRePutKeepsExistingPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // (1,1) normal (no parent)
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // (2,1) relative to (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());
        const auto before = _kitty()._placements.at({ 1u, 1u });

        _testGetSet->_response.clear();
        // Re-put (1,1) as a child of (2,1): 1 -> 2 -> 1 closes a cycle, so resolution fails.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,P=2,Q=1,C=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=1;ECYCLE:relative placement cycle\x1b\\");

        // The original (1,1) must still exist, unchanged (not destroyed by the failed re-put).
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size(), L"a failed re-put must not add or remove a placement");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 1u }), L"the existing placement must survive a failed relative re-put");
        const auto after = _kitty()._placements.at({ 1u, 1u });
        VERIFY_ARE_EQUAL(before.anchorCol, after.anchorCol, L"the surviving placement keeps its original anchor column");
        VERIFY_ARE_EQUAL(before.anchorRow, after.anchorRow, L"the surviving placement keeps its original anchor row");
        VERIFY_ARE_EQUAL(before.hasParent, after.hasParent, L"the surviving placement keeps its original (non-relative) parentage");
    }

    TEST_METHOD(KittyDeletePlacementKeepsCoResidentImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(3, 4); // 0-based row 2, col 3
        const auto pos1 = buf.GetCursor().GetPosition();
        // image1 (1,1): 1px red scaled to 4 cells => owns cols [pos1.x, pos1.x+4).
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,c=4,C=1;/wAA\x1b\\");
        const auto* row1 = DirectImageSlice(buf, pos1.y);
        VERIFY_IS_NOT_NULL(row1);
        VERIFY_ARE_EQUAL(1u, row1->ColumnOwner(pos1.x), L"image1 owns its left cell");
        VERIFY_ARE_EQUAL(1u, row1->ColumnOwner(pos1.x + 3), L"image1 owns its right cell");

        // image2 (2,1): 1px green scaled to 2 cells, placed one cell right on the SAME row, so it
        // overwrites image1's middle two cells (cols pos1.x+1, pos1.x+2). Independent (no parent).
        _pDispatch->CursorPosition(3, 5); // 0-based col pos1.x+1
        const auto pos2 = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,f=24,s=1,v=1,c=2,C=1;AP8A\x1b\\");
        const auto* row2 = DirectImageSlice(buf, pos2.y);
        VERIFY_IS_NOT_NULL(row2);
        VERIFY_ARE_EQUAL(2u, row2->ColumnOwner(pos1.x + 1), L"image2 took over the middle cells");
        VERIFY_ARE_EQUAL(2u, row2->ColumnOwner(pos1.x + 2), L"image2 took over the middle cells");

        // Delete image1's placement: only image1's cells must be erased; image2's must survive.
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\");
        const auto* after = DirectImageSlice(buf, pos1.y);
        VERIFY_IS_NOT_NULL(after, L"the slice survives because image2 still owns cells in it");
        VERIFY_ARE_EQUAL(0u, after->ColumnOwner(pos1.x), L"image1's left cell was erased");
        VERIFY_ARE_EQUAL(0u, after->ColumnOwner(pos1.x + 3), L"image1's right cell was erased");
        VERIFY_ARE_EQUAL(2u, after->ColumnOwner(pos1.x + 1), L"co-resident image2 must survive the owner-scoped erase");
        VERIFY_ARE_EQUAL(2u, after->ColumnOwner(pos1.x + 2), L"co-resident image2 must survive the owner-scoped erase");
        VERIFY_IS_TRUE(SliceContainsColor(after, 0, 255, 0), L"image2's green pixels must remain");
    }

    TEST_METHOD(KittyAnonymousRelativePlacementsAreBounded)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _pDispatch->CursorPosition(4, 4);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent (1,1)
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AP8A\x1b\\"); // store image 2 (green)

        // Each a=p,i=2,P=1,Q=1 (NO p=) creates an anonymous relative placement of image 2.
        for (uint32_t k = 0; k < KittyParser::MaxPlacements + 50; ++k)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=p,i=2,P=1,Q=1,H=1,V=1,C=1;\x1b\\");
        }
        VERIFY_IS_TRUE(_kitty()._anonymousPlacements.size() <= KittyParser::MaxPlacements,
                       L"anonymous relative placements must stay bounded by MaxPlacements");
    }

    TEST_METHOD(KittyDeletePlacementByIdAndPlacementId)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;

        _pDispatch->CursorPosition(3, 3);
        const auto posA = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // (1,1) red at A
        _pDispatch->CursorPosition(9, 9);
        const auto posB = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,C=1;\x1b\\"); // (1,2) at B
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        const auto* sliceA = DirectImageSlice(buf, posA.y);
        VERIFY_IS_NOT_NULL(sliceA);
        VERIFY_ARE_EQUAL(1u, sliceA->ColumnOwner(posA.x));
        const auto* sliceB = DirectImageSlice(buf, posB.y);
        VERIFY_IS_NOT_NULL(sliceB);
        VERIFY_ARE_EQUAL(1u, sliceB->ColumnOwner(posB.x));

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\"); // delete only placement (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size());
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 1u }), L"placement (1,1) is removed");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 2u }), L"placement (1,2) survives");

        const auto* goneA = DirectImageSlice(buf, posA.y);
        VERIFY_IS_TRUE(goneA == nullptr || goneA->ColumnOwner(posA.x) == 0, L"placement (1,1) pixels must be erased");
        const auto* stillB = DirectImageSlice(buf, posB.y);
        VERIFY_IS_NOT_NULL(stillB);
        VERIFY_ARE_EQUAL(1u, stillB->ColumnOwner(posB.x), L"placement (1,2) pixels must survive");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=5;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1,p=5;OK\x1b\\"); // image 1 still exists
    }

    TEST_METHOD(KittyDeleteLastPlacementRemovesImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _pDispatch->CursorPosition(3, 3);
        const auto pos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // only placement (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.size());
        const auto* slice = DirectImageSlice(buf, pos.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(1u, slice->ColumnOwner(pos.x));

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1,p=1;\x1b\\"); // delete the only placement
        VERIFY_IS_TRUE(_kitty()._placements.empty());
        const auto* gone = DirectImageSlice(buf, pos.y);
        VERIFY_IS_TRUE(gone == nullptr || gone->ColumnOwner(pos.x) == 0, L"the placement's pixels must be erased");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\"); // image deleted with its last placement
    }

    TEST_METHOD(KittyDeletePlacementCascadesToRelativeChildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _pDispatch->CursorPosition(4, 4);
        const auto parentPos = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // parent (1,1) red
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\"); // child (2,1) green rel (1,1)
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        const auto childCol = parentPos.x + 1;
        const auto* childSlice = DirectImageSlice(buf, parentPos.y);
        VERIFY_IS_NOT_NULL(childSlice);
        VERIFY_ARE_EQUAL(2u, childSlice->ColumnOwner(childCol));

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1,p=1;\x1b\\"); // delete (1,1) -> cascades to its child
        VERIFY_IS_TRUE(_kitty()._placements.empty(), L"deleting the parent placement cascades to its relative child");

        const auto* erased = DirectImageSlice(buf, parentPos.y);
        VERIFY_IS_TRUE(erased == nullptr || erased->ColumnOwner(parentPos.x) == 0, L"the parent placement's pixels must be erased");
        VERIFY_IS_TRUE(erased == nullptr || erased->ColumnOwner(childCol) == 0, L"the child placement's pixels must be erased");

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=2;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOENT:image not found\x1b\\"); // child image 2 deleted too
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\"); // parent image 1 deleted (last placement)
    }

    TEST_METHOD(KittyDeleteImageWithoutPlacementIdStillDeletesWholeImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buf = *_testGetSet->_textBuffer;
        _pDispatch->CursorPosition(3, 3);
        const auto posA = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\"); // (1,1) at A
        _pDispatch->CursorPosition(9, 9);
        const auto posB = buf.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,C=1;\x1b\\"); // (1,2) at B
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\"); // no p= -> whole-image delete
        VERIFY_IS_TRUE(_kitty()._placements.empty(), L"delete by id without p removes all of the image's placements");

        const auto* goneA = DirectImageSlice(buf, posA.y);
        VERIFY_IS_TRUE(goneA == nullptr || goneA->ColumnOwner(posA.x) == 0);
        const auto* goneB = DirectImageSlice(buf, posB.y);
        VERIFY_IS_TRUE(goneB == nullptr || goneB->ColumnOwner(posB.x) == 0);

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:image not found\x1b\\"); // whole image gone
    }

    TEST_METHOD(KittyGraphicsZIndexParsingClampsSignedValues)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=-999999999999,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=999999999999,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        VERIFY_ARE_EQUAL(INT32_MIN, _kitty()._placements.at({ 1u, 1u }).zIndex);
        VERIFY_ARE_EQUAL(INT32_MAX, _kitty()._placements.at({ 2u, 1u }).zIndex);
    }

    TEST_METHOD(KittyGraphicsZIndexUsesThreeRenderBands)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=-1073741825,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=-1073741824,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,z=0,f=24,s=1,v=1,C=1;AAD/\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto x = origin.x - slice->ColumnOffset();
        const auto behindBackground = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindBackground, x, 0);
        const auto behindText = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, x, 0);
        const auto aboveText = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, x, 0);
        VERIFY_IS_TRUE(behindBackground.rgbRed == 255 && behindBackground.rgbGreen == 0 && behindBackground.rgbBlue == 0);
        VERIFY_IS_TRUE(behindText.rgbRed == 0 && behindText.rgbGreen == 255 && behindText.rgbBlue == 0);
        VERIFY_IS_TRUE(aboveText.rgbRed == 0 && aboveText.rgbGreen == 0 && aboveText.rgbBlue == 255);
    }

    TEST_METHOD(KittyGraphicsSameZOrdersByImageIdNotTransmissionOrder)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=7,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=7,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_IS_TRUE(pixel.rgbRed == 0 && pixel.rgbGreen == 255 && pixel.rgbBlue == 0, L"higher image id must be on top at equal z");
    }

    TEST_METHOD(KittyGraphicsZLayersUseSourceOverAlpha)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=-1,f=32,s=1,v=1,C=1;/wAAgA==\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=-1,f=32,s=1,v=1,C=1;AP8AgA==\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(64), pixel.rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(128), pixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbBlue);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(192), pixel.rgbReserved);
    }

    TEST_METHOD(KittyGraphicsDeleteTopZLayerExposesLowerImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=2,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=2;\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_IS_TRUE(pixel.rgbRed == 255 && pixel.rgbGreen == 0 && pixel.rgbBlue == 0, L"deleting the top layer must reveal the lower layer");
    }

    TEST_METHOD(KittyGraphicsDeleteByZRemovesOnlyExactZAndKeepsData)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,z=2,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=z,z=2;\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto x = origin.x - slice->ColumnOffset();
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, x, 0).rgbRed);
        VERIFY_IS_FALSE(slice->HasPixels(ImageSlice::RenderPosition::AboveText), L"d=z must not leave the selected z layer");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(2), L"lowercase d=z must retain image data");
    }

    TEST_METHOD(KittyGraphicsDeleteByUppercaseZFreesOnlyAfterLastPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,z=2,C=1;\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=Z,z=1;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"a surviving placement must retain its shared image data");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 2u }));

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=Z,z=2;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"uppercase d=Z must free data after the final placement");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 2u }));
    }

    TEST_METHOD(KittyGraphicsDeleteByZCascadesRelativeChildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=7,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,z=8,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=z,z=7;\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 2u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"lowercase d=z keeps the selected parent's data");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(2), L"relative children are deleted with the selected parent");
    }

    TEST_METHOD(KittyGraphicsDeleteByZCascadesSameZChildBeforeLowerKey)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=7,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,P=2,Q=1,H=1,z=7,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=z,z=7;\x1b\\");

        VERIFY_IS_TRUE(_kitty()._placements.empty());
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(2), L"lowercase d=z keeps the selected parent's data");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"the lower-keyed same-z child must still be cascade-freed");
    }

    TEST_METHOD(KittyGraphicsDeleteByQMatchesViewportCellAndZ)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        const auto row = page.Top();
        buffer.GetCursor().SetPosition({ 0, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=3,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition({ 3, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,z=3,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        buffer.GetCursor().SetPosition({ 0, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,z=4,f=24,s=1,v=1,C=1;AAD/\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=q,x=1,y=1,z=3;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->Contains(1), L"d=q must delete the matching image/z placement");
        VERIFY_IS_TRUE(slice->Contains(2), L"d=q must preserve the same z at another cell");
        VERIFY_IS_TRUE(slice->Contains(3), L"d=q must preserve another z at the selected cell");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"lowercase d=q must retain image data");
    }

    TEST_METHOD(KittyGraphicsDeleteByQDistinguishesSameImageSameZPlacements)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        const auto row = page.Top();
        buffer.GetCursor().SetPosition({ 0, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=3,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition({ 3, row });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,z=3,C=1;\x1b\\");
        const auto firstLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
        const auto secondLayer = _kitty()._placements.at({ 1u, 2u }).layerId;

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=q,x=1,y=1,z=3;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(firstLayer));
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer), L"d=q preserves a non-intersecting placement with the same image and z");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._placements.count({ 1u, 1u }));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._placements.count({ 1u, 2u }));
    }

    TEST_METHOD(KittyGraphicsDeleteByQDistinguishesAnonymousPlacements)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        const auto row = page.Top();
        buffer.GetCursor().SetPosition({ 0, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=6,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition({ 3, row });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,z=6,C=1;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._anonymousPlacements.size());
        const auto firstLayer = _kitty()._anonymousPlacements[0].layerId;
        const auto secondLayer = _kitty()._anonymousPlacements[1].layerId;

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=q,x=1,y=1,z=6;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(firstLayer));
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer), L"anonymous p=0 placements receive distinct internal identities");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._anonymousPlacements.size());
        VERIFY_ARE_EQUAL(secondLayer, _kitty()._anonymousPlacements.front().layerId);
    }

    TEST_METHOD(KittyGraphicsDeleteByUppercaseQFreesData)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        buffer.GetCursor().SetPosition({ 0, page.Top() });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-3,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=Q,x=1,y=1,z=-3;\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1));
    }

    TEST_METHOD(KittyGraphicsZLayersSurviveScrollAndCellCopy)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        buffer.ScrollRows(origin.y, 1, 1);
        buffer.GetCursor().SetPosition({ origin.x, origin.y + 1 });
        _stateMachine->ProcessString(L"\x1b[@");

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_NOT_NULL(slice);
        const auto oldPixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x - slice->ColumnOffset(), 0);
        const auto movedPixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x + 1 - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), oldPixel.rgbReserved, L"ICH must clear the inserted cell in every z layer");
        VERIFY_IS_TRUE(movedPixel.rgbRed == 255 && movedPixel.rgbReserved == 255, L"the negative-z image must survive row and cell copies");
    }

    TEST_METHOD(KittyGraphicsLayerCopyKeepsSixelUntagged)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");
        til::CoordType sixelRow = -1;
        const auto* sixelSlice = FindFirstImageSlice(buffer, sixelRow);
        VERIFY_IS_NOT_NULL(sixelSlice);
        const til::point origin{ sixelSlice->ColumnOffset(), sixelRow };
        const auto sixelPlacement = std::ranges::find_if(buffer.GetImages().All(), [](const ImagePlacement& placement) {
            return placement.Identity().protocol == ImagePlacement::Key::Protocol::Sixel;
        });
        VERIFY_IS_TRUE(sixelPlacement != buffer.GetImages().All().end());
        const auto sixelKey = sixelPlacement->Identity();
        const auto sixelSurface = sixelPlacement->SurfacePointer();
        VERIFY_IS_TRUE(std::ranges::any_of(sixelSurface->Pixels(), [](const RGBQUAD pixel) { return pixel.rgbRed == 255; }));
        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const auto* originalKitty = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(originalKitty);
        VERIFY_ARE_EQUAL(1u, originalKitty->ColumnOwner(origin.x));

        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"\x1b[@");
        const auto* movedKitty = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(movedKitty);
        VERIFY_ARE_EQUAL(0u, movedKitty->ColumnOwner(origin.x));
        VERIFY_ARE_EQUAL(1u, movedKitty->ColumnOwner(origin.x + 1));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, origin.x + 1 - slice->ColumnOffset(), 0);
        VERIFY_IS_TRUE(pixel.rgbRed == 255 && pixel.rgbGreen == 0, L"deleting moved Kitty pixels must not erase co-moved Sixel pixels");
        VERIFY_ARE_EQUAL(0u, slice->ColumnOwner(origin.x + 1));
        const auto preservedSixel = std::ranges::find(buffer.GetImages().All(), sixelKey, &ImagePlacement::Identity);
        VERIFY_IS_TRUE(preservedSixel != buffer.GetImages().All().end());
        VERIFY_ARE_EQUAL(sixelSurface.get(), preservedSixel->SurfacePointer().get());
    }

    TEST_METHOD(KittyGraphicsOmittedZIndexDefaultsAboveText)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto x = origin.x - slice->ColumnOffset();
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, x, 0).rgbRed);
        VERIFY_IS_FALSE(slice->HasPixels(ImageSlice::RenderPosition::BehindText));
        VERIFY_IS_FALSE(slice->HasPixels(ImageSlice::RenderPosition::BehindBackground));
    }

    TEST_METHOD(KittyGraphicsRelativePlacementUsesZIndex)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,z=-1,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x + 1 - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbGreen);
    }

    TEST_METHOD(KittyGraphicsZLayersSurviveDECCRA)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        const auto page = _pDispatch->_pages.ActivePage();
        const auto vtRow = origin.y - page.Top() + 1;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _pDispatch->CopyRectangularArea(vtRow, origin.x + 1, vtRow, origin.x + 1, 1, vtRow, origin.x + 6, 1);

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto copied = SlicePixelAt(slice, ImageSlice::RenderPosition::BehindText, origin.x + 5 - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), copied.rgbRed);
    }

    TEST_METHOD(KittyGraphicsDeleteAllErasesEveryOverlappingLayer)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,z=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=A;\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(slice == nullptr || (!slice->Contains(1) && !slice->Contains(2)));
    }

    TEST_METHOD(KittyGraphicsTransparentLayerRetainsDeletionOwnership)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-1,f=32,s=1,v=1,C=1;AAAAAA==\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->Contains(1), L"transparent placement cells still participate in deletion");
        VERIFY_IS_FALSE(slice->HasPixels(ImageSlice::RenderPosition::BehindText));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\");
        slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_TRUE(slice == nullptr || !slice->Contains(1));
    }

    TEST_METHOD(KittyGraphicsZLayersSurviveReflow)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        buffer.GetCursor().SetPosition({ 3, origin.y });
        _stateMachine->ProcessString(L"X");
        buffer.GetCursor().SetPosition({ 3, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);
        auto found = false;
        for (auto row = 0; row < reflowed->GetSize().Height() && !found; ++row)
        {
            if (const auto* slice = DirectImageSlice(*reflowed, row))
            {
                for (const auto& pixel : slice->Pixels(ImageSlice::RenderPosition::BehindText))
                {
                    found |= pixel.rgbRed == 255 && pixel.rgbReserved == 255;
                }
            }
        }
        VERIFY_IS_TRUE(found, L"reflow must preserve negative-z layer pixels");
        VERIFY_ARE_EQUAL(3, reflowed->GetImages().All()[0].CellBounds().left);
    }

    TEST_METHOD(KittyGraphicsDeleteOnePreservesOther)
    {
        // Different rows: the default cursor advance drops image 2 onto a later row.
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // red
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1;AP8A\x1b\\"); // green
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"deleted image must be erased (different rows)");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"other image must survive (different rows)");

        // Same row: C=1 pins the cursor so both placements land on one row; deleting one
        // must spare the other's columns -- per-column ownership, not a per-row clear.
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=1,r=1,C=1;/wAA\x1b\\"); // red, C=1 don't move cursor
        _stateMachine->ProcessString(L"\x1b[2C"); // move cursor right, staying on the same row
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,f=24,s=1,v=1,c=1,r=1,C=1;AP8A\x1b\\"); // green, C=1 don't move cursor
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"deleted image must be erased (same row)");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"other image must survive (same row)");
    }

    TEST_METHOD(KittyDeleteAllPreservesSixel)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~~~~\x1b\\"); // Sixel red (id 0)
        _stateMachine->ProcessString(L"\r\n\r\n\r\n"); // move below the Sixel rows
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;AP8A\x1b\\"); // Kitty green
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"Kitty image must be erased");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"co-resident Sixel must survive a Kitty delete-all");
    }

    TEST_METHOD(KittyDeleteSameRowPreservesSixel)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~~~~\x1b\\"); // Sixel red (id 0) at cols 0..
        _stateMachine->ProcessString(L"\x1b[1;30H"); // back to the same row, further right
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,c=1,r=1,C=1;AP8A\x1b\\"); // Kitty green
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"Kitty image must be erased");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"same-row Sixel must survive a Kitty delete");
    }

    TEST_METHOD(KittyScrollThenDeleteErases)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // red
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\r\n\r\n"); // scroll the placement up a couple rows
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"delete must erase after scroll");
    }

    TEST_METHOD(KittyDeleteAllPreservesText)
    {
        _testGetSet->PrepData();
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"hello");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\"); // red image
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"image must be erased");
        VERIFY_ARE_EQUAL(L'h', _testGetSet->_textBuffer->GetRowByOffset(origin.y).GlyphAt(origin.x).front(), L"text must survive a Kitty delete-all");
    }

    TEST_METHOD(KittyRetransmitErasesOldExtent)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1;/wAA/wAA\x1b\\"); // 2px wide red
        _stateMachine->ProcessString(L"\x1b[1;1H");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;AP8A\x1b\\"); // replace: 1px green, store only
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"old pixels must be erased on retransmit");
        VERIFY_ARE_EQUAL(0, CountImageRows(*_testGetSet->_textBuffer)); // store-only: nothing drawn
    }

    TEST_METHOD(KittySixelReclaimsColumnsSurvivesDelete)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,C=1;AP8AAP8A\x1b\\"); // Kitty green over cols
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~~~~\x1b\\"); // Sixel red same row reclaims cols
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"Sixel-reclaimed cols must survive Kitty delete-all");
    }

    TEST_METHOD(KittySparseSixelOverKittyNoOrphan)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=2,v=1,C=1;AP8AAP8A\x1b\\"); // Kitty green, 2 cols
        _stateMachine->ProcessString(L"\x1bPq#0;2;100;0;0~$#0?~\x1b\\"); // Sixel red col0, transparent col1
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"no ownerless Kitty pixel may linger under a sparse Sixel");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"Sixel opaque pixels survive");
    }

    TEST_METHOD(KittyGraphicsEvictionErasesPixels)
    {
        _testGetSet->PrepData();
        // Display id 1 (a=T) as a visible red pixel so it has on-screen pixels.
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"id 1 must be registered.");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"id 1 must be drawn before eviction.");
        VERIFY_ARE_EQUAL(1, CountImageRows(*_testGetSet->_textBuffer));

        // Fill the registry with placed images so the unplaced-first eviction policy
        // must eventually evict id 1 as the least-recently used placed image.
        for (auto n = 2; n <= static_cast<int>(KittyParser::MaxImages); ++n)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=" + std::to_wstring(n) + L",q=2,f=24,s=1,v=1,C=1;AAAA\x1b\\");
        }
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=" + std::to_wstring(KittyParser::MaxImages + 1) + L",q=2,f=24,s=1,v=1,C=1;AAAA\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"id 1 must be evicted from the registry.");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"Eviction must un-draw id 1's on-screen pixels, not just the registry entry.");
        VERIFY_IS_FALSE(std::ranges::any_of(_testGetSet->_textBuffer->GetImages().All(), [](const ImagePlacement& placement) {
                            return placement.Identity().imageId == 1;
                        }),
                        L"No orphaned id 1 layer may remain after eviction.");
    }

    TEST_METHOD(KittyGraphicsQuotaEvictionCascadesRelativeChildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        // Fill the registry with placed images so the repaired unplaced-first policy
        // reaches the oldest placed parent and exercises its relative cascade.
        for (auto id = 3u; id <= KittyParser::MaxImages; ++id)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=" + std::to_wstring(id) + L",q=2,f=24,s=1,v=1,C=1;AAAA\x1b\\");
        }
        VERIFY_ARE_EQUAL(KittyParser::MaxImages, _kitty()._images.size());

        VERIFY_IS_TRUE(_kitty()._registerImage(KittyParser::MaxImages + 1, KittyParser::Image{}));
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"the oldest parent is evicted");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(2), L"normal admission cascades its relative child");
        VERIFY_IS_TRUE(_kitty()._placements.empty());
        VERIFY_ARE_EQUAL(KittyParser::MaxImages - 1, _kitty()._images.size());
    }

    TEST_METHOD(KittyGraphicsEraseDisplayClearsPlacementsButKeepsImage)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;

        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,c=1,r=1,C=1;/wAA\x1b\\");
        VERIFY_IS_TRUE(_kitty()._placements.contains({ 1u, 1u }), L"sanity: the placement was registered");
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0), L"sanity: the image was drawn");

        _stateMachine->ProcessString(L"\x1b[2J");

        VERIFY_IS_FALSE(_kitty()._placements.contains({ 1u, 1u }), L"erasing the display must drop the placement");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"and the pixels must be gone");
        VERIFY_IS_TRUE(_kitty()._images.contains(1u), L"but the image data is kept, so a=p can redisplay it");

        // Prove the retained data is actually usable rather than merely present.
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,c=1,r=1,C=1;\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the cleared image redisplays from retained data");
    }

    TEST_METHOD(KittyGraphicsWideningReflowPreservesJoinedRowLayers)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();

        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"A");
        buffer.GetCursor().SetPosition(origin);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=-1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.GetMutableRowByOffset(origin.y).SetWrapForced(true);

        const til::point secondRow{ origin.x, origin.y + 1 };
        buffer.GetCursor().SetPosition(secondRow);
        _stateMachine->ProcessString(L"B");
        buffer.GetCursor().SetPosition(secondRow);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,z=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        auto reflowed = std::make_unique<TextBuffer>(
            til::size{ buffer.GetSize().Width() * 2, buffer.GetSize().Height() },
            TextAttribute{},
            0,
            false,
            &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);

        auto foundBoth = false;
        for (auto y = 0; y < reflowed->GetSize().Height(); ++y)
        {
            if (const auto* slice = DirectImageSlice(*reflowed, y))
            {
                foundBoth |= slice->Contains(1) && slice->Contains(2);
            }
        }
        VERIFY_IS_TRUE(foundBoth, L"layers from both rows must survive when widening joins wrapped rows");
    }

    TEST_METHOD(MixedGraphicsHardResetPreservesSixelAndUniqueIdentity)
    {
        _testGetSet->PrepData();
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;100;0;0~\x1b\\");
        const auto firstKey = buffer.GetImages().All().front().Identity();
        const auto firstSurface = buffer.GetImages().All().front().SurfacePointer();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        _pDispatch->HardReset(false);

        auto images = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 1 }, images.size(), L"a Kitty reset must remove only Kitty placements");
        VERIFY_ARE_EQUAL(firstKey, images.front().Identity());
        VERIFY_ARE_EQUAL(firstSurface.get(), images.front().SurfacePointer().get());

        buffer.GetCursor().SetPosition({ 10, 25 });
        _stateMachine->ProcessString(L"\x1bP0;1q#0;2;0;0;100~\x1b\\");
        images = buffer.GetImages().All();
        VERIFY_ARE_EQUAL(size_t{ 2 }, images.size());
        const auto second = std::ranges::find_if(images, [&](const auto& placement) {
            return placement.Identity().protocol == ImagePlacement::Key::Protocol::Sixel && placement.Identity() != firstKey;
        });
        VERIFY_IS_TRUE(second != images.end(), L"parser recreation must allocate a new Sixel collection identity");
        const auto first = std::ranges::find(images, firstKey, &ImagePlacement::Identity);
        VERIFY_IS_TRUE(first != images.end());
        if (first != images.end())
        {
            VERIFY_ARE_EQUAL(firstSurface.get(), first->SurfacePointer().get(), L"new Sixel output must not replace preserved output");
        }
    }

    TEST_METHOD(KittyAnonymousVirtualParentDeleteCascadesNamedChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point parentPosition{ 5, 5 };
        buffer.GetCursor().SetPosition(parentPosition);
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        const til::point childPosition{ parentPosition.x + 1, parentPosition.y };
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, childPosition.y)->ColumnOwner(childPosition.x));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");

        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }));
        VERIFY_IS_FALSE(_kitty()._images.contains(2u));
        const auto* slice = DirectImageSlice(buffer, childPosition.y);
        VERIFY_IS_TRUE(slice == nullptr || slice->ColumnOwner(childPosition.x) != 2u);
    }

    TEST_METHOD(KittyAnonymousVirtualParentRetransmitAndReputCascadeNamedChild)
    {
        const auto createParentAndChild = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            auto& buffer = *_testGetSet->_textBuffer;
            buffer.GetCursor().SetPosition({ 5, 5 });
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        };

        createParentAndChild();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;AAD/\x1b\\");
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }), L"retransmitting an anonymous virtual parent cascades its named child");
        VERIFY_IS_FALSE(_kitty()._images.contains(2u));

        _kitty()._clearImages();
        createParentAndChild();
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,c=1,r=1;\x1b\\");
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }), L"re-putting an anonymous virtual parent cascades its named child");
        VERIFY_IS_FALSE(_kitty()._images.contains(2u));
    }

    TEST_METHOD(KittyAnonymousVirtualParentEvictionCascadesNamedChild)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 5, 5 });
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        buffer.GetCursor().SetPosition({ 0, 0 });
        for (auto id = 3u; id <= KittyParser::MaxImages; ++id)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=" + std::to_wstring(id) + L",q=2,f=24,s=1,v=1,C=1;AAAA\x1b\\");
        }
        VERIFY_IS_TRUE(_kitty()._registerImage(KittyParser::MaxImages + 1, KittyParser::Image{}));
        VERIFY_IS_FALSE(_kitty()._images.contains(1u));
        VERIFY_IS_FALSE(_kitty()._images.contains(2u), L"evicting an anonymous virtual parent cascades the named child");
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }));
    }

    TEST_METHOD(KittyAnonymousVirtualParentSurvivesDeleteAllException)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        buffer.GetCursor().SetPosition({ 5, 5 });
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=a;\x1b\\");
        VERIFY_IS_TRUE(_kitty()._virtualIds.contains({ 1u, 0u }), L"d=a retains the anonymous virtual parent");
        VERIFY_IS_TRUE(_kitty()._images.contains(1u));
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }), L"d=a still removes the physical child");
    }

    TEST_METHOD(KittyAnonymousCascadeFailureRestoresDeleteReputAndEviction)
    {
        const til::point parent{ 10, 10 };
        const til::point child{ parent.x + 1, parent.y };
        const til::point grandchild{ parent.x + 2, parent.y + 1 };
        const auto setup = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            _kitty()._clearImages();
            auto& buffer = *_testGetSet->_textBuffer;
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
            buffer.GetCursor().SetPosition(parent);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        };
        const auto verify = [&]() {
            const auto& buffer = *_testGetSet->_textBuffer;
            VERIFY_IS_TRUE(_kitty()._virtualIds.contains({ 1u, 0u }));
            VERIFY_IS_TRUE(_kitty()._placements.contains({ 2u, 1u }));
            VERIFY_IS_TRUE(_kitty()._placements.contains({ 3u, 1u }));
            VERIFY_IS_TRUE(_kitty()._images.contains(1u));
            VERIFY_IS_TRUE(_kitty()._images.contains(2u));
            VERIFY_IS_TRUE(_kitty()._images.contains(3u));
            VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
            VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
            VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, grandchild.y)->ColumnOwner(grandchild.x));
            VERIFY_IS_FALSE(_kitty()._testCascadeFailureAfterEraseCountdown.has_value());
        };

        setup();
        _kitty()._testCascadeFailureAfterEraseCountdown = 0;
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1;\x1b\\");
        verify();

        setup();
        _kitty()._testCascadeFailureAfterEraseCountdown = 0;
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,c=1,r=1;\x1b\\");
        verify();

        setup();
        _testGetSet->_textBuffer->GetCursor().SetPosition({ 0, 0 });
        for (auto id = 4u; id <= KittyParser::MaxImages; ++id)
        {
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=" + std::to_wstring(id) + L",q=2,f=24,s=1,v=1,C=1;AAAA\x1b\\");
        }
        _kitty()._testCascadeFailureAfterEraseCountdown = 0;
        VERIFY_THROWS(_kitty()._registerImage(KittyParser::MaxImages + 1, KittyParser::Image{}), std::bad_alloc);
        verify();
    }

    TEST_METHOD(KittyNamedVirtualReputCascadesChildrenAndRollsBackFailure)
    {
        const til::point parent{ 10, 10 };
        const til::point child{ parent.x + 1, parent.y };
        const til::point grandchild{ parent.x + 2, parent.y + 1 };
        const auto setup = [&]() {
            _testGetSet->PrepData();
            _testGetSet->_cellSize = { 1, 1 };
            _kitty()._clearImages();
            auto& buffer = *_testGetSet->_textBuffer;
            _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
            buffer.GetCursor().SetPosition(parent);
            _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
            _stateMachine->ProcessString(Placeholder());
            _stateMachine->ProcessString(L"\x1b[0m");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
            _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        };
        const auto verify = [&]() {
            const auto& buffer = *_testGetSet->_textBuffer;
            VERIFY_IS_TRUE(_kitty()._virtualIds.contains({ 1u, 1u }));
            VERIFY_IS_TRUE(_kitty()._placements.contains({ 2u, 1u }));
            VERIFY_IS_TRUE(_kitty()._placements.contains({ 3u, 1u }));
            VERIFY_IS_TRUE(_kitty()._images.contains(1u));
            VERIFY_IS_TRUE(_kitty()._images.contains(2u));
            VERIFY_IS_TRUE(_kitty()._images.contains(3u));
            VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
            VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
            VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, grandchild.y)->ColumnOwner(grandchild.x));
            VERIFY_IS_FALSE(_kitty()._testCascadeFailureAfterEraseCountdown.has_value());
        };

        setup();
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=1,c=1,r=1;\x1b\\");
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 2u, 1u }));
        VERIFY_IS_FALSE(_kitty()._placements.contains({ 3u, 1u }));
        VERIFY_IS_FALSE(_kitty()._images.contains(2u));
        VERIFY_IS_FALSE(_kitty()._images.contains(3u));
        const auto* oldSlice = DirectImageSlice(*_testGetSet->_textBuffer, parent.y);
        VERIFY_IS_TRUE(oldSlice == nullptr || oldSlice->ColumnOwner(parent.x) != 1u);

        setup();
        _kitty()._testCascadeFailureAfterEraseCountdown = 0;
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=1,c=1,r=1;\x1b\\");
        verify();
    }

    TEST_METHOD(KittyPhysicalReputFailureRestoresCursorAndDescendants)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point textPosition{ 1, 1 };
        const til::point parent{ 10, 10 };
        const til::point child{ parent.x + 1, parent.y };
        const til::point grandchild{ parent.x + 2, parent.y + 1 };
        buffer.GetCursor().SetPosition(textPosition);
        _stateMachine->ProcessString(L"K");
        buffer.GetCursor().SetPosition(parent);
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");

        const til::point attemptedParent{ 20, 15 };
        buffer.GetCursor().SetPosition(attemptedParent);
        const auto cursorBeforeAttempt = buffer.GetCursor().GetPosition();
        _kitty()._testMovePlacementFailureCountdown = 0;
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=1,c=1,r=1;\x1b\\");

        VERIFY_ARE_EQUAL(cursorBeforeAttempt, buffer.GetCursor().GetPosition());
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, parent.y)->ColumnOwner(parent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, child.y)->ColumnOwner(child.x));
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, grandchild.y)->ColumnOwner(grandchild.x));
        const auto& childPlacement = _kitty()._placements.at({ 2u, 1u });
        const auto& grandchildPlacement = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(child.x, childPlacement.anchorCol);
        VERIFY_ARE_EQUAL(child.y, childPlacement.anchorRow);
        VERIFY_ARE_EQUAL(grandchild.x, grandchildPlacement.anchorCol);
        VERIFY_ARE_EQUAL(grandchild.y, grandchildPlacement.anchorRow);
        VERIFY_ARE_EQUAL(L'K', buffer.GetRowByOffset(textPosition.y).GlyphAt(textPosition.x).front());
        VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value());
    }

    TEST_METHOD(KittyPlaceholderSplitMarksEraseStaleFragmentWhenCompletedCellIsOutsideGrid)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1,c=1,r=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(BufferContainsColor(buffer, 255, 0, 0));

        _stateMachine->ProcessString(L"\x0305\x030D"); // completed cell is row 0, column 1: outside 1x1
        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_TRUE(slice == nullptr || slice->ColumnOwner(origin.x) == 0u, L"re-resolving to no tile must erase the stale fragment");
        const auto* metadata = buffer.GetRowByOffset(origin.y).GetImageCellRef(origin.x);
        VERIFY_IS_NOT_NULL(metadata);
        VERIFY_ARE_EQUAL(0u, metadata->layerId, L"a no-tile completed grapheme cannot retain old layer ownership");
    }

    TEST_METHOD(KittyPlaceholderSplitMarksReplaceStaleFragmentWhenIdentityChanges)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, origin.y)->ColumnOwner(origin.x));

        auto& row = buffer.GetMutableRowByOffset(origin.y);
        RowWriteState marks{
            .text = L"\x0305",
            .columnBegin = origin.x + 1,
        };
        row.ReplaceText(marks);
        auto attributes = row.GetAttrByColumn(origin.x);
        attributes.SetForeground(RGB(0, 0, 2));
        row.ReplaceAttributes(origin.x, origin.x + 1, attributes);
        _kitty().RenderPlaceholders(L"\x0305", origin.y, origin.x + 1);
        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(2u, slice->ColumnOwner(origin.x), L"the completed cell must replace image 1 with image 2");
        VERIFY_IS_FALSE(slice->Contains(1), L"the old image identity must leave no stale fragment");
    }

    TEST_METHOD(KittyPlaceholderSplitMarksReplaceStaleFragmentWhenLayerChanges)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,U=1,i=1,p=2,c=1,r=1;\x1b\\");
        const auto oldLayer = _kitty()._virtualIds.at({ 1u, 1u }).layerId;
        const auto newLayer = _kitty()._virtualIds.at({ 1u, 2u }).layerId;
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        VERIFY_IS_TRUE(DirectImageSlice(buffer, origin.y)->ContainsPlacement(oldLayer));

        auto& row = buffer.GetMutableRowByOffset(origin.y);
        RowWriteState marks{
            .text = L"\x0305",
            .columnBegin = origin.x + 1,
        };
        row.ReplaceText(marks);
        auto attributes = row.GetAttrByColumn(origin.x);
        attributes.SetUnderlineColor(RGB(0, 0, 2));
        row.ReplaceAttributes(origin.x, origin.x + 1, attributes);
        _kitty().RenderPlaceholders(L"\x0305", origin.y, origin.x + 1);

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(oldLayer), L"the old virtual layer must leave no stale fragment");
        VERIFY_IS_TRUE(slice->ContainsPlacement(newLayer), L"the completed cell must move to the new virtual layer");
    }

    TEST_METHOD(KittyVirtualParentMoveAllocationFailureRollsBackRecursiveDescendants)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point oldParent{ 10, 10 };
        const til::point attemptedParent{ 3, 3 };
        buffer.GetCursor().SetPosition(oldParent);
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        const til::point oldChild{ oldParent.x + 1, oldParent.y };
        const til::point oldGrandchild{ oldParent.x + 2, oldParent.y + 1 };

        _kitty()._testMovePlacementFailureCountdown = 1;
        buffer.GetCursor().SetPosition(attemptedParent);
        const auto cursorBeforeAttempt = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(Placeholder());

        const auto anchor = _kitty()._deriveVirtualPlacementAnchor(1, 1);
        VERIFY_IS_TRUE(anchor.has_value());
        VERIFY_ARE_EQUAL(oldParent, *anchor, L"the failed transaction must not publish the new parent fragment");
        const auto* oldSlice = DirectImageSlice(buffer, oldChild.y);
        VERIFY_IS_NOT_NULL(oldSlice);
        VERIFY_ARE_EQUAL(2u, oldSlice->ColumnOwner(oldChild.x), L"the child remains at its original anchor after rollback");
        const auto* oldGrandchildSlice = DirectImageSlice(buffer, oldGrandchild.y);
        VERIFY_IS_NOT_NULL(oldGrandchildSlice);
        VERIFY_ARE_EQUAL(3u, oldGrandchildSlice->ColumnOwner(oldGrandchild.x), L"the grandchild remains at its original anchor after rollback");
        VERIFY_IS_FALSE(_kitty()._testMovePlacementFailureCountdown.has_value(), L"the one-shot failure injection must disarm after the transaction");
        const auto* attemptedMetadata = buffer.GetRowByOffset(attemptedParent.y).GetImageCellRef(attemptedParent.x);
        VERIFY_IS_NULL(attemptedMetadata, L"rollback removes uncommitted placeholder metadata");
        VERIFY_ARE_EQUAL(std::wstring{ L" " }, std::wstring{ buffer.GetRowByOffset(attemptedParent.y).GlyphAt(attemptedParent.x) });
        VERIFY_ARE_EQUAL(cursorBeforeAttempt, buffer.GetCursor().GetPosition());
    }

    TEST_METHOD(KittyPlaceholderSplitMarksRollbackRestoresMetadataAndDescendants)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const til::point textPosition{ 1, 1 };
        const til::point firstParent{ 10, 10 };
        const til::point secondParent{ 20, 10 };
        buffer.GetCursor().SetPosition(textPosition);
        _stateMachine->ProcessString(L"K");
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,p=1,f=24,s=2,v=1,c=2,r=1;/wAAAP8A\x1b\\");

        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        buffer.GetCursor().SetPosition(firstParent);
        _stateMachine->ProcessString(Placeholder());
        const auto oldMetadata = *buffer.GetRowByOffset(firstParent.y).GetImageCellRef(firstParent.x);
        buffer.GetCursor().SetPosition(secondParent);
        _stateMachine->ProcessString(Placeholder());

        _stateMachine->ProcessString(L"\x1b[0m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=3,V=0,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=3,p=1,P=2,Q=1,H=1,V=1,f=24,s=1,v=1,C=1;AAD/\x1b\\");
        const til::point oldChild{ firstParent.x + 3, firstParent.y };
        const til::point oldGrandchild{ firstParent.x + 4, firstParent.y + 1 };
        const auto oldChildSurface = _kitty()._images.at(2).surface;
        const auto oldGrandchildSurface = _kitty()._images.at(3).surface;
        const auto oldChildRendered = _kitty()._images.at(2).hasRenderedPlacements;
        const auto oldGrandchildRendered = _kitty()._images.at(3).hasRenderedPlacements;

        _kitty()._testMovePlacementFailureCountdown = 3;
        buffer.GetCursor().SetPosition({ firstParent.x + 1, firstParent.y });
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m\x1b[58:2::0:0:1m");
        _stateMachine->ProcessString(L"\x0305\x030E");

        const auto* restoredMetadata = buffer.GetRowByOffset(firstParent.y).GetImageCellRef(firstParent.x);
        VERIFY_IS_NOT_NULL(restoredMetadata);
        VERIFY_ARE_EQUAL(oldMetadata.layerId, restoredMetadata->layerId);
        VERIFY_ARE_EQUAL(oldMetadata.column, restoredMetadata->column);
        VERIFY_ARE_EQUAL(oldMetadata.row, restoredMetadata->row);
        VERIFY_ARE_EQUAL(oldMetadata.imageIdHighByte, restoredMetadata->imageIdHighByte);
        VERIFY_IS_TRUE(restoredMetadata->valid);
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, firstParent.y)->ColumnOwner(firstParent.x));
        VERIFY_ARE_EQUAL(2u, DirectImageSlice(buffer, oldChild.y)->ColumnOwner(oldChild.x));
        VERIFY_ARE_EQUAL(3u, DirectImageSlice(buffer, oldGrandchild.y)->ColumnOwner(oldGrandchild.x));
        const auto& child = _kitty()._placements.at({ 2u, 1u });
        const auto& grandchild = _kitty()._placements.at({ 3u, 1u });
        VERIFY_ARE_EQUAL(oldChild.x, child.anchorCol);
        VERIFY_ARE_EQUAL(oldChild.y, child.anchorRow);
        VERIFY_ARE_EQUAL(oldGrandchild.x, grandchild.anchorCol);
        VERIFY_ARE_EQUAL(oldGrandchild.y, grandchild.anchorRow);
        VERIFY_ARE_EQUAL(oldChildSurface.get(), _kitty()._images.at(2).surface.get());
        VERIFY_ARE_EQUAL(oldGrandchildSurface.get(), _kitty()._images.at(3).surface.get());
        VERIFY_ARE_EQUAL(oldChildRendered, _kitty()._images.at(2).hasRenderedPlacements);
        VERIFY_ARE_EQUAL(oldGrandchildRendered, _kitty()._images.at(3).hasRenderedPlacements);

        buffer.GetCursor().SetPosition({ firstParent.x + 1, firstParent.y });
        _stateMachine->ProcessString(Placeholder());
        const auto* inherited = buffer.GetRowByOffset(firstParent.y).GetImageCellRef(firstParent.x + 1);
        VERIFY_IS_NOT_NULL(inherited);
        VERIFY_ARE_EQUAL(oldMetadata.layerId, inherited->layerId);
        VERIFY_ARE_EQUAL(oldMetadata.row, inherited->row);
        VERIFY_ARE_EQUAL(oldMetadata.column + 1, inherited->column);
        VERIFY_ARE_EQUAL(1u, DirectImageSlice(buffer, firstParent.y)->ColumnOwner(firstParent.x + 1));
        VERIFY_ARE_EQUAL(L'K', buffer.GetRowByOffset(textPosition.y).GlyphAt(textPosition.x).front());
    }

    TEST_METHOD(KittyAnimationFrameLocalMediaAreOffByDefault)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=80,f=24,s=1,v=1;AAAA\x1b\\");
        const auto orderBefore = _kitty()._imageOrder;
        const auto bytesBefore = _kitty()._retainedBytes();
        const std::wstring_view cases[]{
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=f;L3RtcC94\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=s;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=f,o=z;L3RtcC94\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=x;AAAA\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=t,m=1;L3Rtc\x1b\\",
            L"\x1b_Ga=f,i=80,f=24,s=1,v=1,t=x,m=1;AAAA\x1b\\",
        };

        for (const auto sequence : cases)
        {
            _stateMachine->ProcessString(sequence);
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=80;EINVAL:unsupported transmission medium\x1b\\");
        }

        VERIFY_ARE_EQUAL(0, _testGetSet->_readLocalFileCallCount);
        VERIFY_ARE_EQUAL(0, _testGetSet->_readSharedMemoryCallCount);
        VERIFY_ARE_EQUAL(0, _testGetSet->_deleteLocalFileCallCount);
        VERIFY_ARE_EQUAL(0, _testGetSet->_decodeImageCallCount);
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._frameCount(_kitty()._images.at(80)));
        VERIFY_IS_TRUE(orderBefore == _kitty()._imageOrder);
        VERIFY_ARE_EQUAL(bytesBefore, _kitty()._retainedBytes());
        VERIFY_IS_FALSE(_kitty()._chunkActive);
        VERIFY_IS_TRUE(_kitty()._chunkPayload.empty());
    }

    TEST_METHOD(KittyAnimationFrameLoadsRawLocalMedia)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=81,f=24,s=1,v=1;AAAA\x1b\\");

        _testGetSet->_kittyFileBytes = { 0, 255, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=81,f=24,s=1,v=1,t=f,O=7,S=3;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=81;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(7), _testGetSet->_lastKittyFileOffset);
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(3), _testGetSet->_lastKittyFileSize);

        _testGetSet->_kittyFileBytes = { 0, 0, 255 };
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=81,f=24,s=1,v=1,t=t;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=81;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_deleteLocalFileCallCount);

        _testGetSet->_kittySharedMemoryBytes = { 9, 9, 255, 0, 0 };
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=81,f=24,s=1,v=1,t=s,O=2;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=81;OK\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(2), _testGetSet->_lastKittySharedMemoryOffset);
        VERIFY_ARE_EQUAL(static_cast<uint64_t>(3), _testGetSet->_lastKittySharedMemorySize);

        const auto& frames = _kitty()._images.at(81).animationFrames;
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), frames.size());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frames[0].pixels->front().rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frames[1].pixels->front().rgbBlue);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frames[2].pixels->front().rgbRed);
    }

    TEST_METHOD(KittyAnimationFrameLoadsPngLocalMedia)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=82,f=24,s=2,v=2;AAAAAAAAAAAAAAAA\x1b\\");
        _testGetSet->_kittyFileBytes = { 0x89, 0x50, 0x4e, 0x47 };

        _stateMachine->ProcessString(L"\x1b_Ga=f,i=82,f=100,t=f;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=82;OK\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=82,f=100,t=t;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=82;OK\x1b\\");

        _testGetSet->_kittySharedMemoryBytes = { 0x89, 0x50, 0x4e, 0x47 };
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=82,f=100,t=s,S=4;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=82;OK\x1b\\");

        VERIFY_ARE_EQUAL(3, _testGetSet->_decodeImageCallCount);
        VERIFY_ARE_EQUAL(1, _testGetSet->_deleteLocalFileCallCount);
        const auto& frames = _kitty()._images.at(82).animationFrames;
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), frames.size());
        for (const auto& frame : frames)
        {
            VERIFY_ARE_EQUAL(static_cast<size_t>(4), frame.pixels->size());
            VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame.pixels->front().rgbBlue);
        }
    }

    TEST_METHOD(KittyAnimationFrameLoadsZlibLocalMediaAndChunksNames)
    {
        const std::vector<uint8_t> c12{ 0x78, 0xda, 0x63, 0x64, 0x62, 0x66, 0x61, 0x65, 0x63, 0xe7, 0xe0, 0xe4, 0xe2, 0xe6, 0x01, 0x00, 0x01, 0x78, 0x00, 0x4f };
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=83,f=24,s=2,v=2;AAAAAAAAAAAAAAAA\x1b\\");

        _testGetSet->_kittyFileBytes = c12;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=83,f=24,s=2,v=2,t=f,o=z,m=1;L3Rtc\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"a chunked file name must not be read before its final chunk.");
        _stateMachine->ProcessString(L"\x1b_Ga=f,m=0;C94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=83;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_readLocalFileCallCount);

        _stateMachine->ProcessString(L"\x1b_Ga=f,i=83,f=24,s=2,v=2,t=t,o=z;L3RtcC94\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=83;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_deleteLocalFileCallCount);

        _testGetSet->_kittySharedMemoryBytes = c12;
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=83,f=24,s=2,v=2,t=s,S=20,o=z,m=1;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=83;OK\x1b\\");
        VERIFY_ARE_EQUAL(1, _testGetSet->_readSharedMemoryCallCount, L"m= is ignored for a shared-memory resource name.");

        const auto& frames = _kitty()._images.at(83).animationFrames;
        VERIFY_ARE_EQUAL(static_cast<size_t>(3), frames.size());
        for (const auto& frame : frames)
        {
            VERIFY_ARE_EQUAL(static_cast<size_t>(4), frame.pixels->size());
            VERIFY_ARE_EQUAL(static_cast<BYTE>(1), frame.pixels->front().rgbRed);
            VERIFY_ARE_EQUAL(static_cast<BYTE>(12), frame.pixels->back().rgbBlue);
        }
    }

    TEST_METHOD(KittyAnimationFrameLocalMediaFailuresDoNotMutate)
    {
        _prepDataWithKittyLocalMedia();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=84,f=24,s=1,v=1;AAAA\x1b\\");
        const auto orderBefore = _kitty()._imageOrder;
        const auto bytesBefore = _kitty()._retainedBytes();

        _testGetSet->_readLocalFileSucceeds = false;
        for (const auto result : { til::read_file_result::not_found,
                                   til::read_file_result::invalid,
                                   til::read_file_result::read_error })
        {
            _testGetSet->_readLocalFileResult = result;
            for (const auto medium : { L'f', L't' })
            {
                const auto sequence = L"\x1b_Ga=f,i=84,f=24,s=1,v=1,t=" + std::wstring{ medium } + L";L3RtcC94\x1b\\";
                _stateMachine->ProcessString(sequence);
                _testGetSet->ValidateInputEvent(L"\x1b_Gi=84;EBADF:could not read file\x1b\\");
            }
        }
        VERIFY_ARE_EQUAL(0, _testGetSet->_deleteLocalFileCallCount, L"failed t=t frame reads must not delete.");

        _testGetSet->_readSharedMemorySucceeds = false;
        for (const auto result : { Microsoft::Console::Utils::ReadSharedMemoryResult::not_found,
                                   Microsoft::Console::Utils::ReadSharedMemoryResult::invalid,
                                   Microsoft::Console::Utils::ReadSharedMemoryResult::read_error })
        {
            _testGetSet->_readSharedMemoryResult = result;
            _stateMachine->ProcessString(L"\x1b_Ga=f,i=84,f=24,s=1,v=1,t=s;TG9jYWxca2l0dHktc2htLXRlc3Q=\x1b\\");
            _testGetSet->ValidateInputEvent(L"\x1b_Gi=84;EBADF:could not read shared memory\x1b\\");
        }

        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._frameCount(_kitty()._images.at(84)));
        VERIFY_IS_TRUE(orderBefore == _kitty()._imageOrder);
        VERIFY_ARE_EQUAL(bytesBefore, _kitty()._retainedBytes());
    }

    TEST_METHOD(KittyAnimationFrameTransferCreatesFullFrame)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=1;/wAA/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=2,v=1;AP8AAAD/\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._frameCount(image));
        VERIFY_ARE_EQUAL(40, image.animationFrames.front().gapMilliseconds, L"new frames default to a 40 ms gap");
        const auto& frame = *image.animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[0].rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[1].rgbBlue);
    }

    TEST_METHOD(KittyAnimationPartialFrameUsesBackgroundFrame)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=1;/wAAAP8A\x1b\\"); // red, green
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,x=1,y=0,c=1,X=1;AAD/\x1b\\"); // replace pixel 1 with blue

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[0].rgbRed, L"unspecified pixels come from c= background frame");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[1].rgbBlue);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), frame[1].rgbGreen);
    }

    TEST_METHOD(KittyAnimationFrameBackgroundColorAndAlphaBlend)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=1;AAAAAP8A\x1b\\");
        // Y=0x0000ffff is opaque blue. Source is 50%-alpha red and X=0 selects source-over.
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=32,s=1,v=1,Y=65535;/wAAgA==\x1b\\");

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(128), frame[0].rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(127), frame[0].rgbBlue);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[0].rgbReserved);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[1].rgbBlue, L"the unmodified canvas retains its Y= background");
    }

    TEST_METHOD(KittyAnimationFrameEditUpdatesCurrentPlacement)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,r=2,X=1;AAD/\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbBlue, L"editing the displayed frame refreshes retained placements");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbGreen);
    }

    TEST_METHOD(KittyAnimationFrameEditTimerFailurePreservesPresentedSurface)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=100;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=1,r=1,z=100,s=3;\x1b\\");

        const auto surface = _kitty()._images.at(1).surface;
        const auto revision = surface->Revision();
        const auto deadline = _testGetSet->_timedContentDeadline;
        _testGetSet->_failTimedContentUpdate = true;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,r=1,z=200,X=1;AAD/\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOSPC:could not allocate frame\x1b\\");

        const auto& restored = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(3u, restored.animationState);
        VERIFY_ARE_EQUAL(100, restored.rootGapMilliseconds);
        VERIFY_IS_TRUE(deadline == _testGetSet->_timedContentDeadline);
        VERIFY_ARE_EQUAL(surface.get(), restored.surface.get());
        VERIFY_ARE_EQUAL(revision, surface->Revision());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), restored.pixels->front().rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), surface->Pixels().front().rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), surface->Pixels().front().rgbBlue);
    }

    TEST_METHOD(KittyAnimationRefreshesPageWhenItBecomesActive)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& firstPageBuffer = *_testGetSet->_textBuffer;
        const auto origin = firstPageBuffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");

        _pDispatch->ResetMode(DispatchTypes::ModeParams::DECPCCM_PageCursorCouplingMode);
        _pDispatch->PagePositionAbsolute(2);
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        auto* slice = DirectImageSlice(firstPageBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbGreen, L"the visible page must animate while a decoupled background page is active");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbRed);
        _pDispatch->PagePositionAbsolute(1);

        slice = DirectImageSlice(firstPageBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbGreen, L"reactivating a page must refresh it to the animation's current frame");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbRed);
    }

    TEST_METHOD(KittyAnimationStateIsIsolatedFromAlternateBuffer)
    {
        static_assert(!noexcept(std::declval<KittyParser&>().RestoreMainBufferState()));

        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.at(1).animationFrames.size());
        VERIFY_ARE_EQUAL(2u, _kitty()._images.at(1).presentedFrame);

        _pDispatch->_SetAlternateScreenBufferMode(true);
        VERIFY_IS_TRUE(_kitty()._images.empty(), L"the alternate buffer starts with isolated graphics state");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;AAD/\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.at(1).animationFrames.size());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), _kitty()._images.at(1).pixels->front().rgbBlue);

        _pDispatch->_SetAlternateScreenBufferMode(false);
        const auto& restored = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), restored.animationFrames.size());
        VERIFY_ARE_EQUAL(2u, restored.currentFrame);
        VERIFY_ARE_EQUAL(2u, restored.presentedFrame);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), restored.animationFrames.front().pixels->front().rgbGreen);
    }

    TEST_METHOD(KittyGraphicsImageAdmissionIsTransactionalAcrossBuffers)
    {
        _testGetSet->PrepData();
        _kitty()._mainBufferState.emplace();
        _kitty()._mainBufferState->totalRetainedBytes = KittyParser::MaxTotalBytes - sizeof(RGBQUAD);

        KittyParser::Image existing;
        existing.pixels = std::make_shared<std::vector<RGBQUAD>>(1);
        VERIFY_IS_TRUE(_kitty()._registerImage(1, std::move(existing)));

        KittyParser::Image rejected;
        rejected.pixels = std::make_shared<std::vector<RGBQUAD>>(2);
        VERIFY_IS_FALSE(_kitty()._registerImage(2, std::move(rejected)));
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.size());
        VERIFY_IS_TRUE(_kitty()._images.contains(1), L"a rejected image must not evict an existing alternate-buffer image");
        VERIFY_ARE_EQUAL(sizeof(RGBQUAD), _kitty()._totalRetainedBytes);
    }

    TEST_METHOD(KittyAnimationUnplacedImageDoesNotInvalidateRetainedLayers)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto surface = buffer.GetImages().All().front().SurfacePointer();
        const auto revision = surface->Revision();

        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=2,f=24,s=1,v=1,z=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=2,r=1,z=1,c=1,s=3;\x1b\\");
        auto& image = _kitty()._images.at(2);
        VERIFY_IS_TRUE(_kitty()._advanceImage(2, image, std::chrono::steady_clock::now()));

        slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_ARE_EQUAL(surface.get(), buffer.GetImages().All().front().SurfacePointer().get());
        VERIFY_ARE_EQUAL(revision, surface->Revision(), L"an unplaced animation must not refresh another image's shared surface");
    }

    TEST_METHOD(KittyAnimationDeleteReleasesSharedSurface)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1,c=1,s=3;\x1b\\");
        const std::weak_ptr surface{ _kitty()._images.at(1).surface };

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\");

        VERIFY_IS_TRUE(buffer.GetImages().Empty());
        VERIFY_IS_FALSE(_kitty()._images.contains(1));
        VERIFY_IS_TRUE(surface.expired(), L"deleting the final placement and image must release its shared surface");
        VerifyNoDirectImageLayers(buffer);
    }

    TEST_METHOD(KittyAnimationRefreshKeepsLastPresentedGaplessFrame)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=-1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1,c=1,s=2;\x1b\\");

        auto& image = _kitty()._images.at(1);
        VERIFY_IS_FALSE(_kitty()._advanceImage(1, image, std::chrono::steady_clock::now()));
        VERIFY_IS_TRUE(image.waitingForFrames);
        VERIFY_ARE_EQUAL(2u, image.currentFrame);
        VERIFY_ARE_EQUAL(1u, image.presentedFrame);
        _pDispatch->NotifyFontChanged();

        const auto* slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbRed, L"lifecycle refresh must restore the last presented frame");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbGreen, L"a skipped gapless frame must remain hidden");

        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=2,z=20;\x1b\\");
        VERIFY_ARE_EQUAL(2u, image.presentedFrame, L"giving the skipped current frame a duration must present it before scheduling");
        slice = DirectImageSlice(buffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto resumedPixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), resumedPixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), resumedPixel.rgbRed);
    }

    TEST_METHOD(KittyAnimationNewPlacementsUseCurrentFrame)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,C=1;\x1b\\");

        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), pixel.rgbRed, L"a=p must sample the selected frame, not the root frame");
    }

    TEST_METHOD(KittyAnimationNewPlaceholdersUseCurrentFrame)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());

        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 0, 255, 0), L"new placeholders must sample the selected frame");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    TEST_METHOD(KittyAnimationFrameSupportsRequiredActionOnEveryChunk)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=1;/wAA/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=2,v=1,m=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,m=0;AAD/\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[0].rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[1].rgbBlue);
    }

    TEST_METHOD(KittyAnimationFrameRejectsCreateAndEditTogether)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,c=1,r=2;AAD/\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;EINVAL:cannot edit and create a frame simultaneously\x1b\\");
    }

    TEST_METHOD(KittyAnimationPngFrameUsesDecodedDimensions)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=2;AAAAAAAAAAAAAAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=100;iVBORw0K\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<size_t>(4), frame.size());
        VERIFY_IS_TRUE(std::all_of(frame.begin(), frame.end(), [](const auto& pixel) {
            return pixel.rgbBlue == 255 && pixel.rgbReserved == 255;
        }));
    }

    TEST_METHOD(KittyAnimationZlibFrameUsesInlineDecoder)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;AAAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,o=z;eJxj+M8AAAIBAQA=\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), frame.front().rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame.front().rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), frame.front().rgbBlue);
    }

    TEST_METHOD(KittyAnimationCompositionUsesDocumentedCoordinateRoles)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=3,v=1;/wAAAP8AAAD/\x1b\\"); // root: red, green, blue
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,c=1,X=1;AAAA\x1b\\"); // frame 2: black, green, blue
        // r=source, c=destination; X/Y are source coordinates and x/y are destination coordinates.
        _stateMachine->ProcessString(L"\x1b_Ga=c,i=1,r=1,c=2,X=2,Y=0,x=0,y=0,w=1,h=1,C=1;\x1b\\");

        const auto& frame = *_kitty()._images.at(1).animationFrames.front().pixels;
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[0].rgbBlue, L"root pixel 2 must replace destination pixel 0");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), frame[1].rgbGreen, L"pixels outside the destination rectangle survive");
    }

    TEST_METHOD(KittyAnimationCompositionRejectsInvalidRectangles)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=2,v=1;/wAAAP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=2,v=1,c=1,X=1;AAAAAAAA\x1b\\");
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=c,i=1,r=2,c=2,X=0,x=0,w=1,h=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;EINVAL:overlapping self-composition\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=c,i=1,r=1,c=2,X=2,x=0,w=1,h=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;EINVAL:composition rectangle out of bounds\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=c,i=1,r=9,c=2,w=1,h=1;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOENT:frame not found\x1b\\");
    }

    TEST_METHOD(KittyAnimationControlSelectsFrameAndChangesGap)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        const auto origin = _testGetSet->_textBuffer->GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,r=2,z=75,s=1;\x1b\\");

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(2u, image.currentFrame);
        VERIFY_ARE_EQUAL(75, image.animationFrames.front().gapMilliseconds);
        VERIFY_ARE_EQUAL(1u, image.animationState);
        const auto* slice = DirectImageSlice(*_testGetSet->_textBuffer, origin.y);
        VERIFY_IS_NOT_NULL(slice);
        const auto pixel = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), pixel.rgbGreen);
    }

    TEST_METHOD(KittyAnimationControlTimerFailurePreservesPresentedSurface)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");

        const auto surface = _kitty()._images.at(1).surface;
        const auto revision = surface->Revision();
        const auto deadline = _testGetSet->_timedContentDeadline;
        _testGetSet->_failTimedContentUpdate = true;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,r=2,z=100,s=3;\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOSPC:could not update animation\x1b\\");

        const auto& restored = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(1u, restored.currentFrame);
        VERIFY_ARE_EQUAL(1u, restored.presentedFrame);
        VERIFY_ARE_EQUAL(1u, restored.animationState);
        VERIFY_ARE_EQUAL(40, restored.animationFrames.front().gapMilliseconds);
        VERIFY_IS_TRUE(deadline == _testGetSet->_timedContentDeadline);
        VERIFY_ARE_EQUAL(surface.get(), restored.surface.get());
        VERIFY_ARE_EQUAL(revision, surface->Revision());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), surface->Pixels().front().rgbRed);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), surface->Pixels().front().rgbGreen);
    }

    TEST_METHOD(KittyAnimationEditingCurrentGapReschedulesDeadline)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1000,c=1,s=3;\x1b\\");
        const auto oldDeadline = _kitty()._images.at(1).nextFrameTime;
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,r=1,z=10,X=1;/wAA\x1b\\");
        const auto newDeadline = _kitty()._images.at(1).nextFrameTime;
        VERIFY_IS_TRUE(newDeadline < oldDeadline, L"editing the current gap must replace the old playback deadline");
    }

    TEST_METHOD(KittyAnimationEditingFutureGapPreservesDeadline)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1000,c=1,s=3;\x1b\\");
        const auto oldDeadline = _kitty()._images.at(1).nextFrameTime;
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=2,z=10;\x1b\\");
        VERIFY_IS_TRUE(oldDeadline == _kitty()._images.at(1).nextFrameTime, L"editing a future frame must not postpone the current frame");
    }

    TEST_METHOD(KittyAnimationSelectingFrameWinsOverOtherGapEdit)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1000,c=1,s=3;\x1b\\");
        const auto oldDeadline = _kitty()._images.at(1).nextFrameTime;
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,r=1,z=10;\x1b\\");

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(2u, image.currentFrame);
        VERIFY_IS_TRUE(image.nextFrameTime < oldDeadline, L"selecting a frame must reschedule even when the same command edits another frame");
    }

    TEST_METHOD(KittyAnimationFiniteNormalPlaybackStopsAfterRequestedLoops)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1,c=1,s=3,v=2;\x1b\\");

        auto& image = _kitty()._images.at(1);
        const auto now = std::chrono::steady_clock::now();
        VERIFY_IS_TRUE(_kitty()._advanceImage(1, image, now)); // frame 2, first pass
        VERIFY_IS_TRUE(_kitty()._advanceImage(1, image, now)); // frame 1, second pass
        VERIFY_IS_TRUE(_kitty()._advanceImage(1, image, now)); // frame 2, second pass
        VERIFY_IS_FALSE(_kitty()._advanceImage(1, image, now)); // finite loop complete
        VERIFY_ARE_EQUAL(1u, image.animationState);
        VERIFY_ARE_EQUAL(2u, image.currentFrame);
    }

    TEST_METHOD(KittyAnimationLoadingModeResumesWhenFrameArrives)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=2;\x1b\\");

        auto& image = _kitty()._images.at(1);
        VERIFY_IS_FALSE(_kitty()._advanceImage(1, image, std::chrono::steady_clock::now()));
        VERIFY_IS_TRUE(image.waitingForFrames);
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=1;AAD/\x1b\\");
        VERIFY_IS_FALSE(image.waitingForFrames);
        VERIFY_ARE_EQUAL(3u, image.currentFrame, L"the newly appended frame becomes current without looping");
    }

    // TestGetSet has no renderer, no render thread and no timer of any kind. If an
    // animation still advances here, the dispatch is genuinely reporting a deadline
    // and running the routine the host handed it, rather than driving the renderer.
    TEST_METHOD(KittyAnimationRunsOffTheHostDeadlineWithNoRenderer)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=25;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=25,c=1,s=3;\x1b\\");

        VERIFY_IS_TRUE(_testGetSet->_timedContentHandler != nullptr, L"the dispatch must hand the host a routine to run");
        VERIFY_IS_TRUE(_testGetSet->_timedContentDeadline.has_value(), L"an animating image must report when it is next due");

        auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(1u, image.currentFrame);

        // Bring the deadline forward instead of sleeping on it; the host is entitled
        // to run the routine whenever it likes, and the routine reads the clock itself.
        image.nextFrameTime = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        _testGetSet->_timedContentHandler();

        VERIFY_ARE_EQUAL(2u, image.currentFrame, L"running the host's routine must advance the animation");
        VERIFY_IS_TRUE(_testGetSet->_timedContentDeadline.has_value(), L"a still-animating image must report its next deadline");
        VERIFY_IS_TRUE(*_testGetSet->_timedContentDeadline > std::chrono::steady_clock::now() - std::chrono::seconds(1), L"the reported deadline must move forward, not stay in the past");
    }

    // The mirror image: once nothing is animating, the dispatch must withdraw its
    // request so the host can stop waking up for it.
    TEST_METHOD(KittyAnimationWithdrawsTheDeadlineWhenNothingIsAnimating)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=25;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=25,c=1,s=3;\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_timedContentDeadline.has_value());

        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,s=1;\x1b\\"); // stop playback
        VERIFY_IS_FALSE(_testGetSet->_timedContentDeadline.has_value(), L"a stopped animation must withdraw the deadline");

        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=25,c=1,s=3;\x1b\\"); // start again
        VERIFY_IS_TRUE(_testGetSet->_timedContentDeadline.has_value());

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=I,i=1;\x1b\\"); // uppercase: drop the image data too
        VERIFY_IS_FALSE(_testGetSet->_timedContentDeadline.has_value(), L"deleting the last animating image must withdraw the deadline");
    }

    TEST_METHOD(KittyAnimationGaplessFramesAreSkipped)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=-1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=25;AAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1,c=1,s=3;\x1b\\");

        auto& image = _kitty()._images.at(1);
        VERIFY_IS_TRUE(_kitty()._advanceImage(1, image, std::chrono::steady_clock::now()));
        VERIFY_ARE_EQUAL(3u, image.currentFrame, L"negative-gap frame 2 is data-only and must not be presented");
    }

    TEST_METHOD(KittyAnimationFrameChangesSurviveScrollAndCellCopy)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        buffer.ScrollRows(origin.y, 1, 1);
        buffer.GetCursor().SetPosition({ origin.x, origin.y + 1 });
        _stateMachine->ProcessString(L"\x1b[@");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");

        const auto* slice = DirectImageSlice(buffer, origin.y + 1);
        VERIFY_IS_NOT_NULL(slice);
        const auto inserted = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x - slice->ColumnOffset(), 0);
        const auto moved = SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, origin.x + 1 - slice->ColumnOffset(), 0);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), inserted.rgbReserved);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), moved.rgbGreen, L"source mappings ride both row scroll and ICH copies");
    }

    TEST_METHOD(KittyAnimationSourceMappingsSurviveReflow)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();
        buffer.GetCursor().SetPosition({ 3, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");

        auto reflowed = std::make_unique<TextBuffer>(til::size{ 5, 600 }, TextAttribute{}, 0, false, &_testGetSet->_renderer);
        TextBuffer::Reflow(buffer, *reflowed);
        const std::vector<RGBQUAD> green{ RGBQUAD{ 0, 255, 0, 255 } };
        VERIFY_IS_FALSE(reflowed->GetImages().Empty());
        reflowed->GetImages().All().front().SurfacePointer()->UpdatePixels(green);
        auto found = false;
        for (auto row = 0; row < reflowed->GetSize().Height(); ++row)
        {
            if (const auto* slice = DirectImageSlice(*reflowed, row))
            {
                found |= SliceContainsColor(slice, 0, 255, 0);
            }
        }
        VERIFY_IS_TRUE(found, L"reflow must preserve the per-pixel source mapping used by animation updates");
    }

    TEST_METHOD(KittyAnimationUpdatesDistinctPlacementLayers)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto page = _pDispatch->_pages.ActivePage();
        auto& buffer = page.Buffer();
        const auto row = page.Top();
        buffer.GetCursor().SetPosition({ 0, row });
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,z=2,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        buffer.GetCursor().SetPosition({ 3, row });
        _stateMachine->ProcessString(L"\x1b_Ga=p,i=1,p=2,z=2,C=1;\x1b\\");
        const auto firstLayer = _kitty()._placements.at({ 1u, 1u }).layerId;
        const auto secondLayer = _kitty()._placements.at({ 1u, 2u }).layerId;

        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,s=1;\x1b\\");
        const auto* slice = DirectImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_TRUE(slice->ContainsPlacement(firstLayer));
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer));
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, 0, 0).rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), SlicePixelAt(slice, ImageSlice::RenderPosition::AboveText, 3, 0).rgbGreen);

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=i,i=1,p=1;\x1b\\");
        slice = DirectImageSlice(buffer, row);
        VERIFY_IS_NOT_NULL(slice);
        VERIFY_IS_FALSE(slice->ContainsPlacement(firstLayer));
        VERIFY_IS_TRUE(slice->ContainsPlacement(secondLayer), L"animation updates do not merge placement ownership");
    }

    TEST_METHOD(KittyAnimationBatchesDueDirectAndPlaceholderRefresh)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        const auto origin = buffer.GetCursor().GetPosition();

        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=1;AP8A\x1b\\");

        buffer.GetCursor().SetPosition({ origin.x + 3, origin.y });
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=2,f=24,s=1,v=1;AAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;2m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[39m");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=2,f=24,s=1,v=1,z=1;/wAA\x1b\\");

        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,r=1,z=1,c=1,s=3;\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=2,r=1,z=1,c=1,s=3;\x1b\\");
        auto& directImage = _kitty()._images.at(1);
        auto& placeholderImage = _kitty()._images.at(2);
        const auto directSurface = directImage.surface;
        const auto placeholderSurface = placeholderImage.surface;
        VERIFY_IS_NOT_NULL(directSurface.get());
        VERIFY_IS_NOT_NULL(placeholderSurface.get());
        const auto directRevision = directSurface->Revision();
        const auto placeholderRevision = placeholderSurface->Revision();

        const auto now = std::chrono::steady_clock::now();
        directImage.nextFrameTime = now - std::chrono::milliseconds(1);
        placeholderImage.nextFrameTime = now - std::chrono::milliseconds(1);
        _kitty().AdvanceAnimations(now);

        VERIFY_IS_TRUE(directSurface->Revision() > directRevision);
        VERIFY_IS_TRUE(placeholderSurface->Revision() > placeholderRevision);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), directSurface->Pixels().front().rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), placeholderSurface->Pixels().front().rgbRed);

        const auto placements = buffer.GetImages().All();
        VERIFY_IS_TRUE(std::ranges::any_of(placements, [&](const auto& placement) {
            return placement.Identity().imageId == 1 && placement.SurfacePointer().get() == directSurface.get();
        }));
        VERIFY_IS_TRUE(std::ranges::any_of(placements, [&](const auto& placement) {
            return placement.Identity().imageId == 2 && placement.SurfacePointer().get() == placeholderSurface.get();
        }));
    }

    TEST_METHOD(KittyAnimationFrameCountAndMemoryAreBounded)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        auto& image = _kitty()._images.at(1);
        image.animationFrames.resize(KittyParser::MaxFramesPerImage - 1);
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOSPC:frame count limit exceeded\x1b\\");

        auto& restoredImage = _kitty()._images.at(1);
        restoredImage.animationFrames.clear();
        restoredImage.animationFrames.shrink_to_fit();
        _kitty()._totalRetainedBytes = restoredImage.RetainedBytes();
        const auto savedBytes = _kitty()._totalRetainedBytes;
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - sizeof(RGBQUAD);
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;ENOSPC:image storage limit exceeded\x1b\\");
        VERIFY_IS_TRUE(KittyParser::AnimationFrame::RetainedAllocationOverhead > sizeof(RGBQUAD), L"the frame's retained metadata must be charged in addition to its tiny payload");
        _kitty()._totalRetainedBytes = savedBytes;
    }

    TEST_METHOD(KittyAnimationQuotaEvictsUnplacedBeforePlaced)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1;AAD/\x1b\\");

        auto projected = _kitty()._images.at(3);
        projected.animationFrames.reserve(1);
        projected.animationFrames.push_back(KittyParser::AnimationFrame{
            .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
            .gapMilliseconds = 40,
        });
        const auto addedBytes = projected.RetainedBytes() - _kitty()._images.at(3).RetainedBytes();
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - addedBytes + _kitty()._images.at(2).RetainedBytes();

        _stateMachine->ProcessString(L"\x1b_Ga=f,i=3,f=24,s=1,v=1;AAAA\x1b\\");

        VERIFY_IS_TRUE(_kitty()._images.contains(1), L"a placed image must survive while an unplaced victim can satisfy the quota");
        VERIFY_IS_FALSE(_kitty()._images.contains(2), L"the least-recently used unplaced image should be evicted");
        VERIFY_ARE_EQUAL(size_t{ 2 }, _kitty()._frameCount(_kitty()._images.at(3)));
        VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().All().size());
    }

    TEST_METHOD(KittyAnimationAppendCanShrinkRetainedFrameCapacity)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        auto& image = _kitty()._images.at(1);
        image.animationFrames.reserve(8);
        for (auto i = 0; i < 7; ++i)
        {
            image.animationFrames.push_back(KittyParser::AnimationFrame{
                .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
                .gapMilliseconds = 40,
            });
        }
        _kitty()._totalRetainedBytes = image.RetainedBytes();
        while (image.animationFrames.size() > 1)
        {
            _kitty()._deleteAnimationFrames(1, 2, false);
        }
        const auto retainedBefore = _kitty()._totalRetainedBytes;

        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=1;OK\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 3 }, _kitty()._frameCount(image));
        VERIFY_IS_TRUE(_kitty()._totalRetainedBytes < retainedBefore, L"copying a sparse retained vector into the append transaction may release excess capacity");
    }

    TEST_METHOD(KittyAnimationDeleteFrameRenumbersAndRetainsImage)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AAD/\x1b\\");
        const auto bytesBefore = _kitty()._totalRetainedBytes;
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=f,i=1,r=2;\x1b\\");

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._frameCount(image));
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), image.animationFrames.front().pixels->front().rgbBlue, L"old frame 3 is renumbered to frame 2");
        VERIFY_ARE_EQUAL(
            sizeof(RGBQUAD) + KittyParser::AnimationFrame::RetainedAllocationOverhead,
            bytesBefore - _kitty()._totalRetainedBytes,
            L"deleting a frame releases its pixels and separately charged allocation metadata");
    }

    TEST_METHOD(KittyAnimationDeleteRootPromotesNextFrame)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=63;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=f,i=1;\x1b\\"); // omitted r defaults to frame 1

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), image.pixels->front().rgbGreen);
        VERIFY_ARE_EQUAL(63, image.rootGapMilliseconds, L"the promoted frame keeps its gap");
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), image.animationFrames.front().pixels->front().rgbBlue);
    }

    TEST_METHOD(KittyAnimationDeleteTimerFailurePreservesPresentedSurface)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1,z=100;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=a,i=1,c=2,r=2,z=100,s=3;\x1b\\");

        const auto surface = _kitty()._images.at(1).surface;
        const auto revision = surface->Revision();
        const auto deadline = _testGetSet->_timedContentDeadline;
        _testGetSet->_failTimedContentUpdate = true;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=F,i=1,r=2;\x1b\\");

        const auto& restored = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(size_t{ 2 }, _kitty()._frameCount(restored));
        VERIFY_ARE_EQUAL(2u, restored.currentFrame);
        VERIFY_ARE_EQUAL(2u, restored.presentedFrame);
        VERIFY_ARE_EQUAL(3u, restored.animationState);
        VERIFY_IS_TRUE(deadline == _testGetSet->_timedContentDeadline);
        VERIFY_ARE_EQUAL(surface.get(), restored.surface.get());
        VERIFY_ARE_EQUAL(revision, surface->Revision());
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), surface->Pixels().front().rgbGreen);
        VERIFY_ARE_EQUAL(static_cast<BYTE>(0), surface->Pixels().front().rgbRed);
    }

    TEST_METHOD(KittyAnimationUppercaseDeleteClampsAndOnlyFreesStaticEntry)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=F,i=1,r=999;\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"a 2-to-1 deletion must retain the newly static image");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._frameCount(_kitty()._images.at(1)));
        VERIFY_IS_TRUE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0), L"the root and its placement survive the animated-to-static transition");

        _stateMachine->ProcessString(L"\x1b_Ga=d,d=F,i=1,r=999;\x1b\\");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"uppercase F frees an image that was already static on entry");
        VERIFY_IS_FALSE(BufferContainsColor(*_testGetSet->_textBuffer, 255, 0, 0));
    }

    TEST_METHOD(KittyAnimationDeleteClampsOutOfRangeFrameToLast)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=1,f=24,s=1,v=1;AAD/\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=d,d=f,i=1,r=999;\x1b\\");

        const auto& image = _kitty()._images.at(1);
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._frameCount(image));
        VERIFY_ARE_EQUAL(static_cast<BYTE>(255), image.animationFrames.front().pixels->front().rgbGreen, L"an out-of-range request clamps to and removes the last frame");
    }

    TEST_METHOD(KittyAnimationQuotaEvictionCascadesRelativeChildren)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1;AAD/\x1b\\");
        auto projected = _kitty()._images.at(3);
        projected.animationFrames.reserve(1);
        projected.animationFrames.push_back(KittyParser::AnimationFrame{
            .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
            .gapMilliseconds = 40,
        });
        const auto addedBytes = projected.RetainedBytes() - _kitty()._images.at(3).RetainedBytes();
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - addedBytes + _kitty()._images.at(1).RetainedBytes();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=3,f=24,s=1,v=1;AAAA\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(1), L"the oldest parent is evicted");
        VERIFY_ARE_EQUAL(static_cast<size_t>(0), _kitty()._images.count(2), L"its relative child cascades instead of becoming orphaned");
        VERIFY_IS_TRUE(_kitty()._placements.empty());
        _kitty()._totalRetainedBytes = _kitty()._images.at(3).RetainedBytes();
    }

    TEST_METHOD(KittyAnimationQuotaEvictionCascadesAnonymousVirtualParent)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=T,U=1,i=1,f=24,s=1,v=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b[38;2;0;0;1m");
        _stateMachine->ProcessString(Placeholder());
        _stateMachine->ProcessString(L"\x1b[39m");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=0,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1;AAD/\x1b\\");

        auto projected = _kitty()._images.at(3);
        projected.animationFrames.reserve(1);
        projected.animationFrames.push_back(KittyParser::AnimationFrame{
            .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
            .gapMilliseconds = 40,
        });
        const auto addedBytes = projected.RetainedBytes() - _kitty()._images.at(3).RetainedBytes();
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - addedBytes + _kitty()._images.at(1).RetainedBytes();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=3,f=24,s=1,v=1;AAAA\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._images.count(1), L"the anonymous virtual parent is evicted");
        VERIFY_ARE_EQUAL(size_t{ 0 }, _kitty()._images.count(2), L"its named relative child follows the anonymous (image, 0) parent");
        VERIFY_IS_TRUE(_kitty()._virtualIds.empty());
        VERIFY_IS_TRUE(_kitty()._placements.empty());
        VERIFY_IS_TRUE(_kitty()._anonymousPlacements.empty());
        VERIFY_IS_TRUE(buffer.GetImages().Empty());
        _kitty()._totalRetainedBytes = _kitty()._images.at(3).RetainedBytes();
    }

    TEST_METHOD(KittyAnimationAppendFailureAfterVictimCascadePlanIsAtomic)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=3,f=24,s=1,v=1;AAD/\x1b\\");

        auto projected = _kitty()._images.at(3);
        projected.animationFrames.reserve(1);
        projected.animationFrames.push_back(KittyParser::AnimationFrame{
            .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
            .gapMilliseconds = 40,
        });
        const auto addedBytes = projected.RetainedBytes() - _kitty()._images.at(3).RetainedBytes();
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - addedBytes + _kitty()._images.at(1).RetainedBytes();

        const auto totalBefore = _kitty()._totalRetainedBytes;
        const auto orderBefore = _kitty()._imageOrder;
        const auto deadlineBefore = _testGetSet->_timedContentDeadline;
        const auto parentSurface = _kitty()._images.at(1).surface;
        const auto childSurface = _kitty()._images.at(2).surface;
        const auto parentRevision = parentSurface->Revision();
        const auto childRevision = childSurface->Revision();
        VERIFY_ARE_EQUAL(size_t{ 2 }, buffer.GetImages().All().size());

        _testGetSet->_failTimedContentUpdate = true;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=3,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=3;ENOSPC:could not allocate frame\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 3 }, _kitty()._images.size());
        VERIFY_ARE_EQUAL(size_t{ 2 }, _kitty()._placements.size());
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._frameCount(_kitty()._images.at(3)));
        VERIFY_ARE_EQUAL(totalBefore, _kitty()._totalRetainedBytes);
        VERIFY_IS_TRUE(orderBefore == _kitty()._imageOrder);
        VERIFY_IS_TRUE(deadlineBefore == _testGetSet->_timedContentDeadline);
        VERIFY_ARE_EQUAL(size_t{ 2 }, buffer.GetImages().All().size());
        VERIFY_ARE_EQUAL(parentSurface.get(), _kitty()._images.at(1).surface.get());
        VERIFY_ARE_EQUAL(childSurface.get(), _kitty()._images.at(2).surface.get());
        VERIFY_ARE_EQUAL(parentRevision, parentSurface->Revision());
        VERIFY_ARE_EQUAL(childRevision, childSurface->Revision());
    }

    TEST_METHOD(KittyAnimationAppendTimerFailurePreservesVictimAndTarget)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        auto& buffer = *_testGetSet->_textBuffer;
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=t,i=2,f=24,s=1,v=1;AAD/\x1b\\");

        auto projected = _kitty()._images.at(2);
        projected.animationFrames.reserve(1);
        projected.animationFrames.push_back(KittyParser::AnimationFrame{
            .pixels = std::make_shared<std::vector<RGBQUAD>>(1),
            .gapMilliseconds = 40,
        });
        const auto addedBytes = projected.RetainedBytes() - _kitty()._images.at(2).RetainedBytes();
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes - addedBytes + _kitty()._images.at(1).RetainedBytes();

        const auto totalBefore = _kitty()._totalRetainedBytes;
        const auto deadlineBefore = _testGetSet->_timedContentDeadline;
        const auto surface = _kitty()._images.at(1).surface;
        const auto revision = surface->Revision();
        _testGetSet->_failTimedContentUpdate = true;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=2,f=24,s=1,v=1;AAAA\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOSPC:could not allocate frame\x1b\\");

        VERIFY_ARE_EQUAL(size_t{ 2 }, _kitty()._images.size());
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._placements.size());
        VERIFY_ARE_EQUAL(size_t{ 1 }, _kitty()._frameCount(_kitty()._images.at(2)));
        VERIFY_ARE_EQUAL(totalBefore, _kitty()._totalRetainedBytes);
        VERIFY_IS_TRUE(deadlineBefore == _testGetSet->_timedContentDeadline);
        VERIFY_ARE_EQUAL(size_t{ 1 }, buffer.GetImages().All().size());
        VERIFY_ARE_EQUAL(surface.get(), _kitty()._images.at(1).surface.get());
        VERIFY_ARE_EQUAL(revision, surface->Revision());
    }

    TEST_METHOD(KittyAnimationFailedAppendDoesNotEvictTargetAncestor)
    {
        _testGetSet->PrepData();
        _testGetSet->_cellSize = { 1, 1 };
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=1,p=1,f=24,s=1,v=1,C=1;/wAA\x1b\\");
        _stateMachine->ProcessString(L"\x1b_Ga=T,i=2,p=1,P=1,Q=1,H=1,f=24,s=1,v=1,C=1;AP8A\x1b\\");
        const auto savedBytes = _kitty()._totalRetainedBytes;
        _kitty()._totalRetainedBytes = KittyParser::MaxTotalBytes;
        _testGetSet->_response.clear();
        _stateMachine->ProcessString(L"\x1b_Ga=f,i=2,f=24,s=1,v=1;AAD/\x1b\\");
        _testGetSet->ValidateInputEvent(L"\x1b_Gi=2;ENOSPC:image storage limit exceeded\x1b\\");

        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(1), L"failed append keeps the target's parent");
        VERIFY_ARE_EQUAL(static_cast<size_t>(1), _kitty()._images.count(2), L"failed append keeps the target");
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), _kitty()._placements.size());
        _kitty()._totalRetainedBytes = savedBytes;
    }

    TEST_METHOD(NonKittyApcIgnored)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1b_Zhello\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"A non-Kitty APC should produce no response.");
    }

    TEST_METHOD(SosPmStringsStillIgnored)
    {
        _testGetSet->PrepData();
        _stateMachine->ProcessString(L"\x1bXsos data\x1b\\");
        _stateMachine->ProcessString(L"\x1b^pm data\x1b\\");
        VERIFY_IS_TRUE(_testGetSet->_response.empty(), L"SOS/PM strings should be ignored.");
    }

    // In-process direct-write prototype (GH#14000), lazy readback coherence. A snapshot transfers cells, cursor,
    // current rendition, vertical margins and the REP character; everything else that decides how later output
    // mutates the buffer must be in the coherence state (so conhost and the terminal must already agree on it).
    struct CoherenceState
    {
        bool ok = false;
        std::wstring state;
        til::inclusive_rect margins;
        bool lineFeed = false;
    };

    CoherenceState _coherenceAfter(const std::wstring_view text)
    {
        CleanupMethods();
        SetupMethods();
        _testGetSet->PrepData();
        _stateMachine->ProcessString(text);
        CoherenceState s;
        s.ok = _pDispatch->GetCoherenceState(s.state, s.margins, s.lineFeed);
        return s;
    }

    TEST_METHOD(InprocCoherenceStateCoversNonTransferredState)
    {
        const auto baseline = _coherenceAfter(L"");
        VERIFY_IS_TRUE(baseline.ok);
        VERIFY_IS_FALSE(baseline.lineFeed);

        static constexpr std::wstring_view changing[]{
            L"\x1b[4h", // IRM
            L"\x1b[?6h", // DECOM
            L"\x1b[?7l", // DECAWM
            L"\x1b[?2l", // DECANM (VT52)
            L"\x1b[?40h", // allow DECCOLM
            L"\x1b[?69h", // DECLRMM
            L"\x1b[?69h\x1b[2;5s", // DECSLRM
            L"\x1b[?117h", // DECECM (erase color)
            L"\x1b[2*x", // DECSACE
            L"\x1b[?64l", // DECPCCM (set by default, so reset it)
            L"\x1b[?1049h", // alternate buffer
            L"\x1b(0", // G0 = DEC special graphics
            L"\x1b)A", // G1
            L"\x1bn", // LS2
            L"\x1b~", // LS1R
            L"\x1b[3G\x1bH", // HTS
            L"\x1b[3g", // TBC all
            L"\x1b[17G\x1b[g", // TBC at a lazily initialized default stop
            L"\x1b[5;9H\x1b" L"7", // DECSC (saved row/column differ from the default home state)
            L"\x1b[?1049h\x1b[5;9H\x1b" L"7", // DECSC in the alternate buffer
            L"\x1b[5;9H\x1b[s", // SCOSC
            L"\x1b[4:3m\x1b[58:2::255:0:0m\x1b" L"7", // DECSC with curly, colored underline
        };
        for (const auto text : changing)
        {
            Log::Comment(NoThrowString().Format(L"changing: %s", std::wstring{ text }.c_str()));
            const auto s = _coherenceAfter(text);
            VERIFY_IS_TRUE(s.ok);
            VERIFY_IS_TRUE(baseline.state != s.state);
        }

        // The alternate buffer's own saved cursor slot must be covered, not just the buffer flag.
        const auto alt = _coherenceAfter(L"\x1b[?1049h");
        VERIFY_IS_TRUE(alt.ok);
        const auto altSaved = _coherenceAfter(L"\x1b[?1049h\x1b[5;9H\x1b" L"7");
        VERIFY_IS_TRUE(altSaved.ok);
        VERIFY_IS_TRUE(alt.state != altSaved.state);

        // LNM is reported separately (conhost only tolerates it with its own LF translation).
        const auto lnm = _coherenceAfter(L"\x1b[20h");
        VERIFY_IS_TRUE(lnm.ok);
        VERIFY_IS_TRUE(lnm.lineFeed);

        // A pending single shift can't be carried over: fail closed.
        VERIFY_IS_FALSE(_coherenceAfter(L"\x1bN").ok);
        VERIFY_IS_FALSE(_coherenceAfter(L"\x1bO").ok);
    }

    TEST_METHOD(InprocCoherenceStateIgnoresEligibleSequences)
    {
        // Everything the conhost-side classifier (_stream.cpp, DirectWriteClassifier) lets a snapshot stand in for.
        const auto baseline = _coherenceAfter(L"");
        VERIFY_IS_TRUE(baseline.ok);

        static constexpr std::wstring_view eligible[]{
            L"text \xD83D\xDE00 \x4E00",
            L"\x07\x08\x09\x0a\x0d",
            L"\x1b" L"D\x1b" L"E\x1bM",
            L"\x1b[31;42;1;3;7m\x1b[4:3m\x1b[58:2::1:2:3m\x1b[38;5;99m\x1b[m",
            L"\x1b[2;3H\x1b[5;6f",
            L"\x1b[2;8r",
            L"\x1b[2@\x1b[A\x1b[B\x1b[C\x1b[D\x1b[E\x1b[F\x1b[3G\x1b[2I\x1b[Z",
            L"\x1b[J\x1b[0J\x1b[1J\x1b[K\x1b[1K\x1b[2K",
            L"\x1b[2L\x1b[2M\x1b[2P\x1b[S\x1b[2T\x1b[3X",
            L"\x1b[5`\x1b[2a\x1b[3b\x1b[4d\x1b[e",
        };
        for (const auto text : eligible)
        {
            Log::Comment(NoThrowString().Format(L"eligible: %s", std::wstring{ text }.c_str()));
            const auto s = _coherenceAfter(text);
            VERIFY_IS_TRUE(s.ok);
            VERIFY_IS_FALSE(s.lineFeed);
            VERIFY_IS_TRUE(baseline.state == s.state);
        }
    }

    TEST_METHOD(InprocCoherenceMarginsRoundTrip)
    {
        const auto source = _coherenceAfter(L"\x1b[3;7r");
        VERIFY_IS_TRUE(source.ok);
        VERIFY_ARE_EQUAL(2, source.margins.top);
        VERIFY_ARE_EQUAL(6, source.margins.bottom);

        // Applied to a fresh dispatcher: exactly the stored margins, no DECSTBM homing, and output honors them.
        const auto target = _coherenceAfter(L"\x1b[7;4H");
        const auto cursor = _testGetSet->_textBuffer->GetCursor().GetPosition();
        VERIFY_IS_TRUE(_pDispatch->SetCoherenceMargins(source.margins));
        VERIFY_ARE_EQUAL(cursor, _testGetSet->_textBuffer->GetCursor().GetPosition());

        CoherenceState s;
        VERIFY_IS_TRUE(_pDispatch->GetCoherenceState(s.state, s.margins, s.lineFeed));
        VERIFY_IS_TRUE(target.state == s.state);
        VERIFY_ARE_EQUAL(source.margins.top, s.margins.top);
        VERIFY_ARE_EQUAL(source.margins.bottom, s.margins.bottom);

        // IND at the bottom margin scrolls the region instead of moving down.
        _stateMachine->ProcessString(L"\x1b" L"D");
        VERIFY_ARE_EQUAL(cursor, _testGetSet->_textBuffer->GetCursor().GetPosition());
    }

private:
    TerminalInput _terminalInput;
    std::unique_ptr<TestGetSet> _testGetSet;
    // The parser is created on the first APC G sequence. A test that inspects its
    // state before sending one sees the same empty registry either way.
    KittyParser& _kitty()
    {
        if (!_pDispatch->_kittyParser)
        {
            _pDispatch->_kittyParser = std::make_unique<KittyParser>(*_pDispatch);
        }
        return *_pDispatch->_kittyParser;
    }

    void _prepDataWithKittyLocalMedia()
    {
        _testGetSet->PrepData();
        _pDispatch->SetOptionalFeatures({ ITermDispatch::OptionalFeature::ClipboardWrite, ITermDispatch::OptionalFeature::KittyLocalMedia });
    }
    AdaptDispatch* _pDispatch; // non-ownership pointer
    std::unique_ptr<StateMachine> _stateMachine;
};
