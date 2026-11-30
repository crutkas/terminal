# Post-link check for Microsoft.Terminal.Control.dll (x64): fails if the CSI parameter fast path in
# StateMachine::ProcessString spans more than 2 64-byte cache lines. In non-PGO builds SGR-heavy output measured
# 5-12% slower when this block straddled an extra line; TerminalControl.order keeps it in place.
#
# The function is found in the linker map. The block is found in its disassembly by its instruction shape:
# a loop head (backward branch target) just before the digit load/test (movzx r32,word ptr [..*2];
# lea r32,[r64-30h]; cmp r16,9), through the branch after the ';' delimiter compare (cmp r32,3Bh; jcc).
# If code changes so the shape isn't found, this only warns.
param(
    [Parameter(Mandatory)][string]$MapFile,
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Dumpbin,
    [int]$MaxLines = 2
)
$ErrorActionPreference = 'Stop'
$tag = 'HotPathLayout'
$name = '?ProcessString@StateMachine@VirtualTerminal@Console@Microsoft@@QEAAXV?$basic_string_view@_WU?$char_traits@_W@std@@@std@@@Z'

$start = $null
$addrs = [System.Collections.Generic.List[uint64]]::new()
foreach ($line in [System.IO.File]::ReadLines($MapFile)) {
    $t = $line.Trim() -split '\s+'
    if ($t.Count -ge 3 -and $t[0] -match '^[0-9a-fA-F]{4}:[0-9a-fA-F]{8}$' -and $t[2] -match '^[0-9a-fA-F]{16}$') {
        $a = [Convert]::ToUInt64($t[2], 16)
        $addrs.Add($a)
        if ($t[1] -ceq $name) { $start = $a }
    }
}
if ($null -eq $start) {
    Write-Output "${MapFile}: warning ${tag}: StateMachine::ProcessString not found in the map; layout not checked."
    exit 0
}
$end = [uint64](($addrs | Where-Object { $_ -gt $start } | Measure-Object -Minimum).Minimum)
if (-not $end) { $end = $start + 0x2000 }

$instructions = @(foreach ($l in & $Dumpbin /nologo /disasm:nobytes ('/range:0x{0:x},0x{1:x}' -f $start, ($end - 1)) $Dll) {
    if ($l -match '^\s+([0-9A-F]{16}): (\S+)\s*(.*)$') {
        [pscustomobject]@{ a = [Convert]::ToUInt64($Matches[1], 16); op = $Matches[2]; args = $Matches[3].Trim() }
    }
})
# Loop heads: targets of backward branches within the function.
$heads = @($instructions | Where-Object { $_.op -like 'j*' -and $_.args -match '^([0-9A-F]{16})$' } | ForEach-Object {
    $target = [Convert]::ToUInt64($Matches[1], 16)
    if ($target -lt $_.a -and $target -ge $start) { $target }
})
$blockStart = $null
$blockEnd = $null
for ($i = 0; $i -lt $instructions.Count - 2 -and $null -eq $blockStart; $i++) {
    if ($instructions[$i].op -eq 'movzx' -and $instructions[$i].args -match '^\w+,word ptr \[.*\*2\]$' -and
        $instructions[$i + 1].op -eq 'lea' -and $instructions[$i + 1].args -match '^\w+,\[\w+-30h\]$' -and
        $instructions[$i + 2].op -eq 'cmp' -and $instructions[$i + 2].args -match '^\w+,9$') {
        $a = $instructions[$i].a
        if (-not ($heads | Where-Object { $_ -le $a -and $_ + 16 -ge $a })) { continue }
        for ($k = $i + 3; $k -lt $instructions.Count - 2; $k++) {
            if ($instructions[$k].op -eq 'cmp' -and $instructions[$k].args -match '^\w+,3Bh$' -and $instructions[$k + 1].op -like 'j*') {
                $blockStart = $a
                $blockEnd = $instructions[$k + 2].a - 1
                break
            }
        }
    }
}
$rva = $start - 0x180000000
if ($null -eq $blockStart) {
    Write-Output ("${Dll}: warning ${tag}: CSI parameter block not found in ProcessString (RVA 0x{0:x}); update the signature in Test-VtHotPathLayout.ps1. Layout not checked." -f $rva)
    exit 0
}
$lines = [math]::Floor($blockEnd / 64) - [math]::Floor($blockStart / 64) + 1
$msg = 'ProcessString RVA 0x{0:x} (mod64 {1}); CSI parameter block +0x{2:x}..+0x{3:x} spans {4} cache line(s)' -f $rva, ($rva % 64), ($blockStart - $start), ($blockEnd - $start), $lines
if ($lines -gt $MaxLines) {
    Write-Output "${Dll}: error ${tag}: $msg (max $MaxLines). Adjust src\cascadia\TerminalControl\dll\TerminalControl.order so the block doesn't straddle an extra line."
    exit 1
}
Write-Output "${tag}: $msg"
