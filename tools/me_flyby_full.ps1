# me_flyby_full.ps1 - builds a full-length copy of Mirror's Edge's flyby level locally; never edits the installed file.
#   me_flyby_full.ps1 -Source <...\TdGame\CookedPC\Maps\SP01\Escape_R1_Spt.me1> -Output <folder\Escape_R1_Spt.me1>
# The hidden benchmark (-FlybyFlight, or escape_p?Loadcheckpoint=ChaseFlyby?Causeevent=startflyby) plays the Matinee
# Main_Sequence.InterpData_0 of this level. Its camera tracks have keys up to 90.0 s, but its InterpLength is 54.0, and its event track
# fires StartFade at 51.0 s (SeqAct_TdFadeEffect_0: a 3-second fade to white). The SeqAct_Interp that plays it runs the level's `quit`
# console command when it finishes, so the stock flyby fades to white and closes the game at 54 s, partway along the camera path.
# The copy sets InterpLength to 90.0 and moves StartFade to 87.0: the whole path plays, the same fade comes at its end, and the game still
# quits by itself. (The cut was found by softsoundd, who publishes a replacement file that goes to the main menu instead of quitting;
# the scene launcher needs the quit. Raising the length alone leaves 36 s of white screen after the fade.)
#
# The level is LZO-compressed. Each change is one byte of a literal run in the compressed stream (both in the same block of chunk 2), and no
# later match copies it, so one byte of the compressed file changes one byte of the decompressed level, and nothing else changes.
# Checked 2026-12-17 by decompressing the block before and after each change (an LZO1X reader, after the Linux kernel's
# lzo1x_decompress_safe.c) and by reading both values back from the decompressed copy. That only holds for this exact file, so the stock
# file's SHA-256 is required; anything else (another edition, an already modified level) is left alone and the flyby keeps its length.
param([Parameter(Mandatory = $true)][string]$Source, [Parameter(Mandatory = $true)][string]$Output)
$ErrorActionPreference = 'Stop'

$stockSha256 = '7E1BAE38CDEC7B0444082093DAD82163298736366CA325D60914FFB1E59B9657'   # Steam's Escape_R1_Spt.me1, 6,904,413 bytes
$stockLength = 6904413
# the byte's offset in the compressed file, the 8 bytes from 4 before it (checked), its old and new value; the float it is part of in the level
$changes = @(
    [ordered]@{ what = 'InterpData_0.InterpLength'; offset = 711060; context = '6f020000' + '5842b8cc'; before = 0x58; after = 0xB4; from = 54.0; to = 90.0 },
    [ordered]@{ what = 'InterpTrackEvent_0 StartFade time'; offset = 711978; context = '0f010000' + '4c370d01'; before = 0x4C; after = 0xAE; from = 51.0; to = 87.0 }
)

function Sha256Hex([byte[]]$bytes) { $h = [Security.Cryptography.SHA256]::Create(); try { [BitConverter]::ToString($h.ComputeHash($bytes)) -replace '-', '' } finally { $h.Dispose() } }

$Source = [IO.Path]::GetFullPath($Source); $Output = [IO.Path]::GetFullPath($Output)
if ($Source -eq $Output) { throw 'Output must be a separate file' }
if ([IO.Path]::GetFileName($Output) -cne 'Escape_R1_Spt.me1') { throw 'Output must be named Escape_R1_Spt.me1' }
$data = [IO.File]::ReadAllBytes($Source)
$sourceSha = Sha256Hex $data
if ($data.Length -ne $stockLength -or $sourceSha -ne $stockSha256) { throw "Escape_R1_Spt.me1 is not the stock Steam file (SHA-256 $sourceSha); it is left as it is" }

$patched = [byte[]]$data.Clone()
foreach ($c in $changes) {
    $found = -join ($data[($c.offset - 4)..($c.offset + 3)] | ForEach-Object { $_.ToString('x2') })
    if ($found -cne $c.context -or $data[$c.offset] -ne $c.before) { throw "Unexpected bytes at $($c.what)" }
    $patched[$c.offset] = [byte]$c.after
}
# put the old bytes back: the rest must be the source
$check = [byte[]]$patched.Clone(); foreach ($c in $changes) { $check[$c.offset] = [byte]$c.before }
if (-not [Linq.Enumerable]::SequenceEqual($check, $data)) { throw 'Unexpected level modification' }
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Output))
[IO.File]::WriteAllBytes($Output, $patched)
$written = [IO.File]::ReadAllBytes($Output)
if (-not [Linq.Enumerable]::SequenceEqual($written, $patched)) { throw 'Written level copy differs' }

$report = [ordered]@{ level = 'Escape_R1_Spt'; matinee = 'Main_Sequence.InterpData_0'; source = $Source; source_sha256 = $sourceSha
    output = $Output; output_sha256 = (Sha256Hex $written); changes = @($changes | ForEach-Object { [ordered]@{ what = $_.what; offset = $_.offset; from = $_.from; to = $_.to } }) }
$report | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath ([IO.Path]::ChangeExtension($Output, '.json'))
$report
