/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- _stream.h

Abstract:
- Process stream written content into the text buffer

Author:
- KazuM Jun.09.1997

Revision History:
- Remove FE/Non-FE separation in preparation for refactoring. (MiNiksa, 2014)
--*/

#pragma once

#include "writeData.hpp"

void WriteCharsLegacy(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, til::CoordType* psScrollY);
// `utf8` is optional. If it's not empty, it must be well-formed UTF-8 that is exactly the same text as `str`.
// It allows for forwarding the text to ConPTY without encoding `str` again.
void WriteCharsVT(SCREEN_INFORMATION& screenInfo, const std::wstring_view& str, std::string_view utf8 = {});
void WriteClearScreen(SCREEN_INFORMATION& screenInfo);

// NOTE: console lock must be held when calling this routine
// String has been translated to unicode at this point.
// `utf8` is the same as for WriteCharsVT.
[[nodiscard]] HRESULT DoWriteConsole(SCREEN_INFORMATION& screenInfo, std::wstring_view str, std::string_view utf8 = {});
